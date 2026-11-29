// Quota dial for M5Stack StopWatch C152 / M5Unified.
// Codex 一页是计时表，往左滑一页是 Claude 的黑胶唱片（2026-11-17 Miles）。
#include <M5Unified.h>
#include <NimBLEDevice.h>
#include <mbedtls/base64.h>
#include "assets.h"
#include "codex_chime.h"
#include <cJSON.h>
#include <math.h>
#include <time.h>

struct QuotaWindow {
  double used = NAN;
  int minutes = 0;
  int64_t reset = 0;
  char bucket[48] = "codex";
};

static QuotaWindow windows[8];
static int windowCount = 0, selected = 0;
static int width, height, cx, cy, radius;
static uint32_t lastContact = 0, lastDraw = 0, lastFullDraw = 0, clockReceived = 0;
static uint32_t statusUntil = 0, buzzStarted = 0, lastEvent = 0;
static int64_t hostTime = 0, fetchedAt = 0;
static bool everConnected = false, providerOk = false, dirty = true;
static bool statusPage = false;
static int buzzPattern = 0, brightnessIndex = 1;
static const int brightnesses[] = {45, 100, 170};
static char agent[24] = "CODEX", state[24] = "IDLE", note[96] = "";
// 两条进线：USB 串口和蓝牙。协议一样，各自拼行；回话走请求来的那条。
struct LineReader { char buf[4096]; size_t size = 0; bool discard = false; };
static LineReader serialReader, bleReader;
static bool replyOverBle = false;
// 蓝牙：给 Mac 桥接程序用的一条自己的串口服务。名字以 Claude 开头，桌面版的硬件伙伴也认得。
static const char* DIAL_SERVICE = "6c696c69-6469-616c-0000-000000000001";
static const char* DIAL_RX = "6c696c69-6469-616c-0000-000000000002";
static const char* DIAL_TX = "6c696c69-6469-616c-0000-000000000003";
static NimBLECharacteristic* bleTx = nullptr;
static portMUX_TYPE bleLock = portMUX_INITIALIZER_UNLOCKED;
// 蓝牙回调跑在协议栈的任务里，只往环里塞字节；画图和解析都在 loop 里做
struct Ring {
  char buf[4096]; volatile size_t head = 0, tail = 0;
  void push(const uint8_t* data, size_t len) {
    portENTER_CRITICAL(&bleLock);
    for (size_t i = 0; i < len; ++i) {
      const size_t next = (head + 1) % sizeof(buf);
      if (next == tail) break;  // 满了就丢；两边都会重发
      buf[head] = data[i]; head = next;
    }
    portEXIT_CRITICAL(&bleLock);
  }
  bool pop(char& c) {
    if (tail == head) return false;
    portENTER_CRITICAL(&bleLock);
    c = buf[tail]; tail = (tail + 1) % sizeof(buf);
    portEXIT_CRITICAL(&bleLock);
    return true;
  }
};
static Ring dialRing, nusRing;
static volatile int bleLinks = 0;
// 桌面版 Claude 的硬件伙伴：官方协议，Nordic UART 服务，要求加密
static const char* NUS_SERVICE = "6e400001-b5a3-f393-e0a9-e50e24dcca9e";
static const char* NUS_RX = "6e400002-b5a3-f393-e0a9-e50e24dcca9e";
static const char* NUS_TX = "6e400003-b5a3-f393-e0a9-e50e24dcca9e";
static NimBLECharacteristic* nusTx = nullptr;
static LineReader nusReader;
static int buddyRunning = 0;
static uint32_t buddyLastMs = 0;
static char promptId[64] = "", promptTool[40] = "", promptHint[240] = "";
static bool promptShown = false;
static char decided[24] = "";
static uint32_t decidedUntil = 0;
static uint16_t approvals = 0, denials = 0;
static volatile uint32_t passkey = 0;
static volatile bool pairing = false, encrypted = false;
static M5Canvas labelFace;  // 转起来的那张纸标签：每秒把字排上去，然后整张转
static volatile uint16_t bleMtu = 23;
// 用电池时没人碰就变暗
static uint32_t lastInteraction = 0, lastPowerCheck = 0;
static bool dimmed = false, onUsb = true, bondsCleared = false;
// 运动传感器（BMI270，+Z 朝屏幕外）：扣下 = 勿扰，拿起 = 亮屏
static bool faceDown = false;
static uint32_t flipSince = 0, lastImu = 0;
static float restAz = 1;
static uint32_t sequence = 0;
static M5Canvas canvas(&M5.Display);
static uint16_t CREAM, MINT, APRICOT, MUTED, TRACK, CORAL;
static lgfx::PointerWrapper fontData[6];
static lgfx::VLWfont fontNum, fontMid, fontName, fontSmall, fontState, fontText;
// 一个额度类别是一页；页里最短的窗口走主指针 / 外圈，另一个走小表盘 / 内圈。
static int pageCount = 0, pagePrimary[9], pageSecondary[9];  // 额度类别各一页，最后一页是 Clawd（记 -1）
// Clawd：Claude Code 欢迎页那只方块小螃蟹，拆成 18×5 像素（# 是身体，眼睛是两个空位），腿另画
static const char* CLAWD[] = {"...############...", "...##.######.##...", ".################.", "...############..."};
static uint32_t celebrateUntil = 0, heartUntil = 0, dizzyUntil = 0, promptAt = 0;
static char buddyMsg[64] = "";
static bool codexBusy = false;  // 桥接从 Codex 的会话日志里看出来的
// 我在不在干活：主要靠桥接（dial-feed 插件写的状态），桌面版硬件伙伴说的也算
static bool bridgeRunning = false, wasRunning = false;
static int64_t lastActive = 0;  // 我最近一次干活的时间（秒），10 分钟没动静 Clawd 就打盹
static bool showLong = false;
static uint8_t* pcmBuf = nullptr;  // 试听用的那段声音，放在 PSRAM
static size_t pcmLen = 0, pcmCap = 0;  // 点一下表盘中间：大数字在短窗口（5 小时）和长窗口（本周）之间换
// 提示音：专门给这颗小喇叭写的单声部八音盒，24 kHz。Claude 说完从 Daisy Bell 的三个片段里随机唱一段
struct Chime { const uint8_t* data; size_t bytes; };
static const Chime doneChimes[] = {{snd_daisy_a, sizeof(snd_daisy_a)}, {snd_daisy_c, sizeof(snd_daisy_c)}, {snd_daisy_d, sizeof(snd_daisy_d)}};
// 功放平时断电：开着不出声时会把屏幕刷新的杂音放大成蜂鸣。要放才开，放完在 loop 里关
static uint32_t speakerOnSince = 0;
static bool playPcm(const int16_t* data, size_t samples, uint32_t rate) {
  if (faceDown) return false;
  if (!M5.Speaker.isRunning()) M5.Speaker.begin();
  const bool accepted = M5.Speaker.playRaw(data, samples, rate, false, 1, 0, true);
  speakerOnSince = millis();
  return accepted;
}
static void chime(const Chime& c) { playPcm((const int16_t*)c.data, c.bytes / 2, 24000); }

