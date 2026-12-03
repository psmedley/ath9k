/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * recv.c - receive with the AR9003 "EDMA" receive FIFOs (ath9k/recv.c for EDMA chips).
 *
 * Each of the two hardware receive queues (high and low priority) takes buffers through a FIFO
 * register; the hardware writes a 48-byte receive status (struct ar9003_rxs) at the start of
 * the buffer, followed by the frame. Buffers complete in the order they were given, so each
 * queue is a ring of buffers: the oldest one is looked at, its frame handed on (copied out by
 * the station layer), and the same buffer given back to the FIFO at once.
 *
 * Frames arrive with the 802.11 header padded to a multiple of 4 bytes and with the FCS; CCMP
 * frames the hardware decrypted keep their CCMP header and MIC (the station layer strips them).
 */
#include "athp.h"

#define NBUF_HP   16                         /* = ATH9K_HW_RX_HP_QDEPTH                          */
#define NBUF_LP   48                         /* of up to ATH9K_HW_RX_LP_QDEPTH (128)             */
#define RX_DATA   3904U                      /* status + frame, as Linux common->rx_bufsize      */

typedef struct {
   DMA    *buf;
   USHORT  n;                                /* buffers                                          */
   USHORT  head;                             /* oldest buffer in the FIFO                        */
   USHORT  inq;                              /* buffers in the FIFO                              */
   enum ath9k_rx_qtype qt;
} RXQ;

static DMA g_hpbuf[NBUF_HP], g_lpbuf[NBUF_LP];
static RXQ g_rxq[2] = { { g_lpbuf, NBUF_LP, 0, 0, ATH9K_RX_QUEUE_LP },
                        { g_hpbuf, NBUF_HP, 0, 0, ATH9K_RX_QUEUE_HP } };
static USHORT g_rx_alloced, g_rx_on, g_discard_next;

ULONG  g_rx_frames, g_rx_err, g_rx_crc, g_rx_decrypt_err, g_rx_phyerr, g_rx_toolong, g_rx_mgmt, g_rx_data;
ULONG  g_rx_beacons, g_rx_dropped, g_rx_corrupt, g_rx_ctl;
USHORT g_rx_nbuf;

int rx_alloc(void)
{
   USHORT q, i;

   COMMON->rx_bufsize = RX_DATA;
   if (g_rx_alloced)
      return 0;
   for (q = 0; q < 2; q++)
      for (i = 0; i < g_rxq[q].n; i++) {
         if (dma_get_al(RXBUF_SIZE, 64, &g_rxq[q].buf[i]))
            return -1;
         g_rx_nbuf++;
      }
   g_rx_alloced = 1;
   return 0;
}

static void link_buf(RXQ *q, USHORT i)
{
   memset(q->buf[i].va, 0, AH->caps.rx_status_len);   /* clears AR_RxDone                    */
   ath9k_hw_addrxbuf_edma(AH, q->buf[i].phys, q->qt);
}

/* ath_edma_start_recv: queues on, every buffer into its FIFO, filters, PCU receive on */
void rx_start(void)
{
   USHORT q, i;

   ath9k_hw_rxena(AH);
   for (q = 0; q < 2; q++) {
      RXQ *r = &g_rxq[q];

      r->head = 0;
      r->inq = 0;
      for (i = 0; i < r->n; i++) {
         link_buf(r, i);
         r->inq++;
      }
   }
   g_discard_next = 0;
   /* ath_opmode_init */
   ath9k_hw_setrxfilter(AH, (u32)g_rfilt);
   ath_hw_setbssidmask(COMMON);
   ath9k_hw_setopmode(AH);
   ath9k_hw_setmcastfilter(AH, ~0UL, ~0UL);
   ath9k_hw_startpcureceive(AH, g_scanning_hw ? true : false);
   g_rx_on = 1;
}

/* ath_stoprecv */
void rx_stop(void)
{
   bool reset = false;

   if (!g_rx_on)
      return;
   ath9k_hw_abortpcurecv(AH);
   ath9k_hw_setrxfilter(AH, 0);
   ath9k_hw_stopdmarecv(AH, &reset);
   g_rxq[0].inq = g_rxq[1].inq = 0;          /* the reset that follows empties the FIFOs         */
   g_rx_on = 0;
}

void rx_set_filter(ULONG rfilt)
{
   g_rfilt = rfilt;
   ath9k_hw_setrxfilter(AH, (u32)rfilt);
}

