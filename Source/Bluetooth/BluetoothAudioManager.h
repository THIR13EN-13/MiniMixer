#pragma once

#include <JuceHeader.h>

//==============================================================================
/** 封装 Windows.Media.Audio.AudioPlaybackConnection 的高层接口。

    AudioPlaybackConnection 是 Windows 10 2004+ / Windows 11 内置的 API，
    让 Win32 应用也能启用系统底层的 A2DP Sink（蓝牙音频接收）功能。

    这个类负责：
    - 列出已配对的、支持 A2DP 的蓝牙设备
    - 对选中的设备开启/关闭 AudioPlaybackConnection
    - 监控连接状态（关闭 / 已开启等待连接 / 已打开正在接收音频）
    - 把变化回调给 Listener

    注意：AudioPlaybackConnection 打开后，蓝牙音频被送到**系统音频播放端点**
    （默认扬声器或耳机），不会直接变成一个录音输入设备。要让 MiniMixer 把
    蓝牙音频当作轨道输入源，需要配合 BluetoothLoopbackProcessor 用 WASAPI
    Loopback Capture 把流"抓"出来。

    如果编译时没有 C++/WinRT 头文件（MINIMIXER_WITH_WINRT=0），整个类编译成
    stub，调用全部安全返回空/失败。
*/

namespace minimixer
{
struct BluetoothDeviceInfo
{
    juce::String id;          // 设备唯一 ID（WinRT DeviceInformation.Id）
    juce::String name;        // 设备友好名称（如 "Xiaomi 13"）
    bool isPaired = false;    // 是否已配对
};

enum class BluetoothConnectionState
{
    disconnected,    // 未启用连接 / 连接已关闭
    enabledWaiting,  // StartAsync 成功，等待手机端发起连接
    opened,          // OpenAsync 成功，正在接收蓝牙音频
    error            // 出错（设备不支持 / 权限不足 / 驱动缺失）
};

class BluetoothAudioManager
{
public:
    //==============================================================================
    class Listener
    {
    public:
        virtual ~Listener() = default;

        /** 设备列表变化（新配对 / 取消配对）。 */
        virtual void bluetoothDevicesChanged() {}

        /** 某个设备的连接状态变化。 */
        virtual void bluetoothConnectionStateChanged (const juce::String& deviceId,
                                                      BluetoothConnectionState newState) {}

        /** 调用过程中出错。 */
        virtual void bluetoothErrorOccurred (const juce::String& message) {}
    };

    //==============================================================================
    BluetoothAudioManager();
    ~BluetoothAudioManager();

    //==============================================================================
    void addListener (Listener* l)    { listeners.add (l); }
    void removeListener (Listener* l) { listeners.remove (l); }

    //==============================================================================
    /** 系统是否提供 A2DP Sink API；适配器和设备由 refreshDevices 按需检测。 */
    bool isSupported() const { return runtimeSupported; }

    /** 是否当前机器有蓝牙适配器。 */
    bool isBluetoothAvailable() const { return bluetoothAvailable; }

    /** 刷新并返回已配对、支持音频播放连接的蓝牙设备列表。 */
    juce::Array<BluetoothDeviceInfo> getPairedDevices() const { return devices; }

    /** 刷新设备列表（内部异步调用）。 */
    void refreshDevices();

    //==============================================================================
    /** 对指定设备开启 AudioPlaybackConnection（StartAsync + OpenAsync）。

        流程：TryCreateFromId → StartAsync → OpenAsync
        成功后状态会变成 opened，蓝牙音频开始送到播放端点。
        返回值仅表示"已发起请求"，最终状态通过回调通知。
    */
    bool startListeningTo (const juce::String& deviceId);

    /** 释放指定设备的连接。Dispose 掉 AudioPlaybackConnection 对象。 */
    void stopListeningTo (const juce::String& deviceId);

    /** 释放所有连接（析构时自动调用）。 */
    void stopAll();

    /** 查询某台设备的当前状态。 */
    BluetoothConnectionState getState (const juce::String& deviceId) const;

    /** 返回当前处于 opened 状态的设备 ID（可能为空）。 */
    juce::String getActiveDeviceId() const;

private:
    //==============================================================================
    /** 廉价的系统能力检测；蓝牙硬件枚举延迟到实际使用时执行。 */
    bool checkRuntimeSupport();

    struct Impl;              // WinRT 实现细节藏在 cpp 里，避免头文件污染
    std::unique_ptr<Impl> impl;

    juce::ListenerList<Listener> listeners;
    juce::Array<BluetoothDeviceInfo> devices;
    std::map<juce::String, BluetoothConnectionState> states;
    bool bluetoothAvailable = false;
    bool runtimeSupported   = false;     // 系统版本检测结果（构造时决定）

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (BluetoothAudioManager)
};

} // namespace minimixer
