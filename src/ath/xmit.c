/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * xmit.c - transmit with the AR9003 "EDMA" transmit FIFO and status ring (ath9k/xmit.c for EDMA
 * chips), and a small rate control.
 *
 * One hardware queue (best effort) carries everything. Each frame is copied into a buffer that
 * starts with its descriptor (struct ar9003_txc, written by the hardware layer) and goes into the
 * queue's 8-entry FIFO as a chain of one; frames beyond 8 wait in software and go in as entries
 * free up. Completions come in order through the transmit status ring (ath9k_hw_txprocdesc).
 * No aggregation: frames go one by one, acknowledged, with four rate series for retries.
 *
 * Rate control: the access point's rates form a ladder (its MCS 0-7 on an HT link, otherwise
 * its legacy rates); the first series uses the current step, the next two the steps below, the
 * last the lowest. Ten clean first-series successes step up, two failures step down.
 */
#include "athp.h"

#define NTXBUF          32
#define TXFIFO_DEPTH    8                    /* ATH_TXFIFO_DEPTH                                */
#define TXS_RING        64                   /* status entries (power of two)                  */
#define TXB_DESC        128                  /* descriptor area at the start of each buffer     */
#define TXB_DATA        2432                 /* largest frame: 2304 + headers + CCMP            */

typedef struct TXB {
   DMA     d;
   USHORT  len;                              /* bytes in the buffer (header pad included)     */
   USHORT  flags;
   UCHAR   ladder;                           /* rate step used for series 0 (data frames)     */
   UCHAR   rc;                               /* counts for rate control                       */
   struct TXB *next;
} TXB;

static TXB    g_txb[NTXBUF];
static TXB   *g_free, *g_pend_h, *g_pend_t;  /* free list, frames waiting for a FIFO entry    */
static TXB   *g_fifo[TXFIFO_DEPTH];
static USHORT g_fifo_h, g_fifo_t, g_fifo_n;
static DMA    g_txs;
static USHORT g_tx_alloced, g_tx_lock, g_txq_made;
int           g_txq = -1;

ULONG  g_tx_ok, g_tx_xretry, g_tx_err, g_tx_full, g_tx_queued, g_tx_compl;
USHORT g_tx_pending, g_tx_inhw, g_tx_rate_idx;
ULONG  g_tx_series[4];
static USHORT g_keyix = 0xFFFF;
UCHAR  g_erp_prot, g_short_pre;

/* ---- rates --------------------------------------------------------------------------------- */
typedef struct { USHORT kbps; UCHAR hw, hw_short, cck, rate500k; } LRATE;
static const LRATE g_lr[12] = {              /* Linux ath9k_legacy_rates, 2.4 GHz              */
   { 1000,  0x1b, 0x00, 1,   2 }, { 2000,  0x1a, 0x04, 1,   4 }, { 5500,  0x19, 0x04, 1,  11 },
   { 11000, 0x18, 0x04, 1,  22 }, { 6000,  0x0b, 0x00, 0,  12 }, { 9000,  0x0f, 0x00, 0,  18 },
   { 12000, 0x0a, 0x00, 0,  24 }, { 18000, 0x0e, 0x00, 0,  36 }, { 24000, 0x09, 0x00, 0,  48 },
   { 36000, 0x0d, 0x00, 0,  72 }, { 48000, 0x08, 0x00, 0,  96 }, { 54000, 0x0c, 0x00, 0, 108 }
};
static const USHORT g_ht_kbps[8] = { 6500, 13000, 19500, 26000, 39000, 52000, 58500, 65000 };
static const USHORT g_bps20[8] = { 26, 52, 78, 104, 156, 208, 234, 260 };

static UCHAR  g_ladder[12];                  /* legacy rate indexes or MCS, slowest first       */
static USHORT g_nladder, g_ht;
static USHORT g_step, g_succ, g_fail, g_probing;
static UCHAR  g_low = 0;                     /* legacy index of the lowest basic rate           */

