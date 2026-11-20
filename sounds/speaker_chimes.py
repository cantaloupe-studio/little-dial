"""给表上那颗小喇叭写的提示音：一次只响一个音，音落在 600–1500 Hz，几乎是纯音，不加混响。"""
import numpy as np
from scipy.io import wavfile
from scipy.signal import butter, sosfiltfilt

SR = 24000
hz = lambda n: 440 * 2 ** ((n - 69) / 12)
def t_axis(d): return np.arange(int(d * SR)) / SR

def music_box(n, dur=1.2):
    """八音盒：基音 + 一点点 3 倍、6 倍泛音，泛音比基音先消失。"""
    t, f = t_axis(dur), hz(n)
    x = np.sin(2*np.pi*f*t) + 0.18*np.sin(2*np.pi*3*f*t)*np.exp(-t/0.08) + 0.06*np.sin(2*np.pi*6*f*t)*np.exp(-t/0.03)
    return x * np.clip(t/0.002, 0, 1) * np.exp(-t/0.45)

def marimba(n, dur=0.9):
    """软槌木琴：基音 + 4 倍泛音一闪就没。"""
    t, f = t_axis(dur), hz(n)
    x = np.sin(2*np.pi*f*t) + 0.3*np.sin(2*np.pi*4*f*t)*np.exp(-t/0.02)
    return x * np.clip(t/0.004, 0, 1) * np.exp(-t/0.22)

def kalimba(n, dur=1.0):
    """拇指琴：不和谐的 5.4 倍泛音给出金属片的味道，很快熄灭。"""
    t, f = t_axis(dur), hz(n)
    x = np.sin(2*np.pi*f*t) + 0.25*np.sin(2*np.pi*5.4*f*t)*np.exp(-t/0.025)
    return x * np.clip(t/0.003, 0, 1) * np.exp(-t/0.3)

def ocarina(n, dur=0.5):
    """陶笛：起音慢一点、带一点颤音，几乎是纯音，像吹出来的气。"""
    t, f = t_axis(dur), hz(n)
    vib = 1 + 0.004*np.sin(2*np.pi*5*t)*np.clip(t/0.15, 0, 1)
    x = np.sin(2*np.pi*f*vib*t) + 0.08*np.sin(2*np.pi*2*f*t)
    return x * np.clip(t/0.04, 0, 1) * np.clip((dur - t)/0.08, 0, 1)

def line(notes, voice, tail=0.5):
    """notes: [(起始秒, 音高, 力度[, 时长])]，单声部，前一个音被下一个音接过去（不叠加超过两个）。"""
    end = max(s + (d[0] if d else 1.2) for s, n, v, *d in notes) + tail
    out = np.zeros(int(end * SR))
    for s, n, v, *d in notes:
        x = v * voice(n, *d)
        i = int(s * SR); seg = out[i:i + len(x)]; seg += x[:len(seg)]
    return out

def save(name, x):
    x = sosfiltfilt(butter(2, 400, "highpass", fs=SR, output="sos"), x)  # 小喇叭推不动的低频不送
    loud = np.nonzero(np.abs(x) > np.abs(x).max() * 10 ** (-40 / 20))[0]; x = x[:loud[-1] + 1]
    f = int(0.02 * SR); x[-f:] *= np.linspace(1, 0, f)
    x = x / np.abs(x).max() * 0.2
    wavfile.write(f"{name}.wav", SR, (x * 32767).astype(np.int16)); print(name, f"{len(x)/SR:.1f}s")

# 1 八音盒：lili 的那句 A B C — B A E（升两个八度落在小喇叭的甜区里）
save("1-musicbox", line([(0, 81, .8), (.16, 83, .75), (.32, 84, .8), (.9, 83, .7), (1.15, 81, .7), (1.4, 88, .75, 1.6)], music_box))
# 2 木琴：两个音往上一跳落地（G5 → C6），干完了
save("2-marimba", line([(0, 79, .9), (.14, 84, 1.0)], marimba))
# 3 拇指琴：D 小调五声往上走四步
save("3-kalimba", line([(0, 74, .8), (.11, 77, .75), (.22, 81, .8), (.33, 84, .85)], kalimba))
# 4 陶笛：三个音像吹口哨（E5 → G5 → C6）
save("4-ocarina", line([(0, 76, .8, .22), (.2, 79, .8, .22), (.4, 84, .9, .55)], ocarina, tail=0.1))
# 5 八音盒短版：只要「好了」两个音，大六度往上（G5 → E6），done3 的小喇叭版
save("5-musicbox-short", line([(0, 79, .8), (.2, 88, .8, 1.4)], music_box))

# Daisy Bell（Harry Dacre，1892，公共领域）：HAL 9000 唱的那首。3/4 拍，原调 C 大调，
# 升四度到 F 大调让最低音落在 C5，整句在 C5–C6 之间。一拍 0.16 秒，轻快一点。
BEAT = 0.16
def daisy(notes, voice, last=None):
    t, out = 0.0, []
    for n, beats in notes:
        out.append((t, n, .8) + ((last,) if last and (n, beats) == notes[-1] else ()))
        t += beats * BEAT
    return line(out, voice)
DAISY_DAISY = [(84, 3), (81, 3), (77, 3), (72, 3)]                    # Dai-sy, Dai-sy
ANSWER_DO = [(74, 1), (76, 1), (77, 1), (74, 2), (77, 1), (72, 6)]     # give me your an-swer do
save("6-daisy-tiny", daisy(DAISY_DAISY, music_box, 1.6))
save("7-daisy-line", daisy(DAISY_DAISY + ANSWER_DO, music_box, 1.8))
save("8-daisy-kalimba", daisy(DAISY_DAISY + ANSWER_DO, kalimba, 1.4))

# 变体：都用八音盒（拇指琴那个 5.4 倍泛音落在 5–6 kHz，小喇叭会跟着抖出滋滋声）
FAST = 0.12
def phrase(notes, beat, last=1.6):
    t, out = 0.0, []
    for i, (n, beats) in enumerate(notes):
        out.append((t, n, .8) + ((last,) if i == len(notes) - 1 else ()))
        t += beats * beat
    return line(out, music_box)
HALF_CRAZY = [(79, 3), (84, 3), (81, 3), (77, 3), (74, 1), (76, 1), (77, 1), (79, 2), (81, 1), (79, 6)]  # I'm half cra-zy, all for the love of you（记不太准）
# 说完了
save("A-daisy-daisy-fast", phrase(DAISY_DAISY, FAST))
save("B-daisy", phrase(DAISY_DAISY[:2], FAST))
save("C-answer-do", phrase(ANSWER_DO, BEAT, 1.8))
save("D-half-crazy", phrase(HALF_CRAZY, BEAT, 1.8))
# 开始干活
save("E-start-up", phrase([(72, 1), (77, 1), (81, 1), (84, 2)], 0.09, 1.0))
save("F-start-give-me", phrase([(74, 1), (76, 1), (77, 2)], 0.1, 0.9))
