/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * dbg.c - COM1 trace, debug commands, and the \DEV\WRND32$ status text.
 *
 * Writing to \DEV\WRND32$ sends debug command lines (results on COM1 and in the status text):
 *   up              bring the adapter up (also done by the first GenMAC request)
 *   down            stop the radio
 *   scan            scan every 2.4 GHz channel
 *   join <ssid>     join an open network
 *   leave           leave the network
 *   ch <n>          tune to channel n (not while joined)
 *   r <hex>         read a register (BAR0 offset)
 *   w <hex> <hex>   write a register
 * Reading \DEV\WRND32$ returns the driver state as KEY=VALUE lines, then end of file.
 * The AR9565 needs no firmware: there is nothing to upload.
 */
#include "drv.h"

extern ULONG g_cs32_start, g_cs32_len, g_ds32_start, g_ds32_len;

ULONG g_last_err;
char *g_last_err_txt = "";

/* ---- trace -------------------------------------------------------------------------- */
void tstr(const char *s)
{
   while (*s)
      tcom(*s++);
}

void th8(UCHAR b)
{
   static const char hx[] = "0123456789ABCDEF";

   tcom(hx[(b >> 4) & 0x0F]);
   tcom(hx[b & 0x0F]);
}

void th16(USHORT w) { th8((UCHAR)(w >> 8)); th8((UCHAR)w); }
void th32(ULONG v)  { th16((USHORT)(v >> 16)); th16((USHORT)v); }
void tnl(void)      { tcom(13); tcom(10); }

void qc_err(const char *what, ULONG v)
{
   g_last_err_txt = (char *)what;
   g_last_err = v;
   tstr("[" DRV_NAME ": ");
   tstr(what);
   tcom(' ');
   th32(v);
   tcom(']');
   tnl();
}

/* ---- command stream ----------------------------------------------------------------- */
static USHORT g_wr_sfn = 0xFFFF;
static char   g_cmd[82];
static USHORT g_cmdn;
static USHORT g_rd_sfn = 0xFFFF, g_rd_done;
static ULONG  g_dbg_val, g_dbg_addr;
static USHORT g_dbg_n;

static const char *hexval(const char *p, ULONG *out)
{
   ULONG v = 0;

   while (*p == ' ') p++;
   for (;; p++) {
      char c = *p;
      USHORT d;

      if (c >= '0' && c <= '9') d = (USHORT)(c - '0');
      else if (c >= 'a' && c <= 'f') d = (USHORT)(c - 'a' + 10);
      else if (c >= 'A' && c <= 'F') d = (USHORT)(c - 'A' + 10);
      else break;
      v = (v << 4) | d;
   }
   *out = v;
   return p;
}

static void run_cmd(void)
{
   char *c = g_cmd;
   ULONG a, v;

   while (*c == ' ') c++;
   if (c[0] == 'u' && c[1] == 'p') {
      if (!g_hw_ready) { g_hw_failed = 0; ath_up(); }
   } else if (c[0] == 'd' && c[1] == 'o') {
      if (g_hw_ready) { sta_leave(); ath_down(); }
   } else if (c[0] == 's' && c[1] == 'c') {
      if (g_hw_ready && !g_joined) sta_scan();
   } else if (c[0] == 'j' && c[1] == 'o') {
      if (g_hw_ready) {
         char *q = c + 2;
         UCHAR n = 0;

         while (*q && *q != ' ') q++;
         while (*q == ' ') q++;
         while (q[n] && n < 32) n++;
         sta_set_want((UCHAR *)q, n, 1);
         tstr("[join rc "); th16((USHORT)(sta_join(NULL, 1) & 0xFFFF)); tstr(" fail "); th16(g_jfail); tcom(']'); tnl();
      }
   } else if (c[0] == 'l' && c[1] == 'e') {
      if (g_hw_ready) sta_leave();
   } else if (c[0] == 'c' && c[1] == 'h' && c[2] == ' ') {
      USHORT n = 0;

      for (c += 3; *c >= '0' && *c <= '9'; c++)
         n = (USHORT)(n * 10 + (*c - '0'));
      if (g_hw_ready && !g_joined && n >= 1 && n <= 14) {
         tstr("[ch rc "); th16((USHORT)ath_set_channel((UCHAR)n)); tcom(']'); tnl();
      }
   } else if (c[0] == 'r' && c[1] == ' ') {
      if (bar_map() == 0) {
         hexval(c + 2, &a);
         g_dbg_addr = a;
         g_dbg_val = ath_rd(a);
         g_dbg_n++;
         tstr("[r "); th32(a); tcom('='); th32(g_dbg_val); tcom(']'); tnl();
      }
   } else if (c[0] == 'w' && c[1] == ' ') {
      if (bar_map() == 0) {
         const char *p = hexval(c + 2, &a);

         hexval(p, &v);
         ath_wr(a, v);
         g_dbg_addr = a;
         g_dbg_val = ath_rd(a);
         g_dbg_n++;
         tstr("[w "); th32(a); tcom('='); th32(g_dbg_val); tcom(']'); tnl();
      }
   }
}

