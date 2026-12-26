# TamaPi³ · 设备助手

TamaPi³ 是一套面向微雪 ESP32-S3-Touch-LCD-1.54 的启动器和静态网页工具。用桌面版 Chrome 或 Edge 连接设备，把 FAT32 格式的 microSD 卡插入开发板，在「刷固件」中首次安装或检查更新。随后进入「安装游戏」选择自己的原始文件。详细步骤、兼容性和下载模式图解见网页「使用帮助」。

项目独立开发，未经万代或微雪官方背书。请自备有权使用的 ROM 和芯片数据。请勿在公开的问题报告中附带 ROM、存档、闪存备份、设备编号或 WiFi 凭据。

## 源码与安装指南

项目源码包覆盖网站、浏览器编译器适配、命令行转换器、ESP32-S3 启动器和网页刷写用的 RAM 程序。版本、镜像、WASM 及上游源码摘要见 Release 项目源码包内 `BUILD.json`。网站的「开源说明」提供相同版本的项目源码与 GNU 原始源码两个 ZIP。项目代码按 GPL-3.0-only 分发，许可原文见 `COPYING`。第三方组件各自保留原许可。用户游戏、芯片、截图、存档、备份、本地测试数据和独立桌面管理器不在本包内。

## 蓝牙管理

在游戏列表的「设置 → 蓝牙管理」开启临时服务。浏览器通过 HTTPS 或本机预览访问网页，点「蓝牙连接」，选择 TamaPi3，核对网页和开发板上的数字，一致时在开发板上确认。入口、配对、支持范围和测试方法见 [网页说明](web/README.md)。首次刷写、更新启动器和整机恢复仍需 USB。

## 安装修改版固件

请先阅读 [安装说明](web/tools/licenses/Installation.txt)，包括版本要求、原厂备份、首次安装、只写启动器和回退方式。固件构建与安装不需要网站、游戏数据、开发者私钥或云端签名。

Linux 或 WSL，使用 Python 3.10 或更高版本、venv、CMake、Ninja、Git 和系统 C/C++ 工具。以下命令都从解压后的源码根目录运行。使用新环境时，先确保可访问 Espressif 与 Python 包源。

```sh
python3 tools/setup-idf.py
python3 tools/build-launcher.py
```

