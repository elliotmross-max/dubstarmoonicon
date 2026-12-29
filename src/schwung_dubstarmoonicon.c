#define _GNU_SOURCE 1
/* schwung_dubstarmoonicon.c -- the Schwung plugin wrapper for DubStarMooniCon.
 *
 * Written against src/host/plugin_api_v1.h. The v2 struct is:
 *
 *   typedef struct plugin_api_v2 {
 *       uint32_t api_version;
 *       void* (*create_instance)(const char *module_dir, const char *json_defaults);
 *       void (*destroy_instance)(void *instance);
 *       void (*on_midi)(void *instance, const uint8_t *msg, int len, int source);
 *       void (*set_param)(void *instance, const char *key, const char *val);
 *       int  (*get_param)(void *instance, const char *key, char *buf, int buf_len);
 *       int  (*get_error)(void *instance, char *buf, int buf_len);
 *       void (*render_block)(void *instance, int16_t *out_interleaved_lr, int frames);
 *   } plugin_api_v2_t;
 *
 * TWO RULES THIS FILE FOLLOWS so the struct cannot drift:
 *   1. It does NOT restate plugin_api_v2_t -- it includes the host's header.
 *   2. It uses DESIGNATED INITIALIZERS: a misspelled field is a compile error,
 *      and an omitted field stays NULL rather than shifting the pointers after
 *      it. A positional initialiser missing one field calls the wrong function
 *      on the audio thread with no diagnostic.
 *
 * AFTERTOUCH
 *   Pad pressure arrives as polyphonic aftertouch (0xA0) from the pads, or as
 *   channel pressure (0xD0) over USB MIDI. Both are routed to
 *   suborg_set_pressure, where pressure LENGTHENS the release: at full
 *   pressure the release time is multiplied by up to 4x, so a 300 ms release
 *   becomes 1.2 s under a hard press.
 *
 * NO THREADS. Setting up the engine is a memset, a 1025 point sine table and a
 * handful of pow() calls -- tens of microseconds -- so create_instance does it
 * directly and the instance is ready, with its real defaults, before the host
 * restores a saved state into it.
 *
 * THREADING CONTRACT: every entry point can run on the SPI audio callback --
 * SCHED_FIFO 70, pinned to core 3, roughly 2370 us of slack per 128-frame
 * block. No file I/O, no allocation in the callbacks, no blocking, no logging.
 */

#include "suborg.h"
#include "suborg_meta.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stdint.h>
#include <stddef.h>

#if !defined(DSM_HOST_SIM)
#include "plugin_api_v1.h"

_Static_assert(offsetof(plugin_api_v2_t, get_error) != 0,
               "plugin_api_v2_t has no get_error field");
_Static_assert(offsetof(plugin_api_v2_t, render_block) >
               offsetof(plugin_api_v2_t, get_error),
               "plugin_api_v2_t: render_block must follow get_error");
#endif

typedef struct {
    suborg_t engine;
    float    stage[SUBORG_MAX_BLOCK];
} dsm_instance_t;

/* ---------------------------------------------------------------------------
 * The writable parameters. get_param("state") walks this table to save them
 * and set_param("state", ...) restores them.
 * ------------------------------------------------------------------------ */

typedef enum { K_LEVEL, K_WAVE, K_OCTAVE, K_DIVISOR, K_ATTACK, K_FALL,
               K_MODE, K_FENV } dsm_kind_t;

typedef struct {
    const char *key;
    dsm_kind_t  kind;
} dsm_param_t;

static const dsm_param_t dsm_params[] = {
    { "wave1", K_WAVE },       { "wave2", K_WAVE },
    { "oct1", K_OCTAVE },      { "oct2", K_OCTAVE },
    { "div1a", K_DIVISOR },    { "div1b", K_DIVISOR },
    { "div2a", K_DIVISOR },    { "div2b", K_DIVISOR },
    { "lvl1_osc", K_LEVEL },   { "lvl1_sub1", K_LEVEL },
    { "lvl1_sub2", K_LEVEL },  { "lvl2_osc", K_LEVEL },
    { "lvl2_sub1", K_LEVEL },  { "lvl2_sub2", K_LEVEL },
    { "env_attack", K_ATTACK },{ "env_decay", K_FALL },
    { "env_sustain", K_LEVEL },{ "env_release", K_FALL },
    { "cutoff", K_LEVEL },     { "resonance", K_LEVEL },
    { "filt_mode", K_MODE },   { "filt_env", K_FENV },
    { "volume", K_LEVEL },
};
#define DSM_PARAM_COUNT ((int)(sizeof(dsm_params) / sizeof(dsm_params[0])))

static const dsm_param_t *dsm_find(const char *key)
{
    for (int i = 0; i < DSM_PARAM_COUNT; i++)
        if (!strcmp(dsm_params[i].key, key)) return &dsm_params[i];
    return NULL;
}

