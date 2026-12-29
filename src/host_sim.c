/* host_sim.c -- drives the DubStarMooniCon PLUGIN the way the chain host does.
 *
 *   bash scripts/test.sh
 *
 * No Schwung checkout needed: -DDSM_HOST_SIM drops the plugin_api_v1.h
 * include. Almost everything here goes through the plugin's real entry points
 * -- MIDI in, strings in and out, int16 audio out -- and checks what a player
 * would hear, so it also exercises the string-valued set_param and the
 * buffer-filling get_param.
 */

#include "suborg.h"
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

void *create_instance(const char *module_dir, const char *json_defaults);
void  destroy_instance(void *instance);
void  on_midi(void *instance, const uint8_t *msg, int len, int source);
void  set_param(void *instance, const char *key, const char *val);
int   get_param(void *instance, const char *key, char *buf, int buf_len);
int   get_error(void *instance, char *buf, int buf_len);
void  render_block(void *instance, int16_t *out_lr, int frames);

#define SR     44100.0
#define BLOCK  SUBORG_MAX_BLOCK
#define LONG_N 16384

static int checks = 0, failures = 0;
#define CHECK(cond, ...) do { \
    checks++; \
    if (!(cond)) { failures++; printf("  FAIL: "); printf(__VA_ARGS__); printf("\n"); } \
} while (0)

/* ---------------------------------------------------------------- helpers */

static double get_f(void *h, const char *k)
{
    char b[64];
    if (get_param(h, k, b, sizeof(b)) < 0) return NAN;
    return atof(b);
}

static void set(void *h, const char *k, const char *v) { set_param(h, k, v); }

static void midi(void *h, int status, int d1, int d2)
{
    uint8_t m[3] = { (uint8_t)status, (uint8_t)d1, (uint8_t)d2 };
    on_midi(h, m, (status & 0xF0) == 0xD0 ? 2 : 3, 0);
}
static void note_on(void *h, int n)  { midi(h, 0x90, n, 100); }
static void note_off(void *h, int n) { midi(h, 0x80, n, 0); }

static void *fresh(void)
{
    void *h = create_instance(".", "{}");
    for (int i = 0; i < 2000 && get_f(h, "ready") != 1.0; i++) usleep(1000);
    return h;
}

/* A sine-wave patch with one source switched on, the filter wide open. */
static void *sine_patch(void)
{
    static const char *off[] = { "lvl1_osc", "lvl1_sub1", "lvl1_sub2",
                                 "lvl2_osc", "lvl2_sub1", "lvl2_sub2" };
    void *h = fresh();
    for (int i = 0; i < 6; i++) set(h, off[i], "0");
    set(h, "wave1", "4");
    set(h, "wave2", "4");
    set(h, "cutoff", "1");
    set(h, "env_sustain", "1");
    set(h, "env_release", "2");          /* 80 ms */
    return h;
}

static void render(void *h, int blocks)
{
    static int16_t out[BLOCK * 2];
    for (int b = 0; b < blocks; b++) render_block(h, out, BLOCK);
}

static long block_peak(void *h)
{
    static int16_t out[BLOCK * 2];
    long peak = 0;
    render_block(h, out, BLOCK);
    for (int i = 0; i < BLOCK * 2; i++)
        if (labs((long)out[i]) > peak) peak = labs((long)out[i]);
    return peak;
}

static long peak_over(void *h, int blocks)
{
    long peak = 0;
    for (int b = 0; b < blocks; b++) {
        long p = block_peak(h);
        if (p > peak) peak = p;
    }
    return peak;
}

/* Capture LONG_N samples of the left channel, Hann windowed. */
static double cap[LONG_N];
static void capture(void *h)
{
    static int16_t out[BLOCK * 2];
    int got = 0;
    while (got < LONG_N) {
        render_block(h, out, BLOCK);
        for (int i = 0; i < BLOCK && got < LONG_N; i++, got++)
            cap[got] = out[i * 2] / 32768.0 *
                       (0.5 - 0.5 * cos(2.0 * M_PI * got / (LONG_N - 1)));
    }
}

