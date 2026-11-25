/* test_fe_torne.c -- the torne sequence against a fake bus: the reset comes
 * first, the calibration and the search pick what the fake says is best,
 * the front end gets the TMCC's layers, and the TS output comes on only
 * after lock.
 *
 * SPDX-License-Identifier: MIT
 */
/* The checks are the test: keep them in a Release build too. */
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fe_torne.h"

/* The fake front end: 16-bit registers, [rh rl vh vl] writes one,
 * [rh rl] then a 2-byte read reads one.  The fake tuner: [r vh vl] writes,
 * [r] then 2 bytes reads.  0x1D is computed: in the search (0x10 =
 * 0x02B1) it is below 0x200 while 0x18's low bits are at most `target18`;
 * otherwise it is the calibration reading, smallest at `target06` and
 * `target07`. */
struct bus {
    uint16_t front[0x10000], tuner[256];
    unsigned resets, writes_before_reset, front_writes;
    unsigned target18, target06, target07;
    int out_before_lock;
};

static unsigned cal_cost(const struct bus *b)
{
    unsigned r06 = b->tuner[0x06] & 0x7Fu, hi07 = b->tuner[0x07] & 0xFF00u;
    unsigned c = (unsigned)abs((int)r06 - (int)b->target06) * 4u;

    if (b->target07 != 0 && hi07 != b->target07)
        c += 5u;
    return c;
}

static int fake(void *ctx, unsigned addr7, const uint8_t *w, unsigned wn,
                uint8_t *r, unsigned rn)
{
    struct bus *b = ctx;

    if (b->resets == 0)
        b->writes_before_reset++;
    if (addr7 == TORNE_FRONT) {
        unsigned reg;
        assert(wn == 2 || wn == 4);
        reg = (unsigned)w[0] << 8 | w[1];
        if (wn == 4) {
            assert(rn == 0);
            b->front[reg] = (uint16_t)(w[2] << 8 | w[3]);
            b->front_writes++;
            if (reg == 0x0506 && !((b->front[0x0236] & 0xF) == 0xF &&
                                   (b->front[0x0238] & 0x80)))
                b->out_before_lock = 1;
            return 0;
        }
        assert(rn == 2);
        r[0] = (uint8_t)(b->front[reg] >> 8);
        r[1] = (uint8_t)b->front[reg];
        return 0;
    }
    assert(addr7 == TORNE_TUNER);
    assert(b->front[0x0401] == 0xC000);         /* the gate is open */
    assert(b->front[0x0406] & 0x20);            /* the tuner runs */
    if (wn == 3) {
        assert(rn == 0);
        b->tuner[w[0]] = (uint16_t)(w[1] << 8 | w[2]);
        return 0;
    }
    assert(wn == 1 && rn == 2);
    {
        unsigned v = b->tuner[w[0]];
        if (w[0] == 0x1D) {
            if (b->tuner[0x10] == 0x02B1)
                v = (b->tuner[0x18] & 0x7Fu) <= b->target18 ? 0x100u : 0x300u;
            else
                v = b->tuner[0x1F] == 7 ? 0x1000u + cal_cost(b) : 0x1000u;
        }
        r[0] = (uint8_t)(v >> 8);
        r[1] = (uint8_t)v;
    }
    return 0;
}

static int fake_reset(void *ctx)
{
    struct bus *b = ctx;

    memset(b->front, 0, sizeof(b->front));
    b->resets++;
    return 0;
}

static void tune_and_lock(struct bus *b, unsigned khz)
{
    struct torne_state st;
    int locked, i;

    if (b->resets == 0)
        assert(torne_init(fake, fake_reset, b) == 0);
    assert(torne_tune(fake, fake_reset, b, khz, &st) == 0);
    /* nothing yet: the TMCC is not in */
    assert(torne_poll(fake, b, &st, &locked) == 0 && !locked);
    assert(b->front[0x0506] == 0);
    /* the TMCC: partial reception on; A: QPSK 1 seg, B: 64QAM 12 seg */
    b->front[0x01F9] = 1;
    b->front[0x01E1] = 1; b->front[0x01E7] = 1; b->front[0x01ED] = 1;
    b->front[0x01F3] = 2;
    b->front[0x01E2] = 2; b->front[0x01E8] = 3; b->front[0x01EE] = 12;
    b->front[0x01F4] = 2;
    b->front[0x0112] = 0x0031;
    b->front[0x0504] = 0x00C0;
    assert(torne_poll(fake, b, &st, &locked) == 0 && !locked);
    assert(b->front[0x0002] == torne_layer_word(1, 1, 1, 2));
    assert(b->front[0x0003] == torne_layer_word(2, 3, 12, 2));
    assert(b->front[0x0004] == 0);
    assert(b->front[0x0112] == 0x0021);
    /* lock: 0x0236 low nibble F and 0x0238 bit 7 */
    b->front[0x0236] = 0x000D; b->front[0x0238] = 0x7F1E;
    for (i = 0; i < 3; i++)
        assert(torne_poll(fake, b, &st, &locked) == 0 && !locked);
    b->front[0x0236] = 0x000F; b->front[0x0238] = 0x7F9E;
    assert(torne_poll(fake, b, &st, &locked) == 0 && locked);
    assert(b->front[0x0506] == 0x0400 && !b->out_before_lock);
    assert(torne_status(fake, b, &locked) == 0 && locked);
}

