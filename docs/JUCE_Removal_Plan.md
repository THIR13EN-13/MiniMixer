# 去 JUCE 化可行性评估与迁移方案

> 评估对象：`Minixer-main`（MiniMixer / 单通道 VST3 调音台）
> 评估基线：JUCE 9.0.6（`C:\JUCE`）、C++17、CMake、Windows 10/11、VS 2022
> 代码规模：117 个源文件 / 40,847 行 / 4,822 处 `juce::` 引用

---

## 0. 结论摘要

**技术上可行，但它不是"重构"，而是"换掉 7 个子系统 + 重写约一半代码"。**

| 判断项 | 结论 |
|---|---|
| 能否彻底移除 JUCE | 能。没有不可替代的闭源能力，VST3 宿主、音频 I/O、GUI 都有公开替代 |
| 工程量 | **单人 16–20 人月**；2 人并行 **10–11 个月**（含回归测试缓冲） |
| 可复用代码 | 约 **35–45%**（原生 Win32 部分、DSP 数学、扫描器 COM 逻辑、驱动/蓝牙/虚拟声卡） |
| 主要阻碍 | GUI 层（21.4k 行、450 处 `LookAndFeel`）与引擎深度耦合；VST3 编辑器嵌入与插件兼容性 |
| 建议 | **不要一次性重写**。先做 P0（引擎与 UI 解耦，仍保留 JUCE），再决定是否继续 |
| 若动机只是"少一个依赖/构建更省事" | **不建议做**。成本远高于收益，详见 §8 |

一句话：**可以，但请带着明确动机做，否则会付出 1 年工期换回一个"少了个库"的结论。**

---

## 1. 现状量化

### 1.1 代码分布

| 子系统 | 文件 | 行数 | 占比 | 性质 |
|---|---:|---:|---:|---|
| `Components/`（20 个自绘控件） | 38 | 10,968 | 27% | UI |
| `MainComponent.cpp/.h` + `Main.cpp` | 4 | 9,679 | 24% | UI + 业务 + 音频回调（混杂） |
| `Plugin/`（宿主、桥接、注册表、选择器） | 24 | 6,976 | 17% | 引擎 + UI |
| `Settings/`（配置、快捷键、虚拟声卡驱动） | 12 | 2,763 | 7% | 平台 |
| `Plugin/MiniMixer`（自带插件） | 6 | 1,866 | 5% | DSP + UI |
| `PluginHost/`（子进程宿主） | 5 | 1,569 | 4% | 引擎 |
| `PluginScanner/`（直连 VST3 SDK 扫描） | 4 | 1,270 | 3% | 引擎 |
| `Bluetooth/`（WinRT A2DP 回环） | 4 | 976 | 2% | 平台 |
| `IPC/`（共享内存 + 命名管道） | 7 | 926 | 2% | 平台 |
| `Plugin/Limiter`、`ToneGenerator` | 4 | 1,548 | 4% | DSP |
| `LookAndFeel/`（整体视觉） | 2 | 809 | 2% | UI |
| `VirtualCable/` | 2 | 806 | 2% | 平台 |
| `Recording/` | 4 | 510 | 1% | DSP + UI |
| `Mixer/MixerTrack.h` | 1 | 181 | 0.4% | 模型（UI 与节点混存） |
| **合计** | **117** | **40,847** | 100% | |

粗分：**UI 约 21.4k 行（52%）**、**引擎/插件约 13.2k 行（32%）**、**平台约 6.0k 行（15%）**。

### 1.2 JUCE 使用面

`juce::` 出现 4,822 次，Top 引用（按出现次数降序；分组行为组内求和，含少量非 `juce::` 前缀的同名标识）：

| 排名 | 符号 | 次数 | 归属模块 |
|---:|---|---:|---|
| 1 | `String` | 814 | core |
| 2 | `LookAndFeel` | 450 | gui_basics |
| 3 | `jmax / jmin / jlimit` | 387 | core |
| 4 | `Label / TextButton / Slider / ComboBox` | 318 | gui_basics |
| 5 | `Path` | 274 | graphics |
| 6 | `dontSendNotification` | 235 | gui_basics |
| 7 | `Font / FontOptions` | 203 | graphics |
| 8 | `File` | 175 | core |
| 9 | `Component` | 141 | gui_basics |
| 10 | `KeyPress` | 130 | gui_basics |
| 11 | `PluginDescription` | 129 | audio_processors |
| 12 | `Graphics` | 129 | graphics |
| 13 | `MemoryBlock` | 88 | core |
| 14 | `AudioProcessorGraph / Node` | 71 | audio_processors |
| 15 | `AudioProcessor` | 69 | audio_processors |
| 16 | `PopupMenu` | 67 | gui_basics |
| 17 | `XmlElement` | 66 | core |
| 18 | `MidiBuffer / MidiInput` | 51 | audio_basics / devices |
| 19 | `AudioDeviceManager` | 48 | audio_devices |
| 20 | `MessageManager` | 44 | events |