/* Amplitude of one frequency in the capture (1.0 = full scale). */
static double mag(double freq)
{
    double w = 2.0 * M_PI * freq / SR, cw = 2.0 * cos(w), s1 = 0, s2 = 0;
    for (int i = 0; i < LONG_N; i++) {
        double s0 = cap[i] + cw * s1 - s2;
        s2 = s1; s1 = s0;
    }
    return 4.0 * sqrt(fabs(s1 * s1 + s2 * s2 - cw * s1 * s2)) / LONG_N;
}

static double note_hz(int n) { return 440.0 * pow(2.0, (n - 69) / 12.0); }

/* Milliseconds from now until the output has fallen silent. */
static double ms_to_silence(void *h)
{
    int b = 0;
    while (block_peak(h) > 8 && b < 20000) b++;
    return b * BLOCK * 1000.0 / SR;
}

/* ------------------------------------------------------------------ tests */

static void test_ratios(void)
{
    printf("1. divisor table\n");
    int all = 1;
    for (int i = 0; i < SUBORG_DIVISOR_COUNT; i++) {
        unsigned t = suborg_divisors[i].div;
        if (t < 1) all = 0;
        while (t > 1 && t % 2 == 0) t /= 2;
        while (t > 1 && t % 3 == 0) t /= 3;
        if (t != 1) all = 0;
    }
    CHECK(all, "every divisor is 3-limit (only primes 2 and 3)");
}

static void test_contract(void)
{
    static char big[16384];
    printf("2. lifecycle and JSON services\n");

    void *h = create_instance(NULL, NULL);
    CHECK(h != NULL, "create_instance returns an instance");
    CHECK(get_f(h, "ready") == 1.0, "ready as soon as create_instance returns");

    int n = get_param(h, "ui_hierarchy", big, sizeof(big));
    CHECK(n > 0, "ui_hierarchy answered");
    int open = 0, close = 0;
    for (int i = 0; i < n; i++) { open += big[i] == '{'; close += big[i] == '}'; }
    CHECK(open == close, "ui_hierarchy braces balanced");
    CHECK(strstr(big, "DubStarMooniCon") != NULL, "root carries the instrument name");
    CHECK(strstr(big, "\"param\":") == NULL, "editable entries use key, not param");

    CHECK(get_param(h, "chain_params", big, sizeof(big)) > 0, "chain_params answered");
    CHECK(get_param(h, "nonsense", big, sizeof(big)) < 0, "unknown key is refused, not answered 0");
    CHECK(get_param(h, "cutoff", big, 2) < 0, "a too-small buffer is refused");

    /* every key in chain_params reads back, and writing it back keeps it */
    get_param(h, "chain_params", big, sizeof(big));
    static char params[16384];
    snprintf(params, sizeof(params), "%s", big);
    int keys = 0;
    for (const char *p = params; (p = strstr(p, "\"key\":\"")) != NULL; ) {
        p += 7;
        char k[64]; int i = 0;
        while (*p && *p != '"' && i < 63) k[i++] = *p++;
        k[i] = '\0';
        double before = get_f(h, k);
        char v[32]; snprintf(v, sizeof(v), "%.4f", before);
        set(h, k, v);
        double after = get_f(h, k);
        CHECK(!isnan(before) && fabs(after - before) < 0.001,
              "%s round-trips (%.4f -> %.4f)", k, before, after);
        keys++;
    }
    CHECK(keys >= 28, "chain_params lists every parameter (%d)", keys);
    destroy_instance(h);
}

