/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * sta.c - the station: scan table, scan, join (authentication, association), leave, keys, the
 * EAPOL queue, and the conversion between Ethernet frames and 802.11 data frames.
 *
 * On Linux this is mac80211's work. Here it is done for one station interface in the simplest
 * form that interoperates: software scan of the 2.4 GHz channels, open-system authentication,
 * association with or without HT (20 MHz) and WMM, WPA2-PSK/CCMP with the keys from the
 * supplicant (wpa_supplicant via GenMAC: the 4-way handshake runs there, over the EAPOL queue),
 * the hardware encrypting and decrypting with its key cache. Block Ack requests are declined
 * (frames come one by one), the station never enters power save, and a link with no beacons
 * from the access point for 6 seconds is given up.
 *
 * Contexts: sta_scan, sta_join, sta_leave, sta_key_* and sta_eapol_* run in the GenMAC request
 * path (task time, under nic_lock) and may wait in ath_wait/ath_settle. sta_rx_* and sta_tick run
 * in the service path. sta_tx is called by NDIS, possibly at interrupt time: it never waits.
 */
#include "drv.h"

extern UCHAR g_erp_prot, g_short_pre;      /* xmit.c                                            */
UCHAR ath_max_channel(void);               /* main.c                                            */

net_t  g_net[NET_MAX];
USHORT g_nnet;
USHORT g_joined, g_authorized, g_ptk_on, g_open_net, g_scanning_hw;
UCHAR  g_jbssid[6], g_jssid[32], g_jslen, g_jch;
USHORT g_jfail;
UCHAR  g_jreq[200], g_jres[160];
USHORT g_jreqlen, g_jreslen, g_jcaps, g_jaid;
USHORT g_auth_status, g_assoc_status, g_link_lost;
UCHAR  g_use_ht, g_qos, g_forcech, g_dedup = 1;
ULONG  g_rx_dedup, g_bcn_seen, g_bcn_lost;
UCHAR  g_country[3];
USHORT g_tx_busy_lock;
USHORT g_scan_ch_n, g_scan_probes;
ULONG  g_scan_ms;
USHORT g_rx_eapol, g_rx_ndis, g_rx_nobuf, g_eq_drop, g_mgmt_auth, g_mgmt_assoc, g_mgmt_deauth, g_addba_rx;

static UCHAR  g_want_ssid[33], g_want_len;
static USHORT g_want_open;
static UCHAR  g_target[6];
static USHORT g_joining, g_auth_rx, g_assoc_rx, g_assoc_aid, g_assoc_caps, g_assoc_reslen;
static UCHAR  g_assoc_res[256];
static USHORT g_seq_mgmt, g_seq_qos;          /* sequence numbers: non-QoS/management, TID 0 */
static ULONG  g_pn_lo;                        /* CCMP packet number (48 bits)                */
static USHORT g_pn_hi;
static ULONG  g_last_bcn, g_last_probe;
static USHORT g_rx_seq[17];                   /* last sequence control per TID (16 = non-QoS) */
static UCHAR  g_rx_seq_ok[17];
static UCHAR  g_mbuf[400];                    /* management/EAPOL frames (request path)      */
static UCHAR  g_abuf[64];                     /* frames sent from the service path           */
static UCHAR  g_dbuf[1600];                   /* data frames (sta_tx, under g_tx_busy_lock)  */
static UCHAR  g_ebuf[1520];                   /* received frame as Ethernet                  */

#define PTK_SLOT  4                           /* first key cache slot after the 4 group keys */

/* ---- helpers --------------------------------------------------------------------------------- */
static int mac_eq(const UCHAR *a, const UCHAR *b)
{
   return a[0] == b[0] && a[1] == b[1] && a[2] == b[2] && a[3] == b[3] && a[4] == b[4] && a[5] == b[5];
}

static void mac_cp(UCHAR *d, const UCHAR *s)
{
   USHORT i;

   for (i = 0; i < 6; i++)
      d[i] = s[i];
}

/* the element with this id in a block of elements, or NULL */
static UCHAR *find_ie(UCHAR *b, USHORT len, UCHAR id)
{
   USHORT pos = 0;

   while ((USHORT)(pos + 2) <= len) {
      if ((USHORT)(pos + 2 + b[pos + 1]) > len)
         break;
      if (b[pos] == id)
         return b + pos;
      pos = (USHORT)(pos + 2 + b[pos + 1]);
   }
   return NULL;
}

