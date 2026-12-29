/* suborg.c -- DubStarMooniCon engine.
 *
 * Plain C, no host types, no file I/O, no allocation after init.
 *
 * THE OSCILLATOR
 *   A voice has an accumulator running at its note's frequency, and a count of
 *   how many times it has wrapped. Three sources are read from the pair:
 *
 *     OSC   the accumulator itself
 *     SUB 1 one cycle for every `divisor 1` cycles of the core
 *     SUB 2 the same with divisor 2
 *
 *   Because the taps are counted off the core they stay phase-locked to it --
 *   which is what makes a divider chain sound like one instrument rather than
 *   three oscillators that happen to be in tune.
 *
 * THE TWO OSCILLATORS
 *   VCO 1 is the four voices. VCO 2 is one more chain that follows the lowest
 *   key held, so the bottom of a chord stays put.
 *
 * VOICE LIFETIME
 *   note_off does NOT kill the voice. It starts that voice's release, and the
 *   voice keeps rendering until its envelope reaches IDLE.
 *
 * AFTERTOUCH
 *   Pad pressure lengthens the release: full pressure makes it four times as
 *   long. A pad's pressure falls away as the finger lifts, so what counts is
 *   the recent peak, not the very last value.
 *
 * THE FILTER
 *   A trapezoidal (zero-delay) state variable filter. It is stable at every
 *   cutoff and resonance, so the knob can use its whole range.
 *
 * WHY THE AUDIO LOOP LOOKS LIKE THIS
 *   No pow, sqrt, sin, tan, floor or fmod per sample. Every value that changes
 *   on a PARAMETER CHANGE is cached, and the sine wave is a table.
 *
 * ONE NUMBER THAT LOOKS WRONG AND IS NOT
 *   voice_gain = 1/6      one key is six signals (2 VCOs x 3 sources). Chords
 *                         go past that and lean on the soft output stage.
 */

#include "suborg.h"

#include <math.h>
#include <string.h>
#include <stdio.h>

/* ---------------------------------------------------------------------------
 * Tables
 * ------------------------------------------------------------------------ */

const suborg_divisor_t suborg_divisors[8] = {
    {  1, "1:1 Uni"        },
    {  2, "1:2 Octave"     },
    {  3, "1:3 Fifth"      },
    {  4, "1:4 2 Octave"   },
    {  6, "1:6 5th+Oct"    },
    {  8, "1:8 3 Octave"   },
    {  9, "1:9 2 Fifths"   },
    { 12, "1:12 5th+2 Oct" },
};

const char *suborg_wave_names[SUBORG_WAVE_COUNT] = {
    "Pulse", "Pulse 25", "Saw", "Triangle", "Sine",
};

const char *suborg_filter_mode_names[SUBORG_FILTER_MODE_COUNT] = {
    "Lowpass", "Bandpass", "Highpass",
};

const int suborg_octave_semitones[SUBORG_OCT_COUNT] = {
    -24, -12, 0, +12, +24,
};

const char *const suborg_octave_names[SUBORG_OCT_COUNT] = {
    "-2 Octave", "-1 Octave", "Unison", "+1 Octave", "+2 Octave",
};

/* Attack is short: an attack of four seconds is a pad, and a pad usually wants
 * a swell control, not the percussive range this instrument plays in. */
const double suborg_attack_seconds[SUBORG_ATK_COUNT] = {
    0.001, 0.005, 0.020, 0.080, 0.300, 1.0, 3.0,
};
const char *const suborg_attack_names[SUBORG_ATK_COUNT] = {
    "1 ms", "5 ms", "20 ms", "80 ms", "300 ms", "1 s", "3 s",
};

/* Decay and release share a table: both are fall times, and the useful range
 * is the same for each. */
const double suborg_decay_seconds[SUBORG_DEC_COUNT] = {
    0.005, 0.020, 0.080, 0.300, 1.0, 2.0, 4.0,
};
const char *const suborg_decay_names[SUBORG_DEC_COUNT] = {
    "5 ms", "20 ms", "80 ms", "300 ms", "1 s", "2 s", "4 s",
};

const float suborg_filt_env_amounts[SUBORG_FENV_COUNT] = {
    0.0f, 0.25f, 0.50f, 0.75f, 1.0f,
};
const char *const suborg_filt_env_names[SUBORG_FENV_COUNT] = {
    "Off", "25%", "50%", "75%", "100%",
};

const char *const suborg_env_stage_names[5] = {
    "Idle", "Attack", "Decay", "Sustain", "Release",
};

/* ---------------------------------------------------------------------------
 * Oscillator shapes
 * ------------------------------------------------------------------------ */

