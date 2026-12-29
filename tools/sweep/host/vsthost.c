// vsthost.c — a headless 32-bit Windows VST2 host, built to measure a plugin's
// filter response and nothing else.
//
// Black-box by construction: it sends MIDI and parameter changes in and writes
// the audio that comes out to a WAV file. It never reads the plugin's own bytes.
//
// Build (from macOS/Linux):  make -C tools/sweep/host
// Run:                       wine vsthost.exe --plugin ProteusVX.dll --probe
//
// Two modes:
//   --probe    print the plugin's identity, parameters and programs, then exit.
//   (default)  render one note and write a WAV.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <objbase.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "vst2_abi.h"

typedef AEffect* (VSTCALLBACK *VstEntryProc)(AudioMasterCallback);

static double g_sampleRate = 48000.0;
static int32_t g_blockSize = 512;
static char    g_pluginDir[MAX_PATH] = {0};
static VstTimeInfo g_timeInfo;

/* ---------------------------------------------------------------- host cb */
static intptr_t VSTCALLBACK hostCallback(AEffect* fx, int32_t opcode, int32_t index,
                                         intptr_t value, void* ptr, float opt)
{
    (void)fx; (void)index; (void)value; (void)opt;
    switch (opcode) {
    case audioMasterVersion:               return 2400;
    case audioMasterCurrentId:             return 0;
    case audioMasterGetSampleRate:         return (intptr_t)g_sampleRate;
    case audioMasterGetBlockSize:          return g_blockSize;
    case audioMasterGetInputLatency:       return 0;
    case audioMasterGetOutputLatency:      return 0;
    /* 2 == kVstProcessLevelOffline: tell the plugin this is an offline render,
       which is exactly what it is, and keeps it from assuming a live clock. */
    case audioMasterGetCurrentProcessLevel: return 2;
    case audioMasterGetAutomationState:    return 0;
    case audioMasterGetLanguage:           return 1;   /* English */
    case audioMasterGetVendorString:
        if (ptr) strcpy((char*)ptr, "proteus-emu");
        return 1;
    case audioMasterGetProductString:
        if (ptr) strcpy((char*)ptr, "sweep-host");
        return 1;
    case audioMasterGetVendorVersion:      return 1;
    case audioMasterGetDirectory:          return (intptr_t)g_pluginDir;
    case audioMasterGetTime: {
        memset(&g_timeInfo, 0, sizeof(g_timeInfo));
        g_timeInfo.sampleRate         = g_sampleRate;
        g_timeInfo.tempo              = 120.0;
        g_timeInfo.timeSigNumerator   = 4;
        g_timeInfo.timeSigDenominator = 4;
        g_timeInfo.flags              = kVstTempoValid | kVstPpqPosValid;
        return (intptr_t)&g_timeInfo;
    }
    case audioMasterCanDo: {
        const char* s = (const char*)ptr;
        if (!s) return 0;
        if (!strcmp(s, "sendVstEvents")      || !strcmp(s, "sendVstMidiEvent") ||
            !strcmp(s, "sendVstTimeInfo")    || !strcmp(s, "sizeWindow")       ||
            !strcmp(s, "startStopProcess")   || !strcmp(s, "acceptIOChanges")  ||
            !strcmp(s, "supplyIdle")         || !strcmp(s, "offline"))
            return 1;
        return 0;
    }
    /* Answer, but do nothing. A headless render has no window and no UI. */
    case audioMasterIdle:
    case audioMasterUpdateDisplay:
    case audioMasterAutomate:
    case audioMasterBeginEdit:
    case audioMasterEndEdit:
    case audioMasterIOChanged:
    case audioMasterSizeWindow:
    case audioMasterProcessEvents:
        return 1;
    case audioMasterOpenFileSelector:
    case audioMasterCloseFileSelector:
        return 0;
    default:
        return 0;
    }
}

/* ------------------------------------------------------------------- wav */
static void put32(FILE* f, uint32_t v) { fwrite(&v, 4, 1, f); }
static void put16(FILE* f, uint16_t v) { fwrite(&v, 2, 1, f); }