/* the WMM information/parameter element (vendor 00:50:F2, type 2) */
static UCHAR *find_wmm(UCHAR *b, USHORT len)
{
   USHORT pos = 0;

   while ((USHORT)(pos + 2) <= len) {
      UCHAR l = b[pos + 1];

      if ((USHORT)(pos + 2 + l) > len)
         break;
      if (b[pos] == 221 && l >= 7 && b[pos + 2] == 0x00 && b[pos + 3] == 0x50 && b[pos + 4] == 0xF2 &&
          b[pos + 5] == 2)
         return b + pos;
      pos = (USHORT)(pos + 2 + l);
   }
   return NULL;
}

/* the rates of a block of elements (supported + extended), at most max */
static USHORT ie_rates(UCHAR *b, USHORT len, UCHAR *out, USHORT max)
{
   USHORT pos = 0, n = 0, i;

   while ((USHORT)(pos + 2) <= len) {
      UCHAR id = b[pos], l = b[pos + 1];

      if ((USHORT)(pos + 2 + l) > len)
         break;
      if (id == 1 || id == 50)
         for (i = 0; i < l && n < max; i++)
            out[n++] = b[pos + 2 + i];
      pos = (USHORT)(pos + 2 + l);
   }
   return n;
}

/* 802.11 management header to dst, from us, BSSID bssid; sequence number from the shared counter */
static void mgmt_hdr(UCHAR *f, UCHAR fc0, const UCHAR *dst, const UCHAR *bssid)
{
   memset(f, 0, 24);
   f[0] = fc0;
   mac_cp(f + 4, dst);
   mac_cp(f + 10, g_mymac);
   mac_cp(f + 16, bssid);
   g_seq_mgmt = (USHORT)((g_seq_mgmt + 1) & 0x0FFF);
   f[22] = (UCHAR)(g_seq_mgmt << 4);
   f[23] = (UCHAR)(g_seq_mgmt >> 4);
}

/* Our HT capabilities element: 20 MHz, SM power save disabled, short GI 20, A-MSDU 3839,
 * A-MPDU 64 KB / 8 us, MCS 0-7 (one stream). */
static const UCHAR g_htcap[28] = { 45, 26, 0x2C, 0x00, 0x1B,
                                   0xFF, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x01, 0, 0, 0,
                                   0, 0, 0, 0, 0, 0, 0 };
static const UCHAR g_rates[12] = { 0x02, 0x04, 0x0B, 0x16, 0x0C, 0x12, 0x18, 0x24, 0x30, 0x48, 0x60, 0x6C };
/* RSN element: version 1, group CCMP, pairwise CCMP, AKM PSK, no capabilities (WPA2-PSK/CCMP) */
static const UCHAR g_rsn[22] = { 0x30, 0x14, 0x01, 0x00, 0x00, 0x0F, 0xAC, 0x04, 0x01, 0x00, 0x00, 0x0F,
                                 0xAC, 0x04, 0x01, 0x00, 0x00, 0x0F, 0xAC, 0x02, 0x00, 0x00 };
static const UCHAR g_wmm_info[9] = { 221, 7, 0x00, 0x50, 0xF2, 0x02, 0x00, 0x01, 0x00 };
static const UCHAR g_bcast[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };

static USHORT put_rates(UCHAR *f, USHORT k)
{
   USHORT i;

   f[k++] = 1; f[k++] = 8;
   for (i = 0; i < 8; i++)
      f[k++] = g_rates[i];
   f[k++] = 50; f[k++] = 4;
   for (i = 8; i < 12; i++)
      f[k++] = g_rates[i];
   return k;
}

/* ---- scan table ------------------------------------------------------------------------------ */
void sta_scan_clear(void)
{
   g_nnet = 0;
}

/* Drop entries not heard for 30 s (the joined AP stays). */
void sta_age(void)
{
   USHORT k = 0, i;
   ULONG  now = qc_ms();

   for (i = 0; i < g_nnet; i++) {
      if ((long)(now - g_net[i].seen) > 30000L && !(g_joined && mac_eq(g_net[i].bssid, g_jbssid)))
         continue;
      if (k != i)
         g_net[k] = g_net[i];
      k++;
   }
   g_nnet = k;
}

short sta_rssi(void)
{
   USHORT k;

   for (k = 0; k < g_nnet; k++)
      if (mac_eq(g_net[k].bssid, g_jbssid))
         return g_net[k].rssi;
   return -70;
}