static int64_t nowEpoch() {
  return hostTime ? hostTime + (uint32_t)(millis() - clockReceived) / 1000 : 0;
}
static bool connected() { return everConnected && millis() - lastContact < 18000; }
static bool fresh() {
  const int64_t age = nowEpoch() - fetchedAt;
  return connected() && providerOk && fetchedAt > 0 && age >= 0 && age < 180;
}
static double number(cJSON* object, const char* key, double fallback) {
  cJSON* value = cJSON_GetObjectItemCaseSensitive(object, key);
  return cJSON_IsNumber(value) && isfinite(value->valuedouble) ? value->valuedouble : fallback;
}
static const char* text(cJSON* object, const char* key, const char* fallback) {
  cJSON* value = cJSON_GetObjectItemCaseSensitive(object, key);
  return cJSON_IsString(value) ? value->valuestring : fallback;
}
static void copyText(char* dest, size_t capacity, const char* source, bool upper = false) {
  size_t j = 0;
  // Built-in face is Latin. Unsupported code points become one '?' each.
  for (size_t i = 0; source[i] && j + 1 < capacity; ++i) {
    unsigned char c = source[i];
    if (c >= 128) { if ((c & 0xc0) != 0x80) dest[j++] = '?'; continue; }
    if (c < 32) c = ' ';
    dest[j++] = upper ? toupper(c) : c;
  }
  dest[j] = 0;
}
static uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) { return canvas.color565(r, g, b); }
static float dialAngle(double remaining) {  // 0 在左下，100 在右下，和刻度同一个走向
  return 120 + 300 * max(0.0, min(100.0, remaining)) / 100;
}
static double remainingOf(int i) { return i >= 0 && isfinite(windows[i].used) ? 100 - windows[i].used : NAN; }
static void buildPages() {
  pageCount = 0;
  for (int i = 0; i < windowCount; ++i) {
    int p = 0;
    while (p < pageCount && strcmp(windows[pagePrimary[p]].bucket, windows[i].bucket)) ++p;
    if (p == pageCount) { pagePrimary[p] = i; pageSecondary[p] = -1; ++pageCount; continue; }
    const int a = pagePrimary[p];
    const bool shorter = windows[i].minutes > 0 && (windows[a].minutes <= 0 || windows[i].minutes < windows[a].minutes);
    if (shorter) { pageSecondary[p] = a; pagePrimary[p] = i; }
    else if (pageSecondary[p] < 0) pageSecondary[p] = i;
  }
  pagePrimary[pageCount] = pageSecondary[pageCount] = -1;
  ++pageCount;
  if (selected >= pageCount) selected = 0;
}
// 一个个字画过去，好加字距。中点用 UTF-8 的「·」。
static int spacedWidth(const char* s, int spacing) {
  int w = 0, n = 0; char ch[5];
  for (const char* c = s; *c;) {
    int len = (*c & 0x80) ? ((*c & 0xE0) == 0xC0 ? 2 : (*c & 0xF0) == 0xE0 ? 3 : 4) : 1;
    memcpy(ch, c, len); ch[len] = 0; c += len;
    w += canvas.textWidth(ch); ++n;
  }
  return w + spacing * max(0, n - 1);
}
static void spaced(const char* s, int cx, int baseline, const lgfx::IFont* font, uint16_t color, int spacing = 0) {
  canvas.setFont(font); canvas.setTextSize(1); canvas.setTextColor(color);
  canvas.setTextDatum(baseline_left);
  int x = cx - spacedWidth(s, spacing) / 2; char ch[5];
  for (const char* c = s; *c;) {
    int len = (*c & 0x80) ? ((*c & 0xE0) == 0xC0 ? 2 : (*c & 0xF0) == 0xE0 ? 3 : 4) : 1;
    memcpy(ch, c, len); ch[len] = 0; c += len;
    canvas.drawString(ch, x, baseline);
    x += canvas.textWidth(ch) + spacing;
  }
}
static bool labelOnly = false;  // 转动中的帧：只重画、只传中间那张标签（257×257），弧和页点留着上一帧的
static uint32_t framesThisSecond = 0, frameCountStart = 0, fps = 0;
// 转动时：每秒把字重新排进标签（refreshText），其余帧只把排好的标签转一个角度
static bool refreshText = false;
static uint32_t lastTextRefresh = 0;
static void background(const uint8_t* image) {
  if (width != 468 || height != 468) { canvas.fillScreen(TFT_BLACK); return; }
  if (!labelOnly) { memcpy(canvas.getBuffer(), image, 468 * 468 * 2); return; }
  auto* dst = (uint16_t*)canvas.getBuffer();
  const auto* src = (const uint16_t*)image;
  for (int y = cy - 128; y <= cy + 128; ++y) memcpy(dst + y * 468 + cx - 128, src + y * 468 + cx - 128, 257 * 2);
}
static String shortCountdown(int64_t reset) {  // 小窗里放得下的：2:32 或 3d 4h
  if (!reset || !hostTime) return "--";
  int64_t s = reset - nowEpoch();
  if (s <= 0) return "UPDATING";
  char out[24];
  if (s >= 86400) snprintf(out, sizeof(out), "%dd %dh", (int)(s / 86400), (int)(s / 3600 % 24));
  else snprintf(out, sizeof(out), "%d:%02d", (int)(s / 3600), (int)(s / 60 % 60));
  return out;
}
static String longCountdown(int64_t reset) {   // 唱片上写全：2:32:50
  if (!reset || !hostTime) return "--";
  int64_t s = reset - nowEpoch();
  if (s <= 0) return "updating";
  char out[24];
  if (s >= 86400) snprintf(out, sizeof(out), "%dd %02dh %02dm", (int)(s / 86400), (int)(s / 3600 % 24), (int)(s / 60 % 60));
  else snprintf(out, sizeof(out), "%d:%02d:%02d", (int)(s / 3600), (int)(s / 60 % 60), (int)(s % 60));
  return out;
}
static const char* connectionWord() {
  return !connected() ? "OFFLINE" : !fetchedAt ? "SYNCING" : !fresh() ? "STALE" : "LIVE";
}
static String hoursName(int minutes) {
  if (minutes <= 0) return "QUOTA";
  if (minutes % 1440 == 0) return minutes == 10080 ? String("WEEK") : String(minutes / 1440) + " DAYS";
  if (minutes % 60 == 0) return String(minutes / 60) + " HOURS";
  return String(minutes) + " MIN";
}
static void hand(float deg, float length, float tail, float w0, float w1, uint16_t color, int ox = 0, int oy = 0) {
  const float rad = deg * M_PI / 180, c = cosf(rad), s = sinf(rad);
  canvas.drawWedgeLine(cx + ox - c * tail, cy + oy - s * tail, cx + ox + c * length, cy + oy + s * length, w0, w1, color);
}
static void dots(uint16_t on, uint16_t off) {
  for (int i = 0; i < pageCount && pageCount > 1; ++i)
    canvas.fillSmoothCircle(cx + i * 16 - (pageCount - 1) * 8, 430, 3, i == selected ? on : off);
}
// 计时表：米白纸面，主指针是短窗口，小表盘是长窗口，小窗里是剩余和倒计时
// shortW/longW 固定画指针和小表盘；shown 是小窗里正在看的那个（点一下换）
static void drawChrono(int shortW, int longW, int shown, const char* name) {
  background(bg_chrono);
  const bool live = fresh();
  const uint16_t INK = rgb(43, 38, 32), SOFT = rgb(107, 94, 75), SHADOW = rgb(196, 184, 156);
  const uint16_t PAPER = rgb(243, 237, 220);
  const uint16_t ACCENT = !live ? rgb(150, 140, 122) : !strcmp(name, "codex") ? rgb(62, 112, 92) : rgb(200, 105, 63);
  String title(name); if (title.length()) title[0] = toupper(title[0]);
  spaced(title.c_str(), cx, 296, &fontName, INK);

  const double main = remainingOf(shortW), week = remainingOf(longW), view = remainingOf(shown);
  // 小表盘：长窗口
  if (longW >= 0) {
    const float rad = dialAngle(isfinite(week) ? week : 0) * M_PI / 180;
    canvas.drawWedgeLine(cx, 146, cx + cosf(rad) * 32, 146 + sinf(rad) * 32, 1.6f, 1.0f, ACCENT);
    canvas.fillSmoothCircle(cx, 146, 3, INK);
  }
  // 小窗：剩余百分比和倒计时
  String pct = isfinite(view) ? String(view, 0) : String("--");
  canvas.setFont(&fontMid); int wNum = canvas.textWidth(pct);
  canvas.setFont(&fontSmall); int wPct = isfinite(view) ? canvas.textWidth("%") + 2 : 0;
  spaced(pct.c_str(), cx - wPct / 2, 349, &fontMid, INK);
  if (wPct) spaced("%", cx + wNum / 2 - wPct / 2 + wPct / 2 + 1, 349, &fontSmall, INK);
  String reset = String("RESETS ") + shortCountdown(windows[shown].reset);
  spaced(reset.c_str(), cx, 363, &fontSmall, SOFT, 1);
  String foot = hoursName(windows[shown].minutes) + " · " + connectionWord();
  spaced(foot.c_str(), cx, 400, &fontSmall, live ? SOFT : CORAL, 3);
  // 主指针，先画一道影子
  const float deg = dialAngle(isfinite(main) ? main : 0);
  hand(deg, 196, 34, 2.4f, 1.2f, SHADOW, 2, 3);
  hand(deg, 196, 34, 2.4f, 1.2f, live ? INK : rgb(120, 112, 98));
  const float rad = deg * M_PI / 180;
  const int rx = cx + cosf(rad) * 150, ry = cy + sinf(rad) * 150;
  canvas.fillSmoothCircle(rx, ry, 7, ACCENT); canvas.fillSmoothCircle(rx, ry, 4, PAPER);
  canvas.fillSmoothCircle(cx - cosf(rad) * 26, cy - sinf(rad) * 26, 7, live ? INK : rgb(120, 112, 98));
  if (codexBusy && !strcmp(name, "codex") && hostTime) {
    const float sec = (nowEpoch() % 60) * 6 - 90;
    hand(sec, 206, 30, 1.0f, 0.6f, rgb(196, 72, 52));
  }
  canvas.fillSmoothCircle(cx, cy, 7, ACCENT); canvas.fillSmoothCircle(cx, cy, 2, PAPER);
  dots(INK, SHADOW);
}
static void ring(float r, float thickness, double remaining, uint16_t color) {
  if (!isfinite(remaining) || remaining <= 0) return;
  const float end = dialAngle(remaining);
  canvas.fillArc(cx, cy, r, r - thickness, 120, end, color);
  const float mid = r - thickness / 2;
  for (float a : {120.0f, end}) {
    const float rad = a * M_PI / 180;
    canvas.fillSmoothCircle(cx + cosf(rad) * mid, cy + sinf(rad) * mid, thickness / 2, color);
  }
}
// 唱片：外圈的光是短窗口，里圈淡的那道是长窗口，数字印在纸标签上
// 把画好的纸标签（半径 128 以内）抠进 labelFace，圆外涂透明色
static void captureFace() {
  auto* px = (uint16_t*)labelFace.getBuffer();
  const auto* src = (const uint16_t*)canvas.getBuffer();
  for (int y = 0; y < 257; ++y)
    for (int x = 0; x < 257; ++x) {
      const int dx = x - 128, dy = y - 128;
      px[y * 257 + x] = dx * dx + dy * dy <= 128 * 128 ? src[(cy - 128 + y) * 468 + cx - 128 + x] : 0xE007;  // 纯绿，字节已交换
    }
}
static void rotateFace() {
  // 抗锯齿版旋转一帧要 90 ms，不带的 7 ms，所以不用抗锯齿
  labelFace.pushRotateZoom(&canvas, cx, cy, fmodf(millis() * 0.06f, 360), 1, 1, TFT_GREEN);  // 每秒 60 度：一帧挪 2 度，30 帧下看着顺
}
static bool buddyFresh() { return buddyLastMs && millis() - buddyLastMs < 30000; }
static bool spinTest = false;  // 测试用：{"type":"spin","on":1} 不等桌面版也能转
static bool claudeRunning() { return bridgeRunning || (buddyRunning > 0 && buddyFresh()); }
static bool spinning() { return spinTest || claudeRunning(); }
static void drawVinyl(int shortW, int longW, int shown, int other) {
  // 我在干活：整张纸标签连字一起转；纹路是同心圆，转不转看不出来
  const bool spin = spinning() && labelFace.getBuffer();
  if (spin && labelOnly && !refreshText) return rotateFace();
  background(bg_vinyl);
  const bool live = fresh();
  const uint16_t LABEL = rgb(251, 243, 226), FAINT = rgb(236, 214, 190);
  // 橙色外圈永远是 5 小时，灰色里圈永远是本周；点一下只换中间印的字
  if (!labelOnly) ring(226, 7, remainingOf(shortW), live ? rgb(217, 119, 87) : MUTED);
  if (longW >= 0 && !labelOnly) ring(214, 3, remainingOf(longW), live ? rgb(150, 140, 122) : TRACK);
  if (!labelOnly) {
    if (fresh()) canvas.fillSmoothCircle(cx, 44, 4, rgb(217, 119, 87));  // 跟 Mac 连着、数据新鲜
    else { canvas.fillSmoothCircle(cx, 44, 4, MUTED); canvas.fillSmoothCircle(cx, 44, 2, rgb(24, 22, 20)); }
  }

  const double main = remainingOf(shown);
  String pct = isfinite(main) ? String(main, 0) : String("--");
  canvas.setFont(&fontNum); const int wNum = canvas.textWidth(pct);
  canvas.setFont(&fontMid); const int wPct = isfinite(main) ? canvas.textWidth("%") : 0;
  const int left = cx - (wNum + wPct) / 2;
  spaced(pct.c_str(), left + wNum / 2, 220, &fontNum, LABEL);
  if (wPct) spaced("%", left + wNum + wPct / 2, 196, &fontMid, LABEL);

  String what = hoursName(windows[shown].minutes);
  if (!live) what += String(" · ") + connectionWord();
  spaced(what.c_str(), cx, 272, &fontText, LABEL, 3);
  String reset = String("resets in ") + longCountdown(windows[shown].reset);
  spaced(reset.c_str(), cx, 298, &fontText, FAINT, 1);
  if (other >= 0) {
    const double left = remainingOf(other);
    String name = hoursName(windows[other].minutes); name.toLowerCase();
    String line = name + " · " + (isfinite(left) ? String(left, 0) + "% left" : String("--"));
    spaced(line.c_str(), cx, 324, &fontText, FAINT, 1);
  }
  if (spin) { captureFace(); rotateFace(); }
  if (!labelOnly) dots(LABEL, rgb(60, 56, 52));
  lastTextRefresh = millis();
}
// 终端的字符格子是瘦高的，方块字拆出来的「像素」本来就是竖长方形：宽 sx、高 sy
// 眼睛：0 睁着（两个空格），1 闭着（一道横线 — —），2 笑眼（^ ^）
static void clawdBody(int x0, int y0, int sx, int sy, uint16_t body, uint16_t bg, int eyes, int legPhase) {
  for (int r = 0; r < 4; ++r)
    for (int c = 0; c < 18; ++c)
      if (CLAWD[r][c] == '#' || (eyes && r == 1 && (c == 5 || c == 12)))
        canvas.fillRect(x0 + c * sx, y0 + r * sy, sx, sy, body);
  for (int c : {5, 12}) {
    const int ex = x0 + c * sx, ey = y0 + sy;
    if (eyes == 1) canvas.drawWideLine(ex + 1, ey + sy * 6 / 10, ex + sx - 2, ey + sy * 6 / 10, 1.6f, bg);
    if (eyes == 2) {
      canvas.drawWideLine(ex, ey + sy * 7 / 10, ex + sx / 2, ey + sy * 35 / 100, 1.6f, bg);
      canvas.drawWideLine(ex + sx / 2, ey + sy * 35 / 100, ex + sx - 1, ey + sy * 7 / 10, 1.6f, bg);
    }
  }
  // 腿：legPhase 0 四条都着地，1/2 两对交替抬起（抬起的画半截），-1 趴着不画
  const int legs[4] = {4, 6, 11, 13};
  for (int i = 0; i < 4 && legPhase >= 0; ++i) {
    const bool lifted = (legPhase == 1 && i % 2) || (legPhase == 2 && !(i % 2));
    canvas.fillRect(x0 + legs[i] * sx, y0 + 4 * sy, sx, lifted ? sy / 2 : sy, body);
  }
}
static void pixelHeart(int x, int y, int s, uint16_t color) {
  static const char* HEART[] = {".##.##.", "#######", "#######", ".#####.", "..###..", "...#..."};
  for (int r = 0; r < 6; ++r)
    for (int c = 0; c < 7; ++c)
      if (HEART[r][c] == '#') canvas.fillRect(x + (c - 3) * s, y + r * s, s, s, color);
}
// Clawd 这一页只在画面真的变了时才往屏幕送：一秒整屏刷 10 次，供电跟着一抽一抽，会嗡
static uint32_t lastClawdKey = 0;
static uint32_t drawClawd() {
  const uint16_t BG = rgb(24, 21, 18), BODY = rgb(215, 119, 87), WARM = rgb(239, 230, 210), DIM = rgb(130, 118, 104);
  canvas.fillScreen(TFT_BLACK);
  canvas.fillSmoothCircle(cx, cy, radius - 1, BG);
  const uint32_t now = millis();
  const int s = 14, sy = 26, x = cx - 9 * s, ground = cy + 60;  // 脚底在 ground
  canvas.fillEllipse(cx, ground + 6, 110, 8, rgb(34, 30, 26));
  int y = ground - 5 * sy, dx = 0, legs = 0, eyes = 0;
  uint32_t phase = 0;  // 会动的那几样（星星、心、晕）每一帧都算变了
  String caption;
  if ((int32_t)(now - dizzyUntil) < 0) {  // 被晃晕了
    dx = (int)(sinf(now * 0.025f) * 12);
    phase = now;
    eyes = (now / 120) % 2;
    caption = "whoa";
  } else if ((int32_t)(now - heartUntil) < 0) {
    eyes = 2;  // 笑眼 ^ ^
    phase = now / 100;
    pixelHeart(cx, y - 60 - (int)((heartUntil - now) / 100 % 6), 7, rgb(232, 120, 110));
  } else if ((int32_t)(now - celebrateUntil) < 0) {  // 我说完了：蹦
    const float t = (celebrateUntil - now) / 1000.0f;
    y -= (int)(fabsf(sinf(t * 6.0f)) * 36);
    for (int i = 0; i < 8; ++i) {
      const float a = i * M_PI / 4 + now * 0.004f, r = 150 + 10 * sinf(now * 0.01f + i);
      canvas.fillRect(cx + cosf(a) * r - 4, cy - 10 + sinf(a) * r * 0.6f - 4, 8, 8, i % 2 ? WARM : BODY);
    }
    caption = "done";
    phase = now;
  } else if (!claudeRunning() && (!lastActive || !hostTime || nowEpoch() - lastActive > 600)) {  // 我 10 分钟没干活：趴着打盹
    eyes = 1; legs = -1; y += sy;
    const int k = (now / 700) % 3;
    for (int i = 0; i <= k; ++i) spaced(i == 2 ? "Z" : "z", cx + 110 + i * 18, y - 20 - i * 26, &fontText, DIM);
    caption = "napping";
    phase = k;
  } else if (claudeRunning()) {  // 我在干活：踏步
    legs = (now / 160) % 2 + 1;
    y -= ((now / 160) % 2) * 5;
    caption = buddyMsg;
  } else {  // 闲着：偶尔眨眼
    eyes = now % 4200 < 160 ? 1 : 0;
  }
  clawdBody(x + dx, y, s, sy, BODY, BG, eyes, legs);
  canvas.setFont(&fontName);  // 小字在表上看不清：用表盘上「Codex」那款 26 号斜体
  if (canvas.textWidth(caption) > 320) { while (caption.length() && canvas.textWidth(caption + "...") > 320) caption.remove(caption.length() - 1); caption += "..."; }
  if (caption.length()) spaced(caption.c_str(), cx, ground + 62, &fontName, rgb(170, 156, 138));
  dots(WARM, rgb(60, 56, 52));
  // 这一帧长什么样的指纹：一样就不送屏幕
  uint32_t key = 2166136261u;
  for (uint32_t v : {(uint32_t)eyes, (uint32_t)(legs + 2), (uint32_t)y, (uint32_t)(dx + 64), phase}) key = (key ^ v) * 16777619u;
  for (size_t i = 0; i < caption.length(); ++i) key = (key ^ (uint8_t)caption[i]) * 16777619u;
  return key;
}
static void drawPrompt() {
  canvas.fillScreen(rgb(20, 18, 15));
  canvas.fillSmoothCircle(cx, cy, radius - 2, rgb(30, 27, 23));
  const uint16_t TERRA = rgb(217, 119, 87);
  if (decidedUntil && (int32_t)(millis() - decidedUntil) < 0) {
    spaced(decided, cx, 246, &fontState, !strcmp(decided, "denied") ? CORAL : rgb(155, 209, 185), 3);
    return;
  }
  spaced("Claude wants to use", cx, 140, &fontName, CREAM);
  spaced(promptTool, cx, 210, &fontState, TERRA, 2);
  canvas.drawWideLine(cx - 34, 232, cx + 34, 232, 0.7f, TERRA);
  // 危险的部分常在末尾（rm -rf 后面跟的路径），太长就砍前面留后面
  String hint(promptHint);
  canvas.setFont(&fontSmall);
  for (int line = 0; line < 3 && hint.length(); ++line) {
    String row = hint;
    while (row.length() && canvas.textWidth(row) > 300) row.remove(row.length() - 1);
    if (line == 2 && row.length() < hint.length()) {
      String tail = hint;
      while (tail.length() && canvas.textWidth("..." + tail) > 300) tail.remove(0, 1);
      row = "..." + tail; hint = "";
    } else hint.remove(0, row.length());
    spaced(row.c_str(), cx, 262 + line * 20, &fontSmall, CREAM);
  }
  canvas.fillSmoothCircle(cx - 92, 352, 6, rgb(232, 196, 76));
  spaced("allow once", cx - 40, 357, &fontSmall, CREAM, 1);
  canvas.fillSmoothCircle(cx + 44, 352, 6, rgb(86, 140, 210));
  spaced("deny", cx + 78, 357, &fontSmall, CREAM, 1);
}
static void drawPairing() {
  canvas.fillScreen(rgb(20, 18, 15));
  canvas.fillSmoothCircle(cx, cy, radius - 2, rgb(30, 27, 23));
  spaced("Pairing with Claude", cx, 160, &fontName, CREAM);
  char code[8]; snprintf(code, sizeof(code), "%06lu", (unsigned long)passkey);
  spaced(code, cx, 262, &fontNum, rgb(217, 119, 87), 4);
  spaced("TYPE THIS ON YOUR MAC", cx, 310, &fontSmall, MUTED, 2);
}
static void drawStatus() {
  canvas.fillScreen(rgb(20, 18, 15));
  canvas.fillSmoothCircle(cx, cy, radius - 2, rgb(30, 27, 23));
  String who(agent); who.toLowerCase(); if (who.length()) who[0] = toupper(who[0]);
  spaced(who.c_str(), cx, 160, &fontName, CREAM);
  spaced(state, cx, 232, &fontState, !strcmp(state, "ERROR") ? CORAL : rgb(217, 119, 87), 4);
  canvas.drawWideLine(cx - 34, 256, cx + 34, 256, 0.7f, rgb(217, 119, 87));
  String desc(note);
  canvas.setFont(&fontSmall);
  if (canvas.textWidth(desc) > 280) { while (desc.length() && canvas.textWidth(desc + "...") > 280) desc.remove(desc.length() - 1); desc += "..."; }
  spaced(desc.c_str(), cx, 290, &fontSmall, CREAM);
}
static void drawHello() {
  background(bg_chrono);
  const uint16_t INK = rgb(43, 38, 32), SOFT = rgb(107, 94, 75);
  spaced("Hello", cx, 296, &fontName, INK);  // 开机还没收到数据时的问候，想写自己的名字就改这里
  spaced(connected() ? "SYNCING" : "WAITING FOR MAC", cx, 349, &fontSmall, SOFT, 2);
  hand(dialAngle(0), 196, 34, 2.4f, 1.2f, rgb(120, 112, 98));
  canvas.fillSmoothCircle(cx, cy, 7, rgb(120, 112, 98));
}
static void draw() {
  if (pairing) drawPairing();
  else if (promptShown || (decidedUntil && (int32_t)(millis() - decidedUntil) < 0)) drawPrompt();
  else if (statusPage) drawStatus();
  else if (!pageCount) drawHello();
  else if (pagePrimary[selected] < 0) {
    const uint32_t key = drawClawd();
    if (key == lastClawdKey && !dirty) { lastDraw = millis(); return; }
    lastClawdKey = key;
    if (!dirty) {  // 只送 Clawd 身体、星星、心和字那一块（x 和宽要是偶数）
      M5.Display.setClipRect(60, 50, 348, 340);
      canvas.pushSprite(0, 0);
      M5.Display.clearClipRect();
      lastDraw = millis();
      return;
    }
  }
  else {
    const int shortW = pagePrimary[selected], longW = pageSecondary[selected];
    const int shown = showLong && longW >= 0 ? longW : shortW, other = shown == shortW ? longW : shortW;
    if (!strcmp(windows[shortW].bucket, "claude")) drawVinyl(shortW, longW, shown, other);
    else drawChrono(shortW, longW, shown, windows[shortW].bucket);
  }
  if (labelOnly) {
    // 这块 AMOLED 的驱动要求 x 和宽度都是偶数，不然整帧被悄悄丢掉（257 宽就是这么丢的）
    M5.Display.setClipRect((cx - 128) & ~1, cy - 128, 258, 258);
    canvas.pushSprite(0, 0);
    M5.Display.clearClipRect();
  } else {
    canvas.pushSprite(0, 0);
    lastFullDraw = millis();
  }
  ++framesThisSecond;
  if (millis() - frameCountStart >= 1000) { fps = framesThisSecond; framesThisSecond = 0; frameCountStart = millis(); }
  lastDraw = millis();
  dirty = false;
}
static void haptic(int pattern) {
  if (pattern && faceDown) return;  // 扣着的时候不震
  buzzPattern = pattern; buzzStarted = millis();
  M5.Power.setVibration(pattern ? 160 : 0);
}
static bool codexNotePending = false;
static uint32_t codexNotesPlayed = 0;
static void codexFinished() {
  if (faceDown) return;
  haptic(1);
  codexNotePending = true;
}
static void serviceCodexNote() {
  if (!codexNotePending || buzzPattern) return;
  codexNotePending = false;
  if (playPcm(codexChime, sizeof(codexChime) / sizeof(codexChime[0]), 24000)) ++codexNotesPlayed;
}
static void serviceHaptic() {
  if (!buzzPattern) return;
  uint32_t elapsed = millis() - buzzStarted;
  if (buzzPattern == 1) { if (elapsed >= 90) haptic(0); }
  else if (elapsed >= 270) haptic(0);
  else M5.Power.setVibration(elapsed < 80 || elapsed >= 190 ? 160 : 0);
}
static void emit(const char* text, size_t len) {
  if (!replyOverBle) { Serial.write((const uint8_t*)text, len); return; }
  if (!bleTx || bleLinks <= 0) return;
  const size_t chunk = max(20, (int)bleMtu - 3);
  for (size_t i = 0; i < len; i += chunk) bleTx->notify((const uint8_t*)text + i, min(chunk, len - i));
}
static void emitf(const char* format, ...) {
  char line[512];
  va_list args; va_start(args, format);
  const int n = vsnprintf(line, sizeof(line), format, args);
  va_end(args);
  if (n > 0) emit(line, min(n, (int)sizeof(line) - 1));
}
static void bleLog(const char* event, int value = 0);  // 蓝牙事件日志，定义在蓝牙回调那里
static void sendHealth(const char* type = "health") {
  emitf("{\"type\":\"%s\",\"firmware\":\"stopwatch-dial-1.0\",\"width\":%d,\"height\":%d,\"seq\":%lu,\"windows\":%d,\"selected\":%d,\"fresh\":%s,\"battery\":%d,\"uptime_ms\":%lu,\"fps\":%lu,\"codex_chimes\":%lu}\n",
    type, width, height, (unsigned long)sequence, windowCount, selected, fresh() ? "true" : "false", M5.Power.getBatteryLevel(), (unsigned long)millis(), (unsigned long)fps, (unsigned long)codexNotesPlayed);
}
static void screenshot() {
  draw();
  // Read the actual composed framebuffer; RGBColor exposes channels explicitly.
  const int step = 1, outW = width, outH = height;
  Serial.printf("{\"type\":\"screenshot\",\"width\":%d,\"height\":%d,\"format\":\"rgb888\",\"length\":%d}\n", outW, outH, outW * outH * 3);
  static uint8_t row[1536];
  for (int y = 0; y < outH; ++y) {
    for (int x = 0; x < outW; ++x) {
      auto p = canvas.readPixelRGB(x * step, y * step);
      row[x * 3] = p.R8(); row[x * 3 + 1] = p.G8(); row[x * 3 + 2] = p.B8();
    }
    Serial.write(row, outW * 3);
    delay(1);
  }
  Serial.write('\n');
}
static void handleLine(char* line) {
  cJSON* root = cJSON_Parse(line);
  if (!root) { emitf("{\"type\":\"error\",\"code\":\"invalid_json\"}\n"); return; }
  const char* type = text(root, "type", "status");
  if (!strcmp(type, "hello")) sendHealth("hello");
  else if (!strcmp(type, "snapshot")) {
    const int64_t epoch = number(root, "now", 0);
    if (epoch > 0) { hostTime = epoch; clockReceived = millis(); }
    fetchedAt = number(root, "fetched_at", 0);
    providerOk = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "provider_ok"));
    const bool wasBusy = codexBusy;
    codexBusy = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "codex_busy"));
    if (wasBusy && !codexBusy && connected()) codexFinished();  // Codex 干完了
    bridgeRunning = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "claude_running"));
    lastActive = number(root, "claude_last_active", 0);
    if (bridgeRunning) copyText(buddyMsg, sizeof(buddyMsg), text(root, "claude_msg", ""));
    noteRunning();
    cJSON* list = cJSON_GetObjectItemCaseSensitive(root, "windows");
    if (cJSON_IsArray(list)) {
      windowCount = min(8, cJSON_GetArraySize(list));
      for (int i = 0; i < windowCount; ++i) {
        cJSON* w = cJSON_GetArrayItem(list, i);
        windows[i].used = number(w, "used", NAN);
        windows[i].minutes = number(w, "minutes", 0);
        windows[i].reset = number(w, "reset", 0);
        copyText(windows[i].bucket, sizeof(windows[i].bucket), text(w, "bucket", "codex"));
      }
      buildPages();
    }
    lastContact = millis(); everConnected = true;
    sequence = number(root, "seq", 0);
    dirty = true;
    draw();
    sendHealth("ack");
  } else if (!strcmp(type, "status")) {
    copyText(agent, sizeof(agent), text(root, "agent", "codex"), true);
    copyText(state, sizeof(state), text(root, "state", "idle"), true);
    copyText(note, sizeof(note), text(root, "text", ""));
    const uint32_t event = number(root, "event", 0);
    if (!event || event != lastEvent) {
      if (!strcmp(state, "DONE")) {
        if (!strcmp(agent, "CODEX") || !strcmp(agent, "ASTRA") || !strcmp(agent, "SOL") || !strcmp(agent, "TERRA")) codexFinished();
        else haptic(1);
      }
      else if (!strcmp(state, "ERROR")) haptic(2);
    }
    lastEvent = event;
    statusPage = true; statusUntil = millis() + 12000;
    lastInteraction = millis();
    dirty = true; draw(); sendHealth("status_ack");
  } else if (!strcmp(type, "view")) {
    selected = max(0, min(max(0, pageCount - 1), (int)number(root, "index", 0)));
    statusPage = false; dirty = true; draw(); sendHealth("view_ack");
  } else if (!strcmp(type, "pcm_begin")) {  // 试听：先报大小，再一段段传 base64，最后 pcm_play
    const size_t bytes = number(root, "bytes", 0);
    free(pcmBuf); pcmBuf = nullptr; pcmLen = 0; pcmCap = 0;
    if (bytes > 0 && bytes <= 2 * 1024 * 1024) { pcmBuf = (uint8_t*)heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM); pcmCap = pcmBuf ? bytes : 0; }
    emitf("{\"type\":\"pcm_ack\",\"n\":%u,\"cap\":%u}\n", (unsigned)pcmLen, (unsigned)pcmCap);
  } else if (!strcmp(type, "pcm_chunk")) {
    const char* d = text(root, "d", "");
    size_t out = 0;
    if (pcmBuf && !mbedtls_base64_decode(pcmBuf + pcmLen, pcmCap - pcmLen, &out, (const unsigned char*)d, strlen(d))) pcmLen += out;
    emitf("{\"type\":\"pcm_ack\",\"n\":%u,\"cap\":%u}\n", (unsigned)pcmLen, (unsigned)pcmCap);
  } else if (!strcmp(type, "pcm_play")) {
    const int volume = number(root, "volume", -1);
    if (volume >= 0 && volume <= 255) M5.Speaker.setVolume(volume);
    if (pcmBuf && pcmLen) playPcm((const int16_t*)pcmBuf, pcmLen / 2, number(root, "rate", 24000));
    emitf("{\"type\":\"pcm_ack\",\"n\":%u,\"cap\":%u}\n", (unsigned)pcmLen, (unsigned)pcmCap);
  } else if (!strcmp(type, "panel_probe")) {  // 诊断：从屏幕显存读几个点，对照内存画布
    const int pts[][2] = {{cx, cy}, {cx, 40}, {40, cy}, {cx + 150, cy}};
    for (auto& p : pts) {
      const uint16_t panel = M5.Display.readPixel(p[0], p[1]), mem = canvas.readPixel(p[0], p[1]);
      emitf("{\"type\":\"panel_probe\",\"x\":%d,\"y\":%d,\"panel\":%u,\"canvas\":%u}\n", p[0], p[1], panel, mem);
    }
  } else if (!strcmp(type, "panel_init")) {  // 诊断 / 自救：重新初始化屏幕
    M5.Display.init();
    M5.Display.setBrightness(brightnesses[brightnessIndex]);
    dirty = true; lastFullDraw = 0;
    emitf("{\"type\":\"panel_init_ack\"}\n");
  } else if (!strcmp(type, "unpair")) {
    NimBLEDevice::deleteAllBonds(); bleLog("bonds_cleared");
    sendHealth("unpair_ack");
  } else if (!strcmp(type, "spin")) {
    spinTest = number(root, "on", 0) != 0;
    sendHealth("spin_ack");
  } else if (!strcmp(type, "play")) {  // 试听：{"type":"play","sound":"done6d","volume":128}
    const char* name = text(root, "sound", "daisy_c");
    const int volume = number(root, "volume", -1);
    if (volume >= 0 && volume <= 255) M5.Speaker.setVolume(volume);
    const Chime all[] = {doneChimes[0], doneChimes[1], doneChimes[2], {snd_ask, sizeof(snd_ask)}};
    const char* names[] = {"daisy_a", "daisy_c", "daisy_d", "ask"};
    for (int i = 0; i < 4; ++i) if (!strcmp(name, names[i])) chime(all[i]);
    sendHealth("play_ack");
  } else if (!strcmp(type, "screenshot") && !replyOverBle) screenshot();  // 截图量太大，只走 USB
  else if (!strcmp(type, "health")) sendHealth();
  cJSON_Delete(root);
}
// 蓝牙回调跑在协议栈自己的任务里，直接打串口会插进截图的二进制流；先排队，loop 里再打
static char bleEvents[8][96];
static volatile uint8_t bleEventHead = 0, bleEventTail = 0;
static void bleLog(const char* event, int value) {
  const uint8_t next = (bleEventHead + 1) % 8;
  if (next == bleEventTail) return;
  snprintf(bleEvents[bleEventHead], sizeof(bleEvents[0]), "{\"type\":\"ble\",\"event\":\"%s\",\"value\":%d,\"links\":%d,\"ms\":%lu}\n",
           event, value, (int)bleLinks, (unsigned long)millis());
  bleEventHead = next;
}
static void flushBleLog() {
  while (bleEventTail != bleEventHead) { Serial.print(bleEvents[bleEventTail]); bleEventTail = (bleEventTail + 1) % 8; }
}
class RingWriter : public NimBLECharacteristicCallbacks {
 public:
  explicit RingWriter(Ring& r) : ring(r) {}
  void onWrite(NimBLECharacteristic* c, NimBLEConnInfo&) override {
    NimBLEAttValue v = c->getValue();
    ring.push(v.data(), v.length());
  }

