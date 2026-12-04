/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * ATH9K - Qualcomm Atheros QCA9565 (AR9565) PCIe WiFi driver for OS/2 and ArcaOS
 * (mixed 16/32-bit LX PHYSDEVICE: GenMAC + NDIS 2.0.1)
 *
 * drv.h - definitions shared by the OS/2 side (src/os2) and the driver side (src/ath) of the driver.
 *
 * The chip is driven by the Linux ath9k hardware layer (src/hal, ISC licence), compiled almost unchanged;
 * src/ath does what mac80211 and the ath9k driver core do for a station (scan, join, keys, data path).
 * The OS/2 mixed 16/32-bit LX framework comes from the QCA6174 driver for OS/2 (itself derived from
 * iwlwifi exp/mixed-16-32, uniaud32 and MultiMac, GPL-2.0-only). The combination is GPL-2.0-only.
 *
 * This header must not depend on the hardware layer: src/os2 files are compiled without it.
 */
#ifndef ATH_DRV_H
#define ATH_DRV_H

#include "os2dd.h"

#define DRV_NAME        "ATH9K"
#define DRV_VERSION     "0.1.2"
#define DRV_BUILD       "mixed16/32"
#define DRV_NIF         "ATH9K_NIF"
#define DRV_NIF_LC      "ath9k_nif"
#define DRV_NIF_FILE    "ATH9K.NIF"

#ifndef TRACE
#define TRACE 1                         /* 1: progress markers and errors on COM1                         */
#endif

/* ---- little helpers ---------------------------------------------------------------------------- */
typedef union { ULONG l; USHORT w[2]; UCHAR b[4]; } U32;
#define LO16(x)         ((USHORT)(x))
#define HI16(x)         ((USHORT)(((ULONG)(x)) >> 16))

/* ---- trace (os2/dbg.c) ------------------------------------------------------------------------- */
#if TRACE
#define tcom(c) tcom_always(c)
#else
#define tcom(c) ((void)(c))
#endif
void   tstr(const char *s);
void   th8(UCHAR b);
void   th16(USHORT w);
void   th32(ULONG v);
void   tnl(void);
void   qc_err(const char *what, ULONG v);    /* "ATH9K: <what> <v>" on COM1, remembered for status   */
extern ULONG g_last_err;
extern char *g_last_err_txt;

void   qc_step(USHORT n);                  /* boot diagnostics: n beeps with /B (os2/strat.c)     */

/* ---- time (os2/strat.c) ------------------------------------------------------------------------ */
ULONG  qc_ms(void);                     /* ms since boot (_KernSISData)                           */
void   qc_msleep(USHORT ms);            /* task time only: KernBlock with a timeout               */
#define qc_udelay(us) dd_iodelay(us)

/* ---- PCI and MMIO (os2/pci.c) ------------------------------------------------------------------ */
#define ATH_VENDOR_ID   0x168C
#define AR9565_DEV_ID   0x0036                  /* QCA9565 / AR9565 (WB335), 1x1 2.4 GHz 802.11bgn     */
extern USHORT g_pci_bdf;                 /* bus << 8 | dev << 3 | fn, 0xFFFF = not found          */
extern USHORT g_pci_ven, g_pci_dev, g_pci_subven, g_pci_subdev;
extern UCHAR  g_pci_rev, g_pci_irq, g_pci_cls, g_pci_pin, g_pci_line;
extern UCHAR  g_irq_force;               /* PROTOCOL.INI IRQ = n                                  */
extern UCHAR  g_msi, g_msi_irq, g_nomsi, g_norm;    /* MSI in use / its vector / MSI = 0 / RM = 0 */
extern USHORT g_psd_attach_rc, g_msi_stage, g_msi_sirq, g_irq_calls, g_msi_ar, g_rm_stage;
extern long   g_msi_rc, g_rm_rc, g_rm_irq_rc;
extern ULONG  g_psd_tbl;
void   msi_init(void);                   /* INIT: find ACPI.PSD (ACPICA$)                          */
void   rm_register(void);                /* INIT: driver + adapter with the Resource Manager        */
extern ULONG  g_bar0;                    /* physical address of BAR0                              */
extern ULONG  g_bar_len;                 /* its size (sized at INIT)                              */
int    pci_find(void);                   /* 0 = found an AR9565                                   */
ULONG  pci_cfg_rd32(UCHAR reg);
void   pci_cfg_wr32(UCHAR reg, ULONG v);
USHORT pci_cfg_rd16(UCHAR reg);
void   pci_cfg_wr16(UCHAR reg, USHORT v);
int    pci_enable(void);                 /* memory space + bus master, ASPM off                   */
int    bar_map(void);                    /* flat 32-bit BAR0 mapping (KernVMAlloc KEE_VMA_PHYS)   */
ULONG  ath_rd(ULONG off);                /* one 32-bit MMIO read of BAR0 + off                    */
void   ath_wr(ULONG off, ULONG v);
int    irq_hook(void);                   /* MSI vector from ACPI.PSD, else the legacy line         */
void   hook_arm(void);
void   irq_unhook(void);
int    hook_init(void);
extern USHORT g_irq_hooked, g_irq_spurious, g_nbarsel;
extern ULONG  g_irq_count;

