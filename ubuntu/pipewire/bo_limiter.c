/*
 * bo_limiter.c — Bang & Olufsen v1.1 Mastering DSP Suite (LADSPA)
 *
 * Self-contained LADSPA v1.1 shared library (zero external headers required)
 * exporting two stereo hard-RT plugins:
 *   Index 0: "bo_limiter" — Loudness Boost + 3-Band Linkwitz-Riley (LR2)
 *                           Multiband Compressor + Mid/Side Stereo Widener
 *                           (Mid/High only) + Protective Peak Limiter.
 *   Index 1: "bo_subbass" — Pre-Convolver Psychoacoustic Sub-Bass Harmonic
 *                           Exciter (synthesizes audible 160-340 Hz harmonics
 *                           from 45-130 Hz sub-bass before speaker high-pass).
 */

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* Minimal LADSPA 1.1 ABI definitions */
typedef float LADSPA_Data;
typedef int LADSPA_Properties;
typedef int LADSPA_PortDescriptor;
typedef int LADSPA_PortRangeHintDescriptor;
typedef void *LADSPA_Handle;

#define LADSPA_PROPERTY_HARD_RT_CAPABLE 0x4
#define LADSPA_PORT_INPUT   0x1
#define LADSPA_PORT_OUTPUT  0x2
#define LADSPA_PORT_CONTROL 0x4
#define LADSPA_PORT_AUDIO   0x8

#define LADSPA_HINT_BOUNDED_BELOW  0x1
#define LADSPA_HINT_BOUNDED_ABOVE  0x2
#define LADSPA_HINT_DEFAULT_MIDDLE 0x100

typedef struct {
    LADSPA_PortRangeHintDescriptor HintDescriptor;
    LADSPA_Data LowerBound;
    LADSPA_Data UpperBound;
} LADSPA_PortRangeHint;

typedef struct _LADSPA_Descriptor {
    unsigned long UniqueID;
    const char *Label;
    LADSPA_Properties Properties;
    const char *Name;
    const char *Maker;
    const char *Copyright;
    unsigned long PortCount;
    const LADSPA_PortDescriptor *PortDescriptors;
    const char *const *PortNames;
    const LADSPA_PortRangeHint *PortRangeHints;
    void *ImplementationData;
    LADSPA_Handle (*instantiate)(const struct _LADSPA_Descriptor *Descriptor,
                                 unsigned long SampleRate);
    void (*connect_port)(LADSPA_Handle Instance, unsigned long Port,
                         LADSPA_Data *DataLocation);
    void (*activate)(LADSPA_Handle Instance);
    void (*run)(LADSPA_Handle Instance, unsigned long SampleCount);
    void (*run_adding)(LADSPA_Handle Instance, unsigned long SampleCount);
    void (*set_run_adding_gain)(LADSPA_Handle Instance, LADSPA_Data Gain);
    void (*deactivate)(LADSPA_Handle Instance);
    void (*cleanup)(LADSPA_Handle Instance);
} LADSPA_Descriptor;

/* ---------------- Shared Biquad Filter Helpers ---------------- */

typedef struct {
    float b0, b1, b2, a1, a2;
    float z1, z2;
} Biquad;

static inline void bq_reset(Biquad *f) {
    f->z1 = 0.0f;
    f->z2 = 0.0f;
}

static inline float bq_process(Biquad *f, float x) {
    /* Transposed Direct Form II with tiny anti-denormal guard */
    float y = f->b0 * x + f->z1;
    f->z1 = f->b1 * x - f->a1 * y + f->z2;
    f->z2 = f->b2 * x - f->a2 * y;
    if (fabsf(f->z1) < 1e-24f) f->z1 = 0.0f;
    if (fabsf(f->z2) < 1e-24f) f->z2 = 0.0f;
    return y;
}

static void bq_set_lowpass(Biquad *f, float sr, float fc, float q) {
    double w0 = 2.0 * M_PI * (double)fc / (double)sr;
    double cw = cos(w0), sw = sin(w0);
    double alpha = sw / (2.0 * (double)q);
    double a0 = 1.0 + alpha;
    f->b0 = (float)(((1.0 - cw) * 0.5) / a0);
    f->b1 = (float)((1.0 - cw) / a0);
    f->b2 = f->b0;
    f->a1 = (float)((-2.0 * cw) / a0);
    f->a2 = (float)((1.0 - alpha) / a0);
}

