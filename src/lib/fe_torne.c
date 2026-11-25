/* fe_torne.c -- torne (CECH-ZD1) front end: terrestrial.
 *
 * SPDX-License-Identifier: MIT
 *
 * The parts: a front end at 7-bit 0x09 (16-bit register numbers, 16-bit
 * values) and a tuner at 7-bit 0x60 behind the front end's gate (8-bit
 * register numbers, 16-bit values).  Both are reached with FRQ1 I2CXFER;
 * CFW powers the front end on the first frame.
 *
 * Method, on a torne running CFW: the front end is reset at the start of
 * every tune, so for the front end every trial starts cold.  Each front-end
 * write below was taken out on its own and the TS checked (lock, TSID in
 * the PAT, TEI, continuity) on 22 ch, some also on 16 ch.  The tuner keeps
 * its registers through that reset (measured: a value written to 0x16
 * survives it), and only a replug clears them, so the tuner writes were
 * taken out on a cold tuner: after a replug, or after writing back what
 * the tuner reads at power-up.  The comment on each write says what
 * happened without it.  Received here: 16, 19, 22 and 27 ch.
 */
#include "fe_torne.h"

#include <stddef.h>

#define FRONT   TORNE_FRONT
#define TUNER   TORNE_TUNER

static int fw(fe_xfer_fn x, void *ctx, unsigned reg, unsigned v)
{
    uint8_t b[4] = { (uint8_t)(reg >> 8), (uint8_t)reg, (uint8_t)(v >> 8),
                     (uint8_t)v };
    return x(ctx, FRONT, b, 4, NULL, 0);
}

static int fr(fe_xfer_fn x, void *ctx, unsigned reg, unsigned *v)
{
    uint8_t b[2] = { (uint8_t)(reg >> 8), (uint8_t)reg }, r[2];

    if (x(ctx, FRONT, b, 2, r, 2) != 0)
        return -1;
    *v = ((unsigned)r[0] << 8) | r[1];
    return 0;
}

static int tw(fe_xfer_fn x, void *ctx, unsigned reg, unsigned v)
{
    uint8_t b[3] = { (uint8_t)reg, (uint8_t)(v >> 8), (uint8_t)v };
    return x(ctx, TUNER, b, 3, NULL, 0);
}

static int tr(fe_xfer_fn x, void *ctx, unsigned reg, unsigned *v)
{
    uint8_t b = (uint8_t)reg, r[2];

    if (x(ctx, TUNER, &b, 1, r, 2) != 0)
        return -1;
    *v = ((unsigned)r[0] << 8) | r[1];
    return 0;
}

/* --- the front end, before the tuner ------------------------------------ */

static int front_up(fe_xfer_fn x, void *ctx)
{
    /* 0x0306 = 0 and 0x0302 = 0: without either, no lock and no TS at
     * all. */
    if (fw(x, ctx, 0x0306, 0x0000) != 0 || fw(x, ctx, 0x0302, 0x0000) != 0)
        return -1;
    /* 0x0386: 0x050F, then 0x0507.  Without the 0x0507, no lock and every
     * TS packet in error.  Without the 0x050F first, the bus stopped. */
    if (fw(x, ctx, 0x0386, 0x050F) != 0 || fw(x, ctx, 0x0386, 0x0507) != 0)
        return -1;
    /* 0x0505 = 0x0045: without it the front end locks and the TMCC reads
     * fine, but no TS comes out. */
    if (fw(x, ctx, 0x0505, 0x0045) != 0)
        return -1;
    /* 0x0401 = 0xC000 opens the gate to the tuner and leaves it open:
     * without it the tuner does not ACK. */
    if (fw(x, ctx, 0x0401, 0xC000) != 0)
        return -1;
    /* 0x038B = 0 and 0x038C = 1: without either, no lock and every TS
     * packet in error. */
    if (fw(x, ctx, 0x038B, 0x0000) != 0 || fw(x, ctx, 0x038C, 0x0001) != 0)
        return -1;
    /* 0x0405 / 0x0406: the front end's pins (we take 0x0405 as the
     * direction and 0x0406 as the level; not confirmed).  Without 0x0405 =
     * 0x03D4, the tuner's search below ends at 0x7F and nothing locks.
     * Without 0x0406 = 0x0022 the tuner does not ACK: bit 5 lets it run. */
    if (fw(x, ctx, 0x0405, 0x03D4) != 0 || fw(x, ctx, 0x0406, 0x0022) != 0)
        return -1;
    return 0;
}

