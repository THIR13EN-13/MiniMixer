/*++

MiniMixer WDM virtual audio driver (clean-room, WDM2VST-style layout).

Pure WDM PortCls driver. No KMDF. No WDF. No APO.

The adapter exposes exactly one wave filter (four pins) and one topology
filter (four pins), the same layout as the WDM2VST reference device.  The
topology filter yields two endpoints:

    EP\0 : "MiniMixer PLAYBACK" (render)
    EP\1 : "MiniMixer REC"      (capture)

Each direction owns one ring buffer ("cable").  The rings live in a named
shared memory section so the mixer application can attach to them directly,
instead of going through a VST plug-in:

    cable 0 (speaker) : whatever is played to the virtual speaker can be read
                        by the mixer application as a track input.
    cable 1 (mic)     : whatever the mixer application writes is recorded from
                        the virtual microphone by any other application.

--*/

#pragma once

#include <ntifs.h>
#include <portcls.h>
#include <stdunk.h>
#include <ks.h>
#include <ksmedia.h>
#include <ntstrsafe.h>
#include "MiniMixerShared.h"

#define MMWDM_POOLTAG       'dWMM'      // 'MMWd'

// Number of miniport objects the adapter exposes to PortCls (one wave filter
// plus one topology filter).
#define MMWDM_MAX_MINIPORTS 2

// Number of virtual cables served by one adapter instance.
#define MMWDM_CABLE_COUNT   MMWDM_SHM_CABLE_COUNT
#define MMWDM_CABLE_SPEAKER MMWDM_SHM_CABLE_SPEAKER
#define MMWDM_CABLE_MIC     MMWDM_SHM_CABLE_MIC

// Performance counter ticks -> 100ns units.
#define MMWDM_PERF_TO_HNS(freq, perf) \
    ((LONGLONG)((10000000I64 * (perf).QuadPart) / (freq)))

/*++
  Loopback ring buffer shared by the render and capture streams of one cable.

  The actual storage lives in the mapped shared section; this object only
  interprets the producer / consumer positions stored in the shared header.
  Every position update goes through an interlocked exchange so both the
  driver side (arbitrary IRQL) and the user mode audio thread observe a
  consistent value.
--*/
class CMiniMixerCable
{
public:
    CMiniMixerCable();
    ~CMiniMixerCable();

    NTSTATUS Init
    (
        _Inout_ MMWDM_SHARED_CABLE * Info,
        _In_ BYTE *                  Data,
        _In_ ULONG                   Capacity
    );

    // Called by the render stream when it enters / leaves KSSTATE_RUN.
    void RenderStart();
    void RenderStop();

    // Called by the capture stream when it enters KSSTATE_RUN: drop whatever
    // the application queued before the recorder actually started.
    void CaptureStart();

    // Publish the format that the owning stream has negotiated.
    void SetStreamFormat(_In_ ULONG SampleRate, _In_ ULONG Channels, _In_ ULONG BitsPerSample);

    // Append bytes that the render stream has just played.
    void RenderWrite(_In_reads_bytes_(ByteCount) const BYTE * Data, _In_ ULONG ByteCount);

    // Fetch bytes for the capture stream; zero-fills on underrun.
    void CaptureRead(_Out_writes_bytes_(ByteCount) BYTE * Data, _In_ ULONG ByteCount);

private:
    MMWDM_SHARED_CABLE *    m_Info;
    BYTE *                  m_Data;
    ULONG                   m_Capacity;
};

/*++
  Adapter common object.  Owns the physical device object and implements the
  power management interface that PortCls requires.  Also creates and maps the
  named shared section that backs the two virtual cables.
--*/
class CAdapterCommon : public IAdapterPowerManagement
{
public:
    CAdapterCommon();
    ~CAdapterCommon();

    NTSTATUS Init(_In_ PDEVICE_OBJECT DeviceObject);

    // IUnknown
    STDMETHODIMP_(NTSTATUS) QueryInterface(REFIID Interface, _Outptr_ PVOID * Object);
    STDMETHODIMP_(ULONG) AddRef();
    STDMETHODIMP_(ULONG) Release();

    // IAdapterPowerManagement
    STDMETHODIMP_(void) PowerChangeState(_In_ POWER_STATE NewState);
    STDMETHODIMP_(NTSTATUS) QueryPowerChangeState(_In_ POWER_STATE NewStateQuery);
    STDMETHODIMP_(NTSTATUS) QueryDeviceCapabilities(
        _Inout_updates_bytes_(sizeof(DEVICE_CAPABILITIES)) PDEVICE_CAPABILITIES PowerDeviceCaps);

    PDEVICE_OBJECT GetDeviceObject() const { return m_DeviceObject; }

    MMWDM_SHARED_HEADER * GetSharedHeader() const { return m_SharedHeader; }

    // Loopback cable shared by the render and capture side of one virtual line.
    CMiniMixerCable * GetCable(_In_ ULONG Index) const
    {
        return (Index < MMWDM_CABLE_COUNT) ? m_Cables[Index] : NULL;
    }

private:
    NTSTATUS InitSharedMemory();
    void ReleaseSharedMemory();

    LONG            m_RefCount;
    PDEVICE_OBJECT  m_DeviceObject;
    POWER_STATE     m_PowerState;
    CMiniMixerCable * m_Cables[MMWDM_CABLE_COUNT];

    HANDLE          m_SharedSection;
    PVOID           m_SharedView;
    PMDL            m_SharedMdl;
    MMWDM_SHARED_HEADER * m_SharedHeader;
};