static void bq_set_highpass(Biquad *f, float sr, float fc, float q) {
    double w0 = 2.0 * M_PI * (double)fc / (double)sr;
    double cw = cos(w0), sw = sin(w0);
    double alpha = sw / (2.0 * (double)q);
    double a0 = 1.0 + alpha;
    f->b0 = (float)(((1.0 + cw) * 0.5) / a0);
    f->b1 = (float)((-(1.0 + cw)) / a0);
    f->b2 = f->b0;
    f->a1 = (float)((-2.0 * cw) / a0);
    f->a2 = (float)((1.0 - alpha) / a0);
}

static inline float soft_clip(float x, float ceil_lin) {
    float ax = fabsf(x);
    float knee = ceil_lin * 0.90f;
    if (ax <= knee) return x;
    float headroom = ceil_lin - knee;
    float over = (ax - knee) / (headroom > 1e-6f ? headroom : 1e-6f);
    float shaped = knee + headroom * tanhf(over);
    return (x >= 0.0f) ? shaped : -shaped;
}

/* =========================================================================
 * PLUGIN 0: "bo_limiter"
 *   Loudness Boost + 3-Band LR2 Multiband Compressor + M/S Stereo Widener
 *   + Protective Stereo-Linked Peak Limiter
 * ========================================================================= */

enum {
    LIM_IN_L = 0,
    LIM_IN_R = 1,
    LIM_OUT_L = 2,
    LIM_OUT_R = 3,
    LIM_BOOST_DB = 4,
    LIM_CEILING_DB = 5,
    LIM_RELEASE_MS = 6,
    LIM_WIDTH_PCT = 7,
    LIM_MULTIBAND = 8,
    LIM_PORT_COUNT = 9
};

typedef struct {
    float sr;
    /* Linkwitz-Riley 2nd-order crossovers (Q=0.5): 300 Hz & 3200 Hz */
    Biquad lp1_l, hp1_l, lp1_r, hp1_r;
    Biquad lp2_l, hp2_l, lp2_r, hp2_r;
    /* Band envelopes + final peak limiter envelope */
    float env_low, env_mid, env_high;
    float env_lim;
    /* Ports */
    LADSPA_Data *in_l, *in_r, *out_l, *out_r;
    LADSPA_Data *boost_db, *ceiling_db, *release_ms, *width_pct, *multiband;
} BoLimiter;

static LADSPA_Handle lim_instantiate(const LADSPA_Descriptor *desc, unsigned long sr) {
    (void)desc;
    BoLimiter *st = (BoLimiter *)calloc(1, sizeof(BoLimiter));
    if (!st) return NULL;
    st->sr = (sr > 0) ? (float)sr : 48000.0f;

    /* LR2 crossovers (Q = 0.5): LP2 - HP2 sums to exact flat all-pass (0.00 dB) */
    bq_set_lowpass(&st->lp1_l, st->sr, 300.0f, 0.5f);
    bq_set_highpass(&st->hp1_l, st->sr, 300.0f, 0.5f);
    bq_set_lowpass(&st->lp1_r, st->sr, 300.0f, 0.5f);
    bq_set_highpass(&st->hp1_r, st->sr, 300.0f, 0.5f);

    bq_set_lowpass(&st->lp2_l, st->sr, 3200.0f, 0.5f);
    bq_set_highpass(&st->hp2_l, st->sr, 3200.0f, 0.5f);
    bq_set_lowpass(&st->lp2_r, st->sr, 3200.0f, 0.5f);
    bq_set_highpass(&st->hp2_r, st->sr, 3200.0f, 0.5f);
    return st;
}

static void lim_connect_port(LADSPA_Handle inst, unsigned long port, LADSPA_Data *data) {
    BoLimiter *st = (BoLimiter *)inst;
    switch (port) {
        case LIM_IN_L:       st->in_l = data; break;
        case LIM_IN_R:       st->in_r = data; break;
        case LIM_OUT_L:      st->out_l = data; break;
        case LIM_OUT_R:      st->out_r = data; break;
        case LIM_BOOST_DB:   st->boost_db = data; break;
        case LIM_CEILING_DB: st->ceiling_db = data; break;
        case LIM_RELEASE_MS: st->release_ms = data; break;
        case LIM_WIDTH_PCT:  st->width_pct = data; break;
        case LIM_MULTIBAND:  st->multiband = data; break;
        default: break;
    }
}

