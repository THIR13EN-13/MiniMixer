#include "BluetoothLoopbackProcessor.h"

#if JUCE_WINDOWS
  // initguid.h 必须在所有 Windows 头之前 include，让 CLSID_*/IID_* 宏在本单元内定义
  #include <initguid.h>
  #include <windows.h>
  #include <mmdeviceapi.h>
  #include <audioclient.h>
  #include <functiondiscoverykeys_devpkey.h>
  #include <functiondiscovery.h>
  #include <wrl/client.h>

  // MMDeviceEnumerator 的 CLSID（有些 SDK 版本里 mmdeviceapi.h 没自动提供，手动定义）
  static const CLSID kCLSID_MMDeviceEnumerator =
      { 0xBCDE0395, 0xE52F, 0x467C, { 0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E } };
#endif

namespace minimixer
{

//==============================================================================
// WASAPI Loopback Capture 线程（Windows-only）
//==============================================================================
#if JUCE_WINDOWS

namespace
{

/** 读取端点属性字符串。 */
juce::String queryEndpointProperty (IMMDevice* device, REFPROPERTYKEY key)
{
    if (device == nullptr)
        return {};

    IPropertyStore* store = nullptr;
    juce::String result;

    if (SUCCEEDED (device->OpenPropertyStore (STGM_READ, &store)) && store != nullptr)
    {
        PROPVARIANT value;
        PropVariantInit (&value);

        if (SUCCEEDED (store->GetValue (key, &value))
            && value.vt == VT_LPWSTR && value.pwszVal != nullptr)
            result = juce::String (value.pwszVal);

        PropVariantClear (&value);
        store->Release();
    }

    return result;
}

/** 端点是否属于蓝牙设备（A2DP 主设备或免提设备）。

    以设备枚举名（BTHENUM / BTHHFENUM）为准，名称匹配只作为兜底，
    避免把 USB / HDMI 等普通端点误判成蓝牙端点。
*/
bool isBluetoothEndpoint (IMMDevice* device)
{
    const auto enumeratorName = queryEndpointProperty (device, PKEY_Device_EnumeratorName);

    if (enumeratorName.containsIgnoreCase ("BTH"))
        return true;

    const auto friendly = queryEndpointProperty (device, PKEY_Device_FriendlyName);

    return friendly.containsIgnoreCase ("Bluetooth")
        || friendly.containsIgnoreCase ("A2DP")
        || friendly.containsIgnoreCase ("Hands-Free")
        || friendly.containsIgnoreCase ("免提")
        || friendly.containsIgnoreCase ("蓝牙");
}

/** 枚举指定方向上的端点，返回第一个蓝牙端点（优先匹配设备名、再优先活动状态）。 */
Microsoft::WRL::ComPtr<IMMDevice> findBluetoothEndpoint (IMMDeviceEnumerator* enumerator,
                                                         EDataFlow flow,
                                                         const juce::String& deviceNameHint)
{
    Microsoft::WRL::ComPtr<IMMDevice> fallback;
    Microsoft::WRL::ComPtr<IMMDevice> matched;
    IMMDeviceCollection* collection = nullptr;

    if (enumerator == nullptr
        || FAILED (enumerator->EnumAudioEndpoints (flow, 0xF /*DEVICE_STATE_ALL*/, &collection))
        || collection == nullptr)
        return fallback;

    UINT count = 0;
    collection->GetCount (&count);

    for (UINT index = 0; index < count; ++index)
    {
        Microsoft::WRL::ComPtr<IMMDevice> candidate;
        if (FAILED (collection->Item (index, candidate.GetAddressOf())) || candidate == nullptr)
            continue;

        if (! isBluetoothEndpoint (candidate.Get()))
            continue;

        DWORD state = 0;
        const bool isActive = SUCCEEDED (candidate->GetState (&state))
                              && state == DEVICE_STATE_ACTIVE;
        const bool nameMatches = deviceNameHint.isNotEmpty()
                                 && queryEndpointProperty (candidate.Get(),
                                                           PKEY_Device_FriendlyName)
                                        .containsIgnoreCase (deviceNameHint);

        if (nameMatches && (isActive || matched == nullptr))
            matched = candidate;

        if (isActive && nameMatches)
            break;

        if (isActive && fallback == nullptr)
            fallback = candidate;
    }

    collection->Release();

    return matched != nullptr ? matched : fallback;
}

} // anonymous namespace

class BluetoothLoopbackProcessor::CaptureThread  : public juce::Thread
{
public:
    CaptureThread (BluetoothLoopbackProcessor& parent, const juce::String& endpointId,
                   const juce::String& deviceNameHint)
        : juce::Thread ("BT Loopback"), parent (parent),
          endpointId (endpointId.toStdString()), deviceName (deviceNameHint)
    {
    }

