// M5Stack StopWatch C152. Hardware checks only.
// Adapted from jacobe603/m5stack-stopwatch-reference (MIT), commit a82cc6f.
#include <M5Unified.h>

struct Target {
  const char* label;
  int x, y;
  bool hit;
};

static Target targets[4] = {{"TOP"}, {"RIGHT"}, {"BOTTOM"}, {"LEFT"}};
static int width, height, cx, cy, radius, targetRadius;
static unsigned countA, countB;
static uint32_t lastStatus, vibrationStarted;
static bool vibrating;

static void centered(const char* text, int y, int size, uint16_t color = TFT_WHITE) {
  M5.Display.setTextDatum(middle_center);
  M5.Display.setTextSize(size);
  M5.Display.setTextColor(color, TFT_BLACK);
  M5.Display.drawString(text, cx, y);
}

static void drawTarget(const Target& target) {
  const uint16_t color = target.hit ? TFT_GREEN : TFT_YELLOW;
  M5.Display.drawCircle(target.x, target.y, targetRadius, color);
  M5.Display.drawCircle(target.x, target.y, targetRadius - 1, color);
  M5.Display.fillCircle(target.x, target.y, targetRadius / 4, color);
}

static void showButtons() {
  char line[48];
  snprintf(line, sizeof(line), "BtnA %u    BtnB %u", countA, countB);
  centered(line, cy + radius / 8, 2);
}

static void reportStatus(const char* event) {
  const int percent = M5.Power.getBatteryLevel();
  const int voltage = M5.Power.getBatteryVoltage();
  const int charging = (int)M5.Power.isCharging();
  Serial.printf(
    "C152 %s uptime_ms=%lu board=%d display=%dx%d battery_pct=%d battery_mv=%d charging=%d\n",
    event, (unsigned long)millis(), (int)M5.getBoard(), width, height,
    percent, voltage, charging
  );

  char line[48];
  snprintf(line, sizeof(line), "BAT %d%%  %d mV", percent, voltage);
  centered(line, cy + radius / 4, 2);
}

void setup() {
  auto cfg = M5.config();
  cfg.output_power = false;
  cfg.internal_imu = false;
  cfg.internal_rtc = false;
  cfg.internal_mic = false;
  cfg.internal_spk = false;
  M5.begin(cfg);

  M5.Display.setRotation(0);
  width = M5.Display.width();
  height = M5.Display.height();
  cx = width / 2;
  cy = height / 2;
  radius = min(width, height) / 2;
  targetRadius = radius / 10;
  const int offset = radius * 7 / 10;
  targets[0].x = cx;          targets[0].y = cy - offset;
  targets[1].x = cx + offset; targets[1].y = cy;
  targets[2].x = cx;          targets[2].y = cy + offset;
  targets[3].x = cx - offset; targets[3].y = cy;

  if (radius > 20) {
    M5.Display.setBrightness(140);
    M5.Display.fillScreen(TFT_BLACK);
    centered("C152 HARDWARE TEST", cy - radius / 4, 2);
    char line[32];
    snprintf(line, sizeof(line), "%d x %d", width, height);
    centered(line, cy - radius / 8, 2);
    for (const auto& target : targets) {
      drawTarget(target);
    }
    showButtons();
  }

  Serial.begin(115200);
  delay(2000);
  reportStatus("BOOT");
  lastStatus = millis();
}

void loop() {
  M5.update();
  const uint32_t now = millis();

  if (vibrating && now - vibrationStarted >= 120) {
    M5.Power.setVibration(0);
    vibrating = false;
  }

  if (M5.BtnA.wasPressed()) {
    ++countA;
    M5.Power.setVibration(200);
    vibrationStarted = now;
    vibrating = true;
    Serial.printf("C152 BUTTON BtnA count=%u haptic_request_ms=120\n", countA);
    showButtons();
  }
  if (M5.BtnB.wasPressed()) {
    ++countB;
    Serial.printf("C152 BUTTON BtnB count=%u\n", countB);
    showButtons();
  }

  if (M5.Touch.getCount()) {
    const auto touch = M5.Touch.getDetail(0);
    if (touch.wasPressed()) {
      const char* label = "OFF_TARGET";
      for (auto& target : targets) {
        const int dx = touch.x - target.x;
        const int dy = touch.y - target.y;
        const int tolerance = targetRadius * 3 / 2;
        if (dx * dx + dy * dy <= tolerance * tolerance) {
          target.hit = true;
          drawTarget(target);
          label = target.label;
          break;
        }
      }
      Serial.printf("C152 TOUCH target=%s x=%d y=%d\n", label, touch.x, touch.y);
      if (touch.x >= 0 && touch.x < width && touch.y >= 0 && touch.y < height) {
        M5.Display.fillCircle(touch.x, touch.y, 4, TFT_CYAN);
      }
    }
  }

  if (now - lastStatus >= 5000) {
    lastStatus = now;
    reportStatus("LIVE");
  }
  delay(5);
}