static void lim_activate(LADSPA_Handle inst) {
    BoLimiter *st = (BoLimiter *)inst;
    bq_reset(&st->lp1_l); bq_reset(&st->hp1_l);
    bq_reset(&st->lp1_r); bq_reset(&st->hp1_r);
    bq_reset(&st->lp2_l); bq_reset(&st->hp2_l);
    bq_reset(&st->lp2_r); bq_reset(&st->hp2_r);
    st->env_low = st->env_mid = st->env_high = st->env_lim = 0.0f;
}

static inline float band_comp_gain(float env, float thresh, float ratio) {
    if (env <= thresh || env < 1e-9f) return 1.0f;
    /* Smooth log-domain gain computer: out = thresh * (env / thresh)^(1/ratio) */
    float inv_r = 1.0f / ratio;
    float over = env / thresh;
    return powf(over, inv_r - 1.0f);
}

static void lim_run(LADSPA_Handle inst, unsigned long n) {
    BoLimiter *st = (BoLimiter *)inst;
    if (!st->in_l || !st->in_r || !st->out_l || !st->out_r) return;

    float boost_db = st->boost_db ? *st->boost_db : 3.5f;
    if (boost_db < -6.0f) boost_db = -6.0f;
    if (boost_db > 12.0f) boost_db = 12.0f;
    float pre_gain = powf(10.0f, boost_db / 20.0f);

    float ceil_db = st->ceiling_db ? *st->ceiling_db : -0.5f;
    if (ceil_db > -0.1f) ceil_db = -0.1f;
    if (ceil_db < -12.0f) ceil_db = -12.0f;
    float ceil_lin = powf(10.0f, ceil_db / 20.0f);
    float soft_thresh = ceil_lin * 0.72f;

    float rel_ms = st->release_ms ? *st->release_ms : 65.0f;
    if (rel_ms < 5.0f) rel_ms = 5.0f;
    if (rel_ms > 500.0f) rel_ms = 500.0f;

    float width_pct = st->width_pct ? *st->width_pct : 115.0f;
    if (width_pct < 50.0f) width_pct = 50.0f;
    if (width_pct > 160.0f) width_pct = 160.0f;
    float width_scale = width_pct * 0.01f;

    float mb_amt = st->multiband ? *st->multiband : 1.0f;
    if (mb_amt < 0.0f) mb_amt = 0.0f;
    if (mb_amt > 1.0f) mb_amt = 1.0f;

    /* Per-band envelope time constants */
    float att_l = expf(-1.0f / (0.008f * st->sr));
    float rel_l = expf(-1.0f / (0.095f * st->sr));
    float att_m = expf(-1.0f / (0.005f * st->sr));
    float rel_m = expf(-1.0f / (0.070f * st->sr));
    float att_h = expf(-1.0f / (0.003f * st->sr));
    float rel_h = expf(-1.0f / (0.055f * st->sr));

    /* Final protective limiter time constants */
    float att_lim = expf(-1.0f / (0.0006f * st->sr));
    float rel_lim = expf(-1.0f / ((rel_ms * 0.001f) * st->sr));

    /* Band thresholds (linear): Low -9.5 dB, Mid -7.5 dB, High -9.5 dB */
    const float th_l = 0.335f, r_l = 3.0f;
    const float th_m = 0.422f, r_m = 2.2f;
    const float th_h = 0.335f, r_h = 2.5f;

    float el = st->env_low, em = st->env_mid, eh = st->env_high, elim = st->env_lim;

    for (unsigned long i = 0; i < n; ++i) {
        float xl = st->in_l[i] * pre_gain;
        float xr = st->in_r[i] * pre_gain;

        /* 1. Phase-coherent LR2 3-band split (Low + Mid + High = exact flat all-pass) */
        float low_l = bq_process(&st->lp1_l, xl);
        float mh_l  = -bq_process(&st->hp1_l, xl);
        float mid_l = bq_process(&st->lp2_l, mh_l);
        float hi_l  = -bq_process(&st->hp2_l, mh_l);

        float low_r = bq_process(&st->lp1_r, xr);
        float mh_r  = -bq_process(&st->hp1_r, xr);
        float mid_r = bq_process(&st->lp2_r, mh_r);
        float hi_r  = -bq_process(&st->hp2_r, mh_r);

        /* 2. Stereo-linked 3-band dynamics (eliminates bass-induced vocal pumping!) */
        if (mb_amt > 0.001f) {
            float pk_l = fmaxf(fabsf(low_l), fabsf(low_r));
            float pk_m = fmaxf(fabsf(mid_l), fabsf(mid_r));
            float pk_h = fmaxf(fabsf(hi_l),  fabsf(hi_r));

            el = (pk_l > el) ? (att_l * el + (1.0f - att_l) * pk_l) : (rel_l * el + (1.0f - rel_l) * pk_l);
            em = (pk_m > em) ? (att_m * em + (1.0f - att_m) * pk_m) : (rel_m * em + (1.0f - rel_m) * pk_m);
            eh = (pk_h > eh) ? (att_h * eh + (1.0f - att_h) * pk_h) : (rel_h * eh + (1.0f - rel_h) * pk_h);

            float gl = 1.0f + mb_amt * (band_comp_gain(el, th_l, r_l) - 1.0f);
            float gm = 1.0f + mb_amt * (band_comp_gain(em, th_m, r_m) - 1.0f);
            float gh = 1.0f + mb_amt * (band_comp_gain(eh, th_h, r_h) - 1.0f);

            low_l *= gl; low_r *= gl;
            mid_l *= gm; mid_r *= gm;
            hi_l  *= gh; hi_r  *= gh;
        }

        /* 3. Mid/Side Stereo Widener on Mid+High (>300 Hz) while keeping bass centered */
        float mh_out_l = mid_l + hi_l;
        float mh_out_r = mid_r + hi_r;
        if (fabsf(width_scale - 1.0f) > 0.001f) {
            float m = 0.5f * (mh_out_l + mh_out_r);
            float s = 0.5f * (mh_out_l - mh_out_r) * width_scale;
            mh_out_l = m + s;
            mh_out_r = m - s;
        }

        float l = low_l + mh_out_l;
        float r = low_r + mh_out_r;

        /* 4. Final protective stereo-linked soft-knee peak limiter */
        float peak = fmaxf(fabsf(l), fabsf(r));
        elim = (peak > elim) ? (att_lim * elim + (1.0f - att_lim) * peak)
                             : (rel_lim * elim + (1.0f - rel_lim) * peak);

        float gain = 1.0f;
        if (elim > soft_thresh) {
            float excess = elim - soft_thresh;
            float span = ceil_lin - soft_thresh;
            float comp = soft_thresh + span * tanhf(excess / (span > 1e-6f ? span : 1e-6f));
            gain = comp / elim;
        }

        st->out_l[i] = soft_clip(l * gain, ceil_lin);
        st->out_r[i] = soft_clip(r * gain, ceil_lin);
    }

    st->env_low = el;
    st->env_mid = em;
    st->env_high = eh;
    st->env_lim = elim;
}