/* --- the tuner ------------------------------------------------------------ */

/* The tuner's set-up, taken out one at a time on a cold tuner (written back
 * to its power-up values): without 0x13, 0x3C or 0x3D, no lock (without
 * 0x3C or 0x3D every TS packet in error, even on a warm tuner).  Without
 * 0x0A, 0x10 or 0x1B, 22 ch locked but the continuity counter jumped once.
 * Written again after every reset of the front end: with the calibration
 * kept and these left out, nothing locked (on a warm tuner, without 0x3C
 * or 0x3D alone every TS packet was in error). */
static int tuner_setup(fe_xfer_fn x, void *ctx)
{
    static const uint16_t w[][2] = {
        { 0x13, 0x7C00 }, { 0x3C, 0x03FF }, { 0x3D, 0x0111 },
        { 0x0A, 0x0000 }, { 0x10, 0xDB89 }, { 0x1B, 0x00A2 },
    };
    size_t i;

    for (i = 0; i < sizeof(w) / sizeof(w[0]); i++)
        if (tw(x, ctx, w[i][0], w[i][1]) != 0)
            return -1;
    return 0;
}

/* One reading for the calibration: with 0x01 / 0x07 / 0x06 set, 0x1D read
 * with 0x1F = 7 minus 0x1D read with 0x1F = 4, twice, summed.  The size of
 * it is what the calibration makes small. */
static int cal_reading(fe_xfer_fn x, void *ctx, unsigned r01, unsigned r07,
                       unsigned r06, unsigned *out)
{
    long s = 0;
    unsigned a, b;
    int k;

    if (tw(x, ctx, 0x01, r01) != 0 || tw(x, ctx, 0x07, r07) != 0 ||
        tw(x, ctx, 0x06, r06) != 0)
        return -1;
    for (k = 0; k < 2; k++) {
        if (tw(x, ctx, 0x1F, 0x0007) != 0 || tr(x, ctx, 0x1D, &a) != 0 ||
            tw(x, ctx, 0x1F, 0x0004) != 0 || tr(x, ctx, 0x1D, &b) != 0)
            return -1;
        s += (long)a - (long)b;
    }
    *out = (unsigned)(s < 0 ? -s : s);
    return 0;
}

/* 0x06 and 0x07.  On a cold tuner both must be set: left at their power-up
 * values, nothing locks or every TS packet is in error (after a replug).
 * They are measured here rather than fixed: 0x06 in two steps (coarse,
 * then the low five bits) and 0x07 from three candidates, each picking the
 * setting with the smallest reading.  What comes out changes from one tune
 * to the next (0x06 = 0x3800..0x3843, 0x07 = 0x0C05 or 0x1405 seen on this
 * unit), and every one of them received. */