static double poly_blep(double t, double dt)
{
    if (dt <= 0.0) return 0.0;
    if (t < dt) {
        t /= dt;
        return t + t - t * t - 1.0;
    }
    if (t > 1.0 - dt) {
        t = (t - 1.0) / dt;
        return t * t + t + t + 1.0;
    }
    return 0.0;
}

/* Every shape has zero mean: three sum into the filter at once, so a DC term
 * would push a constant into the output. The 25% pulse is the one to check --
 * high a quarter cycle at +1 and low three quarters at -1 has a mean of -0.5,
 * so the LOW level is held at -1/3 instead: 0.25*1 + 0.75*(-1/3) = 0. */
static double wave_sample(const float *sine, uint8_t shape, double p, double dt)
{
    switch (shape) {
    case SUBORG_WAVE_PULSE: {
        double v = (p < 0.5) ? 1.0 : -1.0;
        double q = p + 0.5; if (q >= 1.0) q -= 1.0;
        v += poly_blep(p, dt);
        v -= poly_blep(q, dt);
        return v;
    }
    case SUBORG_WAVE_PULSE25: {
        double v = (p < 0.25) ? 1.0 : (-1.0 / 3.0);
        double q = p + 0.75; if (q >= 1.0) q -= 1.0;
        /* each edge is 4/3 high, two thirds of the unit step poly_blep fits */
        v += (2.0 / 3.0) * poly_blep(p, dt);
        v -= (2.0 / 3.0) * poly_blep(q, dt);
        return v;
    }
    case SUBORG_WAVE_SAW: {
        double v = 2.0 * p - 1.0;
        v -= poly_blep(p, dt);
        return v;
    }
    case SUBORG_WAVE_TRI:
        return 4.0 * fabs(p - 0.5) - 1.0;
    case SUBORG_WAVE_SINE:
    default: {
        double x = p * SUBORG_SINE_SIZE;
        int i = (int)x;
        return sine[i] + (x - i) * (sine[i + 1] - sine[i]);
    }
    }
}

/* ---------------------------------------------------------------------------
 * Envelopes
 * ------------------------------------------------------------------------ */

static double tau_coeff(double sr, double seconds)
{
    if (seconds < 1e-5) seconds = 1e-5;
    return 1.0 - exp(-1.0 / (sr * seconds));
}

static double note_to_hz(double base_hz, int note)
{
    return base_hz * pow(2.0, ((double)note - 69.0) / 12.0);
}

/* ---------------------------------------------------------------------------
 * Coefficients -- computed here, never per sample.
 * ------------------------------------------------------------------------ */

static void refresh_coeffs(suborg_t *s)
{
    const double sr = s->sample_rate;

    /* A stage targeting a level reaches ~99% of it in 5 tau, so the table's
     * seconds are divided by 5 -- the knob then reads as the time to ARRIVE. */
    s->coeff.att = tau_coeff(sr, suborg_attack_seconds[s->atk_sel] / 5.0);
    s->coeff.dec = tau_coeff(sr, suborg_decay_seconds[s->dec_sel] / 5.0);
    s->coeff.rel = tau_coeff(sr, suborg_decay_seconds[s->rel_sel] / 5.0);

    /* The knob maps to 30 Hz .. 15.4 kHz; the default, 0.85, is 6 kHz. */
    double fc = 30.0 * pow(2.0, 9.0 * s->cutoff);
    if (fc > sr * 0.45) fc = sr * 0.45;
    s->coeff.filt_g = tan(M_PI * fc / sr);

    double damp = 2.0 - 1.95 * (double)s->resonance;
    if (damp < 0.05) damp = 0.05;
    s->coeff.filt_damp = damp;
}

static void refresh_vco(suborg_t *s, int i)
{
    suborg_vco_t *o = &s->vco[i];

    o->oct_ratio = pow(2.0, suborg_octave_semitones[s->oct_sel[i]] / 12.0);

    o->div1 = suborg_divisors[s->div_sel[i][0]].div;
    o->div2 = suborg_divisors[s->div_sel[i][1]].div;
    o->inv1 = 1.0 / o->div1;
    o->inv2 = 1.0 / o->div2;
    o->scale1 = 1.0 / sqrt((double)o->div1);
    o->scale2 = 1.0 / sqrt((double)o->div2);

    o->lvl_osc  = s->lvl[i][0];
    o->lvl_sub1 = s->lvl[i][1];
    o->lvl_sub2 = s->lvl[i][2];
    o->wave     = s->wave[i];
}

/* ---------------------------------------------------------------------------
 * Init -- no allocation and nothing slow, so create_instance can call it.
 * ------------------------------------------------------------------------ */