/* beacon or probe response */
static void rx_beacon(UCHAR *f, USHORT len, short rssi)
{
   UCHAR *bssid = f + 16, *body = f + 24, *e;
   USHORT blen, k, slot, i;
   UCHAR  ch = g_cur_ch;
   net_t *n;

   if (len < 24 + 12)
      return;
   blen = (USHORT)(len - 24);
   e = find_ie(body + 12, (USHORT)(blen - 12), 3);  /* DS parameter set: the AP's channel           */
   if (e && e[1] >= 1)
      ch = e[2];
   if (ch < 1 || ch > 14)
      return;
   if (g_joined && mac_eq(bssid, g_jbssid)) {
      g_bcn_seen++;
      g_last_bcn = qc_ms();
      e = find_ie(body + 12, (USHORT)(blen - 12), 42);   /* ERP: protection, long preamble        */
      if (e && e[1] >= 1) {
         g_erp_prot = (UCHAR)((e[2] & 0x02) ? 1 : 0);
         g_short_pre = (UCHAR)((g_jcaps & 0x0020) && !(e[2] & 0x04));
      }
   }
   slot = 0xFFFF;
   for (k = 0; k < g_nnet; k++)
      if (mac_eq(bssid, g_net[k].bssid)) { slot = k; break; }
   if (slot == 0xFFFF) {
      if (g_nnet < NET_MAX)
         slot = g_nnet++;
      else {
         slot = 0;
         for (k = 1; k < NET_MAX; k++)
            if (g_net[k].rssi < g_net[slot].rssi)
               slot = k;
         if (g_net[slot].rssi > rssi)
            return;
      }
   }
   n = &g_net[slot];
   mac_cp(n->bssid, bssid);
   n->ch = ch;
   rssi = (rssi < -127) ? -127 : (rssi > 0 ? 0 : rssi);
   if (n->seen && (long)(qc_ms() - n->seen) < 5000L && slot < g_nnet)
      rssi = (short)((n->rssi * 3 + rssi) / 4);       /* smoothed while the AP is heard          */
   n->rssi = (signed char)rssi;
   n->sec = (UCHAR)((body[10] & 0x10) ? 1 : 0);
   e = find_ie(body + 12, (USHORT)(blen - 12), 45);
   n->htc = (UCHAR)(e && e[1] >= 26);
   e = find_ie(body + 12, (USHORT)(blen - 12), 0);
   if (e && e[1] <= 32) {
      if (e[1] || !n->len) {                          /* keep the SSID of a hidden AP's probe answer */
         n->len = e[1];
         for (i = 0; i < n->len; i++)
            n->ssid[i] = (char)e[2 + i];
      }
   }
   n->ielen = (blen > NET_IE_MAX) ? NET_IE_MAX : blen;
   memcpy(n->ie, body, n->ielen);
   n->seen = qc_ms();
}

/* ---- scan ------------------------------------------------------------------------------------ */
static int tx_probe_req(UCHAR ch)
{
   UCHAR *f = g_mbuf;
   USHORT k = 24, i;

   mgmt_hdr(f, 0x40, g_bcast, g_bcast);
   f[k++] = 0;
   f[k++] = g_want_len;                               /* directed when a network was asked for   */
   for (i = 0; i < g_want_len; i++)
      f[k++] = g_want_ssid[i];
   k = put_rates(f, k);
   f[k++] = 3; f[k++] = 1; f[k++] = ch;
   for (i = 0; i < 28; i++)
      f[k++] = g_htcap[i];
   g_scan_probes++;
   return tx_frame(f, k, TXF_NOACK | TXF_LOWRATE);
}

int sta_scan(void)
{
   UCHAR  maxch = ath_max_channel(), ch;
   ULONG  t0 = qc_ms();

   if (!g_hw_ready || g_joined)
      return -1;
   g_scanning_hw = 1;
   ath_set_rxfilter(0);
   g_scan_ch_n = 0;
   for (ch = 1; ch <= maxch; ch++) {
      if (ath_set_channel(ch))
         continue;
      g_scan_ch_n++;
      if (ch <= 11) {                                  /* active everywhere                       */
         ath_settle(5);
         tx_probe_req(ch);
         ath_settle(30);
         tx_probe_req(ch);
         ath_settle(55);
      } else {
         ath_settle(120);                              /* 12, 13: listen only                     */
      }
   }
   g_scanning_hw = 0;
   if (g_forcech)
      ath_set_channel(g_forcech);
   g_scan_ms = qc_ms() - t0;
   return 0;
}

/* ---- what to join ---------------------------------------------------------------------------- */
void sta_set_want(UCHAR *ssid, UCHAR len, USHORT open)
{
   USHORT i;

   if (len > 32)
      len = 32;
   for (i = 0; i < len; i++)
      g_want_ssid[i] = ssid[i];
   g_want_ssid[len] = 0;
   g_want_len = len;
   g_want_open = open;
}

