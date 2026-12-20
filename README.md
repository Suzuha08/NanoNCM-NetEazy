# NanoNCM-NetEazy

**在第七代 iPod nano 上听网易云音乐。**

[![License: Apache-2.0](https://img.shields.io/badge/License-Apache_2.0-blue.svg)](LICENSE)

> ⚠️ **仅供学习研究使用。**
> 本项目只用于研究嵌入式系统、蓝牙网络和音频解码等技术，请勿用于任何商业用途。
> 本项目与网易云音乐（网易公司）、Apple 均无任何关联，也未获得其授权或认可。
>
> - **内容版权与服务条款。** 项目调用的是网易云音乐非公开的客户端接口，音乐内容的版权归各权利人所有。请遵守网易云音乐的服务条款，只播放和缓存你有权收听的内容，不要传播缓存或下载的音频文件。
> - **账号风险。** 使用第三方客户端可能违反服务条款，并导致账号受限。由此产生的一切后果由使用者自行承担。
> - **侵权处理。** 如有权利人认为本项目侵犯其权益，请联系我们，我们会尽快处理。

<p align="center">
  <img src="docs/screenshots/desktop.jpg" width="49%" alt="iPod 桌面图标" />
  <img src="docs/screenshots/home.jpg" width="49%" alt="NetEazy 首页" />
</p>

NanoNCM-NetEazy 是运行在 [NanoApps](https://github.com/nfzerox/NanoApps) 上、基于 [NanoNCM](https://github.com/NGF-ME/NanoNCM) 的改版网易云音乐客户端，由两部分组成：

- 常驻后台的 **NanoNCM 服务**（来自上游 NanoNCM），负责网易云 API、播放、缓存和下载；
- 一个触屏 **NetEazy app**。

联网全部交给 [NanoNET](https://github.com/NGF-ME/NanoNET)（蓝牙 PAN 网络服务）：iPod 通过手机的蓝牙网络共享上网。

## 功能

- **扫码登录。** 用手机上的网易云音乐 App 扫描 iPod 上显示的二维码即可登录。登录凭据只保存在 iPod 上。
- **浏览和搜索。** 可以浏览我的歌单、歌单详情，也可以搜索歌曲。

<p align="center">
  <img src="docs/screenshots/search.jpg" width="49%" alt="搜索界面" />
</p>

- **在线播放。**
  - 支持 MP3 和 FLAC，音质可选标准 128k、较高 192k、极高 320k、无损 FLAC 和 Hi-Res（高采样率按整数倍降到 44.1/48 kHz 输出）。
  - 播放器在后台服务里运行，退出 app 或锁屏后继续播放（播放时阻止系统休眠，暂停后恢复正常休眠）。
  - 支持上一首/下一首、拖动进度，以及列表循环和单曲循环。
  - 支持专辑封面显示及动态歌词展示。
  - 支持添加/取消到喜欢的音乐。

<p align="center">
  <img src="docs/screenshots/player-cover.jpg" width="49%" alt="播放页（专辑封面）" />
  <img src="docs/screenshots/player-lyrics.jpg" width="49%" alt="播放页（动态歌词）" />
</p>

- **耳机线控和机身按键。** 播放/暂停键单击是暂停或继续，双击下一首，三击上一首。
- **缓存与下载。**
  - 听过的歌会自动缓存，缓存上限可以设置。
  - 可以把整首歌下载保存在本地，离线也能播放。下载文件会写入标题、歌手、专辑等标签（MP3 用 ID3v2.4，FLAC 用 Vorbis Comment）。
  - 下载管理页显示进度，可以对单首或全部下载暂停、继续、取消，失败的可以重试。
  - 下载的歌可以加入 iPod 自带的“音乐”：在 iPod 上一键同步（需要 [NanoSYNC](https://github.com/NGF-ME/NanoSYNC) 的 Music Sync app），或在 Mac 上用 `tools/ipod_import.py` 导入。

<p align="center">
  <img src="docs/screenshots/playlist.jpg" width="49%" alt="歌单与下载入口" />
</p>

- **中/日文字库。** 自带 16 像素字库，在保留原版 Droid Sans Fallback（覆盖 GB2312 和常用繁体字）的基础上，使用开源 Noto Sans CJK 补全了 1,492 个 JIS X 0208 日文汉字及常用符号（共 12,141 字）。

## 运行要求

- 第七代 iPod nano（2012 款 / 2015 款均可），固件 **1.1.2**（39A10023），并已安装 NanoApps（运行时 ABI 2）。
- iPod 的 **设置里要打开蓝牙**。
- 一台能开蓝牙网络共享（PAN/NAP）的手机。已在 Android（Sony Xperia 5 V）上测试通过。

<p align="center">
  <img src="docs/screenshots/android-bt-tethering.png" width="49%" alt="手机开启蓝牙网络共享" />
</p>

- 一个网易云音乐账号，以及装有网易云音乐 App 的手机（用来扫码）。能播放哪些歌曲、能选哪些音质，取决于账号权益。

### 依赖的 App（可选）

| App | 仓库 | 用途 |
|---|---|---|
| **Music Sync** | [NGF-ME/NanoSYNC](https://github.com/NGF-ME/NanoSYNC) | 在 iPod 上把 NetEazy 下载的歌加入 iPod 自带的“音乐”。NetEazy“下载管理”页的 **加入 iPod“音乐”** 按钮会打开它并自动同步。 |

- 只在需要“在 iPod 上把下载加入‘音乐’”时安装。不装也不影响 NetEazy 的播放和下载；没装时点这个按钮会提示改用 Mac 工具。
- 需要支持网易云下载的 NanoSYNC 版本（能在它的队列里看到“网易云下载/”）。安装方法见 NanoSYNC 的说明。
- Music Sync 同样只支持固件 1.1.2，iPod 语言要设为 English（NanoApps 的要求）。

## 安装

1. 从 [Releases](../../releases/latest) 页面下载 `NanoNCM-NetEazy-<版本>.zip` 并解压。
2. 把其中的 `Library` 和 `Apps` 文件夹复制到 iPod 磁盘的根目录，与已有的同名文件夹合并（**不要覆盖原有的 `Library/resident.hbapp`**）。

   安装包里已经带有 NanoNCM 后台服务、补全后的中/日文字库，以及 [NanoNET](https://github.com/NGF-ME/NanoNET) 蓝牙网络服务和 **BT PAN** 设置 app，无需另外安装（若此前安装过原版 `Apps/NetEase.nanoapp`，建议删除以免主屏幕出现重复图标）。
3. 推出 iPod，**重启 iPod**。重启后，新版本的后台服务与字库才会生效。

安装后主屏幕上会出现 **NetEazy** 和 **BT PAN**。

## 使用

1. **第一次连接手机：** 在手机上打开蓝牙网络共享并保持蓝牙设置页面打开，然后在 iPod 上打开 **BT PAN**，点 **Scan**，选中手机并在手机上确认配对。显示 **Online** 即连接成功。长按列表中的设备可忘记配对，点列表图标可查看实时日志（详见 [NanoNET](https://github.com/NGF-ME/NanoNET) 说明）。
2. **打开 NetEazy：** 之后每次打开 NetEazy，它都会自动重连上次配对的手机，首页会显示头像、昵称和连接状态。
3. **登录：** 点“扫码登录”，用手机上的网易云音乐 App 扫码并确认。
4. **播放：** 在“我的歌单”或“搜索”里选歌播放。在“正在播放”页可以轻点封面切换逐字歌词、点红心收藏到账号、切换循环模式或下载当前歌曲；在“下载管理”页可以管理下载。

## 把下载的歌加入 iPod 的“音乐”

在 NetEazy 里“下载到本地”的歌只有 NetEazy 自己能播放。要在系统的“音乐”里播放，需要把它们加进 iPod 自带的音乐资料库。这一步不会自动进行，有两种做法：

- **在 iPod 上：** iPod 上装了 Music Sync（[NanoSYNC](https://github.com/NGF-ME/NanoSYNC)，见“依赖的 App”）时，NetEazy 的“下载管理”页会显示 **加入 iPod“音乐”（N 首）**。点它，确认后按 Home 键，Music Sync 会自动打开并开始同步，完成后按提示重启 iPod。FLAC 格式的歌无法在 iPod 上转换，需要用下面的 Mac 工具导入。
- **在 Mac 上：** 使用上游 [NGF-ME/NanoNCM](https://github.com/NGF-ME/NanoNCM) 提供的 `tools/ipod_import.py` 导入，用法如下。电脑上的音频文件也可以这样导入。

两种做法都把已导入的歌记在 `/Data/NetEase/ipod_library.txt`，不会重复导入。

### 用 Mac 导入

```bash
# 需要：Python 3、Xcode 命令行工具（cc）、ffmpeg（brew install ffmpeg）
python3 tools/ipod_import.py --selftest              # 检查签名算法（100 组官方测试向量）
python3 tools/ipod_import.py --netease --dry-run     # 只演练，不写入 iPod
python3 tools/ipod_import.py --netease               # 导入 NetEazy 下载的歌
python3 tools/ipod_import.py ~/Music/a.flac b.mp3    # 导入电脑上的文件
```

- **使用前：** 先**重启 iPod**，再连接电脑，让它以磁盘模式挂载。导入完成后推出 iPod，**再重启一次**（见“已知问题”里的“磁盘模式后卡死”）。
- **签名与备份：** 曲库校验、自动备份与格式转换（MP3/AAC 原样复制，FLAC 转 ALAC 或 `--aac` 转 AAC 256k）均沿用上游 `ipod_import.py` 逻辑。

## iPod 上的文件

| 路径 | 内容 |
|---|---|
| `/Apps/NetEazy.nanoapp/` | NetEazy 客户端 |
| `/Apps/BT PAN.nanoapp/` | BT PAN 蓝牙网络客户端 |
| `/Library/NanoNCM/nanoncm.hbapp` | NanoNCM 后台服务 |
| `/Library/NanoNCM/cjk16.bin` | 16 像素中/日文字库（12,141 字） |
| `/Library/NanoNet/nanonet.hbapp` | NanoNET 后台服务 |
| `/Data/NetEase/cookie.txt` | **登录凭据**（含 `MUSIC_U`）和随机生成的设备 ID。不要分享这个文件；换设备或删除后需重新扫码 |
| `/Data/NetEase/avatar.jpg` | 缓存的用户头像 |
| `/Data/NetEase/covers/` | 缓存的专辑封面（`<歌曲ID>.jpg`） |
| `/Data/NetEase/lyrics/` | 缓存的歌词（`<歌曲ID>.yrc` / `.lrc2`） |
| `/Data/NetEase/cache/` | 歌曲缓存和下载的歌曲（`<歌曲ID>.mp3/.flac`，以及同名 `.txt` 元数据和 `index.txt`） |
| `/Data/NetEase/cache.cfg` | 缓存上限 |
| `/Data/NetEase/service.loc` | 正在运行的服务地址（自动生成） |
| `/Data/NetEase/ipod_library.txt` | 已导入“音乐”的歌（歌曲 ID、资料库 ID、文件位置），由 Music Sync 和 `ipod_import.py` 写入 |
| `/Data/NetEase/musicsync.request` | “加入 iPod‘音乐’”按钮留给 Music Sync 的一次性同步请求（Music Sync 打开时删除） |
| `/Data/NanoNet/bt.tlv` | 蓝牙配对记录（NanoNET） |

退出登录：在 app 首页点“退出登录”即可，也可以直接删除 `cookie.txt`。

## 从源码构建

本仓库仅包含改动后的客户端源码与辅助脚本，完整编译需要配合上游的 [NanoNET](https://github.com/NGF-ME/NanoNET) 和 [NanoNCM](https://github.com/NGF-ME/NanoNCM) 工程及 `arm-none-eabi-gcc` 工具链：

1. 将上游 [NanoNET](https://github.com/NGF-ME/NanoNET) 和 [NanoNCM](https://github.com/NGF-ME/NanoNCM) 克隆到同一目录，并按上游说明拉取第三方源码及初始化 NanoApps（含 LVGL 9、已打补丁的 btstack 等）。
2. 将本仓库中的 `apps/netease/netease.c` 覆盖到 `NanoNCM/apps/netease/netease.c`，将 `apps/btpan/btpan.c` 覆盖到 `NanoNET/apps/btpan/btpan.c`。
3. 按上游流程编译生成 `app.hbapp`，并更新对应 `manifest.napp` 中的文件长度与 FNV-1a 校验值。
4. 如需重新生成补全后的开源字库或原创图标，可运行仓库里的辅助脚本：
   - `tools/patch_cjk16_ofl.ps1`：将开源 Noto Sans CJK（SIL OFL 1.1）的 JIS X 0208 日文汉字合并进 `cjk16.bin`
   - `tools/generate_icons.ps1`：生成原创 112×112 `icon.bin`

## 运行限制

- **只支持固件 1.1.2。** NanoNET 的蓝牙接管、NanoNCM 的按键钩子、电源监听和系统函数调用均绑定 1.1.2 固件地址；2012 款和 2015 款 iPod nano 7 使用同一套 1.1.2 固件，均已实测通过。
- **与 NanoApps 运行时 ABI 2 绑定。** NanoApps 运行时 ABI 变化后，需要用对应版本的 SDK 重新构建。
- **不包含设备绑定数据。** 登录凭据、蓝牙配对记录与缓存目录均在首次使用时自动生成，不随安装包分发。

## 已知问题

- **证书不校验。** TLS 不校验服务器证书（设备上没有 CA 证书库），登录凭据虽然加密传输，但无法防御中间人攻击。请只通过自己信任的手机热点使用。
- **磁盘模式后卡死。** 蓝牙被 NanoNET 占用时，如果 iPod 进入 USB 磁盘模式（连接电脑、同步），之后再打开 app 会导致 iPod 卡死。连接电脑传文件前请先长按「电源键 + Home 键」重启 iPod，推出后再重启一次。
- **下载队列不保存。** 下载队列只保存在内存中，重启后未完成的下载需要重新添加。已下载完成的歌曲不受影响。
- **网络会让给播放。** 正在播放某首歌、同时又在下载同一首时，下载会让出网络，等播放把这首歌缓冲完后再继续。

## 致谢与许可

- **上游项目：** [NGF-ME/NanoNCM](https://github.com/NGF-ME/NanoNCM)（Apache-2.0）、[NGF-ME/NanoNET](https://github.com/NGF-ME/NanoNET)（Apache-2.0）。
- **请求加密：** 参考了 [NeteaseCloudMusicApi Enhanced](https://github.com/neteasecloudmusicapienhanced/api-enhanced)（MIT）中 `util/request.js` 和 `util/crypto.js` 的实现。
- **运行平台：** [NanoApps](https://github.com/nfzerox/NanoApps)（MIT）。
- **联网：** [NanoNET](https://github.com/NGF-ME/NanoNET)，所用第三方组件及其许可见 NanoNET 的 README。注意其中 btstack **只允许非商业使用**。
- **音频解码：** [minimp3](https://github.com/lieff/minimp3)（CC0）、[dr_libs](https://github.com/mackron/dr_libs) / dr_flac（公共领域 / MIT-0）。
- **加解密：** [Mbed TLS](https://github.com/Mbed-TLS/mbedtls)（Apache-2.0）。
- **字体：** Droid Sans Fallback（Google，Apache-2.0）、Noto Sans CJK（Google / Adobe，SIL OFL 1.1）。

本项目修改部分采用 [Apache License 2.0](LICENSE) 许可，另见 [NOTICE](NOTICE)。所用第三方组件与字体的许可证全文见 [THIRD_PARTY_LICENSES.md](THIRD_PARTY_LICENSES.md)，发布包里也附带了这个文件。

- **发布包只能非商业使用。** 发布包里带有 NanoNET，而 NanoNET 链接了 btstack，所以除非另行取得 btstack 的商业授权，发布包只能用于非商业目的，也只能以非商业方式再分发。
- **许可证只管本项目的代码。** Apache-2.0 只授权本项目自己的代码，不涉及网易云音乐的服务、接口或音乐内容。

再次提醒：本项目仅供学习研究使用。