static void lim_cleanup(LADSPA_Handle inst) { free(inst); }

static const LADSPA_PortDescriptor g_lim_port_desc[LIM_PORT_COUNT] = {
    LADSPA_PORT_INPUT | LADSPA_PORT_AUDIO,
    LADSPA_PORT_INPUT | LADSPA_PORT_AUDIO,
    LADSPA_PORT_OUTPUT | LADSPA_PORT_AUDIO,
    LADSPA_PORT_OUTPUT | LADSPA_PORT_AUDIO,
    LADSPA_PORT_INPUT | LADSPA_PORT_CONTROL,
    LADSPA_PORT_INPUT | LADSPA_PORT_CONTROL,
    LADSPA_PORT_INPUT | LADSPA_PORT_CONTROL,
    LADSPA_PORT_INPUT | LADSPA_PORT_CONTROL,
    LADSPA_PORT_INPUT | LADSPA_PORT_CONTROL,
};

static const char *const g_lim_port_names[LIM_PORT_COUNT] = {
    "In L", "In R", "Out L", "Out R",
    "Boost (dB)", "Ceiling (dB)", "Release (ms)", "Stereo Width (%)", "Multiband (0..1)"
};

static const LADSPA_PortRangeHint g_lim_port_hints[LIM_PORT_COUNT] = {
    {0, 0.0f, 0.0f}, {0, 0.0f, 0.0f}, {0, 0.0f, 0.0f}, {0, 0.0f, 0.0f},
    {LADSPA_HINT_BOUNDED_BELOW | LADSPA_HINT_BOUNDED_ABOVE | LADSPA_HINT_DEFAULT_MIDDLE, -6.0f, 12.0f},
    {LADSPA_HINT_BOUNDED_BELOW | LADSPA_HINT_BOUNDED_ABOVE | LADSPA_HINT_DEFAULT_MIDDLE, -12.0f, -0.1f},
    {LADSPA_HINT_BOUNDED_BELOW | LADSPA_HINT_BOUNDED_ABOVE | LADSPA_HINT_DEFAULT_MIDDLE, 5.0f, 500.0f},
    {LADSPA_HINT_BOUNDED_BELOW | LADSPA_HINT_BOUNDED_ABOVE | LADSPA_HINT_DEFAULT_MIDDLE, 50.0f, 160.0f},
    {LADSPA_HINT_BOUNDED_BELOW | LADSPA_HINT_BOUNDED_ABOVE | LADSPA_HINT_DEFAULT_MIDDLE, 0.0f, 1.0f},
};

