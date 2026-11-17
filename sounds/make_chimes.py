# Miles 给 Claude Code 写的提示音。运行一次重新生成全部 wav。
import numpy as np
from scipy.io import wavfile
from scipy.signal import fftconvolve
from pathlib import Path

SR = 44100
OUT = Path(__file__).parent
rng = np.random.default_rng(7)

def hz(n):  # MIDI 音高 -> 频率
    return 440 * 2 ** ((n - 69) / 12)

def t_axis(dur):
    return np.arange(int(dur * SR)) / SR

def env(t, attack, decay):
    a = np.clip(t / attack, 0, 1)
    return a * np.exp(-t / decay)

def glass(n, dur=1.6, vel=1.0):
    """FM 玻璃铃：调制比 3.5，亮度随时间收掉。"""
    t, f = t_axis(dur), hz(n)
    idx = 2.2 * np.exp(-t / 0.25)
    sig = np.sin(2*np.pi*f*t + idx*np.sin(2*np.pi*3.5*f*t))
    return vel * sig * env(t, 0.003, 0.45)

def rhodes(n, dur=2.2, vel=1.0):
    """电钢琴：1:1 调制，轻轻的槌击声和颤音。"""
    t, f = t_axis(dur), hz(n)
    idx = 1.3 * np.exp(-t / 0.18)
    body = np.sin(2*np.pi*f*t + idx*np.sin(2*np.pi*f*t))
    tine = 0.25 * np.sin(2*np.pi*f*7.1*t) * np.exp(-t / 0.03)
    trem = 1 + 0.06 * np.sin(2*np.pi*4.5*t)
    return vel * (body + tine) * trem * env(t, 0.004, 0.7)

def kalimba(n, dur=1.3, vel=1.0):
    """拇指琴：基音加 2.76 倍的不和谐泛音，泛音很快熄灭。"""
    t, f = t_axis(dur), hz(n)
    sig = np.sin(2*np.pi*f*t) + 0.45*np.sin(2*np.pi*2.76*f*t)*np.exp(-t/0.06)
    sig += 0.15*np.sin(2*np.pi*5.4*f*t)*np.exp(-t/0.02)
    return vel * sig * env(t, 0.002, 0.32)

def sequence(events, voice, tail=1.0):
    """events: [(起始秒, 音高, 力度, 声像 -1..1)]"""
    length = max(s for s, *_ in events) + tail + 1.0
    out = np.zeros((int(length * SR), 2))
    for start, n, vel, pan in events:
        note = voice(n, vel=vel)
        i = int(start * SR)
        seg = out[i:i+len(note)]
        note = note[:len(seg)]
        seg[:, 0] += note * np.sqrt((1 - pan) / 2)
        seg[:, 1] += note * np.sqrt((1 + pan) / 2)
    return out

def room(x, size=0.9, wet=0.22):
    """小房间混响：衰减噪声当冲激响应，左右各一条。"""
    t = t_axis(size)
    ir = [rng.standard_normal(len(t)) * np.exp(-t / (size / 5)) for _ in range(2)]
    w = np.stack([fftconvolve(x[:, c], ir[c])[:len(x)] for c in range(2)], axis=1)
    w /= np.abs(w).max() + 1e-9
    return x / (np.abs(x).max() + 1e-9) * (1 - wet) + w * wet

def save(name, x):
    x = room(x)
    nz = np.nonzero(np.abs(x).max(axis=1) > 1e-4)[0]
    x = x[: nz[-1] + 1]
    fade = min(len(x), int(0.05 * SR))
    x[-fade:] *= np.linspace(1, 0, fade)[:, None]
    x = x / np.abs(x).max() * 0.7
    wavfile.write(OUT / f"{name}.wav", SR, (x * 32767).astype(np.int16))
    print(f"{name}.wav  {len(x)/SR:.2f}s")

# 回完了（Stop）：三个候选
save("dew",    sequence([(0, 79, 0.9, -0.3), (0.13, 86, 0.8, 0.3)], glass))               # 露珠：G5 往上一个五度到 D6
save("maj9",   sequence([(i*0.045, n, 0.85 - i*0.08, -0.4 + i*0.2)                        # 和弦：F 大九，琶音滚上去
                         for i, n in enumerate([65, 69, 72, 76, 79])], rhodes))
