/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * main.c - bring-up, reset, channel changes, interrupt and service path, calibration, keys.
 *
 * What the Linux ath9k driver core does around its hardware layer for one station interface,
 * following ath9k/init.c (ath9k_init_softc, ath9k_init_pcoem_platform), ath9k/pci.c (bus ops),
 * ath9k/main.c (ath9k_start, ath_isr, ath9k_tasklet, ath_reset_internal), ath9k/link.c
 * (ath_ani_calibrate) and ath9k/common.c (ath9k_cmn_init_crypto). The hardware layer itself
 * (src/hal) is the Linux code.
 *
 * Execution contexts:
 *   interrupt   ath_irq(): read and acknowledge the interrupt cause, mask the chip, note the work
 *   hook/task   ath_service(): receive, transmit status, resets, calibration, beacon loss
 *   task        ath_up/ath_down/ath_set_channel and everything in sta.c (GenMAC requests)
 * ath_service is single-owner (a CPU that finds it busy leaves a note for the owner).
 */
#include "athp.h"
#include "ar9565_cards.h"

int ath_regd_init_os2(struct ath_regulatory *reg);

struct ath_hw g_ah;
static struct ath9k_hw_cal_data g_caldata;
static struct ieee80211_channel g_chans[14];

USHORT g_hw_ready, g_hw_failed, g_hw_state;
ULONG  g_mac_ver;
USHORT g_mac_rev, g_eep_rd, g_txgain, g_rxgain, g_hw_caps_lo, g_card_flags;
UCHAR  g_mymac[6], g_eep_mac[6], g_cur_ch;      /* g_cfgmac: os2/ndis.c */
USHORT g_resets, g_reset_fail, g_cal_runs, g_cal_done, g_fatal, g_need_reset;
ULONG  g_hw_isr_last;
short  g_noise = -95;
USHORT g_in_reset;
ULONG  g_rfilt;
ULONG  g_svc_runs;

static USHORT g_svc_lock, g_svc_again, g_killed;
static ULONG  g_intr;                         /* causes collected by the ISR for the service path */
static ULONG  g_t_long, g_t_short, g_t_ani, g_t_resetcal, g_t_tick;
static USHORT g_ani_on;

#define TXPOWER_LIMIT   40                    /* 20 dBm, in 0.5 dB steps (mac80211's default)     */

/* ---- register access and bus operations (ath9k/init.c, ath9k/pci.c) ------------------------ */
static unsigned int reg_read(void *hw_priv, u32 off)
{
   (void)hw_priv;
   return (unsigned int)ath_rd(off);
}

static void reg_write(void *hw_priv, u32 val, u32 off)
{
   (void)hw_priv;
   ath_wr(off, val);
}

static void reg_multi_read(void *hw_priv, u32 *addr, u32 *val, u16 count)
{
   u16 i;

   (void)hw_priv;
   for (i = 0; i < count; i++)
      val[i] = ath_rd(addr[i]);
}

static u32 reg_rmw(void *hw_priv, u32 off, u32 set, u32 clr)
{
   u32 v;
   USHORT fl = rt_irq_save();

   (void)hw_priv;
   v = ath_rd(off);
   v = (v & ~clr) | set;
   ath_wr(off, v);
   rt_irq_restore(fl);
   return v;
}

static void bus_read_cachesize(struct ath_common *common, int *csz)
{
   (void)common;
   *csz = g_pci_cls ? g_pci_cls : (32 >> 2);  /* in dwords, as in config space              */
}

static bool bus_eeprom_read(struct ath_common *common, u32 off, u16 *data)
{
   struct ath_hw *ah = common->ah;

   (void)REG_READ(ah, AR5416_EEPROM_OFFSET + (off << AR5416_EEPROM_S));
   if (!ath9k_hw_wait(ah, AR_EEPROM_STATUS_DATA(ah),
                      AR_EEPROM_STATUS_DATA_BUSY | AR_EEPROM_STATUS_DATA_PROT_ACCESS, 0,
                      AH_WAIT_TIMEOUT))
      return false;
   *data = MS(REG_READ(ah, AR_EEPROM_STATUS_DATA(ah)), AR_EEPROM_STATUS_DATA_VAL);
   return true;
}