 private:
  Ring& ring;
};
static RingWriter dialRx(dialRing), nusRx(nusRing);
class DialServer : public NimBLEServerCallbacks {
  void onConnect(NimBLEServer*, NimBLEConnInfo& info) override {
    ++bleLinks;
    bleLog("connect", info.getConnHandle());
    NimBLEDevice::startSecurity(info.getConnHandle());
    NimBLEDevice::startAdvertising();  // 桌面版连着时也继续广播，桥接才扫得到
  }
  void onDisconnect(NimBLEServer*, NimBLEConnInfo&, int reason) override {
    if (bleLinks > 0) --bleLinks;
    bleLog("disconnect", reason);
    pairing = false;
    NimBLEDevice::startAdvertising();
  }
  void onMTUChange(uint16_t mtu, NimBLEConnInfo&) override { bleMtu = mtu; }
  uint32_t onPassKeyDisplay() override {
    passkey = esp_random() % 1000000;
    pairing = true;
    bleLog("passkey");
    return passkey;
  }
  void onAuthenticationComplete(NimBLEConnInfo& info) override {
    pairing = false;
    encrypted = info.isEncrypted();
    bleLog(encrypted ? "encrypted" : "auth_failed", info.isBonded());
  }
} dialServer;
static void nusSend(const char* format, ...) {
  if (!nusTx) return;
  char line[512];
  va_list args; va_start(args, format);
  const int n = vsnprintf(line, sizeof(line), format, args);
  va_end(args);
  if (n <= 0) return;
  const size_t len = min(n, (int)sizeof(line) - 1), chunk = max(20, (int)bleMtu - 3);
  for (size_t i = 0; i < len; i += chunk) nusTx->notify((const uint8_t*)line + i, min(chunk, len - i));
}
static void copyField(char* dest, size_t capacity, cJSON* object, const char* key) {
  copyText(dest, capacity, text(object, key, ""));
}
static void handleBuddy(char* line) {
  cJSON* root = cJSON_Parse(line);
  if (!root) return;
  const char* cmd = text(root, "cmd", nullptr);
  if (cmd) {
    if (!strcmp(cmd, "status")) {
      const bool usb = onUsb;
      nusSend("{\"ack\":\"status\",\"ok\":true,\"n\":0,\"data\":{\"name\":\"Claude Dial\",\"sec\":%s,"
              "\"bat\":{\"pct\":%d,\"mV\":%d,\"usb\":%s},\"sys\":{\"up\":%lu,\"heap\":%u},"
              "\"stats\":{\"appr\":%u,\"deny\":%u}}}\n",
              encrypted ? "true" : "false", M5.Power.getBatteryLevel(), M5.Power.getBatteryVoltage(),
              usb ? "true" : "false", (unsigned long)(millis() / 1000), (unsigned)ESP.getFreeHeap(), approvals, denials);
    } else if (!strcmp(cmd, "name") || !strcmp(cmd, "owner")) {
      nusSend("{\"ack\":\"%s\",\"ok\":true,\"n\":0}\n", cmd);
    } else if (!strcmp(cmd, "unpair")) {
      NimBLEDevice::deleteAllBonds();
      nusSend("{\"ack\":\"unpair\",\"ok\":true,\"n\":0}\n");
    }
    // 推送角色包（char_begin 等）先不接：不回应，桌面版会超时并报失败，这是协议里拒绝的方式
    cJSON_Delete(root);
    return;
  }
  cJSON* clock = cJSON_GetObjectItemCaseSensitive(root, "time");
  if (cJSON_IsArray(clock) && !hostTime) {
    cJSON* epoch = cJSON_GetArrayItem(clock, 0);
    if (cJSON_IsNumber(epoch)) { hostTime = epoch->valuedouble; clockReceived = millis(); }
  }
  if (cJSON_GetObjectItemCaseSensitive(root, "total")) {
    buddyRunning = number(root, "running", 0);
    buddyLastMs = millis();
    if (!bridgeRunning) copyText(buddyMsg, sizeof(buddyMsg), text(root, "msg", ""));
    noteRunning();
    cJSON* prompt = cJSON_GetObjectItemCaseSensitive(root, "prompt");
    const char* id = cJSON_IsObject(prompt) ? text(prompt, "id", "") : "";
    if (*id && strcmp(id, promptId)) {
      copyText(promptId, sizeof(promptId), id);
      copyField(promptTool, sizeof(promptTool), prompt, "tool");
      copyField(promptHint, sizeof(promptHint), prompt, "hint");
      promptShown = true; decidedUntil = 0; promptAt = millis();
      haptic(2); lastInteraction = millis();
      chime({snd_ask, sizeof(snd_ask)});
    } else if (!*id && promptShown) {
      promptShown = false; promptId[0] = 0;  // 在电脑上答过了
    }
    dirty = true;
  }
  cJSON_Delete(root);
}
static void noteRunning() {
  const bool now = claudeRunning();
  if (wasRunning && !now) {  // 我说完了：震一下、放一段、Clawd 蹦
    haptic(1); lastInteraction = millis();
    chime(doneChimes[esp_random() % (sizeof(doneChimes) / sizeof(doneChimes[0]))]);
    celebrateUntil = millis() + 3000;
  }
  wasRunning = now;
  dirty = true;
}
static void decide(bool allow) {
  nusSend("{\"cmd\":\"permission\",\"id\":\"%s\",\"decision\":\"%s\"}\n", promptId, allow ? "once" : "deny");
  allow ? ++approvals : ++denials;
  if (allow && millis() - promptAt < 5000) heartUntil = millis() + 2500;
  snprintf(decided, sizeof(decided), "%s", allow ? "allowed" : "denied");
  decidedUntil = millis() + 1500;
  promptShown = false;  // 留着 promptId，同一个请求的快照再来也不重新弹
  dirty = true;
}
static void startBle() {
  NimBLEDevice::init("Claude Dial");
  NimBLEDevice::setPower(3);
  NimBLEDevice::setMTU(247);
  // 能批准操作的那条要加密：绑定 + 防中间人 + 安全连接，表只能显示，配对码由表出、Mac 上输
  NimBLEDevice::setSecurityAuth(true, true, true);
  NimBLEDevice::setSecurityIOCap(BLE_HS_IO_DISPLAY_ONLY);
  NimBLEServer* server = NimBLEDevice::createServer();
  server->setCallbacks(&dialServer);
  NimBLEService* service = server->createService(DIAL_SERVICE);
  service->createCharacteristic(DIAL_RX, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR)->setCallbacks(&dialRx);
  bleTx = service->createCharacteristic(DIAL_TX, NIMBLE_PROPERTY::NOTIFY);
  NimBLEService* nus = server->createService(NUS_SERVICE);
  nus->createCharacteristic(NUS_RX, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR | NIMBLE_PROPERTY::WRITE_ENC)->setCallbacks(&nusRx);
  nusTx = nus->createCharacteristic(NUS_TX, NIMBLE_PROPERTY::NOTIFY | NIMBLE_PROPERTY::READ_ENC);
  server->start();
  // 128 位的服务号放广播（桌面版认 NUS），名字放扫描回应；桥接按名字找
  NimBLEAdvertisementData adv, scan;
  adv.setFlags(BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP);
  adv.addServiceUUID(NimBLEUUID(NUS_SERVICE));
  scan.setName("Claude Dial");
  NimBLEAdvertising* advertising = NimBLEDevice::getAdvertising();
  advertising->setAdvertisementData(adv);
  advertising->setScanResponseData(scan);
  advertising->start();
}
static void feed(LineReader& r, char c, bool ble) {
  if (c == '\n') {
    if (!r.discard && r.size) { r.buf[r.size] = 0; replyOverBle = ble; handleLine(r.buf); }
    r.size = 0; r.discard = false;
  } else if (c != '\r' && !r.discard) {
    if (r.size + 1 < sizeof(r.buf)) r.buf[r.size++] = c;
    else { r.size = 0; r.discard = true; }
  }
}
// 碰了一下：暗着就只负责亮起来，返回 true 表示这一下被“叫醒”用掉了
static bool wake() {
  if (faceDown) return false;
  lastInteraction = millis();
  if (!dimmed) return false;
  dimmed = false;
  M5.Display.setBrightness(brightnesses[brightnessIndex]);
  return true;
}
static void manageMotion() {
  if (millis() - lastImu < 50) return;
  lastImu = millis();
  float ax, ay, az;
  if (!M5.Imu.getAccel(&ax, &ay, &az)) return;
  // 翻面要稳 1.2 秒才算，免得拿起来晃一下就误判
  const bool down = az < -0.75f;
  if (down == faceDown) flipSince = 0;
  else if (!flipSince) flipSince = millis();
  else if (millis() - flipSince > 1200) {
    flipSince = 0;
    faceDown = down;
    if (faceDown) { M5.Speaker.stop(); haptic(0); M5.Display.setBrightness(0); }
    else { dimmed = true; wake(); dirty = true; }
  }
  // 拿起来：整体加速度偏离 1g，或者倾斜角明显变了
  const float g = sqrtf(ax * ax + ay * ay + az * az);
  if (g > 2.2f) dizzyUntil = millis() + 2500;  // 用力晃
  if (dimmed && !faceDown && (fabsf(g - 1) > 0.15f || fabsf(az - restAz) > 0.2f)) wake();
  restAz += (az - restAz) * 0.05f;
}
static void managePower() {
  if (millis() - lastPowerCheck >= 2000) {
    lastPowerCheck = millis();
    onUsb = M5.Power.getVBUSVoltage() > 4000;
  }
  if (faceDown) return;
  if (onUsb) { if (dimmed) wake(); return; }
  if (!dimmed && millis() - lastInteraction > 30000) {
    dimmed = true;
    M5.Display.setBrightness(12);
  }
  if (dimmed && millis() - lastInteraction < 1000) wake();  // 新状态进来会刷新 lastInteraction
}
void setup() {
  auto cfg = M5.config();
  cfg.output_power = false; cfg.internal_imu = true; cfg.internal_rtc = false;
  cfg.internal_mic = false; cfg.internal_spk = true;
  M5.begin(cfg);
  M5.Display.setRotation(0);
  width = M5.Display.width(); height = M5.Display.height();
  cx = width / 2; cy = height / 2; radius = min(width, height) / 2;
  canvas.setColorDepth(16); canvas.setPsram(true);
  if (!canvas.createSprite(width, height)) { M5.Display.fillScreen(TFT_RED); while (true) delay(100); }
  CREAM = canvas.color565(239, 233, 216); MINT = canvas.color565(155, 209, 185);
  APRICOT = canvas.color565(221, 170, 128); MUTED = canvas.color565(113, 124, 120);
  TRACK = canvas.color565(28, 37, 33); CORAL = canvas.color565(225, 117, 105);
  const uint8_t* fontArrays[] = {font_num, font_mid, font_name, font_small, font_state, font_text};
  lgfx::VLWfont* fonts[] = {&fontNum, &fontMid, &fontName, &fontSmall, &fontState, &fontText};
  for (int i = 0; i < 6; ++i) { fontData[i].set(fontArrays[i]); fonts[i]->loadFont(&fontData[i]); }
  M5.Display.setBrightness(brightnesses[brightnessIndex]);
  Serial.setRxBufferSize(4096);
  Serial.setTxBufferSize(8192);
  Serial.begin(115200);
  startBle();
  M5.Speaker.setVolume(210);  // 功放不在这里开，要放声音时才开  // 235 有个高音会破，210 刚好
  labelFace.setColorDepth(16); labelFace.setPsram(true);
  if (width == 468) labelFace.createSprite(257, 257);
  lastInteraction = millis();
  draw();
  delay(400); sendHealth("boot");
}
void loop() {
  M5.update(); serviceHaptic();
  while (Serial.available()) feed(serialReader, Serial.read(), false);
  for (char c; dialRing.pop(c);) feed(bleReader, c, true);
  for (char c; nusRing.pop(c);) {
    LineReader& r = nusReader;
    if (c == '\n') { if (!r.discard && r.size) { r.buf[r.size] = 0; handleBuddy(r.buf); } r.size = 0; r.discard = false; }
    else if (c != '\r' && !r.discard) { if (r.size + 1 < sizeof(r.buf)) r.buf[r.size++] = c; else { r.size = 0; r.discard = true; } }
  }
  flushBleLog();
  if (M5.Speaker.isRunning() && !M5.Speaker.isPlaying() && millis() - speakerOnSince > 300) M5.Speaker.end();
  manageMotion();
  serviceCodexNote();
  managePower();
  if (M5.BtnB.pressedFor(3000) && !bondsCleared) {
    bondsCleared = true;
    NimBLEDevice::deleteAllBonds(); bleLog("bonds_cleared");
    haptic(2);
  }
  if (M5.BtnB.wasReleased()) bondsCleared = false;
  if (promptShown && (M5.BtnA.wasPressed() || M5.BtnB.wasPressed())) {
    wake();
    decide(M5.BtnA.wasPressed());  // 黄键允许一次，蓝键拒绝；屏幕点不算，免得误触
  } else if ((M5.BtnA.wasPressed() || M5.BtnB.wasPressed()) && wake()) {
    // 暗着的时候按键只是把它叫醒
  } else if (M5.BtnA.wasPressed()) {
    if (pageCount) selected = (selected + 1) % pageCount;
    statusPage = false; dirty = true;
  }
  else if (M5.BtnB.wasPressed()) {
    brightnessIndex = (brightnessIndex + 1) % 3;
    M5.Display.setBrightness(brightnesses[brightnessIndex]);
  }
  if (M5.Touch.getCount() && !promptShown) {
    auto t = M5.Touch.getDetail(0);
    if ((t.wasClicked() || t.wasFlicked()) && wake()) {}  // 暗着时点一下只是亮起来
    else
    // 往左滑去右边那页（Claude），往右滑回来；轻点一下换 5 小时 / 本周
    if (t.wasFlicked() && abs(t.distanceX()) > 40 && pageCount) {
      selected = t.distanceX() < 0 ? min(pageCount - 1, selected + 1) : max(0, selected - 1);
      statusPage = false; dirty = true;
    } else if (t.wasClicked() && pageCount && pagePrimary[selected] < 0) {
      heartUntil = millis() + 2500;  // 点 Clawd 一下
      dirty = true;
    } else if (t.wasClicked() && pageCount) {
      showLong = !showLong;
      statusPage = false; dirty = true;
    }
  }
  if (statusPage && (int32_t)(millis() - statusUntil) >= 0) { statusPage = false; dirty = true; }
  const bool clawdUp = pageCount && pagePrimary[selected] < 0;
  const bool vinylUp = pageCount && !clawdUp && !strcmp(windows[pagePrimary[selected]].bucket, "claude");
  const bool spinFrames = spinning() && vinylUp && !pairing && !promptShown && !statusPage;
  const uint32_t frame = pairing || spinFrames ? 16 : clawdUp && !statusPage && !promptShown ? 100 : 1000;
  if (decidedUntil && (int32_t)(millis() - decidedUntil) >= 0) { decidedUntil = 0; dirty = true; }
  if (faceDown) { delay(3); return; }  // 扣着：不画，省电
  if (dirty || millis() - lastDraw >= frame) {
    // 转动时：整屏 10 秒画一次（弧），字每秒排一次（倒计时），其余帧只转标签
    labelOnly = spinFrames && !dirty && millis() - lastFullDraw < 10000;
    refreshText = labelOnly && millis() - lastTextRefresh >= 5000;  // 转着的字读不清，5 秒排一次就够
    draw();
  }
  delay(3);
}