static int tuner_calibrate(fe_xfer_fn x, void *ctx)
{
    static const unsigned coarse_c[3] = { 0x00, 0x20, 0x40 };
    static const unsigned r07_c[3] = { 0x040D, 0x0C0D, 0x140D };
    unsigned coarse = 0, r07 = 0, fine = 0, best, v, i;

    /* The state the readings are taken in (the tuner tuned once before,
     * torne_init).  Without 0x24 = 0x02EB every setting reads about the
     * same (69..74), so nothing is chosen; without 0x10 = 0xD83B the
     * readings are noise.  0x14, 0x13, 0x02 and 0x23, also seen before the
     * readings, were taken out together on a just-plugged tuner and the
     * readings still made the same curve. */
    if (tw(x, ctx, 0x24, 0x02EB) != 0 || tw(x, ctx, 0x10, 0xD83B) != 0)
        return -1;

    best = ~0u;
    for (i = 0; i < 3; i++) {
        if (cal_reading(x, ctx, 0xA0D0, 0x048D, coarse_c[i], &v) != 0)
            return -1;
        if (v < best) {
            best = v;
            coarse = coarse_c[i];
        }
    }
    /* A tie goes to the later candidate. */
    best = ~0u;
    for (i = 0; i < 3; i++) {
        if (cal_reading(x, ctx, 0xA0D0, r07_c[i], coarse, &v) != 0)
            return -1;
        if (v <= best) {
            best = v;
            r07 = r07_c[i];
        }
    }
    best = ~0u;
    for (i = 0; i < 32; i++) {
        unsigned r06 = coarse | i;
        if (cal_reading(x, ctx, 0xBDD0, r07 | 0x80u, r06, &v) != 0)
            return -1;
        if (v < best) {
            best = v;
            fine = r06;
        }
    }

    /* The result.  Nothing to undo: the next tune writes 0x10 and 0x01
     * (tuner_setup, tuner_tune), and leaving out 0x01 = 0, 0x10 = 0xDB89
     * here changed nothing on a just-plugged tuner. */
    if (tw(x, ctx, 0x06, 0x3800u | fine) != 0 ||
        tw(x, ctx, 0x07, (r07 & 0xFF00u) | 0x05u) != 0)
        return -1;
    return 0;
}

static int tuner_tune(fe_xfer_fn x, void *ctx, unsigned khz)
{
    unsigned ch = (khz - TORNE_KHZ_MIN) / 6000u + 13u;
    unsigned cur = 0, bit, v;

    /* 0x15: the frequency in whole MHz.  Without it the tuner stays on the
     * last channel (asked for 16 ch after 22 ch: 22 ch's TS came out). */
    if (tw(x, ctx, 0x15, khz / 1000u) != 0)
        return -1;
    /* 0x16 = 0xFF06, 0x17 = 0x1980, 0x24 = 0x228F: without any one of them,
     * no lock (cold tuner).  Without 0x24 the search below also ends at
     * 0x7F. */
    if (tw(x, ctx, 0x16, 0xFF06) != 0 || tw(x, ctx, 0x17, 0x1980) != 0)
        return -1;
    /* 0x19: a band word.  Without it, no lock (cold tuner).  0x1C9E is the
     * value for 13..30 ch, the only range accepted. */
    if (tw(x, ctx, 0x19, 0x1C9E) != 0)
        return -1;
    /* 0x1C = 0xFF2E: after a replug, without it the search below lands
     * anywhere in 0x27..0x2A from one try to the next and nothing locks. */
    if (tw(x, ctx, 0x1C, 0xFF2E) != 0 || tw(x, ctx, 0x24, 0x228F) != 0)
        return -1;

    /* The search: 0x18's low seven bits, from the top bit down.  A bit is
     * kept when 0x1D (with 0x1F = 7) reads below 0x200 with it set.  Before
     * each step, 0x10 = 0x02B1 and 0x1E = 0x0032; without the 0x10 the
     * search ends at 0x7F and nothing locks.  Results seen: 0x40 at 16 ch,
     * 0x34 at 19 ch, 0x29 at 22 ch, 0x18 at 27 ch. */
    if (tw(x, ctx, 0x1F, 0x0007) != 0)
        return -1;
    for (bit = 0x40u; bit != 0u; bit >>= 1) {
        if (tw(x, ctx, 0x10, 0x02B1) != 0 || tw(x, ctx, 0x1E, 0x0032) != 0 ||
            tw(x, ctx, 0x18, 0xE900u | cur | bit) != 0 ||
            tr(x, ctx, 0x1D, &v) != 0)
            return -1;
        if (v < 0x200u)
            cur |= bit;
    }
    if (tw(x, ctx, 0x18, 0xE900u | cur) != 0)
        return -1;

    /* 0x09: a band word, by channel (0x000F up to 20 ch, 0x004F for 21..25,
     * 0x006F from 26; one channel received in each).  Then 0x01 = 0x8000,
     * 0x03 = 0x6008, 0x04 = 0x0001, 0x02 = 0x2A16, 0x05 = 0xABCD, 0x32 =
     * 0x1800, 0x39 = 0x0400.  Cold tuner: without 0x01, 0x04 or 0x39, no
     * lock.  0x09, 0x02, 0x03, 0x05 and 0x32 could each be left out alone,
     * but not together: the TS then had continuity jumps, and putting 0x32
     * back cured it. */
    v = ch <= 20u ? 0x000Fu : ch <= 25u ? 0x004Fu : 0x006Fu;
    if (tw(x, ctx, 0x09, v) != 0 || tw(x, ctx, 0x01, 0x8000) != 0 ||
        tw(x, ctx, 0x03, 0x6008) != 0 || tw(x, ctx, 0x04, 0x0001) != 0 ||
        tw(x, ctx, 0x02, 0x2A16) != 0 || tw(x, ctx, 0x05, 0xABCD) != 0 ||
        tw(x, ctx, 0x32, 0x1800) != 0 || tw(x, ctx, 0x39, 0x0400) != 0)
        return -1;
    return 0;
}