/* The name of option i, or NULL past the end (and for plain levels). */
static const char *dsm_option(dsm_kind_t kind, int i)
{
    switch (kind) {
    case K_WAVE:    return i < SUBORG_WAVE_COUNT ? suborg_wave_names[i] : NULL;
    case K_OCTAVE:  return i < SUBORG_OCT_COUNT ? suborg_octave_names[i] : NULL;
    case K_DIVISOR: return i < SUBORG_DIVISOR_COUNT ? suborg_divisors[i].name : NULL;
    case K_ATTACK:  return i < SUBORG_ATK_COUNT ? suborg_attack_names[i] : NULL;
    case K_FALL:    return i < SUBORG_DEC_COUNT ? suborg_decay_names[i] : NULL;
    case K_MODE:    return i < SUBORG_FILTER_MODE_COUNT ? suborg_filter_mode_names[i] : NULL;
    case K_FENV:    return i < SUBORG_FENV_COUNT ? suborg_filt_env_names[i] : NULL;
    default:        return NULL;
    }
}

/* A value is a number, or -- for a list -- an option's name. Anything else is
 * ignored rather than read as zero. */
static void dsm_apply(dsm_instance_t *inst, const dsm_param_t *p, const char *val)
{
    const char *name;
    for (int i = 0; (name = dsm_option(p->kind, i)) != NULL; i++) {
        if (!strcmp(val, name)) {
            suborg_set_param(&inst->engine, p->key, (float)i);
            return;
        }
    }
    char *end;
    float v = strtof(val, &end);
    if (end == val || !isfinite(v)) return;
    if (p->kind != K_LEVEL) v = floorf(v + 0.5f);
    suborg_set_param(&inst->engine, p->key, v);
}

static int dsm_print(dsm_instance_t *inst, const dsm_param_t *p,
                     char *buf, int buf_len)
{
    const float v = suborg_get_param(&inst->engine, p->key);
    int n;
    if (p->kind == K_LEVEL)
        n = snprintf(buf, (size_t)buf_len, "%.4f", (double)v);
    else
        n = snprintf(buf, (size_t)buf_len, "%d", (int)(v + 0.5f));
    return (n < 0 || n >= buf_len) ? -1 : n;
}

/* {"wave1":0,...,"volume":0.8000} */
static int dsm_state_write(dsm_instance_t *inst, char *buf, int buf_len)
{
    int pos = 0;
    if (buf_len < 3) return -1;
    buf[pos++] = '{';
    for (int i = 0; i < DSM_PARAM_COUNT; i++) {
        int n = snprintf(buf + pos, (size_t)(buf_len - pos), "%s\"%s\":",
                         i ? "," : "", dsm_params[i].key);
        if (n < 0 || n >= buf_len - pos) return -1;
        pos += n;
        n = dsm_print(inst, &dsm_params[i], buf + pos, buf_len - pos);
        if (n < 0) return -1;
        pos += n;
    }
    if (pos + 2 > buf_len) return -1;
    buf[pos++] = '}';
    buf[pos] = '\0';
    return pos;
}

static void dsm_state_read(dsm_instance_t *inst, const char *p)
{
    while ((p = strchr(p, '"')) != NULL) {
        char key[24], val[24];
        int k = 0, v = 0;

        p++;
        while (*p && *p != '"' && k < (int)sizeof(key) - 1) key[k++] = *p++;
        key[k] = '\0';
        if (*p != '"') break;
        p++;
        while (*p == ' ') p++;
        if (*p != ':') continue;
        p++;
        while (*p == ' ') p++;
        if (*p == '"') {                        /* a quoted value */
            p++;
            while (*p && *p != '"' && v < (int)sizeof(val) - 1) val[v++] = *p++;
            if (*p != '"') break;
            p++;
        } else {
            while (*p && *p != ',' && *p != '}' && v < (int)sizeof(val) - 1)
                val[v++] = *p++;
        }
        val[v] = '\0';

        const dsm_param_t *prm = dsm_find(key);
        if (prm) dsm_apply(inst, prm, val);
    }
}

/* ---------------------------------------------------------------------------
 * v2 entry points
 * ------------------------------------------------------------------------ */

void *create_instance(const char *module_dir, const char *json_defaults)
{
    (void)module_dir;
    (void)json_defaults;

    dsm_instance_t *inst = (dsm_instance_t *)calloc(1, sizeof(*inst));
    if (!inst) return NULL;

    /* MOVE_SAMPLE_RATE is 44100. Assuming 48000 plays about a semitone and a
     * half sharp. */
    if (suborg_build_tables(&inst->engine, 44100.0, 440.0) != 0) {
        free(inst);
        return NULL;
    }
    return inst;
}

void destroy_instance(void *instance)
{
    free(instance);
}

/* on_midi sees these message shapes:
 *   0x90/0x80  note on / note off
 *   0xA0       polyphonic aftertouch -- pad pressure, per note
 *   0xD0       channel pressure      -- pad pressure, every held note
 *   0xB0 123   all notes off
 *   0xB0 120   all sound off
 *
 * Poly aftertouch carries a note number in msg[1] and the pressure in msg[2];
 * channel pressure puts the pressure in msg[1]. The pads send the first, USB
 * controllers usually the second, so both are handled. */
