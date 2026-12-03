/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * athp.h - what main.c, recv.c and xmit.c share about the hardware layer (src/hal).
 * Only files compiled with the hardware layer's headers include it.
 */
#ifndef ATH_ATHP_H
#define ATH_ATHP_H

#include "hw.h"
#include "hw-ops.h"
#include "ar9003_mac.h"
#include "ar9003_eeprom.h"
#include "ath.h"
#include "drv.h"

extern struct ath_hw g_ah;
#define AH        (&g_ah)
#define COMMON    (&g_ah.common)

bool ath_hw_set_keycache_entry(struct ath_common *common, u16 entry, const struct ath_keyval *k, const u8 *mac);

extern USHORT g_in_reset;            /* a hardware reset is in progress: the ISR keeps away        */
extern ULONG  g_rfilt;               /* receive filter in use                                     */

/* recv.c */
#define RXBUF_SIZE   4096U          /* status (48 bytes) + an MPDU or an A-MSDU of up to 3839 bytes */
void rx_set_filter(ULONG rfilt);

/* xmit.c */
extern int g_txq;                    /* hardware queue number of the one data queue (BE)          */

/* sta.c (frames to the station layer at service time) */
extern USHORT g_scan_probes;

#endif
