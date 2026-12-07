/*++

MiniMixer virtual audio bridge - shared memory contract.

The driver owns one named section created in the global object directory:

    kernel  : \BaseNamedObjects\MiniMixerWdmShared
    user    : Global\MiniMixerWdmShared

The section is a plain header followed by two ring buffers ("cables"):

    cable 0 (speaker) : producer = driver render stream,   consumer = mixer app
    cable 1 (mic)     : producer = mixer app,              consumer = driver capture stream

Both directions use the same position convention: WritePos counts the total
bytes ever produced, ReadPos the total bytes ever consumed.  A producer must
write the payload first and only then publish the new WritePos.

The structure is shared verbatim with the Minixer application, so it must stay
free of kernel-only types.

--*/

#pragma once

#define MMWDM_SHM_MAGIC        0x44574D4Du   // 'M','M','W','D'
#define MMWDM_SHM_VERSION      1u

#define MMWDM_SHM_NAME         L"\\BaseNamedObjects\\MiniMixerWdmShared"
#define MMWDM_SHM_USER_NAME    L"Global\\MiniMixerWdmShared"

#define MMWDM_SHM_HEADER_SIZE  0x1000u
#define MMWDM_SHM_CABLE_SIZE   0x40000u
#define MMWDM_SHM_TOTAL_SIZE   (MMWDM_SHM_HEADER_SIZE + MMWDM_SHM_CABLE_SIZE * 2u)

#define MMWDM_SHM_CABLE_SPEAKER 0u
#define MMWDM_SHM_CABLE_MIC     1u
#define MMWDM_SHM_CABLE_COUNT   2u

typedef struct _MMWDM_SHARED_CABLE
{
    unsigned int Capacity;          // ring size in bytes
    unsigned int DataOffset;        // byte offset from the start of the section
    volatile long long WritePos;    // total bytes produced
    volatile long long ReadPos;     // total bytes consumed
    volatile unsigned int Enabled;  // render side: stream is running
    volatile unsigned int SampleRate;
    volatile unsigned int Channels;
    volatile unsigned int BitsPerSample;
    volatile unsigned int FormatValid;
    unsigned int Reserved[3];
} MMWDM_SHARED_CABLE;

typedef struct _MMWDM_SHARED_HEADER
{
    volatile unsigned int Magic;
    volatile unsigned int Version;
    volatile unsigned int HeaderSize;
    volatile unsigned int CableCount;
    volatile unsigned int Sequence;    // bumped whenever positions are reset
    unsigned int Reserved;
    MMWDM_SHARED_CABLE Cable[MMWDM_SHM_CABLE_COUNT];
} MMWDM_SHARED_HEADER;
