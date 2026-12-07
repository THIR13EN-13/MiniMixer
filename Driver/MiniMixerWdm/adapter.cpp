// This is the one translation unit that materialises the interface / port
// GUIDs used by the driver.
#define INITGUID

#include "common.h"
#include "minwave.h"
#include "mintopo.h"

//---------------------------------------------------------------------------
// Forward declarations
//---------------------------------------------------------------------------

extern "C" DRIVER_INITIALIZE DriverEntry;
extern "C" DRIVER_UNLOAD DriverUnload;
DRIVER_ADD_DEVICE AddDevice;
NTSTATUS StartDevice(_In_ PDEVICE_OBJECT DeviceObject,
                     _In_ PIRP Irp,
                     _In_ PRESOURCELIST ResourceList);

typedef void (*fnPcDriverUnload)(PDRIVER_OBJECT);
static fnPcDriverUnload g_PCDriverUnloadRoutine = NULL;

//---------------------------------------------------------------------------
// DriverEntry
//---------------------------------------------------------------------------

#pragma code_seg("INIT")

extern "C"
NTSTATUS
DriverEntry
(
    _In_ PDRIVER_OBJECT   DriverObject,
    _In_ PUNICODE_STRING  RegistryPath
)
{
    NTSTATUS status;

    // Install our unload routine first; PcInitializeAdapterDriver replaces it.
    DriverObject->DriverUnload = DriverUnload;

    status = PcInitializeAdapterDriver(DriverObject, RegistryPath, AddDevice);
    if (!NT_SUCCESS(status))
    {
        return status;
    }

    // Chain to PortCls' unload routine.
    g_PCDriverUnloadRoutine   = DriverObject->DriverUnload;
    DriverObject->DriverUnload = DriverUnload;

    return STATUS_SUCCESS;
}

#pragma code_seg("PAGE")

#pragma warning(disable : 28152)   // DO_DEVICE_INITIALIZING is cleared by PcAddAdapterDevice

NTSTATUS
AddDevice
(
    _In_ PDRIVER_OBJECT  DriverObject,
    _In_ PDEVICE_OBJECT  PhysicalDeviceObject
)
{
    PAGED_CODE();

    return PcAddAdapterDevice(DriverObject,
                              PhysicalDeviceObject,
                              PCPFNSTARTDEVICE(StartDevice),
                              MMWDM_MAX_MINIPORTS,
                              0);
}

extern "C"
void
DriverUnload
(
    _In_ PDRIVER_OBJECT DriverObject
)
{
    PAGED_CODE();

    if (g_PCDriverUnloadRoutine != NULL)
    {
        g_PCDriverUnloadRoutine(DriverObject);
    }
}

//---------------------------------------------------------------------------
// StartDevice
//---------------------------------------------------------------------------

#pragma code_seg("PAGE")

// One wave filter plus one topology filter, exactly like the WDM2VST device.
// The topology filter exposes EP\0 (speaker) and EP\1 (multitrack recorder);
// audio is bridged to the mixer through the shared memory cable instead of a
// second set of endpoints.
static WCHAR g_WaveSubdeviceName[] = L"Wave1";
static WCHAR g_TopoSubdeviceName[] = L"Topology1";