static USHORT cur_kbps(USHORT step)
{
   return g_ht ? g_ht_kbps[g_ladder[step]] : g_lr[g_ladder[step]].kbps;
}

char *tx_rate_name(void)
{
   static char s[16];
   USHORT k = g_nladder ? cur_kbps(g_step) : 1000, n = 0, v = k / 1000;

   if (g_ht) { s[n++] = 'M'; s[n++] = 'C'; s[n++] = 'S'; s[n++] = (char)('0' + g_ladder[g_step]); s[n++] = ' '; }
   if (v >= 10) s[n++] = (char)('0' + v / 10);
   s[n++] = (char)('0' + v % 10);
   if (k % 1000) { s[n++] = '.'; s[n++] = (char)('0' + (k % 1000) / 100); }
   s[n++] = 'M'; s[n] = 0;
   return s;
}

void tx_rates_reset(void)
{
   g_nladder = 1;
   g_ladder[0] = 0;
   g_ht = 0;
   g_step = 0;
   g_low = 0;
   g_succ = g_fail = g_probing = 0;
   g_erp_prot = 0;
   g_short_pre = 0;
   g_tx_rate_idx = 0;
}

/* rates: the AP's supported/extended rates (500 kb/s units, 0x80 = basic); mcs: its HT MCS set
 * (rx mask byte 0), or NULL for a legacy link */
void tx_rates_set(UCHAR *rates, USHORT n, UCHAR ht, UCHAR *mcs)
{
   USHORT i, k, have[12];
   USHORT low_kbps = 0xFFFF;

   tx_rates_reset();
   memset(have, 0, sizeof(have));
   for (i = 0; i < n; i++)
      for (k = 0; k < 12; k++)
         if ((rates[i] & 0x7F) == g_lr[k].rate500k) {
            have[k] = 1;
            if ((rates[i] & 0x80) && g_lr[k].kbps < low_kbps) {
               low_kbps = g_lr[k].kbps;
               g_low = (UCHAR)k;
            }
         }
   if (low_kbps == 0xFFFF)
      g_low = have[0] ? 0 : 4;
   if (ht && mcs && (mcs[0] & 1)) {
      g_ht = 1;
      g_nladder = 0;
      for (i = 0; i < 8; i++)
         if (mcs[0] & (1 << i))
            g_ladder[g_nladder++] = (UCHAR)i;
   } else {
      static const UCHAR order[12] = { 0, 1, 2, 4, 5, 3, 6, 7, 8, 9, 10, 11 };   /* by speed */

      g_nladder = 0;
      for (i = 0; i < 12; i++)
         if (have[order[i]])
            g_ladder[g_nladder++] = order[i];
      if (!g_nladder) {
         g_ladder[0] = 0;
         g_nladder = 1;
      }
   }
   g_step = (USHORT)(g_nladder > 4 ? g_nladder - 3 : g_nladder - 1);   /* start fairly high       */
   g_tx_rate_idx = g_step;
}

static void rc_update(TXB *b, struct ath_tx_status *ts)
{
   if (!(b->flags & 0x8000) || b->ladder != g_step)
      return;                                /* not a data frame, or sent before a change      */
   if (!(ts->ts_status & ATH9K_TXERR_MASK) && ts->ts_rateindex == 0) {
      g_fail = 0;
      g_probing = 0;
      if (++g_succ >= 10 && g_step + 1 < g_nladder) {
         g_step++;
         g_succ = 0;
         g_probing = 1;                      /* one failure at the new step steps back         */
      }
   } else {
      g_succ = 0;
      if ((++g_fail >= 2 || g_probing) && g_step > 0) {
         g_step--;
         g_fail = 0;
         g_probing = 0;
      }
   }
   g_tx_rate_idx = g_step;
}