int suborg_build_tables(suborg_t *s, double sample_rate, double base_hz)
{
    if (!s || sample_rate < 8000.0) return -1;

    memset(s, 0, sizeof(*s));
    s->sample_rate = sample_rate;
    s->base_note   = base_hz;

    for (int i = 0; i <= SUBORG_SINE_SIZE; i++)
        s->sine[i] = (float)sin(2.0 * M_PI * i / SUBORG_SINE_SIZE);
    /* pressure peaks fall away over about 150 ms */
    s->peak_decay = exp(-(double)SUBORG_MAX_BLOCK / (sample_rate * 0.15));

    for (int i = 0; i < SUBORG_VOICES; i++) s->voice[i].note = -1;
    s->low.note = -1;

    for (int i = 0; i < 2; i++) {
        s->wave[i]       = SUBORG_WAVE_PULSE;
        s->div_sel[i][0] = 2;                    /* 1:3 Fifth */
        s->div_sel[i][1] = 0;                    /* 1:1 Uni   */
        s->oct_sel[i]    = SUBORG_OCT_UNISON;
        s->lvl[i][0]     = 0.7f;
        s->lvl[i][1]     = 0.0f;
        s->lvl[i][2]     = 0.0f;
    }

    s->cutoff       = 0.85f;
    s->resonance    = 0.25f;
    s->filt_env_sel = SUBORG_FENV_OFF;
    s->filt_mode    = SUBORG_LP;

    /* Defaults chosen so a held note HOLDS, and so a released note is
     * audible: 300 ms of release is long enough to hear. */
    s->atk_sel      = SUBORG_ATK_20MS;
    s->dec_sel      = SUBORG_DEC_300MS;
    s->rel_sel      = SUBORG_DEC_300MS;
    s->env_sustain  = 0.70f;
    s->volume       = 0.8f;
    s->filt_stretch = 1.0f;

    refresh_coeffs(s);
    refresh_vco(s, 0);
    refresh_vco(s, 1);

    return 0;
}

/* ---------------------------------------------------------------------------
 * The ADSR state machine -- one sample at a time.
 *
 *   IDLE     -> ATTACK   when the gate goes high
 *   ATTACK   -> DECAY    at level > 0.999
 *   DECAY    -> SUSTAIN  at level <= sustain
 *   SUSTAIN  -> RELEASE  when the gate goes low
 *   RELEASE  -> IDLE     at level < 0.0005
 * ------------------------------------------------------------------------ */

double suborg_env_step(suborg_env_t *e, const suborg_coeff_t *c)
{
    switch (e->stage) {
    case SUBORG_ENV_ATTACK:
        e->level += c->att * (1.0 - e->level);
        if (e->level >= 0.999) { e->level = 1.0; e->stage = SUBORG_ENV_DECAY; }
        break;

    case SUBORG_ENV_DECAY:
        e->level -= c->dec * (e->level - e->sustain);
        if (e->level <= e->sustain + 0.0005) {
            e->level = e->sustain;
            e->stage = SUBORG_ENV_SUSTAIN;
        }
        break;

    case SUBORG_ENV_SUSTAIN:
        e->level = e->sustain;
        break;

    case SUBORG_ENV_RELEASE:
        e->level -= c->rel * e->level;
        if (e->level < 0.0005) { e->level = 0.0; e->stage = SUBORG_ENV_IDLE; }
        break;

    case SUBORG_ENV_IDLE:
    default:
        e->level = 0.0;
        break;
    }
    return e->level;
}

/* ---------------------------------------------------------------------------
 * Notes
 * ------------------------------------------------------------------------ */

static bool sounding(const suborg_voice_t *v)
{
    return v->env.stage != SUBORG_ENV_IDLE;
}

/* The same key again keeps its voice; then a free one; then the quietest one
 * that is already releasing; and only then the oldest key still held. */
static suborg_voice_t *pick_voice(suborg_t *s, int note)
{
    suborg_voice_t *quiet = NULL, *oldest = &s->voice[0];

    for (int i = 0; i < SUBORG_VOICES; i++)
        if (s->voice[i].note == note && sounding(&s->voice[i])) return &s->voice[i];
    for (int i = 0; i < SUBORG_VOICES; i++)
        if (!sounding(&s->voice[i])) return &s->voice[i];
    for (int i = 0; i < SUBORG_VOICES; i++) {
        suborg_voice_t *v = &s->voice[i];
        if (!v->held && (!quiet || v->env.level < quiet->env.level)) quiet = v;
        if (v->age < oldest->age) oldest = v;
    }
    return quiet ? quiet : oldest;
}