static void bus_aspm_init(struct ath_common *common)
{
   (void)common;                              /* ASPM stays off (pci_enable turned it off)   */
}

static void ps_nop(struct ath_common *common)
{
   (void)common;
}

static const struct ath_bus_ops g_bus_ops = {
   ATH_PCI, bus_read_cachesize, bus_eeprom_read, NULL, bus_aspm_init
};
static const struct ath_ps_ops g_ps_ops = { ps_nop, ps_nop };

/* paprd is not done by this driver (ath9k/ar9003_paprd.c is not compiled) */
bool ar9003_is_paprd_enabled(struct ath_hw *ah)
{
   (void)ah;
   return false;
}

/* highest 2.4 GHz channel of the regulatory domain: 11 in FCC domains, 13 elsewhere (12 and 13
 * are scanned passively, as cfg80211's world regulatory domain does) */
UCHAR ath_max_channel(void)
{
   return (UCHAR)(COMMON->regulatory.region == NL80211_DFS_FCC ? 11 : 13);
}

char *ath_chip_name(void)
{
   if (g_mac_ver != AR_SREV_VERSION_9565)
      return "unknown";
   return g_mac_rev >= AR_SREV_REVISION_9565_11 ? "AR9565 1.1" : "AR9565 1.0";
}

/* ---- channels -------------------------------------------------------------------------------- */
static void init_channels(void)
{
   USHORT i;

   for (i = 0; i < 14; i++) {
      struct ieee80211_channel *c = &g_chans[i];
      struct ath9k_channel *h = &AH->channels[i];

      c->band = NL80211_BAND_2GHZ;
      c->center_freq = (i == 13) ? 2484 : 2412 + 5 * i;
      c->hw_value = i;
      c->max_power = 20;
      c->max_reg_power = 20;
      c->max_antenna_gain = 0;
      h->chan = c;
      h->channel = (u16)c->center_freq;
      h->channelFlags = CHANNEL_HT;            /* HT20 (legacy access points too, as is harmless) */
      h->noisefloor = 0;
   }
}

static struct ath9k_channel *chan_of(UCHAR ch)
{
   if (ch < 1 || ch > 14)
      ch = 1;
   return &AH->channels[ch - 1];
}

/* ---- interrupts ------------------------------------------------------------------------------ */
#define SCHED_INTR (ATH9K_INT_FATAL | ATH9K_INT_BB_WATCHDOG | ATH9K_INT_RXORN | ATH9K_INT_RXEOL | \
                    ATH9K_INT_RX | ATH9K_INT_RXLP | ATH9K_INT_RXHP | ATH9K_INT_TX | ATH9K_INT_BMISS | \
                    ATH9K_INT_CST | ATH9K_INT_GTT | ATH9K_INT_TSFOOR | ATH9K_INT_GENTIMER)

/* Interrupt time (ath9k/main.c ath_isr). 1 = the interrupt was ours. */
USHORT ath_irq(void)
{
   struct ath_hw *ah = AH;
   enum ath9k_int status = 0;
   u32 sync = 0;

   if (!g_hw_ready || g_in_reset)
      return 0;
   if (!ath9k_hw_intrpend(ah))
      return 0;
   ath9k_hw_getisr(ah, &status, &sync);       /* clears the cause                            */
   status &= ah->imask;
   g_hw_isr_last = (ULONG)status;
   if (!status)
      return 1;
   g_intr |= (ULONG)status;
   if (status & ATH9K_INT_FATAL)
      g_need_reset = 1;
   if ((ah->config.hw_hang_checks & HW_BB_WATCHDOG) && (status & ATH9K_INT_BB_WATCHDOG))
      g_need_reset = 1;
   if (status & ATH9K_INT_TXURN)
      ath9k_hw_updatetxtriglevel(ah, true);
   if (status & ATH9K_INT_RXEOL) {
      ah->imask &= ~(ATH9K_INT_RXEOL | ATH9K_INT_RXORN);
      ath9k_hw_set_interrupts(ah);
   }
   if (status & SCHED_INTR) {
      ath9k_hw_kill_interrupts(ah);           /* everything off until the service path ran   */
      g_killed = 1;
   }
   return 1;
}