/* ath_pkt_duration (20 MHz, long GI) */
static u32 ht_duration(UCHAR mcs, USHORT pktlen)
{
   u32 nbits = ((u32)pktlen << 3) + 22, nsymbits = g_bps20[mcs & 7];
   u32 nsym = (nbits + nsymbits - 1) / nsymbits;

   return (nsym << 2) + 8 + 8 + 4 + 8 + 4 + 4 * 1;
}

static void set_legacy(struct ath9k_11n_rate_series *s, UCHAR k, USHORT pktlen, UCHAR tries)
{
   bool sp = (g_short_pre && g_lr[k].hw_short) ? true : false;

   s->Tries = tries;
   s->Rate = g_lr[k].hw | (sp ? g_lr[k].hw_short : 0);
   s->ChSel = AH->txchainmask;
   s->RateFlags = 0;
   s->PktDuration = ath9k_hw_computetxtime(AH, g_lr[k].cck ? WLAN_RC_PHY_CCK : WLAN_RC_PHY_OFDM,
                                           g_lr[k].kbps, pktlen, k, sp);
}

static void set_ht(struct ath9k_11n_rate_series *s, UCHAR mcs, USHORT pktlen, UCHAR tries)
{
   s->Tries = tries;
   s->Rate = 0x80 | mcs;
   s->ChSel = AH->txchainmask;
   s->RateFlags = 0;
   s->PktDuration = ht_duration(mcs, pktlen);
}

/* ath_buf_set_rate for one frame */
static void set_rates(struct ath_tx_info *info, TXB *b, USHORT pktlen)
{
   USHORT i;
   int ofdm = 0;

   memset(info->rates, 0, sizeof(info->rates));
   if ((b->flags & (TXF_LOWRATE | TXF_NOACK)) || !g_nladder) {
      set_legacy(&info->rates[0], g_low, pktlen, (UCHAR)((b->flags & TXF_NOACK) ? 1 : 4));
      ofdm = !g_lr[g_low].cck;
   } else {
      USHORT s = g_step;

      b->ladder = (UCHAR)s;
      for (i = 0; i < 3; i++) {
         if (g_ht)
            set_ht(&info->rates[i], g_ladder[s], pktlen, (UCHAR)(i ? 2 : 3));
         else
            set_legacy(&info->rates[i], g_ladder[s], pktlen, (UCHAR)(i ? 2 : 3));
         if (g_ht || !g_lr[g_ladder[s]].cck)
            ofdm = 1;
         if (s == 0)
            break;
         s--;
      }
      if (i == 3) {                          /* fourth series: the lowest basic rate           */
         set_legacy(&info->rates[3], g_low, pktlen, 3);
      }
   }
   for (i = 0; i < 4; i++)
      info->txpower[i] = MAX_RATE_POWER;    /* no per-rate power control (tpc off, as Linux)  */
   if (ofdm && g_erp_prot) {                /* 11b stations around: CTS-to-self first          */
      info->flags |= ATH9K_TXDESC_CTSENA;
      info->rtscts_rate = g_lr[0].hw;
      for (i = 0; i < 4; i++)
         if (info->rates[i].Tries)
            info->rates[i].RateFlags |= ATH9K_RATESERIES_RTS_CTS;
   }
}

/* ---- buffers and the queue ------------------------------------------------------------------ */
int tx_alloc(void)
{
   USHORT i;

   g_txq_made = 0;                           /* struct ath_hw was cleared by ath_up            */
   g_txq = -1;
   if (!g_tx_alloced && dma_get_al((USHORT)(TXS_RING * AH->caps.txs_len), 64, &g_txs))
      return -1;
   ath9k_hw_setup_statusring(AH, g_txs.va, g_txs.phys, TXS_RING);
   tx_rates_reset();
   if (g_tx_alloced)
      return 0;
   g_free = NULL;
   for (i = 0; i < NTXBUF; i++) {
      if (dma_get_al(TXB_DESC + TXB_DATA, 64, &g_txb[i].d))
         return -1;
      g_txb[i].next = g_free;
      g_free = &g_txb[i];
   }
   tx_rates_reset();
   g_tx_alloced = 1;
   return 0;
}