**59 个头文件全部 `#include <JuceHeader.h>`**（唯一例外是 `VST3Scanner.cpp` 直接包含 VST3 头）。这意味着不存在"部分文件已经干净"的现状，替换必然是全量触达。

---

## 2. JUCE 在本项目里到底承担了什么

| # | 职责 | 本项目中的用途 | 关键用量 | 替代方案 | 难度 |
|---|---|---|---|---|---|
| 1 | **GUI 框架 + 自绘** | 20 个自绘控件（推子、旋钮、电平表、通道条、插件槽、发送架、设置页、预设条）、整体 L&F、菜单、提示 | Component 141、Graphics 129、LookAndFeel 450、Path 274、setBounds 256、PopupMenu 67、FileChooser 15、TrayIcon 14 | Qt 6 Widgets / Win32+D2D+DirectWrite / SDL3+ImGui | **高** |
| 2 | **音频设备 I/O** | 48kHz 麦克风输入 → 处理 → 虚拟设备输出；设备枚举、采样率/缓冲、双设备独立、热插拔、WASAPI/ASIO/DirectSound | `AudioDeviceManager` 48、`MidiInput` 13 | miniaudio（WASAPI/DS/ASIO 全覆盖）/ PortAudio / 直接 WASAPI + ASIO SDK | 中高 |
| 3 | **音频图与处理器契约** | 每轨 ~10 个节点组成的 DAG，运行时分流/汇总/延迟补偿；`AudioProcessor::processBlock` 契约 | Graph 71、AudioProcessor 69、AudioBuffer 60、MidiBuffer 38 | 自研 `IAudioProcessor` + DAG 调度器（约 500–800 行） | 中 |
| 4 | **VST3 宿主** | 加载 .vst3、参数/状态、编辑器窗口、旁通、崩溃隔离；已自研 `VST3Scanner` 直连 SDK | PluginDescription 129、`VST3PluginFormat` 11、`createEditor` 48 | Steinberg VST3 SDK hosting 类（`Module`/`PluginFactory`/`IComponentHandler`/`IPlugView`） | **高** |
| 5 | **文件 / 配置 / 序列化** | 设置、预设、插件列表 XML、黑名单 JSON、崩溃保护文件 | String 814、`juce::File` 175、XmlElement 66、PropertiesFile 20、MemoryBlock 88 | `std::string`/`std::filesystem` + nlohmann::json + pugixml（或自写极简 XML） | 中（量大但机械） |
| 6 | **事件循环 / 线程 / 定时器** | UI 刷新（60fps 电平表）、`callAsync` 回主线程、后台扫描线程 | MessageManager 44、Timer 30、callAsync 39、critical section 9、Thread 10 | 跟随 GUI 框架（Qt 事件循环）或自建 Win32 消息泵 | 中 |
| 7 | **WAV 读写** | 录音/回放 | `WavAudioFormat` / Writer 6 | 自写 WAV writer（约 100 行）或 libsndfile | 低 |
| 8 | **系统集成** | 托盘、全局快捷键、拖放、剪贴板、DPI、单实例 | TrayIcon 14、KeyPress 130、DragAndDrop 6 | `Shell_NotifyIcon`、`RegisterHotKey`、`OLE*`、`SetProcessDpiAwareness` | 中 |

好消息：**你已经有大量"绕过 JUCE"的原生代码**——`VST3Scanner` 直接用 `IPluginFactory3`/`IHostApplication`，`IPC/` 是纯 Win32 命名管道+共享内存，`Bluetooth/` 是 C++/WinRT，`VirtualCable/`、`Driver/` 是 WDK/Win32，`Settings/VirtualAudioDriver.cpp` 直接装驱动。这些是 P1–P3 的地基。

---

## 3. 真正的架构阻塞点（必须先解决）