static void test_values(void)
{
    static const struct { const char *key, *name; int index; } named[] = {
        { "wave1", "Saw", 2 },          { "oct2", "+1 Octave", 3 },
        { "div1a", "1:6 5th+Oct", 4 },  { "env_attack", "80 ms", 3 },
        { "env_decay", "1 s", 4 },      { "env_release", "2 s", 5 },
        { "filt_mode", "Highpass", 2 }, { "filt_env", "50%", 2 },
    };
    printf("3. values\n");
    void *h = fresh();
    for (unsigned i = 0; i < sizeof(named) / sizeof(named[0]); i++) {
        set(h, named[i].key, named[i].name);
        CHECK(get_f(h, named[i].key) == named[i].index,
              "%s accepts the option name \"%s\" (got %.0f)",
              named[i].key, named[i].name, get_f(h, named[i].key));
    }
    set(h, "div1a", "7");
    CHECK(get_f(h, "div1a") == 7, "divisor index 7 accepted");
    set(h, "oct1", "99");
    CHECK(get_f(h, "oct1") == 4, "octave clamps to the top");
    set(h, "oct1", "-99");
    CHECK(get_f(h, "oct1") == 0, "octave clamps to the bottom");

    set(h, "cutoff", "0.5");
    set(h, "cutoff", "nan");
    CHECK(get_f(h, "cutoff") == 0.5, "nan is ignored");
    set(h, "cutoff", "loud");
    CHECK(get_f(h, "cutoff") == 0.5, "text that is not a value is ignored");
    set(h, "cutoff", "7");
    CHECK(get_f(h, "cutoff") == 1.0, "levels clamp to 1");
    set(h, "voices", "3");
    CHECK(get_f(h, "voices") == 0, "read-only keys ignore writes");
    destroy_instance(h);
}

/* The device UI and the Remote UI may write an option by name, so every name
 * in chain_params has to be understood, not just the ones the engine prints. */
static void test_option_names(void)
{
    static char big[16384];
    void *h = fresh();
    get_param(h, "chain_params", big, sizeof(big));
    int names = 0;
    for (char *p = strstr(big, "\"key\":\""); p; ) {
        char *next = strstr(p + 1, "\"key\":\"");
        char key[32]; int i = 0;
        for (const char *q = p + 7; *q != '"' && i < 31; q++) key[i++] = *q;
        key[i] = '\0';
        char *opt = strstr(p, "\"options\":[");
        char *ro = strstr(p, "\"readonly\"");
        if (opt && (!next || opt < next) && !(ro && (!next || ro < next))) {
            const char *q = opt + 11;
            for (int index = 0; *q == '"'; index++) {
                char name[32]; int n = 0;
                for (q++; *q != '"' && n < 31; q++) name[n++] = *q;
                name[n] = '\0';
                q++; if (*q == ',') q++;
                set(h, key, "0");
                set(h, key, name);
                CHECK(get_f(h, key) == index, "%s: \"%s\" is option %d (got %.0f)",
                      key, name, index, get_f(h, key));
                names++;
            }
        }
        p = next;
    }
    CHECK(names == 81, "every option of every list was tried (%d)", names);
    destroy_instance(h);
}

static void test_state(void)
{
    static const char *keys[] = {
        "wave1", "wave2", "oct1", "oct2", "div1a", "div1b", "div2a", "div2b",
        "lvl1_osc", "lvl1_sub1", "lvl1_sub2", "lvl2_osc", "lvl2_sub1",
        "lvl2_sub2", "env_attack", "env_decay", "env_sustain", "env_release",
        "cutoff", "resonance", "filt_mode", "filt_env", "volume",
    };
    static const char *vals[] = {
        "2", "3", "1", "3", "4", "5", "6", "7",
        "0.11", "0.22", "0.33", "0.44", "0.55",
        "0.66", "5", "6", "0.35", "1",
        "0.45", "0.85", "1", "3", "0.6",
    };
    static char state[4096];
    printf("4. saved state\n");
    void *a = fresh();
    for (int i = 0; i < 23; i++) set(a, keys[i], vals[i]);
    int n = get_param(a, "state", state, sizeof(state));
    CHECK(n > 0 && state[0] == '{' && state[n - 1] == '}',
          "get state answers a JSON object (%s)", n > 0 ? state : "nothing");

    /* restored straight after create_instance, as the host does at boot */
    void *b = create_instance(".", "{}");
    set_param(b, "state", state);
    usleep(20000);
    for (int i = 0; i < 23; i++)
        CHECK(fabs(get_f(b, keys[i]) - atof(vals[i])) < 0.001,
              "%s restored (%.4f, saved %s)", keys[i], get_f(b, keys[i]), vals[i]);

    set_param(b, "state", "{\"wave1\":\"Sine\",\"cutoff\":0.2,\"bogus\":4}");
    CHECK(get_f(b, "wave1") == 4 && fabs(get_f(b, "cutoff") - 0.2) < 0.001,
          "a partial state with a name in it restores");
    set_param(b, "state", "{\"wave1\":");
    set_param(b, "state", "garbage");
    CHECK(get_f(b, "wave1") == 4, "a broken state changes nothing");
    destroy_instance(a);
    destroy_instance(b);
}