static USHORT tx_lock(void)
{
   USHORT fl = rt_irq_save();

   rt_lock_acquire(&g_tx_lock, (USHORT)(rt_cpu_id() + 1));
   return fl;
}

static void tx_unlock(USHORT fl)
{
   rt_lock_release(&g_tx_lock);
   rt_irq_restore(fl);
}

/* After every hardware reset (which also resets the queues and the status ring). */
void tx_setup_queue(void)
{
   if (!g_txq_made) {
      struct ath9k_tx_queue_info qi;

      memset(&qi, 0, sizeof(qi));
      qi.tqi_subtype = ATH_TXQ_AC_BE;
      qi.tqi_aifs = ATH9K_TXQ_USEDEFAULT;
      qi.tqi_cwmin = ATH9K_TXQ_USEDEFAULT;
      qi.tqi_cwmax = ATH9K_TXQ_USEDEFAULT;
      qi.tqi_qflags = TXQ_FLAG_TXINT_ENABLE;
      g_txq = ath9k_hw_setuptxqueue(AH, ATH9K_TX_QUEUE_DATA, &qi);
      if (g_txq < 0) {
         qc_err("no transmit queue", 0UL);
         return;
      }
      ath9k_hw_resettxqueue(AH, (u32)g_txq);
      g_txq_made = 1;
   }
}

static void push_fifo(void)                   /* under tx_lock                                  */
{
   while (g_pend_h && g_fifo_n < TXFIFO_DEPTH && g_txq >= 0 && !g_in_reset) {
      TXB *b = g_pend_h;

      g_pend_h = b->next;
      if (!g_pend_h)
         g_pend_t = NULL;
      b->next = NULL;
      g_fifo[g_fifo_h] = b;
      g_fifo_h = (USHORT)((g_fifo_h + 1) % TXFIFO_DEPTH);
      g_fifo_n++;
      g_tx_pending--;
      g_tx_inhw++;
      ath9k_hw_puttxbuf(AH, (u32)g_txq, b->d.phys);
   }
}

/* ath_drain_all_txq: stop the queue, give every buffer back */
void tx_drain(void)
{
   USHORT fl;

   if (g_hw_ready)
      ath9k_hw_abort_tx_dma(AH);
   fl = tx_lock();
   while (g_fifo_n) {
      TXB *b = g_fifo[g_fifo_t];

      g_fifo_t = (USHORT)((g_fifo_t + 1) % TXFIFO_DEPTH);
      g_fifo_n--;
      b->next = g_free;
      g_free = b;
      g_tx_err++;
   }
   g_fifo_h = g_fifo_t = 0;
   g_tx_inhw = 0;
   while (g_pend_h) {                        /* frames not yet given wait for the new channel? no: */
      TXB *b = g_pend_h;                     /* a reset means a new channel or a broken chip      */

      g_pend_h = b->next;
      b->next = g_free;
      g_free = b;
      g_tx_err++;
   }
   g_pend_t = NULL;
   g_tx_pending = 0;
   tx_unlock(fl);
}

void tx_key_set(USHORT keyix)
{
   g_keyix = keyix;
}

/* f: complete 802.11 frame (no FCS; with an 8-byte CCMP header when TXF_PROTECT).
 * 0 = queued, -2 = no buffer (try again), -1 = cannot send. Any context. */
