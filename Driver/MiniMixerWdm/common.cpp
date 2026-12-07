#include "common.h"

//===========================================================================
// Shared position helpers.  The positions live in the shared section and are
// touched by the driver (any IRQL) and by the user mode audio thread, so all
// accesses go through interlocked operations.
//===========================================================================

static FORCEINLINE LONGLONG MiniMixerLoad64(_In_ volatile long long * Value)
{
    return InterlockedCompareExchange64(reinterpret_cast<volatile LONG64 *>(Value), 0, 0);
}

static FORCEINLINE void MiniMixerStore64(_In_ volatile long long * Value, _In_ LONGLONG NewValue)
{
    InterlockedExchange64(reinterpret_cast<volatile LONG64 *>(Value), NewValue);
}

static FORCEINLINE unsigned int MiniMixerLoad32(_In_ volatile unsigned int * Value)
{
    return (unsigned int)InterlockedCompareExchange(
        reinterpret_cast<volatile LONG *>(Value), 0, 0);
}

static FORCEINLINE void MiniMixerStore32(_In_ volatile unsigned int * Value, _In_ unsigned int NewValue)
{
    InterlockedExchange(reinterpret_cast<volatile LONG *>(Value), (LONG)NewValue);
}

#pragma code_seg("PAGE")

//---------------------------------------------------------------------------
// Named section creation / mapping
//---------------------------------------------------------------------------

// S-1-1-0 (Everyone), revision 1, one sub-authority.
static const UCHAR g_EveryoneSid[] =
{
    1, 1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0
};