void ath_hook(void)
{
   ath_service();
}

/* ---- reset (ath9k/main.c ath_reset_internal, ath_prepare_reset, ath_complete_reset) ---------- */
static void start_ani(void)
{
   ULONG now = qc_ms();

   g_t_long = g_t_short = g_t_ani = g_t_resetcal = now;
   COMMON->ani.caldone = false;
   g_cal_done = 0;
   g_ani_on = 1;
}

static int hw_reset(struct ath9k_channel *chan, int fastcc)
{
   struct ath_hw *ah = AH;
   struct ath9k_hw_cal_data *cal = g_scanning_hw ? NULL : &g_caldata;
   USHORT fl;
   int r;

   g_in_reset = 1;
   g_ani_on = 0;
   ath9k_hw_disable_interrupts(ah);
   rx_stop();
   tx_drain();
   fl = rt_irq_save();
   g_intr = 0;
   g_killed = 0;
   rt_irq_restore(fl);
   r = ath9k_hw_reset(ah, chan, cal, fastcc ? true : false);
   if (r && fastcc)
      r = ath9k_hw_reset(ah, chan, cal, false);
   g_resets++;
   if (r) {
      g_reset_fail++;
      qc_err("hardware reset failed", (ULONG)(long)r);
   }
   ath9k_hw_write_associd(ah);
   rx_start();
   tx_setup_queue();
   ath9k_hw_set_txpowerlimit(ah, TXPOWER_LIMIT, false);
   ah->imask |= ATH9K_INT_RXEOL | ATH9K_INT_RXORN;
   ath9k_hw_set_interrupts(ah);
   g_in_reset = 0;
   ath9k_hw_enable_interrupts(ah);
   g_cur_ch = (UCHAR)(chan->chan->hw_value + 1);
   if (!g_scanning_hw && g_joined)
      start_ani();
   return r;
}

/* Task time: tune to channel ch (fast channel change where the hardware layer can). */
int ath_set_channel(UCHAR ch)
{
   int r;

   if (!g_hw_ready)
      return -1;
   while (rt_lock_try(&g_svc_lock, (USHORT)(rt_cpu_id() + 1)))
      qc_msleep(1);                              /* the service path runs on another CPU         */
   r = hw_reset(chan_of(ch), 1);
   rt_lock_release(&g_svc_lock);
   return r;
}

/* ---- calibration (ath9k/link.c ath_ani_calibrate) -------------------------------------------- */
#define ATH_STA_SHORT_CALINTERVAL  1000UL
#define ATH_LONG_CALINTERVAL      30000UL
#define ATH_RESTART_CALINTERVAL 1200000UL

static void calibrate(void)
{
   struct ath_hw *ah = AH;
   struct ath_common *common = COMMON;
   ULONG now = qc_ms();
   int longcal = 0, shortcal = 0, ani = 0;

   if ((now - g_t_long) >= ATH_LONG_CALINTERVAL) {
      longcal = 1;
      g_t_long = now;
   }
   if (!common->ani.caldone) {
      if ((now - g_t_short) >= ATH_STA_SHORT_CALINTERVAL) {
         shortcal = 1;
         g_t_short = now;
         g_t_resetcal = now;
      }
   } else if ((now - g_t_resetcal) >= ATH_RESTART_CALINTERVAL) {
      common->ani.caldone = ath9k_hw_reset_calvalid(ah);
      if (common->ani.caldone)
         g_t_resetcal = now;
   }
   if ((now - g_t_ani) >= (ULONG)ah->config.ani_poll_interval) {
      ani = 1;
      g_t_ani = now;
   }
   if (ani)
      ath9k_hw_ani_monitor(ah, ah->curchan);
   if (longcal || shortcal) {
      int r = ath9k_hw_calibrate(ah, ah->curchan, ah->rxchainmask, longcal ? true : false);

      g_cal_runs++;
      if (r < 0) {
         common->ani.caldone = 0;
         g_need_reset = 1;
         return;
      }
      common->ani.caldone = r ? true : false;
      g_cal_done = (USHORT)(r ? 1 : 0);
      g_noise = (short)ah->noise;
   }
}

