#include "AsioVadPro.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <new>
#include <string>
#include <utility>
#include <vector>

#if JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <setupapi.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <functiondiscoverykeys_devpkey.h>
#include <wrl/client.h>
#endif

namespace minimixer
{

#if JUCE_WINDOWS
namespace
{

constexpr uint32_t controlMagic = 0x0131CA6D;
constexpr DWORD attachIoctl = 0x9C402410;
constexpr DWORD detachIoctl = 0x9C402414;
constexpr DWORD startTransferIoctl = 0x9C402420;
constexpr DWORD stopTransferIoctl = 0x9C402424;
constexpr DWORD transferIoctl = 0x9C402428;
constexpr REFERENCE_TIME wasapiBufferDuration = 1000000;
constexpr int driverDeviceCount = 4;
constexpr int driverChannelCapacity = 8;
constexpr int transferHeaderBytes = 0x54c;
constexpr int renderRingFrames = 65536;

const GUID asioVadInterfaceGuid =
    { 0x5B722BF8, 0xF0AB, 0x47EE, { 0xB9, 0xC8, 0x8D, 0x61, 0xD3, 0x13, 0x75, 0xA2 } };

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

static_assert (sizeof (ControlHeader) == 12, "Unexpected ASIOVADPRO control header size");
static_assert (sizeof (AttachResult) == 12, "Unexpected ASIOVADPRO attach result size");

juce::String makeWin32Error (const char* operation, DWORD error)
{
    return juce::String (operation) + " failed (Win32 "
         + juce::String (static_cast<int> (error)) + ")";
}

struct DeviceInfoSet
{
    HDEVINFO handle = INVALID_HANDLE_VALUE;

    ~DeviceInfoSet()
    {
        if (handle != INVALID_HANDLE_VALUE)
            SetupDiDestroyDeviceInfoList (handle);
    }
};

bool findDriverDevicePath (std::wstring& path, juce::String& error)
{
    DeviceInfoSet infoSet;
    infoSet.handle = SetupDiGetClassDevsW (&asioVadInterfaceGuid, nullptr, nullptr,
                                           DIGCF_DEVICEINTERFACE | DIGCF_PRESENT);

    if (infoSet.handle == INVALID_HANDLE_VALUE)
    {
        error = makeWin32Error ("SetupDiGetClassDevs", GetLastError());
        return false;
    }

    SP_DEVICE_INTERFACE_DATA interfaceData {};
    interfaceData.cbSize = sizeof (interfaceData);

    if (! SetupDiEnumDeviceInterfaces (infoSet.handle, nullptr, &asioVadInterfaceGuid,
                                       0, &interfaceData))
    {
        error = "ASIOVADPRO interface was not found";
        return false;
    }

    DWORD requiredSize = 0;
    SetupDiGetDeviceInterfaceDetailW (infoSet.handle, &interfaceData, nullptr, 0,
                                      &requiredSize, nullptr);

    if (requiredSize < sizeof (SP_DEVICE_INTERFACE_DETAIL_DATA_W))
    {
        error = makeWin32Error ("SetupDiGetDeviceInterfaceDetail", GetLastError());
        return false;
    }

    std::vector<BYTE> storage (requiredSize);
    auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*> (storage.data());
    detail->cbSize = sizeof (SP_DEVICE_INTERFACE_DETAIL_DATA_W);

    if (! SetupDiGetDeviceInterfaceDetailW (infoSet.handle, &interfaceData, detail,
                                            requiredSize, nullptr, nullptr))
    {
        error = makeWin32Error ("SetupDiGetDeviceInterfaceDetail", GetLastError());
        return false;
    }

    path = detail->DevicePath;

    if (path.empty())
    {
        error = "ASIOVADPRO device path is empty";
        return false;
    }

    // 私有接口的 DevicePath 已是驱动公开的 \wave1 符号链接，与 POC 保持一致。
    return true;
}

class AttachmentState final
{
public:
    AttachmentState()
    {
        input.magic = controlMagic;
        input.processId = GetCurrentProcessId();
        input.mode = 0;
        QueryPerformanceFrequency (&performanceFrequency);
    }

    ~AttachmentState()
    {
        shutdown();

        if (transferDevice != INVALID_HANDLE_VALUE)
            CloseHandle (transferDevice);

        if (device != INVALID_HANDLE_VALUE)
            CloseHandle (device);
    }

    void shutdown() noexcept
    {
        std::lock_guard<std::mutex> lock (renderControlMutex);
        pauseCallbacks();
        activeRenderDevices.store (0, std::memory_order_release);

        for (auto& slot : renderSlots)
        {
            slot.fifo.reset();
            slot.primed = false;
        }

        stopDriverTransfer();

        DWORD returned = 0;
        if (device != INVALID_HANDLE_VALUE && attached)
        {
            DeviceIoControl (device, detachIoctl, &input, sizeof (input),
                             nullptr, 0, &returned, nullptr);
            attached = false;
        }
    }

    bool open (juce::String& error)
    {
        std::wstring path;

        if (! findDriverDevicePath (path, error))
            return false;

        device = CreateFileW (path.c_str(), GENERIC_READ | GENERIC_WRITE,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);

        if (device == INVALID_HANDLE_VALUE)
        {
            error = makeWin32Error ("CreateFile(ASIOVADPRO wave1)", GetLastError());
            return false;
        }

        AttachResult output {};
        DWORD returned = 0;

        if (! DeviceIoControl (device, attachIoctl, &input, sizeof (input),
                               &output, sizeof (output), &returned, nullptr))
        {
            error = makeWin32Error ("ASIOVADPRO Attach", GetLastError());
            return false;
        }

        attached = true;

        if (returned != static_cast<DWORD> (sizeof (output)) || output.magic != controlMagic)
        {
            error = "ASIOVADPRO Attach returned an invalid response";
            return false;
        }

        transferDevice = CreateFileW (path.c_str(), GENERIC_READ | GENERIC_WRITE,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                      FILE_ATTRIBUTE_NORMAL, nullptr);

        if (transferDevice == INVALID_HANDLE_VALUE)
        {
            error = makeWin32Error ("CreateFile(ASIOVADPRO transfer)", GetLastError());
            return false;
        }

        return true;
    }