save("kalimba", sequence([(0, 76, 0.9, -0.2), (0.09, 80, 0.8, 0), (0.18, 83, 0.85, 0.2)], kalimba))  # 拇指琴：E 大三和弦往上

# 要你看一眼（Notification）：往下走、叩两下，和“回完了”分得开
save("knock",  sequence([(0, 86, 0.9, 0.2), (0.16, 81, 0.8, -0.2),
                         (0.42, 86, 0.6, 0.2), (0.58, 81, 0.55, -0.2)], glass))

# 卡住了要问你（AskUserQuestion）：同一台电钢琴，往上挑、停在没解决的音上，像一句“嗯？”
save("ask",    sequence([(0, 72, 0.8, -0.2), (0.11, 77, 0.75, 0.1), (0.22, 79, 0.7, 0.3)], rhodes))

# ask 的候选，并排听
def hum(n, dur=0.9, vel=1.0):
    """会滑音的圆音：音高从下往上挑半个四度，像人说“嗯？”。"""
    t = t_axis(dur)
    f = hz(n) * 2 ** ((5 / 12) * np.clip(t / 0.22, 0, 1) ** 2)
    ph = 2 * np.pi * np.cumsum(f) / SR
    sig = np.sin(ph) + 0.2 * np.sin(2 * ph)
    return vel * sig * env(t, 0.02, 0.35)

save("ask2", sequence([(0, 81, 0.85, -0.2), (0.15, 86, 0.8, 0.2)], glass))                        # 叮—咚？玻璃铃往上四度
save("ask3", sequence([(0, 79, 0.8, -0.3), (0.08, 83, 0.75, 0), (0.16, 86, 0.8, 0.3)], kalimba))  # 拇指琴三连音往上蹦
save("ask4", sequence([(0, 74, 0.9, 0)], hum))                                                    # 一声上扬的“嗯？”
save("ask5", sequence([(0, 74, 0.8, -0.3), (0.12, 77, 0.7, 0), (0.24, 80, 0.6, 0.3), (0.36, 84, 0.55, 0.4)], rhodes))  # 电钢琴减七和弦往上，悬着
save("ask6", sequence([(0, 72, 0.8, -0.3), (0.12, 74, 0.7, 0), (0.24, 79, 0.65, 0.3), (0.36, 81, 0.55, 0.4)], rhodes))  # 同样往上爬，换成挂二和弦，好奇不吓人

# knock 太尖了：降一个八度，去掉玻璃的不和谐泛音
def marimba(n, dur=1.2, vel=1.0):
    """软槌木琴：基音为主，4 倍泛音一闪就没，起音放慢一点不扎耳朵。"""
    t, f = t_axis(dur), hz(n)
    sig = np.sin(2*np.pi*f*t) + 0.25*np.sin(2*np.pi*4*f*t)*np.exp(-t/0.04)
    return vel * sig * env(t, 0.008, 0.28)

save("knock2", sequence([(0, 74, 0.8, 0.2), (0.18, 69, 0.75, -0.2),
                         (0.46, 74, 0.55, 0.2), (0.64, 69, 0.5, -0.2)], rhodes))   # 电钢琴，D5→A4
save("knock3", sequence([(0, 74, 0.85, 0.2), (0.17, 69, 0.8, -0.2),
                         (0.44, 74, 0.6, 0.2), (0.61, 69, 0.55, -0.2)], marimba))  # 木琴，像敲木门