static void test_oscillators(void)
{
    printf("5. two oscillators\n");
    void *h = sine_patch();
    set(h, "lvl1_osc", "0.7");
    note_on(h, 57);
    CHECK(peak_over(h, 100) > 500, "VCO 1 sounds from the first key pressed");
    destroy_instance(h);

    h = sine_patch();
    set(h, "lvl2_osc", "0.7");
    note_on(h, 57);
    CHECK(peak_over(h, 100) > 500, "VCO 2 sounds from the first key pressed");
    destroy_instance(h);

    /* each VCO has its own octave */
    h = sine_patch();
    set(h, "volume", "0.2");                 /* keep the output stage clean */
    set(h, "lvl1_osc", "0.7");
    set(h, "oct1", "3");                     /* VCO 1 up an octave */
    set(h, "lvl2_osc", "0.7");
    set(h, "oct2", "1");                     /* VCO 2 down an octave */
    note_on(h, 57);
    render(h, 20);
    capture(h);
    CHECK(mag(440) > 0.01 && mag(110) > 0.01 && mag(220) < mag(440) / 20,
          "one key: VCO 1 at its octave and VCO 2 at its own (440 %.3f, 110 %.3f, 220 %.3f)",
          mag(440), mag(110), mag(220));
    destroy_instance(h);

    /* VCO 2 is monophonic and follows the lowest key */
    h = sine_patch();
    set(h, "lvl2_osc", "0.7");
    note_on(h, 69);
    note_on(h, 57);
    render(h, 20);
    capture(h);
    CHECK(mag(220) > 0.02 && mag(440) < 0.002,
          "VCO 2 plays the lowest key only (220 %.3f, 440 %.3f)", mag(220), mag(440));
    note_off(h, 57);
    render(h, 20);
    capture(h);
    CHECK(mag(440) > 0.02 && mag(220) < 0.002,
          "VCO 2 moves to the next key up (440 %.3f, 220 %.3f)", mag(440), mag(220));
    destroy_instance(h);
}

static void test_subharmonics(void)
{
    printf("6. subharmonic taps divide the pitch\n");
    for (int i = 0; i < SUBORG_DIVISOR_COUNT; i++) {
        for (int tap = 0; tap < 4; tap++) {
            static const char *lvl[] = { "lvl1_sub1", "lvl1_sub2", "lvl2_sub1", "lvl2_sub2" };
            static const char *sel[] = { "div1a", "div1b", "div2a", "div2b" };
            const int div = suborg_divisors[i].div;
            const double f = note_hz(81);            /* A5, 880 Hz */
            char v[12]; snprintf(v, sizeof(v), "%d", i);
            void *h = sine_patch();
            set(h, sel[tap], v);
            set(h, lvl[tap], "1");
            note_on(h, 81);
            render(h, 20);
            capture(h);
            double under = mag(f / div);
            double over = div > 1 ? mag(f * div) : 0.0;
            CHECK(under > 0.02 && over < under / 20.0,
                  "%s 1:%d sounds at %.1f Hz (%.4f), not %.0f Hz (%.4f)",
                  sel[tap], div, f / div, under, f * div, over);
            destroy_instance(h);
        }
    }
}

