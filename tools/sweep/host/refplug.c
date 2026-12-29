// refplug.c — a reference VST2 instrument with a KNOWN filter, used to prove the
// measurement rig itself.
//
// WHY THIS EXISTS
// A rig that has only ever been pointed at the plugin whose answer you don't know
// cannot tell you whether a disagreement is the plugin or the rig. This plugin is
// deliberately simple and its filter coefficients are written down in
// tools/sweep/refplug_truth.json. Measuring it with the real chain -- Wine, the
// 32-bit host, MIDI notes, CC handling, WAV writing, the ratio method and the
// fitter -- and recovering those coefficients is the end-to-end proof that the
// chain is sound. Only then does a number measured from Proteus VX mean anything.
//
// It imitates the thing being measured in the ways that matter: a sampler-like
// line-spectrum excitation (a band-limited sawtooth), an amplitude envelope, a
// filter whose cutoff is driven by one CC and whose Q is LATCHED AT NOTE-ON, as
// the hardware latches it (docs/05).
//
// Build: make -C tools/sweep/host refplug.dll
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <math.h>
#include <string.h>
#include "vst2_abi.h"

#define NSEC 2
#define FREQ_CC 74
#define Q_CC    71

/* The known truth. Keep in step with tools/sweep/refplug_truth.json. */
static const double kRatio[NSEC] = { 0.9, 2.7 };   /* x base, per section */
static const double kQ[NSEC]     = { 7.0, 9.0 };
static const double kGain[NSEC]  = { 1.0, -0.8 };  /* parallel, alternating sign */
static const double kBaseHz      = 1000.0;         /* at freq CC = 127         */
static const double kBaseLoHz    = 250.0;          /* at freq CC = 0           */

typedef struct {
    double ic1, ic2;
} SvfState;

typedef struct {
    AEffect   eff;
    double    sr;
    int       note;        /* -1 == silent */
    double    phase, phaseInc;
    double    env;
    int       gate;
    int       freqCc, qCc;
    double    qLatched;    /* latched at note-on, like the hardware */
    double    baseLatched;
    SvfState  st[NSEC];
    float     params[8];
} Ref;

static double noteHz(int n) { return 440.0 * pow(2.0, (n - 69) / 12.0); }

static double svf_tick(SvfState* s, double in, double g, double k,
                       double mLP, double mBP, double mHP)
{
    const double a1 = 1.0 / (1.0 + g * (g + k));
    const double a2 = g * a1;
    const double a3 = g * a2;
    const double v3 = in - s->ic2;
    const double v1 = a1 * s->ic1 + a2 * v3;
    const double v2 = s->ic2 + a2 * s->ic1 + a3 * v3;
    s->ic1 = 2.0 * v1 - s->ic1;
    s->ic2 = 2.0 * v2 - s->ic2;
    const double hp = in - k * v1 - v2;
    return mLP * v2 + mBP * v1 + mHP * hp;
}

static void VSTCALLBACK refProcessReplacing(AEffect* e, float** in, float** out,
                                            int32_t frames)
{
    (void)in;
    Ref* r = (Ref*)e->object;
    const double pi = 3.14159265358979323846;
    for (int32_t i = 0; i < frames; ++i) {
        /* Band-limited sawtooth: a line spectrum, like a sampled tone. */
        double s = 0.0;
        if (r->note >= 0) {
            const double f0 = noteHz(r->note);
            for (int h = 1; h < 160; ++h) {
                const double fh = f0 * h;
                if (fh >= 0.45 * r->sr) break;
                s += sin(2.0 * pi * fh * r->phase) / (double)h;
            }
            s *= 0.2;
            r->phase += 1.0 / r->sr;
            if (r->phase > 1.0e6) r->phase -= 1.0e6;
        }
        /* Simple AR envelope, so the attack must be skipped by the analyser. */
        const double target = r->gate ? 1.0 : 0.0;
        const double rate = r->gate ? (1.0 / (0.02 * r->sr)) : (1.0 / (0.08 * r->sr));
        if (r->env < target) { r->env += rate; if (r->env > target) r->env = target; }
        else if (r->env > target) { r->env -= rate; if (r->env < target) r->env = target; }
        s *= r->env;

        /* Parallel bank of NSEC normalised bandpasses. */
        double y = 0.0;
        for (int n = 0; n < NSEC; ++n) {
            double fc = r->baseLatched * kRatio[n];
            if (fc < 20.0) fc = 20.0;
            if (fc > 0.449 * r->sr) fc = 0.449 * r->sr;
            double w = pi * fc / r->sr;
            if (w > 0.45 * pi) w = 0.45 * pi;
            const double g = tan(w);
            /* k = 1 / (section Q x the latched Q multiplier). */
            const double qsec = kQ[n] * r->qLatched;
            const double k = 1.0 / (qsec > 0.05 ? qsec : 0.05);
            y += kGain[n] * svf_tick(&r->st[n], s, g, k, 0.0, 1.0, 0.0);
        }
        const float o = (float)y;
        out[0][i] = o;
        if (e->numOutputs > 1) out[1][i] = o;
    }
}