SDK 安装脚本使用 [ESP-IDF v5.4.3 含子模块发行包](https://github.com/espressif/esp-idf/releases/tag/v5.4.3) 及其工具清单中的 Xtensa esp-14.2.0_20250730。组件及校验值见 `firmware/dependencies.lock`，包括 [elf_loader 2.1.0](https://components.espressif.com/components/espressif/elf_loader/versions/2.1.0) 和 [cmake_utilities 0.5.3](https://components.espressif.com/components/espressif/cmake_utilities/versions/0.5.3)。完整配置是 `firmware/sdkconfig`。启动器项目路径变化时为新的工程使用独立的 Linux 缓存，向上述两条命令传入相同的 `--cache`。默认缓存为 `$HOME/.cache/tamapi3`。

修改 `firmware/main`、`runtime` 或 `include` 后再次构建。编译时间、ELF 摘要和本地环境变化会影响最终镜像的哈希。只对自己构建的镜像按安装说明刷写。需要安装命令行版时使用 `python3 tools/tamaconv --help`。

## 网页和工具链

需要 Node.js 22、npm、Python、GNU GCC/G++、make、flex、bison、m4、curl、Git、tar、xz 和 unzip。构建目录应在支持 Linux 链接的文件系统中，路径避免空格。先完成上述固件构建，再按以下步骤重建 WebAssembly。将配套的 GNU 源码 ZIP 放在项目源码根目录。解压和工具链构建使用同一个全新的目录。

```sh
export TP_GNU_WORK="$(mktemp -d)"
unzip TamaPi3-*-gnu-source.zip -d "$TP_GNU_WORK"
bash web/tools/gnu/build.sh
python3 web/tools/release-inputs.py
cd web
npm ci
npm run build
npm run preview
```

如果 GNU 压缩包不存在，脚本也可从列明的上游下载。脚本逐一验证 SHA-256，使用 Emscripten 4.0.23，下载或复用对应的 emsdk 环境。第一次构建还需要联网获取开发工具和 npm 依赖。网站运行时无需这些开发环境。项目源码中的 `fonts/` 已含两个原始输入文件。使用自定义缓存时，指定 `TAMAPI_XTENSA_CC` 并为 `release-inputs.py` 传入相应 `--cache`。自定义 `TAMAPI_WASM` 时建议使用绝对路径。

- `web/tools/gnu/build.sh` 列出六个上游归档的完整地址与校验值。`math.sh` 构建可替换的 GMP、MPFR 和 MPC 静态库。`gcc.sh`、`binutils.sh`、`env.sh` 包含目标配置替换、探测修改和编译链接参数。修改数学库或编译器后使用全新的构建目录，重建并重新链接。自定义上游源码需同时更新构建脚本中相应的校验值。
- `trace.sh`、`boot.sh` 和 `sysroot.py` 构建轨迹程序、开机预览及头文件包。标准头文件和 libgcc 取自同一版 Espressif 工具链。GCC 运行库例外条款见网页。项目不修改 Pyodide 的发行文件，见 [0.27.7 源码及补丁](https://github.com/pyodide/pyodide/tree/0.27.7) 和 [CPython 3.12.7](https://github.com/python/cpython/tree/v3.12.7)。
- `web/package-lock.json` 锁定网站依赖。网页端版本及许可可在 `#notices` 查看。附带的设备字体、图标、礼盒和升级画面可以直接构建。需要修改时，按下方命令重新生成。

```sh
# 从项目根目录执行，先在 Python 虚拟环境中安装 freetype-py 及系统 FreeType
python3 tools/make-menu-font.py fonts/unifont-16.0.04.hex.gz --fixed tools/menu-fixed.txt
python3 tools/make-title-font.py fonts/ShanWeiZhouHei-16.ttf
python3 tools/build-upgrade-screen.py fonts/unifont-16.0.04.hex.gz
node tools/make-gift.mjs
g++ -std=c++17 -O2 tools/make-settings-icon.cpp -o /tmp/tamapi-settings-icon
/tmp/tamapi-settings-icon firmware/main/settings_icon.bin
```

## 分发与复核

修改范围和上游来源见 [修改记录](web/tools/licenses/Changes.txt)。固件链接清单由真实的 map 文件生成。发布检查只接受 `web/tools/release-files.txt` 中的文件，并逐一核对 `release-lock.json` 中的原始资源、SDK 声明和库清单。修改资源或升级依赖时，核对来源并更新相应清单。自行编译和刷写修改版无需运行发布检查。网页安装器的七款基准游戏验证需要自行准备合法的原始文件，详情见 [网页构建和验证](web/README.md)。

在 Linux 或 WSL 中运行下方命令验证 Tama-Go 解释器。第二个参数可省略。测试在临时目录中编译核心，核对 65 秒回放、存档恢复与芯片读取。另见 [六组长期回放](cleanroom/tamago/verification/README.md)。测试需要自备原版镜像。

```sh
python3 tests/tamago_regression.py roms/tamago.bin "roms/tama_go/figures rom"
```

当前依赖的分发确认见 [项目复核记录](web/tools/review.json)。更换 SDK 或预编译库时应重新核对。单独的固件包包含许可与安装说明，分发时须另附对应源码或提供符合适用许可的获取方式。预装硬件交付可随设备附带载有对应版本源码和安装信息的耐用介质。若采用书面要约方式，核对 GPLv3 第 6 条的对象、期限和获取条件。只给出一个普通网站地址不足以代替书面要约。

## 版本维护

[MeetsLink/TamaPi3](https://github.com/MeetsLink/TamaPi3) 的首个版本使用标签 `v1.0`。公开版本名由 `web/src/version.js` 映射，固件镜像、设备协议和 `BUILD.json` 保留三段式构建编号用于核对。请从同一标签的 GitHub Releases 获取配套 GNU 归档。

每次发布更新 `firmware/CMakeLists.txt` 和更新日志。根据 [验证步骤](web/README.md) 生成并检验源码、固件和网站。将两个原名源码 ZIP 与固件包作为同一标签的 Release 附件，确认未登录时可下载且摘要正确，再部署静态 ZIP 的内容。保留旧标签与附件。构建输出、私有测试记录和验证报告不进入源码仓库。