static void start_voice(suborg_t *s, suborg_voice_t *v, int note)
{
    /* A voice still ringing carries on from where it is, so there is no click. */
    if (!sounding(v)) { v->phase = 0.0; v->cycle = 0; v->env.level = 0.0; }
    v->note      = note;
    v->freq      = note_to_hz(s->base_note, note);
    v->held      = true;
    v->env.stage = SUBORG_ENV_ATTACK;
}

/* VCO 2 follows the lowest key down. */
static void follow_lowest(suborg_t *s)
{
    for (int n = 0; n < 128; n++) {
        if (!s->down[n]) continue;
        s->low.note = n;
        s->low.freq = note_to_hz(s->base_note, n);
        return;
    }
}

void suborg_note_on(suborg_t *s, int note, float vel)
{
    (void)vel;
    if (note < 0 || note > 127) return;
    if (!s->down[note]) { s->down[note] = 1; s->held_count++; }

    suborg_voice_t *v = pick_voice(s, note);
    start_voice(s, v, note);
    v->age           = ++s->note_age;
    v->pressure      = 0.0f;
    v->pressure_peak = 0.0f;

    if (!sounding(&s->low)) { s->low.phase = 0.0; s->low.cycle = 0; s->low.env.level = 0.0; }
    s->low.held      = true;
    s->low.env.stage = SUBORG_ENV_ATTACK;
    follow_lowest(s);

    s->env_filt.stage = SUBORG_ENV_ATTACK;
}

/* A note-off for a key that is not down does nothing: it must not cut the
 * notes that are. */
void suborg_note_off(suborg_t *s, int note)
{
    float stretch = 1.0f;

    if (note < 0 || note > 127 || !s->down[note]) return;
    s->down[note] = 0;
    s->held_count--;

    for (int i = 0; i < SUBORG_VOICES; i++) {
        suborg_voice_t *v = &s->voice[i];
        if (!v->held || v->note != note) continue;
        v->held      = false;
        v->stretch   = stretch = 1.0f + 3.0f * v->pressure_peak;
        v->env.stage = SUBORG_ENV_RELEASE;
        /* note is deliberately NOT cleared: the voice still needs to know
         * which note it is finishing. */
    }

    if (s->held_count > 0) {
        follow_lowest(s);
        return;
    }
    s->low.held       = false;
    s->low.stretch    = stretch;
    s->low.env.stage  = SUBORG_ENV_RELEASE;
    s->filt_stretch   = stretch;
    s->env_filt.stage = SUBORG_ENV_RELEASE;
}

/* Release every key at the plain release time: a controller that has gone
 * quiet must not leave the tails stretched by its last pressure. */
void suborg_all_notes_off(suborg_t *s)
{
    for (int i = 0; i < SUBORG_VOICES; i++)
        s->voice[i].pressure = s->voice[i].pressure_peak = 0.0f;
    for (int n = 0; n < 128; n++) suborg_note_off(s, n);
    s->pressure = 0.0f;
}

void suborg_all_sound_off(suborg_t *s)
{
    memset(s->down, 0, sizeof(s->down));
    s->held_count = 0;
    for (int i = 0; i <= SUBORG_VOICES; i++) {
        suborg_voice_t *v = (i < SUBORG_VOICES) ? &s->voice[i] : &s->low;
        v->held      = false;
        v->env.stage = SUBORG_ENV_IDLE;
        v->env.level = 0.0;
        v->note      = -1;
    }
    s->env_filt.stage = SUBORG_ENV_IDLE;
    s->env_filt.level = 0.0;
    s->svf_ic1 = s->svf_ic2 = 0.0;
    s->pressure = 0.0f;
}

/* Pad pressure. Fed from the wrapper on poly or channel aftertouch. */
void suborg_set_pressure(suborg_t *s, int note, float pressure)
{
    if (!s) return;
    if (!(pressure > 0.0f)) pressure = 0.0f;
    if (pressure > 1.0f) pressure = 1.0f;
    s->pressure = pressure;

    for (int i = 0; i < SUBORG_VOICES; i++) {
        suborg_voice_t *v = &s->voice[i];
        if (!v->held || (note >= 0 && v->note != note)) continue;
        v->pressure = pressure;
        if (pressure > v->pressure_peak) v->pressure_peak = pressure;
    }
}

/* ---------------------------------------------------------------------------
 * Render -- audio thread.
 * ------------------------------------------------------------------------ */