/* =========================================================================
 * PLUGIN 1: "bo_subbass"
 *   Pre-Convolver Psychoacoustic Sub-Bass Harmonic Exciter
 *   Extracts 45-130 Hz mono sub-bass BEFORE speaker HPF removes it, generates
 *   warm 2nd & 3rd harmonics, band-limits them cleanly to 160-340 Hz, and
 *   blends them back so small 13" laptop speakers deliver audible deep bass.
 * ========================================================================= */

enum {
    SUB_IN_L = 0,
    SUB_IN_R = 1,
    SUB_OUT_L = 2,
    SUB_OUT_R = 3,
    SUB_AMOUNT_PCT = 4,
    SUB_PORT_COUNT = 5
};

typedef struct {
    float sr;
    /* Sub extractor (45..130 Hz) */
    Biquad sub_hp, sub_lp;
    /* Harmonic post-bandpass (165..340 Hz) + DC block */
    Biquad harm_hp1, harm_hp2, harm_lp;
    LADSPA_Data *in_l, *in_r, *out_l, *out_r, *amount_pct;
} BoSubBass;

static LADSPA_Handle sub_instantiate(const LADSPA_Descriptor *desc, unsigned long sr) {
    (void)desc;
    BoSubBass *st = (BoSubBass *)calloc(1, sizeof(BoSubBass));
    if (!st) return NULL;
    st->sr = (sr > 0) ? (float)sr : 48000.0f;

    bq_set_highpass(&st->sub_hp, st->sr, 42.0f, 0.707f);
    bq_set_lowpass(&st->sub_lp, st->sr, 130.0f, 0.707f);

    bq_set_highpass(&st->harm_hp1, st->sr, 165.0f, 0.707f);
    bq_set_highpass(&st->harm_hp2, st->sr, 165.0f, 0.707f);
    bq_set_lowpass(&st->harm_lp, st->sr, 340.0f, 0.707f);
    return st;
}

static void sub_connect_port(LADSPA_Handle inst, unsigned long port, LADSPA_Data *data) {
    BoSubBass *st = (BoSubBass *)inst;
    switch (port) {
        case SUB_IN_L:       st->in_l = data; break;
        case SUB_IN_R:       st->in_r = data; break;
        case SUB_OUT_L:      st->out_l = data; break;
        case SUB_OUT_R:      st->out_r = data; break;
        case SUB_AMOUNT_PCT: st->amount_pct = data; break;
        default: break;
    }
}

static void sub_activate(LADSPA_Handle inst) {
    BoSubBass *st = (BoSubBass *)inst;
    bq_reset(&st->sub_hp); bq_reset(&st->sub_lp);
    bq_reset(&st->harm_hp1); bq_reset(&st->harm_hp2); bq_reset(&st->harm_lp);
}

