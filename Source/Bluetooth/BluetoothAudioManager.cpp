//==============================================================================
// BluetoothAudioManager.cpp
//==============================================================================

#include "BluetoothAudioManager.h"

#if MINIMIXER_WITH_WINRT == 1

#include <windows.h>
#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Devices.Enumeration.h>
#include <winrt/Windows.Media.Audio.h>

#ifdef min
  #undef min
#endif
#ifdef max
  #undef max
#endif

#endif // MINIMIXER_WITH_WINRT

namespace minimixer
{

#if MINIMIXER_WITH_WINRT == 1
// WinRT 实现藏在这里
struct BluetoothAudioManager::Impl
{
    winrt::Windows::Media::Audio::AudioPlaybackConnection activeConnection { nullptr };
    juce::String activeDeviceId;
};
#else
struct BluetoothAudioManager::Impl { };
#endif

//==============================================================================
BluetoothAudioManager::BluetoothAudioManager()
    : impl (std::make_unique<Impl>())
{
    runtimeSupported = checkRuntimeSupport();
}

BluetoothAudioManager::~BluetoothAudioManager()
{
    stopAll();
}

//==============================================================================
/** 检查系统是否提供 AudioPlaybackConnection，不触碰蓝牙硬件和 WinRT 设备枚举。 */
bool BluetoothAudioManager::checkRuntimeSupport()
{
#if MINIMIXER_WITH_WINRT == 1
    // AudioPlaybackConnection 从 Win10 2004 / Build 19041 起提供。
    // 这里只查询 ntdll 版本，不初始化 WinRT 蓝牙栈。
    HMODULE ntdll = GetModuleHandleW (L"ntdll.dll");

    if (ntdll == nullptr)
        return false;

    using RtlGetVersionPtr = NTSTATUS (NTAPI*) (OSVERSIONINFOEXW*);
    auto rtlGetVersion = reinterpret_cast<RtlGetVersionPtr> (
        GetProcAddress (ntdll, "RtlGetVersion"));

    if (rtlGetVersion == nullptr)
        return false;

    OSVERSIONINFOEXW version {};
    version.dwOSVersionInfoSize = sizeof (version);
    return rtlGetVersion (&version) == 0 && version.dwBuildNumber >= 19041;
#else
    return false;
#endif
}

//==============================================================================
juce::String BluetoothAudioManager::getActiveDeviceId() const
{
#if MINIMIXER_WITH_WINRT == 1
    return impl->activeDeviceId;
#else
    return {};
#endif
}

BluetoothConnectionState BluetoothAudioManager::getState (const juce::String& deviceId) const
{
    auto it = states.find (deviceId);
    if (it != states.end())
        return it->second;
    return BluetoothConnectionState::disconnected;
}

//==============================================================================
void BluetoothAudioManager::refreshDevices()
{

#if MINIMIXER_WITH_WINRT == 1
    juce::Array<BluetoothDeviceInfo> discovered;

    try
    {
        using namespace winrt::Windows::Devices::Enumeration;
        using namespace winrt::Windows::Media::Audio;

        auto sel = AudioPlaybackConnection::GetDeviceSelector();

        auto coll = DeviceInformation::FindAllAsync (sel).get();

        if (coll != nullptr)
        {

            auto iter = coll.First();
            int count = 0;

            while (iter.HasCurrent() && count < 500)
            {
                auto info = iter.Current();

                auto hName = info.Name();
                auto hId   = info.Id();
                auto name  = juce::String (winrt::to_hstring (hName).c_str());
                auto id    = juce::String (winrt::to_hstring (hId).c_str());

                // 注意：AudioPlaybackConnection.GetDeviceSelector() 返回的设备
                // 本身就是已配对的、支持 A2DP Sink 的服务端点。
                // info.Pairing().IsPaired() 对 SNK 端点可能返回 false，不要用它过滤！

                BluetoothDeviceInfo d;
                d.name = name;
                d.id = id;
                d.isPaired = true;   // selector 里的设备都已配对
                discovered.add (d);

                iter.MoveNext();
                count++;
            }

        }
        else
        {
        }
    }
    catch (const winrt::hresult_error& e)
    {
    }
    catch (...)
    {
    }

    devices = discovered;
    bluetoothAvailable = devices.size() > 0;

    listeners.call ([] (Listener& l) { l.bluetoothDevicesChanged(); });
#else
    devices.clear();
#endif
}

//==============================================================================
bool BluetoothAudioManager::startListeningTo (const juce::String& deviceId)
{
#if MINIMIXER_WITH_WINRT == 1
    try
    {
        using namespace winrt::Windows::Media::Audio;

        stopAll();


        auto conn = AudioPlaybackConnection::TryCreateFromId (winrt::to_hstring (deviceId.toStdString()));
        if (conn == nullptr)
        {
            return false;
        }

        impl->activeConnection = conn;
        impl->activeDeviceId = deviceId;

        // StartAsync 返回 IAsyncAction，.get() 返回 void，成功与否靠异常
        conn.StartAsync().get();

        states[deviceId] = BluetoothConnectionState::enabledWaiting;

        // 尝试 OpenAsync（让它变成 opened 状态；但很多设备需要手机先连接，会抛异常）
        try
        {
            conn.OpenAsync().get();
            states[deviceId] = BluetoothConnectionState::opened;
        }
        catch (...)
        {
            // 保持 enabledWaiting 等手机发起连接
        }

        listeners.call ([&] (Listener& l) {
            l.bluetoothConnectionStateChanged (deviceId, states[deviceId]);
        });
        return true;
    }
    catch (const winrt::hresult_error& e)
    {
        states[deviceId] = BluetoothConnectionState::error;
        return false;
    }
#else
    return false;
#endif
}

//==============================================================================
void BluetoothAudioManager::stopListeningTo (const juce::String& deviceId)
{
#if MINIMIXER_WITH_WINRT == 1
    if (impl->activeDeviceId == deviceId && impl->activeConnection != nullptr)
    {
        try { impl->activeConnection.Close(); } catch (...) {}
        impl->activeConnection = nullptr;
        impl->activeDeviceId.clear();
        states[deviceId] = BluetoothConnectionState::disconnected;
        listeners.call ([&] (Listener& l) {
            l.bluetoothConnectionStateChanged (deviceId, BluetoothConnectionState::disconnected);
        });
    }
#endif
}

void BluetoothAudioManager::stopAll()
{
#if MINIMIXER_WITH_WINRT == 1
    if (impl->activeConnection != nullptr)
    {
        try
        {
            // Close() → 立即停止接收；让 WinRT 底层释放对 SNK 端点的持有
            impl->activeConnection.Close();
        }
        catch (...) {}

        // Dispose：彻底释放 COM 对象，让音频栈能销毁对应的 capture 端点
        impl->activeConnection = nullptr;
        impl->activeDeviceId.clear();
    }
    states.clear();
#endif
}

} // namespace minimixer