void qc_dev_open(USHORT sfn)
{
   (void)sfn;
}

void qc_dev_close(USHORT sfn)
{
   if (sfn == g_rd_sfn)
      g_rd_sfn = 0xFFFF;
   if (sfn != g_wr_sfn)
      return;
   nic_lock();
   if (g_cmdn) {
      g_cmd[g_cmdn] = 0;
      run_cmd();
   }
   g_wr_sfn = 0xFFFF;
   g_cmdn = 0;
   nic_unlock();
}

void qc_dev_write(USHORT sfn, ULONG phys, USHORT n)
{
   UCHAR *va;
   USHORT i;

   if (!n)
      return;
   nic_lock();
   if (sfn != g_wr_sfn) {
      g_wr_sfn = sfn;
      g_cmdn = 0;
   }
   va = (UCHAR *)phys_ioremap(phys, n);
   if (va) {
      for (i = 0; i < n; i++) {
         char c = (char)va[i];

         if (c == '\r' || c == '\n') {
            if (g_cmdn) {
               g_cmd[g_cmdn] = 0;
               run_cmd();
               g_cmdn = 0;
            }
         } else if (g_cmdn < sizeof(g_cmd) - 1)
            g_cmd[g_cmdn++] = c;
      }
      phys_iounmap(va);
   }
   nic_unlock();
}

/* ---- status text (16 KB in flat DATA32) --------------------------------------------- */
static char   g_txt[16384];
static USHORT g_tn;

static void ps(const char *s) { while (*s && g_tn < sizeof(g_txt) - 1) g_txt[g_tn++] = *s++; }
static void pfs(char *s, USHORT max) { while (max-- && *s && g_tn < sizeof(g_txt) - 1) g_txt[g_tn++] = *s++; }
static void ph(ULONG v, USHORT digits)
{
   static const char hx[] = "0123456789ABCDEF";
   USHORT i;

   for (i = digits; i > 0; i--) {
      USHORT d = (USHORT)((v >> ((i - 1) * 4)) & 0x0FUL);

      if (g_tn < sizeof(g_txt) - 1) g_txt[g_tn++] = hx[d];
   }
}
static void pd(long v)
{
   char   b[12];
   USHORT n = 0;
   ULONG  u;

   if (v < 0) { ps("-"); u = (ULONG)(-v); } else u = (ULONG)v;
   do { b[n++] = (char)('0' + u % 10); u /= 10; } while (u && n < sizeof(b));
   while (n && g_tn < sizeof(g_txt) - 1) g_txt[g_tn++] = b[--n];
}
static void pmac(UCHAR *m)
{
   USHORT i;

   for (i = 0; i < 6; i++) { ph(m[i], 2); if (i < 5) ps(":"); }
}
static void nl(void) { ps("\r\n"); }