/* One oscillator chain: the core and its two divided taps. */
static double chain_sample(const suborg_t *s, suborg_voice_t *v,
                           const suborg_vco_t *o, double inc)
{
    v->phase += inc;
    if (v->phase >= 1.0) {
        v->phase -= 1.0;
        if (++v->cycle >= SUBORG_CYCLES) v->cycle = 0;
    }

    double acc = o->lvl_osc * wave_sample(s->sine, o->wave, v->phase, inc);
    if (o->lvl_sub1 > 0.0) {
        double p = ((v->cycle % o->div1) + v->phase) * o->inv1;
        acc += o->lvl_sub1 * o->scale1 * wave_sample(s->sine, o->wave, p, inc * o->inv1);
    }
    if (o->lvl_sub2 > 0.0) {
        double p = ((v->cycle % o->div2) + v->phase) * o->inv2;
        acc += o->lvl_sub2 * o->scale2 * wave_sample(s->sine, o->wave, p, inc * o->inv2);
    }
    return acc;
}

/* The envelope rates for one voice over this block. */
static suborg_coeff_t voice_coeffs(const suborg_t *s, float stretch)
{
    suborg_coeff_t c = s->coeff;
    if (stretch > 1.0f)
        c.rel = tau_coeff(s->sample_rate,
                          suborg_decay_seconds[s->rel_sel] * stretch / 5.0);
    return c;
}

void suborg_render(suborg_t *s, float *out_l, float *out_r, int frames)
{
    if (frames <= 0) return;
    if (frames > SUBORG_MAX_BLOCK) frames = SUBORG_MAX_BLOCK;

    /* Gather the chains that are making sound: VCO 1's voices, then VCO 2. */
    suborg_voice_t     *live[SUBORG_VOICES + 1];
    const suborg_vco_t *vco[SUBORG_VOICES + 1];
    suborg_coeff_t      rate[SUBORG_VOICES + 1];
    double              inc[SUBORG_VOICES + 1];
    int n = 0;

    for (int i = 0; i <= SUBORG_VOICES; i++) {
        suborg_voice_t *v = (i < SUBORG_VOICES) ? &s->voice[i] : &s->low;
        if (!sounding(v)) continue;
        live[n] = v;
        vco[n]  = &s->vco[i < SUBORG_VOICES ? 0 : 1];
        rate[n] = voice_coeffs(s, v->held ? 1.0f : v->stretch);
        inc[n]  = v->freq * vco[n]->oct_ratio / s->sample_rate;
        v->env.sustain = s->env_sustain;
        v->pressure_peak = (float)(v->pressure +
                            (v->pressure_peak - v->pressure) * s->peak_decay);
        n++;
    }

    const suborg_coeff_t frate =
        voice_coeffs(s, s->held_count > 0 ? 1.0f : s->filt_stretch);
    s->env_filt.sustain = s->env_sustain;

    const double g      = s->coeff.filt_g;
    const double damp   = s->coeff.filt_damp;
    const double envamt = (double)suborg_filt_env_amounts[s->filt_env_sel];
    const uint8_t mode  = s->filt_mode;
    const double vol    = (double)s->volume;
    const double gmax   = 6.3137515;          /* tan(0.45 pi)               */

    const double voice_gain = 1.0 / 6.0;

    double ic1 = s->svf_ic1;
    double ic2 = s->svf_ic2;

    double a1 = 1.0 / (1.0 + g * (g + damp));
    double a2 = g * a1;
    double a3 = g * a2;

    for (int i = 0; i < frames; i++) {
        double ef = suborg_env_step(&s->env_filt, &frate);

        double mix = 0.0;
        for (int k = 0; k < n; k++) {
            /* A releasing voice KEEPS RENDERING until its envelope is done. */
            double ev = suborg_env_step(&live[k]->env, &rate[k]);
            mix += ev * chain_sample(s, live[k], vco[k], inc[k]);
        }
        mix *= voice_gain;

        if (envamt > 0.0) {
            double gm = g * (1.0 + envamt * 4.0 * ef);
            if (gm > gmax) gm = gmax;
            a1 = 1.0 / (1.0 + gm * (gm + damp));
            a2 = gm * a1;
            a3 = gm * a2;
        }

        double v3 = mix - ic2;
        double bp = a1 * ic1 + a2 * v3;
        double lp = ic2 + a2 * ic1 + a3 * v3;
        double hp = mix - damp * bp - lp;
        ic1 = 2.0 * bp - ic1;
        ic2 = 2.0 * lp - ic2;

        double filtered;
        switch (mode) {
        case SUBORG_BP: filtered = bp; break;
        case SUBORG_HP: filtered = hp; break;
        case SUBORG_LP:
        default:        filtered = lp; break;
        }

        /* Soft saturation: x/(1+|x|) approaches 1.0 asymptotically with no
         * corner to hear. A hard clamp here IS distortion. The 0.6 puts a
         * four note chord at the default patch about as loud as it was
         * in version 1.1.6, with both oscillators now sounding. */
        double out = filtered * vol * 0.6;
        out = out / (1.0 + (out < 0.0 ? -out : out));

        out_l[i] = (float)out;
        out_r[i] = (float)out;
    }

    if (!(ic1 > -1e6 && ic1 < 1e6)) ic1 = 0.0;
    if (!(ic2 > -1e6 && ic2 < 1e6)) ic2 = 0.0;
    if (ic1 > -1e-15 && ic1 < 1e-15) ic1 = 0.0;
    if (ic2 > -1e-15 && ic2 < 1e-15) ic2 = 0.0;
    s->svf_ic1 = ic1;
    s->svf_ic2 = ic2;

    /* A voice whose release has finished is free again. */
    for (int k = 0; k < n; k++)
        if (!live[k]->held && !sounding(live[k])) live[k]->note = -1;
}

