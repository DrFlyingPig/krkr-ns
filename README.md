<div align="center">

# KRKR-ns

中文 | [English](README.en.md)

**吉里吉里（KiriKiri）视觉小说引擎 · Nintendo Switch 移植版**

**`⚠️ 属实验性项目，难以保证稳定性 ⚠️`**

移植基线：[krkrsdl2](https://github.com/krkrsdl2/krkrsdl2) `bf207f2` · [krkrz](https://github.com/krkrsdl2/krkrz) `b11c43a`；兼容实现参考 Kirikiroid2。

[![Release](https://img.shields.io/github/v/release/DrFlyingPig/krkr-ns?style=flat-square)](https://github.com/DrFlyingPig/krkr-ns/releases/latest)
[![License](https://img.shields.io/badge/license-MIT-green?style=flat-square)](LICENSE)
![Platform](https://img.shields.io/badge/platform-Nintendo%20Switch-red?style=flat-square)

**[⬇️ NRO下载入口](https://github.com/DrFlyingPig/krkr-ns/releases/latest)**

</div>

---

## 📖 说明介绍

KRKR-ns 是面向 Nintendo Switch 的吉里吉里（KiriKiri / KRKR）视觉小说引擎移植项目，基于 krkrsdl2，并参考 Kirikiroid2 改善兼容性。当前启动器以 `.xp3` 为游戏入口，可读取资源包及游戏目录中的文件；部分插件、格式和功能仍有兼容性限制。

内置浅色游戏库界面，支持手柄和触摸操作，可为每个游戏设置预览图、头像和显示名称。切换游戏时只更新界面，点击「开始游戏」后再加载游戏资源；游戏内选择「结束游戏」会返回启动器，方便继续更换游戏。

## ⬇️ 获取与使用

> ⚠️ **重要：Switch 真机的游戏路径不能包含中文。**
>
> 游戏目录、入口 `.xp3` 文件名，以及实际位于 SD 卡上的游戏资源路径都必须遵守此限制。请使用英文、数字、下划线等 ASCII 名称，例如 `sdmc:/switch/KRKR-ns/Game/Game01/data.xp3`。
>
> 更改游戏目录名会影响存档和图片设置的匹配，改名前请先备份存档。不要随意重命名 XP3 包内部资源；需要改名的散装资源，也应同步检查脚本中的文件引用。

1. 从 [Releases](https://github.com/DrFlyingPig/krkr-ns/releases/latest) 下载 `krkrsdl2.nro`，放到 SD 卡的 `sdmc:/switch/KRKR-ns/` 目录下。升级时替换 NRO，保留已有游戏、存档和图片设置。
2. **真机**：使用完整内存模式打开 HBMenu，通常按住 `R` 启动一个已安装游戏，再加载 NRO；直接从相册进入的模式内存较小。入口按键可随 [Atmosphère 配置](https://github.com/Atmosphere-NX/Atmosphere/blob/master/config_templates/override_config.ini)改变。
3. **模拟器**：直接加载 NRO；下文的 SD 卡路径对应模拟器的虚拟 SD 卡目录。
4. 将游戏放到 `sdmc:/switch/KRKR-ns/Game/<GameFolder>/`，按上述规则命名，并保留资源之间的目录结构与脚本引用。在启动器选中游戏，按 `A` 开始；按 `X` 可选择启动用的 `.xp3`。同目录的其他 `.xp3` 会作为资源包挂载，下次启动会优先使用上次选择的入口。
5. 存档默认按游戏目录分开保存于 `sdmc:/switch/KRKR-ns/saves/<GameFolder>/`；同一游戏目录下的多个启动包共用该存档目录。
6. 自定义图片放到 `sdmc:/switch/KRKR-ns/Artwork/`。在游戏库选中游戏后按 `X`，再按方向键 `→` 打开图片设置，分别为预览图和头像选择游戏图片或自定义图片，确认后会自动保存。

> **启动入口**：目前启动器需要 `.xp3` 入口，仅有展开的 `startup.tjs`、没有 `.xp3` 的游戏还不能直接从游戏库启动。
>
> **显示名称**：可在 `sdmc:/switch/KRKR-ns/Names.tjs` 中设置 `gameAliases["Game01"] = "中文显示名称";`，只改变游戏库中的名称。

**存档兼容性**　升级前建议备份整个 `saves` 目录。引擎识别出已有的标准 BMP 或 KDT 存档后，支持自动选择格式的游戏会继续沿用原格式，无需手动转换。部分游戏使用 DataPack 保存进度或语音设置。加密存档能否与 PC 版互读，取决于游戏的格式和参数。

**渲染设置**　默认由 CPU 合成画面，原生 E-mote 使用 OpenGL ES 绘制，帧率上限为 60。建议先用默认设置。引擎优先读取游戏目录中的 `Kirikiroid2Preference.xml`，未设置的项目再读取 `sdmc:/switch/kirikiroid2/.preference/GlobalPreference.xml`。例如，`<Preference><Item key="fps_limit" value="30"/></Preference>` 可将上限设为 30。

完整 GPU 合成仍属实验功能。可在 `sdmc:/switch/KRKR-ns/` 下创建 `renderer-gl.txt` 全局启用，或在 `gpu-compose-games.txt` 中每行写一个游戏目录名，单独启用。遇到图层缺失或画面异常时，移除对应的文件或名单条目，重启游戏。仅在 XML 中设置 `renderer=opengl` 仍使用默认混合模式。

> 诊断日志保存在 `sdmc:/switch/KRKR-ns/log/`，自动保留最近 3 份。
>
> 自行构建需准备 devkitPro / devkitA64、Switch 依赖库（包括 liblz4、libwebp 和 libpng）、CMake/Ninja 和 FFmpeg，并按本地环境配置脚本中的工具路径。FFmpeg 构建脚本见 [build_ffmpeg_switch.sh](tools/build_ffmpeg_switch.sh)。运行 `build_nro.sh` 生成 `build-switch/krkrsdl2.nro`，加 `--no-emu-copy` 可跳过模拟器复制。

## 手柄操作

支持掌机按键、成对 Joy-Con、Pro 手柄和单只 Joy-Con 横握。在 Switch 的「手柄 → 更改握法／顺序」中登记横握时，按单只 Joy-Con 的 `SL + SR`。启动器按 `+` 或 `−` 可打开操作说明。 [任天堂 Joy-Con 握法说明](https://support.nintendo.com/jp/switch/controller/joycon.html)

| 场景 | 默认操作 |
| --- | --- |
| 游戏库 | 方向键或左摇杆选择，`L / R` 或左右翻页，`A` 开始，`B` 在首页打开退出确认、在子页返回，`X` 启动选项，`Y` 重新扫描 |
| 游戏内 | 左摇杆移动光标，`A / B` 对应鼠标左键／右键，`X / Y` 对应回车／空格，`+` 对应 Esc |
| 游戏内导航和滚动 | 方向键对应键盘方向键。右摇杆上下滚动，`L / R` 向上／向下滚动一格 |
| 游戏快捷键 | 按住 `ZR` 或左摇杆按键发送 Ctrl 快进，`−` 发送 F5 快速存档，`ZL` 或右摇杆按键发送 F7 快速读档 |
| 引擎弹出菜单 | 方向键或左摇杆选择，`A` 确认，`B` 或 `+` 返回 |

单只 Joy-Con 横握时，右、下、上、左四个面键依次对应 `A / B / X / Y`，`SL / SR` 对应 `L / R`，按住摇杆按键可快进。横握的 `+` 或 `−` 在游戏内对应 Esc。游戏是否响应方向键、滚轮及快捷键，由各作品的脚本决定。

## ✅ 已实现功能


**游戏库与界面**

- 浅色游戏库支持手柄和触摸操作，可翻页、选择启动文件和重新扫描游戏。
- 自动选择并记住游戏的启动文件，支持自定义游戏显示名称。
- 浏览和切换游戏时不扫描游戏资源，点击「开始游戏」后再加载。
- 可从游戏图片或 SD 卡自定义图片中选择预览图和头像，支持分页浏览、自动裁剪和恢复默认；选择结果会保存，重启后仍可使用。
- 游戏结束或启动脚本出错后可返回游戏库。启动内存不足时提供提示和重试入口。

**游戏运行与存档**

- 支持常见 KRKR / KAG 游戏，以及游戏目录中的多个资源包。
- 支持游戏设置、选项和确认弹窗，快速存档、读档可以正常处理确认操作；具体可用功能仍取决于游戏兼容性。
- 为使用 MenuItem 的游戏提供弹出菜单，支持子菜单、勾选与单选项、禁用/隐藏状态、每个窗口独立菜单和快捷键，可用手柄、键盘和触摸操作。
- 各游戏存档分开保存，快速存档时轮换备份，覆盖存档后刷新对应的缩略图。
- 支持 DataPack 存档和设置读写，包括压缩、加密、摘要、附件及 JPEG 和 PNG 缩略图。
- 支持补丁和翻译资源优先加载，按目录查找资源，避免不同目录的同名图片被误用。
- 改善中文、日文脚本和字体兼容性；提供解密脚本的游戏，可尝试通过该脚本读取加密资源包。

**画面、动画与音视频**

- 支持背景、立绘、文字、选项和常见转场，按游戏画面比例显示。
- 原生 E-mote 支持动态立绘和标题动画，兼容部分 PSB v4 和 MDF 压缩模型。非循环动画可自然播完，允许跳过时可点击推进到动画同步点。
- 支持 AlphaMovie 透明动画的播放、循环和跳帧，跳转时可复用已解码的画面。
- 内置原生 LayerExRaster 插件，支持游戏脚本调用的波纹图像效果，改善相关剧情转场的兼容性。
- 音乐与语音支持 WAV、OGG、Opus 和部分 AAC/M4A、MP3 音频，兼容扩展名与实际内容不一致的语音资源；视频支持部分 WMV、MP4、MPEG 格式，可从游戏目录或资源包播放，并支持音量调整。
- 视频支持按时间或帧跳转、指定片段循环，适用于独立视频画面与图层视频；跳转后保留播放或暂停状态。
- 视频暂不支持变速和多音轨切换；视频可解码的音轨格式不代表独立音频也支持相同格式。
- 内置文字绘制、脚本解析、存档和字体等常用插件；仍有部分插件与格式尚未支持。
- 内建缩图插件随引擎启用，支持游戏缩略图和字体缩放使用的 `Layer.shrinkCopy`、`Layer.shrinkCopyFast`；兼容层插件加载接口会调用实际的内建插件注册。

**流畅度与稳定性**

- 缓存已显示的文字、图片和游戏资源，减少重复读取与绘制，改善游戏库切换和菜单响应。
- 普通内存整理时复用资源索引，减少切换画面时的重复扫描；散装资源目录变化、移除搜索路径及内存不足时会重新建立索引。
- Switch 根据进程内存和参考版的 `memusage` 设置计算资源缓存预算；带 XP3 提取过滤器的中小文件先完整读取，再供解码器使用。
- 完整内存模式下，内存允许时自动缓存部分 XP3 包内图片。游戏明确设置或关闭缓存后，以游戏设置为准。可在 `sdmc:/switch/KRKR-ns/` 下创建 `no-imagecache.txt` 停用自动缓存。
- 加快部分调色板 PNG 的解码，续玩时可提前加载部分游戏的存档场景背景。首次打开大图或频繁自动存档时仍可能短暂停顿。
- 游戏已识别新指针位置并更新画面后，可提前响应按下操作，减少点击等待。
- OpenGL 模式下，同步加载的图片由位图、图层与图片缓存共享纹理资源，隐藏图层也可提前准备；需要修改像素或驱动不支持时沿用 CPU 路径。
- E-mote 在画面局部变化时只读回变化区域，减少大幅动画在图层间的重复复制。
- 软件渲染会话请求系统 CPU 加速模式，OpenGL 会话使用常规性能模式；内部维护定时器随主循环推进，完整帧处理后再按配置帧率等待。
- 纯 CPU 位图访问跳过 GPU 同步锁；Switch 图片解码使用带原生 ARM NEON 支持的 libpng，双线性缩放中的加算 Alpha 混合和仿射定透明度混合也使用原生 NEON。
- OpenGL 模式下，驱动支持时，普通图层按绘制顺序直接合成到常驻 GPU 画布；带整体透明度的普通图层组先合成子层，再统一应用透明度，复用临时 GPU 纹理。转场及特殊混合方式保留原有处理。
- 检查图片读取和解码错误，无法预览的图片会显示提示，也可改用自定义图片。
- 修复部分影片播放中的音频断流，完善片尾音频处理和播放资源释放。
- 修复 Switch 音频缓冲等待停滞导致的部分 OP 播放卡住。
- 退出游戏时清理窗口、音频、定时器和事件，修复脚本清理异常引起的重复退出，改善返回游戏库的稳定性。
- 修复部分游戏快速读档时的对象清理崩溃，完善视频关闭和重复打开时的资源释放。
- 诊断日志自动保留最近 3 次。

## 🗂 架构

下表中的 `data/`、`external/` 和 `src/` 均位于 `krkrsdl2/` 目录内。

| 部分 | 主要职责 |
| --- | --- |
| 启动器 | `data/startup.tjs` 提供游戏列表、启动选择和预览图界面；`LauncherArtwork` 模块负责扫描图片、生成缩略图和保存选择。 |
| 引擎核心 | `external/krkrz/` 负责 TJS2 脚本、图层与位图、资源归档和 DataPack 存档。 |
| Switch 平台适配 | `src/core/` 对接窗口、输入、绘制、文件系统和音频；使用 SDL2 与 libnx 适配 Switch，FAudio 负责音频输出，FFmpeg 负责视频、视频音轨及独立音频的后备解码。 |
| 原生 E-mote | `emote-native/replacement/emoteplayer/` 读取模型、计算动画并将绘制结果交给游戏图层。 |
| 内置插件 | `src/plugins/` 提供 AlphaMovie、LayerExRaster、文字绘制和脚本解析等功能，随 NRO 编译。 |
| 脚本兼容层 | `compat-patches/system/` 提供平台兼容脚本，随启动器和字体一起打包进 RomFS；SD 卡上的兼容补丁可覆盖内置版本。 |

启动器和游戏共用同一套引擎。浏览游戏库时只更新界面；开始游戏后才加载入口和资源包。游戏结束后重建引擎状态，再回到启动器。

仓库布局：

```text
KRKR-ns/
├── krkrsdl2/                       # 引擎源码
│   ├── external/
│   │   ├── krkrz/                  # KRKRZ 核心：脚本、图层、位图、资源归档
│   │   └── ...                     # SDL2、FAudio、simde、zlib 等第三方组件
│   ├── src/
│   │   ├── core/sdl2/              # 程序入口、画面呈现、日志、预览图处理
│   │   │   ├── SDLEntrypoint.cpp
│   │   │   ├── SDLApplication.cpp
│   │   │   └── LauncherArtwork*    # 图片扫描、解码、缩略图和设置保存
│   │   ├── core/base/sdl2/         # 文件与存储、脚本管理、插件加载
│   │   ├── core/visual/sdl2/       # 窗口、绘制设备、图层、视频播放
│   │   ├── core/sound/sdl2/        # 音频输出与解码
│   │   ├── core/environ/sdl2/      # 应用生命周期、事件、线程和系统信息
│   │   ├── core/msg/sdl2/          # 消息与对话框
│   │   ├── core/utils/sdl2/        # 剪贴板等平台工具
│   │   ├── plugins/                # AlphaMovie、LayerExRaster、文字与存档等插件
│   │   ├── resources/nswitch/      # NRO 图标等平台资源
│   │   └── config/                 # 构建使用的源码清单
│   ├── data/
│   │   ├── startup.tjs             # 游戏库启动器
│   │   ├── launcher/               # 启动器标志与默认预览图
│   │   └── notosanssc.ttf          # 内置中文字体
│   ├── CMakeLists.txt              # Switch 构建配置
│   └── meson.build                 # 上游构建配置
├── emote-native/replacement/emoteplayer/  # Switch 原生 E-mote
├── compat-patches/system/          # 打包进 RomFS 的 TJS 兼容脚本
├── tools/                          # FFmpeg 依赖构建脚本与补丁
├── out/                            # 本地 FFmpeg 依赖和调试符号
├── build-switch/                   # 本地构建目录，包含 krkrsdl2.nro
└── build_nro.sh                    # 构建、NRO 打包与模拟器部署入口
```


## 📄 许可

本项目自身代码沿用 [krkrsdl2 的 MIT 许可](LICENSE)。引用的上游与第三方组件（krkrz、FAudio、SDL2、FFmpeg、simde、zlib、FreeType、libjpeg-turbo、libpng、libogg/libvorbis、libopus 等）各自保留原始许可证与归属，见组件目录内的 LICENSE/COPYING 文件；TinyXML2 保留其源码头部的 zlib 许可。

DataPack 使用 LZ4 和 xxHash，见[第三方许可声明](krkrsdl2/external/krkrz/base/DataPack.NOTICES.txt)。旧版 E-mote、AlphaMovie 和 LayerExRaster 的来源许可分别见 [E-mote 许可](krkrsdl2/src/plugins/emoteplayer/UPSTREAM-LICENSE.txt)、[AlphaMovie 许可](krkrsdl2/src/plugins/alphamovie/LICENSE.krkrsdl3) 和 [LayerExRaster 许可](krkrsdl2/src/plugins/layerexraster/LICENSE.krkrsdl3)。FFmpeg 的源码版本与构建选项见 [build_ffmpeg_switch.sh](tools/build_ffmpeg_switch.sh)。

**本项目不包含、也不分发任何商业游戏资源。**