    bool startRender (int deviceIndex, int sampleRate, int maximumBlockSize)
    {
        if (deviceIndex < 0 || deviceIndex >= driverDeviceCount || device == INVALID_HANDLE_VALUE)
            return false;

        std::lock_guard<std::mutex> lock (renderControlMutex);
        pauseCallbacks();

        if (! prepareTransferBuffers (juce::jmax (1, maximumBlockSize)))
        {
            if (activeRenderDevices.load (std::memory_order_acquire) != 0)
                transferRunning.store (true, std::memory_order_release);
            return false;
        }

        renderSampleRate.store (juce::jmax (8000, sampleRate), std::memory_order_release);

        auto& slot = renderSlots[static_cast<size_t> (deviceIndex)];
        slot.fifo.reset();
        slot.primed = false;
        auto& samples = transferSamples[static_cast<size_t> (deviceIndex)];
        std::fill (samples.begin(), samples.end(), 0.0f);
        activeRenderDevices.fetch_or (1 << deviceIndex, std::memory_order_acq_rel);

        if (! driverTransferStarted)
        {
            resetTransferState();
            DWORD returned = 0;

            if (! DeviceIoControl (transferDevice, startTransferIoctl, &input, sizeof (input),
                                   nullptr, 0, &returned, nullptr))
            {
                activeRenderDevices.fetch_and (~(1 << deviceIndex), std::memory_order_acq_rel);
                return false;
            }

            driverTransferStarted = true;
        }

        transferRunning.store (true, std::memory_order_release);
        return true;
    }

    void stopRender (int deviceIndex)
    {
        if (deviceIndex < 0 || deviceIndex >= driverDeviceCount)
            return;

        std::lock_guard<std::mutex> lock (renderControlMutex);
        pauseCallbacks();
        activeRenderDevices.fetch_and (~(1 << deviceIndex), std::memory_order_acq_rel);

        auto& slot = renderSlots[static_cast<size_t> (deviceIndex)];
        slot.fifo.reset();
        slot.primed = false;
        auto& samples = transferSamples[static_cast<size_t> (deviceIndex)];
        std::fill (samples.begin(), samples.end(), 0.0f);

        if (activeRenderDevices.load (std::memory_order_acquire) == 0)
            stopDriverTransfer();
        else
            transferRunning.store (true, std::memory_order_release);
    }

    void writeRender (int deviceIndex, const float* left, const float* right,
                      int numFrames) noexcept
    {
        if (deviceIndex < 0 || deviceIndex >= driverDeviceCount || left == nullptr
            || numFrames <= 0 || callbackActive.exchange (true, std::memory_order_acq_rel))
        {
            return;
        }

        if (transferRunning.load (std::memory_order_acquire)
            && (activeRenderDevices.load (std::memory_order_acquire) & (1 << deviceIndex)) != 0)
        {
            auto& slot = renderSlots[static_cast<size_t> (deviceIndex)];
            int start1 = 0, size1 = 0, start2 = 0, size2 = 0;
            slot.fifo.prepareToWrite (numFrames, start1, size1, start2, size2);
            int sourceOffset = 0;

            auto writeBlock = [&] (int start, int count)
            {
                auto* destination = slot.ring.get() + static_cast<size_t> (start) * 2;

                for (int frame = 0; frame < count; ++frame)
                {
                    destination[static_cast<size_t> (frame) * 2] = left[sourceOffset];
                    destination[static_cast<size_t> (frame) * 2 + 1]
                        = right != nullptr ? right[sourceOffset] : left[sourceOffset];
                    ++sourceOffset;
                }
            };

            writeBlock (start1, size1);
            writeBlock (start2, size2);
            slot.fifo.finishedWrite (size1 + size2);
        }

        callbackActive.store (false, std::memory_order_release);
    }

    void transferFromAudioCallback (int numFrames) noexcept
    {
        if (numFrames <= 0 || callbackActive.exchange (true, std::memory_order_acq_rel))
            return;

        if (transferRunning.load (std::memory_order_acquire)
            && numFrames <= transferCapacityFrames)
        {
            transferBlock (numFrames);

            if (transferRunning.load (std::memory_order_relaxed))
                transferBlock (numFrames);
        }

        callbackActive.store (false, std::memory_order_release);
    }

private:
    static constexpr uint32_t payloadBytesPerFrame = driverDeviceCount
                                                   * driverChannelCapacity * sizeof (uint32_t);
    static constexpr uint32_t payloadStridePerFrame = driverChannelCapacity * sizeof (uint32_t);

    struct RenderSlot
    {
        juce::AbstractFifo fifo { renderRingFrames };
        std::unique_ptr<float[]> ring { std::make_unique<float[]> (renderRingFrames * 2) };
        bool primed = false;
    };

    bool prepareTransferBuffers (int maximumFrames)
    {
        if (maximumFrames <= transferCapacityFrames)
            return true;

        try
        {
            transferStorage.resize (transferHeaderBytes
                                    + static_cast<size_t> (maximumFrames) * payloadBytesPerFrame);

            for (auto& samples : transferSamples)
                samples.resize (static_cast<size_t> (maximumFrames) * 2);
        }
        catch (...)
        {
            return false;
        }

        transferCapacityFrames = maximumFrames;
        return true;
    }

    static void write16 (BYTE* destination, uint16_t value) noexcept
    {
        destination[0] = static_cast<BYTE> (value);
        destination[1] = static_cast<BYTE> (value >> 8);
    }

    static void write32 (BYTE* destination, uint32_t value) noexcept
    {
        destination[0] = static_cast<BYTE> (value);
        destination[1] = static_cast<BYTE> (value >> 8);
        destination[2] = static_cast<BYTE> (value >> 16);
        destination[3] = static_cast<BYTE> (value >> 24);
    }

    static void writeSample32 (BYTE* destination, float value) noexcept
    {
        const auto clipped = juce::jlimit (-1.0f, 1.0f, value);
        const auto sample = static_cast<int32_t> (static_cast<double> (clipped) * 2147483647.0);
        write32 (destination, static_cast<uint32_t> (sample));
    }