static void test_keys(void)
{
    printf("7. keys and voices\n");
    void *h = sine_patch();
    set(h, "lvl1_osc", "0.7");
    note_on(h, 57);
    note_on(h, 76);
    render(h, 40);
    CHECK(get_f(h, "voices") == 2, "two keys, two voices (%.0f)", get_f(h, "voices"));
    note_off(h, 76);
    render(h, 345);                              /* one second */
    capture(h);
    CHECK(mag(note_hz(76)) < 0.002 && mag(220) > 0.02,
          "lifting one note of a chord releases that note only (E %.4f, A %.4f)",
          mag(note_hz(76)), mag(220));
    CHECK(get_f(h, "voices") == 1, "one voice left (%.0f)", get_f(h, "voices"));

    note_off(h, 62);                             /* never pressed */
    render(h, 345);
    CHECK(block_peak(h) > 500, "a stray note-off leaves the held note sounding");
    CHECK(get_f(h, "env_stage") == SUBORG_ENV_SUSTAIN, "and in sustain");
    destroy_instance(h);

    h = sine_patch();
    set(h, "lvl1_osc", "0.7");
    set(h, "lvl2_osc", "0.7");
    note_on(h, 60);
    note_on(h, 60);
    render(h, 10);
    note_off(h, 60);
    CHECK(ms_to_silence(h) < 500, "the same note on twice needs one note-off");

    for (int i = 0; i < 10; i++) note_on(h, 40 + i);
    render(h, 20);
    CHECK(get_f(h, "voices") == 4, "four voices at most (%.0f)", get_f(h, "voices"));
    for (int i = 0; i < 10; i++) note_off(h, 40 + i);
    CHECK(ms_to_silence(h) < 500, "ten keys down and up leaves nothing hanging");
    render(h, 100);                             /* let the envelopes finish */
    CHECK(get_f(h, "voices") == 0, "no voices left (%.0f)", get_f(h, "voices"));
    CHECK(get_f(h, "env_stage") == SUBORG_ENV_IDLE, "envelopes idle");

    note_on(h, 50);
    midi(h, 0x90, 50, 0);
    CHECK(ms_to_silence(h) < 500, "note-on with velocity 0 is a note-off");

    note_on(h, 50); note_on(h, 57);
    render(h, 20);
    midi(h, 0xB0, 123, 0);
    CHECK(ms_to_silence(h) < 500, "all notes off releases everything");

    set(h, "env_release", "6");                  /* 4 s */
    note_on(h, 50); note_on(h, 57);
    render(h, 20);
    note_off(h, 50);
    midi(h, 0xB0, 120, 0);
    CHECK(block_peak(h) == 0, "all sound off is silent at once");
    note_on(h, 50);
    CHECK(peak_over(h, 40) > 500, "and the next note plays");
    destroy_instance(h);
}

/* Release length of one note. press is what happens while it is held. */
static double release_ms(int press)
{
    void *h = sine_patch();
    set(h, "lvl1_osc", "0.7");
    set(h, "env_release", "3");                  /* 300 ms */
    note_on(h, 60);
    render(h, 40);
    if (press == 1) midi(h, 0xA0, 60, 127);      /* poly aftertouch */
    if (press == 2) midi(h, 0xD0, 127, 0);       /* channel pressure */
    if (press == 3) midi(h, 0xA0, 61, 127);      /* another note's pad */
    render(h, 40);
    if (press == 1 || press == 4) {              /* the finger lifting */
        midi(h, 0xA0, 60, 40);
        midi(h, 0xA0, 60, 4);
    }
    if (press == 4) { midi(h, 0xA0, 60, 127); render(h, 10);
                      midi(h, 0xA0, 60, 4);   render(h, 600); }
    note_off(h, 60);
    double ms = ms_to_silence(h);
    destroy_instance(h);
    return ms;
}

static void test_aftertouch(void)
{
    printf("8. aftertouch lengthens the release\n");
    double none = release_ms(0), poly = release_ms(1), chan = release_ms(2);
    double other = release_ms(3), old = release_ms(4);
    printf("   none %.0f ms, poly %.0f, channel %.0f, another pad %.0f, long ago %.0f\n",
           none, poly, chan, other, old);
    CHECK(poly > none * 2.5, "pressing harder gives a longer tail");
    CHECK(chan > none * 2.5, "channel pressure does the same");
    CHECK(fabs(other - none) < none * 0.2, "another pad's pressure does not");
    CHECK(old < none * 1.3, "pressure eased off long before the lift does not");

    /* and it does not stick to the next note */
    void *h = sine_patch();
    set(h, "lvl1_osc", "0.7");
    set(h, "env_release", "3");
    note_on(h, 60);
    midi(h, 0xD0, 127, 0);
    render(h, 40);
    note_off(h, 60);
    ms_to_silence(h);
    note_on(h, 62);
    render(h, 40);
    note_off(h, 62);
    double next = ms_to_silence(h);
    CHECK(next < none * 1.3, "the next note has the normal release (%.0f ms)", next);
    destroy_instance(h);
}

