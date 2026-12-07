#pragma once

#include "miniporttables.h"

class CMiniportWaveRT;

/*++
  WaveRT stream object.  Emulates a DMA engine with a high resolution timer:
  the play/write position advances at the format's byte rate, and buffer
  completion events are signalled to the audio engine.
--*/
class CMiniportWaveRTStream : public IMiniportWaveRTStreamNotification
{
public:
    CMiniportWaveRTStream();
    ~CMiniportWaveRTStream();

    NTSTATUS Init
    (
        _In_ CMiniportWaveRT *   Miniport,
        _In_ PPORTWAVERTSTREAM   PortStream,
        _In_ ULONG               Pin,
        _In_ BOOLEAN             Capture,
        _In_ PKSDATAFORMAT       DataFormat
    );

    // IUnknown
    STDMETHODIMP_(NTSTATUS) QueryInterface(REFIID Interface, _Outptr_ PVOID * Object);
    STDMETHODIMP_(ULONG) AddRef();
    STDMETHODIMP_(ULONG) Release();

    // IMiniportWaveRTStream
    STDMETHODIMP_(NTSTATUS) SetFormat(_In_ PKSDATAFORMAT DataFormat);
    STDMETHODIMP_(NTSTATUS) SetState(_In_ KSSTATE State);
    STDMETHODIMP_(NTSTATUS) GetPosition(_Out_ PKSAUDIO_POSITION Position);
    STDMETHODIMP_(NTSTATUS) AllocateAudioBuffer(
        _In_ ULONG RequestedSize,
        _Out_ PMDL * AudioBufferMdl,
        _Out_ ULONG * ActualSize,
        _Out_ ULONG * OffsetFromFirstPage,
        _Out_ MEMORY_CACHING_TYPE * CacheType);
    STDMETHODIMP_(void) FreeAudioBuffer(_In_opt_ PMDL AudioBufferMdl, _In_ ULONG BufferSize);
    STDMETHODIMP_(void) GetHWLatency(_Out_ PKSRTAUDIO_HWLATENCY HwLatency);
    STDMETHODIMP_(NTSTATUS) GetPositionRegister(_Out_ PKSRTAUDIO_HWREGISTER Register);
    STDMETHODIMP_(NTSTATUS) GetClockRegister(_Out_ PKSRTAUDIO_HWREGISTER Register);

    // IMiniportWaveRTStreamNotification
    STDMETHODIMP_(NTSTATUS) AllocateBufferWithNotification(
        _In_ ULONG NotificationCount,
        _In_ ULONG RequestedSize,
        _Out_ PMDL * AudioBufferMdl,
        _Out_ ULONG * ActualSize,
        _Out_ ULONG * OffsetFromFirstPage,
        _Out_ MEMORY_CACHING_TYPE * CacheType);
    STDMETHODIMP_(void) FreeBufferWithNotification(_In_ PMDL AudioBufferMdl, _In_ ULONG BufferSize);
    STDMETHODIMP_(NTSTATUS) RegisterNotificationEvent(_In_ PKEVENT NotificationEvent);
    STDMETHODIMP_(NTSTATUS) UnregisterNotificationEvent(_In_ PKEVENT NotificationEvent);

    // Called by the notification timer.
    void TimerNotify();

private:
    void UpdatePositionLocked(_In_ LARGE_INTEGER Qpc);
    void TransferCableDataLocked(_In_ ULONG ByteDisplacement);
    void SilenceNewCaptureDataLocked(_In_ ULONG ByteDisplacement);
    NTSTATUS AllocateBufferCommon(
        _In_ ULONG NotificationCount,
        _In_ ULONG RequestedSize,
        _Out_ PMDL * AudioBufferMdl,
        _Out_ ULONG * ActualSize,
        _Out_ ULONG * OffsetFromFirstPage,
        _Out_ MEMORY_CACHING_TYPE * CacheType);

    LONG                    m_RefCount;
    CMiniportWaveRT *       m_Miniport;
    PPORTWAVERTSTREAM       m_PortStream;