/* One completed frame: f/len include the padded header and the FCS. */
static void rx_frame(UCHAR *f, USHORT len, struct ath_rx_status *rs)
{
   USHORT fc, hdrlen, pad, decrypted = 0, prot;
   UCHAR  type, sub;
   short  rssi;

   if (len < 10 + FCS_LEN) {
      g_rx_dropped++;
      return;
   }
   len -= FCS_LEN;
   fc = (USHORT)(f[0] | (f[1] << 8));
   type = (UCHAR)((fc >> 2) & 3);
   sub = (UCHAR)((fc >> 4) & 15);
   if (type == 1) {                          /* control frames: nothing for a station here        */
      g_rx_ctl++;
      return;
   }
   if (type == 3 || len < 24) {
      g_rx_dropped++;
      return;
   }
   hdrlen = 24;
   if (type == 2) {
      if ((fc & 0x0300) == 0x0300)
         hdrlen = 30;                        /* four addresses                                    */
      if (sub & 8)
         hdrlen += 2;                        /* QoS control                                       */
      if ((fc & 0x8000) && (sub & 8))
         hdrlen += 4;                        /* HT control (order bit on a QoS frame)            */
   }
   pad = (USHORT)(hdrlen & 3);
   if (pad) {                                /* the hardware padded the header to 4 bytes        */
      if (len < hdrlen + pad) {
         g_rx_dropped++;
         return;
      }
      memmove(f + pad, f, hdrlen);
      f += pad;
      len -= pad;
   }
   if (len < hdrlen) {
      g_rx_dropped++;
      return;
   }

   /* ath9k_cmn_rx_accept / ath9k_cmn_rx_skb_postprocess */
   prot = (USHORT)((fc & 0x4000) ? 1 : 0);
   if (rs->rs_status & (ATH9K_RXERR_DECRYPT | ATH9K_RXERR_MIC)) {
      g_rx_decrypt_err++;
      return;
   }
   if (prot) {
      if (rs->rs_keyix != ATH9K_RXKEYIX_INVALID)
         decrypted = 1;
      else if (len >= hdrlen + 4 && test_bit(f[hdrlen + 3] >> 6, COMMON->keymap))
         decrypted = 1;
      if (!decrypted) {
         g_rx_decrypt_err++;
         return;
      }
   }

   rssi = (rs->rs_rssi == ATH9K_RSSI_BAD) ? g_noise : (short)(g_noise + rs->rs_rssi);
   if (type == 0) {
      g_rx_mgmt++;
      if (sub == 8)
         g_rx_beacons++;
      if (!prot)
         sta_rx_mgmt(f, len, rssi);
   } else {
      g_rx_data++;
      sta_rx_data(f, hdrlen, len, decrypted);
   }
}

/* ath_rx_tasklet for one queue (hp: 1 = high priority) */
void rx_tasklet(USHORT hp)
{
   RXQ *r = &g_rxq[hp ? 1 : 0];
   struct ath_rx_status rs;
   USHORT budget = r->n;

   if (!g_rx_on)
      return;
   while (r->inq && budget--) {
      USHORT i = r->head;
      UCHAR *b = r->buf[i].va;
      int    ret;

      memset(&rs, 0, sizeof(rs));
      ret = ath9k_hw_process_rxdesc_edma(AH, &rs, b);
      if (ret == -EINPROGRESS)
         break;
      if (ret == -EINVAL) {                  /* corrupt status: skip this buffer and the next   */
         g_rx_corrupt++;
         r->head = (USHORT)((i + 1) % r->n);
         link_buf(r, i);
         i = r->head;
         r->head = (USHORT)((i + 1) % r->n);
         link_buf(r, i);
         continue;
      }
      g_rx_frames++;
      if (g_discard_next) {                  /* the rest of a frame that did not fit             */
         g_discard_next = rs.rs_more;
         g_rx_toolong++;
      } else if (rs.rs_more) {
         g_discard_next = 1;
         g_rx_toolong++;
      } else if (rs.rs_datalen > RX_DATA - AH->caps.rx_status_len) {
         g_rx_toolong++;
      } else if (rs.rs_status & ~(ATH9K_RXERR_DECRYPT | ATH9K_RXERR_MIC | ATH9K_RXERR_KEYMISS)) {
         g_rx_err++;
         if (rs.rs_status & ATH9K_RXERR_CRC)
            g_rx_crc++;
         if (rs.rs_status & ATH9K_RXERR_PHY)
            g_rx_phyerr++;
      } else {
         rx_frame(b + AH->caps.rx_status_len, rs.rs_datalen, &rs);
      }
      r->head = (USHORT)((i + 1) % r->n);
      link_buf(r, i);                        /* the oldest buffer becomes the newest            */
   }
}