NTSTATUS CAdapterCommon::InitSharedMemory()
{
    PAGED_CODE();

    NTSTATUS status;
    UNICODE_STRING sectionName;
    OBJECT_ATTRIBUTES objectAttributes;
    SECURITY_DESCRIPTOR securityDescriptor;
    UCHAR aclBuffer[64];
    PACL acl = reinterpret_cast<PACL>(aclBuffer);
    LARGE_INTEGER maximumSize;
    HANDLE sectionHandle = NULL;
    PVOID viewBase = NULL;
    SIZE_T viewSize = 0;
    PMDL mdl = NULL;
    PVOID lockedBase = NULL;

    RtlInitUnicodeString(&sectionName, MMWDM_SHM_NAME);

    // Allow any interactive account to map the section: the mixer application
    // runs unelevated while the section is created by the kernel.
    RtlCreateSecurityDescriptor(&securityDescriptor, SECURITY_DESCRIPTOR_REVISION);
    status = RtlCreateAcl(acl, sizeof(aclBuffer), ACL_REVISION);
    if (!NT_SUCCESS(status))
    {
        return status;
    }
    status = RtlAddAccessAllowedAce(acl, ACL_REVISION, SECTION_ALL_ACCESS,
                                    (PSID)g_EveryoneSid);
    if (!NT_SUCCESS(status))
    {
        return status;
    }
    status = RtlSetDaclSecurityDescriptor(&securityDescriptor, TRUE, acl, FALSE);
    if (!NT_SUCCESS(status))
    {
        return status;
    }

    InitializeObjectAttributes(&objectAttributes,
                               &sectionName,
                               OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE,
                               NULL,
                               &securityDescriptor);

    maximumSize.QuadPart = MMWDM_SHM_TOTAL_SIZE;

    status = ZwCreateSection(&sectionHandle,
                             SECTION_ALL_ACCESS,
                             &objectAttributes,
                             &maximumSize,
                             PAGE_READWRITE,
                             SEC_COMMIT,
                             NULL);

    if (status == STATUS_OBJECT_NAME_COLLISION)
    {
        // A previous instance left the section behind (the application may
        // still hold a view).  Attach to it instead of failing the device.
        status = ZwOpenSection(&sectionHandle, SECTION_ALL_ACCESS, &objectAttributes);
    }

    if (!NT_SUCCESS(status))
    {
        return status;
    }

    status = ZwMapViewOfSection(sectionHandle,
                                ZwCurrentProcess(),
                                &viewBase,
                                0,
                                MMWDM_SHM_TOTAL_SIZE,
                                NULL,
                                &viewSize,
                                ViewUnmap,
                                0,
                                PAGE_READWRITE);
    if (!NT_SUCCESS(status))
    {
        ZwClose(sectionHandle);
        return status;
    }

    if (viewSize < MMWDM_SHM_TOTAL_SIZE)
    {
        ZwUnmapViewOfSection(ZwCurrentProcess(), viewBase);
        ZwClose(sectionHandle);
        return STATUS_UNSUCCESSFUL;
    }

    // The transfer helpers run from a timer DPC (DISPATCH_LEVEL), so the
    // shared pages must never be paged out.  Lock them for the lifetime of the
    // adapter and use the locked system address for all accesses.
    mdl = IoAllocateMdl(viewBase, MMWDM_SHM_TOTAL_SIZE, FALSE, FALSE, NULL);
    if (mdl == NULL)
    {
        ZwUnmapViewOfSection(ZwCurrentProcess(), viewBase);
        ZwClose(sectionHandle);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    __try
    {
        MmProbeAndLockPages(mdl, KernelMode, IoModifyAccess);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        IoFreeMdl(mdl);
        ZwUnmapViewOfSection(ZwCurrentProcess(), viewBase);
        ZwClose(sectionHandle);
        return STATUS_UNSUCCESSFUL;
    }

    lockedBase = MmGetSystemAddressForMdlSafe(mdl, NormalPagePriority | MdlMappingNoExecute);
    if (lockedBase == NULL)
    {
        MmUnlockPages(mdl);
        IoFreeMdl(mdl);
        ZwUnmapViewOfSection(ZwCurrentProcess(), viewBase);
        ZwClose(sectionHandle);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    m_SharedSection = sectionHandle;
    m_SharedView    = viewBase;
    m_SharedMdl     = mdl;
    m_SharedHeader  = reinterpret_cast<MMWDM_SHARED_HEADER *>(lockedBase);

    // Publish a fresh layout.  Positions are zeroed, so any application that
    // was already attached simply starts over.
    RtlZeroMemory(m_SharedHeader, MMWDM_SHM_TOTAL_SIZE);

    m_SharedHeader->Magic      = MMWDM_SHM_MAGIC;
    m_SharedHeader->Version    = MMWDM_SHM_VERSION;
    m_SharedHeader->HeaderSize = MMWDM_SHM_HEADER_SIZE;
    m_SharedHeader->CableCount = MMWDM_SHM_CABLE_COUNT;
    m_SharedHeader->Sequence   = 1;

    for (ULONG i = 0; i < MMWDM_SHM_CABLE_COUNT; i++)
    {
        MMWDM_SHARED_CABLE * cable = &m_SharedHeader->Cable[i];

        cable->Capacity   = MMWDM_SHM_CABLE_SIZE;
        cable->DataOffset = MMWDM_SHM_HEADER_SIZE + i * MMWDM_SHM_CABLE_SIZE;
        cable->WritePos   = 0;
        cable->ReadPos    = 0;
        cable->Enabled    = 0;
        cable->FormatValid = 1;

        if (i == MMWDM_SHM_CABLE_SPEAKER)
        {
            cable->SampleRate    = 48000;
            cable->Channels      = 2;
            cable->BitsPerSample = 32;
        }
        else
        {
            // Matches what the capture endpoint currently negotiates.
            cable->SampleRate    = 44100;
            cable->Channels      = 2;
            cable->BitsPerSample = 32;
        }
    }

    return STATUS_SUCCESS;
}

void CAdapterCommon::ReleaseSharedMemory()
{
    PAGED_CODE();

    m_SharedHeader = NULL;

    if (m_SharedMdl != NULL)
    {
        MmUnlockPages(m_SharedMdl);
        IoFreeMdl(m_SharedMdl);
        m_SharedMdl = NULL;
    }

    if (m_SharedView != NULL)
    {
        ZwUnmapViewOfSection(ZwCurrentProcess(), m_SharedView);
        m_SharedView = NULL;
    }

    if (m_SharedSection != NULL)
    {
        ZwClose(m_SharedSection);
        m_SharedSection = NULL;
    }
}

//---------------------------------------------------------------------------
// CMiniMixerCable
//---------------------------------------------------------------------------

CMiniMixerCable::CMiniMixerCable()
{
    PAGED_CODE();

    m_Info     = NULL;
    m_Data     = NULL;
    m_Capacity = 0;
}

CMiniMixerCable::~CMiniMixerCable()
{
    PAGED_CODE();
}

NTSTATUS CMiniMixerCable::Init
(
    _Inout_ MMWDM_SHARED_CABLE * Info,
    _In_ BYTE *                  Data,
    _In_ ULONG                   Capacity
)
{
    PAGED_CODE();

    if (Info == NULL || Data == NULL || Capacity == 0)
    {
        return STATUS_INVALID_PARAMETER;
    }

    m_Info     = Info;
    m_Data     = Data;
    m_Capacity = Capacity;

    return STATUS_SUCCESS;
}

#pragma code_seg()

void CMiniMixerCable::RenderStart()
{
    if (m_Info == NULL)
    {
        return;
    }

    MiniMixerStore64(&m_Info->ReadPos, 0);
    MiniMixerStore64(&m_Info->WritePos, 0);
    MiniMixerStore32(&m_Info->Enabled, 1);
}

void CMiniMixerCable::RenderStop()
{
    if (m_Info == NULL)
    {
        return;
    }

    MiniMixerStore32(&m_Info->Enabled, 0);
}

void CMiniMixerCable::CaptureStart()
{
    if (m_Info == NULL)
    {
        return;
    }

    // Start from the newest audio the mixer has written; anything queued
    // while no recorder was listening is stale by definition.
    LONGLONG write = MiniMixerLoad64(&m_Info->WritePos);
    MiniMixerStore64(&m_Info->ReadPos, write);
}

void CMiniMixerCable::SetStreamFormat(_In_ ULONG SampleRate, _In_ ULONG Channels, _In_ ULONG BitsPerSample)
{
    if (m_Info == NULL)
    {
        return;
    }

    MiniMixerStore32(&m_Info->FormatValid, 0);
    MiniMixerStore32(&m_Info->SampleRate, SampleRate);
    MiniMixerStore32(&m_Info->Channels, Channels);
    MiniMixerStore32(&m_Info->BitsPerSample, BitsPerSample);
    MiniMixerStore32(&m_Info->FormatValid, 1);
}

void CMiniMixerCable::RenderWrite(_In_reads_bytes_(ByteCount) const BYTE * Data, _In_ ULONG ByteCount)
{
    if (Data == NULL || ByteCount == 0 || m_Info == NULL || m_Data == NULL || m_Capacity == 0)
    {
        return;
    }

    if (MiniMixerLoad32(&m_Info->Enabled) == 0)
    {
        return;
    }

    LONGLONG write = MiniMixerLoad64(&m_Info->WritePos);
    LONGLONG read  = MiniMixerLoad64(&m_Info->ReadPos);

    if (write < read)
    {
        // The consumer reset the ring; start from its new position.
        write = read;
    }

    if (write - read > (LONGLONG)m_Capacity)
    {
        read = write - (LONGLONG)m_Capacity;
        MiniMixerStore64(&m_Info->ReadPos, read);
    }

    ULONG offset = (ULONG)(write % m_Capacity);
    ULONG remaining = ByteCount;
    const BYTE * src = Data;

    while (remaining > 0)
    {
        ULONG run = m_Capacity - offset;
        if (run > remaining)
        {
            run = remaining;
        }

        RtlCopyMemory(m_Data + offset, src, run);

        offset = (offset + run) % m_Capacity;
        src += run;
        remaining -= run;
    }

    // Publish only after the payload is in place.
    MiniMixerStore64(&m_Info->WritePos, write + ByteCount);
}

void CMiniMixerCable::CaptureRead(_Out_writes_bytes_(ByteCount) BYTE * Data, _In_ ULONG ByteCount)
{
    ULONG produced = 0;

    if (Data == NULL || ByteCount == 0)
    {
        return;
    }

    if (m_Info != NULL && m_Data != NULL && m_Capacity != 0)
    {
        LONGLONG write = MiniMixerLoad64(&m_Info->WritePos);
        LONGLONG read  = MiniMixerLoad64(&m_Info->ReadPos);

        if (read > write)
        {
            read = write;
        }

        LONGLONG available = write - read;

        if (available > 0)
        {
            ULONG toCopy = (available >= (LONGLONG)ByteCount) ? ByteCount : (ULONG)available;
            ULONG offset = (ULONG)(read % m_Capacity);
            ULONG remaining = toCopy;
            BYTE * dst = Data;

            while (remaining > 0)
            {
                ULONG run = m_Capacity - offset;
                if (run > remaining)
                {
                    run = remaining;
                }

                RtlCopyMemory(dst, m_Data + offset, run);

                offset = (offset + run) % m_Capacity;
                dst += run;
                remaining -= run;
            }

            read += toCopy;
            produced = toCopy;

            // Bound the steady-state latency to half a buffer.
            if (write - read > (LONGLONG)(m_Capacity / 2))
            {
                read = write - (LONGLONG)(m_Capacity / 2);
            }

            MiniMixerStore64(&m_Info->ReadPos, read);
        }
    }

    if (produced < ByteCount)
    {
        RtlZeroMemory(Data + produced, ByteCount - produced);
    }
}

#pragma code_seg("PAGE")

//---------------------------------------------------------------------------
// CAdapterCommon
//---------------------------------------------------------------------------

CAdapterCommon::CAdapterCommon()
{
    PAGED_CODE();

    m_RefCount       = 1;
    m_DeviceObject   = NULL;
    m_PowerState.DeviceState = PowerDeviceD0;
    m_SharedSection  = NULL;
    m_SharedView     = NULL;
    m_SharedMdl      = NULL;
    m_SharedHeader   = NULL;

    for (ULONG i = 0; i < MMWDM_CABLE_COUNT; i++)
    {
        m_Cables[i] = NULL;
    }
}

CAdapterCommon::~CAdapterCommon()
{
    PAGED_CODE();

    for (ULONG i = 0; i < MMWDM_CABLE_COUNT; i++)
    {
        if (m_Cables[i] != NULL)
        {
            delete m_Cables[i];
            m_Cables[i] = NULL;
        }
    }

    ReleaseSharedMemory();
}

NTSTATUS CAdapterCommon::Init(_In_ PDEVICE_OBJECT DeviceObject)
{
    PAGED_CODE();

    ASSERT(DeviceObject);
    m_DeviceObject = DeviceObject;

    NTSTATUS status = InitSharedMemory();
    if (!NT_SUCCESS(status))
    {
        return status;
    }

    for (ULONG i = 0; i < MMWDM_CABLE_COUNT; i++)
    {
        if (m_Cables[i] == NULL)
        {
            MMWDM_SHARED_CABLE * info = &m_SharedHeader->Cable[i];
            BYTE * data = reinterpret_cast<BYTE *>(m_SharedHeader) + info->DataOffset;

            m_Cables[i] = new (NonPagedPoolNx, MMWDM_POOLTAG) CMiniMixerCable();
            if (m_Cables[i] == NULL)
            {
                return STATUS_INSUFFICIENT_RESOURCES;
            }

            status = m_Cables[i]->Init(info, data, info->Capacity);
            if (!NT_SUCCESS(status))
            {
                delete m_Cables[i];
                m_Cables[i] = NULL;
                return status;
            }
        }
    }

    return STATUS_SUCCESS;
}

STDMETHODIMP_(NTSTATUS)
CAdapterCommon::QueryInterface
(
    REFIID  Interface,
    _Outptr_ PVOID * Object
)
{
    PAGED_CODE();

    ASSERT(Object);

    if (IsEqualGUIDAligned(Interface, IID_IUnknown))
    {
        *Object = PVOID(PUNKNOWN(PADAPTERPOWERMANAGEMENT(this)));
    }
    else if (IsEqualGUIDAligned(Interface, IID_IAdapterPowerManagement))
    {
        *Object = PVOID(PADAPTERPOWERMANAGEMENT(this));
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

STDMETHODIMP_(ULONG) CAdapterCommon::AddRef()
{
    return (ULONG)InterlockedIncrement(&m_RefCount);
}

STDMETHODIMP_(ULONG) CAdapterCommon::Release()
{
    LONG result = InterlockedDecrement(&m_RefCount);
    if (result == 0)
    {
        delete this;
    }
    return (ULONG)result;
}

#pragma code_seg()

STDMETHODIMP_(void)
CAdapterCommon::PowerChangeState
(
    _In_ POWER_STATE NewState
)
{
    m_PowerState = NewState;
}

STDMETHODIMP_(NTSTATUS)
CAdapterCommon::QueryPowerChangeState
(
    _In_ POWER_STATE NewStateQuery
)
{
    UNREFERENCED_PARAMETER(NewStateQuery);
    return STATUS_SUCCESS;
}

STDMETHODIMP_(NTSTATUS)
CAdapterCommon::QueryDeviceCapabilities
(
    _Inout_updates_bytes_(sizeof(DEVICE_CAPABILITIES)) PDEVICE_CAPABILITIES PowerDeviceCaps
)
{
    UNREFERENCED_PARAMETER(PowerDeviceCaps);
    return STATUS_SUCCESS;
}