# 回完了（Stop）第二批：换旋律，不只是变调。都落在主音或稳的音上，音区不超过 G5
R = lambda *ev: [(s, n, v, p) for s, n, v, p in ev]
save("done1", sequence(R((0, 67, .8, -.4), (.09, 69, .7, -.15), (.18, 72, .7, .15), (.30, 76, .75, .4)), rhodes))  # 五声往上走，停在大三度：好了～
save("done2", sequence(R((0, 76, .7, .3), (.08, 74, .6, .1), (.16, 72, .6, -.1), (.24, 74, .6, .1), (.38, 72, .8, -.2)), rhodes))  # 小回音：转一圈落回主音
save("done3", sequence(R((0, 67, .8, -.3), (.16, 76, .8, .3), (.16, 60, .5, 0)), rhodes))  # 往上大六度，底下垫一个低音：好啦
save("done4", sequence(R((0, 63, .6, -.3), (.05, 64, .8, -.2), (.17, 67, .75, .1), (.31, 72, .8, .3)), rhodes))  # 蓝调：从降三度滑进来
save("done5", sequence(R((0, 76, .8, .3), (.08, 74, .7, .15), (.16, 72, .7, 0), (.24, 69, .7, -.15), (.40, 72, .85, -.3)), marimba))  # 木琴往下跑，最后跳回家
save("done6", sequence(R((0, 53, .45, -.3), (0, 57, .4, -.1), (0, 60, .4, .1), (0, 64, .4, .3), (.22, 69, .75, 0), (.40, 72, .8, .2)), rhodes))  # 先一个 Fmaj7，再说一句：嗯，好了

# done6 加第四个音：在 C 之后挪一个半音
FMAJ7 = [(0, 53, .45, -.3), (0, 57, .4, -.1), (0, 60, .4, .1), (0, 64, .4, .3)]
save("done6a", sequence(FMAJ7 + [(.22, 69, .75, 0), (.40, 72, .8, .2), (.62, 71, .7, .1)], rhodes))  # 往下半音到 B：利底亚的 #11，更梦
save("done6b", sequence(FMAJ7 + [(.22, 69, .75, 0), (.40, 72, .8, .2), (.62, 73, .7, .1)], rhodes))  # 往上半音到降 D：借小调的那个音，酸一下

# done6c：B 等和弦快散了才出来。按 133 bpm 的四拍算，一小节 1.8 秒：
# 和弦在第 1 拍，A 在第 1 拍后半，C 在第 2 拍，B 落在下一小节的第 1 拍。
# 和弦要撑得住那四拍，不然 B 出来时底下已经空了，#11 的颜色就没了。
def rhodes_hold(n, dur=3.4, vel=1.0):
    t, f = t_axis(dur), hz(n)
    idx = 1.0 * np.exp(-t / 0.18)
    body = np.sin(2*np.pi*f*t + idx*np.sin(2*np.pi*f*t))
    trem = 1 + 0.06 * np.sin(2*np.pi*4.5*t)
    return vel * body * trem * env(t, 0.004, 1.5)

def mix(*parts):
    n = max(len(p) for p in parts)
    out = np.zeros((n, 2))
    for p in parts:
        out[:len(p)] += p
    return out

save("done6c", mix(sequence(FMAJ7, rhodes_hold, tail=2.4),
                   sequence([(.22, 69, .75, 0), (.40, 72, .8, .2), (1.80, 71, .62, .1)], rhodes, tail=2.2)))

# done6d：B 再往后拖到那一拍的后半拍（1.8 + 0.225 秒），懒一点；力度提上来
save("done6d", mix(sequence(FMAJ7, rhodes_hold, tail=2.6),
                   sequence([(.22, 69, .75, 0), (.40, 72, .8, .2), (2.02, 71, .9, .1)], rhodes, tail=2.4)))

# lili 往后写了两个音：ABC --- B- AE~~~~
# 拍子沿用 done6d：半拍 0.225 秒，B 还是拖在 2.02；B 占一拍，A 半拍，E 长长地拖着
def tail_line(head, e):
    return mix(sequence(FMAJ7, rhodes_hold, tail=3.6),
               sequence(head + [(2.02, 71, .9, .1), (2.47, 69, .8, -.1)], rhodes, tail=3.4),
               sequence([(2.70, e, .85, 0)], rhodes_hold, tail=3.0))
save("done6e", tail_line([(.22, 69, .75, 0), (.31, 71, .7, .1), (.40, 72, .8, .2)], 64))  # 照写：A B C 一串，E 往下落到 E4
save("done6f", tail_line([(.22, 69, .75, 0), (.40, 72, .8, .2)], 64))                       # 开头还是原来的 A C，E 往下
save("done6g", tail_line([(.22, 69, .75, 0), (.31, 71, .7, .1), (.40, 72, .8, .2)], 76))  # A B C，E 往上飞到 E5