void on_midi(void *instance, const uint8_t *msg, int len, int source)
{
    (void)source;
    dsm_instance_t *inst = (dsm_instance_t *)instance;
    if (!inst || !msg || len < 2) return;

    const uint8_t status = msg[0] & 0xF0;
    const int note = msg[1] & 0x7F;

    if (status == 0x90 && len >= 3 && msg[2] > 0) {
        suborg_note_on(&inst->engine, note, (float)msg[2] / 127.0f);

    } else if ((status == 0x80 || status == 0x90) && len >= 3) {
        suborg_note_off(&inst->engine, note);
        suborg_set_pressure(&inst->engine, note, 0.0f);

    } else if (status == 0xA0 && len >= 3) {
        suborg_set_pressure(&inst->engine, note, (float)msg[2] / 127.0f);

    } else if (status == 0xD0) {
        suborg_set_pressure(&inst->engine, -1, (float)note / 127.0f);

    } else if (status == 0xB0 && len >= 3 && msg[1] == 123) {
        suborg_all_notes_off(&inst->engine);

    } else if (status == 0xB0 && len >= 3 && msg[1] == 120) {
        suborg_all_sound_off(&inst->engine);
    }
}

void set_param(void *instance, const char *key, const char *val)
{
    dsm_instance_t *inst = (dsm_instance_t *)instance;
    if (!inst || !key || !val) return;

    if (!strcmp(key, "state")) { dsm_state_read(inst, val); return; }

    const dsm_param_t *p = dsm_find(key);       /* read-only keys are not here */
    if (p) dsm_apply(inst, p, val);
}

int get_param(void *instance, const char *key, char *buf, int buf_len)
{
    dsm_instance_t *inst = (dsm_instance_t *)instance;
    if (!key || !buf || buf_len <= 0) return -1;
    int n;

    if (!strcmp(key, "ui_hierarchy")) {
        n = snprintf(buf, (size_t)buf_len, "%s", SUBORG_UI_HIERARCHY);
        return (n < 0 || n >= buf_len) ? -1 : n;
    }
    if (!strcmp(key, "chain_params")) {
        n = snprintf(buf, (size_t)buf_len, "%s", SUBORG_CHAIN_PARAMS);
        return (n < 0 || n >= buf_len) ? -1 : n;
    }
    if (!inst) return -1;

    if (!strcmp(key, "state")) return dsm_state_write(inst, buf, buf_len);

    const dsm_param_t *p = dsm_find(key);
    if (p) return dsm_print(inst, p, buf, buf_len);

    /* read-only status */
    if (!strcmp(key, "ready"))
        n = snprintf(buf, (size_t)buf_len, "1");
    else if (!strcmp(key, "voices") || !strcmp(key, "env_stage"))
        n = snprintf(buf, (size_t)buf_len, "%d",
                     (int)suborg_get_param(&inst->engine, key));
    else if (!strcmp(key, "env_level") || !strcmp(key, "pressure"))
        n = snprintf(buf, (size_t)buf_len, "%.4f",
                     (double)suborg_get_param(&inst->engine, key));
    else
        return -1;                              /* not a key of ours */

    return (n < 0 || n >= buf_len) ? -1 : n;
}

int get_error(void *instance, char *buf, int buf_len)
{
    (void)instance;
    if (!buf || buf_len <= 0) return -1;
    buf[0] = '\0';
    return 0;
}

/* The engine renders mono float; the host wants interleaved int16 stereo.
 * Convert and clip once, here, at the boundary. */
void render_block(void *instance, int16_t *out_lr, int frames)
{
    dsm_instance_t *inst = (dsm_instance_t *)instance;
    if (!out_lr || frames <= 0) return;

    if (!inst) {
        for (int i = 0; i < frames * 2; i++) out_lr[i] = 0;
        return;
    }

    int n = frames;
    if (n > SUBORG_MAX_BLOCK) n = SUBORG_MAX_BLOCK;

    float *mono = inst->stage;
    suborg_render(&inst->engine, mono, mono, n);

    for (int i = 0; i < n; i++) {
        float s = mono[i];
        if (s >  1.0f) s =  1.0f;
        if (s < -1.0f) s = -1.0f;
        int16_t v = (int16_t)(s * 32767.0f);
        out_lr[i * 2 + 0] = v;
        out_lr[i * 2 + 1] = v;
    }
    for (int i = n; i < frames; i++) {
        out_lr[i * 2 + 0] = 0;
        out_lr[i * 2 + 1] = 0;
    }
}

/* ---------------------------------------------------------------------------
 * Registration -- the only part that needs the host's types.
 * ------------------------------------------------------------------------ */

#if !defined(DSM_HOST_SIM)

static const plugin_api_v2_t dsm_api = {
    .api_version      = 2,
    .create_instance  = create_instance,
    .destroy_instance = destroy_instance,
    .on_midi          = on_midi,
    .set_param        = set_param,
    .get_param        = get_param,
    .get_error        = get_error,
    .render_block     = render_block,
};

plugin_api_v2_t *move_plugin_init_v2(const host_api_v1_t *host)
{
    (void)host;
    return (plugin_api_v2_t *)&dsm_api;
}

#endif /* !DSM_HOST_SIM */