/* ---- Flat 32-bit DMA & Physical Memory (os2/mem.c) --------------------------------------------- */
typedef struct {
   UCHAR *va;                            /* flat 32-bit virtual address                           */
   ULONG  phys;                          /* 32-bit physical (= device DMA) address                */
} DMA;
int    mem_init(void);                   /* INIT: NDIS GDT selectors + contiguous DMA chunks      */
int    dma_get(USHORT size, DMA *d);     /* 8-byte aligned, zeroed; 0 = ok                        */
int    dma_get_al(USHORT size, USHORT align, DMA *d);
USHORT dma_free_bytes(void);
USHORT dma_nchunks(void);
USHORT dma_chunk_free(USHORT c);
int    dma_big_alloc(ULONG size, USHORT align, DMA *d);
void   dma_big_free(DMA *d);
void  *phys_ioremap(ULONG phys, ULONG size);
void   phys_iounmap(void *va);

/* GDT selectors reserved at INIT for 16-bit NDIS interoperability */
extern USHORT g_ndis_rx_sel[4];          /* 4 x low-memory NDIS ReceiveChain buffer pools         */
extern USHORT g_scr_tx_sel;              /* 1 interrupt-safe scratch selector for ptrType==0      */

/* ---- bring-up, reset, service (ath/main.c) ----------------------------------------------------- */
extern USHORT g_hw_ready, g_hw_failed, g_hw_state;
extern ULONG  g_mac_ver;                 /* AR_SREV version (0x2C0 = AR9565)                      */
extern USHORT g_mac_rev, g_eep_rd, g_txgain, g_rxgain, g_hw_caps_lo, g_card_flags;
extern UCHAR  g_mymac[6];                /* the address in use                                    */
extern UCHAR  g_cfgmac;                  /* 1: NETADDRESS from PROTOCOL.INI                        */
extern UCHAR  g_eep_mac[6];              /* the address in the EEPROM/OTP                         */
extern UCHAR  g_cur_ch;                  /* the channel the radio is tuned to                     */
extern USHORT g_resets, g_reset_fail, g_cal_runs, g_cal_done, g_fatal, g_need_reset;
extern ULONG  g_hw_isr_last;
extern short  g_noise;
int    ath_up(void);                     /* full bring-up; 0 = ready                              */
void   ath_down(void);
int    ath_set_channel(UCHAR ch);        /* task time: stop rx/tx, hardware reset, restart         */
void   ath_service(void);                /* receive, transmit status, calibration (task/hook)      */
int    ath_wait(USHORT *flag, USHORT ms);/* service until *flag != 0 or timeout; 0 = flag set      */
void   ath_settle(USHORT ms);            /* service for ms                                         */
USHORT ath_irq(void);                    /* interrupt time: 1 = ours                               */
void   ath_hook(void);                   /* context hook                                           */
void   ath_set_bss(UCHAR *bssid, USHORT aid);   /* BSSID / AID filter (NULL = none)              */
void   ath_set_rxfilter(USHORT joined);  /* 0: every beacon/probe response, 1: own BSS only        */
void   ath_set_slottime(USHORT short_slot);
int    ath_key_install(USHORT idx, UCHAR *key, UCHAR *mac);  /* CCMP key into the keycache          */
void   ath_key_reset(USHORT idx);
char  *ath_chip_name(void);

/* ---- receive (ath/recv.c) ---------------------------------------------------------------------- */
extern ULONG  g_rx_frames, g_rx_err, g_rx_crc, g_rx_decrypt_err, g_rx_phyerr, g_rx_toolong, g_rx_mgmt, g_rx_data;
extern ULONG  g_rx_beacons, g_rx_dropped;
extern USHORT g_rx_nbuf;
int    rx_alloc(void);                   /* buffers (once)                                        */
void   rx_start(void);                   /* post buffers, enable PCU receive                      */
void   rx_stop(void);
void   rx_tasklet(USHORT hp);            /* process completed buffers of one queue                */