1. **`MixerTrack` 同时持有音频图节点和 UI 组件**
   `MixerTrack.h` 里有 `juce::AudioProcessorGraph::Node::Ptr`，也有 `std::unique_ptr<ChannelStripComponent> strip`。引擎模型的生死依赖 UI 控件类型，无法 headless 运行。
2. **`MainComponent.cpp` 8,214 行**：窗口布局、音频回调、插件加载、预设、快捷键、设备管理全部在一个类里，679 处 `juce::`。这是整个迁移的"墙"。
3. **69 个 `juce::AudioProcessor` 子类**：每个 DSP 节点都继承 JUCE 的 bus layout / `prepareToPlay` / `processBlock` 契约，换引擎必须统一到自定义接口。
4. **插件编辑器依赖 JUCE 的 VST3 编辑器嵌入**（`createEditor` 48 处），JUCE 替你处理了 `IPlugView`、resize、DPI、模态、崩溃隔离窗口归属。
5. **自绘外观不是"换皮肤"**：450 处 `LookAndFeel` + 274 处 `Path` + 203 处 `Font` 意味着绘图 API 级重写，而非样式迁移。

> 因此：**任何路线都必须先做 P0（引擎/UI 解耦）**，否则迁移会退化成"边改边崩"。

---

## 4. 三条候选目标架构

### A. Qt 6 Widgets（推荐：最快落地、风险最低）

- **绘制**：`QPainter` 与 `juce::Graphics` 高度同构（`drawLine/fillPath/drawText/setPen/setBrush`），自绘控件可**逐函数翻译**；`QWidget::paintEvent` 替代 `Component::paint`。
- **窗口/事件**：Qt 自带 IME、高分屏、多显示器 DPI、焦点、拖放、无障碍、文件对话框、托盘（`QSystemTrayIcon`）。
- **音频**：不用 Qt Multimedia（延迟不可控），仍用 miniaudio/自研 WASAPI；Qt 只负责 UI 与事件循环。
- **VST 编辑器**：`QWindow::fromWinId(hwnd)` 包成子控件，或用原生子窗口容器，可行。
- **代价**：部署增加 Qt6 Core/Gui/Widgets（windeployqt 后约 25–40MB）；LGPLv3 需动态链接（本项目 AGPLv3，天然兼容）。
- **工期**：单人 **16–20 个月**；2 人 **10–11 个月**（P0 完成后 UI/引擎并行）。

### B. Win32 + Direct2D/DirectWrite 自研控件层（依赖最少、体积最小）

- 零第三方运行时依赖，Release exe 可 < 3MB，冷启动最快，D2D 硬件加速可控。
- 但必须自建：控件树/布局/命中测试/焦点链、IME 组合输入、拖放、UIA 无障碍、DPI 缩放、菜单、模态、Tooltip、剪贴板。
- 工作量比 A 多 **3–5 人月**基础设施，总 **20–24 人月（单人）**。
- 适合：确定长期只做 Windows，且把"体积/启动/渲染控制/零依赖"当作产品卖点。

### C. Web UI（Tauri / CEF）+ C++ 引擎

- UI 开发效率最高，动效/主题最好做，引擎完全不动。
- 但：VST 编辑器是原生 HWND，需要覆盖在 WebView 之上（层级/裁剪/DPI 很痛）；60fps 电平表走 IPC；内存 +80–150MB；最终仍依赖 Rust/CEF，"去依赖"目标落空。
- 适合：以 UI 迭代速度为第一优先级、能接受体积与原生窗口叠层复杂度。

### 对比

| 维度 | A. Qt 6 | B. Win32+D2D | C. Web |
|---|---|---|---|
| 代码复用（引擎/平台） | 100%（改类型别名） | 100% | 100% |
| UI 代码复用 | 中（绘图逐函数翻译） | 中低 | 低（全部重写） |
| 单人工期 | 16–20 月 | 20–24 月 | 18–22 月 |
| 运行时依赖 | Qt ~25–40MB | 无 | WebView2/CEF |
| 视觉一致性 | 高 | 最高 | 需重新设计 |
| IME / 无障碍 / DPI | 开箱即用 | 全部自建 | 浏览器负责 |
| VST 编辑器嵌入 | 可行 | 最自然 | 最麻烦 |
| 许可证 | LGPLv3（动态链接） | 无 | 取决于运行时 |

**推荐 A**；若"零依赖/小体积"是硬指标则选 B；C 只在愿意接受原生窗口叠层复杂度时考虑。