/* ---- service path (ath9k/main.c ath9k_tasklet) ------------------------------------------------ */
static void service_once(void)
{
   struct ath_hw *ah = AH;
   ULONG  st;
   USHORT fl, killed;

   fl = rt_irq_save();
   st = g_intr;
   g_intr = 0;
   killed = g_killed;
   g_killed = 0;
   rt_irq_restore(fl);

   if (g_need_reset && ah->curchan) {
      g_need_reset = 0;
      if (st & ATH9K_INT_FATAL)
         g_fatal++;
      hw_reset(ah->curchan, 0);
      return;                                    /* the reset enabled the interrupts again       */
   }
   /* Both receive queues and the transmit status ring are looked at on every run: the service
    * path also runs from the request path, which keeps the driver going without interrupts. */
   rx_tasklet(1);
   rx_tasklet(0);
   tx_tasklet();
   if (!(ah->imask & ATH9K_INT_RXEOL)) {         /* buffers were given back: RXEOL on again       */
      ah->imask |= ATH9K_INT_RXEOL | ATH9K_INT_RXORN;
      if (!killed)
         ath9k_hw_set_interrupts(ah);
   }
   if (killed)
      ath9k_hw_resume_interrupts(ah);

   if (g_ani_on && g_joined && !g_scanning_hw && ah->curchan)
      calibrate();
   if ((long)(qc_ms() - g_t_tick) >= 100L) {
      g_t_tick = qc_ms();
      sta_tick();
   }
}

void ath_service(void)
{
   USHORT id = (USHORT)(rt_cpu_id() + 1);

   if (!g_hw_ready || g_in_reset)
      return;
   if (rt_lock_try(&g_svc_lock, id)) {
      g_svc_again = 1;
      return;
   }
   do {
      g_svc_again = 0;
      g_svc_runs++;
      service_once();
   } while (g_svc_again);
   rt_lock_release(&g_svc_lock);
}

int ath_wait(USHORT *flag, USHORT ms)
{
   ULONG t0 = qc_ms();

   for (;;) {
      ath_service();
      if (*flag)
         return 0;
      if ((long)(qc_ms() - t0) > (long)ms)
         return -1;
      qc_msleep(2);
   }
}

void ath_settle(USHORT ms)
{
   ULONG t0 = qc_ms();

   while ((long)(qc_ms() - t0) < (long)ms) {
      ath_service();
      qc_msleep(2);
   }
}

/* ---- BSS state ---------------------------------------------------------------------------------- */
void ath_set_bss(UCHAR *bssid, USHORT aid)
{
   struct ath_common *common = COMMON;

   if (bssid)
      memcpy(common->curbssid, bssid, 6);
   else
      memset(common->curbssid, 0, 6);
   common->curaid = aid;
   ath9k_hw_write_associd(AH);
   if (bssid && aid)
      start_ani();
   else
      g_ani_on = 0;
}

/* ath9k/recv.c ath_calcrxfilter for a station */
void ath_set_rxfilter(USHORT joined)
{
   ULONG f = ATH9K_RX_FILTER_UCAST | ATH9K_RX_FILTER_BCAST | ATH9K_RX_FILTER_MCAST;

   f |= joined ? ATH9K_RX_FILTER_MYBEACON : ATH9K_RX_FILTER_BEACON;
   f |= ATH9K_RX_FILTER_CONTROL_WRAPPER;         /* AR9462 / AR9565                            */
   g_rfilt = f;
   if (g_hw_ready)
      ath9k_hw_setrxfilter(AH, (u32)f);
}

void ath_set_slottime(USHORT short_slot)
{
   AH->slottime = short_slot ? 9 : 20;
   if (g_hw_ready)
      ath9k_hw_init_global_settings(AH);
}

/* ---- keys (ath/key.c ath_key_config for CCMP) -------------------------------------------------- */
int ath_key_install(USHORT idx, UCHAR *key, UCHAR *mac)
{
   struct ath_keyval hk;

   memset(&hk, 0, sizeof(hk));
   hk.kv_type = ATH_CIPHER_AES_CCM;
   hk.kv_len = 16;
   memcpy(hk.kv_val, key, 16);
   if (!ath_hw_set_keycache_entry(COMMON, idx, &hk, mac))
      return -1;
   set_bit(idx, COMMON->keymap);
   set_bit(idx, COMMON->ccmp_keymap);
   return 0;
}