static int ssid_match(net_t *n)
{
   USHORT i;

   if (!g_want_len || n->len != g_want_len)
      return 0;
   for (i = 0; i < g_want_len; i++)
      if ((UCHAR)n->ssid[i] != g_want_ssid[i])
         return 0;
   return 1;
}

/* ---- management frames ---------------------------------------------------------------------- */
static int tx_auth(void)
{
   UCHAR *f = g_mbuf;

   mgmt_hdr(f, 0xB0, g_target, g_target);
   f[24] = f[25] = 0;                                  /* open system                             */
   f[26] = 1; f[27] = 0;                               /* transaction 1                           */
   f[28] = f[29] = 0;
   return tx_frame(f, 30, TXF_LOWRATE);
}

static int tx_deauth(void)
{
   UCHAR *f = g_mbuf;

   mgmt_hdr(f, 0xC0, g_target, g_target);
   f[24] = 3;                                          /* reason 3: leaving                       */
   f[25] = 0;
   return tx_frame(f, 26, TXF_LOWRATE);
}

static int tx_assoc(net_t *n, USHORT ht, USHORT wmm)
{
   UCHAR *f = g_mbuf;
   USHORT i, k = 24, cap = 0x0001;                     /* ESS                                     */

   if (!g_want_open)
      cap |= 0x0010;                                   /* privacy                                 */
   cap |= 0x0020 | 0x0400;                             /* short preamble, short slot time         */
   mgmt_hdr(f, 0x00, g_target, g_target);
   f[k++] = (UCHAR)cap; f[k++] = (UCHAR)(cap >> 8);
   f[k++] = 10; f[k++] = 0;                            /* listen interval                         */
   f[k++] = 0; f[k++] = n->len;
   for (i = 0; i < n->len; i++)
      f[k++] = (UCHAR)n->ssid[i];
   k = put_rates(f, k);
   if (!g_want_open)
      for (i = 0; i < 22; i++)
         f[k++] = g_rsn[i];
   if (ht)
      for (i = 0; i < 28; i++)
         f[k++] = g_htcap[i];
   if (wmm)
      for (i = 0; i < 9; i++)
         f[k++] = g_wmm_info[i];
   g_jreqlen = (USHORT)(k - 28);                       /* what the supplicant reads as request IEs */
   if (g_jreqlen > sizeof(g_jreq))
      g_jreqlen = sizeof(g_jreq);
   memcpy(g_jreq, f + 28, g_jreqlen);
   return tx_frame(f, k, TXF_LOWRATE);
}

/* Block Ack: decline every request (mac80211 without aggregation support does the same). */
static void rx_action(UCHAR *f, USHORT len)
{
   UCHAR *a = g_abuf;

   if (len < 24 + 9 || f[24] != 3 || f[25] != 0)        /* Block Ack category, ADDBA request        */
      return;
   g_addba_rx++;
   mgmt_hdr(a, 0xD0, f + 10, g_jbssid);
   a[24] = 3;                                          /* Block Ack                               */
   a[25] = 1;                                          /* ADDBA response                          */
   a[26] = f[26];                                      /* dialog token                            */
   a[27] = 37; a[28] = 0;                              /* status 37: request declined             */
   a[29] = f[27]; a[30] = f[28];                       /* Block Ack parameter set                 */
   a[31] = f[29]; a[32] = f[30];                       /* timeout                                 */
   tx_frame(a, 33, TXF_LOWRATE);
}

/* every management frame (service path) */
void sta_rx_mgmt(UCHAR *f, USHORT len, short rssi)
{
   UCHAR sub = (UCHAR)((f[0] >> 4) & 15);
   USHORT n;

   if (sub == 8 || sub == 5) {                          /* beacon, probe response                  */
      rx_beacon(f, len, rssi);
      return;
   }
   if (!g_joining && !g_joined)
      return;
   if (!mac_eq(f + 10, g_joining ? g_target : g_jbssid) || !mac_eq(f + 4, g_mymac))
      return;                                           /* must come from our AP, to us            */
   switch (sub) {
   case 11:                                             /* authentication                          */
      if (len >= 30 && f[26] == 2 && f[27] == 0 && g_joining) {
         g_auth_status = (USHORT)(f[28] | (f[29] << 8));
         g_auth_rx = 1;
         g_mgmt_auth++;
      }
      break;
   case 1: case 3:                                      /* (re)association response                */
      if (len >= 30 && g_joining) {
         g_assoc_caps   = (USHORT)(f[24] | (f[25] << 8));
         g_assoc_status = (USHORT)(f[26] | (f[27] << 8));
         g_assoc_aid    = (USHORT)((f[28] | (f[29] << 8)) & 0x3FFF);
         n = (USHORT)(len - 30);
         if (n > sizeof(g_assoc_res))
            n = sizeof(g_assoc_res);
         memcpy(g_assoc_res, f + 30, n);
         g_assoc_reslen = n;
         g_assoc_rx = 1;
         g_mgmt_assoc++;
      }
      break;
   case 12: case 10:                                    /* deauthentication, disassociation        */
      g_mgmt_deauth++;
      if (g_joined)
         g_link_lost = 1;
      break;
   case 13:                                             /* action                                  */
      if (g_joined)
         rx_action(f, len);
      break;
   }
}