NTSTATUS
StartDevice
(
    _In_ PDEVICE_OBJECT  DeviceObject,
    _In_ PIRP            Irp,
    _In_ PRESOURCELIST   ResourceList
)
{
    PAGED_CODE();

    NTSTATUS            status        = STATUS_SUCCESS;
    CAdapterCommon *    adapterCommon = NULL;
    CMiniportWaveRT *   waveMiniport  = NULL;
    CMiniportTopology * topoMiniport  = NULL;
    PPORT               wavePort      = NULL;
    PPORT               topoPort      = NULL;
    PUNKNOWN            waveUnknown   = NULL;
    PUNKNOWN            topoUnknown   = NULL;

    adapterCommon = new (NonPagedPoolNx, MMWDM_POOLTAG) CAdapterCommon();
    if (adapterCommon == NULL)
    {
        status = STATUS_INSUFFICIENT_RESOURCES;
        goto Exit;
    }

    status = adapterCommon->Init(DeviceObject);
    if (!NT_SUCCESS(status))
    {
        goto Exit;
    }

    //-----------------------------------------------------------------------
    // Wave filter
    //-----------------------------------------------------------------------
    waveMiniport = new (NonPagedPoolNx, MMWDM_POOLTAG) CMiniportWaveRT(adapterCommon);
    if (waveMiniport == NULL)
    {
        status = STATUS_INSUFFICIENT_RESOURCES;
        goto Exit;
    }

    status = PcNewPort(&wavePort, CLSID_PortWaveRT);
    if (!NT_SUCCESS(status))
    {
        goto Exit;
    }

#pragma warning(push)
#pragma warning(disable : 6387)
    status = wavePort->Init(DeviceObject,
                            Irp,
                            PUNKNOWN(waveMiniport),
                            PUNKNOWN(adapterCommon),
                            ResourceList);
#pragma warning(pop)
    if (!NT_SUCCESS(status))
    {
        goto Exit;
    }

    status = PcRegisterSubdevice(DeviceObject, g_WaveSubdeviceName, wavePort);
    if (!NT_SUCCESS(status))
    {
        goto Exit;
    }

    status = wavePort->QueryInterface(IID_IUnknown,
                                      reinterpret_cast<PVOID *>(&waveUnknown));
    if (!NT_SUCCESS(status))
    {
        goto Exit;
    }

    //-----------------------------------------------------------------------
    // Topology filter
    //-----------------------------------------------------------------------
    topoMiniport = new (NonPagedPoolNx, MMWDM_POOLTAG) CMiniportTopology(adapterCommon);
    if (topoMiniport == NULL)
    {
        status = STATUS_INSUFFICIENT_RESOURCES;
        goto Exit;
    }

    status = PcNewPort(&topoPort, CLSID_PortTopology);
    if (!NT_SUCCESS(status))
    {
        goto Exit;
    }

#pragma warning(push)
#pragma warning(disable : 6387)
    status = topoPort->Init(DeviceObject,
                            Irp,
                            PUNKNOWN(topoMiniport),
                            PUNKNOWN(adapterCommon),
                            ResourceList);
#pragma warning(pop)
    if (!NT_SUCCESS(status))
    {
        goto Exit;
    }

    status = PcRegisterSubdevice(DeviceObject, g_TopoSubdeviceName, topoPort);
    if (!NT_SUCCESS(status))
    {
        goto Exit;
    }

    status = topoPort->QueryInterface(IID_IUnknown,
                                      reinterpret_cast<PVOID *>(&topoUnknown));
    if (!NT_SUCCESS(status))
    {
        goto Exit;
    }

    //-----------------------------------------------------------------------
    // Power management
    //-----------------------------------------------------------------------
    status = PcRegisterAdapterPowerManagement(PUNKNOWN(adapterCommon), PVOID(DeviceObject));
    if (!NT_SUCCESS(status))
    {
        goto Exit;
    }

    //-----------------------------------------------------------------------
    // Physical connections between the wave filter and the topology filter.
    //-----------------------------------------------------------------------
    status = PcRegisterPhysicalConnection(DeviceObject,
                                          waveUnknown, KSPIN_WAVE_RENDER_BRIDGE,
                                          topoUnknown, KSPIN_TOPO_RENDER_BRIDGE);
    if (!NT_SUCCESS(status))
    {
        goto Exit;
    }

    status = PcRegisterPhysicalConnection(DeviceObject,
                                          topoUnknown, KSPIN_TOPO_CAPTURE_BRIDGE,
                                          waveUnknown, KSPIN_WAVE_CAPTURE_BRIDGE);
    if (!NT_SUCCESS(status))
    {
        goto Exit;
    }

Exit:
    if (topoUnknown != NULL)
    {
        topoUnknown->Release();
        topoUnknown = NULL;
    }
    if (waveUnknown != NULL)
    {
        waveUnknown->Release();
        waveUnknown = NULL;
    }
    if (topoPort != NULL)
    {
        topoPort->Release();
        topoPort = NULL;
    }
    if (wavePort != NULL)
    {
        wavePort->Release();
        wavePort = NULL;
    }
    if (topoMiniport != NULL)
    {
        topoMiniport->Release();
        topoMiniport = NULL;
    }
    if (waveMiniport != NULL)
    {
        waveMiniport->Release();
        waveMiniport = NULL;
    }

    if (adapterCommon != NULL)
    {
        adapterCommon->Release();
        adapterCommon = NULL;
    }

    return status;
}