/* ---- transmit (ath/xmit.c) --------------------------------------------------------------------- */
#define TXF_NOACK       0x0001           /* group-addressed: no acknowledgement                    */
#define TXF_LOWRATE     0x0002           /* lowest basic rate (management, EAPOL)                  */
#define TXF_PROTECT     0x0004           /* encrypt with the pairwise key (CCMP header inserted)   */
extern ULONG  g_tx_ok, g_tx_xretry, g_tx_err, g_tx_full, g_tx_queued, g_tx_compl;
extern USHORT g_tx_pending, g_tx_inhw, g_tx_rate_idx;
extern ULONG  g_tx_series[4];
int    tx_alloc(void);
void   tx_setup_queue(void);             /* after every hardware reset                            */
void   tx_drain(void);                   /* stop DMA, drop everything queued                       */
void   tx_tasklet(void);                 /* transmit status ring                                  */
int    tx_frame(UCHAR *f, USHORT len, USHORT flags); /* complete 802.11 frame; 0 = queued, -2 busy */
void   tx_rates_set(UCHAR *rates, USHORT n, UCHAR ht, UCHAR *mcs);  /* the AP's rate set           */
void   tx_rates_reset(void);
void   tx_key_set(USHORT keyix);         /* pairwise keycache index, 0xFFFF = none                */
char  *tx_rate_name(void);

/* ---- station state and scan table (ath/sta.c) -------------------------------------------------- */
#define NET_MAX         24
#define NET_IE_MAX      320
typedef struct {
   UCHAR  bssid[6];
   UCHAR  len;                               /* SSID length                                       */
   char   ssid[32];
   UCHAR  ch;
   signed char rssi;
   UCHAR  sec;                               /* privacy bit                                       */
   UCHAR  htc;                               /* HT capabilities element present                   */
   USHORT ielen;                             /* bytes in ie[] (12 fixed beacon bytes + elements)  */
   UCHAR  ie[NET_IE_MAX];
   ULONG  seen;
} net_t;
extern net_t  g_net[NET_MAX];
extern USHORT g_nnet;
extern USHORT g_joined, g_authorized, g_ptk_on, g_open_net, g_scanning_hw;
extern UCHAR  g_jbssid[6], g_jssid[32], g_jslen, g_jch;
extern USHORT g_jfail;                       /* reason of the last failed join                    */
extern UCHAR  g_jreq[200], g_jres[160];
extern USHORT g_jreqlen, g_jreslen, g_jcaps, g_jaid;
extern USHORT g_auth_status, g_assoc_status, g_link_lost;
extern UCHAR  g_use_ht, g_qos, g_forcech, g_dedup;
extern ULONG  g_rx_dedup, g_bcn_seen, g_bcn_lost;
extern UCHAR  g_country[3];
int    sta_scan(void);                       /* active scan of every allowed 2.4 GHz channel      */
void   sta_scan_clear(void);
void   sta_age(void);                        /* drop scan entries not heard for 30 s              */
void   sta_set_want(UCHAR *ssid, UCHAR len, USHORT open);
int    sta_join(UCHAR *want_bssid, USHORT any_bssid);  /* 0 = associated                          */
void   sta_leave(void);
void   sta_poll(void);                       /* request path: notice a lost link                  */
short  sta_rssi(void);
int    sta_key_add(UCHAR *key, USHORT klen, USHORT pairwise, UCHAR idx);
int    sta_key_remove(USHORT pairwise, UCHAR idx);
void   sta_rx_mgmt(UCHAR *f, USHORT len, short rssi);         /* every management frame             */
void   sta_rx_data(UCHAR *f, USHORT hdrlen, USHORT len, USHORT decrypted);  /* data frame (no FCS)  */
int    sta_tx(UCHAR *eth, USHORT len);       /* NDIS data: 0 = queued, -1 = no link, -2 = busy    */
int    sta_eapol_tx(UCHAR *eth, USHORT len);
USHORT sta_eapol_count(void);
USHORT sta_eapol_get(UCHAR *dst, USHORT max);
void   sta_tick(void);                       /* service path: beacon loss                         */
extern USHORT g_tx_busy_lock;

/* ---- NDIS and GenMAC (os2/ndis.c, os2/genmac.c) ------------------------------------------------ */
extern USHORT g_lannum;
void   ndis_setup_16(USHORT data16_sel, USHORT off_ndis16);
void   ndis_set_irq(UCHAR irq);
void   ndis_set_registered(USHORT ok);
int    ndis_set_mac(UCHAR *m);
UCHAR *ndis_rx_get(USHORT *handle);
void   ndis_rx_put(USHORT h, USHORT len);
void   ndis_rx_free(USHORT h);
void   ndis_hook_deliver(void);
void   qc_genmac_ioctl(RP_GENIOCTL *rp);
void   qc_shutdown(void);
void   nic_lock(void);
void   nic_unlock(void);

/* ---- device read/write (os2/dbg.c) ------------------------------------------------------------- */
void   qc_dev_open(USHORT sfn);
void   qc_dev_close(USHORT sfn);
void   qc_dev_write(USHORT sfn, ULONG phys, USHORT n);
USHORT qc_dev_read(USHORT sfn, ULONG phys, USHORT n);

/* ---- interrupt / context hook glue (os2/pci.c -> called from os2/rt32.asm) --------------------- */
USHORT __cdecl dd_irq_c(void);
void   __cdecl dd_hook_c(void);

#endif