/* ---- join / leave ----------------------------------------------------------------------------- */
static void abort_join(void)
{
   g_joining = 0;
   ath_set_bss(NULL, 0);
   ath_set_rxfilter(0);
   tx_rates_reset();
}

int sta_join(UCHAR *want_bssid, USHORT any)
{
   static UCHAR rates[16];
   USHORT k, best = 0xFFFF, att, nr, ap_wmm, ap_ht;
   int    bestr = -1000, rv;
   net_t *n;
   UCHAR *h;

   g_jfail = 0;
   if (!g_hw_ready) { g_jfail = 8; return -1; }
   if (g_joined)
      sta_leave();
   g_link_lost = 0;
   for (k = 0; k < g_nnet; k++) {
      if (!ssid_match(&g_net[k]))
         continue;
      if (!any && want_bssid && !mac_eq(g_net[k].bssid, want_bssid))
         continue;
      if (g_forcech && g_net[k].ch != g_forcech)
         continue;
      rv = g_net[k].rssi ? (int)g_net[k].rssi : -120;
      if (best == 0xFFFF || rv > bestr) {
         best = k;
         bestr = rv;
      }
   }
   if (best == 0xFFFF) {
      g_jfail = 1;                                      /* no network with that SSID in the table  */
      return -1;
   }
   n = &g_net[best];
   mac_cp(g_target, n->bssid);
   g_joining = 1;
   g_auth_status = g_assoc_status = 0xFFFF;

   ap_ht = (USHORT)(n->ielen > 12 && (h = find_ie(n->ie + 12, (USHORT)(n->ielen - 12), 45)) != NULL && h[1] >= 26);
   ap_wmm = (USHORT)(n->ielen > 12 && find_wmm(n->ie + 12, (USHORT)(n->ielen - 12)) != NULL);
   if (ap_ht)
      ap_wmm = 1;                                       /* HT needs QoS: offer WMM to an HT AP     */
   nr = (n->ielen > 12) ? ie_rates(n->ie + 12, (USHORT)(n->ielen - 12), rates, sizeof(rates)) : 0;
   tx_rates_set(rates, nr, 0, NULL);                    /* management frames: the AP's basic rate  */

   if (ath_set_channel(n->ch)) { g_jfail = 9; abort_join(); return -1; }
   ath_set_bss(g_target, 0);                            /* the AP's frames pass the BSSID filter   */
   ath_set_rxfilter(1);

   tx_deauth();                                         /* clear any association the AP kept      */
   ath_settle(30);

   for (att = 1; att <= 3; att++) {
      g_auth_rx = 0;
      if (tx_auth()) { g_jfail = 10; abort_join(); return -1; }
      if (!ath_wait(&g_auth_rx, 300))
         break;
   }
   if (!g_auth_rx)          { g_jfail = 2; abort_join(); return -1; }   /* no reply                */
   if (g_auth_status != 0)  { g_jfail = 3; abort_join(); return -1; }   /* refused                 */

   for (att = 1; att <= 3; att++) {
      g_assoc_rx = 0;
      if (tx_assoc(n, ap_ht, ap_wmm)) { g_jfail = 10; abort_join(); return -1; }
      if (!ath_wait(&g_assoc_rx, 500))
         break;
   }
   if (!g_assoc_rx)         { g_jfail = 4; abort_join(); return -1; }   /* no reply                */
   if (g_assoc_status != 0) { g_jfail = 5; abort_join(); return -1; }   /* refused                 */

   /* what the association response settled */
   g_qos = (UCHAR)(ap_wmm && find_wmm(g_assoc_res, g_assoc_reslen) != NULL);
   h = find_ie(g_assoc_res, g_assoc_reslen, 45);
   g_use_ht = (UCHAR)(ap_ht && g_qos && h && h[1] >= 26);
   nr = ie_rates(g_assoc_res, g_assoc_reslen, rates, sizeof(rates));
   if (!nr)
      nr = (n->ielen > 12) ? ie_rates(n->ie + 12, (USHORT)(n->ielen - 12), rates, sizeof(rates)) : 0;
   tx_rates_set(rates, nr, g_use_ht, g_use_ht ? h + 2 + 3 : NULL);
   ath_set_slottime((USHORT)((g_assoc_caps & 0x0400) ? 1 : 0));
   g_short_pre = (UCHAR)((g_assoc_caps & 0x0020) ? 1 : 0);
   h = (n->ielen > 12) ? find_ie(n->ie + 12, (USHORT)(n->ielen - 12), 42) : NULL;
   if (h && h[1] >= 1) {
      g_erp_prot = (UCHAR)((h[2] & 0x02) ? 1 : 0);
      if (h[2] & 0x04)
         g_short_pre = 0;
   }

   mac_cp(g_jbssid, g_target);
   memcpy(g_jssid, n->ssid, 32);
   g_jslen = n->len;
   g_jch = n->ch;
   g_jaid = g_assoc_aid;
   g_jcaps = g_assoc_caps;
   g_jreslen = (g_assoc_reslen > sizeof(g_jres)) ? (USHORT)sizeof(g_jres) : g_assoc_reslen;
   memcpy(g_jres, g_assoc_res, g_jreslen);
   memset(g_rx_seq_ok, 0, sizeof(g_rx_seq_ok));
   g_open_net = g_want_open;
   g_ptk_on = 0;
   g_authorized = (USHORT)(g_want_open ? 1 : 0);
   g_pn_lo = 0;
   g_pn_hi = 0;
   g_last_bcn = g_last_probe = qc_ms();
   ath_set_bss(g_jbssid, g_jaid);
   g_joining = 0;
   g_joined = 1;
   tstr("[joined aid "); th16(g_jaid); tstr(g_use_ht ? " HT" : (g_qos ? " WMM" : "")); tstr("]"); tnl();
   return 0;
}

