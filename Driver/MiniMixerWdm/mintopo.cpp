#include "mintopo.h"

//---------------------------------------------------------------------------
// Topology filter descriptions
//---------------------------------------------------------------------------

static
KSDATARANGE g_TopoPinDataRange =
{
    sizeof(KSDATARANGE), 0, 0, 0,
    STATICGUIDOF(KSDATAFORMAT_TYPE_AUDIO),
    STATICGUIDOF(KSDATAFORMAT_SUBTYPE_ANALOG),
    STATICGUIDOF(KSDATAFORMAT_SPECIFIER_NONE)
};

static
PKSDATARANGE g_TopoPinDataRangePointers[] =
{
    &g_TopoPinDataRange
};

//--- Topology pins: pin0/1 = render bridge + speaker, pin2/3 = capture -----
static
PCPIN_DESCRIPTOR g_TopoPins[] =
{
    // KSPIN_TOPO_RENDER_BRIDGE : bridge from the wave filter (IN)
    {
        0, 0, 0, NULL,
        {
            0, NULL, 0, NULL,
            SIZEOF_ARRAY(g_TopoPinDataRangePointers), g_TopoPinDataRangePointers,
            KSPIN_DATAFLOW_IN, KSPIN_COMMUNICATION_NONE,
            &KSCATEGORY_AUDIO, NULL, 0
        }
    },
    // KSPIN_TOPO_SPEAKER : render endpoint (OUT), EP\0
    {
        0, 0, 0, NULL,
        {
            0, NULL, 0, NULL,
            SIZEOF_ARRAY(g_TopoPinDataRangePointers), g_TopoPinDataRangePointers,
            KSPIN_DATAFLOW_OUT, KSPIN_COMMUNICATION_NONE,
            &KSNODETYPE_SPEAKER, NULL, 0
        }
    },
    // KSPIN_TOPO_CAPTURE_BRIDGE : bridge towards the wave filter (OUT)
    {
        0, 0, 0, NULL,
        {
            0, NULL, 0, NULL,
            SIZEOF_ARRAY(g_TopoPinDataRangePointers), g_TopoPinDataRangePointers,
            KSPIN_DATAFLOW_OUT, KSPIN_COMMUNICATION_NONE,
            &KSCATEGORY_AUDIO, NULL, 0
        }
    },
    // KSPIN_TOPO_RECORDER : capture endpoint (IN), EP\1
    {
        0, 0, 0, NULL,
        {
            0, NULL, 0, NULL,
            SIZEOF_ARRAY(g_TopoPinDataRangePointers), g_TopoPinDataRangePointers,
            KSPIN_DATAFLOW_IN, KSPIN_COMMUNICATION_NONE,
            &KSNODETYPE_MULTITRACK_RECORDER, NULL, 0
        }
    },
};

static
PCNODE_DESCRIPTOR g_TopoNodes[] =
{
    { 0, NULL, &KSNODETYPE_VOLUME, NULL },   // node 0: render volume
    { 0, NULL, &KSNODETYPE_VOLUME, NULL },   // node 1: capture volume
};

static
PCCONNECTION_DESCRIPTOR g_TopoConnections[] =
{
    { PCFILTER_NODE, KSPIN_TOPO_RENDER_BRIDGE, 0, 1 },   // bridge -> render volume
    { 0, 0, PCFILTER_NODE, KSPIN_TOPO_SPEAKER },         // render volume -> speaker
    { PCFILTER_NODE, KSPIN_TOPO_RECORDER, 1, 1 },        // recorder -> capture volume
    { 1, 0, PCFILTER_NODE, KSPIN_TOPO_CAPTURE_BRIDGE },  // capture volume -> bridge
};

static
PCFILTER_DESCRIPTOR g_TopoDescriptor =
{
    0, NULL,
    sizeof(PCPIN_DESCRIPTOR), SIZEOF_ARRAY(g_TopoPins), g_TopoPins,
    sizeof(PCNODE_DESCRIPTOR), SIZEOF_ARRAY(g_TopoNodes), g_TopoNodes,
    SIZEOF_ARRAY(g_TopoConnections), g_TopoConnections,
    0, NULL
};

#pragma code_seg("PAGE")

CMiniportTopology::CMiniportTopology(_In_ CAdapterCommon * AdapterCommon)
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

CMiniportTopology::~CMiniportTopology()
{
    PAGED_CODE();

    if (m_AdapterCommon)
    {
        m_AdapterCommon->Release();
        m_AdapterCommon = NULL;
    }
}

STDMETHODIMP_(NTSTATUS)
CMiniportTopology::QueryInterface
(
    REFIID  Interface,
    _Outptr_ PVOID * Object
)
{
    PAGED_CODE();

    ASSERT(Object);

    if (IsEqualGUIDAligned(Interface, IID_IUnknown))
    {
        *Object = PVOID(PUNKNOWN(PMINIPORTTOPOLOGY(this)));
    }
    else if (IsEqualGUIDAligned(Interface, IID_IMiniport))
    {
        *Object = PVOID(PMINIPORT(this));
    }
    else if (IsEqualGUIDAligned(Interface, IID_IMiniportTopology))
    {
        *Object = PVOID(PMINIPORTTOPOLOGY(this));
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

STDMETHODIMP_(ULONG) CMiniportTopology::AddRef()
{
    return (ULONG)InterlockedIncrement(&m_RefCount);
}

STDMETHODIMP_(ULONG) CMiniportTopology::Release()
{
    LONG result = InterlockedDecrement(&m_RefCount);
    if (result == 0)
    {
        delete this;
    }
    return (ULONG)result;
}

STDMETHODIMP_(NTSTATUS)
CMiniportTopology::Init
(
    _In_ PUNKNOWN        UnknownAdapter,
    _In_ PRESOURCELIST   ResourceList,
    _In_ PPORTTOPOLOGY   Port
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
CMiniportTopology::GetDescription
(
    _Out_ PPCFILTER_DESCRIPTOR * Description
)
{
    PAGED_CODE();

    ASSERT(Description);
    *Description = &g_TopoDescriptor;
    return STATUS_SUCCESS;
}

STDMETHODIMP_(NTSTATUS)
CMiniportTopology::DataRangeIntersection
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

    if (PinId >= 4)
    {
        return STATUS_INVALID_PARAMETER;
    }

    if (DataRange == NULL ||
        !IsEqualGUIDAligned(DataRange->MajorFormat, KSDATAFORMAT_TYPE_AUDIO) ||
        !IsEqualGUIDAligned(DataRange->SubFormat, KSDATAFORMAT_SUBTYPE_ANALOG) ||
        !IsEqualGUIDAligned(DataRange->Specifier, KSDATAFORMAT_SPECIFIER_NONE))
    {
        return STATUS_NOT_SUPPORTED;
    }

    ULONG formatSize = sizeof(KSDATAFORMAT);
    if (OutputBufferLength < formatSize)
    {
        *ResultantFormatLength = formatSize;
        return STATUS_BUFFER_TOO_SMALL;
    }

    PKSDATAFORMAT format = reinterpret_cast<PKSDATAFORMAT>(ResultantFormat);
    RtlZeroMemory(format, formatSize);

    format->FormatSize  = formatSize;
    format->MajorFormat = KSDATAFORMAT_TYPE_AUDIO;
    format->SubFormat   = KSDATAFORMAT_SUBTYPE_ANALOG;
    format->Specifier   = KSDATAFORMAT_SPECIFIER_NONE;

    *ResultantFormatLength = formatSize;
    return STATUS_SUCCESS;
}
