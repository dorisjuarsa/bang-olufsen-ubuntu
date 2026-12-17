/*
 * bo_limiter.c — Stereo-Linked Loudness Boost + Protective Peak Limiter (LADSPA)
 *
 * Self-contained LADSPA v1.1 plugin (zero external headers required).
 * Applies clean makeup/loudness boost (+0 to +10 dB) followed by a smooth
 * stereo-linked soft-knee protective peak limiter so small laptop speakers
 * sound significantly louder and fuller without clipping or image shift.
 */

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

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

#define LADSPA_HINT_BOUNDED_BELOW 0x1
#define LADSPA_HINT_BOUNDED_ABOVE 0x2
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

enum {
    PORT_IN_L = 0,
    PORT_IN_R = 1,
    PORT_OUT_L = 2,
    PORT_OUT_R = 3,
    PORT_BOOST_DB = 4,
    PORT_CEILING_DB = 5,
    PORT_RELEASE_MS = 6,
    PORT_COUNT = 7
};

typedef struct {
    float sample_rate;
    float env;
    LADSPA_Data *in_l;
    LADSPA_Data *in_r;
    LADSPA_Data *out_l;
    LADSPA_Data *out_r;
    LADSPA_Data *boost_db;
    LADSPA_Data *ceiling_db;
    LADSPA_Data *release_ms;
} BoLimiter;

static LADSPA_Handle bo_instantiate(const LADSPA_Descriptor *desc, unsigned long sr) {
    (void)desc;
    BoLimiter *st = (BoLimiter *)calloc(1, sizeof(BoLimiter));
    if (!st) return NULL;
    st->sample_rate = (sr > 0) ? (float)sr : 48000.0f;
    st->env = 0.0f;
    return st;
}

static void bo_connect_port(LADSPA_Handle inst, unsigned long port, LADSPA_Data *data) {
    BoLimiter *st = (BoLimiter *)inst;
    switch (port) {
        case PORT_IN_L:       st->in_l = data; break;
        case PORT_IN_R:       st->in_r = data; break;
        case PORT_OUT_L:      st->out_l = data; break;
        case PORT_OUT_R:      st->out_r = data; break;
        case PORT_BOOST_DB:   st->boost_db = data; break;
        case PORT_CEILING_DB: st->ceiling_db = data; break;
        case PORT_RELEASE_MS: st->release_ms = data; break;
        default: break;
    }
}

static void bo_activate(LADSPA_Handle inst) {
    BoLimiter *st = (BoLimiter *)inst;
    st->env = 0.0f;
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

static void bo_run(LADSPA_Handle inst, unsigned long n) {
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
    float soft_thresh = ceil_lin * 0.65f;

    float rel_ms = st->release_ms ? *st->release_ms : 65.0f;
    if (rel_ms < 5.0f) rel_ms = 5.0f;
    if (rel_ms > 500.0f) rel_ms = 500.0f;

    /* Fast transparent attack (~0.6 ms) and smooth stereo-linked release */
    float att_coeff = expf(-1.0f / (0.0006f * st->sample_rate));
    float rel_coeff = expf(-1.0f / ((rel_ms * 0.001f) * st->sample_rate));
    float env = st->env;

    for (unsigned long i = 0; i < n; ++i) {
        float l = st->in_l[i] * pre_gain;
        float r = st->in_r[i] * pre_gain;
        float peak = fmaxf(fabsf(l), fabsf(r));

        if (peak > env) {
            env = att_coeff * env + (1.0f - att_coeff) * peak;
        } else {
            env = rel_coeff * env + (1.0f - rel_coeff) * peak;
        }

        /* Progressive soft-knee compression above 65% ceiling + brickwall safety */
        float gain = 1.0f;
        if (env > soft_thresh) {
            float excess = env - soft_thresh;
            float max_span = ceil_lin - soft_thresh;
            float compressed = soft_thresh + max_span * tanhf(excess / (max_span > 1e-6f ? max_span : 1e-6f));
            gain = compressed / env;
        }

        st->out_l[i] = soft_clip(l * gain, ceil_lin);
        st->out_r[i] = soft_clip(r * gain, ceil_lin);
    }
    st->env = env;
}

static void bo_cleanup(LADSPA_Handle inst) {
    free(inst);
}

static const LADSPA_PortDescriptor g_port_desc[PORT_COUNT] = {
    LADSPA_PORT_INPUT | LADSPA_PORT_AUDIO,
    LADSPA_PORT_INPUT | LADSPA_PORT_AUDIO,
    LADSPA_PORT_OUTPUT | LADSPA_PORT_AUDIO,
    LADSPA_PORT_OUTPUT | LADSPA_PORT_AUDIO,
    LADSPA_PORT_INPUT | LADSPA_PORT_CONTROL,
    LADSPA_PORT_INPUT | LADSPA_PORT_CONTROL,
    LADSPA_PORT_INPUT | LADSPA_PORT_CONTROL,
};

static const char *const g_port_names[PORT_COUNT] = {
    "In L",
    "In R",
    "Out L",
    "Out R",
    "Boost (dB)",
    "Ceiling (dB)",
    "Release (ms)",
};

static const LADSPA_PortRangeHint g_port_hints[PORT_COUNT] = {
    {0, 0.0f, 0.0f},
    {0, 0.0f, 0.0f},
    {0, 0.0f, 0.0f},
    {0, 0.0f, 0.0f},
    {LADSPA_HINT_BOUNDED_BELOW | LADSPA_HINT_BOUNDED_ABOVE | LADSPA_HINT_DEFAULT_MIDDLE, -6.0f, 12.0f},
    {LADSPA_HINT_BOUNDED_BELOW | LADSPA_HINT_BOUNDED_ABOVE | LADSPA_HINT_DEFAULT_MIDDLE, -12.0f, -0.1f},
    {LADSPA_HINT_BOUNDED_BELOW | LADSPA_HINT_BOUNDED_ABOVE | LADSPA_HINT_DEFAULT_MIDDLE, 5.0f, 500.0f},
};

static const LADSPA_Descriptor g_descriptor = {
    0x424F0001UL,
    "bo_limiter",
    LADSPA_PROPERTY_HARD_RT_CAPABLE,
    "Bang & Olufsen Loudness Boost & Protective Stereo Limiter",
    "bang-olufsen-ubuntu",
    "MIT",
    PORT_COUNT,
    g_port_desc,
    g_port_names,
    g_port_hints,
    NULL,
    bo_instantiate,
    bo_connect_port,
    bo_activate,
    bo_run,
    NULL,
    NULL,
    NULL,
    bo_cleanup
};

const LADSPA_Descriptor *ladspa_descriptor(unsigned long index) {
    return (index == 0) ? &g_descriptor : NULL;
}