/* --- the front end, on the channel --------------------------------------- */

/* The front end's divider (0x0385's low byte) and the 32-bit word that goes
 * with it (0x001D / 0x001E): 363,595,085 / divider, rounded.  Dividers 17
 * to 20 all locked on 16 and 22 ch; 17 is used on every channel (16, 19,
 * 22 and 27 ch received with it). */
unsigned torne_divider(unsigned khz)
{
    (void)khz;
    return 17u;
}

uint32_t torne_nco(unsigned divider)
{
    return (uint32_t)((363595085u + divider / 2u) / divider);
}

static int front_start(fe_xfer_fn x, void *ctx, unsigned khz)
{
    unsigned n = torne_divider(khz);
    uint32_t nco = torne_nco(n);

    /* Without 0x0385, 0x001B = 0x01FE or 0x0001 = 0x1FFE: the TMCC never
     * reads valid and every TS packet is in error.  Without 0x001D: no TS
     * at all; without 0x001E: every packet in error. */
    if (fw(x, ctx, 0x0385, 0x0100u | n) != 0 ||
        fw(x, ctx, 0x001B, 0x01FE) != 0 ||
        fw(x, ctx, 0x001D, nco >> 16) != 0 ||
        fw(x, ctx, 0x001E, nco & 0xFFFFu) != 0)
        return -1;
    /* 0x0000: 0xE000, then 0x6000 (we take it as a reset of the front
     * end's receiver, then letting it run).  Without the 0xE000, every
     * packet in error; without the 0x6000, no TS. */
    if (fw(x, ctx, 0x0000, 0xE000) != 0 || fw(x, ctx, 0x0000, 0x6000) != 0 ||
        fw(x, ctx, 0x0001, 0x1FFE) != 0)
        return -1;
    return 0;
}

/* One layer's word for 0x0002 (layer A) / 0x0003 (layer B), from the TMCC:
 * modulation in bits 11..10, segments 9..6, coding rate 5..3, interleave
 * 1..0. */
unsigned torne_layer_word(unsigned rate, unsigned mod, unsigned segs,
                          unsigned interleave)
{
    return (mod & 3u) << 10 | (segs & 0xFu) << 6 | (rate & 7u) << 3 |
           (interleave & 3u);
}

/* Read the TMCC and set the front end up for it.  Layer C (0x0004) is not
 * written: no channel here has one, and leaving it out changed nothing. */
static int front_layers(fe_xfer_fn x, void *ctx)
{
    unsigned partial, r112, rate, mod, segs, il, k;

    /* 0x0112 bit 5: partial reception, from TMCC 0x01F9 bit 0; bits 5..4
     * cleared otherwise.  Without it, 22 ch (partial reception on) locked
     * with every packet in error. */
    if (fr(x, ctx, 0x01F9, &partial) != 0 || fr(x, ctx, 0x0112, &r112) != 0)
        return -1;
    if (fw(x, ctx, 0x0112, (r112 & ~0x30u) | ((partial & 1u) ? 0x20u : 0u))
        != 0)
        return -1;
    /* Layers A and B: coding rate at 0x01E1 + k, modulation at 0x01E7 + k,
     * segments at 0x01ED + k, interleave at 0x01F3 + k.  Without layer A
     * every packet is in error; without layer B only layer A's packets
     * come out. */
    for (k = 0; k < 2u; k++) {
        if (fr(x, ctx, 0x01E1 + k, &rate) != 0 ||
            fr(x, ctx, 0x01E7 + k, &mod) != 0 ||
            fr(x, ctx, 0x01ED + k, &segs) != 0 ||
            fr(x, ctx, 0x01F3 + k, &il) != 0)
            return -1;
        if (fw(x, ctx, 0x0002 + k, torne_layer_word(rate, mod, segs, il))
            != 0)
            return -1;
    }
    return 0;
}

