#include "minwave.h"

//---------------------------------------------------------------------------
// Wave filter description
//---------------------------------------------------------------------------

static
KSDATARANGE_AUDIO g_WavePinDataRanges[] =
{
    // 32 bit, 2 channels, 44.1 kHz .. 192 kHz
    {
        { sizeof(KSDATARANGE_AUDIO), 0, 0, 0,
          STATICGUIDOF(KSDATAFORMAT_TYPE_AUDIO),
          STATICGUIDOF(KSDATAFORMAT_SUBTYPE_PCM),
          STATICGUIDOF(KSDATAFORMAT_SPECIFIER_WAVEFORMATEX) },
        MMWDM_MAX_CHANNELS, 32, 32, MMWDM_MIN_SAMPLE_RATE, MMWDM_MAX_SAMPLE_RATE
    },
    // 24 bit
    {
        { sizeof(KSDATARANGE_AUDIO), 0, 0, 0,
          STATICGUIDOF(KSDATAFORMAT_TYPE_AUDIO),
          STATICGUIDOF(KSDATAFORMAT_SUBTYPE_PCM),
          STATICGUIDOF(KSDATAFORMAT_SPECIFIER_WAVEFORMATEX) },
        MMWDM_MAX_CHANNELS, 24, 24, MMWDM_MIN_SAMPLE_RATE, MMWDM_MAX_SAMPLE_RATE
    },
    // 16 bit
    {
        { sizeof(KSDATARANGE_AUDIO), 0, 0, 0,
          STATICGUIDOF(KSDATAFORMAT_TYPE_AUDIO),
          STATICGUIDOF(KSDATAFORMAT_SUBTYPE_PCM),
          STATICGUIDOF(KSDATAFORMAT_SPECIFIER_WAVEFORMATEX) },
        MMWDM_MAX_CHANNELS, 16, 16, MMWDM_MIN_SAMPLE_RATE, MMWDM_MAX_SAMPLE_RATE
    },
};

static
PKSDATARANGE g_WavePinDataRangePointers[] =
{
    PKSDATARANGE(&g_WavePinDataRanges[0]),
    PKSDATARANGE(&g_WavePinDataRanges[1]),
    PKSDATARANGE(&g_WavePinDataRanges[2]),
};

static
KSDATARANGE g_WaveBridgeDataRange =
{
    sizeof(KSDATARANGE), 0, 0, 0,
    STATICGUIDOF(KSDATAFORMAT_TYPE_AUDIO),
    STATICGUIDOF(KSDATAFORMAT_SUBTYPE_ANALOG),
    STATICGUIDOF(KSDATAFORMAT_SPECIFIER_NONE)
};

static
PKSDATARANGE g_WaveBridgeDataRangePointers[] =
{
    &g_WaveBridgeDataRange
};

//--- Wave filter: pin0/1 = render data+bridge, pin2/3 = capture data+bridge -
static
PCPIN_DESCRIPTOR g_WavePins[] =
{
    // KSPIN_WAVE_RENDER_DATA : render data pin (audio flows into the filter)
    {
        MMWDM_MAX_PIN_INSTANCES,
        MMWDM_MAX_PIN_INSTANCES,
        0,
        NULL,
        {
            0, NULL,
            0, NULL,
            SIZEOF_ARRAY(g_WavePinDataRangePointers), g_WavePinDataRangePointers,
            KSPIN_DATAFLOW_IN,
            KSPIN_COMMUNICATION_SINK,
            &KSCATEGORY_AUDIO,
            NULL,
            0
        }
    },
    // KSPIN_WAVE_RENDER_BRIDGE : render bridge pin (audio flows out to topology)
    {
        0, 0, 0, NULL,
        {
            0, NULL,
            0, NULL,
            SIZEOF_ARRAY(g_WaveBridgeDataRangePointers), g_WaveBridgeDataRangePointers,
            KSPIN_DATAFLOW_OUT,
            KSPIN_COMMUNICATION_NONE,
            &KSCATEGORY_AUDIO,
            NULL,
            0
        }
    },
    // KSPIN_WAVE_CAPTURE_DATA : capture data pin (audio flows out to the host)
    {
        MMWDM_MAX_PIN_INSTANCES,
        MMWDM_MAX_PIN_INSTANCES,
        0,
        NULL,
        {
            0, NULL,
            0, NULL,
            SIZEOF_ARRAY(g_WavePinDataRangePointers), g_WavePinDataRangePointers,
            KSPIN_DATAFLOW_OUT,
            KSPIN_COMMUNICATION_SINK,
            &KSCATEGORY_AUDIO,
            NULL,
            0
        }
    },
    // KSPIN_WAVE_CAPTURE_BRIDGE : capture bridge pin (audio flows in from topology)
    {
        0, 0, 0, NULL,
        {
            0, NULL,
            0, NULL,
            SIZEOF_ARRAY(g_WaveBridgeDataRangePointers), g_WaveBridgeDataRangePointers,
            KSPIN_DATAFLOW_IN,
            KSPIN_COMMUNICATION_NONE,
            &KSCATEGORY_AUDIO,
            NULL,
            0
        }
    },
};