    void readRender (int deviceIndex, float* destination, int numFrames) noexcept
    {
        std::fill_n (destination, static_cast<size_t> (numFrames) * 2, 0.0f);

        if ((activeRenderDevices.load() & (1 << deviceIndex)) == 0)
            return;

        auto& slot = renderSlots[static_cast<size_t> (deviceIndex)];
        const int prerollFrames = numFrames * 4;
        const auto readyFrames = slot.fifo.getNumReady();

        if (! slot.primed)
        {
            if (readyFrames < prerollFrames)
                return;

            slot.primed = true;
        }

        if (readyFrames < numFrames)
        {
            slot.primed = false;
            return;
        }

        const auto toRead = numFrames;
        int start1 = 0, size1 = 0, start2 = 0, size2 = 0;
        slot.fifo.prepareToRead (toRead, start1, size1, start2, size2);
        int destinationOffset = 0;

        auto readBlock = [&] (int start, int count)
        {
            if (count <= 0)
                return;

            const auto* source = slot.ring.get() + static_cast<size_t> (start) * 2;
            std::memcpy (destination + static_cast<size_t> (destinationOffset) * 2,
                         source, static_cast<size_t> (count) * 2 * sizeof (float));
            destinationOffset += count;
        };

        readBlock (start1, size1);
        readBlock (start2, size2);
        slot.fifo.finishedRead (size1 + size2);
    }

    void pauseCallbacks() noexcept
    {
        transferRunning.store (false, std::memory_order_release);

        while (callbackActive.load (std::memory_order_acquire))
            juce::Thread::yield();
    }

    void resetTransferState() noexcept
    {
        transferBlockIndex = 0;
        transferTimestamp = 0;

        for (auto& samples : transferSamples)
            std::fill (samples.begin(), samples.end(), 0.0f);
    }

    void stopDriverTransfer() noexcept
    {
        if (! driverTransferStarted)
            return;

        DWORD returned = 0;
        DeviceIoControl (transferDevice, stopTransferIoctl, &input, sizeof (input),
                         nullptr, 0, &returned, nullptr);
        driverTransferStarted = false;
    }

    void transferBlock (int numFrames) noexcept
    {
        DWORD returned = 0;
        const auto sampleRate = static_cast<uint32_t> (
            renderSampleRate.load (std::memory_order_relaxed));
        const auto payloadStride = static_cast<uint32_t> (numFrames) * payloadStridePerFrame;
        const auto payloadBytes = payloadStride * driverDeviceCount;
        const auto packetBytes = transferHeaderBytes + payloadBytes;

        write32 (transferStorage.data(), static_cast<uint32_t> (numFrames));
        write32 (transferStorage.data() + 4, payloadBytes);
        write32 (transferStorage.data() + 8, transferBlockIndex == 0 ? 0u : 1u);
        write32 (transferStorage.data() + 12, 1);
        write32 (transferStorage.data() + 16, transferBlockIndex % 2);

        if (transferBlockIndex % 2 == 0)
        {
            LARGE_INTEGER now {};
            QueryPerformanceCounter (&now);
            transferTimestamp = static_cast<uint64_t> (
                now.QuadPart * 10000000.0 / performanceFrequency.QuadPart);
        }

        std::memcpy (transferStorage.data() + 0x14, &transferTimestamp, sizeof (transferTimestamp));
        write32 (transferStorage.data() + 0x1c, sampleRate);

        for (int deviceIndex = 0; deviceIndex < driverDeviceCount; ++deviceIndex)
        {
            write32 (transferStorage.data() + 0x20 + deviceIndex * 4,
                     transferBlockIndex % 2 != 0 ? 1200u : 0u);
            auto* format = transferStorage.data() + 0x64 + deviceIndex * 18;
            write16 (format, WAVE_FORMAT_EXTENSIBLE);
            write16 (format + 2, 2);
            write32 (format + 4, sampleRate);
            write32 (format + 8, sampleRate * 8);
            write16 (format + 12, 8);
            write16 (format + 14, 32);
            write16 (format + 16, 22);
            auto* channel = transferStorage.data() + 0x188 + deviceIndex * 4;
            write32 (channel, transferBlockIndex % 2 == 0 ? 3u : 2u);
            write32 (channel + 0x384, 0);
            write32 (channel + 0x304, 0);
            write32 (channel + 0x344, 0);
            write32 (channel + 0x44, 0);
            write32 (channel + 0x84, 0);

            auto& samples = transferSamples[static_cast<size_t> (deviceIndex)];
            if (transferBlockIndex % 2 != 0)
                readRender (deviceIndex, samples.data(), numFrames);

            auto* pcm = transferStorage.data() + transferHeaderBytes + deviceIndex * payloadStride;

            for (int frame = 0; frame < numFrames; ++frame)
            {
                writeSample32 (pcm + frame * 8, samples[static_cast<size_t> (frame) * 2]);
                writeSample32 (pcm + frame * 8 + 4, samples[static_cast<size_t> (frame) * 2 + 1]);
            }
        }

        if (! DeviceIoControl (transferDevice, transferIoctl, transferStorage.data(),
                               static_cast<DWORD> (packetBytes), transferStorage.data(),
                               static_cast<DWORD> (packetBytes), &returned, nullptr))
        {
            transferRunning.store (false, std::memory_order_release);
            return;
        }

        ++transferBlockIndex;
    }

    HANDLE device = INVALID_HANDLE_VALUE;
    HANDLE transferDevice = INVALID_HANDLE_VALUE;
    ControlHeader input {};
    bool attached = false;
    std::array<RenderSlot, driverDeviceCount> renderSlots;
    std::atomic<int> activeRenderDevices { 0 };
    std::atomic<int> renderSampleRate { 48000 };
    std::atomic<bool> transferRunning { false };
    std::atomic<bool> callbackActive { false };
    std::mutex renderControlMutex;
    LARGE_INTEGER performanceFrequency {};
    std::vector<BYTE> transferStorage;
    std::array<std::vector<float>, driverDeviceCount> transferSamples;
    uint32_t transferBlockIndex = 0;
    uint64_t transferTimestamp = 0;
    int transferCapacityFrames = 0;
    bool driverTransferStarted = false;

    JUCE_DECLARE_NON_COPYABLE (AttachmentState)
};

struct AttachmentRegistry
{
    std::mutex mutex;
    std::weak_ptr<void> current;
};

AttachmentRegistry& getAttachmentRegistry()
{
    static AttachmentRegistry registry;
    return registry;
}

class ComApartment
{
public:
    explicit ComApartment (DWORD model)
        : result (CoInitializeEx (nullptr, model)),
          mustUninitialise (SUCCEEDED (result))
    {
    }

    ~ComApartment()
    {
        if (mustUninitialise)
            CoUninitialize();
    }