void ath_key_reset(USHORT idx)
{
   ath_hw_keyreset(COMMON, idx);
   clear_bit(idx, COMMON->keymap);
   clear_bit(idx, COMMON->ccmp_keymap);
}

/* ---- bring-up (ath9k_init_softc, ath9k_init_device, ath9k_start) ----------------------------- */
static void card_flags(void)
{
   USHORT i;

   g_card_flags = ATH9K_PCI_BT_ANT_DIV;            /* not listed: as Linux's catch-all entry     */
   for (i = 0; i < ARRAY_SIZE(ar9565_cards); i++)
      if (ar9565_cards[i].subven == g_pci_subven && ar9565_cards[i].subdev == g_pci_subdev) {
         g_card_flags = ar9565_cards[i].flags;
         break;
      }
}

int ath_up(void)
{
   struct ath_hw *ah = AH;
   struct ath_common *common = COMMON;
   USHORT i;
   int r;

   if (g_hw_ready)
      return 0;
   g_hw_failed = 0;
   g_hw_state = 1;
   tstr("[" DRV_NAME " up]");
   if (pci_enable() || bar_map()) {
      qc_err("PCI/BAR0 setup failed", 0UL);
      goto fail;
   }
   g_hw_state = 2;
   card_flags();

   memset(ah, 0, sizeof(*ah));
   ah->hw_version.devid = AR9300_DEVID_AR9565;
   ah->hw_version.subvendorid = g_pci_subven;
   ah->ah_flags |= AH_USE_EEPROM;
   ah->led_pin = -1;
   ah->reg_ops.read = reg_read;
   ah->reg_ops.multi_read = reg_multi_read;
   ah->reg_ops.write = reg_write;
   ah->reg_ops.rmw = reg_rmw;
   ah->opmode = NL80211_IFTYPE_STATION;
   common->ops = &ah->reg_ops;
   common->bus_ops = &g_bus_ops;
   common->ps_ops = &g_ps_ops;
   common->ah = ah;
   common->priv = NULL;
   common->hw = NULL;
   common->debug_mask = 0;
   common->btcoex_enabled = false;
   common->disable_ani = false;
   if (g_card_flags & ATH9K_PCI_LED_ACT_HI)
      ah->config.led_active_high = true;
   {
      int csz;

      bus_read_cachesize(common, &csz);
      common->cachelsz = (u16)(csz << 2);
   }
   init_channels();

   r = ath9k_hw_init(ah);
   g_mac_ver = ah->hw_version.macVersion;
   g_mac_rev = (USHORT)ah->hw_version.macRev;
   if (r) {
      qc_err("hardware init failed", (ULONG)(long)r);
      goto fail;
   }
   if (g_mac_ver != AR_SREV_VERSION_9565) {         /* the hardware layer is built for AR9565 only */
      qc_err("not an AR9565, MAC version", g_mac_ver);
      ath9k_hw_deinit(ah);
      goto fail;
   }
   g_hw_state = 3;

   /* ath9k_init_pcoem_platform */
   if ((g_card_flags & (ATH9K_PCI_AR9565_1ANT | ATH9K_PCI_AR9565_2ANT)) &&
       !(g_card_flags & ATH9K_PCI_BT_ANT_DIV))
      ah->caps.hw_caps &= ~ATH9K_HW_CAP_ANT_DIV_COMB;
   if (g_card_flags & ATH9K_PCI_BT_ANT_DIV)
      ah->caps.hw_caps |= ATH9K_HW_CAP_BT_ANT_DIV;
   if (g_card_flags & ATH9K_PCI_D3_L1_WAR)
      ah->config.pcie_waen = 0x0040473b;
   ah->config.pll_pwrsave = 1;
   g_hw_caps_lo = (USHORT)ah->caps.hw_caps;
   g_txgain = (USHORT)ar9003_hw_get_tx_gain_idx(ah);
   g_rxgain = (USHORT)ar9003_hw_get_rx_gain_idx(ah);

   /* regulatory domain from the EEPROM (ath_regd_init without cfg80211) */
   ath_regd_init_os2(&common->regulatory);
   g_eep_rd = common->regulatory.current_rd;
   g_country[0] = common->regulatory.alpha2[0];
   g_country[1] = common->regulatory.alpha2[1];
   g_country[2] = 0;

   /* ath9k_cmn_init_crypto */
   common->keymax = AR_KEYTABLE_SIZE;
   if (ah->misc_mode & AR_PCU_MIC_NEW_LOC_ENA)
      common->crypt_caps |= ATH_CRYPT_CAP_MIC_COMBINED;
   for (i = 0; i < common->keymax; i++)
      ath_hw_keyreset(common, i);

   /* addresses */
   memcpy(g_eep_mac, common->macaddr, 6);
   if (g_cfgmac)
      memcpy(common->macaddr, g_mymac, 6);
   else
      memcpy(g_mymac, common->macaddr, 6);
   memset(common->bssidmask, 0xFF, 6);
   memset(common->curbssid, 0, 6);
   common->curaid = 0;
   ndis_set_mac(g_mymac);

   if (rx_alloc() || tx_alloc()) {
      qc_err("DMA memory for rings", 0UL);
      goto fail;
   }
   g_hw_state = 4;

   ath_set_rxfilter(0);
   ah->imask = ATH9K_INT_TX | ATH9K_INT_RXEOL | ATH9K_INT_RXORN | ATH9K_INT_FATAL | ATH9K_INT_GLOBAL |
               ATH9K_INT_RXHP | ATH9K_INT_RXLP;
   if (ah->config.hw_hang_checks & HW_BB_WATCHDOG)
      ah->imask |= ATH9K_INT_BB_WATCHDOG;
   /* The interrupt first: an MSI vector from ACPI.PSD (the PSD sets up the card's MSI capability),
    * else the legacy line. The chip's own MSI switch (AR_PCIE_MSI, AR_INTCFG) is set by the hardware
    * layer in the reset when ah->msi_enabled is, as Linux's ath9k with use_msi. Without any
    * interrupt the request path still polls. */
   if (hook_init() == 0)
      irq_hook();
   ah->msi_enabled = g_msi ? true : false;
   ah->msi_reg = 0;
   g_hw_ready = 1;                                  /* the service path may run from here on     */
   g_in_reset = 1;
   /* ath9k_start: interrupts count as disabled once (reference -1), so the enable after the
    * first reset brings the count to 0 and really turns them on */
   atomic_set(&ah->intr_ref_cnt, -1);
   r = ath9k_hw_reset(ah, chan_of(g_forcech ? g_forcech : 1), NULL, false);
   if (r) {
      g_hw_ready = 0;
      qc_err("first hardware reset failed", (ULONG)(long)r);
      goto fail;
   }
   g_resets++;
   g_cur_ch = (UCHAR)(g_forcech ? g_forcech : 1);
   rx_start();
   tx_setup_queue();
   ath9k_hw_set_txpowerlimit(ah, TXPOWER_LIMIT, false);
   ath9k_hw_set_interrupts(ah);
   g_in_reset = 0;
   ath9k_hw_enable_interrupts(ah);
   ath9k_hw_reset_tsf(ah);
   g_noise = (short)ah->noise;
   g_hw_state = 5;
   tstr("[" DRV_NAME " ready "); tstr(ath_chip_name()); tstr("]"); tnl();
   return 0;

fail:
   g_hw_ready = 0;
   g_hw_failed = 1;
   return -1;
}

void ath_down(void)
{
   struct ath_hw *ah = AH;

   if (!g_hw_ready)
      return;
   g_in_reset = 1;
   ath9k_hw_disable_interrupts(ah);
   rx_stop();
   tx_drain();
   ath9k_hw_phy_disable(ah);
   ath9k_hw_configpcipowersave(ah, true);
   ath9k_hw_setpower(ah, ATH9K_PM_FULL_SLEEP);
   g_hw_ready = 0;
   g_in_reset = 0;
   g_hw_state = 0;
}