/* 32-bit IEEE float WAV: no quantisation between the plugin and the fitter. */
static int writeWavF32(const char* path, const float* interleaved,
                       int frames, int channels, double sr)
{
    FILE* f = fopen(path, "wb");
    if (!f) return 0;
    const uint32_t dataBytes = (uint32_t)frames * channels * 4u;
    fwrite("RIFF", 1, 4, f); put32(f, 36 + dataBytes); fwrite("WAVE", 1, 4, f);
    fwrite("fmt ", 1, 4, f); put32(f, 16);
    put16(f, 3);                                  /* WAVE_FORMAT_IEEE_FLOAT */
    put16(f, (uint16_t)channels);
    put32(f, (uint32_t)sr);
    put32(f, (uint32_t)(sr * channels * 4));
    put16(f, (uint16_t)(channels * 4));
    put16(f, 32);
    fwrite("data", 1, 4, f); put32(f, dataBytes);
    fwrite(interleaved, 1, dataBytes, f);
    fclose(f);
    return 1;
}

/* ------------------------------------------------------------------ misc */
static void dispatchStr(AEffect* fx, int32_t op, int32_t idx, char* buf, size_t n)
{
    memset(buf, 0, n);
    fx->dispatcher(fx, op, idx, 0, buf, 0.0f);
    buf[n - 1] = 0;
}

#define MAX_CC 64
#define MAX_PV 64