/* --- the API ------------------------------------------------------------- */

/* The front end is reset first.  It can end up in a state that I2C
 * cannot get it out of (0x0504 reads 0x03CD, the TMCC is invalid, every TS
 * packet in error); a reset brings it back.  It also means every
 * front-end register below starts at its power-up value. */
static int front_reset(fe_xfer_fn x, fe_reset_fn rst, void *ctx)
{
    if (rst(ctx) != 0)
        return -1;
    return front_up(x, ctx);
}

int torne_init(fe_xfer_fn x, fe_reset_fn rst, void *ctx)
{
    /* The calibration is done once: the tuner keeps 0x06 / 0x07 through
     * the front end's reset (a value written to the tuner survives it), and
     * tuning again without calibrating locks.  It is most of the I2C
     * traffic (about 400 transfers, 4 s).
     *
     * The tuner is tuned once first (to 22 ch; the channel is not what
     * matters).  Just after the device is plugged in, the readings are
     * noise until the tuner has been tuned (two fixed settings read 10
     * times over 2 s: 0/19 0/0 7/0 0/0 ...; after one tune: 7/7 9/8 9/8
     * ...), and the calibration then picks whatever came first. */
    if (front_reset(x, rst, ctx) != 0 || tuner_setup(x, ctx) != 0 ||
        tuner_tune(x, ctx, 527143u) != 0 || tuner_calibrate(x, ctx) != 0)
        return -1;
    return 0;
}

int torne_tune(fe_xfer_fn x, fe_reset_fn rst, void *ctx, unsigned khz,
               struct torne_state *st)
{
    st->phase = 0;
    if (front_reset(x, rst, ctx) != 0 || tuner_setup(x, ctx) != 0 ||
        tuner_tune(x, ctx, khz) != 0 || front_start(x, ctx, khz) != 0)
        return -1;
    return 0;
}

int torne_status(fe_xfer_fn x, void *ctx, int *locked)
{
    unsigned a, b;

    /* Locked when 0x0236's low four bits are all set and 0x0238 has bit 7.
     * After a tune: 0x0236 = 0x000D and 0x0238 = 0x7F1E at first, then
     * 0x000F and bit 7 within about 300 ms on 16, 19, 22 and 27 ch.  On an
     * empty channel both stay near 0. */
    if (fr(x, ctx, 0x0236, &a) != 0 || fr(x, ctx, 0x0238, &b) != 0)
        return -1;
    *locked = (a & 0xFu) == 0xFu && (b & 0x80u) != 0;
    return 0;
}

int torne_poll(fe_xfer_fn x, void *ctx, struct torne_state *st, int *locked)
{
    unsigned v;

    *locked = 0;
    if (st->phase == 0) {
        /* 0x0504 bits 7..6 come up once the front end has the TMCC (0.6 to
         * 0.8 s after the tune).  The bits do not stay: they read 0 again
         * later, so this is only used here. */
        if (fr(x, ctx, 0x0504, &v) != 0)
            return -1;
        if ((v & 0xC0u) == 0)
            return 0;
        if (front_layers(x, ctx) != 0)
            return -1;
        st->phase = 1;
    }
    if (st->phase == 1) {
        if (torne_status(x, ctx, locked) != 0)
            return -1;
        if (!*locked)
            return 0;
        /* 0x0506 = 0x0400 turns the TS output on: without it, no TS.  Done
         * once locked: started straight after the TMCC set-up, the first
         * 800 to 1200 packets were in error. */
        if (fw(x, ctx, 0x0506, 0x0400) != 0)
            return -1;
        st->phase = 2;
    }
    return torne_status(x, ctx, locked);
}
