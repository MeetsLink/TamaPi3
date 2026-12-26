# Tama-Go 独立模拟器

这份实现由 C11 核心和离线浏览器播放器组成，目标为 640 KiB Tama-Go 镜像。项目的 ESP32-S3 游戏模块和 Web 安装器开机预览共用这个解释器。下列独立构建和测试无需启动器或旧核心。

## 试玩

用桌面 Chrome 或 Edge 打开构建产物 `Tama-Go.html`。选择自己的 640 KiB 主机 ROM。页面仅识别 SHA-256 为 `197d9aa7c5f0bea21b2f6f8d1ce53de5fee09cfba708731b5380c68dee255444` 的已验证版本。

- 按 A、B、C 或点屏幕下方的按钮。按住多个键可以组合操作，空格暂停或继续。第一次启动等房间出现后按 B 设置时间。
- 在「公仔芯片」旁点「添加文件」，可一次选中多枚独立的 .bin 文件。选择列表里的「未插入」可拔出。换芯片时游戏保持运行，中间模拟 2.5 秒拔出时间。
- 关闭页面前请导出 .tgs 存档。恢复时先加载同一 ROM 并保持原来的芯片选择。此格式仅适用于本播放器，与开发板原存档分开，不会读写 SD 卡。
- 游戏数据只保存在本机。页面暂停时游戏时钟停止，切到后台会暂停，回到页面后手动继续。

## 构建

在本目录下使用支持 wasm32 的 Clang、wasm-ld 和 Python 3 构建单文件播放器，无需安装 Web 服务或第三方脚本。

```sh
python3 player/build.py
node player/test.mjs player/out/Tama-Go.html /path/to/tamago.bin
```

第二条为可选回归，最后还可以加一个公仔文件路径。编译器可通过 `--clang` 指定。网页仅编译 interface、implementation 和 player 下的文件。WASM 无外部导入。

构建 C 库并运行不依赖游戏数据的 CPU 和外设测试。

```sh
cmake -S . -B out -DCMAKE_BUILD_TYPE=Release
cmake --build out
ctest --test-dir out --output-on-failure
```

Linux 或 WSL 可使用自己的 ROM 和公仔数据复核按秒摘要。公仔文件名应以括号中的两位编号开头。下例路径指向工作区中的原始文件，可自行调整。

```sh
for p in boot keys figures long; do
  python3 verification/replay.py out/libtg.a --standalone --profile "$p" \
    --rom ../../roms/tamago.bin --figures "../../roms/tama_go/figures rom" || exit 1
done
```

## 接入宿主

[公共接口](interface/tg.h) 以整毫秒为调用单位。使用 `malloc(tg_size())` 分配，调用 `tg_init` 上电。调用者保留主机 ROM 及当前公仔缓冲区的所有权。每次 `tg_tick` 输入低三位 A、B、C 按键掩码并输出 48 个单声道采样。通过 `tg_display` 读取最近一次锁存的 512 字节显示数据。通过 `tg_attach` 插拔公仔。存档通过 `tg_snapshot_size`、`tg_save` 和 `tg_load` 管理。

本项目只验证指定镜像和已覆盖的外设行为。与参考模型匹配不能证明准确复现了所有芯片型号或全部硬件细节。尚未实测双机红外通信、所有自然成长事件、真实主机硅片时序和设备功耗。

参见[规格及来源](research/public.md)、[实现者记录](implementation/DEVELOPMENT.md)、[验证侧观测](verification/observations.md)、[隔离边界与测试结果](VALIDATION.md)。