int main(int argc, char** argv)
{
    const char* pluginPath = NULL;
    const char* outPath    = "out.wav";
    const char* dumpChunk  = NULL;   /* write the plugin's state chunk here */
    const char* loadChunk  = NULL;   /* restore a state chunk before rendering */
    int   probe    = 0;
    int   program  = -1;
    int   note     = 60, velocity = 100;
    int   noteMs   = 2000, tailMs = 500, preMs = 200;
    int   ccN = 0, pvN = 0;
    int   ccNum[MAX_CC], ccVal[MAX_CC], ccChan[MAX_CC];
    int   pvIdx[MAX_PV]; float pvVal[MAX_PV];
    int   chan = 0;

    for (int i = 1; i < argc; ++i) {
        if      (!strcmp(argv[i], "--plugin") && i + 1 < argc) pluginPath = argv[++i];
        else if (!strcmp(argv[i], "--out")    && i + 1 < argc) outPath    = argv[++i];
        else if (!strcmp(argv[i], "--probe"))                 probe      = 1;
        else if (!strcmp(argv[i], "--dump-chunk") && i + 1 < argc) dumpChunk = argv[++i];
        else if (!strcmp(argv[i], "--chunk")      && i + 1 < argc) loadChunk = argv[++i];
        else if (!strcmp(argv[i], "--program")&& i + 1 < argc) program    = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--note")   && i + 1 < argc) note       = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--vel")    && i + 1 < argc) velocity   = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--chan")   && i + 1 < argc) chan       = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--sr")     && i + 1 < argc) g_sampleRate = atof(argv[++i]);
        else if (!strcmp(argv[i], "--block")  && i + 1 < argc) g_blockSize  = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--note-ms")&& i + 1 < argc) noteMs     = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--tail-ms")&& i + 1 < argc) tailMs     = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--pre-ms") && i + 1 < argc) preMs      = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--cc")     && i + 1 < argc) {
            /* --cc num=val  or  --cc chan:num=val */
            const char* s = argv[++i]; int c = chan, n = 0, v = 0;
            if (strchr(s, ':')) sscanf(s, "%d:%d=%d", &c, &n, &v);
            else                sscanf(s, "%d=%d", &n, &v);
            if (ccN < MAX_CC) { ccChan[ccN] = c; ccNum[ccN] = n; ccVal[ccN] = v; ccN++; }
        }
        else if (!strcmp(argv[i], "--param")  && i + 1 < argc) {
            const char* s = argv[++i]; int n = 0; float v = 0;
            sscanf(s, "%d=%f", &n, &v);
            if (pvN < MAX_PV) { pvIdx[pvN] = n; pvVal[pvN] = v; pvN++; }
        }
    }

    if (!pluginPath) {
        fprintf(stderr, "usage: vsthost --plugin <plugin.dll> [--probe] [--out f.wav]\n"
                        "   [--program N] [--note N] [--vel N] [--chan N]\n"
                        "   [--cc [chan:]num=val ...] [--param idx=val ...]\n"
                        "   [--sr Hz] [--block N] [--pre-ms N] [--note-ms N] [--tail-ms N]\n");
        return 2;
    }

    CoInitialize(NULL);

    /* Load from the plugin's own directory so its relative lookups resolve. */
    {
        strncpy(g_pluginDir, pluginPath, MAX_PATH - 1);
        char* slash = strrchr(g_pluginDir, '\\');
        if (!slash) slash = strrchr(g_pluginDir, '/');
        if (slash) *slash = 0; else strcpy(g_pluginDir, ".");
        SetDllDirectoryA(g_pluginDir);
        SetCurrentDirectoryA(g_pluginDir);
    }

    HMODULE mod = LoadLibraryA(pluginPath);
    if (!mod) { fprintf(stderr, "ERROR: LoadLibrary failed (%lu): %s\n",
                        (unsigned long)GetLastError(), pluginPath); return 1; }

    VstEntryProc entry = (VstEntryProc)GetProcAddress(mod, "VSTPluginMain");
    if (!entry) entry = (VstEntryProc)GetProcAddress(mod, "main");
    if (!entry) entry = (VstEntryProc)GetProcAddress(mod, "main_plugin");
    if (!entry) { fprintf(stderr, "ERROR: no VST2 entry point exported\n"); return 1; }

    AEffect* fx = entry(hostCallback);
    if (!fx || fx->magic != VST_MAGIC) {
        fprintf(stderr, "ERROR: entry returned no valid AEffect (magic=%08x)\n",
                fx ? (unsigned)fx->magic : 0u);
        return 1;
    }

    fx->dispatcher(fx, effOpen, 0, 0, NULL, 0.0f);
    fx->dispatcher(fx, effSetSampleRate, 0, 0, NULL, (float)g_sampleRate);
    fx->dispatcher(fx, effSetBlockSize, 0, g_blockSize, NULL, 0.0f);

    /* Restoring a state chunk is exactly what a DAW does when it reopens a
       project: it is the plugin's own host-facing state interface. */
    if (loadChunk) {
        FILE* cf = fopen(loadChunk, "rb");
        if (!cf) { fprintf(stderr, "ERROR: cannot read chunk %s\n", loadChunk); return 1; }
        fseek(cf, 0, SEEK_END); long cn = ftell(cf); fseek(cf, 0, SEEK_SET);
        void* cb = malloc((size_t)cn);
        if (!cb || fread(cb, 1, (size_t)cn, cf) != (size_t)cn) {
            fprintf(stderr, "ERROR: short read on chunk\n"); return 1; }
        fclose(cf);
        intptr_t rc = fx->dispatcher(fx, effSetChunk, 0, (intptr_t)cn, cb, 0.0f);
        printf("setChunk    : %ld bytes -> rc=%ld\n", cn, (long)rc);
        fflush(stdout);
    }

    if (dumpChunk) {
        void* cp = NULL;
        intptr_t n = fx->dispatcher(fx, effGetChunk, 0, 0, &cp, 0.0f);
        if (n > 0 && cp) {
            FILE* cf = fopen(dumpChunk, "wb");
            if (cf) { fwrite(cp, 1, (size_t)n, cf); fclose(cf);
                      printf("dumpChunk   : %ld bytes -> %s\n", (long)n, dumpChunk); }
            else    { fprintf(stderr, "ERROR: cannot write %s\n", dumpChunk); }
        } else {
            printf("dumpChunk   : plugin returned no chunk\n");
        }
        fflush(stdout);
    }

    if (probe) {
        char buf[256];
        printf("magic       : ok\n");
        printf("uniqueID    : %d\n", fx->uniqueID);
        printf("version     : %d\n", fx->version);
        printf("vstVersion  : %ld\n", (long)fx->dispatcher(fx, effGetVstVersion, 0, 0, NULL, 0.0f));
        printf("numInputs   : %d\n", fx->numInputs);
        printf("numOutputs  : %d\n", fx->numOutputs);
        printf("numParams   : %d\n", fx->numParams);
        printf("numPrograms : %d\n", fx->numPrograms);
        printf("isSynth     : %d\n", (fx->flags & effFlagsIsSynth) ? 1 : 0);
        printf("canReplacing: %d\n", (fx->flags & effFlagsCanReplacing) ? 1 : 0);
        printf("hasEditor   : %d\n", (fx->flags & effFlagsHasEditor) ? 1 : 0);
        printf("flagsRaw    : 0x%08x\n", (unsigned)fx->flags);
        printf("progChunks  : %d\n", (fx->flags & (1 << 5)) ? 1 : 0);
        { void* cp = NULL;
          intptr_t n = fx->dispatcher(fx, effGetChunk, 0, 0, &cp, 0.0f);
          printf("chunkBytes  : %ld\n", (long)n); }
        dispatchStr(fx, effGetEffectName,   0, buf, sizeof buf); printf("effectName  : %s\n", buf);
        dispatchStr(fx, effGetVendorString, 0, buf, sizeof buf); printf("vendor      : %s\n", buf);
        dispatchStr(fx, effGetProductString,0, buf, sizeof buf); printf("product     : %s\n", buf);

        printf("--- params ---\n");
        for (int i = 0; i < fx->numParams && i < 512; ++i) {
            char nm[128], lb[128], dp[128];
            dispatchStr(fx, effGetParamName,    i, nm, sizeof nm);
            dispatchStr(fx, effGetParamLabel,   i, lb, sizeof lb);
            dispatchStr(fx, effGetParamDisplay, i, dp, sizeof dp);
            printf("P%-4d %-28s = %-10.6f  %-14s %s\n",
                   i, nm, fx->getParameter(fx, i), dp, lb);
        }
        printf("--- programs ---\n");
        for (int i = 0; i < fx->numPrograms && i < 256; ++i) {
            char nm[128];
            memset(nm, 0, sizeof nm);
            fx->dispatcher(fx, effGetProgramNameIndexed, i, 0, nm, 0.0f);
            nm[sizeof nm - 1] = 0;
            printf("G%-4d %s\n", i, nm);
        }
        fflush(stdout);
        fx->dispatcher(fx, effClose, 0, 0, NULL, 0.0f);
        return 0;
    }

    /* ------------------------------------------------------------ render */
    if (program >= 0) fx->dispatcher(fx, effSetProgram, 0, program, NULL, 0.0f);
    for (int i = 0; i < pvN; ++i) fx->setParameter(fx, pvIdx[i], pvVal[i]);

    fx->dispatcher(fx, effMainsChanged, 0, 1, NULL, 0.0f);  /* resume */

    const int nOut   = fx->numOutputs > 0 ? fx->numOutputs : 2;
    const int preF   = (int)(g_sampleRate * preMs   / 1000.0);
    const int noteF  = (int)(g_sampleRate * noteMs  / 1000.0);
    const int tailF  = (int)(g_sampleRate * tailMs  / 1000.0);
    const int totalF = preF + noteF + tailF;

    float** outBufs = (float**)calloc(nOut, sizeof(float*));
    float** inBufs  = (float**)calloc(fx->numInputs > 0 ? fx->numInputs : 1, sizeof(float*));
    for (int c = 0; c < nOut; ++c) outBufs[c] = (float*)calloc(g_blockSize, sizeof(float));
    for (int c = 0; c < (fx->numInputs > 0 ? fx->numInputs : 1); ++c)
        inBufs[c] = (float*)calloc(g_blockSize, sizeof(float));

    float* acc = (float*)calloc((size_t)totalF * nOut, sizeof(float));
    if (!acc) { fprintf(stderr, "ERROR: out of memory\n"); return 1; }

    /* A VstEvents with room for several events in one block. */
    struct { int32_t numEvents; intptr_t reserved; VstEvent* ev[16]; } evs;
    VstMidiEvent me[16];

    int sent = 0, noteOn = 0, noteOff = 0, pos = 0;
    while (pos < totalF) {
        int frames = g_blockSize;
        if (pos + frames > totalF) frames = totalF - pos;

        /* Controller changes first, before the note, so Q (which the hardware
           latches at note-on) is already in place when the note arrives. */
        evs.numEvents = 0;
        if (!sent) {
            for (int i = 0; i < ccN && evs.numEvents < 16; ++i) {
                int k = evs.numEvents;
                memset(&me[k], 0, sizeof me[k]);
                me[k].type = kVstMidiType; me[k].byteSize = sizeof(VstMidiEvent);
                me[k].deltaFrames = 0;
                me[k].midiData[0] = (char)(0xB0 | (ccChan[i] & 0x0F));
                me[k].midiData[1] = (char)(ccNum[i] & 0x7F);
                me[k].midiData[2] = (char)(ccVal[i] & 0x7F);
                evs.ev[k] = (VstEvent*)&me[k];
                evs.numEvents++;
            }
            sent = 1;
        }
        if (!noteOn && pos + frames > preF) {
            int k = evs.numEvents;
            memset(&me[k], 0, sizeof me[k]);
            me[k].type = kVstMidiType; me[k].byteSize = sizeof(VstMidiEvent);
            me[k].deltaFrames = preF - pos; if (me[k].deltaFrames < 0) me[k].deltaFrames = 0;
            me[k].midiData[0] = (char)(0x90 | (chan & 0x0F));
            me[k].midiData[1] = (char)(note & 0x7F);
            me[k].midiData[2] = (char)(velocity & 0x7F);
            evs.ev[k] = (VstEvent*)&me[k];
            evs.numEvents++;
            noteOn = 1;
        }
        if (!noteOff && pos + frames > preF + noteF) {
            int k = evs.numEvents;
            memset(&me[k], 0, sizeof me[k]);
            me[k].type = kVstMidiType; me[k].byteSize = sizeof(VstMidiEvent);
            me[k].deltaFrames = preF + noteF - pos; if (me[k].deltaFrames < 0) me[k].deltaFrames = 0;
            me[k].midiData[0] = (char)(0x80 | (chan & 0x0F));
            me[k].midiData[1] = (char)(note & 0x7F);
            me[k].midiData[2] = (char)0;
            evs.ev[k] = (VstEvent*)&me[k];
            evs.numEvents++;
            noteOff = 1;
        }
        if (evs.numEvents > 0) {
            evs.reserved = 0;
            fx->dispatcher(fx, effProcessEvents, 0, 0, &evs, 0.0f);
        }

        for (int c = 0; c < nOut; ++c) memset(outBufs[c], 0, sizeof(float) * g_blockSize);
        if (fx->flags & effFlagsCanReplacing)
            fx->processReplacing(fx, inBufs, outBufs, frames);
        else
            fx->process(fx, inBufs, outBufs, frames);

        for (int c = 0; c < nOut; ++c)
            for (int i = 0; i < frames; ++i)
                acc[(size_t)(pos + i) * nOut + c] = outBufs[c][i];

        pos += frames;
    }

    fx->dispatcher(fx, effMainsChanged, 0, 0, NULL, 0.0f);  /* suspend */

    /* Report peak so a caller can tell silence from a bad render. */
    double peak = 0.0;
    for (size_t i = 0; i < (size_t)totalF * nOut; ++i) {
        double a = fabs((double)acc[i]);
        if (a > peak) peak = a;
    }
    printf("frames=%d channels=%d sr=%.0f peak=%.8f peakdb=%.2f\n",
           totalF, nOut, g_sampleRate, peak,
           peak > 0 ? 20.0 * log10(peak) : -999.0);

    if (!writeWavF32(outPath, acc, totalF, nOut, g_sampleRate)) {
        fprintf(stderr, "ERROR: cannot write %s\n", outPath);
        return 1;
    }
    fflush(stdout);
    fx->dispatcher(fx, effClose, 0, 0, NULL, 0.0f);
    return 0;
}