static void applyCc(Ref* r, int cc, int val)
{
    if (cc == r->freqCc) {
        /* Freq maps logarithmically from kBaseLoHz to kBaseHz. */
        const double t = val / 127.0;
        r->baseLatched = kBaseLoHz * pow(kBaseHz / kBaseLoHz, t);
    } else if (cc == r->qCc) {
        /* Q multiplier 0.5 .. 2.0, latched when a note starts. */
        r->qLatched = 0.5 * pow(4.0, val / 127.0);
    }
}

static intptr_t VSTCALLBACK refDispatcher(AEffect* e, int32_t op, int32_t idx,
                                          intptr_t value, void* ptr, float opt)
{
    Ref* r = (Ref*)e->object;
    switch (op) {
    case effOpen: return 0;
    case effClose: if (r) { GlobalFree((HGLOBAL)r); } return 0;
    case effSetSampleRate: r->sr = opt > 0 ? opt : 48000.0; return 0;
    case effSetBlockSize:  (void)value; return 0;
    case effMainsChanged:
        for (int n = 0; n < NSEC; ++n) { r->st[n].ic1 = r->st[n].ic2 = 0.0; }
        r->note = -1; r->gate = 0; r->env = 0.0;
        return 0;
    case effGetEffectName:   if (ptr) strcpy((char*)ptr, "SweepRefPlug");       return 1;
    case effGetVendorString: if (ptr) strcpy((char*)ptr, "proteus-emu");        return 1;
    case effGetProductString:if (ptr) strcpy((char*)ptr, "SweepRefPlug");       return 1;
    case effGetVstVersion:   return 2400;
    case effGetParamName:    if (ptr) strcpy((char*)ptr, idx == 0 ? "Freq" : "Q"); return 0;
    case effCanDo:
        if (ptr && (!strcmp((char*)ptr, "receiveVstEvents") ||
                    !strcmp((char*)ptr, "receiveVstMidiEvent"))) return 1;
        return 0;
    case effProcessEvents: {
        VstEvents* evs = (VstEvents*)ptr;
        if (!evs) return 0;
        for (int32_t i = 0; i < evs->numEvents; ++i) {
            VstMidiEvent* me = (VstMidiEvent*)evs->events[i];
            if (!me || me->type != kVstMidiType) continue;
            const unsigned char s0 = (unsigned char)me->midiData[0];
            const unsigned char d1 = (unsigned char)me->midiData[1];
            const unsigned char d2 = (unsigned char)me->midiData[2];
            switch (s0 & 0xF0) {
            case 0xB0: applyCc(r, d1, d2); break;
            case 0x90:
                if (d2 > 0) {
                    r->note = d1; r->gate = 1; r->phase = 0.0;
                    for (int n = 0; n < NSEC; ++n) { r->st[n].ic1 = r->st[n].ic2 = 0.0; }
                } else { r->gate = 0; }
                break;
            case 0x80: r->gate = 0; break;
            default: break;
            }
        }
        return 1;
    }
    default: return 0;
    }
}

static void VSTCALLBACK refSetParameter(AEffect* e, int32_t idx, float v)
{
    Ref* r = (Ref*)e->object;
    if (idx < 0 || idx > 7) return;
    r->params[idx] = v;
    if (idx == 0) applyCc(r, r->freqCc, (int)(v * 127.0f + 0.5f));
    if (idx == 1) applyCc(r, r->qCc,    (int)(v * 127.0f + 0.5f));
}

static float VSTCALLBACK refGetParameter(AEffect* e, int32_t idx)
{
    Ref* r = (Ref*)e->object;
    return (idx >= 0 && idx <= 7) ? r->params[idx] : 0.0f;
}

__declspec(dllexport) AEffect* VSTCALLBACK VSTPluginMain(AudioMasterCallback cb)
{
    (void)cb;
    Ref* r = (Ref*)GlobalAlloc(GPTR, sizeof(Ref));
    if (!r) return NULL;
    memset(r, 0, sizeof(*r));
    r->sr = 48000.0;
    r->note = -1;
    r->freqCc = FREQ_CC;
    r->qCc = Q_CC;
    r->qLatched = 1.0;
    r->baseLatched = kBaseHz;

    AEffect* e = &r->eff;
    e->magic = VST_MAGIC;
    e->dispatcher = refDispatcher;
    e->process = refProcessReplacing;
    e->setParameter = refSetParameter;
    e->getParameter = refGetParameter;
    e->numPrograms = 1;
    e->numParams = 2;
    e->numInputs = 0;
    e->numOutputs = 2;
    e->flags = effFlagsCanReplacing | effFlagsIsSynth;
    e->object = r;
    e->uniqueID = 0x53777052; /* 'SwpR' */
    e->version = 1;
    e->processReplacing = refProcessReplacing;
    return e;
}

/* VST 2.3-era hosts look for `main`. */
__declspec(dllexport) AEffect* VSTCALLBACK main_plugin(AudioMasterCallback cb)
{
    return VSTPluginMain(cb);
}