/* Level of one harmonic of a 110 Hz saw. */
static double saw_harmonic(const char *cutoff, const char *res, const char *mode, int harmonic)
{
    void *h = sine_patch();
    set(h, "wave1", "2");
    set(h, "lvl1_osc", "0.25");
    set(h, "volume", "0.5");
    set(h, "cutoff", cutoff);
    set(h, "resonance", res);
    set(h, "filt_mode", mode);
    note_on(h, 45);
    render(h, 200);
    capture(h);
    double m = mag(110.0 * harmonic);
    destroy_instance(h);
    return m;
}

static void test_filter(void)
{
    printf("9. filter\n");
    /* cutoff 0.4955 is 660 Hz: the sixth harmonic */
    double flat = saw_harmonic("0.4955", "0", "0", 6);
    double rung = saw_harmonic("0.4955", "1", "0", 6);
    CHECK(rung > flat * 6, "resonance rings at the cutoff (%.4f -> %.4f)", flat, rung);

    double low0 = saw_harmonic("0.75", "0.25", "0", 1);
    double low1 = saw_harmonic("0.75", "1", "0", 1);
    CHECK(low1 < low0 * 2 && low1 > low0 / 2,
          "resonance leaves the bass alone (%.4f -> %.4f)", low0, low1);

    double open = saw_harmonic("1", "0.25", "0", 60);     /* 6.6 kHz */
    double half = saw_harmonic("0.5", "0.25", "0", 60);
    CHECK(open > half * 8, "cutoff opens the top (%.5f vs %.5f)", open, half);

    double lp = saw_harmonic("0.5", "0.5", "0", 1);
    double hp = saw_harmonic("0.5", "0.5", "2", 1);
    double bp = saw_harmonic("0.5", "0.5", "1", 1);
    CHECK(lp > hp * 8 && lp > bp * 2, "three different modes (LP %.4f BP %.4f HP %.4f)", lp, bp, hp);

    /* every corner of the knobs stays finite and keeps playing */
    static const char *cuts[] = { "0", "0.3", "0.6", "0.9", "1" };
    for (int c = 0; c < 5; c++)
        for (int mode = 0; mode < 3; mode++) {
            char m[12]; snprintf(m, sizeof(m), "%d", mode);
            void *h = fresh();
            set(h, "cutoff", cuts[c]);
            set(h, "resonance", "1");
            set(h, "filt_env", "4");
            set(h, "filt_mode", m);
            note_on(h, 108);
            render(h, 200);
            midi(h, 0xB0, 123, 0);
            render(h, 400);
            note_on(h, 60);
            long p = peak_over(h, 100);
            CHECK(p > 20 && p <= 32767, "cutoff %s mode %d stays sane (peak %ld)", cuts[c], mode, p);
            destroy_instance(h);
        }
}

static void test_waves(void)
{
    printf("10. waveforms\n");
    for (int wv = 0; wv < SUBORG_WAVE_COUNT; wv++) {
        char v[12]; snprintf(v, sizeof(v), "%d", wv);
        void *h = sine_patch();
        set(h, "wave1", v);
        set(h, "lvl1_osc", "0.7");
        note_on(h, 57);
        CHECK(peak_over(h, 40) > 500, "waveform %d sounds", wv);

        double sum = 0;
        static int16_t out[BLOCK * 2];
        render(h, 100);
        for (int b = 0; b < 345; b++) {
            render_block(h, out, BLOCK);
            for (int i = 0; i < BLOCK; i++) sum += out[i * 2] / 32768.0;
        }
        CHECK(fabs(sum / (345.0 * BLOCK)) < 0.003, "waveform %d carries no DC (%.5f)",
              wv, sum / (345.0 * BLOCK));
        destroy_instance(h);
    }

    /* Aliasing: the 13th harmonic of 3520 Hz would fold back to 1660 Hz. */
    for (int wv = 0; wv <= 2; wv++) {
        char v[12]; snprintf(v, sizeof(v), "%d", wv);
        void *h = sine_patch();
        set(h, "wave1", v);
        set(h, "lvl1_osc", "0.7");
        note_on(h, 105);
        render(h, 40);
        capture(h);
        double fund = mag(note_hz(105));
        double fold = mag(fabs(SR - 13 * note_hz(105)));
        CHECK(fund > 0.01 && fold < fund * 0.08,
              "waveform %d: fold-back is %.3f of the note", wv, fold / fund);
        destroy_instance(h);
    }
}