/* ---------------------------------------------------------------------------
 * Parameters
 * ------------------------------------------------------------------------ */

static int clampi(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }
static float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

int suborg_set_param(suborg_t *s, const char *key, float value)
{
    if (!s || !key || !isfinite(value)) return -1;
    value = clampf(value, -1e6f, 1e6f);

    if (!strcmp(key, "wave1"))     { s->wave[0] = (uint8_t)clampi((int)value, 0, SUBORG_WAVE_COUNT - 1); refresh_vco(s, 0); return 0; }
    if (!strcmp(key, "wave2"))     { s->wave[1] = (uint8_t)clampi((int)value, 0, SUBORG_WAVE_COUNT - 1); refresh_vco(s, 1); return 0; }
    if (!strcmp(key, "div1a"))     { s->div_sel[0][0] = (uint8_t)clampi((int)value, 0, SUBORG_DIVISOR_COUNT - 1); refresh_vco(s, 0); return 0; }
    if (!strcmp(key, "div1b"))     { s->div_sel[0][1] = (uint8_t)clampi((int)value, 0, SUBORG_DIVISOR_COUNT - 1); refresh_vco(s, 0); return 0; }
    if (!strcmp(key, "div2a"))     { s->div_sel[1][0] = (uint8_t)clampi((int)value, 0, SUBORG_DIVISOR_COUNT - 1); refresh_vco(s, 1); return 0; }
    if (!strcmp(key, "div2b"))     { s->div_sel[1][1] = (uint8_t)clampi((int)value, 0, SUBORG_DIVISOR_COUNT - 1); refresh_vco(s, 1); return 0; }
    if (!strcmp(key, "oct1"))      { s->oct_sel[0] = (uint8_t)clampi((int)value, 0, SUBORG_OCT_COUNT - 1); refresh_vco(s, 0); return 0; }
    if (!strcmp(key, "oct2"))      { s->oct_sel[1] = (uint8_t)clampi((int)value, 0, SUBORG_OCT_COUNT - 1); refresh_vco(s, 1); return 0; }
    if (!strcmp(key, "lvl1_osc"))  { s->lvl[0][0] = clampf(value, 0, 1); refresh_vco(s, 0); return 0; }
    if (!strcmp(key, "lvl1_sub1")) { s->lvl[0][1] = clampf(value, 0, 1); refresh_vco(s, 0); return 0; }
    if (!strcmp(key, "lvl1_sub2")) { s->lvl[0][2] = clampf(value, 0, 1); refresh_vco(s, 0); return 0; }
    if (!strcmp(key, "lvl2_osc"))  { s->lvl[1][0] = clampf(value, 0, 1); refresh_vco(s, 1); return 0; }
    if (!strcmp(key, "lvl2_sub1")) { s->lvl[1][1] = clampf(value, 0, 1); refresh_vco(s, 1); return 0; }
    if (!strcmp(key, "lvl2_sub2")) { s->lvl[1][2] = clampf(value, 0, 1); refresh_vco(s, 1); return 0; }

    if (!strcmp(key, "cutoff"))    { s->cutoff    = clampf(value, 0, 1); refresh_coeffs(s); return 0; }
    if (!strcmp(key, "resonance")) { s->resonance = clampf(value, 0, 1); refresh_coeffs(s); return 0; }
    if (!strcmp(key, "filt_mode")) { s->filt_mode = (uint8_t)clampi((int)value, 0, SUBORG_FILTER_MODE_COUNT - 1); return 0; }
    if (!strcmp(key, "filt_env"))  { s->filt_env_sel = (uint8_t)clampi((int)value, 0, SUBORG_FENV_COUNT - 1); refresh_coeffs(s); return 0; }

    if (!strcmp(key, "env_attack"))  { s->atk_sel = (uint8_t)clampi((int)value, 0, SUBORG_ATK_COUNT - 1); refresh_coeffs(s); return 0; }
    if (!strcmp(key, "env_decay"))   { s->dec_sel = (uint8_t)clampi((int)value, 0, SUBORG_DEC_COUNT - 1); refresh_coeffs(s); return 0; }
    if (!strcmp(key, "env_release")) { s->rel_sel = (uint8_t)clampi((int)value, 0, SUBORG_DEC_COUNT - 1); refresh_coeffs(s); return 0; }
    if (!strcmp(key, "env_sustain")) { s->env_sustain = clampf(value, 0, 1); return 0; }

    if (!strcmp(key, "volume"))    { s->volume = clampf(value, 0, 1); return 0; }

    return -1;
}