void sta_leave(void)
{
   USHORT i;

   if (!g_joined && !g_joining)
      return;
   if (g_joined) {
      tx_deauth();
      ath_settle(50);                                  /* on the air before the keys go           */
   }
   tx_key_set(0xFFFF);
   if (g_hw_ready) {
      ath_key_reset(PTK_SLOT);
      for (i = 0; i < 4; i++)
         ath_key_reset(i);
   }
   g_joined = g_joining = g_authorized = g_ptk_on = 0;
   g_use_ht = g_qos = 0;
   g_link_lost = 0;
   abort_join();
}

/* request path: notice that the AP is gone */
void sta_poll(void)
{
   if (g_link_lost && g_joined) {
      tstr("[link lost]"); tnl();
      sta_leave();
   }
   g_link_lost = 0;
}

/* service path, every 100 ms: beacon loss (mac80211 probes the AP, then gives up) */
void sta_tick(void)
{
   ULONG now = qc_ms();

   if (!g_joined || g_link_lost)
      return;
   if ((long)(now - g_last_bcn) > 6000L) {
      g_bcn_lost++;
      g_link_lost = 1;
   } else if ((long)(now - g_last_bcn) > 2000L && (long)(now - g_last_probe) > 1000L) {
      UCHAR *a = g_abuf;                               /* directed probe request to the AP         */
      USHORT k = 24;

      g_last_probe = now;
      mgmt_hdr(a, 0x40, g_jbssid, g_jbssid);
      a[k++] = 0; a[k++] = 0;
      a[k++] = 1; a[k++] = 4; a[k++] = 0x02; a[k++] = 0x04; a[k++] = 0x0B; a[k++] = 0x16;
      tx_frame(a, k, TXF_LOWRATE);
   }
}

/* ---- keys ------------------------------------------------------------------------------------ */
int sta_key_add(UCHAR *key, USHORT klen, USHORT pairwise, UCHAR idx)
{
   if (!g_joined)
      return -1;
   if (klen != 16)
      return -2;                                       /* CCMP only                               */
   if (pairwise) {
      if (ath_key_install(PTK_SLOT, key, g_jbssid))
         return -3;
      g_pn_lo = 0;
      g_pn_hi = 0;
      tx_key_set(PTK_SLOT);
      g_ptk_on = 1;
      g_authorized = 1;
   } else {
      if (idx > 3 || ath_key_install(idx, key, NULL))
         return -3;
   }
   return 0;
}

int sta_key_remove(USHORT pairwise, UCHAR idx)
{
   if (!g_joined)
      return 0;
   if (pairwise) {
      tx_key_set(0xFFFF);
      g_ptk_on = 0;
      ath_key_reset(PTK_SLOT);
   } else if (idx <= 3) {
      ath_key_reset(idx);
   }
   return 0;
}