int main(void)
{
    static struct bus b;
    int locked;

    /* the layer word: modulation 11..10, segments 9..6, rate 5..3, il 1..0 */
    assert(torne_layer_word(2, 3, 12, 2) == (3u << 10 | 12u << 6 | 2u << 3 | 2u));
    assert(torne_layer_word(7, 7, 0x1F, 7) == 0x0FFBu);
    /* the divider and its word */
    assert(torne_divider(557143u) == 17u);
    assert(torne_nco(17u) == 0x01465AAAu);
    assert(torne_nco(19u) == 19136583u);

    /* 22 ch */
    memset(&b, 0, sizeof(b));
    b.target18 = 0x29; b.target06 = 0x23; b.target07 = 0x0C00;
    tune_and_lock(&b, 527143u);
    assert(b.resets == 2 && b.writes_before_reset == 0);
    assert(b.front[0x0306] == 0 && b.front[0x0302] == 0);
    assert(b.front[0x0386] == 0x0507 && b.front[0x0505] == 0x0045);
    assert(b.front[0x038C] == 0x0001 && b.front[0x0405] == 0x03D4);
    assert(b.front[0x0406] == 0x0022);
    assert(b.front[0x0385] == 0x0111 && b.front[0x001B] == 0x01FE);
    assert(b.front[0x001D] == 0x0146 && b.front[0x001E] == 0x5AAA);
    assert(b.front[0x0000] == 0x6000 && b.front[0x0001] == 0x1FFE);
    assert(b.tuner[0x15] == 527);
    assert(b.tuner[0x18] == (0xE900 | 0x29));
    assert(b.tuner[0x06] == 0x3823 && b.tuner[0x07] == 0x0C05);
    assert(b.tuner[0x09] == 0x004F && b.tuner[0x19] == 0x1C9E);
    assert(b.tuner[0x1C] == 0xFF2E && b.tuner[0x24] == 0x228F);
    assert(b.tuner[0x01] == 0x8000 && b.tuner[0x39] == 0x0400);
    assert(b.tuner[0x13] == 0x7C00 && b.tuner[0x3C] == 0x03FF &&
           b.tuner[0x3D] == 0x0111);

    /* 16 ch on the same bus: the front end is reset again, the tuner is
     * not calibrated again, the search follows */
    b.target18 = 0x40; b.target06 = 0x41;
    tune_and_lock(&b, 491143u);
    assert(b.resets == 3);
    assert(b.tuner[0x15] == 491 && b.tuner[0x18] == (0xE900 | 0x40));
    assert(b.tuner[0x06] == 0x3823 && b.tuner[0x07] == 0x0C05);
    assert(b.tuner[0x09] == 0x000F);

    /* a new device: calibrated again; 0x07 ties go to the last candidate */
    memset(&b, 0, sizeof(b));
    b.target18 = 0x40; b.target06 = 0x41; b.target07 = 0;
    tune_and_lock(&b, 491143u);
    assert(b.resets == 2 && b.writes_before_reset == 0);
    assert(b.tuner[0x06] == 0x3841 && b.tuner[0x07] == 0x1405);

    /* 27 ch: the third band word */
    b.target18 = 0x18;
    tune_and_lock(&b, 557143u);
    assert(b.tuner[0x09] == 0x006F && b.tuner[0x18] == (0xE900 | 0x18));

    /* an empty channel: nothing */
    b.front[0x0236] = 0; b.front[0x0238] = 0x2000;
    assert(torne_status(fake, &b, &locked) == 0 && !locked);

    printf("test_fe_torne: ok\n");
    return 0;
}