float suborg_get_param(suborg_t *s, const char *key)
{
    if (!s || !key) return 0.0f;
    if (!strcmp(key, "wave1"))     return (float)s->wave[0];
    if (!strcmp(key, "wave2"))     return (float)s->wave[1];
    if (!strcmp(key, "div1a"))     return (float)s->div_sel[0][0];
    if (!strcmp(key, "div1b"))     return (float)s->div_sel[0][1];
    if (!strcmp(key, "div2a"))     return (float)s->div_sel[1][0];
    if (!strcmp(key, "div2b"))     return (float)s->div_sel[1][1];
    if (!strcmp(key, "oct1"))      return (float)s->oct_sel[0];
    if (!strcmp(key, "oct2"))      return (float)s->oct_sel[1];
    if (!strcmp(key, "lvl1_osc"))  return s->lvl[0][0];
    if (!strcmp(key, "lvl1_sub1")) return s->lvl[0][1];
    if (!strcmp(key, "lvl1_sub2")) return s->lvl[0][2];
    if (!strcmp(key, "lvl2_osc"))  return s->lvl[1][0];
    if (!strcmp(key, "lvl2_sub1")) return s->lvl[1][1];
    if (!strcmp(key, "lvl2_sub2")) return s->lvl[1][2];
    if (!strcmp(key, "cutoff"))    return s->cutoff;
    if (!strcmp(key, "resonance")) return s->resonance;
    if (!strcmp(key, "filt_mode")) return (float)s->filt_mode;
    if (!strcmp(key, "filt_env"))  return (float)s->filt_env_sel;
    if (!strcmp(key, "env_attack"))  return (float)s->atk_sel;
    if (!strcmp(key, "env_decay"))   return (float)s->dec_sel;
    if (!strcmp(key, "env_sustain")) return s->env_sustain;
    if (!strcmp(key, "env_release")) return (float)s->rel_sel;
    if (!strcmp(key, "volume"))    return s->volume;

    /* read-only status: the envelope readouts follow the loudest voice */
    if (!strcmp(key, "env_stage") || !strcmp(key, "env_level")) {
        const suborg_env_t *e = &s->voice[0].env;
        for (int i = 1; i < SUBORG_VOICES; i++)
            if (s->voice[i].env.level > e->level) e = &s->voice[i].env;
        return !strcmp(key, "env_stage") ? (float)e->stage : (float)e->level;
    }
    if (!strcmp(key, "voices")) {
        int count = 0;
        for (int i = 0; i < SUBORG_VOICES; i++) count += sounding(&s->voice[i]);
        return (float)count;
    }
    if (!strcmp(key, "pressure"))  return s->pressure;

    return 0.0f;
}

/* ---------------------------------------------------------------------------
 * UI hierarchy -- served from the plugin, never from module.json.
 * ------------------------------------------------------------------------ */