    void run() override
    {
        using Microsoft::WRL::ComPtr;

        const HRESULT hrInit = CoInitializeEx (nullptr, COINIT_APARTMENTTHREADED);
        const bool comInitializedHere = SUCCEEDED (hrInit);

        ComPtr<IMMDeviceEnumerator> enumerator;
        CoCreateInstance (kCLSID_MMDeviceEnumerator, nullptr, CLSCTX_ALL,
                          __uuidof (IMMDeviceEnumerator), (void**) &enumerator);

        if (enumerator == nullptr)
        {
            if (comInitializedHere)
                CoUninitialize();
            return;
        }

        // 会话级自愈重连：蓝牙端点在系统里显示 active 时，真实 A2DP 音频流常常还没建立，
        // 旧实现此时 Start 失败后会进入"capturing=true 但永久无声"的死状态，只能反复手动重试。
        // 现在把"选端点 → 激活 → 启动 → 采集"包进外层循环，启动失败/中途失效都会自动重建。
        while (! threadShouldExit())
        {
            ComPtr<IMMDevice> device;
            ComPtr<IAudioClient> audioClient;
            ComPtr<IAudioCaptureClient> captureClient;
            WAVEFORMATEX* mixFormat = nullptr;
            bool useLoopback = false;

            // 选源策略（避免把系统默认设备上其它程序的声音当成蓝牙输入）：
            // 1. 显式 endpointId → 直接使用；
            // 2. 蓝牙渲染端点 → loopback（A2DP 接收到的音频由系统播放到这里）；
            // 3. 蓝牙采集端点（免提麦克风）→ 直接采集；
            // 4. 最后才考虑系统默认输出，且仅当它本身就是蓝牙端点。
            const int maxAttempts = endpointId.empty() ? 300 : 1; // 端点未出现时最多等待约 60 秒

            for (int attempt = 0; attempt < maxAttempts && ! threadShouldExit(); ++attempt)
            {
                if (! endpointId.empty())
                {
                    std::wstring wId;
                    wId.reserve (endpointId.size());
                    for (char ch : endpointId) wId += (wchar_t) ch;
                    enumerator->GetDevice (const_cast<LPWSTR> (wId.c_str()), &device);
                }
                else
                {
                    auto btRender = findBluetoothEndpoint (enumerator.Get(), eRender, deviceName);

                    if (btRender != nullptr)
                    {
                        device = btRender;
                        useLoopback = true;
                    }
                    else
                    {
                        auto btCapture = findBluetoothEndpoint (enumerator.Get(), eCapture, deviceName);

                        if (btCapture != nullptr)
                        {
                            device = btCapture;
                        }
                        else
                        {
                            // 只有默认输出本身就是蓝牙设备时才 loopback 它，
                            // 否则抓到的是系统默认设备的全部声音，不是蓝牙输入。
                            Microsoft::WRL::ComPtr<IMMDevice> defaultRender;

                            if (SUCCEEDED (enumerator->GetDefaultAudioEndpoint (eRender, eConsole,
                                                                                defaultRender.GetAddressOf()))
                                && defaultRender != nullptr && isBluetoothEndpoint (defaultRender.Get()))
                            {
                                device = defaultRender;
                                useLoopback = true;
                            }
                        }
                    }
                }

                if (device != nullptr)
                    break;

                juce::Thread::sleep (200);
            }

            if (device == nullptr)
            {
                juce::Logger::writeToLog ("蓝牙输入：未找到可用的蓝牙音频端点，已停止采集（不会回退到系统默认设备）");
                break;
            }

            // 激活 + 初始化 + 启动（带重试，覆盖蓝牙端点未就绪的窗口）。
            // 每次尝试前重置 COM 对象，任一步失败都等待后重试，只有 Start 成功才进入采集。
            HRESULT hr = S_OK;
            bool started = false;

            for (int attempt = 0; attempt < 200 && ! threadShouldExit(); ++attempt)
            {
                captureClient = nullptr;
                audioClient = nullptr;

                if (mixFormat != nullptr)
                {
                    CoTaskMemFree (mixFormat);
                    mixFormat = nullptr;
                }

                IAudioClient* pAC = nullptr;
                if (FAILED (device->Activate (__uuidof (IAudioClient), CLSCTX_ALL, nullptr,
                                              reinterpret_cast<void**> (&pAC)))
                    || pAC == nullptr)
                {
                    juce::Thread::sleep (300);
                    continue;
                }

                audioClient = pAC;

                // 用端点原生格式 Initialize！蓝牙 capture 端点只接受自己的原生采样率！
                if (FAILED (audioClient->GetMixFormat (&mixFormat)) || mixFormat == nullptr)
                {
                    juce::Thread::sleep (300);
                    continue;
                }

                parent.captureSampleRate = (double) mixFormat->nSamplesPerSec;
                parent.captureNumChannels = mixFormat->nChannels;

                const DWORD streamFlags = useLoopback ? AUDCLNT_STREAMFLAGS_LOOPBACK : 0;
                hr = audioClient->Initialize (AUDCLNT_SHAREMODE_SHARED, streamFlags,
                                              10000000, 0, mixFormat, nullptr);

                if (FAILED (hr))
                {
                    juce::Thread::sleep (300);
                    continue;
                }

                if (FAILED (audioClient->GetService (__uuidof (IAudioCaptureClient),
                                                     (void**) &captureClient))
                    || captureClient == nullptr)
                {
                    juce::Thread::sleep (300);
                    continue;
                }

                hr = audioClient->Start();

                if (FAILED (hr))
                {
                    juce::Thread::sleep (300);
                    continue;
                }

                started = true;
                break;
            }

            if (! started)
            {
                // 端点可能已失效：回到外层重新选端点（被要求退出时外层循环会结束）。
                juce::Logger::writeToLog ("蓝牙输入：音频流启动失败，重新选择端点重试");
                juce::Thread::sleep (1000);
                continue;
            }

            parent.capturing = true;   // 只有 Start 成功才置位

            // SRC：44100 → 48000，输入驱动的线性插值
            const double captureSr = parent.captureSampleRate.load();
            const double graphSr = parent.graphSampleRate;
            const bool needSrc = (captureSr > 0.0 && graphSr > 0.0 && std::abs (captureSr - graphSr) > 1.0);
            const double srcRatio = needSrc ? (graphSr / captureSr) : 1.0;

            // 端点原生通道数（免提麦克风常见为单声道），一律转成 FIFO 需要的立体声。
            const int captureChannels = juce::jmax (1, parent.captureNumChannels.load());

            // 预分配 buffer（避免主循环内高频 resize 导致内存碎片/崩溃）
            const int maxExpectedFrames = 2048;
            interleavedBuf.resize ((size_t) (maxExpectedFrames * srcRatio + 4) * 2);
            zerosBuf.resize ((size_t) maxExpectedFrames * 2);

            // 采集主循环（带失效检测：持续失败则跳出，由外层循环重建会话）。
            int consecutiveFailures = 0;

            while (! threadShouldExit())
            {
                UINT32 packetLength = 0;
                hr = captureClient->GetNextPacketSize (&packetLength);

                if (FAILED (hr))
                {
                    // 持续失败（如 AUDCLNT_E_NOT_INITIALIZED / 设备失效）说明流已死，
                    // 跳出重建会话，而不是无限 sleep 无声。
                    if (++consecutiveFailures > 300)
                        break;

                    juce::Thread::sleep (10);
                    continue;
                }

                consecutiveFailures = 0;

                while (packetLength != 0 && ! threadShouldExit())
                {
                    BYTE* data = nullptr;
                    UINT32 numFramesAvailable = 0;
                    DWORD flags = 0;

                    hr = captureClient->GetBuffer (&data, &numFramesAvailable, &flags, nullptr, nullptr);

                    if (SUCCEEDED (hr) && numFramesAvailable > 0)
                    {
                        const bool silent = (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0;
                        const float* captureData = reinterpret_cast<const float*> (data);

                        if (! silent)
                        {
                            if (needSrc && srcRatio != 1.0)
                            {
                                // 输出驱动 SRC：每个 packet 独立，从 input 位置 0 开始
                                const int maxOutAvailable = (int) interleavedBuf.size() / 2;
                                const int outFrames = juce::jmin ((int) (numFramesAvailable * srcRatio + 0.5), maxOutAvailable);

                                for (int j = 0; j < outFrames; ++j)
                                {
                                    // j 是输出样本索引，对应的输入位置（packet 内）= j / srcRatio
                                    const double inputPos = (double) j / srcRatio;
                                    const int idx0 = juce::jmax (0, juce::jmin ((int) std::floor (inputPos), (int) numFramesAvailable - 1));
                                    const int idx1 = juce::jmin (idx0 + 1, (int) numFramesAvailable - 1);
                                    const double frac = inputPos - (double) idx0;

                                    for (int channel = 0; channel < 2; ++channel)
                                    {
                                        const int sourceChannel = captureChannels == 1
                                                                      ? 0
                                                                      : juce::jmin (channel, captureChannels - 1);
                                        const float s0 = captureData[idx0 * captureChannels + sourceChannel];
                                        const float s1 = captureData[idx1 * captureChannels + sourceChannel];

                                        interleavedBuf[j * 2 + channel] = (float) ((1.0 - frac) * s0 + frac * s1);
                                    }
                                }

                                parent.writeToFifo (interleavedBuf.data(), outFrames, 2);
                            }
                            else if (captureChannels == 2)
                            {
                                parent.writeToFifo (captureData, numFramesAvailable, 2);
                            }
                            else
                            {
                                // 单声道或多声道端点：转换成 FIFO 需要的交错立体声。
                                const int needed = (int) numFramesAvailable * 2;

                                if ((int) interleavedBuf.size() < needed)
                                    interleavedBuf.resize ((size_t) needed, 0.0f);

                                for (UINT frame = 0; frame < numFramesAvailable; ++frame)
                                {
                                    const float left = captureData[frame * captureChannels];
                                    const float right = captureChannels > 1
                                                            ? captureData[frame * captureChannels + 1]
                                                            : left;
                                    interleavedBuf[frame * 2 + 0] = left;
                                    interleavedBuf[frame * 2 + 1] = right;
                                }

                                parent.writeToFifo (interleavedBuf.data(), (int) numFramesAvailable, 2);
                            }
                        }
                        else
                        {
                            // silent：直接用预分配的零 buffer
                            if (zerosBuf.size() < (size_t) numFramesAvailable * 2)
                                zerosBuf.resize ((size_t) numFramesAvailable * 2, 0.0f);
                            else
                                std::fill (zerosBuf.begin(), zerosBuf.begin() + numFramesAvailable * 2, 0.0f);
                            parent.writeToFifo (zerosBuf.data(), numFramesAvailable, 2);
                        }
                    }

                    if (numFramesAvailable > 0 && SUCCEEDED (hr))
                        captureClient->ReleaseBuffer (numFramesAvailable);

                    hr = captureClient->GetNextPacketSize (&packetLength);
                    if (FAILED (hr))
                        packetLength = 0;
                }

                const double waitMs = (packetLength > 0)
                    ? (double) packetLength / captureSr * 500.0
                    : 5.0;
                juce::Thread::sleep (juce::jmax (1, (int) waitMs));
            }

            // 会话清理：主动 stopCapture 时外层循环结束；失效跳出时外层循环重建会话。
            parent.capturing = false;

            if (audioClient != nullptr)
                audioClient->Stop();

            if (mixFormat != nullptr)
                CoTaskMemFree (mixFormat);

            captureClient = nullptr;
            audioClient = nullptr;
            device = nullptr;
        }

        parent.capturing = false;

        if (comInitializedHere)
            CoUninitialize();
    }

private:
    BluetoothLoopbackProcessor& parent;
    std::string endpointId;
    juce::String deviceName;

    // SRC buffer（预分配，避免高频 resize）
    std::vector<float> interleavedBuf;
    std::vector<float> zerosBuf;
};

#else  // !JUCE_WINDOWS — stub

class BluetoothLoopbackProcessor::CaptureThread  : public juce::Thread
{
public:
    CaptureThread (BluetoothLoopbackProcessor&, const juce::String&)
        : juce::Thread ("BT Loopback (stub)"), parent (*this) {}
    void run() override
    {
        while (! threadShouldExit())
            juce::Thread::sleep (100);
    }
private:
    BluetoothLoopbackProcessor& parent;   // 仅占位，实际上 stub 不做任何事
};

#endif // JUCE_WINDOWS

//==============================================================================
BluetoothLoopbackProcessor::BluetoothLoopbackProcessor()
    : juce::AudioProcessor (juce::AudioProcessor::BusesProperties()
                                .withOutput ("Output", juce::AudioChannelSet::stereo(), true))
{
}

BluetoothLoopbackProcessor::~BluetoothLoopbackProcessor()
{
    stopCapture();
}

void BluetoothLoopbackProcessor::prepareToPlay (double sampleRate, int maximumExpectedSamplesPerBlock)
{
    graphSampleRate = sampleRate;
    graphBlockSize = maximumExpectedSamplesPerBlock;

    // 未使用蓝牙时不保留 2 秒环形缓冲；首次 startCapture 时再分配。
}

void BluetoothLoopbackProcessor::releaseResources()
{
    stopCapture();
    fifo.reset();
    ringBuffer.reset();
}

bool BluetoothLoopbackProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    return layouts.getMainOutputChannelSet() == juce::AudioChannelSet::stereo();
}

//==============================================================================
// CaptureThread 写入入口（线程安全）
//==============================================================================
void BluetoothLoopbackProcessor::writeToFifo (const float* src, int numFrames, int numChannels)
{
    if (fifo == nullptr || ringBuffer == nullptr || numFrames <= 0)
        return;

    // WASAPI loopback 确认是 2 通道，直接写，不做通道转换（避免 vector 临时分配）
    if (numChannels != 2 || src == nullptr)
        return;

    int start1 = 0, size1 = 0, start2 = 0, size2 = 0;
    fifo->prepareToWrite (numFrames, start1, size1, start2, size2);

    float* dst = ringBuffer.get();
    const int totalRingFrames = fifo->getTotalSize();

    auto copyBlock = [&] (int offsetFrame, int count)
    {
        if (count <= 0) return;
        if (offsetFrame < 0 || offsetFrame + count > totalRingFrames)
        {
            count = juce::jmin (count, totalRingFrames - juce::jmax (0, offsetFrame));
            if (count <= 0) return;
        }
        // 直接 memcpy（fifo 保证 start1+size1 <= totalSize，start2+size2 <= totalSize）
        std::memcpy (dst + offsetFrame * 2, src, (size_t) count * 2 * sizeof (float));
        src += count * 2;
    };

    copyBlock (start1, size1);
    if (size2 > 0) copyBlock (start2, size2);

    fifo->finishedWrite (size1 + size2);
}

//==============================================================================
void BluetoothLoopbackProcessor::processBlock (juce::AudioBuffer<float>& buffer,
                                                juce::MidiBuffer& /*midi*/)
{
    // SEH 保护：捕获 access violation 让我们知道崩在哪

    __try
    {
        processBlockInternal (buffer);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        buffer.clear();
    }
}

void BluetoothLoopbackProcessor::processBlockInternal (juce::AudioBuffer<float>& buffer)
{
    buffer.clear();

    if (fifo == nullptr || ! capturing.load())
        return;

    const int numSamples = buffer.getNumSamples();
    const int available = fifo->getNumReady();

    if (available <= 0)
        return;

    const int toRead = juce::jmin (numSamples, available);

    int start1 = 0, size1 = 0, start2 = 0, size2 = 0;
    fifo->prepareToRead (toRead, start1, size1, start2, size2);

    const float* ring = ringBuffer.get();
    float* outL = buffer.getWritePointer (0);
    float* outR = buffer.getWritePointer (1, 0);

    auto copyBlock = [&] (int offsetFrame, int count)
    {
        if (count <= 0) return;
        // 交错 stereo → 分离 L/R
        for (int i = 0; i < count; ++i)
        {
            outL[i] = ring[(offsetFrame + i) * 2 + 0];
            outR[i] = ring[(offsetFrame + i) * 2 + 1];
        }
        outL += count;
        outR += count;
    };

    copyBlock (start1, size1);
    if (size2 > 0) copyBlock (start2, size2);

    fifo->finishedRead (size1 + size2);
}

//==============================================================================
bool BluetoothLoopbackProcessor::startCapture (const juce::String& endpointDeviceId,
                                               const juce::String& deviceNameHint)
{
    if (capturing.load())
        return true;

    if (fifo == nullptr || ringBuffer == nullptr)
    {
        // 此处由非实时的控制线程调用，分配不会阻塞音频回调。
        const int fifoSamples = static_cast<int> (graphSampleRate * 2.0);
        fifo = std::make_unique<juce::AbstractFifo> (juce::nextPowerOfTwo (fifoSamples));
        ringBuffer = std::make_unique<float[]> (fifo->getTotalSize() * kRingChannels);
    }

    if (captureThread != nullptr)
        captureThread->stopThread (2000);

    captureThread = std::make_unique<CaptureThread> (*this, endpointDeviceId, deviceNameHint);
    captureThread->startThread();

    // 给 COM 初始化 + WASAPI 启动一点时间
    juce::Thread::sleep (150);
    return capturing.load();
}

void BluetoothLoopbackProcessor::stopCapture()
{
    capturing = false;

    if (captureThread != nullptr)
    {
        captureThread->signalThreadShouldExit();
        // 只等 300ms，超时放弃——进程退出时 OS 回收线程
        captureThread->stopThread (300);
        captureThread.reset();
    }
}

} // namespace minimixer
