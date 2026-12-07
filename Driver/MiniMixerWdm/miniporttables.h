/*++

Pin indices and small format helpers shared by the wave and topology
miniports.

The adapter exposes exactly one wave filter and one topology filter (the
WDM2VST layout).  Both the render and the capture direction live in the same
pair of filters; the topology filter therefore exposes two endpoints
(EP\0 = speaker, EP\1 = multitrack recorder).

--*/

#pragma once

#include "common.h"

// ---------------------------------------------------------------------------
// Wave filter (4 pins, both directions in one filter).
//   pin0 = render data  (IN, sink)      pin1 = render bridge  (OUT)
//   pin2 = capture data (OUT, sink)     pin3 = capture bridge (IN)
// ---------------------------------------------------------------------------
#define KSPIN_WAVE_RENDER_DATA      0
#define KSPIN_WAVE_RENDER_BRIDGE    1
#define KSPIN_WAVE_CAPTURE_DATA     2
#define KSPIN_WAVE_CAPTURE_BRIDGE   3

// ---------------------------------------------------------------------------
// Topology filter (4 pins, two endpoints).
//   pin0 = render bridge  (IN)          pin1 = speaker endpoint  (OUT)
//   pin2 = capture bridge (OUT)         pin3 = recorder endpoint (IN)
// ---------------------------------------------------------------------------
#define KSPIN_TOPO_RENDER_BRIDGE    0
#define KSPIN_TOPO_SPEAKER          1
#define KSPIN_TOPO_CAPTURE_BRIDGE   2
#define KSPIN_TOPO_RECORDER         3

// Supported stream parameters (identical to the reference device).
#define MMWDM_MAX_CHANNELS          2
#define MMWDM_MIN_SAMPLE_RATE       44100
#define MMWDM_MAX_SAMPLE_RATE       192000
#define MMWDM_MAX_PIN_INSTANCES     1

// [16, 24, 32] bits per sample, ordered best-first.
static const ULONG g_MMWDMSupportedBits[] = { 32, 24, 16 };

inline PWAVEFORMATEX
MMWDMGetWaveFormatEx
(
    _In_ PKSDATAFORMAT DataFormat
)
{
    if (DataFormat->Specifier != KSDATAFORMAT_SPECIFIER_WAVEFORMATEX)
    {
        return NULL;
    }
    return reinterpret_cast<PWAVEFORMATEX>(reinterpret_cast<PBYTE>(DataFormat) + sizeof(KSDATAFORMAT));
}

inline BOOLEAN
MMWDMIsPcmFormat
(
    _In_ PKSDATAFORMAT DataFormat
)
{
    PWAVEFORMATEX wf = MMWDMGetWaveFormatEx(DataFormat);
    if (wf == NULL)
    {
        return FALSE;
    }

    if (wf->wFormatTag == WAVE_FORMAT_PCM)
    {
        return TRUE;
    }

    if (wf->wFormatTag == WAVE_FORMAT_EXTENSIBLE)
    {
        if (wf->cbSize < (sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX)))
        {
            return FALSE;
        }
        PWAVEFORMATEXTENSIBLE wfe = reinterpret_cast<PWAVEFORMATEXTENSIBLE>(wf);
        return (BOOLEAN)IsEqualGUID(wfe->SubFormat, KSDATAFORMAT_SUBTYPE_PCM);
    }

    return FALSE;
}

inline BOOLEAN
MMWDMIsFormatValid
(
    _In_ PKSDATAFORMAT DataFormat
)
{
    if (DataFormat->FormatSize < sizeof(KSDATAFORMAT_WAVEFORMATEX))
    {
        return FALSE;
    }
    if (!IsEqualGUIDAligned(DataFormat->MajorFormat, KSDATAFORMAT_TYPE_AUDIO))
    {
        return FALSE;
    }
    if (!MMWDMIsPcmFormat(DataFormat))
    {
        return FALSE;
    }

    PWAVEFORMATEX wf = MMWDMGetWaveFormatEx(DataFormat);
    if (wf == NULL)
    {
        return FALSE;
    }
    if (wf->nChannels == 0 || wf->nChannels > MMWDM_MAX_CHANNELS)
    {
        return FALSE;
    }
    if (wf->nSamplesPerSec < MMWDM_MIN_SAMPLE_RATE ||
        wf->nSamplesPerSec > MMWDM_MAX_SAMPLE_RATE)
    {
        return FALSE;
    }
    if (wf->wBitsPerSample != 16 &&
        wf->wBitsPerSample != 24 &&
        wf->wBitsPerSample != 32)
    {
        return FALSE;
    }
    if (wf->nBlockAlign == 0 || wf->nAvgBytesPerSec == 0)
    {
        return FALSE;
    }
    return TRUE;
}

inline BOOLEAN
MMWDMIsPcmDataRange
(
    _In_ PKSDATARANGE DataRange
)
{
    if (DataRange->FormatSize < sizeof(KSDATARANGE_AUDIO))
    {
        return FALSE;
    }
    return (BOOLEAN)(IsEqualGUIDAligned(DataRange->MajorFormat, KSDATAFORMAT_TYPE_AUDIO) &&
                     IsEqualGUIDAligned(DataRange->SubFormat, KSDATAFORMAT_SUBTYPE_PCM) &&
                     IsEqualGUIDAligned(DataRange->Specifier, KSDATAFORMAT_SPECIFIER_WAVEFORMATEX));
}
