#!/usr/bin/env python3
"""把底图和字体转成固件能直接用的数组，写进 firmware/stopwatch_dashboard/assets.h。

底图：468×468，RGB565 大端（M5GFX 精灵的内存格式），加有序抖动免得纸面出色带。
字体：VLW（LovyanGFX 的平滑字体格式），每套只收用得到的字。
"""
import struct
from pathlib import Path
import numpy as np
from PIL import Image, ImageDraw, ImageFont

HERE = Path(__file__).parent
OUT = HERE.parent / "firmware" / "stopwatch_dashboard" / "assets.h"
IOWAN = "/System/Library/Fonts/Supplemental/Iowan Old Style.ttc"
ROMAN, ITALIC = 0, 2
ASCII = "".join(chr(c) for c in range(32, 127))

FONTS = [  # 名字, 字重, 字号, 收哪些字
    ("font_num", ROMAN, 62, "0123456789%-"),
    ("font_mid", ROMAN, 28, "0123456789%-:"),
    ("font_name", ITALIC, 26, ASCII),
    ("font_small", ROMAN, 13, ASCII + "·"),
    ("font_text", ROMAN, 18, ASCII + "·"),  # 唱片下面那三行，手表上 13 号看不清
    ("font_state", ROMAN, 36, ASCII),
]
BACKGROUNDS = [("bg_chrono", "bg-chrono.png"), ("bg_vinyl", "bg-vinyl.png")]


def vlw(path, index, size, chars):
    font = ImageFont.truetype(path, size, index=index)
    ascent, descent = font.getmetrics()
    records, bitmaps = [], []
    for ch in sorted(set(chars)):  # 字库用二分查找，必须按编码排序
        x0, y0, x1, y1 = font.getbbox(ch, anchor="ls")
        w, h = max(0, x1 - x0), max(0, y1 - y0)
        if w and h:
            img = Image.new("L", (w, h), 0)
            ImageDraw.Draw(img).text((-x0, -y0), ch, font=font, fill=255, anchor="ls")
            bitmaps.append(img.tobytes())
        else:
            bitmaps.append(b"")
        advance = round(font.getlength(ch))
        records.append(struct.pack(">7i", ord(ch), h, w, advance, -y0, x0, 0))
    header = struct.pack(">6i", len(records), 11, size, 0, ascent, descent)
    return header + b"".join(records) + b"".join(bitmaps)


def rgb565_be(png):
    a = np.asarray(Image.open(png).convert("RGB"), dtype=np.float32)
    # 4×4 Bayer 抖动：在量化前加一点有规律的噪声，渐变不出台阶
    bayer = np.array([[0, 8, 2, 10], [12, 4, 14, 6], [3, 11, 1, 9], [15, 7, 13, 5]]) / 16 - 0.5
    h, w, _ = a.shape
    d = np.tile(bayer, (h // 4 + 1, w // 4 + 1))[:h, :w]
    r = np.clip(a[..., 0] + d * 8, 0, 255).astype(np.uint16) >> 3
    g = np.clip(a[..., 1] + d * 4, 0, 255).astype(np.uint16) >> 2
    b = np.clip(a[..., 2] + d * 8, 0, 255).astype(np.uint16) >> 3
    return ((r << 11) | (g << 5) | b).astype(">u2").tobytes()


def c_array(name, data):
    rows = (", ".join(f"0x{b:02x}" for b in data[i:i + 24]) for i in range(0, len(data), 24))
    return f"static const uint8_t {name}[{len(data)}] = {{\n" + ",\n".join(rows) + "\n};\n"


SOUNDS = HERE.parent / "sounds"
# 表上的提示音：专门给小喇叭写的单声部（sounds/speaker_chimes.py 合成），已经处理好，原样放进去
CHIMES = [("snd_daisy_a", "A-daisy-daisy-fast.wav"), ("snd_daisy_c", "C-answer-do.wav"),
          ("snd_daisy_d", "D-half-crazy.wav"), ("snd_ask", "2-marimba.wav")]


def pcm(wav):
    """表上的小喇叭：24 kHz 单声道，留住电钢琴「叮」的那段高音。
    这块表的喇叭增益很高，峰值只给 0.22 才不削顶（削顶就是滋滋声）；
    250 Hz 以下小喇叭推不动，滤掉；2.5 kHz 以上推高一点，补被表壳吃掉的亮度；
    结尾 -45 dB 以下的混响尾巴剪掉，省空间。"""
    from scipy.io import wavfile
    from scipy.signal import butter, resample_poly, sosfiltfilt
    rate, x = wavfile.read(wav)
    x = x.astype(np.float32)
    if x.ndim > 1:
        x = x.mean(axis=1)
    x = resample_poly(x, PCM_RATE // 100, rate // 100)
    if rate == PCM_RATE:  # 已经是给小喇叭做好的（24 kHz、滤过、峰值压过），不再动
        return x.astype("<i2").tobytes()
    x = sosfiltfilt(butter(2, 250, "highpass", fs=PCM_RATE, output="sos"), x)
    x = x + 0.6 * sosfiltfilt(butter(2, 2500, "highpass", fs=PCM_RATE, output="sos"), x)
    loud = np.nonzero(np.abs(x) > np.abs(x).max() * 10 ** (-45 / 20))[0]
    x = x[: loud[-1] + 1]
    fade = int(0.03 * PCM_RATE)
    x[-fade:] *= np.linspace(1, 0, fade)
    x = x / (np.abs(x).max() + 1e-9) * 0.22
    return (x * 32767).astype("<i2").tobytes()


PCM_RATE = 24000


parts = ["// 由 design/make_assets.py 生成，别手改。\n#pragma once\n#include <stdint.h>\n"]
for name, png in BACKGROUNDS:
    parts.append(c_array(name, rgb565_be(HERE / png)))
for name, wav in CHIMES:
    data = pcm(SOUNDS / wav)
    parts.append(c_array(name, data))
    print(f"{name}: {len(data) // 2 / PCM_RATE:.1f}s")
for name, index, size, chars in FONTS:
    data = vlw(IOWAN, index, size, chars)
    parts.append(c_array(name, data))
    print(f"{name}: {len(data)} bytes")
OUT.write_text("\n".join(parts))
print(f"{OUT.name}: {OUT.stat().st_size // 1024} KB source")
