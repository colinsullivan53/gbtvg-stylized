// mp_det.h: deterministic mode: guest clock from guest work, host pacer, guest RAM hashes
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef MP_DET_H
#define MP_DET_H
#include <stdint.h>

#define MP_HASH_BLOCKS 88   // 1 MB blocks: 24 of MEM1, then 64 of MEM2

extern int mp_det;                  // 1 = guest clock from guest work (--deterministic, GBWII_DET=1)
extern uint64_t mp_det_k;           // guest ticks per lifted or HLE entry; must match on all peers
extern uint64_t mp_det_skipped;     // guest ticks jumped while no guest thread could run

int mp_arg(int argc, char **argv, int *i);
void mp_det_init(void);
// No guest thread can run: wait on the host until wall time reaches t, then jump the guest clock to t.
void mp_det_skip_to(uint64_t t);
// A busy guest: sleep while guest time is ahead of wall time.
void mp_det_pace(void);
void mp_det_retrace(uint32_t n);
void mp_det_tick(uint32_t tick);
void mp_det_report(void);

// Ranges the renderer writes back into guest RAM (EFB copies). They stay out of every hash.
void mp_hash_exclude(uint32_t addr, uint32_t len);
void mp_hash_ram(uint64_t out[MP_HASH_BLOCKS]);
// Hashes only blocks first..first+count-1 into out: netplay spreads one full hash over many ticks.
void mp_hash_blocks(uint64_t out[MP_HASH_BLOCKS], int first, int count);

#endif