extern USHORT g_pps_rx_max, g_pps_tx_max, g_lat_max;
extern ULONG  g_lat_n, g_hook_ms, g_lat_sum, g_hook_runs, g_svc_runs;
extern USHORT g_tx_calls, g_tx_why[8], g_tx_last_len, g_tx_last_et;
extern int    g_tx_last_rc;
extern ULONG  g_ind_frames, g_ind_batches;
USHORT ndis_state(USHORT what);
extern ULONG  g_oidlog[], g_oidlog_st[];
extern UCHAR  g_oidlog_set[];
extern USHORT g_oidlog_n, g_ioctl_n, g_bad_n, g_bad_cf;
extern USHORT g_scan_ch_n, g_scan_probes;
extern ULONG  g_scan_ms;
extern USHORT g_rx_eapol, g_rx_ndis, g_rx_nobuf, g_eq_drop, g_mgmt_auth, g_mgmt_assoc, g_mgmt_deauth, g_addba_rx;

static void build_status(void)
{
   USHORT i;

   g_tn = 0;
   ps("DRIVER=" DRV_NAME " " DRV_VERSION " " DRV_BUILD " built " __DATE__ " " __TIME__); nl();
   ps("MIXED32 CODE="); ph(g_cs32_start, 8); ps(" LEN="); ph(g_cs32_len, 8);
   ps(" DATA="); ph(g_ds32_start, 8); ps(" LEN="); ph(g_ds32_len, 8);
   ps(" DMACHUNKS="); ph(dma_nchunks(), 2); ps(" DATA16SEL="); ph(g_data16_sel, 4); nl();
   ps("PCI="); ph(g_pci_bdf, 4); ps(" ID="); ph(g_pci_ven, 4); ps(":"); ph(g_pci_dev, 4);
   ps(" SUB="); ph(g_pci_subven, 4); ps(":"); ph(g_pci_subdev, 4);
   ps(" REV="); ph(g_pci_rev, 2); ps(" IRQ="); ph(g_pci_irq, 2); ps(" BAR0="); ph(g_bar0, 8);
   ps(" BARLEN="); ph(g_bar_len, 8); ps(" CARD="); ph(g_card_flags, 4); nl();
   ps("STATE="); ph(g_hw_state, 4); ps(g_hw_ready ? " READY" : (g_hw_failed ? " FAILED" : " DOWN"));
   ps(" CHIP="); ps(ath_chip_name()); ps(" MACVER="); ph(g_mac_ver, 4); ps(" MACREV="); ph(g_mac_rev, 2);
   ps(" CAPS="); ph(g_hw_caps_lo, 4); ps(" TXGAIN="); ph(g_txgain, 1); ps(" RXGAIN="); ph(g_rxgain, 1); nl();
   ps("REGDOMAIN="); ph(g_eep_rd, 4); ps(" COUNTRY="); ps((char *)g_country); ps(" CH="); pd(g_cur_ch);
   ps(" NOISE="); pd(g_noise); ps(" RESETS="); ph(g_resets, 4); ps(" RESETFAIL="); ph(g_reset_fail, 4);
   ps(" CAL="); ph(g_cal_runs, 4); ps(g_cal_done ? " done" : " pending"); ps(" FATAL="); ph(g_fatal, 4); nl();
   ps("MAC="); pmac(g_mymac);
   ps(g_cfgmac ? " (PROTOCOL.INI NETADDRESS)" : " (EEPROM)"); ps(" EEPROM="); pmac(g_eep_mac); nl();
   ps("NETS="); ph(g_nnet, 4); ps(" IRQS="); ph(g_irq_count, 8); ps(" SPUR="); ph(g_irq_spurious, 4);
   ps(" ISR="); ph(g_hw_isr_last, 8); ps(" HOOK="); ph(g_hook_runs, 8); ps(" SVC="); ph(g_svc_runs, 8); nl();
   ps("IRQ="); ph(g_pci_irq, 2); ps(" LINE="); ph(g_pci_line, 2); ps(" PIN="); ph(g_pci_pin, 1);
   ps(" HOOKED="); ph(g_irq_hooked, 1); ps(" FORCE="); ph(g_irq_force, 2);
   ps(" MSI="); ph(g_msi, 1); ps("/"); ph(g_msi_irq, 2); ps("/stage"); ph(g_msi_stage, 1); ps("/att"); ph(g_psd_attach_rc, 4);
   ps("/rc"); ph((ULONG)g_msi_rc, 8); ps("/sirq"); ph(g_msi_sirq, 4); ps("/calls"); ph(g_irq_calls, 2); ps("/ar"); ph(g_msi_ar, 4);
   ps(g_nomsi ? " (MSI=0)" : ""); ps(" RM=stage"); ph(g_rm_stage, 1); ps("/"); ph((ULONG)g_rm_rc, 4);
   ps("/irq"); ph((ULONG)g_rm_irq_rc, 4); ps(g_norm ? " (RM=0)" : ""); nl();
   ps("SCAN channels="); pd(g_scan_ch_n); ps(" probes="); pd(g_scan_probes); ps(" ms="); pd((long)g_scan_ms); nl();
   ps("IOCTLS="); ph(g_ioctl_n, 4); ps(" OTHER="); ph(g_bad_n, 4); ps(" LASTOTHER(cat/func)="); ph(g_bad_cf, 4);
   ps(" LANNUM="); ph(g_lannum, 2); nl();
   {
      USHORT n = g_oidlog_n, first = (n > 16) ? (USHORT)(n - 16) : 0, k;

      for (k = first; k < n; k++) {
         ps(g_oidlog_set[k % 16] ? "SET " : "GET "); ph(g_oidlog[k % 16], 8);
         ps(" -> "); ph(g_oidlog_st[k % 16], 8); nl();
      }
   }
   ps("LASTERR="); ps(g_last_err_txt); ps(" "); ph(g_last_err, 8); nl();
   ps("DBG=");  ph(g_dbg_n, 4); ps(" ADDR="); ph(g_dbg_addr, 8); ps(" VAL="); ph(g_dbg_val, 8);
   ps(" BARWIN="); ph(g_nbarsel, 2); nl();
   ps("LINK="); ps(g_joined ? "JOINED " : "none "); pd(g_jch); ps(" AID="); ph(g_jaid, 4);
   ps(" JFAIL="); ph(g_jfail, 2); ps(" AUTH="); ph(g_auth_status, 4); ps(" ASSOC="); ph(g_assoc_status, 4);
   ps(g_open_net ? " OPEN" : " RSN"); ps(g_ptk_on ? " PTK" : " nokey"); ps(g_authorized ? " AUTHORIZED" : "");
   ps(g_use_ht ? " HT" : " legacy"); ps(g_qos ? " QOS" : ""); nl();
   ps("BSSID="); pmac(g_jbssid); ps(" RSSI="); pd(sta_rssi()); ps(" BEACONS="); ph(g_bcn_seen, 8);
   ps(" BMISS="); ph(g_bcn_lost, 4); ps(" RATE="); ps(tx_rate_name()); nl();
   ps("RX frames="); ph(g_rx_frames, 8); ps(" mgmt="); ph(g_rx_mgmt, 8); ps(" data="); ph(g_rx_data, 8);
   ps(" beacons="); ph(g_rx_beacons, 8); ps(" err="); ph(g_rx_err, 8); ps(" crc="); ph(g_rx_crc, 8);
   ps(" decrypt="); ph(g_rx_decrypt_err, 8); ps(" phy="); ph(g_rx_phyerr, 8); ps(" long="); ph(g_rx_toolong, 8);
   ps(" drop="); ph(g_rx_dropped, 8); ps(" bufs="); pd(g_rx_nbuf); nl();
   ps("RXSTA eapol="); ph(g_rx_eapol, 4); ps(" ndis="); ph(g_rx_ndis, 4); ps(" nobuf="); ph(g_rx_nobuf, 4);
   ps(" eapoldrop="); ph(g_eq_drop, 4); ps(" auth="); ph(g_mgmt_auth, 4); ps(" assoc="); ph(g_mgmt_assoc, 4);
   ps(" deauth="); ph(g_mgmt_deauth, 4); ps(" addba="); ph(g_addba_rx, 4);
   ps(" DEDUP="); ph(g_dedup, 1); ps(" dropped="); ph(g_rx_dedup, 8); nl();
   ps("TX queued="); ph(g_tx_queued, 8); ps(" compl="); ph(g_tx_compl, 8); ps(" ok="); ph(g_tx_ok, 8);
   ps(" xretry="); ph(g_tx_xretry, 8); ps(" err="); ph(g_tx_err, 8); ps(" full="); ph(g_tx_full, 8);
   ps(" pending="); pd(g_tx_pending); ps(" inhw="); pd(g_tx_inhw); nl();
   ps("TXSERIES(final rate 0-3)="); for (i = 0; i < 4; i++) { ph(g_tx_series[i], 8); ps(i < 3 ? "," : ""); } nl();
   ps("TXCALLS="); ph(g_tx_calls, 4); ps(" WHY(open,link,buf,big,map,refused,busy,ok)=");
   for (i = 0; i < 8; i++) { ph(g_tx_why[i], 4); ps(i < 7 ? "," : ""); }
   ps(" LAST len="); ph(g_tx_last_len, 4); ps(" type="); ph(g_tx_last_et, 4); ps(" rc="); ph((USHORT)g_tx_last_rc, 4); nl();
   ps("NDIS reg="); ph(ndis_state(8), 1); ps(" status="); ph(ndis_state(0), 4); ps(" filter="); ph(ndis_state(1), 4);
   ps(" rxbufs="); ph(ndis_state(6), 2); ps(" txbuf="); ph(ndis_state(7), 1); ps(" tx="); ph(ndis_state(2), 4);
   ps(" txhw="); ph(ndis_state(3), 4); ps(" rx="); ph(ndis_state(4), 4); ps(" nobuf="); ph(ndis_state(5), 4); nl();
   ps("NDISQ hi="); ph(ndis_state(9), 4); ps(" hooks="); ph(ndis_state(10), 4); ps(" dropbusy="); ph(ndis_state(11), 4);
   ps(" dropoff="); ph(ndis_state(12), 4); ps(" frames="); ph(g_ind_frames, 8); ps(" batches="); ph(g_ind_batches, 8); nl();
   ps("HOOKMS="); ph(g_hook_ms, 8); ps(" irq2hook max="); ph(g_lat_max, 4); ps("ms n="); ph(g_lat_n, 8);
   ps(" sumlo="); ph(g_lat_sum, 8); nl();
   ps("EAPOL="); ph(sta_eapol_count(), 2); ps(" FORCECH="); pd(g_forcech); nl();
   for (i = 0; i < g_nnet; i++) {
      ps("NET="); pd(g_net[i].ch); ps(" "); pd(g_net[i].rssi); ps(" ");
      ps(g_net[i].sec ? "S " : "O "); ps(g_net[i].htc ? "n " : "g ");
      pmac(g_net[i].bssid); ps(" ");
      pfs(g_net[i].ssid, g_net[i].len); nl();
   }
}

USHORT qc_dev_read(USHORT sfn, ULONG phys, USHORT n)
{
   UCHAR *va;
   USHORT k;

   if (sfn == g_rd_sfn && g_rd_done)
      return 0;
   g_rd_sfn = sfn;
   g_rd_done = 1;
   nic_lock();
   build_status();
   k = (g_tn < n) ? g_tn : n;
   va = (UCHAR *)phys_ioremap(phys, k ? k : 1);
   if (va) {
      if (k)
         rt_movmem(va, g_txt, k);
      phys_iounmap(va);
   } else {
      k = 0;
   }
   nic_unlock();
   return k;
}
