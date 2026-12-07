#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <setupapi.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <functiondiscoverykeys_devpkey.h>
#include <timeapi.h>
#include <wrl/client.h>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <deque>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace
{
    constexpr REFERENCE_TIME bufferDuration = 1000000; // 100 ms
    volatile bool stopRequested = false;

    template <typename T>
    T minValue(T a, T b)
    {
        return a < b ? a : b;
    }

    void check(HRESULT hr, const char* operation)
    {
        if (SUCCEEDED(hr))
            return;

        std::ostringstream message;
        message << operation << " failed, HRESULT=0x" << std::hex << static_cast<unsigned long>(hr);
        throw std::runtime_error(message.str());
    }

    std::wstring lower(std::wstring value)
    {
        for (auto& c : value)
            c = static_cast<wchar_t>(std::towlower(c));
        return value;
    }

    std::wstring readProperty(IPropertyStore* store, REFPROPERTYKEY key)
    {
        PROPVARIANT value;
        PropVariantInit(&value);
        const auto hr = store->GetValue(key, &value);
        std::wstring result;
        if (SUCCEEDED(hr) && value.vt == VT_LPWSTR && value.pwszVal != nullptr)
            result = value.pwszVal;
        PropVariantClear(&value);
        return result;
    }

    struct DeviceInfo
    {
        ComPtr<IMMDevice> device;
        std::wstring id;
        std::wstring name;
        std::wstring description;
        std::wstring interfaceName;
    };

    DeviceInfo describeDevice(IMMDevice* device)
    {
        DeviceInfo info;
        info.device = device;

        LPWSTR id = nullptr;
        check(device->GetId(&id), "IMMDevice::GetId");
        info.id = id;
        CoTaskMemFree(id);

        ComPtr<IPropertyStore> store;
        check(device->OpenPropertyStore(STGM_READ, &store), "IMMDevice::OpenPropertyStore");
        info.name = readProperty(store.Get(), PKEY_Device_FriendlyName);
        info.description = readProperty(store.Get(), PKEY_Device_DeviceDesc);
        info.interfaceName = readProperty(store.Get(), PKEY_DeviceInterface_FriendlyName);
        return info;
    }

    std::vector<DeviceInfo> enumerateDevices(IMMDeviceEnumerator* enumerator, EDataFlow flow)
    {
        ComPtr<IMMDeviceCollection> collection;
        check(enumerator->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, &collection),
              "IMMDeviceEnumerator::EnumAudioEndpoints");

        UINT count = 0;
        check(collection->GetCount(&count), "IMMDeviceCollection::GetCount");
        std::vector<DeviceInfo> devices;
        for (UINT i = 0; i < count; ++i)
        {
            ComPtr<IMMDevice> device;
            check(collection->Item(i, &device), "IMMDeviceCollection::Item");
            devices.push_back(describeDevice(device.Get()));
        }
        return devices;
    }

    DeviceInfo findDevice(IMMDeviceEnumerator* enumerator, EDataFlow flow, const std::wstring& query)
    {
        if (lower(query) == L"default")
        {
            ComPtr<IMMDevice> device;
            check(enumerator->GetDefaultAudioEndpoint(flow, eConsole, &device),
                  "IMMDeviceEnumerator::GetDefaultAudioEndpoint");
            return describeDevice(device.Get());
        }

        const auto devices = enumerateDevices(enumerator, flow);
        const auto needle = lower(query);
        std::vector<DeviceInfo> matches;
        for (const auto& device : devices)
        {
            auto searchable = lower(device.id + L"\n" + device.name + L"\n"
                                    + device.description + L"\n" + device.interfaceName);
            if (searchable.find(needle) != std::wstring::npos)
                matches.push_back(device);
        }

        if (matches.empty())
            throw std::runtime_error("No active audio endpoint matches the supplied name");
        if (matches.size() > 1)
        {
            for (const auto& device : matches)
            {
                if (lower(device.name) == needle || lower(device.id) == needle)
                    return device;
            }
            throw std::runtime_error("More than one endpoint matches; use a more specific name");
        }
        return matches.front();
    }

    void printMixFormat(IMMDevice* device)
    {
        ComPtr<IAudioClient> client;
        const auto activateResult = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL,
                                                     nullptr, &client);
        if (FAILED(activateResult))
            return;

        WAVEFORMATEX* format = nullptr;
        if (SUCCEEDED(client->GetMixFormat(&format)) && format != nullptr)
        {
            std::wcout << L"    Mix: " << format->nSamplesPerSec << L" Hz, "
                       << format->nChannels << L" channels, "
                       << format->wBitsPerSample << L" bits\n";
            CoTaskMemFree(format);
        }
    }

    void listDevices(IMMDeviceEnumerator* enumerator)
    {
        for (const auto flow : { eRender, eCapture })
        {
            std::wcout << (flow == eRender ? L"\n[Render]\n" : L"\n[Capture]\n");
            const auto devices = enumerateDevices(enumerator, flow);
            for (const auto& device : devices)
            {
                std::wcout << L"  " << device.name;
                if (!device.description.empty() && device.description != device.name)
                    std::wcout << L" | " << device.description;
                if (!device.interfaceName.empty() && device.interfaceName != device.description)
                    std::wcout << L" | " << device.interfaceName;
                std::wcout << L"\n    ID: " << device.id << L"\n";
                printMixFormat(device.device.Get());
            }
        }
    }

    WAVEFORMATEXTENSIBLE stereoFloatFormat(DWORD sampleRate)
    {
        WAVEFORMATEXTENSIBLE format{};
        format.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
        format.Format.nChannels = 2;
        format.Format.nSamplesPerSec = sampleRate;
        format.Format.wBitsPerSample = 32;
        format.Format.nBlockAlign = 8;
        format.Format.nAvgBytesPerSec = sampleRate * 8;
        format.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
        format.Samples.wValidBitsPerSample = 32;
        format.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
        static const GUID ieeeFloatSubtype =
            { 0x00000003, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };
        format.SubFormat = ieeeFloatSubtype;
        return format;
    }

    ComPtr<IAudioClient> createClient(IMMDevice* device)
    {
        ComPtr<IAudioClient> client;
        check(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client),
              "IMMDevice::Activate(IAudioClient)");
        return client;
    }

    DWORD getMixSampleRate(IMMDevice* device)
    {
        auto client = createClient(device);
        WAVEFORMATEX* mix = nullptr;
        check(client->GetMixFormat(&mix), "IAudioClient::GetMixFormat");
        const DWORD rate = mix->nSamplesPerSec;
        CoTaskMemFree(mix);
        return rate;
    }

    BOOL WINAPI consoleHandler(DWORD type)
    {
        if (type == CTRL_C_EVENT || type == CTRL_BREAK_EVENT
            || type == CTRL_CLOSE_EVENT || type == CTRL_LOGOFF_EVENT || type == CTRL_SHUTDOWN_EVENT)
        {
            stopRequested = true;
            return TRUE;
        }
        return FALSE;
    }

    class AsioVadAttachment final
    {
    public:
        AsioVadAttachment()
            : input_{ controlMagic, GetCurrentProcessId(), 0 }
        {
            HDEVINFO infoSet = SetupDiGetClassDevsA(&asioVadInterface, nullptr, nullptr,
                                                    DIGCF_DEVICEINTERFACE | DIGCF_PRESENT);
            if (infoSet == INVALID_HANDLE_VALUE)
                throw std::runtime_error("SetupDiGetClassDevsA failed with Win32 error "
                    + std::to_string(GetLastError()));

            SP_DEVICE_INTERFACE_DATA interfaceData{};
            interfaceData.cbSize = sizeof(interfaceData);
            if (!SetupDiEnumDeviceInterfaces(infoSet, nullptr, &asioVadInterface, 0, &interfaceData))
            {
                const DWORD error = GetLastError();
                SetupDiDestroyDeviceInfoList(infoSet);
                throw std::runtime_error("SetupDiEnumDeviceInterfaces failed with Win32 error "
                    + std::to_string(error));
            }

            std::vector<BYTE> detailStorage(1032);
            auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_A*>(detailStorage.data());
            detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_A);
            if (!SetupDiGetDeviceInterfaceDetailA(infoSet, &interfaceData, detail,
                                                  static_cast<DWORD>(detailStorage.size()),
                                                  nullptr, nullptr))
            {
                const DWORD error = GetLastError();
                SetupDiDestroyDeviceInfoList(infoSet);
                throw std::runtime_error("SetupDiGetDeviceInterfaceDetailA failed with Win32 error "
                    + std::to_string(error));
            }
            devicePath_ = detail->DevicePath;
            SetupDiDestroyDeviceInfoList(infoSet);

            device_ = CreateFileA(devicePath_.c_str(), GENERIC_READ | GENERIC_WRITE,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                  FILE_ATTRIBUTE_NORMAL, nullptr);
            if (device_ == INVALID_HANDLE_VALUE)
                throw std::runtime_error("CreateFileA(ASIOVADPRO) failed with Win32 error "
                    + std::to_string(GetLastError()));

            DWORD returned = 0;
            if (!DeviceIoControl(device_, attachIoctl, &input_, sizeof(input_),
                                 &output_, sizeof(output_), &returned, nullptr))
            {
                const DWORD error = GetLastError();
                CloseHandle(device_);
                device_ = INVALID_HANDLE_VALUE;
                throw std::runtime_error("Attach DeviceIoControl failed with Win32 error "
                    + std::to_string(error));
            }
            attached_ = true;
            if (returned != sizeof(output_) || output_.magic != controlMagic)
            {
                detach();
                throw std::runtime_error("Attach returned an invalid response");
            }
        }

        ~AsioVadAttachment()
        {
            detach();
        }

        AsioVadAttachment(const AsioVadAttachment&) = delete;
        AsioVadAttachment& operator=(const AsioVadAttachment&) = delete;

        bool detach()
        {
            if (!attached_)
                return true;
            DWORD returned = 0;
            const BOOL result = DeviceIoControl(device_, detachIoctl, &input_, sizeof(input_),
                                                nullptr, 0, &returned, nullptr);
            detachError_ = result ? ERROR_SUCCESS : GetLastError();
            attached_ = false;
            CloseHandle(device_);
            device_ = INVALID_HANDLE_VALUE;
            return result != FALSE;
        }

        uint32_t processId() const { return input_.processId; }
        uint32_t magic() const { return output_.magic; }
        uint32_t timerResolution() const { return output_.timerResolution; }
        uint32_t status() const { return output_.status; }
        DWORD detachError() const { return detachError_; }
        const std::string& devicePath() const { return devicePath_; }

    private:
        struct ControlHeader
        {
            uint32_t magic;
            uint32_t processId;
            uint32_t mode;
        };
        struct AttachResult
        {
            uint32_t magic;
            uint32_t timerResolution;
            uint32_t status;
        };

        static constexpr uint32_t controlMagic = 0x0131CA6D;
        static constexpr DWORD attachIoctl = 0x9C402410;
        static constexpr DWORD detachIoctl = 0x9C402414;
        inline static const GUID asioVadInterface =
            { 0x5B722BF8, 0xF0AB, 0x47EE, { 0xB9, 0xC8, 0x8D, 0x61, 0xD3, 0x13, 0x75, 0xA2 } };

        HANDLE device_ = INVALID_HANDLE_VALUE;
        std::string devicePath_;
        ControlHeader input_;
        AttachResult output_{};
        DWORD detachError_ = ERROR_SUCCESS;
        bool attached_ = false;
    };

    int routeAudio(IMMDeviceEnumerator* enumerator, const std::wstring& sourceQuery,
                   const std::wstring& destinationQuery, int seconds)
    {
        DeviceInfo source;
        bool captureEndpoint = false;
        try
        {
            source = findDevice(enumerator, eRender, sourceQuery);
        }
        catch (const std::runtime_error&)
        {
            source = findDevice(enumerator, eCapture, sourceQuery);
            captureEndpoint = true;
        }
        auto destination = findDevice(enumerator, eRender, destinationQuery);
        if (source.id == destination.id)
            throw std::runtime_error("Source and destination must be different endpoints");

        const DWORD sampleRate = getMixSampleRate(source.device.Get());
        std::unique_ptr<AsioVadAttachment> asioAttachment;
        const std::wstring driverNames = lower(source.name + L" " + source.description + L" "
            + source.interfaceName + L" " + destination.name + L" " + destination.description
            + L" " + destination.interfaceName);
        if (driverNames.find(L"asiovadpro") != std::wstring::npos)
        {
            asioAttachment = std::make_unique<AsioVadAttachment>();
            std::printf("ASIOVADPRO_ATTACH PID=%u TimerResolution=%u (%.3f ms)\n",
                asioAttachment->processId(), asioAttachment->timerResolution(),
                asioAttachment->timerResolution() / 10000.0);
        }

        std::wcout << L"Source:      " << source.name << L" | " << source.description
                   << L"\nDestination: " << destination.name << L" | " << destination.description
                   << L"\nFormat:      " << sampleRate << L" Hz stereo float\n";

        auto captureClient = createClient(source.device.Get());
        auto renderClient = createClient(destination.device.Get());
        auto format = stereoFloatFormat(sampleRate);

        DWORD captureFlags = AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM
                             | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
        if (! captureEndpoint)
            captureFlags |= AUDCLNT_STREAMFLAGS_LOOPBACK;
        check(captureClient->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                        captureFlags,
                                        bufferDuration, 0, &format.Format, nullptr),
              "Loopback IAudioClient::Initialize");
        check(renderClient->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                       AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM
                                           | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                                       bufferDuration, 0, &format.Format, nullptr),
              "Render IAudioClient::Initialize");

        ComPtr<IAudioCaptureClient> capture;
        ComPtr<IAudioRenderClient> render;
        check(captureClient->GetService(__uuidof(IAudioCaptureClient), &capture),
              "GetService(IAudioCaptureClient)");
        check(renderClient->GetService(__uuidof(IAudioRenderClient), &render),
              "GetService(IAudioRenderClient)");

        UINT32 renderBufferFrames = 0;
        check(renderClient->GetBufferSize(&renderBufferFrames), "Render GetBufferSize");
        UINT32 captureBufferFrames = 0;
        check(captureClient->GetBufferSize(&captureBufferFrames), "Capture GetBufferSize");
        std::printf("Buffers: capture=%.1f ms render=%.1f ms\n",
            captureBufferFrames * 1000.0 / sampleRate, renderBufferFrames * 1000.0 / sampleRate);

        std::deque<float> fifo;
        uint64_t capturedFrames = 0;
        uint64_t renderedFrames = 0;
        uint64_t underrunFrames = 0;
        uint64_t droppedFrames = 0;
        float peak = 0.0f;
        bool renderStarted = false;
        const auto started = std::chrono::steady_clock::now();
        auto lastReport = started;

        stopRequested = false;
        SetConsoleCtrlHandler(consoleHandler, TRUE);
        check(captureClient->Start(), "Capture Start");

        while (!stopRequested)
        {
            const auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::steady_clock::now() - started).count();
            if (seconds > 0 && elapsed >= seconds)
                break;

            for (;;)
            {
                UINT32 packetFrames = 0;
                check(capture->GetNextPacketSize(&packetFrames), "GetNextPacketSize");
                if (packetFrames == 0)
                    break;

                BYTE* data = nullptr;
                UINT32 frames = 0;
                DWORD flags = 0;
                check(capture->GetBuffer(&data, &frames, &flags, nullptr, nullptr), "Capture GetBuffer");
                const bool silent = data == nullptr || (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0;
                const auto* samples = reinterpret_cast<const float*>(data);

                for (UINT32 i = 0; i < frames; ++i)
                {
                    const float left = silent ? 0.0f : samples[i * 2];
                    const float right = silent ? 0.0f : samples[i * 2 + 1];
                    peak = std::fabs(left) > peak ? std::fabs(left) : peak;
                    peak = std::fabs(right) > peak ? std::fabs(right) : peak;
                    fifo.push_back(left);
                    fifo.push_back(right);
                }
                capturedFrames += frames;
                check(capture->ReleaseBuffer(frames), "Capture ReleaseBuffer");
            }

            const size_t queuedFrames = fifo.size() / 2;
            const size_t maxQueuedFrames = sampleRate; // 限制最长排队到一秒
            if (queuedFrames > maxQueuedFrames)
            {
                const size_t count = queuedFrames - maxQueuedFrames;
                fifo.erase(fifo.begin(), fifo.begin() + count * 2);
                droppedFrames += count;
            }

            if (!renderStarted && fifo.size() / 2 >= sampleRate / 10)
            {
                check(renderClient->Start(), "Render Start");
                renderStarted = true;
            }

            if (renderStarted)
            {
                UINT32 padding = 0;
                check(renderClient->GetCurrentPadding(&padding), "Render GetCurrentPadding");
                const UINT32 available = padding < renderBufferFrames ? renderBufferFrames - padding : 0;
                if (available > 0)
                {
                    BYTE* data = nullptr;
                    check(render->GetBuffer(available, &data), "Render GetBuffer");
                    auto* output = reinterpret_cast<float*>(data);
                    const UINT32 frames = minValue<UINT32>(available,
                        static_cast<UINT32>(fifo.size() / 2));
                    for (UINT32 i = 0; i < frames * 2; ++i)
                    {
                        output[i] = fifo.front();
                        fifo.pop_front();
                    }
                    for (UINT32 i = frames * 2; i < available * 2; ++i)
                        output[i] = 0.0f;
                    renderedFrames += frames;
                    underrunFrames += available - frames;
                    check(render->ReleaseBuffer(available, 0), "Render ReleaseBuffer");
                }
            }

            const auto now = std::chrono::steady_clock::now();
            if (std::chrono::duration_cast<std::chrono::milliseconds>(now - lastReport).count() >= 1000)
            {
                std::printf("Captured=%llu Rendered=%llu Queue=%zu ms Underrun=%llu ms Dropped=%llu ms Peak=%.6f\n",
                    static_cast<unsigned long long>(capturedFrames),
                    static_cast<unsigned long long>(renderedFrames),
                    fifo.size() / 2 * 1000 / sampleRate,
                    static_cast<unsigned long long>(underrunFrames * 1000 / sampleRate),
                    static_cast<unsigned long long>(droppedFrames * 1000 / sampleRate), peak);
                lastReport = now;
            }
            Sleep(5);
        }

        captureClient->Stop();
        if (renderStarted)
            renderClient->Stop();
        SetConsoleCtrlHandler(consoleHandler, FALSE);
        if (asioAttachment)
        {
            const bool detached = asioAttachment->detach();
            std::printf("ASIOVADPRO_DETACH %s\n",
                detached ? "OK" : "FAILED");
        }

        std::printf("Finished. Captured=%llu Rendered=%llu Underrun=%llu ms Dropped=%llu ms Peak=%.6f\n",
            static_cast<unsigned long long>(capturedFrames),
            static_cast<unsigned long long>(renderedFrames),
            static_cast<unsigned long long>(underrunFrames * 1000 / sampleRate),
            static_cast<unsigned long long>(droppedFrames * 1000 / sampleRate), peak);
        return capturedFrames > 0 && renderStarted ? 0 : 2;
    }

    int playTone(IMMDeviceEnumerator* enumerator, const std::wstring& destinationQuery, int seconds)
    {
        auto destination = findDevice(enumerator, eRender, destinationQuery);
        const DWORD sampleRate = getMixSampleRate(destination.device.Get());
        auto client = createClient(destination.device.Get());
        auto format = stereoFloatFormat(sampleRate);
        check(client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                 AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM
                                     | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                                 bufferDuration, 0, &format.Format, nullptr),
              "Tone IAudioClient::Initialize");

        ComPtr<IAudioRenderClient> render;
        check(client->GetService(__uuidof(IAudioRenderClient), &render),
              "Tone GetService(IAudioRenderClient)");
        UINT32 bufferFrames = 0;
        check(client->GetBufferSize(&bufferFrames), "Tone GetBufferSize");

        constexpr double pi = 3.14159265358979323846;
        double phase = 0.0;
        uint64_t generatedFrames = 0;
        auto fill = [&](UINT32 frames)
        {
            if (frames == 0)
                return;
            BYTE* data = nullptr;
            check(render->GetBuffer(frames, &data), "Tone GetBuffer");
            auto* output = reinterpret_cast<float*>(data);
            for (UINT32 i = 0; i < frames; ++i)
            {
                output[i * 2] = static_cast<float>(0.12 * std::sin(phase));
                output[i * 2 + 1] = static_cast<float>(0.12 * std::sin(phase * 1.5));
                phase += 2.0 * pi * 440.0 / sampleRate;
                if (phase >= 2.0 * pi)
                    phase -= 2.0 * pi;
            }
            check(render->ReleaseBuffer(frames, 0), "Tone ReleaseBuffer");
            generatedFrames += frames;
        };

        std::printf("Tone buffer: %.1f ms\n", bufferFrames * 1000.0 / sampleRate);
        std::wcout << L"Tone output: " << destination.name << L" | " << destination.description
                   << L"\n440/660 Hz, gain 0.12\n";
        stopRequested = false;
        SetConsoleCtrlHandler(consoleHandler, TRUE);
        fill(bufferFrames);
        generatedFrames = 0;
        check(client->Start(), "Tone Start");
        const auto started = std::chrono::steady_clock::now();
        while (!stopRequested)
        {
            const auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::steady_clock::now() - started).count();
            if (seconds > 0 && elapsed >= seconds)
                break;

            UINT32 padding = 0;
            check(client->GetCurrentPadding(&padding), "Tone GetCurrentPadding");
            const UINT32 available = padding < bufferFrames ? bufferFrames - padding : 0;
            fill(available);
            Sleep(5);
        }
        client->Stop();
        SetConsoleCtrlHandler(consoleHandler, FALSE);
        const auto toneSeconds = std::chrono::duration<double>(
            std::chrono::steady_clock::now() - started).count();
        std::printf("Tone finished. Written=%llu Average=%.0f frames/s\n",
            static_cast<unsigned long long>(generatedFrames),
            toneSeconds > 0.0 ? generatedFrames / toneSeconds : 0.0);
        return 0;
    }

    void writePcmSample(BYTE* output, WORD bits, float value)
    {
        if (bits == 16)
        {
            const auto sample = static_cast<int16_t>(value * 32767.0f);
            std::memcpy(output, &sample, sizeof(sample));
        }
        else if (bits == 24)
        {
            const auto sample = static_cast<int32_t>(value * 8388607.0f);
            output[0] = static_cast<BYTE>(sample & 0xff);
            output[1] = static_cast<BYTE>((sample >> 8) & 0xff);
            output[2] = static_cast<BYTE>((sample >> 16) & 0xff);
        }
        else
        {
            const auto sample = static_cast<int32_t>(static_cast<double>(value) * 2147483647.0);
            std::memcpy(output, &sample, sizeof(sample));
        }
    }

    int playExclusiveTone(IMMDeviceEnumerator* enumerator, const std::wstring& destinationQuery,
                          DWORD sampleRate, WORD bits, int seconds)
    {
        if (bits != 16 && bits != 24 && bits != 32)
            throw std::runtime_error("Exclusive tone supports only 16, 24 or 32-bit PCM");

        auto destination = findDevice(enumerator, eRender, destinationQuery);
        WAVEFORMATEXTENSIBLE format{};
        format.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
        format.Format.nChannels = 2;
        format.Format.nSamplesPerSec = sampleRate;
        format.Format.wBitsPerSample = bits;
        format.Format.nBlockAlign = static_cast<WORD>(2 * (bits / 8));
        format.Format.nAvgBytesPerSec = sampleRate * format.Format.nBlockAlign;
        format.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
        format.Samples.wValidBitsPerSample = bits;
        format.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
        static const GUID pcmSubtype =
            { 0x00000001, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };
        format.SubFormat = pcmSubtype;

        std::printf("NATIVE_TEST Rate=%u Bits=%u\n", sampleRate, bits);
        auto client = createClient(destination.device.Get());
        const auto supported = client->IsFormatSupported(AUDCLNT_SHAREMODE_EXCLUSIVE,
                                                         &format.Format, nullptr);
        if (supported != S_OK)
        {
            std::printf("NATIVE_UNSUPPORTED Rate=%u Bits=%u HRESULT=0x%08lX\n",
                        sampleRate, bits, static_cast<unsigned long>(supported));
            return 2;
        }

        check(client->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, 0, bufferDuration, 0,
                                 &format.Format, nullptr),
              "Exclusive IAudioClient::Initialize");
        ComPtr<IAudioRenderClient> render;
        check(client->GetService(__uuidof(IAudioRenderClient), &render),
              "Exclusive GetService(IAudioRenderClient)");
        UINT32 bufferFrames = 0;
        check(client->GetBufferSize(&bufferFrames), "Exclusive GetBufferSize");

        constexpr double pi = 3.14159265358979323846;
        double phase = 0.0;
        uint64_t generatedFrames = 0;
        const UINT32 bytesPerSample = bits / 8;
        auto fill = [&](UINT32 frames)
        {
            if (frames == 0)
                return;
            BYTE* data = nullptr;
            check(render->GetBuffer(frames, &data), "Exclusive GetBuffer");
            for (UINT32 i = 0; i < frames; ++i)
            {
                const auto left = static_cast<float>(0.12 * std::sin(phase));
                const auto right = static_cast<float>(0.12 * std::sin(phase * 1.5));
                writePcmSample(data + (i * 2) * bytesPerSample, bits, left);
                writePcmSample(data + (i * 2 + 1) * bytesPerSample, bits, right);
                phase += 2.0 * pi * 440.0 / sampleRate;
                if (phase >= 2.0 * pi)
                    phase -= 2.0 * pi;
            }
            check(render->ReleaseBuffer(frames, 0), "Exclusive ReleaseBuffer");
            generatedFrames += frames;
        };

        stopRequested = false;
        SetConsoleCtrlHandler(consoleHandler, TRUE);
        fill(bufferFrames);
        generatedFrames = 0;
        check(client->Start(), "Exclusive Start");
        const auto started = std::chrono::steady_clock::now();
        while (!stopRequested)
        {
            const auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::steady_clock::now() - started).count();
            if (seconds > 0 && elapsed >= seconds)
                break;
            UINT32 padding = 0;
            check(client->GetCurrentPadding(&padding), "Exclusive GetCurrentPadding");
            const UINT32 available = padding < bufferFrames ? bufferFrames - padding : 0;
            fill(available);
            Sleep(5);
        }
        client->Stop();
        SetConsoleCtrlHandler(consoleHandler, FALSE);
        const auto elapsedSeconds = std::chrono::duration<double>(
            std::chrono::steady_clock::now() - started).count();
        const double average = elapsedSeconds > 0.0 ? generatedFrames / elapsedSeconds : 0.0;
        std::printf("NATIVE_RESULT Rate=%u Bits=%u Written=%llu Average=%.0f Ratio=%.3f BufferMs=%.1f\n",
            sampleRate, bits, static_cast<unsigned long long>(generatedFrames), average,
            average / sampleRate, bufferFrames * 1000.0 / sampleRate);
        return 0;
    }

    int holdAsioVadAttach(int seconds)
    {
        AsioVadAttachment attachment;
        std::printf("ATTACH_OK PID=%u Magic=0x%08X TimerResolution=%u (%.1f ms) Status=%u\n",
            attachment.processId(), attachment.magic(), attachment.timerResolution(),
            attachment.timerResolution() / 10000.0, attachment.status());
        std::printf("Device=%s\nHolding Attach for %d seconds; no StartTransfer or audio IOCTLs.\n",
            attachment.devicePath().c_str(), seconds);

        stopRequested = false;
        SetConsoleCtrlHandler(consoleHandler, TRUE);
        const auto started = std::chrono::steady_clock::now();
        while (!stopRequested)
        {
            const auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::steady_clock::now() - started).count();
            if (seconds > 0 && elapsed >= seconds)
                break;
            Sleep(50);
        }
        SetConsoleCtrlHandler(consoleHandler, FALSE);

        const bool detached = attachment.detach();
        if (detached)
            std::printf("DETACH_OK\n");
        else
            std::printf("DETACH_FAILED Win32=%u\n", attachment.detachError());
        return detached ? 0 : 2;
    }

    void printUsage()
    {
        std::wcout << L"ASIOVADPRO independent WASAPI probe\n\n"
                      L"  AsioVadProProbe.exe list\n"
                      L"  AsioVadProProbe.exe attach [seconds]\n"
                      L"  AsioVadProProbe.exe tone <destination-name-part> [seconds]\n"
                      L"  AsioVadProProbe.exe toneex <destination-name-part> <rate> <bits> [seconds]\n"
                      L"  AsioVadProProbe.exe route <source-name-part> <destination-name-part|default> [seconds]\n\n"
                      L"Examples:\n"
                      L"  AsioVadProProbe.exe tone \"Speakers 01\" 30\n"
                      L"  AsioVadProProbe.exe toneex \"Speakers 01\" 96000 24 3\n"
                      L"  AsioVadProProbe.exe route \"Speakers 01\" default 30\n"
                      L"Use seconds=0 to run until Ctrl+C.\n";
    }
}