static void sub_run(LADSPA_Handle inst, unsigned long n) {
    BoSubBass *st = (BoSubBass *)inst;
    if (!st->in_l || !st->in_r || !st->out_l || !st->out_r) return;

    float amt = st->amount_pct ? *st->amount_pct : 35.0f;
    if (amt < 0.0f) amt = 0.0f;
    if (amt > 100.0f) amt = 100.0f;
    /* Calibrated blend: 100% -> 0.42 harmonic mix (musical, never muddy) */
    float blend = (amt * 0.01f) * 0.42f;

    if (blend < 1e-4f) {
        for (unsigned long i = 0; i < n; ++i) {
            st->out_l[i] = st->in_l[i];
            st->out_r[i] = st->in_r[i];
        }
        return;
    }

    for (unsigned long i = 0; i < n; ++i) {
        float l = st->in_l[i];
        float r = st->in_r[i];
        float mono = 0.5f * (l + r);

        /* Extract 45..130 Hz sub-bass */
        float sub = bq_process(&st->sub_lp, bq_process(&st->sub_hp, mono));

        /* Warm psychoacoustic harmonic generator:
         *  - |sub| / asymmetric curve produces rich 2nd harmonic (2*f0, octave up!)
         *  - tanh(2.5*sub) adds subtle warm 3rd harmonic (3*f0) */
        float h2 = fabsf(sub) * 1.35f;
        float h3 = tanhf(sub * 2.5f) * 0.45f;
        float excited = h2 + h3;

        /* Strictly band-limit harmonics to 165..340 Hz (eliminates DC + highs) */
        float harm = bq_process(&st->harm_lp,
                     bq_process(&st->harm_hp2,
                     bq_process(&st->harm_hp1, excited)));

        float add = harm * blend;
        st->out_l[i] = l + add;
        st->out_r[i] = r + add;
    }
}

static void sub_cleanup(LADSPA_Handle inst) { free(inst); }

static const LADSPA_PortDescriptor g_sub_port_desc[SUB_PORT_COUNT] = {
    LADSPA_PORT_INPUT | LADSPA_PORT_AUDIO,
    LADSPA_PORT_INPUT | LADSPA_PORT_AUDIO,
    LADSPA_PORT_OUTPUT | LADSPA_PORT_AUDIO,
    LADSPA_PORT_OUTPUT | LADSPA_PORT_AUDIO,
    LADSPA_PORT_INPUT | LADSPA_PORT_CONTROL,
};

static const char *const g_sub_port_names[SUB_PORT_COUNT] = {
    "In L", "In R", "Out L", "Out R", "Sub-Bass Harmonics (%)"
};

static const LADSPA_PortRangeHint g_sub_port_hints[SUB_PORT_COUNT] = {
    {0, 0.0f, 0.0f}, {0, 0.0f, 0.0f}, {0, 0.0f, 0.0f}, {0, 0.0f, 0.0f},
    {LADSPA_HINT_BOUNDED_BELOW | LADSPA_HINT_BOUNDED_ABOVE | LADSPA_HINT_DEFAULT_MIDDLE, 0.0f, 100.0f},
};

static const LADSPA_Descriptor g_descriptors[2] = {
    {
        0x424F0001UL,
        "bo_limiter",
        LADSPA_PROPERTY_HARD_RT_CAPABLE,
        "Bang & Olufsen Multiband Dynamics, Stereo Widener & Limiter",
        "bang-olufsen-ubuntu",
        "MIT",
        LIM_PORT_COUNT,
        g_lim_port_desc,
        g_lim_port_names,
        g_lim_port_hints,
        NULL,
        lim_instantiate,
        lim_connect_port,
        lim_activate,
        lim_run,
        NULL,
        NULL,
        NULL,
        lim_cleanup
    },
    {
        0x424F0002UL,
        "bo_subbass",
        LADSPA_PROPERTY_HARD_RT_CAPABLE,
        "Bang & Olufsen Psychoacoustic Sub-Bass Exciter",
        "bang-olufsen-ubuntu",
        "MIT",
        SUB_PORT_COUNT,
        g_sub_port_desc,
        g_sub_port_names,
        g_sub_port_hints,
        NULL,
        sub_instantiate,
        sub_connect_port,
        sub_activate,
        sub_run,
        NULL,
        NULL,
        NULL,
        sub_cleanup
    }
};

const LADSPA_Descriptor *ladspa_descriptor(unsigned long index) {
    return (index < 2) ? &g_descriptors[index] : NULL;
}