/* ---- EAPOL queue ------------------------------------------------------------------------------ */
#define EQ_N   4
#define EQ_SZ  512
static UCHAR  g_eq[EQ_N][EQ_SZ];
static USHORT g_eql[EQ_N], g_eqh, g_eqt, g_eqn;

USHORT sta_eapol_count(void)
{
   return g_eqn;
}

USHORT sta_eapol_get(UCHAR *dst, USHORT max)
{
   USHORT n, fl;

   if (!g_eqn)
      return 0;
   n = g_eql[g_eqt];
   if (n > max)
      n = max;
   memcpy(dst, g_eq[g_eqt], n);
   fl = rt_irq_save();
   g_eqt = (USHORT)((g_eqt + 1) % EQ_N);
   g_eqn--;
   rt_irq_restore(fl);
   return n;
}

/* ---- receive: 802.11 data to Ethernet ---------------------------------------------------------- */
static void rx_eth(UCHAR *eth, USHORT len)
{
   USHORT h;
   UCHAR *d;

   if (eth[12] == 0x88 && eth[13] == 0x8E) {           /* EAPOL: to the supplicant only           */
      USHORT fl;

      g_rx_eapol++;
      if (g_eqn >= EQ_N || len > EQ_SZ) {
         g_eq_drop++;
         return;
      }
      memcpy(g_eq[g_eqh], eth, len);
      g_eql[g_eqh] = len;
      fl = rt_irq_save();
      g_eqh = (USHORT)((g_eqh + 1) % EQ_N);
      g_eqn++;
      rt_irq_restore(fl);
      return;
   }
   if (!g_open_net && !g_ptk_on)                        /* secure network without keys: nothing    */
      return;
   d = ndis_rx_get(&h);
   if (!d) {
      g_rx_nobuf++;
      return;
   }
   memcpy(d, eth, len);
   g_rx_ndis++;
   ndis_rx_put(h, len);
}

/* one MSDU: da, sa and the payload starting with its LLC header */
static void rx_msdu(UCHAR *da, UCHAR *sa, UCHAR *p, USHORT plen, USHORT prot)
{
   USHORT n;

   if (plen < 8 || p[0] != 0xAA || p[1] != 0xAA || p[2] != 0x03 || p[3] != 0 || p[4] != 0 ||
       (p[5] != 0 && p[5] != 0xF8))
      return;                                           /* not RFC 1042 / bridge-tunnel SNAP       */
   n = (USHORT)(plen - 8);
   if (n + 14 > sizeof(g_ebuf))
      return;
   if (!prot && g_ptk_on && !(p[6] == 0x88 && p[7] == 0x8E))
      return;                                           /* unprotected data once keys are in use   */
   mac_cp(g_ebuf, da);
   mac_cp(g_ebuf + 6, sa);
   g_ebuf[12] = p[6];
   g_ebuf[13] = p[7];
   memcpy(g_ebuf + 14, p + 8, n);
   rx_eth(g_ebuf, (USHORT)(n + 14));
}

/* f: 802.11 data frame without pad and FCS; hdrlen: its header length; decrypted: CCMP header and
 * MIC still in the frame */
void sta_rx_data(UCHAR *f, USHORT hdrlen, USHORT len, USHORT decrypted)
{
   UCHAR  sub = (UCHAR)((f[0] >> 4) & 15), *p, *da, *sa;
   USHORT plen, prot = (USHORT)((f[1] & 0x40) ? 1 : 0), tid = 16, seq;

   if (!g_joined || (f[1] & 0x03) != 0x02)              /* from the distribution system only       */
      return;
   if (!mac_eq(f + 10, g_jbssid))
      return;
   if (sub & 4)                                         /* null data: nothing to deliver           */
      return;
   if (sub & 8)
      tid = (USHORT)(f[24] & 0x0F);
   seq = (USHORT)(f[22] | (f[23] << 8));
   if (g_dedup && (f[1] & 0x08) && g_rx_seq_ok[tid] && g_rx_seq[tid] == seq) {
      g_rx_dedup++;                                     /* a retransmission we already have        */
      return;
   }
   g_rx_seq[tid] = seq;
   g_rx_seq_ok[tid] = 1;

   p = f + hdrlen;
   plen = (USHORT)(len - hdrlen);
   if (prot) {
      if (!decrypted || plen < 16)
         return;
      p += 8;                                           /* CCMP header                             */
      plen -= 16;                                       /* and MIC                                 */
   }
   da = f + 4;
   sa = f + 16;
   if ((sub & 8) && (f[24] & 0x80)) {                   /* A-MSDU: subframes DA SA length payload  */
      while (plen >= 14) {
         USHORT sl = (USHORT)((p[12] << 8) | p[13]), tot = (USHORT)(14 + sl);

         if (tot > plen)
            break;
         rx_msdu(p, p + 6, p + 14, sl, prot);
         tot = (USHORT)((tot + 3) & ~3);
         if (tot >= plen)
            break;
         p += tot;
         plen -= tot;
      }
      return;
   }
   rx_msdu(da, sa, p, plen, prot);
}

