// vst2_abi.h — minimal clean-room VST2 ABI declarations.
//
// WHAT THIS IS, AND WHY IT IS NOT A PROBLEM.
// This header declares only the binary interface a host must speak to CALL a
// VST2 plugin: the AEffect struct layout, the function-pointer signatures and
// the handful of opcode numbers used below. It is written from the published,
// widely-reimplemented description of that interface (the same information
// carried by vestige.h in LMMS and by every open-source VST2 host), not copied
// from Steinberg's SDK, and it contains no Steinberg code.
//
// It describes how to TALK to a plugin. It says nothing about what is inside
// one. Nothing here reads, decodes or depends on the contents of any plugin
// binary, and the measurement rig this header serves is strictly black-box:
// MIDI and parameters in, audio out. See tools/sweep/README.md.
#pragma once

#include <stdint.h>

/* VST2 on Windows uses the cdecl convention for both directions. */
#ifndef VSTCALLBACK
#  ifdef _WIN32
#    define VSTCALLBACK __cdecl
#  else
#    define VSTCALLBACK
#  endif
#endif

#define VST_MAGIC 0x56737450  /* 'VstP' */

typedef struct AEffect AEffect;

typedef intptr_t (VSTCALLBACK *AudioMasterCallback)(AEffect*, int32_t opcode, int32_t index,
                                        intptr_t value, void* ptr, float opt);
typedef intptr_t (VSTCALLBACK *DispatcherProc)(AEffect*, int32_t opcode, int32_t index,
                                   intptr_t value, void* ptr, float opt);
typedef void  (VSTCALLBACK *ProcessProc)(AEffect*, float** inputs, float** outputs, int32_t frames);
typedef void  (VSTCALLBACK *ProcessDoubleProc)(AEffect*, double** inputs, double** outputs, int32_t frames);
typedef void  (VSTCALLBACK *SetParameterProc)(AEffect*, int32_t index, float value);
typedef float (VSTCALLBACK *GetParameterProc)(AEffect*, int32_t index);

struct AEffect {
    int32_t           magic;
    DispatcherProc    dispatcher;
    ProcessProc       process;            /* deprecated, accumulating */
    SetParameterProc  setParameter;
    GetParameterProc  getParameter;
    int32_t           numPrograms;
    int32_t           numParams;
    int32_t           numInputs;
    int32_t           numOutputs;
    int32_t           flags;
    intptr_t          resvd1;
    intptr_t          resvd2;
    int32_t           initialDelay;
    int32_t           realQualities;      /* deprecated */
    int32_t           offQualities;       /* deprecated */
    float             ioRatio;            /* deprecated */
    void*             object;
    void*             user;
    int32_t           uniqueID;
    int32_t           version;
    ProcessProc       processReplacing;
    ProcessDoubleProc processDoubleReplacing;
    char              future[56];
};

/* effFlags */
#define effFlagsHasEditor        (1 << 0)
#define effFlagsCanReplacing     (1 << 4)
#define effFlagsIsSynth          (1 << 8)

/* host -> plugin opcodes (only those used here) */
#define effOpen                  0
#define effClose                 1
#define effSetProgram            2
#define effGetProgram            3
#define effGetProgramName        5
#define effGetParamLabel         6
#define effGetParamDisplay       7
#define effGetParamName          8
#define effSetSampleRate        10
#define effSetBlockSize         11
#define effMainsChanged         12
#define effGetChunk             23
#define effSetChunk             24
#define effProcessEvents        25
#define effGetProgramNameIndexed 29
#define effGetEffectName        45
#define effGetVendorString      47
#define effGetProductString     48
#define effGetVendorVersion     49
#define effCanDo                51
#define effGetVstVersion        58

/* plugin -> host opcodes (only those answered here) */
#define audioMasterAutomate                  0
#define audioMasterVersion                   1
#define audioMasterCurrentId                 2
#define audioMasterIdle                      3
#define audioMasterGetTime                   7
#define audioMasterProcessEvents             8
#define audioMasterIOChanged                13
#define audioMasterSizeWindow                15
#define audioMasterGetSampleRate            16
#define audioMasterGetBlockSize             17
#define audioMasterGetInputLatency          18
#define audioMasterGetOutputLatency         19
#define audioMasterGetCurrentProcessLevel   23
#define audioMasterGetAutomationState       24
#define audioMasterGetVendorString          32
#define audioMasterGetProductString         33
#define audioMasterGetVendorVersion         34
#define audioMasterCanDo                    37
#define audioMasterGetLanguage              38
#define audioMasterGetDirectory             41
#define audioMasterUpdateDisplay            42
#define audioMasterBeginEdit                43
#define audioMasterEndEdit                  44
#define audioMasterOpenFileSelector         45
#define audioMasterCloseFileSelector        46

/* events */
#define kVstMidiType 1

typedef struct {
    int32_t  type;
    int32_t  byteSize;
    int32_t  deltaFrames;
    int32_t  flags;
    char     data[16];
} VstEvent;

typedef struct {
    int32_t type;            /* kVstMidiType */
    int32_t byteSize;        /* sizeof(VstMidiEvent) */
    int32_t deltaFrames;
    int32_t flags;
    int32_t noteLength;
    int32_t noteOffset;
    char    midiData[4];
    char    detune;
    char    noteOffVelocity;
    char    reserved1;
    char    reserved2;
} VstMidiEvent;

typedef struct {
    int32_t   numEvents;
    intptr_t  reserved;
    VstEvent* events[2];     /* variable length in the real ABI */
} VstEvents;

/* VstTimeInfo — the plugin asks for this; we return a static, valid one. */
#define kVstTransportPlaying (1 << 1)
#define kVstPpqPosValid      (1 << 9)
#define kVstTempoValid       (1 << 10)

typedef struct {
    double samplePos;
    double sampleRate;
    double nanoSeconds;
    double ppqPos;
    double tempo;
    double barStartPos;
    double cycleStartPos;
    double cycleEndPos;
    int32_t timeSigNumerator;
    int32_t timeSigDenominator;
    int32_t smpteOffset;
    int32_t smpteFrameRate;
    int32_t samplesToNextClock;
    int32_t flags;
} VstTimeInfo;