    ULONG                   m_Pin;
    BOOLEAN                 m_Capture;
    BOOLEAN                 m_LoopbackEnabled;      // stream format matches the cable byte pipe
    KSSTATE                 m_KsState;

    PWAVEFORMATEXTENSIBLE   m_WaveFormat;
    ULONG                   m_DmaMovementRate;      // average bytes per second

    BYTE *                  m_DmaBuffer;
    ULONG                   m_DmaBufferSize;
    ULONG                   m_NotificationsPerBuffer;
    ULONG                   m_NotificationIntervalMs;

    KSPIN_LOCK              m_PositionSpinLock;
    ULONGLONG               m_PlayPosition;
    ULONGLONG               m_WritePosition;
    ULONGLONG               m_LinearPosition;
    ULONGLONG               m_PresentationPosition;
    LONGLONG                m_DmaTimeStamp;         // in 100ns units
    LONGLONG                m_ElapsedTimeCarryForward;
    ULONG                   m_ByteDisplacementCarryForward;
    LARGE_INTEGER           m_PerformanceCounterFrequency;

    PEX_TIMER               m_NotificationTimer;
    LONGLONG                m_LastDpcTimeStamp;     // in 100ns units
    LONGLONG                m_DpcTimeCarryForward;
    LIST_ENTRY              m_NotificationList;

    friend class CMiniportWaveRT;
};

/*++
  WaveRT wave miniport.  One instance serves both directions of the virtual
  device (four pins), exactly like the WDM2VST reference device.
--*/
class CMiniportWaveRT : public IMiniportWaveRT
{
public:
    CMiniportWaveRT(_In_ CAdapterCommon * AdapterCommon);
    ~CMiniportWaveRT();

    // IUnknown
    STDMETHODIMP_(NTSTATUS) QueryInterface(REFIID Interface, _Outptr_ PVOID * Object);
    STDMETHODIMP_(ULONG) AddRef();
    STDMETHODIMP_(ULONG) Release();

    // IMiniport
    STDMETHODIMP_(NTSTATUS) GetDescription(_Out_ PPCFILTER_DESCRIPTOR * Description);
    STDMETHODIMP_(NTSTATUS) DataRangeIntersection(
        _In_ ULONG PinId,
        _In_ PKSDATARANGE DataRange,
        _In_ PKSDATARANGE MatchingDataRange,
        _In_ ULONG OutputBufferLength,
        _Out_writes_bytes_to_opt_(OutputBufferLength, *ResultantFormatLength) PVOID ResultantFormat,
        _Out_ PULONG ResultantFormatLength);

    // IMiniportWaveRT
    STDMETHODIMP_(NTSTATUS) Init(
        _In_ PUNKNOWN UnknownAdapter,
        _In_ PRESOURCELIST ResourceList,
        _In_ PPORTWAVERT Port);
    STDMETHODIMP_(NTSTATUS) NewStream(
        _Out_ PMINIPORTWAVERTSTREAM * Stream,
        _In_ PPORTWAVERTSTREAM PortStream,
        _In_ ULONG Pin,
        _In_ BOOLEAN Capture,
        _In_ PKSDATAFORMAT DataFormat);
    STDMETHODIMP_(NTSTATUS) GetDeviceDescription(_Out_ PDEVICE_DESCRIPTION DeviceDescription);

    CAdapterCommon * GetAdapterCommon() const { return m_AdapterCommon; }

    // Render streams use the speaker cable (system playback -> mixer input),
    // capture streams use the microphone cable (mixer output -> recorder).
    CMiniMixerCable * GetCable(_In_ BOOLEAN Capture) const
    {
        return (m_AdapterCommon != NULL)
                   ? m_AdapterCommon->GetCable(Capture ? MMWDM_CABLE_MIC : MMWDM_CABLE_SPEAKER)
                   : NULL;
    }

private:
    LONG                m_RefCount;
    CAdapterCommon *    m_AdapterCommon;
    PPORTWAVERT         m_Port;
};
