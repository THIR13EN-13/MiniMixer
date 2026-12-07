# MiniMixer

轻量级、常驻式的 Windows 实时音频混音台（Standalone Mixer）。

MiniMixer 不是 DAW，也不是完整宿主，它只做混音台该做的事：把麦克风、系统音频或其它输入经过 VST3 插件链实时处理，再送到任意输出设备或虚拟声卡，供 Discord、OBS、Zoom、会议软件和游戏当作「麦克风」或「系统声音」使用。

> A lightweight, always-on real-time audio mixer for Windows, built with JUCE + C++17.
> VST3 plugin chain, ASIO low-latency I/O and virtual audio cable routing.

- 当前版本：0.1.1（早期开发阶段，接口与行为仍可能变化）
- 平台：Windows 10 / 11 x64

## 功能

- **混音台界面**：多通道通道条，推子、声像、电平表、静音/独奏、发送（Send）机架
- **VST3 插件机架**：插件扫描与分类、黑名单、插件预设、插件参数编辑
- **进程外插件沙箱**：可选把插件放到独立子进程托管，单插件崩溃不拖垮主程序
- **低延迟音频**：ASIO 与 WASAPI 设备支持，输入/输出设备可分别指定
- **延迟监控**：状态栏与插件监视器实时显示真实往返延迟（输入缓冲 + 最长激活效果链 + 输出缓冲），旁路/静音链路不计入
- **虚拟声卡路由**：通过 ASIOVADPRO 虚拟设备把处理后的音频回送给系统（驱动需自行获取，见下文）
- **内置原生插件**：Tone Generator、Limiter & Compressor，以及独立可用的 MiniMixer VST3
- **录音与回放**：录制输入/总线音频，带波形显示
- **蓝牙音频回传**：把音频送回蓝牙耳机/音箱（依赖 Windows C++/WinRT API）
- **快捷键**：键盘、MIDI、HID 设备快捷键捕获与绑定
- **系统常驻**：托盘运行、开机自启、批量预设管理

## 目录结构

```
Source/               主程序源码（JUCE GUI + 音频引擎）
  AsioVadPro/         ASIOVADPRO 虚拟驱动通信（私有 IOCTL）
  Plugin/             VST3 宿主与内置原生插件
  Sandbox/            进程外插件隔离（独立宿主进程，插件崩溃不影响主程序）
  Components/         界面组件
Driver/MiniMixerWdm/  WDM 虚拟音频驱动源码（WDK 工程，可选构建）
Tools/                ASIOVADPRO 安装脚本与探测工具
JuceLibraryCode/      JUCE 模块包含文件
patches/              JUCE 补丁
docs/                 设计与开发计划文档
```

## 构建

### 依赖

| 依赖 | 说明 |
| --- | --- |
| Visual Studio 2022 | 需包含「使用 C++ 的桌面开发」与 C++/WinRT 组件 |
| CMake | ≥ 3.22 |
| JUCE | 需自行获取，并使用本仓库 [patches/](patches/) 中的补丁 |
| Steinberg ASIO SDK | 2.3.3，需自行从 Steinberg 官网下载并同意其许可协议 |
| Windows SDK / WDK | 仅在构建 [Driver/MiniMixerWdm](Driver/MiniMixerWdm) 时需要 |

JUCE 补丁 `patches/juce-9.0.6-default-renderer.patch` 关闭了默认的 Direct2D 渲染引擎，使窗口走软件渲染路径（与 `CMakeLists.txt` 中的 `JUCE_DEFAULT_RENDERING_ENGINE=0` 配套）。请先把补丁应用到 JUCE 源码树，再配置工程。

### 编译

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 `
      -DJUCE_DIR=<JUCE 根目录> -DASIO_DIR=<ASIO SDK 根目录>
cmake --build build --config Release
```

`JUCE_DIR` 与 `ASIO_DIR` 也可通过同名环境变量提供，CMake 会自动在若干常见位置查找。构建产物位于 `build/MiniMixer_artefacts/Release/`，其中包含主程序、`Plugins/` 下随附的三个 VST3，以及沙箱宿主 `MiniMixerSandboxHost.exe`。

## 关于虚拟声卡

MiniMixer 的虚拟声卡路由依赖公开签名的 **ASIOVADPRO** 驱动（ASIO Link Pro 派生）。该驱动为第三方二进制，**不随本仓库分发**，`CMakeLists.txt` 中引用的 `third_party/ASIOLinkProFIX-0.2/driver-variants/x64/4devices_8channels` 目录被 `.gitignore` 排除。缺少该目录时构建仍然成功，只是不会把驱动和安装脚本复制到输出目录。

同理，本仓库不包含预编译发行的 `MiniMixer_release.zip`、驱动签名产物（`.sys` / `.cat`）与本地测试证书。

## 许可证

本项目以 **GNU General Public License v3.0** 发布，见 [LICENSE](LICENSE)。

- 本项目链接 JUCE 与 Steinberg VST3 SDK，二者均为 GPLv3 / 商业双授权。若你持有对应的商业授权，可另行选择授权方式。
- ASIO 是 Steinberg Media Technologies GmbH 的注册商标；使用 ASIO SDK 需遵守 Steinberg 的许可协议，本仓库不包含 ASIO SDK 源码。
- ASIOVADPRO / ASIO Link Pro 相关二进制版权归其原作者及社区维护者所有，不在本项目授权范围内。
