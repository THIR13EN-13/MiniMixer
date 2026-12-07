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

class BluetoothLoopbackProcessor::CaptureThread  : public juce::Thread
{
public:
    CaptureThread (BluetoothLoopbackProcessor& parent, const juce::String& endpointId)
        : juce::Thread ("BT Loopback"), parent (parent), endpointId (endpointId.toStdString())
    {
    }

    void run() override
    {
        using Microsoft::WRL::ComPtr;

        ComPtr<IMMDeviceEnumerator> enumerator;
        ComPtr<IMMDevice> device;
        ComPtr<IAudioClient> audioClient;
        ComPtr<IAudioCaptureClient> captureClient;
        WAVEFORMATEX* mixFormat = nullptr;
        bool comInitializedHere = false;

        HRESULT hr = CoInitializeEx (nullptr, COINIT_APARTMENTTHREADED);
        comInitializedHere = SUCCEEDED (hr);

        hr = CoCreateInstance (kCLSID_MMDeviceEnumerator, nullptr, CLSCTX_ALL, __uuidof (IMMDeviceEnumerator), (void**) &enumerator);

        if (enumerator == nullptr)
            goto cleanup;

        // 策略：
        // 1. 显式 endpointId → 直接用
        // 2. 否则 → 遍历所有蓝牙 capture 端点，循环重试 Activate（直到手机开始播放）
        //    如果全都不行 → fallback loopback render

        bool useLoopback = false;
        bool isBtCaptureDirect = false;

        if (! endpointId.empty())
        {
            std::wstring wId;
            wId.reserve (endpointId.size());
            for (char ch : endpointId) wId += (wchar_t) ch;
            hr = enumerator->GetDevice (const_cast<LPWSTR> (wId.c_str()), &device);
        }
        else
        {
            // Step 1: 枚举所有 capture 端点，找蓝牙的，存起来
            IMMDeviceCollection* pColl = nullptr;
            hr = enumerator->EnumAudioEndpoints (eCapture, 0xF /*DEVICE_STATE_ALL*/, &pColl);
            struct BtEntry { IMMDevice* dev; std::string name; };
            std::vector<BtEntry> btDevices;

            if (SUCCEEDED (hr) && pColl)
            {
                UINT count = 0;
                pColl->GetCount (&count);
                for (UINT i = 0; i < count; ++i)
                {
                    IMMDevice* pDev = nullptr;
                    if (FAILED (pColl->Item (i, &pDev)) || !pDev) continue;

                    std::string friendly;
                    IPropertyStore* pStore = nullptr;
                    if (SUCCEEDED (pDev->OpenPropertyStore (STGM_READ, &pStore)) && pStore)
                    {
                        PROPVARIANT var; PropVariantInit (&var);
                        if (SUCCEEDED (pStore->GetValue (PKEY_Device_FriendlyName, &var)))
                        {
                            if (var.vt == VT_LPWSTR && var.pwszVal)
                            {
                                std::wstring w (var.pwszVal);
                                for (wchar_t wc : w) friendly += (char) wc;
                            }
                        }
                        PropVariantClear (&var);
                        pStore->Release();
                    }

                    bool isBt = friendly.find ("A2DP") != std::string::npos
                              || friendly.find ("SNK") != std::string::npos
                              || friendly.find ("蓝牙") != std::string::npos;

                    if (isBt)
                    {
                        char buf[512];
                        sprintf (buf, "Found BT capture: %s", friendly.c_str());
                        btDevices.push_back ({ pDev, friendly });
                    }
                    else
                    {
                        pDev->Release();
                    }
                }
                pColl->Release();
            }

            if (! btDevices.empty())
            {

                int retry = 0;
                bool activateOk = false;
                const int maxRetries = 60 * 5; // 60 秒超时（200ms × 5 = 1 秒 × 60）

                while (! threadShouldExit() && ! activateOk && retry < maxRetries)
                {
                    for (auto& entry : btDevices)
                    {
                        // ComPtr 赋值会自动 AddRef，不用手动 Release
                        IAudioClient* pAC = nullptr;
                        HRESULT hrAct = entry.dev->Activate (__uuidof (IAudioClient), CLSCTX_ALL, nullptr, (void**) &pAC);
                        if (SUCCEEDED (hrAct) && pAC)
                        {
                            device = entry.dev;
                            audioClient = pAC;    // ComPtr 自动接管 pAC 的引用
                            activateOk = true;
                            isBtCaptureDirect = true;
                            break;
                        }
                    }   // for entry in btDevices

                    if (! activateOk)
                    {
                        retry++;
                        juce::Thread::sleep (200);
                    }
                }   // while

                // btDevices 存的是裸指针（来自 EnumAudioEndpoints Item），需要手动 Release
                // 但 activateOk 时 entry.dev 已经被 ComPtr device 接管（AddRef 过），不能再 Release
                for (auto& entry : btDevices)
                {
                    if (! activateOk || entry.dev != device.Get())
                        entry.dev->Release();
                }

                if (! activateOk)
                {
                    if (threadShouldExit()) goto cleanup;
                    // 超时：fallback loopback
                    useLoopback = true;
                    isBtCaptureDirect = false;
                    hr = enumerator->GetDefaultAudioEndpoint (eRender, eConsole, &device);
                }
            }
            else
            {
                // Step 2: fallback loopback
                useLoopback = true;
                hr = enumerator->GetDefaultAudioEndpoint (eRender, eConsole, &device);
            }
        }


        // 兜底（loopback）/显式端点路径都还没有创建 IAudioClient：
        // 这里从已选端点激活，否则下面的 GetMixFormat 会解引用空指针。
        if (audioClient == nullptr)
        {
            if (device == nullptr)
                goto cleanup;

            IAudioClient* pAC = nullptr;
            if (FAILED (device->Activate (__uuidof (IAudioClient), CLSCTX_ALL, nullptr,
                                          reinterpret_cast<void**> (&pAC)))
                || pAC == nullptr)
                goto cleanup;

            audioClient = pAC;
        }

        REFERENCE_TIME hnsRequestedDuration = 10000000;

        // 用端点原生格式 Initialize！蓝牙 capture 端点只接受自己的原生采样率！
        hr = audioClient->GetMixFormat (&mixFormat);
        if (FAILED (hr) || mixFormat == nullptr)
            goto cleanup;
        {
            char buf[256];
            sprintf (buf, "Endpoint native: %dch %dHz", mixFormat->nChannels, mixFormat->nSamplesPerSec);
        }

        parent.captureSampleRate = (double) mixFormat->nSamplesPerSec;
        parent.captureNumChannels = mixFormat->nChannels;

        // 确认 graph 采样率
        {
            char buf[256];
            sprintf (buf, "Graph sr=%.0f → will SRC inside CaptureThread", parent.graphSampleRate);
        }

        // 重新 GetMixFormat（刚才释放了），Initialize 用原生格式
        hr = audioClient->GetMixFormat (&mixFormat);

        REFERENCE_TIME hnsBufferDuration = 0;
        DWORD streamFlags = useLoopback ? AUDCLNT_STREAMFLAGS_LOOPBACK : 0;
        hr = audioClient->Initialize (
            AUDCLNT_SHAREMODE_SHARED,
            streamFlags,
            hnsRequestedDuration,
            0,
            mixFormat,
            nullptr);

        {
            char buf[256];
            sprintf (buf, "Initialize %s %s", useLoopback ? "(LOOPBACK)" : "(DIRECT capture)",
                     SUCCEEDED (hr) ? "ok" : "FAILED");
        }
        if (FAILED (hr)) goto cleanup;

        hr = audioClient->GetService (__uuidof (IAudioCaptureClient), (void**) &captureClient);

        parent.capturing = true;
        hr = audioClient->Start();

        int packetCount = 0;

        // SRC：44100 → 48000，输入驱动的线性插值
        const double captureSr = parent.captureSampleRate.load();
        const double graphSr = parent.graphSampleRate;
        const bool needSrc = (captureSr > 0.0 && graphSr > 0.0 && std::abs (captureSr - graphSr) > 1.0);
        const double srcRatio = needSrc ? (graphSr / captureSr) : 1.0;

        {
            char buf[256];
            sprintf (buf, "SRC: capture=%.0f graph=%.0f need=%d ratio=%.4f",
                     captureSr, graphSr, needSrc, srcRatio);
        }

        // 预分配 buffer（避免主循环内高频 resize 导致内存碎片/崩溃）
        const int maxExpectedFrames = 2048;
        interleavedBuf.resize ((size_t) (maxExpectedFrames * srcRatio + 4) * 2);
        zerosBuf.resize ((size_t) maxExpectedFrames * 2);

        // 7. 主循环
        while (! threadShouldExit())
        {
            UINT32 packetLength = 0;
            hr = captureClient->GetNextPacketSize (&packetLength);

            if (FAILED (hr))
            {
                juce::Thread::sleep (10);
                continue;
            }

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

                    if (packetCount < 3)
                    {
                        char buf[256];
                        sprintf (buf, "packet #%d frames=%u silent=%d", packetCount, numFramesAvailable, silent);
                    }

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

                                const float s0L = captureData[idx0 * 2 + 0];
                                const float s0R = captureData[idx0 * 2 + 1];
                                const float s1L = captureData[idx1 * 2 + 0];
                                const float s1R = captureData[idx1 * 2 + 1];

                                interleavedBuf[j * 2 + 0] = (float) ((1.0 - frac) * s0L + frac * s1L);
                                interleavedBuf[j * 2 + 1] = (float) ((1.0 - frac) * s0R + frac * s1R);
                            }

                            parent.writeToFifo (interleavedBuf.data(), outFrames, 2);
                        }
                        else
                        {
                            parent.writeToFifo (captureData, numFramesAvailable, 2);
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

                    packetCount++;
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

        if (audioClient != nullptr)
        {
            audioClient->Stop();
            parent.capturing = false;
        }

    cleanup:
        if (mixFormat != nullptr)
        {
            CoTaskMemFree (mixFormat);
            mixFormat = nullptr;
        }

        captureClient = nullptr;
        audioClient = nullptr;
        device = nullptr;
        enumerator = nullptr;

        if (comInitializedHere)
            CoUninitialize();
    }

private:
    BluetoothLoopbackProcessor& parent;
    std::string endpointId;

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
bool BluetoothLoopbackProcessor::startCapture (const juce::String& endpointDeviceId)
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

    captureThread = std::make_unique<CaptureThread> (*this, endpointDeviceId);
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