static void test_envelope_machine(void)
{
    printf("11. ADSR state machine\n");
    suborg_coeff_t co;
    suborg_env_t e;
    co.att = 0.05; co.dec = 0.05; co.rel = 0.05;
    e.level = 0.0; e.sustain = 0.7; e.stage = SUBORG_ENV_ATTACK;

    int decay = 0, sustain = 0;
    double top = 0.0;
    for (int i = 0; i < 4000; i++) {
        double lv = suborg_env_step(&e, &co);
        if (lv > top) top = lv;
        if (e.stage == SUBORG_ENV_DECAY) decay = 1;
        if (e.stage == SUBORG_ENV_SUSTAIN) sustain = 1;
    }
    CHECK(top > 0.99 && decay && sustain, "attack, decay, sustain in order");
    CHECK(fabs(e.level - 0.7) < 0.01, "sustain holds its level (%.3f)", e.level);
    e.stage = SUBORG_ENV_RELEASE;
    for (int i = 0; i < 4000 && e.stage != SUBORG_ENV_IDLE; i++) suborg_env_step(&e, &co);
    CHECK(e.stage == SUBORG_ENV_IDLE && e.level < 0.001, "release reaches silence");
}

/* Random notes, pressure and knob moves: nothing may hang or blow up. */
static void test_stress(void)
{
    static const char *keys[] = {
        "wave1", "wave2", "oct1", "oct2", "div1a", "div1b", "div2a", "div2b",
        "lvl1_osc", "lvl1_sub1", "lvl1_sub2", "lvl2_osc", "lvl2_sub1",
        "lvl2_sub2", "env_attack", "env_decay", "env_sustain", "env_release",
        "cutoff", "resonance", "filt_mode", "filt_env", "volume",
    };
    printf("12. stress\n");
    void *h = fresh();
    unsigned r = 12345;
    static int16_t out[BLOCK * 2];
    for (int b = 0; b < 40000; b++) {
        r = r * 1103515245u + 12345u;
        unsigned what = (r >> 16) % 8, x = (r >> 4) & 127, y = (r >> 8) & 127;
        if (what == 0) note_on(h, (int)x);
        else if (what == 1) note_off(h, (int)x);
        else if (what == 2) midi(h, 0xA0, (int)x, (int)y);
        else if (what == 3) {
            char v[16]; snprintf(v, sizeof(v), "%.3f", (y % 40) / 13.0 - 0.2);
            set(h, keys[x % 23], v);
        } else if (what == 4 && (r & 1023) == 0) midi(h, 0xB0, 120, 0);
        render_block(h, out, (b % 7 == 0) ? 64 : BLOCK);
    }
    midi(h, 0xB0, 123, 0);
    for (int n = 0; n < 128; n++) note_off(h, n);
    set(h, "env_release", "0");
    set(h, "volume", "0.8");
    CHECK(ms_to_silence(h) < 20000, "falls silent after all keys are up");
    set(h, "cutoff", "0.75");
    set(h, "resonance", "0.25");
    set(h, "filt_mode", "0");
    set(h, "lvl1_osc", "0.7");
    note_on(h, 60);
    CHECK(peak_over(h, 400) > 100, "still plays afterwards");
    set(h, "volume", "0");
    render(h, 1);
    CHECK(block_peak(h) == 0, "volume 0 is silent");
    destroy_instance(h);
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("DubStarMooniCon -- engine + plugin contract test\n\n");

    test_ratios();
    test_contract();
    test_values();
    test_option_names();
    test_state();
    test_oscillators();
    test_subharmonics();
    test_keys();
    test_aftertouch();
    test_filter();
    test_waves();
    test_envelope_machine();
    test_stress();

    printf("\n%s: %d checks, %d failed\n",
           failures ? "FAILED" : "PASSED", checks, failures);
    return failures ? 1 : 0;
}