int wmain(int argc, wchar_t** argv)
{
    if (argc < 2)
    {
        printUsage();
        return 1;
    }

    const auto comResult = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(comResult))
    {
        check(comResult, "CoInitializeEx");
        return 1;
    }

    int result = 1;
    const bool highResolutionTimer = timeBeginPeriod(1) == TIMERR_NOERROR;
    try
    {
        ComPtr<IMMDeviceEnumerator> enumerator;
        check(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                               __uuidof(IMMDeviceEnumerator), &enumerator),
              "Create MMDeviceEnumerator");

        const std::wstring command = argv[1];
        if (command == L"attach" && (argc == 2 || argc == 3))
        {
            result = holdAsioVadAttach(argc == 3 ? std::max(0, _wtoi(argv[2])) : 30);
        }
        else if (command == L"list" && argc == 2)
        {
            listDevices(enumerator.Get());
            result = 0;
        }
        else if (command == L"tone" && (argc == 3 || argc == 4))
        {
            const int seconds = argc == 4 ? std::max(0, _wtoi(argv[3])) : 30;
            result = playTone(enumerator.Get(), argv[2], seconds);
        }
        else if (command == L"toneex" && (argc == 5 || argc == 6))
        {
            const int seconds = argc == 6 ? std::max(0, _wtoi(argv[5])) : 3;
            result = playExclusiveTone(enumerator.Get(), argv[2],
                static_cast<DWORD>(_wtoi(argv[3])), static_cast<WORD>(_wtoi(argv[4])), seconds);
        }
        else if (command == L"route" && (argc == 4 || argc == 5))
        {
            const int seconds = argc == 5 ? std::max(0, _wtoi(argv[4])) : 30;
            result = routeAudio(enumerator.Get(), argv[2], argv[3], seconds);
        }
        else
        {
            printUsage();
        }
    }
    catch (const std::exception& error)
    {
        std::cerr << "Error: " << error.what() << "\n";
    }

    CoUninitialize();
    if (highResolutionTimer)
        timeEndPeriod(1);
    return result;
}