/* ---- transmit: Ethernet to 802.11 data ---------------------------------------------------------- */
static int build_data(UCHAR *f, UCHAR *eth, USHORT len, USHORT protect)
{
   USHORT k = 24;

   if (len < 14)
      return -1;
   memset(f, 0, 24);
   f[0] = (UCHAR)(g_qos ? 0x88 : 0x08);
   f[1] = (UCHAR)(0x01 | (protect ? 0x40 : 0));         /* to the distribution system [protected]  */
   mac_cp(f + 4, g_jbssid);
   mac_cp(f + 10, g_mymac);
   mac_cp(f + 16, eth);                                 /* destination                             */
   if (g_qos) {
      g_seq_qos = (USHORT)((g_seq_qos + 1) & 0x0FFF);
      f[22] = (UCHAR)(g_seq_qos << 4);
      f[23] = (UCHAR)(g_seq_qos >> 4);
      f[k++] = 0;                                       /* TID 0 (best effort), normal ack         */
      f[k++] = 0;
   } else {
      g_seq_mgmt = (USHORT)((g_seq_mgmt + 1) & 0x0FFF);
      f[22] = (UCHAR)(g_seq_mgmt << 4);
      f[23] = (UCHAR)(g_seq_mgmt >> 4);
   }
   if (protect) {                                       /* CCMP header: PN, key id 0, ExtIV        */
      USHORT fl = rt_irq_save();

      if (++g_pn_lo == 0)
         g_pn_hi++;
      f[k++] = (UCHAR)g_pn_lo;
      f[k++] = (UCHAR)(g_pn_lo >> 8);
      f[k++] = 0;
      f[k++] = 0x20;
      f[k++] = (UCHAR)(g_pn_lo >> 16);
      f[k++] = (UCHAR)(g_pn_lo >> 24);
      f[k++] = (UCHAR)g_pn_hi;
      f[k++] = (UCHAR)(g_pn_hi >> 8);
      rt_irq_restore(fl);
   }
   f[k++] = 0xAA; f[k++] = 0xAA; f[k++] = 0x03;          /* RFC 1042 SNAP                           */
   f[k++] = 0; f[k++] = 0; f[k++] = 0;
   f[k++] = eth[12];
   f[k++] = eth[13];
   memcpy(f + k, eth + 14, len - 14);
   return (int)(k + len - 14);
}

int sta_tx(UCHAR *eth, USHORT len)
{
   USHORT id = (USHORT)(rt_cpu_id() + 1);
   int    n, r;

   if (!g_joined)
      return -1;
   if (!g_open_net && !g_ptk_on)
      return -1;                                        /* never in the clear on a secure network  */
   if (len > 1514)
      return -1;
   if (rt_lock_try(&g_tx_busy_lock, id))
      return -2;
   n = build_data(g_dbuf, eth, len, g_ptk_on);
   r = (n > 0) ? tx_frame(g_dbuf, (USHORT)n, g_ptk_on ? TXF_PROTECT : 0) : -1;
   rt_lock_release(&g_tx_busy_lock);
   return r;
}

int sta_eapol_tx(UCHAR *eth, USHORT len)
{
   USHORT id = (USHORT)(rt_cpu_id() + 1);
   int    n, r;

   if (!g_joined || len > 1514)
      return -1;
   /* In the clear while the pairwise key is not installed (4-way handshake messages 2 and 4:
    * wpa_supplicant installs the key after sending message 4); encrypted afterwards (group key
    * handshake, re-keying), or the access point ignores them. */
   while (rt_lock_try(&g_tx_busy_lock, id))
      qc_msleep(1);
   n = build_data(g_dbuf, eth, len, g_ptk_on);
   r = (n > 0) ? tx_frame(g_dbuf, (USHORT)n, (USHORT)(TXF_LOWRATE | (g_ptk_on ? TXF_PROTECT : 0))) : -1;
   rt_lock_release(&g_tx_busy_lock);
   return r;
}
