# 小圆表完整版源码

对应公众号教程《我开源了一个基于 StopWatch 的 Claude/Codex 额度计时器》，仓库 cantaloupe-studio/little-dial，M5Stack StopWatch C152 + Mac。

```
bridge/          Mac 上的桥接：读 Codex 额度、读 Claude 状态，经 USB 或蓝牙发给表
  usage_probe.py   只用标准库，先确认能读到 Codex 额度
  bridge.py        依赖 pyserial、bleak；启动必须带 --serial-number
  test_bridge.py   python -m unittest discover -s bridge -p 'test_*.py'
firmware/
  stopwatch_validate/   硬件验证程序（MIT，来自参考仓库）
  stopwatch_dashboard/  表盘固件：计时表 / 黑胶 / Clawd 三页
    codex_chime.h       Codex 干完活时响的「晚安木琴」（Codex 自己写的）
design/
  make_assets.py   生成 firmware/stopwatch_dashboard/assets.h（底图、字体、提示音）
  bg-*.png, bg.html  底图和画它的网页
sounds/          表上的提示音：Daisy Bell 三句 + 一声木琴（speaker_chimes.py 合成）
mods/            Claude Code 插件 dial-feed + 本地 marketplace
launchd/         开机自启模板
capture.py       不拉 DTR/RTS 的串口监视
```

## 没有放进来的东西

- **assets.h**：里面嵌了 Iowan Old Style 字体，那是 macOS 自带的苹果字体，不能分发。每台 Mac 都有，运行 `design/make_assets.py` 会从你自己的系统里取。
- 任何账号凭据、设备序列号、Flash 备份、运行日志。

## 依赖

- Arduino CLI；板卡 m5stack:esp32@3.3.8；库 M5Unified@0.2.19、M5GFX@0.2.26、NimBLE-Arduino@2.5.2
- 桥接：pyserial、bleak
- 生成素材：numpy、scipy、pillow

板卡参数（PSRAM 一定选 OPI）：

```
m5stack:esp32:m5stack_stopwatch:USBMode=hwcdc,CDCOnBoot=cdc,FlashMode=qio,FlashSize=16M,PSRAM=opi,PartitionScheme=app3M_fat9M_16MB
```

## 说明

Clawd 是 Anthropic 的吉祥物，Claude 和 Clawd 是 Anthropic 的商标。这里的像素 Clawd 是照 Claude Code 欢迎页的方块字自己拆的，本项目和 Anthropic 没有关系。提示音是我们自己写的，随便用。