---

## 5. 分阶段迁移计划（Strangler，每阶段可交付）

> 原则：**引擎先行、UI 后置、双轨并行、每阶段产品可运行**。

### P0 解耦（2–3 周，保留 JUCE）
- 新增 `minixer::engine` 命名空间与接口：`IAudioProcessor`、`IAudioGraph`、`IDeviceHost`、`IHostCallbacks`、`ITrackModel`。
- `MixerTrack` 移除 `ChannelStripComponent`，改为 `TrackViewModel` + 观察者（引擎 → UI 单向通知）。
- `MainComponent` 拆为 `MixerEngine`（无 JUCE GUI 依赖）+ `MixerWindow`（纯 UI）。
- 验收：headless CLI 冒烟测试（枚举设备 → 处理正弦 → 写 WAV）通过；现有 GUI 功能零回归。

### P1 基础层 `minixer::core`（4–6 周）
- `String` → `std::string`/`std::u8string`；`File` → `std::filesystem`；`XmlElement` → 极简 XML 或 pugixml；JSON → nlohmann；`MemoryBlock` → `std::vector<uint8_t>`。
- 先落地叶子模块：`IPC/`、`PluginScanner/`、`Settings/`、`PluginRegistry`。
- 验收：这些模块不再 `#include <JuceHeader.h>`，并有单元测试。

### P2 音频设备层（6–8 周）
- `AudioDeviceManager` → miniaudio（或自研 WASAPI + ASIO SDK），保留：双设备独立、采样率/缓冲、热插拔、设备名称映射、独占模式。
- 验收：48kHz / 64–256 缓冲连续 8 小时无 xrun；设备热插拔 10 次正确恢复；与旧实现 A/B 延迟与 CPU 对比。

### P3 VST3 宿主（8–10 周，风险最高）
- 用 Steinberg SDK hosting 类替换 `juce::AudioPluginFormat`：`VST3::Hosting::Module`、`PluginFactory`、`IComponent`/`IEditController`、`IComponentHandler`、`IHostApplication`、`IPlugView::attached(HWND, kPlatformTypeHWND)`。
- 复用现有 `IpcProtocol`/`PluginHostClient`/`PluginBridgeNode` 做沙盒；`VST3Scanner` 的 CID 方案直接沿用。
- 验收：12 槽位、32/64 位、旁通、状态存取、崩溃隔离、编辑器打开/resize/关闭、WaveShell 等外壳插件回归。

### P4 GUI 重写（约 7 个月，可与 P1–P3 并行）
- 先立框架：窗口、DPI、字体、事件、Tooltip、菜单、文件对话框、托盘、全局快捷键。
- 再按控件移植：`FaderComponent` → `RotaryKnob` → `LevelMeter` → `PluginSlot` → `ChannelStrip` → `SendRack` → `Settings` → `PresetBar` → `PluginManager` → `Recording`。
- 验收：与现有截图基线做像素对比 + 交互清单回归（拖拽、双击复位、右键菜单、键盘快捷键）。

### P5 收尾（4–6 周）
- 自研音频图调度（拓扑排序 + 缓冲复用 + 延迟补偿）替换 `AudioProcessorGraph`。
- 移除 JUCE 目标与 `patches/`、精简 CMake、打包/签名/驱动安装回归、性能与内存基线。

### 总工期

| 阶段 | 单人 | 双人并行 |
|---|---:|---:|
| P0 | 0.7 月 | 0.5 月 |
| P1 | 1.5 月 | 0.9 月 |
| P2 | 2.0 月 | 1.2 月 |
| P3 | 2.5 月 | 1.6 月 |
| P4 | 7.0 月 | 4.0 月 |
| P5 | 1.5 月 | 1.0 月 |
| 回归/缓冲（~20%） | 3.0 月 | 1.8 月 |
| **合计** | **~18 月** | **~11 月** |

（与 §0 的 16–20 人月区间一致；单人上限含调试与兼容性返工。）

> 注意：P4（GUI）接近总量 40%，且**不可压缩到 2 个月**——20 个自绘控件、450 处 `LookAndFeel` 是绘图 API 级重写。任何"3 个月换掉 JUCE"的估算都不成立。

---

## 6. 工作量分布（按代码而非阶段）

