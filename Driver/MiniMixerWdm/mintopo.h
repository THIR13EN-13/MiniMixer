#pragma once

#include "miniporttables.h"

/*++
  Topology miniport.  One instance exposes both endpoints of the virtual
  device, exactly like the WDM2VST reference device:
    EP\0 : speaker  (render bridge IN  -> volume -> speaker endpoint OUT)
    EP\1 : recorder (recorder endpoint IN -> volume -> capture bridge OUT)
--*/
class CMiniportTopology : public IMiniportTopology
{
public:
    CMiniportTopology(_In_ CAdapterCommon * AdapterCommon);
    ~CMiniportTopology();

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

    // IMiniportTopology
    STDMETHODIMP_(NTSTATUS) Init(
        _In_ PUNKNOWN UnknownAdapter,
        _In_ PRESOURCELIST ResourceList,
        _In_ PPORTTOPOLOGY Port);

private:
    LONG                m_RefCount;
    CAdapterCommon *    m_AdapterCommon;
    PPORTTOPOLOGY       m_Port;
};