static
PCCONNECTION_DESCRIPTOR g_WaveConnections[] =
{
    { PCFILTER_NODE, KSPIN_WAVE_RENDER_DATA,   PCFILTER_NODE, KSPIN_WAVE_RENDER_BRIDGE },
    { PCFILTER_NODE, KSPIN_WAVE_CAPTURE_BRIDGE, PCFILTER_NODE, KSPIN_WAVE_CAPTURE_DATA },
};

static
PCFILTER_DESCRIPTOR g_WaveFilterDescriptor =
{
    0,
    NULL,
    sizeof(PCPIN_DESCRIPTOR),
    SIZEOF_ARRAY(g_WavePins),
    g_WavePins,
    sizeof(PCNODE_DESCRIPTOR),
    0,
    NULL,
    SIZEOF_ARRAY(g_WaveConnections),
    g_WaveConnections,
    0,
    NULL
};

struct NotificationListEntry
{
    LIST_ENTRY  ListEntry;
    PKEVENT     NotificationEvent;
};

//---------------------------------------------------------------------------
// CMiniportWaveRT
//---------------------------------------------------------------------------

#pragma code_seg("PAGE")

CMiniportWaveRT::CMiniportWaveRT(_In_ CAdapterCommon * AdapterCommon)
{
    PAGED_CODE();

    m_RefCount      = 1;
    m_AdapterCommon = AdapterCommon;
    m_Port          = NULL;

    if (AdapterCommon)
    {
        AdapterCommon->AddRef();
    }
}

CMiniportWaveRT::~CMiniportWaveRT()
{
    PAGED_CODE();

    if (m_AdapterCommon)
    {
        m_AdapterCommon->Release();
        m_AdapterCommon = NULL;
    }
}

STDMETHODIMP_(NTSTATUS)
CMiniportWaveRT::QueryInterface
(
    REFIID  Interface,
    _Outptr_ PVOID * Object
)
{
    PAGED_CODE();

    ASSERT(Object);

    if (IsEqualGUIDAligned(Interface, IID_IUnknown))
    {
        *Object = PVOID(PUNKNOWN(PMINIPORTWAVERT(this)));
    }
    else if (IsEqualGUIDAligned(Interface, IID_IMiniport))
    {
        *Object = PVOID(PMINIPORT(this));
    }
    else if (IsEqualGUIDAligned(Interface, IID_IMiniportWaveRT))
    {
        *Object = PVOID(PMINIPORTWAVERT(this));
    }
    else
    {
        *Object = NULL;
    }

    if (*Object)
    {
        PUNKNOWN(*Object)->AddRef();
        return STATUS_SUCCESS;
    }

    return STATUS_INVALID_PARAMETER;
}

STDMETHODIMP_(ULONG) CMiniportWaveRT::AddRef()
{
    return (ULONG)InterlockedIncrement(&m_RefCount);
}

STDMETHODIMP_(ULONG) CMiniportWaveRT::Release()
{
    LONG result = InterlockedDecrement(&m_RefCount);
    if (result == 0)
    {
        delete this;
    }
    return (ULONG)result;
}

STDMETHODIMP_(NTSTATUS)
CMiniportWaveRT::Init
(
    _In_ PUNKNOWN        UnknownAdapter,
    _In_ PRESOURCELIST   ResourceList,
    _In_ PPORTWAVERT     Port
)
{
    PAGED_CODE();

    UNREFERENCED_PARAMETER(UnknownAdapter);
    UNREFERENCED_PARAMETER(ResourceList);

    if (Port == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }

    m_Port = Port;
    return STATUS_SUCCESS;
}

STDMETHODIMP_(NTSTATUS)
CMiniportWaveRT::GetDescription
(
    _Out_ PPCFILTER_DESCRIPTOR * Description
)
{
    PAGED_CODE();

    ASSERT(Description);
    *Description = &g_WaveFilterDescriptor;
    return STATUS_SUCCESS;
}

STDMETHODIMP_(NTSTATUS)
CMiniportWaveRT::GetDeviceDescription
(
    _Out_ PDEVICE_DESCRIPTION DeviceDescription
)
{
    PAGED_CODE();

    ASSERT(DeviceDescription);

    RtlZeroMemory(DeviceDescription, sizeof(DEVICE_DESCRIPTION));

    DeviceDescription->Master             = TRUE;
    DeviceDescription->ScatterGather       = TRUE;
    DeviceDescription->Dma32BitAddresses   = TRUE;
    DeviceDescription->InterfaceType       = PCIBus;
    DeviceDescription->MaximumLength       = 0xFFFFFFFF;

    return STATUS_SUCCESS;
}