| 工作类型 | 量级 | 说明 |
|---|---|---|
| 机械替换（`String`/`File`/`XML`/`JSON`） | 约 2,000 处 | 编译错误驱动，可靠但枯燥 |
| 音频契约重写（69 个 Processor 基类） | 13k 行受影响 | 大部分 DSP 数学可原样保留 |
| GUI 重绘（20 控件 + L&F） | 21k 行 | 真正的工作量主体 |
| 新增基础设施（设备层、宿主、图、UI 框架） | 6–8k 行新代码 | Qt 路线可省掉 UI 框架部分 |
| 测试与回归 | 全量 | 当前无自动化 UI 测试，需补冒烟/截图对比 |

---

## 7. 主要风险与对策

| 风险 | 影响 | 对策 |
|---|---|---|
| VST3 编辑器嵌入与插件兼容性 | 高（产品核心） | P3 先做独立 harness，用 50+ 真实插件（含 WaveShell/IKM）回归；保留旧路径可回退 |
| 音频线程稳定性（设备切换爆音、独占模式、采样率不匹配） | 高 | P2 阶段做 8 小时 xrun 统计与 A/B 对比；保留 JUCE 实现作为对照二进制 |
| IME/中文输入、UIA 无障碍、高 DPI | 中 | Qt 路线基本免费；B 路线必须提前排期 |
| 视觉回归（字体度量差异导致布局漂移） | 中 | 尽早建立截图基线（`.screenshots/` 目前为空，需补） |
| 双轨期维护成本 | 中 | 迁移分支 + 功能冻结窗口；新功能只进新架构 |
| 32 位 PluginHost 兼容 | 中 | 新宿主同样提供 Win32 目标，IPC 协议版本化 |
| 隐性强依赖（`TrayIcon` 14、`KeyPress` 130、`PopupMenu` 67） | 中 | P0 阶段先做"JUCE 能力清单"，逐项确认替代 |
| 无自动化测试 | 高 | P0 起同步建 headless 引擎测试与截图回归 |

---

## 8. 决策建议：什么情况下**不该**做

先回答三个问题，答案决定要不要开工：

1. **动机是什么？**
   - "构建慢/依赖重/JUCE 补丁要自己维护" → **不值得**。把 `patches/juce-9.0.6-default-renderer.patch` 的改动上游化或改成运行时开关，成本约 1–2 周。
   - "想闭源商用" → 先算账：JUCE 商业授权费用 **vs** 18+ 人月重写 + 长期回归成本。除非有多条产品线共用新框架，否则授权更便宜。
   - "要跨平台" → **去掉 JUCE 反而更绑 Windows**（现有代码已大量 Win32/WinRT/WDK）。这不是理由。
   - "想要更小体积/更快启动" → 用 B 路线，但要接受 20–24 人月。
2. **是否必须闭源？** 若否，JUCE 的 AGPL/GPL 与你的 AGPLv3 完全兼容，没有法律压力。
3. **是否只做 Windows？** 若是，B 路线才成立；否则 A 路线。

**推荐决策：**

- 若动机不明确 → **不做**，把精力放在 P0 解耦（本身就能显著改善可维护性，且不阻塞任何未来路线）。
- 若确定要做 → **A 路线（Qt 6 Widgets）+ P0 先行 + P3 与 P4 并行**，设 2 个月"引擎独立"里程碑做 Go/No-Go。
- **明确不要**：一次性大爆炸重写；先换 GUI 再换引擎；在未解耦的情况下直接删 JUCE。

---

## 9. 下一步（可直接执行）

1. **P0（建议立刻做，2–3 周）**：拆分 `MainComponent`、解耦 `MixerTrack`、抽出 headless `MixerEngine`，仍用 JUCE。产出可测试的引擎，为任何路线铺路。
2. **1 周技术验证（spike）**：用 Qt 6 复刻 `FaderComponent` + `LevelMeterComponent` + 一个 `ChannelStrip`，测量绘制性能（60fps 电平表）、DPI 表现与移植工时，校准 P4 估算。
3. **能力清单**：把 450 处 `LookAndFeel`、130 处 `KeyPress`、67 处 `PopupMenu`、14 处 `TrayIcon` 逐项映射到目标框架 API，形成"无遗漏清单"（P0 交付物之一）。

> 附：本评估的量化数据可由脚本复现——统计 `Source/**/*.{cpp,h}` 中 `juce::` 引用、按目录聚合行数、提取 Top 符号。如需，我可以把扫描脚本一并加入仓库（`tools/juce_dependency_scan.ps1`）。