static const char *SUBORG_HIERARCHY =
"{\"modes\":null,\"levels\":{"
  "\"root\":{"
    "\"label\":\"DubStarMooniCon\","
    "\"knobs\":[\"cutoff\",\"resonance\",\"lvl1_osc\",\"lvl1_sub1\",\"lvl1_sub2\",\"lvl2_osc\",\"env_sustain\",\"volume\"],"
    "\"params\":["
      "{\"key\":\"cutoff\",\"label\":\"Cutoff\"},"
      "{\"key\":\"resonance\",\"label\":\"Resonance\"},"
      "{\"key\":\"lvl1_osc\",\"label\":\"VCO 1\"},"
      "{\"key\":\"lvl1_sub1\",\"label\":\"Sub 1\"},"
      "{\"key\":\"lvl1_sub2\",\"label\":\"Sub 2\"},"
      "{\"key\":\"lvl2_osc\",\"label\":\"VCO 2\"},"
      "{\"key\":\"env_sustain\",\"label\":\"Sustain\"},"
      "{\"key\":\"volume\",\"label\":\"Volume\"},"
      "{\"level\":\"osc1\",\"label\":\"Osc 1\"},"
      "{\"level\":\"osc2\",\"label\":\"Osc 2\"},"
      "{\"level\":\"env\",\"label\":\"Envelope\"},"
      "{\"level\":\"filter\",\"label\":\"Filter\"},"
      "{\"level\":\"tune\",\"label\":\"Tune\"}"
    "]},"
  "\"osc1\":{\"label\":\"Osc 1\","
    "\"knobs\":[\"wave1\",\"div1a\",\"div1b\",\"oct1\",\"lvl1_osc\",\"lvl1_sub1\",\"lvl1_sub2\"],"
    "\"params\":["
      "{\"key\":\"wave1\",\"label\":\"Wave\"},"
      "{\"key\":\"div1a\",\"label\":\"Sub 1 Ratio\"},"
      "{\"key\":\"div1b\",\"label\":\"Sub 2 Ratio\"},"
      "{\"key\":\"oct1\",\"label\":\"Octave\"},"
      "{\"key\":\"lvl1_osc\",\"label\":\"VCO 1 Level\"},"
      "{\"key\":\"lvl1_sub1\",\"label\":\"Sub 1 Level\"},"
      "{\"key\":\"lvl1_sub2\",\"label\":\"Sub 2 Level\"}"
    "]},"
  "\"osc2\":{\"label\":\"Osc 2\","
    "\"knobs\":[\"wave2\",\"div2a\",\"div2b\",\"oct2\",\"lvl2_osc\",\"lvl2_sub1\",\"lvl2_sub2\"],"
    "\"params\":["
      "{\"key\":\"wave2\",\"label\":\"Wave\"},"
      "{\"key\":\"div2a\",\"label\":\"Sub 1 Ratio\"},"
      "{\"key\":\"div2b\",\"label\":\"Sub 2 Ratio\"},"
      "{\"key\":\"oct2\",\"label\":\"Octave\"},"
      "{\"key\":\"lvl2_osc\",\"label\":\"VCO 2 Level\"},"
      "{\"key\":\"lvl2_sub1\",\"label\":\"Sub 1 Level\"},"
      "{\"key\":\"lvl2_sub2\",\"label\":\"Sub 2 Level\"}"
    "]},"
  "\"env\":{\"label\":\"Envelope\","
    "\"params\":["
      "{\"key\":\"env_attack\",\"label\":\"Attack\"},"
      "{\"key\":\"env_decay\",\"label\":\"Decay\"},"
      "{\"key\":\"env_sustain\",\"label\":\"Sustain\"},"
      "{\"key\":\"env_release\",\"label\":\"Release\"},"
      "{\"key\":\"env_level\",\"label\":\"Level\"},"
      "{\"key\":\"env_stage\",\"label\":\"Stage\"}"
    "]},"
  "\"filter\":{\"label\":\"Filter\","
    "\"knobs\":[\"cutoff\",\"resonance\",\"filt_mode\",\"filt_env\",\"env_attack\",\"env_decay\",\"env_sustain\",\"env_release\"],"
    "\"params\":["
      "{\"key\":\"cutoff\",\"label\":\"Cutoff\"},"
      "{\"key\":\"resonance\",\"label\":\"Resonance\"},"
      "{\"key\":\"filt_mode\",\"label\":\"Mode\"},"
      "{\"key\":\"filt_env\",\"label\":\"Env Amount\"},"
      "{\"key\":\"env_attack\",\"label\":\"Attack\"},"
      "{\"key\":\"env_decay\",\"label\":\"Decay\"},"
      "{\"key\":\"env_sustain\",\"label\":\"Sustain\"},"
      "{\"key\":\"env_release\",\"label\":\"Release\"}"
    "]},"
  "\"tune\":{\"label\":\"Tune\","
    "\"knobs\":[\"oct1\",\"oct2\",\"volume\",\"cutoff\"],"
    "\"params\":["
      "{\"key\":\"oct1\",\"label\":\"VCO 1 Octave\"},"
      "{\"key\":\"oct2\",\"label\":\"VCO 2 Octave\"},"
      "{\"key\":\"volume\",\"label\":\"Volume\"},"
      "{\"key\":\"cutoff\",\"label\":\"Cutoff\"}"
    "]}}}";

const char *suborg_ui_hierarchy(void)
{
    return SUBORG_HIERARCHY;
}