STDMETHODIMP_(NTSTATUS)
CMiniportWaveRT::NewStream
(
    _Out_ PMINIPORTWAVERTSTREAM * Stream,
    _In_  PPORTWAVERTSTREAM       PortStream,
    _In_  ULONG                   Pin,
    _In_  BOOLEAN                 Capture,
    _In_  PKSDATAFORMAT           DataFormat
)
{
    PAGED_CODE();

    ASSERT(Stream);
    ASSERT(DataFormat);

    *Stream = NULL;

    if (Pin != KSPIN_WAVE_RENDER_DATA && Pin != KSPIN_WAVE_CAPTURE_DATA)
    {
        return STATUS_INVALID_PARAMETER;
    }
    if (!MMWDMIsFormatValid(DataFormat))
    {
        return STATUS_INVALID_PARAMETER;
    }

    BOOLEAN capture = (Pin == KSPIN_WAVE_CAPTURE_DATA) ? TRUE : FALSE;
    UNREFERENCED_PARAMETER(Capture);

    CMiniportWaveRTStream * stream =
        new (NonPagedPoolNx, MMWDM_POOLTAG) CMiniportWaveRTStream();
    if (stream == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    NTSTATUS status = stream->Init(this, PortStream, Pin, capture, DataFormat);
    if (!NT_SUCCESS(status))
    {
        stream->Release();
        return status;
    }

    *Stream = PMINIPORTWAVERTSTREAM(stream);
    return STATUS_SUCCESS;
}

STDMETHODIMP_(NTSTATUS)
CMiniportWaveRT::DataRangeIntersection
(
    _In_ ULONG  PinId,
    _In_ PKSDATARANGE DataRange,
    _In_ PKSDATARANGE MatchingDataRange,
    _In_ ULONG  OutputBufferLength,
    _Out_writes_bytes_to_opt_(OutputBufferLength, *ResultantFormatLength) PVOID ResultantFormat,
    _Out_ PULONG ResultantFormatLength
)
{
    PAGED_CODE();

    UNREFERENCED_PARAMETER(MatchingDataRange);

    if (PinId != KSPIN_WAVE_RENDER_DATA && PinId != KSPIN_WAVE_CAPTURE_DATA)
    {
        return STATUS_NOT_SUPPORTED;
    }
    if (!MMWDMIsPcmDataRange(DataRange))
    {
        return STATUS_NOT_SUPPORTED;
    }

    PKSDATARANGE_AUDIO dataRangeAudio = reinterpret_cast<PKSDATARANGE_AUDIO>(DataRange);

    ULONG channels = dataRangeAudio->MaximumChannels;
    if (channels > MMWDM_MAX_CHANNELS)
    {
        channels = MMWDM_MAX_CHANNELS;
    }
    if (channels == 0)
    {
        return STATUS_NOT_SUPPORTED;
    }

    ULONG bits = 0;
    for (ULONG i = 0; i < SIZEOF_ARRAY(g_MMWDMSupportedBits); i++)
    {
        ULONG candidate = g_MMWDMSupportedBits[i];
        if (candidate >= dataRangeAudio->MinimumBitsPerSample &&
            candidate <= dataRangeAudio->MaximumBitsPerSample)
        {
            bits = candidate;
            break;
        }
    }
    if (bits == 0)
    {
        return STATUS_NOT_SUPPORTED;
    }

    ULONG sampleRate = 48000;
    if (sampleRate < dataRangeAudio->MinimumSampleFrequency)
    {
        sampleRate = dataRangeAudio->MinimumSampleFrequency;
    }
    if (sampleRate > dataRangeAudio->MaximumSampleFrequency)
    {
        sampleRate = dataRangeAudio->MaximumSampleFrequency;
    }

    ULONG formatSize = sizeof(KSDATAFORMAT_WAVEFORMATEX);
    if (OutputBufferLength < formatSize)
    {
        *ResultantFormatLength = formatSize;
        return STATUS_BUFFER_TOO_SMALL;
    }

    PKSDATAFORMAT_WAVEFORMATEX format =
        reinterpret_cast<PKSDATAFORMAT_WAVEFORMATEX>(ResultantFormat);

    RtlZeroMemory(format, formatSize);

    format->DataFormat.FormatSize  = formatSize;
    format->DataFormat.Flags       = 0;
    format->DataFormat.SampleSize  = 0;
    format->DataFormat.Reserved    = 0;
    format->DataFormat.MajorFormat = KSDATAFORMAT_TYPE_AUDIO;
    format->DataFormat.SubFormat   = KSDATAFORMAT_SUBTYPE_PCM;
    format->DataFormat.Specifier   = KSDATAFORMAT_SPECIFIER_WAVEFORMATEX;

    format->WaveFormatEx.wFormatTag      = WAVE_FORMAT_PCM;
    format->WaveFormatEx.nChannels       = (USHORT)channels;
    format->WaveFormatEx.nSamplesPerSec  = sampleRate;
    format->WaveFormatEx.wBitsPerSample  = (USHORT)bits;
    format->WaveFormatEx.nBlockAlign     = (USHORT)(channels * bits / 8);
    format->WaveFormatEx.nAvgBytesPerSec = sampleRate * format->WaveFormatEx.nBlockAlign;
    format->WaveFormatEx.cbSize          = 0;

    *ResultantFormatLength = formatSize;
    return STATUS_SUCCESS;
}

//---------------------------------------------------------------------------
// CMiniportWaveRTStream
//---------------------------------------------------------------------------

static EXT_CALLBACK TimerNotifyRT;

#pragma code_seg()
static VOID TimerNotifyRT(_In_ PEX_TIMER Timer, _In_opt_ PVOID DeferredContext)
{
    UNREFERENCED_PARAMETER(Timer);

    CMiniportWaveRTStream * pStream =
        reinterpret_cast<CMiniportWaveRTStream *>(DeferredContext);

    if (pStream != NULL)
    {
        pStream->TimerNotify();
    }
}

#pragma code_seg("PAGE")

CMiniportWaveRTStream::CMiniportWaveRTStream()
{
    PAGED_CODE();

    m_RefCount          = 1;
    m_Miniport          = NULL;
    m_PortStream        = NULL;
    m_Pin               = 0;
    m_Capture           = FALSE;
    m_LoopbackEnabled   = FALSE;
    m_KsState           = KSSTATE_STOP;
    m_WaveFormat        = NULL;
    m_DmaMovementRate   = 0;
    m_DmaBuffer         = NULL;
    m_DmaBufferSize     = 0;
    m_NotificationsPerBuffer = 0;
    m_NotificationIntervalMs = 0;
    m_PlayPosition      = 0;
    m_WritePosition     = 0;
    m_LinearPosition    = 0;
    m_PresentationPosition = 0;
    m_DmaTimeStamp      = 0;
    m_ElapsedTimeCarryForward = 0;
    m_ByteDisplacementCarryForward = 0;
    m_NotificationTimer = NULL;
    m_LastDpcTimeStamp  = 0;
    m_DpcTimeCarryForward = 0;
    m_PerformanceCounterFrequency.QuadPart = 0;

    KeInitializeSpinLock(&m_PositionSpinLock);
    InitializeListHead(&m_NotificationList);
}

CMiniportWaveRTStream::~CMiniportWaveRTStream()
{
    PAGED_CODE();

    if (m_NotificationTimer != NULL)
    {
        ExCancelTimer(m_NotificationTimer, NULL);
        KeFlushQueuedDpcs();
        ExDeleteTimer(m_NotificationTimer, TRUE, FALSE, NULL);
        m_NotificationTimer = NULL;
    }

    while (!IsListEmpty(&m_NotificationList))
    {
        PLIST_ENTRY entry = RemoveHeadList(&m_NotificationList);
        NotificationListEntry * nle =
            CONTAINING_RECORD(entry, NotificationListEntry, ListEntry);
        ExFreePoolWithTag(nle, MMWDM_POOLTAG);
    }

    if (m_WaveFormat != NULL)
    {
        ExFreePoolWithTag(m_WaveFormat, MMWDM_POOLTAG);
        m_WaveFormat = NULL;
    }

    if (m_Miniport != NULL)
    {
        m_Miniport->Release();
        m_Miniport = NULL;
    }
}

NTSTATUS
CMiniportWaveRTStream::Init
(
    _In_ CMiniportWaveRT *  Miniport,
    _In_ PPORTWAVERTSTREAM  PortStream,
    _In_ ULONG              Pin,
    _In_ BOOLEAN            Capture,
    _In_ PKSDATAFORMAT      DataFormat
)
{
    PAGED_CODE();

    if (Miniport == NULL || PortStream == NULL || DataFormat == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }

    PWAVEFORMATEX waveFormatEx = MMWDMGetWaveFormatEx(DataFormat);
    if (waveFormatEx == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }

    m_Miniport   = Miniport;
    m_PortStream = PortStream;
    m_Pin        = Pin;
    m_Capture    = Capture;

    Miniport->AddRef();

    ULONG waveFormatSize = sizeof(WAVEFORMATEX) + waveFormatEx->cbSize;
    m_WaveFormat = reinterpret_cast<PWAVEFORMATEXTENSIBLE>(
        ExAllocatePool2(POOL_FLAG_NON_PAGED, waveFormatSize, MMWDM_POOLTAG));
    if (m_WaveFormat == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlCopyMemory(m_WaveFormat, waveFormatEx, waveFormatSize);

    m_DmaMovementRate = waveFormatEx->nAvgBytesPerSec;

    // Publish the negotiated format so the mixer application can convert to and
    // from its own sample format / rate.
    if (CMiniMixerCable * cable = Miniport->GetCable(Capture))
    {
        cable->SetStreamFormat(waveFormatEx->nSamplesPerSec,
                               waveFormatEx->nChannels,
                               waveFormatEx->wBitsPerSample);
    }

    KeQueryPerformanceCounter(&m_PerformanceCounterFrequency);

    m_NotificationTimer = ExAllocateTimer(TimerNotifyRT, this, EX_TIMER_HIGH_RESOLUTION);
    if (m_NotificationTimer == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    return STATUS_SUCCESS;
}

STDMETHODIMP_(NTSTATUS)
CMiniportWaveRTStream::QueryInterface
(
    REFIID  Interface,
    _Outptr_ PVOID * Object
)
{
    PAGED_CODE();

    ASSERT(Object);

    if (IsEqualGUIDAligned(Interface, IID_IUnknown))
    {
        *Object = PVOID(PUNKNOWN(PMINIPORTWAVERTSTREAM(this)));
    }
    else if (IsEqualGUIDAligned(Interface, IID_IMiniportWaveRTStream))
    {
        *Object = PVOID(PMINIPORTWAVERTSTREAM(this));
    }
    else if (IsEqualGUIDAligned(Interface, IID_IMiniportWaveRTStreamNotification))
    {
        *Object = PVOID(PMINIPORTWAVERTSTREAMNOTIFICATION(this));
    }
    else
    {
        *Object = NULL;
    }

    if (*Object)
    {
        PUNKNOWN(*Object)->AddRef();
        return STATUS_SUCCESS;
    }

    return STATUS_INVALID_PARAMETER;
}

STDMETHODIMP_(ULONG) CMiniportWaveRTStream::AddRef()
{
    return (ULONG)InterlockedIncrement(&m_RefCount);
}

STDMETHODIMP_(ULONG) CMiniportWaveRTStream::Release()
{
    LONG result = InterlockedDecrement(&m_RefCount);
    if (result == 0)
    {
        delete this;
    }
    return (ULONG)result;
}

STDMETHODIMP_(NTSTATUS)
CMiniportWaveRTStream::SetFormat
(
    _In_ PKSDATAFORMAT DataFormat
)
{
    PAGED_CODE();

    UNREFERENCED_PARAMETER(DataFormat);
    return STATUS_SUCCESS;
}

STDMETHODIMP_(NTSTATUS)
CMiniportWaveRTStream::AllocateAudioBuffer
(
    _In_ ULONG RequestedSize,
    _Out_ PMDL * AudioBufferMdl,
    _Out_ ULONG * ActualSize,
    _Out_ ULONG * OffsetFromFirstPage,
    _Out_ MEMORY_CACHING_TYPE * CacheType
)
{
    PAGED_CODE();

    return AllocateBufferCommon(0,
                                RequestedSize,
                                AudioBufferMdl,
                                ActualSize,
                                OffsetFromFirstPage,
                                CacheType);
}

STDMETHODIMP_(void)
CMiniportWaveRTStream::FreeAudioBuffer
(
    _In_opt_ PMDL AudioBufferMdl,
    _In_ ULONG BufferSize
)
{
    PAGED_CODE();

    UNREFERENCED_PARAMETER(BufferSize);

    if (AudioBufferMdl != NULL)
    {
        if (m_DmaBuffer != NULL)
        {
            m_PortStream->UnmapAllocatedPages(m_DmaBuffer, AudioBufferMdl);
            m_DmaBuffer = NULL;
        }
        m_PortStream->FreePagesFromMdl(AudioBufferMdl);
    }

    m_DmaBufferSize = 0;
    m_NotificationsPerBuffer = 0;
    m_NotificationIntervalMs = 0;
}

STDMETHODIMP_(void)
CMiniportWaveRTStream::GetHWLatency
(
    _Out_ PKSRTAUDIO_HWLATENCY HwLatency
)
{
    PAGED_CODE();

    ASSERT(HwLatency);

    HwLatency->ChipsetDelay = 0;
    HwLatency->CodecDelay   = 0;
    HwLatency->FifoSize     = 0;
}

STDMETHODIMP_(NTSTATUS)
CMiniportWaveRTStream::GetPositionRegister
(
    _Out_ PKSRTAUDIO_HWREGISTER Register
)
{
    PAGED_CODE();

    UNREFERENCED_PARAMETER(Register);
    return STATUS_NOT_IMPLEMENTED;
}

STDMETHODIMP_(NTSTATUS)
CMiniportWaveRTStream::GetClockRegister
(
    _Out_ PKSRTAUDIO_HWREGISTER Register
)
{
    PAGED_CODE();

    UNREFERENCED_PARAMETER(Register);
    return STATUS_NOT_IMPLEMENTED;
}

STDMETHODIMP_(NTSTATUS)
CMiniportWaveRTStream::AllocateBufferWithNotification
(
    _In_ ULONG NotificationCount,
    _In_ ULONG RequestedSize,
    _Out_ PMDL * AudioBufferMdl,
    _Out_ ULONG * ActualSize,
    _Out_ ULONG * OffsetFromFirstPage,
    _Out_ MEMORY_CACHING_TYPE * CacheType
)
{
    PAGED_CODE();

    if (NotificationCount == 0)
    {
        return STATUS_INVALID_PARAMETER;
    }

    return AllocateBufferCommon(NotificationCount,
                                RequestedSize,
                                AudioBufferMdl,
                                ActualSize,
                                OffsetFromFirstPage,
                                CacheType);
}

STDMETHODIMP_(void)
CMiniportWaveRTStream::FreeBufferWithNotification
(
    _In_ PMDL AudioBufferMdl,
    _In_ ULONG BufferSize
)
{
    PAGED_CODE();

    FreeAudioBuffer(AudioBufferMdl, BufferSize);
}

STDMETHODIMP_(NTSTATUS)
CMiniportWaveRTStream::RegisterNotificationEvent
(
    _In_ PKEVENT NotificationEvent
)
{
    PAGED_CODE();

    if (NotificationEvent == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }

    NotificationListEntry * entry = reinterpret_cast<NotificationListEntry *>(
        ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(NotificationListEntry), MMWDM_POOLTAG));
    if (entry == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    entry->NotificationEvent = NotificationEvent;
    InsertTailList(&m_NotificationList, &entry->ListEntry);

    return STATUS_SUCCESS;
}

STDMETHODIMP_(NTSTATUS)
CMiniportWaveRTStream::UnregisterNotificationEvent
(
    _In_ PKEVENT NotificationEvent
)
{
    PAGED_CODE();

    for (PLIST_ENTRY le = m_NotificationList.Flink;
         le != &m_NotificationList;
         le = le->Flink)
    {
        NotificationListEntry * entry =
            CONTAINING_RECORD(le, NotificationListEntry, ListEntry);

        if (entry->NotificationEvent == NotificationEvent)
        {
            RemoveEntryList(&entry->ListEntry);
            ExFreePoolWithTag(entry, MMWDM_POOLTAG);
            return STATUS_SUCCESS;
        }
    }

    return STATUS_INVALID_PARAMETER;
}

STDMETHODIMP_(NTSTATUS)
CMiniportWaveRTStream::SetState
(
    _In_ KSSTATE State
)
{
    PAGED_CODE();

    KIRQL oldIrql;

    switch (State)
    {
        case KSSTATE_STOP:
        {
            if (m_NotificationTimer != NULL)
            {
                ExCancelTimer(m_NotificationTimer, NULL);
                KeFlushQueuedDpcs();
            }

            if (!m_Capture && m_Miniport != NULL && m_Miniport->GetCable(m_Capture) != NULL)
            {
                m_Miniport->GetCable(m_Capture)->RenderStop();
            }

            KeAcquireSpinLock(&m_PositionSpinLock, &oldIrql);
            m_PlayPosition       = 0;
            m_WritePosition      = 0;
            m_LinearPosition     = 0;
            m_PresentationPosition = 0;
            m_DmaTimeStamp       = 0;
            m_ElapsedTimeCarryForward = 0;
            m_ByteDisplacementCarryForward = 0;
            KeReleaseSpinLock(&m_PositionSpinLock, oldIrql);

            break;
        }

        case KSSTATE_ACQUIRE:
        {
            break;
        }

        case KSSTATE_PAUSE:
        {
            if (m_NotificationTimer != NULL)
            {
                ExCancelTimer(m_NotificationTimer, NULL);
                KeFlushQueuedDpcs();
            }

            KeAcquireSpinLock(&m_PositionSpinLock, &oldIrql);
            if (m_KsState == KSSTATE_RUN && m_DmaTimeStamp != 0)
            {
                UpdatePositionLocked(KeQueryPerformanceCounter(NULL));
            }
            KeReleaseSpinLock(&m_PositionSpinLock, oldIrql);

            break;
        }

        case KSSTATE_RUN:
        {
            if (m_Miniport != NULL)
            {
                if (CMiniMixerCable * cable = m_Miniport->GetCable(m_Capture))
                {
                    if (m_Capture)
                    {
                        cable->CaptureStart();
                    }
                    else
                    {
                        cable->RenderStart();
                    }
                }
            }

            KeAcquireSpinLock(&m_PositionSpinLock, &oldIrql);
            LARGE_INTEGER qpc;
            KeQueryPerformanceCounter(&qpc);
            m_DmaTimeStamp = m_LastDpcTimeStamp =
                MMWDM_PERF_TO_HNS(m_PerformanceCounterFrequency.QuadPart, qpc);
            m_ElapsedTimeCarryForward = 0;
            m_ByteDisplacementCarryForward = 0;
            m_DpcTimeCarryForward = 0;
            KeReleaseSpinLock(&m_PositionSpinLock, oldIrql);

            if (m_NotificationTimer != NULL && m_NotificationIntervalMs > 0)
            {
                // Relative 1 ms due time, 1 ms period.
                ExSetTimer(m_NotificationTimer, -10000LL, 10000, NULL);
            }
            break;
        }
    }

    m_KsState = State;
    return STATUS_SUCCESS;
}

STDMETHODIMP_(NTSTATUS)
CMiniportWaveRTStream::GetPosition
(
    _Out_ PKSAUDIO_POSITION Position
)
{
    ASSERT(Position);

    KIRQL oldIrql;
    KeAcquireSpinLock(&m_PositionSpinLock, &oldIrql);

    if (m_KsState == KSSTATE_RUN && m_DmaTimeStamp != 0)
    {
        UpdatePositionLocked(KeQueryPerformanceCounter(NULL));
    }

    Position->PlayOffset  = m_PlayPosition;
    Position->WriteOffset = m_WritePosition;

    KeReleaseSpinLock(&m_PositionSpinLock, oldIrql);

    return STATUS_SUCCESS;
}

#pragma code_seg()

void CMiniportWaveRTStream::TimerNotify()
{
    KIRQL   oldIrql;
    BOOLEAN fire = FALSE;

    KeAcquireSpinLock(&m_PositionSpinLock, &oldIrql);

    LARGE_INTEGER qpc = KeQueryPerformanceCounter(NULL);
    LONGLONG now = MMWDM_PERF_TO_HNS(m_PerformanceCounterFrequency.QuadPart, qpc);

    if (m_NotificationIntervalMs > 0)
    {
        LONGLONG elapsed = now - m_LastDpcTimeStamp + m_DpcTimeCarryForward;
        ULONG elapsedMs = (ULONG)(elapsed / 10000);

        if (elapsedMs >= m_NotificationIntervalMs)
        {
            m_DpcTimeCarryForward = elapsed - (LONGLONG)m_NotificationIntervalMs * 10000;
            m_LastDpcTimeStamp = now;
            fire = TRUE;
        }
    }

    if (fire)
    {
        UpdatePositionLocked(qpc);

        if (m_KsState == KSSTATE_RUN)
        {
            for (PLIST_ENTRY le = m_NotificationList.Flink;
                 le != &m_NotificationList;
                 le = le->Flink)
            {
                NotificationListEntry * entry =
                    CONTAINING_RECORD(le, NotificationListEntry, ListEntry);
                KeSetEvent(entry->NotificationEvent, 0, FALSE);
            }
        }
    }

    KeReleaseSpinLock(&m_PositionSpinLock, oldIrql);
}

void CMiniportWaveRTStream::UpdatePositionLocked(_In_ LARGE_INTEGER Qpc)
{
    LONGLONG now = MMWDM_PERF_TO_HNS(m_PerformanceCounterFrequency.QuadPart, Qpc);

    LONGLONG elapsed = now - m_DmaTimeStamp + m_ElapsedTimeCarryForward;
    ULONG elapsedMs = (ULONG)(elapsed / 10000);
    m_ElapsedTimeCarryForward = elapsed % 10000;

    ULONGLONG total = (ULONGLONG)m_DmaMovementRate * elapsedMs + m_ByteDisplacementCarryForward;
    ULONG bytes = (ULONG)(total / 1000);
    m_ByteDisplacementCarryForward = (ULONG)(total % 1000);

    if (bytes == 0)
    {
        m_DmaTimeStamp = now;
        return;
    }

    m_PresentationPosition += bytes;

    if (m_DmaBufferSize != 0)
    {
        if (m_DmaBuffer != NULL && m_Miniport != NULL)
        {
            TransferCableDataLocked(bytes);
        }
        else if (m_Capture)
        {
            SilenceNewCaptureDataLocked(bytes);
        }

        m_PlayPosition = m_WritePosition = (m_WritePosition + bytes) % m_DmaBufferSize;
    }
    else
    {
        m_PlayPosition = m_WritePosition = m_WritePosition + bytes;
    }

    m_LinearPosition += bytes;
    m_DmaTimeStamp = now;
}

void CMiniportWaveRTStream::TransferCableDataLocked(_In_ ULONG ByteDisplacement)
{
    CMiniMixerCable * cable = m_Miniport->GetCable(m_Capture);
    if (cable == NULL || m_DmaBuffer == NULL || m_DmaBufferSize == 0)
    {
        if (m_Capture)
        {
            SilenceNewCaptureDataLocked(ByteDisplacement);
        }
        return;
    }

    ULONG offset = (ULONG)(m_WritePosition % m_DmaBufferSize);
    ULONG remaining = ByteDisplacement;

    while (remaining > 0)
    {
        ULONG run = m_DmaBufferSize - offset;
        if (run > remaining)
        {
            run = remaining;
        }

        if (m_Capture)
        {
            cable->CaptureRead(m_DmaBuffer + offset, run);
        }
        else
        {
            cable->RenderWrite(m_DmaBuffer + offset, run);
        }

        offset = (offset + run) % m_DmaBufferSize;
        remaining -= run;
    }
}

void CMiniportWaveRTStream::SilenceNewCaptureDataLocked(_In_ ULONG ByteDisplacement)
{
    if (m_DmaBuffer == NULL || m_DmaBufferSize == 0)
    {
        return;
    }

    ULONG offset = (ULONG)(m_LinearPosition % m_DmaBufferSize);

    while (ByteDisplacement > 0)
    {
        ULONG runWrite = min(ByteDisplacement, m_DmaBufferSize - offset);
        RtlZeroMemory(m_DmaBuffer + offset, runWrite);
        offset = (offset + runWrite) % m_DmaBufferSize;
        ByteDisplacement -= runWrite;
    }
}

#pragma code_seg("PAGE")

NTSTATUS
CMiniportWaveRTStream::AllocateBufferCommon
(
    _In_ ULONG NotificationCount,
    _In_ ULONG RequestedSize,
    _Out_ PMDL * AudioBufferMdl,
    _Out_ ULONG * ActualSize,
    _Out_ ULONG * OffsetFromFirstPage,
    _Out_ MEMORY_CACHING_TYPE * CacheType
)
{
    PAGED_CODE();

    ASSERT(AudioBufferMdl);
    ASSERT(ActualSize);
    ASSERT(OffsetFromFirstPage);
    ASSERT(CacheType);

    if (m_WaveFormat == NULL || m_DmaMovementRate == 0)
    {
        return STATUS_UNSUCCESSFUL;
    }

    if (RequestedSize == 0 || RequestedSize < m_WaveFormat->Format.nBlockAlign)
    {
        return STATUS_UNSUCCESSFUL;
    }

    if (NotificationCount != 0 && (RequestedSize % NotificationCount) != 0)
    {
        return STATUS_INVALID_PARAMETER;
    }

    RequestedSize -= RequestedSize % m_WaveFormat->Format.nBlockAlign;
    if (RequestedSize == 0)
    {
        return STATUS_UNSUCCESSFUL;
    }

    PHYSICAL_ADDRESS highAddress;
    highAddress.HighPart = 0;
    highAddress.LowPart  = 0xFFFFFFFF;

    PMDL bufferMdl = m_PortStream->AllocatePagesForMdl(highAddress, RequestedSize);
    if (bufferMdl == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    m_DmaBuffer = reinterpret_cast<BYTE *>(
        m_PortStream->MapAllocatedPages(bufferMdl, MmCached));
    if (m_DmaBuffer == NULL)
    {
        m_PortStream->FreePagesFromMdl(bufferMdl);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    RtlZeroMemory(m_DmaBuffer, RequestedSize);

    m_DmaBufferSize = RequestedSize;
    m_NotificationsPerBuffer = NotificationCount;

    if (NotificationCount != 0)
    {
        ULONG bufferDurationMs =
            (ULONG)(((ULONGLONG)RequestedSize * 1000) / m_DmaMovementRate);
        m_NotificationIntervalMs = bufferDurationMs / NotificationCount;
        if (m_NotificationIntervalMs == 0)
        {
            m_NotificationIntervalMs = 1;
        }
    }
    else
    {
        m_NotificationIntervalMs = 0;
    }

    *AudioBufferMdl      = bufferMdl;
    *ActualSize          = RequestedSize;
    *OffsetFromFirstPage = 0;
    *CacheType           = MmCached;

    return STATUS_SUCCESS;
}