int tx_frame(UCHAR *f, USHORT len, USHORT flags)
{
   struct ath_tx_info info;
   USHORT fl, hdrlen, pad, fc, pktlen;
   TXB   *b;
   UCHAR *d;

   if (!g_hw_ready || g_txq < 0)
      return -1;
   if (len < 24 || len + 4 > TXB_DATA)
      return -1;
   if ((flags & TXF_PROTECT) && g_keyix == 0xFFFF)
      return -1;
   fl = tx_lock();
   b = g_free;
   if (b)
      g_free = b->next;
   tx_unlock(fl);
   if (!b) {
      g_tx_full++;
      return -2;
   }

   fc = (USHORT)(f[0] | (f[1] << 8));
   hdrlen = 24;
   if (((fc >> 2) & 3) == 2 && (fc & 0x0080))
      hdrlen = 26;                           /* QoS data                                       */
   pad = (USHORT)(hdrlen & 3);
   d = b->d.va + TXB_DESC;
   memcpy(d, f, hdrlen);                     /* the hardware wants the header padded to 4 bytes */
   if (pad)
      memset(d + hdrlen, 0, pad);
   memcpy(d + hdrlen + pad, f + hdrlen, len - hdrlen);
   b->len = (USHORT)(len + pad);
   b->flags = flags;
   if (((fc >> 2) & 3) == 2 && !(flags & (TXF_LOWRATE | TXF_NOACK)))
      b->flags |= 0x8000;                    /* data: feeds rate control                       */
   pktlen = (USHORT)(len + FCS_LEN + ((flags & TXF_PROTECT) ? 8 : 0));

   memset(&info, 0, sizeof(info));
   info.qcu = (u8)g_txq;
   info.is_first = true;
   info.is_last = true;
   info.aggr = AGGR_BUF_NONE;
   info.link = 0;
   info.pkt_len = pktlen;
   info.flags = ATH9K_TXDESC_INTREQ | ATH9K_TXDESC_CLRDMASK;
   if (flags & TXF_NOACK)
      info.flags |= ATH9K_TXDESC_NOACK;
   info.buf_addr[0] = b->d.phys + TXB_DESC;
   info.buf_len[0] = b->len;
   info.dur_update = true;
   info.type = ATH9K_PKT_TYPE_NORMAL;
   if (flags & TXF_PROTECT) {
      info.keytype = ATH9K_KEY_TYPE_AES;
      info.keyix = (u8)g_keyix;
   } else {
      info.keytype = ATH9K_KEY_TYPE_CLEAR;
      info.keyix = ATH9K_TXKEYIX_INVALID;
   }
   set_rates(&info, b, pktlen);
   ath9k_hw_set_txdesc(AH, b->d.va, &info);

   fl = tx_lock();
   b->next = NULL;
   if (g_pend_t)
      g_pend_t->next = b;
   else
      g_pend_h = b;
   g_pend_t = b;
   g_tx_pending++;
   g_tx_queued++;
   push_fifo();
   tx_unlock(fl);
   return 0;
}

/* ath_tx_edma_tasklet */
void tx_tasklet(void)
{
   struct ath_tx_status ts;
   USHORT fl, guard = TXS_RING;

   if (!g_tx_alloced || g_in_reset)
      return;
   while (guard--) {
      TXB *b;
      int  st;

      memset(&ts, 0, sizeof(ts));
      fl = tx_lock();
      st = ath9k_hw_txprocdesc(AH, NULL, &ts);
      if (st == -EINPROGRESS || st == -EIO) {
         tx_unlock(fl);
         break;
      }
      if ((int)ts.qid != g_txq || !g_fifo_n) {
         tx_unlock(fl);
         continue;
      }
      b = g_fifo[g_fifo_t];
      g_fifo_t = (USHORT)((g_fifo_t + 1) % TXFIFO_DEPTH);
      g_fifo_n--;
      g_tx_inhw--;
      g_tx_compl++;
      if (ts.ts_status & ATH9K_TXERR_XRETRY)
         g_tx_xretry++;
      else if (ts.ts_status & ATH9K_TXERR_MASK)
         g_tx_err++;
      else
         g_tx_ok++;
      if (ts.ts_rateindex < 4)
         g_tx_series[ts.ts_rateindex]++;
      rc_update(b, &ts);
      b->next = g_free;
      g_free = b;
      push_fifo();
      tx_unlock(fl);
   }
}
