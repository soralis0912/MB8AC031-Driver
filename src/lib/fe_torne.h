/* fe_torne.h -- torne (CECH-ZD1) front end (terrestrial), tuned by the host.
 *
 * SPDX-License-Identifier: MIT
 *
 * Every write here was kept because taking it out changed something on a
 * real torne with CFW (no lock, TS in error, no TS, or the wrong channel).
 * fe_torne.c says, write by write, what was seen.
 */
#ifndef MB8_FE_TORNE_H
#define MB8_FE_TORNE_H

#include <stdint.h>

#include "fe.h"

#define TORNE_FRONT     0x09u   /* 7-bit, 16-bit registers                */
#define TORNE_TUNER     0x60u   /* 7-bit, behind the front's gate         */
/* UHF 13..30.  Received here: 16, 19, 22 and 27.  The band words of the
 * tuner (0x09, 0x19) have only been seen working below 31 ch. */
#define TORNE_KHZ_MIN   473143u
#define TORNE_KHZ_MAX   575143u

/* Reset the front end (FRQ1 I2CXFER with the reset bit).  0 ok. */
typedef int (*fe_reset_fn)(void *ctx);

/* What the poll carries from one call to the next. */
struct torne_state {
    int phase;                  /* 0 wait for TMCC, 1 wait for lock, 2 on */
};

/* Once after the device comes up: resets the front end, sets the tuner up
 * and calibrates it.  0 ok, -1 the bus failed. */
int torne_init(fe_xfer_fn x, fe_reset_fn rst, void *ctx);

/* Tune to `khz`.  Resets the front end, sets it up, tunes the tuner and
 * starts the front end on the new channel.  Then call torne_poll until it
 * says locked.  0 ok, -1 the bus failed. */
int torne_tune(fe_xfer_fn x, fe_reset_fn rst, void *ctx, unsigned khz,
               struct torne_state *st);

/* One step after torne_tune: sets the front end up from the TMCC once it
 * is read, then turns the TS output on once the front end is locked.
 * *locked = 1 when the TS is on.  0 ok, -1 the bus failed. */
int torne_poll(fe_xfer_fn x, void *ctx, struct torne_state *st,
               int *locked);

/* Lock (1/0).  No C/N: not worked out on this front end.  0 ok, -1 the
 * bus failed. */
int torne_status(fe_xfer_fn x, void *ctx, int *locked);

/* Exposed for the tests. */
unsigned torne_divider(unsigned khz);
uint32_t torne_nco(unsigned divider);
unsigned torne_layer_word(unsigned rate, unsigned mod, unsigned segs,
                          unsigned interleave);

#endif