    bool isUsable() const noexcept
    {
        return SUCCEEDED (result) || result == RPC_E_CHANGED_MODE;
    }

private:
    HRESULT result;
    bool mustUninitialise;

    JUCE_DECLARE_NON_COPYABLE (ComApartment)
};

WAVEFORMATEXTENSIBLE makeStereoFloatFormat (DWORD sampleRate)
{
    WAVEFORMATEXTENSIBLE format {};
    format.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    format.Format.nChannels = 2;
    format.Format.nSamplesPerSec = sampleRate;
    format.Format.wBitsPerSample = 32;
    format.Format.nBlockAlign = static_cast<WORD> (2 * sizeof (float));
    format.Format.nAvgBytesPerSec = sampleRate * format.Format.nBlockAlign;
    format.Format.cbSize = sizeof (WAVEFORMATEXTENSIBLE) - sizeof (WAVEFORMATEX);
    format.Samples.wValidBitsPerSample = 32;
    format.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;

    static const GUID ieeeFloatSubtype =
        { 0x00000003, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };
    format.SubFormat = ieeeFloatSubtype;
    return format;
}

juce::String readProperty (IPropertyStore* store, REFPROPERTYKEY key)
{
    PROPVARIANT value;
    PropVariantInit (&value);
    const auto result = store->GetValue (key, &value);
    juce::String text;

    if (SUCCEEDED (result) && value.vt == VT_LPWSTR && value.pwszVal != nullptr)
        text = juce::String (value.pwszVal);

    PropVariantClear (&value);
    return text;
}

struct ConfiguredDeviceFormat
{
    int sampleRate = 0;
    int containerBits = 0;
    int validBits = 0;
};

int getWaveFormatOffset (const PROPVARIANT& value)
{
    if (value.vt != VT_BLOB || value.blob.pBlobData == nullptr)
        return -1;

    auto hasWaveFormat = [&] (ULONG offset)
    {
        if (value.blob.cbSize < offset + sizeof (WAVEFORMATEX))
            return false;

        WORD tag = 0;
        std::memcpy (&tag, value.blob.pBlobData + offset, sizeof (tag));
        return tag == WAVE_FORMAT_PCM || tag == WAVE_FORMAT_EXTENSIBLE;
    };

    // Windows 在 MMDevice 属性中的 WAVEFORMATEX 前保存了 8 字节属性头。
    if (hasWaveFormat (8))
        return 8;
    if (hasWaveFormat (0))
        return 0;
    return -1;
}

void applyConfiguredDeviceFormat (IMMDevice* device, const ConfiguredDeviceFormat& source)
{
    using Microsoft::WRL::ComPtr;
    ComPtr<IPropertyStore> properties;
    if (FAILED (device->OpenPropertyStore (STGM_READWRITE, &properties)))
        return;

    PROPVARIANT current;
    PropVariantInit (&current);
    if (FAILED (properties->GetValue (PKEY_AudioEngine_DeviceFormat, &current)))
        return;

    const auto offset = getWaveFormatOffset (current);
    if (offset < 0)
    {
        PropVariantClear (&current);
        return;
    }

    std::vector<BYTE> storage (current.blob.pBlobData,
                               current.blob.pBlobData + current.blob.cbSize);
    WAVEFORMATEXTENSIBLE format {};
    const auto available = current.blob.cbSize - static_cast<ULONG> (offset);
    std::memcpy (&format, storage.data() + offset,
                 juce::jmin (static_cast<ULONG> (sizeof (format)), available));

    static const GUID pcmSubtype =
        { 0x00000001, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };

    if (format.Format.nSamplesPerSec == static_cast<DWORD> (source.sampleRate)
        && format.Format.wBitsPerSample == source.containerBits
        && format.Samples.wValidBitsPerSample == source.validBits
        && IsEqualGUID (format.SubFormat, pcmSubtype))
    {
        PropVariantClear (&current);
        return;
    }

    format.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    format.Format.nSamplesPerSec = static_cast<DWORD> (source.sampleRate);
    format.Format.wBitsPerSample = static_cast<WORD> (source.containerBits);
    format.Format.nBlockAlign = static_cast<WORD> (format.Format.nChannels * source.containerBits / 8);
    format.Format.nAvgBytesPerSec = format.Format.nSamplesPerSec * format.Format.nBlockAlign;
    format.Format.cbSize = sizeof (WAVEFORMATEXTENSIBLE) - sizeof (WAVEFORMATEX);
    format.Samples.wValidBitsPerSample = static_cast<WORD> (source.validBits);
    format.SubFormat = pcmSubtype;
    std::memcpy (storage.data() + offset, &format,
                 juce::jmin (static_cast<ULONG> (sizeof (format)), available));

    PROPVARIANT updated;
    PropVariantInit (&updated);
    updated.vt = VT_BLOB;
    updated.blob.cbSize = static_cast<ULONG> (storage.size());
    updated.blob.pBlobData = static_cast<BYTE*> (CoTaskMemAlloc (storage.size()));

    if (updated.blob.pBlobData != nullptr)
    {
        std::memcpy (updated.blob.pBlobData, storage.data(), storage.size());
        if (SUCCEEDED (properties->SetValue (PKEY_AudioEngine_DeviceFormat, updated)))
            properties->Commit();
    }

    PropVariantClear (&updated);
    PropVariantClear (&current);
}

void syncVirtualEndpointFormats (const ConfiguredDeviceFormat& source)
{
    ComApartment com (COINIT_APARTMENTTHREADED);
    if (! com.isUsable())
        return;

    using Microsoft::WRL::ComPtr;
    ComPtr<IMMDeviceEnumerator> enumerator;
    if (FAILED (CoCreateInstance (__uuidof (MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                  __uuidof (IMMDeviceEnumerator), &enumerator)))
        return;

    for (const auto flow : { eRender, eCapture })
    {
        ComPtr<IMMDeviceCollection> collection;
        if (FAILED (enumerator->EnumAudioEndpoints (flow, DEVICE_STATE_ACTIVE, &collection)))
            continue;

        UINT count = 0;
        if (FAILED (collection->GetCount (&count)))
            continue;

        for (UINT index = 0; index < count; ++index)
        {
            ComPtr<IMMDevice> device;
            if (FAILED (collection->Item (index, &device)))
                continue;

            ComPtr<IPropertyStore> properties;
            if (FAILED (device->OpenPropertyStore (STGM_READ, &properties)))
                continue;

            const auto name = readProperty (properties.Get(), PKEY_Device_FriendlyName)
                            + readProperty (properties.Get(), PKEY_Device_DeviceDesc)
                            + readProperty (properties.Get(), PKEY_DeviceInterface_FriendlyName);
            if (name.containsIgnoreCase ("ASIOVADPRO"))
                applyConfiguredDeviceFormat (device.Get(), source);
        }
    }
}

juce::String replaceSpeakersPrefix (const juce::String& value)
{
    if (! value.startsWithIgnoreCase ("Speakers"))
        return {};

    return "Mix" + value.substring (8);
}

juce::String makePairedMixName (const juce::String& friendlyName,
                                const juce::String& description,
                                const juce::String& interfaceName)
{
    auto paired = replaceSpeakersPrefix (friendlyName);

    if (paired.isNotEmpty())
        return paired;

    paired = replaceSpeakersPrefix (description);

    if (paired.isNotEmpty() && interfaceName.isNotEmpty()
        && friendlyName.containsIgnoreCase (interfaceName))
    {
        paired += " (" + interfaceName + ")";
    }

    return paired;
}

class EndpointProcessor final : public juce::AudioProcessor
{
public:
    enum class Direction
    {
        capture,
        render
    };

    EndpointProcessor (juce::String endpointIdToUse, juce::String endpointName,
                       Direction directionToUse)
        : juce::AudioProcessor (directionToUse == Direction::capture
                                    ? BusesProperties().withOutput ("Output", juce::AudioChannelSet::stereo(), true)
                                    : BusesProperties().withInput ("Input", juce::AudioChannelSet::stereo(), true)),
          endpointId (std::move (endpointIdToUse)),
          direction (directionToUse),
          deviceIndex (juce::jlimit (0, driverDeviceCount - 1,
              endpointName.retainCharacters ("0123456789").getIntValue() - 1)),
          processorName (juce::String (direction == Direction::capture
                                           ? "ASIOVADPRO Loopback - "
                                           : "ASIOVADPRO Mix Output - ") + endpointName)
    {
    }

    ~EndpointProcessor() override;

    void setActive (bool shouldBeActive)
    {
        std::lock_guard<std::mutex> lock (controlMutex);

        if (active.load (std::memory_order_relaxed) == shouldBeActive)
            return;

        active.store (shouldBeActive, std::memory_order_release);

        if (shouldBeActive)
        {
            if (prepared)
                startWorker();
        }
        else
        {
            stopWorker();
        }
    }

    const juce::String getName() const override { return processorName; }

    void prepareToPlay (double sampleRate, int maximumExpectedSamplesPerBlock) override
    {
        std::lock_guard<std::mutex> lock (controlMutex);
        stopWorker();
        prepared = false;

        const auto rate = juce::jmax (1, juce::roundToInt (sampleRate));
        const auto maxBlockSize = juce::jmax (1, maximumExpectedSamplesPerBlock);
        const auto requestedFrames = rate + maxBlockSize * 4 + 16;
        const auto ringFrames = juce::nextPowerOfTwo (juce::jmax (1024, requestedFrames));

        fifo = std::make_unique<juce::AbstractFifo> (ringFrames);
        ring = std::make_unique<float[]> (static_cast<size_t> (ringFrames) * 2);
        preparedSampleRate = rate;
        preparedMaximumBlockSize = maxBlockSize;
        prepared = true;

        if (active.load (std::memory_order_acquire))
            startWorker();
    }

    void releaseResources() override
    {
        std::lock_guard<std::mutex> lock (controlMutex);
        prepared = false;
        stopWorker();
        ring.reset();
        fifo.reset();
    }

    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
    {
        juce::ScopedNoDenormals noDenormals;

        if (direction == Direction::capture)
            processCapture (buffer);
        else
            processRender (buffer);
    }

    void processBlock (juce::AudioBuffer<double>&, juce::MidiBuffer&) override
    {
        jassertfalse;
    }

    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    juce::AudioProcessorEditor* createEditor() override { return nullptr; }
    bool hasEditor() const override { return false; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}
    void getStateInformation (juce::MemoryBlock&) override {}
    void setStateInformation (const void*, int) override {}

    bool isBusesLayoutSupported (const BusesLayout& layouts) const override
    {
        if (direction == Direction::capture)
        {
            return layouts.getMainInputChannelSet() == juce::AudioChannelSet::disabled()
                && layouts.getMainOutputChannelSet() == juce::AudioChannelSet::stereo();
        }

        return layouts.getMainInputChannelSet() == juce::AudioChannelSet::stereo()
            && layouts.getMainOutputChannelSet() == juce::AudioChannelSet::disabled();
    }

private:
    class Worker;

    void startWorker();
    void stopWorker();

    void writeCapture (const float* source, int numFrames) noexcept
    {
        if (fifo == nullptr || ring == nullptr || numFrames <= 0)
            return;

        int start1 = 0, size1 = 0, start2 = 0, size2 = 0;
        fifo->prepareToWrite (numFrames, start1, size1, start2, size2);

        auto writeBlock = [&] (int start, int count)
        {
            if (count <= 0)
                return;

            auto* destination = ring.get() + static_cast<size_t> (start) * 2;

            if (source != nullptr)
            {
                std::memcpy (destination, source, static_cast<size_t> (count) * 2 * sizeof (float));
                source += static_cast<size_t> (count) * 2;
            }
            else
            {
                std::fill_n (destination, static_cast<size_t> (count) * 2, 0.0f);
            }
        };

        writeBlock (start1, size1);
        writeBlock (start2, size2);
        fifo->finishedWrite (size1 + size2);
    }

    void processCapture (juce::AudioBuffer<float>& buffer) noexcept
    {
        buffer.clear();

        if (! active.load (std::memory_order_acquire)
            || ! streamRunning.load (std::memory_order_acquire)
            || fifo == nullptr || ring == nullptr || buffer.getNumChannels() == 0)
        {
            return;
        }

        const auto numSamples = buffer.getNumSamples();
        const auto toRead = juce::jmin (numSamples, fifo->getNumReady());

        if (toRead <= 0)
            return;

        int start1 = 0, size1 = 0, start2 = 0, size2 = 0;
        fifo->prepareToRead (toRead, start1, size1, start2, size2);

        auto* left = buffer.getWritePointer (0);
        auto* right = buffer.getNumChannels() > 1 ? buffer.getWritePointer (1) : nullptr;
        int destinationOffset = 0;

        auto readBlock = [&] (int start, int count)
        {
            const auto* source = ring.get() + static_cast<size_t> (start) * 2;

            for (int frame = 0; frame < count; ++frame)
            {
                left[destinationOffset] = source[static_cast<size_t> (frame) * 2];

                if (right != nullptr)
                    right[destinationOffset] = source[static_cast<size_t> (frame) * 2 + 1];

                ++destinationOffset;
            }
        };

        readBlock (start1, size1);
        readBlock (start2, size2);
        fifo->finishedRead (size1 + size2);
    }

    void processRender (const juce::AudioBuffer<float>& buffer) noexcept
    {
        if (! active.load (std::memory_order_acquire)
            || ! streamRunning.load (std::memory_order_acquire)
            || renderAttachment == nullptr || buffer.getNumChannels() == 0
            || buffer.getNumSamples() <= 0)
        {
            return;
        }

        const auto* left = buffer.getReadPointer (0);
        const auto* right = buffer.getNumChannels() > 1 ? buffer.getReadPointer (1) : left;
        renderAttachment->writeRender (deviceIndex, left, right, buffer.getNumSamples());
    }

    const juce::String endpointId;
    const Direction direction;
    const int deviceIndex;
    const juce::String processorName;

    std::mutex controlMutex;
    std::unique_ptr<Worker> worker;
    std::shared_ptr<AttachmentState> renderAttachment;
    std::unique_ptr<juce::AbstractFifo> fifo;
    std::unique_ptr<float[]> ring;
    std::atomic<bool> active { false };
    std::atomic<bool> streamRunning { false };
    int preparedSampleRate = 44100;
    int preparedMaximumBlockSize = 0;
    bool prepared = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (EndpointProcessor)
};

class EndpointProcessor::Worker final : public juce::Thread
{
public:
    Worker (EndpointProcessor& ownerToUse, const juce::String& endpointIdToUse,
            int sampleRateToUse, Direction directionToUse)
        : juce::Thread (directionToUse == Direction::capture
                            ? "ASIOVADPRO WASAPI Capture"
                            : "ASIOVADPRO WASAPI Render"),
          owner (ownerToUse),
          endpointId (endpointIdToUse),
          sampleRate (sampleRateToUse),
          direction (directionToUse)
    {
    }

    void run() override
    {
        owner.streamRunning.store (false, std::memory_order_release);
        ComApartment com (COINIT_MULTITHREADED);

        if (! com.isUsable() || threadShouldExit())
            return;

        auto attachment = acquireAsioVadProAttachment();

        if (attachment != nullptr && ! threadShouldExit())
            runSession();

        attachment.reset();
        owner.streamRunning.store (false, std::memory_order_release);
    }

private:
    void runSession()
    {
        using Microsoft::WRL::ComPtr;

        ComPtr<IMMDeviceEnumerator> enumerator;
        ComPtr<IMMDevice> device;
        ComPtr<IAudioClient> audioClient;
        ComPtr<IAudioCaptureClient> captureClient;

        auto result = CoCreateInstance (__uuidof (MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                        __uuidof (IMMDeviceEnumerator), &enumerator);

        if (FAILED (result))
            return;

        result = enumerator->GetDevice (endpointId.toWideCharPointer(), &device);

        if (FAILED (result) || threadShouldExit())
            return;

        result = device->Activate (__uuidof (IAudioClient), CLSCTX_ALL, nullptr, &audioClient);

        if (FAILED (result))
            return;

        auto format = makeStereoFloatFormat (static_cast<DWORD> (sampleRate));
        DWORD flags = AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;

        if (direction == Direction::capture)
            flags |= AUDCLNT_STREAMFLAGS_LOOPBACK;

        result = audioClient->Initialize (AUDCLNT_SHAREMODE_SHARED, flags, wasapiBufferDuration,
                                          0, &format.Format, nullptr);

        if (FAILED (result))
            return;

        result = audioClient->GetService (__uuidof (IAudioCaptureClient), &captureClient);

        if (FAILED (result) || threadShouldExit())
            return;

        result = audioClient->Start();

        if (FAILED (result))
            return;

        owner.streamRunning.store (true, std::memory_order_release);

        while (! threadShouldExit())
        {
            if (! pumpCapture (captureClient.Get()))
                break;

            juce::Thread::sleep (5);
        }

        owner.streamRunning.store (false, std::memory_order_release);
        audioClient->Stop();
        captureClient.Reset();
        audioClient.Reset();
        device.Reset();
        enumerator.Reset();
    }

    bool pumpCapture (IAudioCaptureClient* captureClient)
    {
        UINT32 packetFrames = 0;

        if (FAILED (captureClient->GetNextPacketSize (&packetFrames)))
            return false;

        while (packetFrames > 0 && ! threadShouldExit())
        {
            BYTE* data = nullptr;
            UINT32 frames = 0;
            DWORD flags = 0;
            const auto result = captureClient->GetBuffer (&data, &frames, &flags, nullptr, nullptr);

            if (FAILED (result))
                return false;

            const bool silent = data == nullptr || (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0;
            owner.writeCapture (silent ? nullptr : reinterpret_cast<const float*> (data),
                                static_cast<int> (frames));

            if (FAILED (captureClient->ReleaseBuffer (frames)))
                return false;

            if (FAILED (captureClient->GetNextPacketSize (&packetFrames)))
                return false;
        }

        return true;
    }

    EndpointProcessor& owner;
    const juce::String endpointId;
    const int sampleRate;
    const Direction direction;

    JUCE_DECLARE_NON_COPYABLE (Worker)
};

EndpointProcessor::~EndpointProcessor()
{
    active.store (false, std::memory_order_release);
    stopWorker();
}

void EndpointProcessor::startWorker()
{
    if (worker != nullptr || ! prepared || fifo == nullptr || ring == nullptr)
        return;

    fifo->reset();
    streamRunning.store (false, std::memory_order_release);

    if (direction == Direction::render)
    {
        renderAttachment = std::static_pointer_cast<AttachmentState> (acquireAsioVadProAttachment());

        if (renderAttachment != nullptr
            && renderAttachment->startRender (deviceIndex, preparedSampleRate,
                                              preparedMaximumBlockSize))
        {
            streamRunning.store (true, std::memory_order_release);
        }
        else
        {
            renderAttachment.reset();
        }
        return;
    }

    worker = std::make_unique<Worker> (*this, endpointId, preparedSampleRate, direction);
    worker->startThread (juce::Thread::Priority::normal);
}

void EndpointProcessor::stopWorker()
{
    streamRunning.store (false, std::memory_order_release);

    if (direction == Direction::render)
    {
        if (renderAttachment != nullptr)
        {
            renderAttachment->stopRender (deviceIndex);
            renderAttachment.reset();
        }
        return;
    }

    if (worker != nullptr)
    {
        worker->stopThread (-1);
        worker.reset();
    }
}

} // namespace
#endif

AsioVadProAttachmentLease acquireAsioVadProAttachment (juce::String* errorMessage)
{
    if (errorMessage != nullptr)
        errorMessage->clear();

#if JUCE_WINDOWS
    try
    {
        auto& registry = getAttachmentRegistry();
        std::lock_guard<std::mutex> lock (registry.mutex);

        if (auto existing = registry.current.lock())
            return existing;

        std::shared_ptr<AttachmentState> state (new (std::nothrow) AttachmentState);

        if (state == nullptr)
        {
            if (errorMessage != nullptr)
                *errorMessage = "Unable to allocate ASIOVADPRO attachment";

            return {};
        }

        juce::String error;

        if (! state->open (error))
        {
            if (errorMessage != nullptr)
                *errorMessage = std::move (error);

            return {};
        }

        AsioVadProAttachmentLease lease = std::static_pointer_cast<void> (state);
        registry.current = lease;
        return lease;
    }
    catch (...)
    {
        if (errorMessage != nullptr)
            *errorMessage = "Unable to open ASIOVADPRO attachment";

        return {};
    }
#else
    return {};
#endif
}

void shutdownAsioVadProForProcessExit() noexcept
{
#if JUCE_WINDOWS
    try
    {
        AsioVadProAttachmentLease lease;
        auto& registry = getAttachmentRegistry();
        {
            std::lock_guard<std::mutex> lock (registry.mutex);
            lease = registry.current.lock();
        }

        if (lease != nullptr)
            std::static_pointer_cast<AttachmentState> (lease)->shutdown();
    }
    catch (...)
    {
    }
#endif
}

bool isAsioVadProDriverPresent()
{
#if JUCE_WINDOWS
    try
    {
        std::wstring path;
        juce::String error;
        return findDriverDevicePath (path, error);
    }
    catch (...)
    {
        return false;
    }
#else
    return false;
#endif
}

struct AsioVadProRouter::Impl
{
    std::vector<Endpoint> endpoints;

#if JUCE_WINDOWS
    struct Route
    {
        Endpoint endpoint;
        juce::String pairedMixName;
        juce::AudioProcessorGraph::Node::Ptr inputNode;
        juce::AudioProcessorGraph::Node::Ptr outputNode;
        EndpointProcessor* inputProcessor = nullptr;
        EndpointProcessor* outputProcessor = nullptr;
    };

    std::vector<Route> routes;
    AsioVadProAttachmentLease currentAttachment;
    AsioVadProAttachmentLease pendingAttachment;
    AsioVadProAttachmentLease mixAttachment;
    std::atomic<AttachmentState*> callbackAttachment { nullptr };
    std::mutex attachmentMutex;

    Route* findRoute (const juce::String& endpointId)
    {
        for (auto& route : routes)
        {
            if (route.endpoint.id == endpointId)
                return &route;
        }

        return nullptr;
    }

    const Route* findRoute (const juce::String& endpointId) const
    {
        for (const auto& route : routes)
        {
            if (route.endpoint.id == endpointId)
                return &route;
        }

        return nullptr;
    }

    void stopAll()
    {
        for (auto& route : routes)
        {
            if (route.inputProcessor != nullptr)
                route.inputProcessor->setActive (false);

            if (route.outputProcessor != nullptr)
                route.outputProcessor->setActive (false);
        }
    }
#endif
};

AsioVadProRouter::AsioVadProRouter()
    : impl (std::make_unique<Impl>())
{
}

AsioVadProRouter::~AsioVadProRouter()
{
    stopAll();
}

void AsioVadProRouter::initialise (juce::AudioProcessorGraph& graph)
{
#if JUCE_WINDOWS
    ComApartment com (COINIT_APARTMENTTHREADED);

    if (! com.isUsable())
        return;

    using Microsoft::WRL::ComPtr;
    ComPtr<IMMDeviceEnumerator> enumerator;

    if (FAILED (CoCreateInstance (__uuidof (MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                  __uuidof (IMMDeviceEnumerator), &enumerator)))
    {
        return;
    }

    ComPtr<IMMDeviceCollection> collection;

    if (FAILED (enumerator->EnumAudioEndpoints (eRender, DEVICE_STATE_ACTIVE, &collection)))
        return;

    UINT count = 0;

    if (FAILED (collection->GetCount (&count)))
        return;

    struct DiscoveredEndpoint
    {
        Endpoint endpoint;
        juce::String pairedMixName;
    };

    std::vector<DiscoveredEndpoint> discovered;

    for (UINT index = 0; index < count; ++index)
    {
        ComPtr<IMMDevice> device;

        if (FAILED (collection->Item (index, &device)))
            continue;

        LPWSTR rawId = nullptr;

        if (FAILED (device->GetId (&rawId)) || rawId == nullptr)
            continue;

        const juce::String id (rawId);
        CoTaskMemFree (rawId);

        ComPtr<IPropertyStore> properties;

        if (FAILED (device->OpenPropertyStore (STGM_READ, &properties)))
            continue;

        const auto friendlyName = readProperty (properties.Get(), PKEY_Device_FriendlyName);
        const auto description = readProperty (properties.Get(), PKEY_Device_DeviceDesc);
        const auto interfaceName = readProperty (properties.Get(), PKEY_DeviceInterface_FriendlyName);
        const auto combined = friendlyName + "\n" + description + "\n" + interfaceName;

        if (! combined.containsIgnoreCase ("ASIOVADPRO"))
            continue;

        auto name = friendlyName.isNotEmpty() ? friendlyName
                    : description.isNotEmpty() ? description : interfaceName;

        const auto pairedMixName = makePairedMixName (friendlyName, description, interfaceName);
        discovered.push_back ({ { id, name, pairedMixName }, pairedMixName });
    }

    std::sort (discovered.begin(), discovered.end(),
        [] (const DiscoveredEndpoint& a, const DiscoveredEndpoint& b)
        {
            return a.endpoint.name.compareIgnoreCase (b.endpoint.name) < 0;
        });

    for (size_t index = 0; index < impl->routes.size();)
    {
        auto& route = impl->routes[index];
        const auto stillPresent = std::any_of (discovered.begin(), discovered.end(),
            [&route] (const DiscoveredEndpoint& item)
            {
                return item.endpoint.id == route.endpoint.id;
            });

        if (stillPresent)
        {
            ++index;
            continue;
        }

        if (route.inputProcessor != nullptr)
            route.inputProcessor->setActive (false);
        if (route.outputProcessor != nullptr)
            route.outputProcessor->setActive (false);
        if (route.inputNode != nullptr)
            graph.removeNode (route.inputNode->nodeID);
        if (route.outputNode != nullptr)
            graph.removeNode (route.outputNode->nodeID);

        impl->routes.erase (impl->routes.begin() + static_cast<std::ptrdiff_t> (index));
        impl->endpoints.erase (impl->endpoints.begin() + static_cast<std::ptrdiff_t> (index));
    }

    for (const auto& item : discovered)
    {
        if (impl->findRoute (item.endpoint.id) != nullptr)
            continue;
        auto input = std::make_unique<EndpointProcessor> (item.endpoint.id, item.endpoint.name,
                                                          EndpointProcessor::Direction::capture);
        auto* inputProcessor = input.get();
        auto inputNode = graph.addNode (std::move (input));

        if (inputNode == nullptr)
            continue;

        auto output = std::make_unique<EndpointProcessor> (item.endpoint.id, item.endpoint.name,
                                                           EndpointProcessor::Direction::render);
        auto* outputProcessor = output.get();
        auto outputNode = graph.addNode (std::move (output));

        if (outputNode == nullptr)
        {
            graph.removeNode (inputNode->nodeID);
            continue;
        }

        Impl::Route route;
        route.endpoint = item.endpoint;
        route.pairedMixName = item.pairedMixName;
        route.inputNode = std::move (inputNode);
        route.outputNode = std::move (outputNode);
        route.inputProcessor = inputProcessor;
        route.outputProcessor = outputProcessor;
        impl->endpoints.push_back (item.endpoint);
        impl->routes.push_back (std::move (route));
    }
#else
    juce::ignoreUnused (graph);
#endif
}

const std::vector<AsioVadProRouter::Endpoint>& AsioVadProRouter::getEndpoints() const noexcept
{
    return impl->endpoints;
}

juce::AudioProcessorGraph::Node::Ptr AsioVadProRouter::getInputNode (const juce::String& endpointId) const
{
#if JUCE_WINDOWS
    if (const auto* route = impl->findRoute (endpointId))
        return route->inputNode;
#else
    juce::ignoreUnused (endpointId);
#endif

    return nullptr;
}

juce::AudioProcessorGraph::Node::Ptr AsioVadProRouter::getOutputNode (const juce::String& endpointId) const
{
#if JUCE_WINDOWS
    if (const auto* route = impl->findRoute (endpointId))
        return route->outputNode;
#else
    juce::ignoreUnused (endpointId);
#endif

    return nullptr;
}

bool AsioVadProRouter::usesDeviceName (const juce::String& deviceName) const
{
#if JUCE_WINDOWS
    for (const auto& route : impl->routes)
    {
        if (deviceName.equalsIgnoreCase (route.endpoint.name))
            return true;

        if (route.pairedMixName.isNotEmpty()
            && deviceName.equalsIgnoreCase (route.pairedMixName))
        {
            return true;
        }
    }
#else
    juce::ignoreUnused (deviceName);
#endif

    return false;
}

void AsioVadProRouter::prepareMainDevice (const juce::String& inputDeviceName,
                                          const juce::String& outputDeviceName)
{
#if JUCE_WINDOWS
    AsioVadProAttachmentLease newAttachment;

    if (usesDeviceName (inputDeviceName) || usesDeviceName (outputDeviceName))
        newAttachment = acquireAsioVadProAttachment();

    std::lock_guard<std::mutex> lock (impl->attachmentMutex);
    impl->pendingAttachment = std::move (newAttachment);
#else
    juce::ignoreUnused (inputDeviceName, outputDeviceName);
#endif
}

void AsioVadProRouter::finishMainDevice()
{
#if JUCE_WINDOWS
    std::lock_guard<std::mutex> lock (impl->attachmentMutex);
    impl->currentAttachment = std::move (impl->pendingAttachment);
#endif
}

void AsioVadProRouter::syncDeviceFormat (juce::AudioIODevice& device)
{
#if JUCE_WINDOWS
    ConfiguredDeviceFormat format;
    format.sampleRate = juce::roundToInt (device.getCurrentSampleRate());
    format.containerBits = 32;
    format.validBits = 32;

    if (format.sampleRate > 0)
        syncVirtualEndpointFormats (format);
#else
    juce::ignoreUnused (device);
#endif
}

void AsioVadProRouter::transferFromAudioCallback (int numFrames) noexcept
{
#if JUCE_WINDOWS
    if (auto* attachment = impl->callbackAttachment.load (std::memory_order_acquire))
        attachment->transferFromAudioCallback (numFrames);
#else
    juce::ignoreUnused (numFrames);
#endif
}

void AsioVadProRouter::setEndpointActive (const juce::String& endpointId,
                                          bool inputActive, bool outputActive)
{
#if JUCE_WINDOWS
    if (auto* route = impl->findRoute (endpointId))
    {
        if (outputActive && route->outputProcessor != nullptr && impl->mixAttachment == nullptr)
        {
            auto attachment = acquireAsioVadProAttachment();

            if (attachment != nullptr)
            {
                impl->mixAttachment = std::move (attachment);
                impl->callbackAttachment.store (
                    std::static_pointer_cast<AttachmentState> (impl->mixAttachment).get(),
                    std::memory_order_release);
            }
        }

        if (route->inputProcessor != nullptr)
            route->inputProcessor->setActive (inputActive);

        if (route->outputProcessor != nullptr)
            route->outputProcessor->setActive (outputActive);
    }
#else
    juce::ignoreUnused (endpointId, inputActive, outputActive);
#endif
}

void AsioVadProRouter::stopAll()
{
#if JUCE_WINDOWS
    impl->stopAll();
#endif
}

} // namespace minimixer
