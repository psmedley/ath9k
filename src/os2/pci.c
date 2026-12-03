/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * pci.c - PCI discovery, flat 32-bit BAR0 MMIO, IRQ entry, and serialized 16-bit context hook.
 */
#include "drv.h"

#define PCI_ADDR_PORT   0x0CF8
#define PCI_DATA_PORT   0x0CFC

#define PCI_CMD_MEM     0x0002
#define PCI_CMD_MASTER  0x0004
#define PCI_CMD_INTXDIS 0x0400

USHORT g_pci_bdf = 0xFFFF;
USHORT g_pci_ven, g_pci_dev, g_pci_subven, g_pci_subdev;
UCHAR  g_pci_rev, g_pci_irq, g_pci_cls;
ULONG  g_bar0;
ULONG  g_bar_len = 0x00080000UL;                /* AR9565 BAR0 is 512 KB; sized in pci_find()     */

static volatile UCHAR *g_bar0_va;
USHORT g_nbarsel;                               /* 1 when flat BAR0 mapping is active           */
USHORT g_irq_hooked, g_irq_spurious;
ULONG  g_irq_count;

/* ---- PCI configuration mechanism #1 ------------------------------------------------- */
static ULONG cfg_addr(USHORT bdf, UCHAR reg)
{
   return 0x80000000UL | ((ULONG)bdf << 8) | ((ULONG)(reg & 0xFC));
}

static ULONG cfg_rd(USHORT bdf, UCHAR reg)
{
   USHORT fl;
   ULONG  v;

   fl = rt_irq_save();
   dd_outpd(PCI_ADDR_PORT, cfg_addr(bdf, reg));
   v = dd_inpd(PCI_DATA_PORT);
   rt_irq_restore(fl);
   return v;
}

static void cfg_wr(USHORT bdf, UCHAR reg, ULONG v)
{
   USHORT fl;

   fl = rt_irq_save();
   dd_outpd(PCI_ADDR_PORT, cfg_addr(bdf, reg));
   dd_outpd(PCI_DATA_PORT, v);
   rt_irq_restore(fl);
}

ULONG  pci_cfg_rd32(UCHAR reg)          { return cfg_rd(g_pci_bdf, reg); }
void   pci_cfg_wr32(UCHAR reg, ULONG v) { cfg_wr(g_pci_bdf, reg, v); }

USHORT pci_cfg_rd16(UCHAR reg)
{
   ULONG v = cfg_rd(g_pci_bdf, reg);
   return (USHORT)((reg & 2) ? (v >> 16) : (v & 0xFFFFUL));
}

void pci_cfg_wr16(UCHAR reg, USHORT val)
{
   ULONG v = cfg_rd(g_pci_bdf, reg);
   if (reg & 2) v = (v & 0x0000FFFFUL) | ((ULONG)val << 16);
   else         v = (v & 0xFFFF0000UL) | (ULONG)val;
   cfg_wr(g_pci_bdf, reg, v);
}

/* Size BAR0 the standard way: memory decode off, write all ones, read the mask back, restore. */
static ULONG bar_size(USHORT bdf)
{
   ULONG cmd = cfg_rd(bdf, 0x04), old = cfg_rd(bdf, 0x10), m;

   cfg_wr(bdf, 0x04, cmd & ~(ULONG)PCI_CMD_MEM);
   cfg_wr(bdf, 0x10, 0xFFFFFFFFUL);
   m = cfg_rd(bdf, 0x10) & 0xFFFFFFF0UL;
   cfg_wr(bdf, 0x10, old);
   cfg_wr(bdf, 0x04, cmd);
   if (!m)
      return 0x00080000UL;
   m = ~m + 1UL;
   if (m < 0x00020000UL || m > 0x00400000UL)       /* the registers used end below 128 KB          */
      m = 0x00080000UL;
   return m;
}

/* Find the first 168C:0036 (AR9565 / QCA9565) PCI function. */
int pci_find(void)
{
   USHORT bus, dev, fn, bdf;
   U32    id, r;

   for (bus = 0; bus < 256; bus++)
      for (dev = 0; dev < 32; dev++)
         for (fn = 0; fn < 8; fn++) {
            bdf = (USHORT)((bus << 8) | (dev << 3) | fn);
            id.l = cfg_rd(bdf, 0x00);
            if (id.w[0] == 0xFFFF) {
               if (fn == 0) break;
               continue;
            }
            if (id.w[0] == ATH_VENDOR_ID && id.w[1] == AR9565_DEV_ID) {
               g_pci_bdf = bdf;
               g_pci_ven = id.w[0];
               g_pci_dev = id.w[1];
               r.l = cfg_rd(bdf, 0x08);
               g_pci_rev = r.b[0];
               r.l = cfg_rd(bdf, 0x0C);
               g_pci_cls = r.b[0];
               r.l = cfg_rd(bdf, 0x2C);
               g_pci_subven = r.w[0];
               g_pci_subdev = r.w[1];
               r.l = cfg_rd(bdf, 0x3C);
               g_pci_irq = r.b[0];
               r.l = cfg_rd(bdf, 0x10);
               g_bar0 = r.l & 0xFFFFFFF0UL;
               if ((r.b[0] & 0x06) == 0x04 && cfg_rd(bdf, 0x14) != 0UL) {
                  qc_err("BAR0 is above 4 GB, not reachable", cfg_rd(bdf, 0x14));
                  g_bar0 = 0;
               }
               if (g_bar0)
                  g_bar_len = bar_size(bdf);
               return 0;
            }
            if (fn == 0) {
               r.l = cfg_rd(bdf, 0x0C);
               if (!(r.b[2] & 0x80)) break;
            }
         }
   return -1;
}

/* Memory decode and bus mastering on, INTx allowed; ASPM L0s/L1 off (ath9k runs without ASPM here). */
int pci_enable(void)
{
   USHORT cmd, st;
   UCHAR  cap;
   USHORT guard = 0;

   cmd = pci_cfg_rd16(0x04);
   cmd |= PCI_CMD_MEM | PCI_CMD_MASTER;
   cmd &= ~PCI_CMD_INTXDIS;
   pci_cfg_wr16(0x04, cmd);

   st = pci_cfg_rd16(0x06);
   if (!(st & 0x0010))
      return 0;
   cap = (UCHAR)(pci_cfg_rd16(0x34) & 0xFC);
   while (cap && guard++ < 48) {
      U32 c;

      c.l = pci_cfg_rd32(cap);
      if (c.b[0] == 0x01) {                    /* power management: to D0 (pci_enable_device) */
         USHORT pm = pci_cfg_rd16((UCHAR)(cap + 4));

         if (pm & 0x0003) {
            pci_cfg_wr16((UCHAR)(cap + 4), (USHORT)(pm & ~0x0003));
            qc_msleep(10);                      /* D3hot -> D0 recovery time                    */
         }
      } else if (c.b[0] == 0x10) {             /* PCI Express: ASPM L0s/L1 off                   */
         USHORT lc = pci_cfg_rd16((UCHAR)(cap + 0x10));

         pci_cfg_wr16((UCHAR)(cap + 0x10), (USHORT)(lc & ~0x0003));
      }
      cap = (UCHAR)(c.b[1] & 0xFC);
   }
   return 0;
}

/* ---- Flat 32-bit BAR0 MMIO (one mapping of the whole BAR) ------------------------------------ */
int bar_map(void)
{
   if (g_bar0_va)
      return 0;
   if (!g_bar0)
      return -1;
   g_bar0_va = (volatile UCHAR *)phys_ioremap(g_bar0, g_bar_len ? g_bar_len : 0x00080000UL);
   if (!g_bar0_va)
      return -2;
   g_nbarsel = 1;
   return 0;
}

ULONG ath_rd(ULONG off)
{
   if (!g_bar0_va || off + 4 > g_bar_len)
      return 0xFFFFFFFFUL;
   return *(volatile ULONG *)(g_bar0_va + off);
}

void ath_wr(ULONG off, ULONG v)
{
   if (!g_bar0_va || off + 4 > g_bar_len)
      return;
   *(volatile ULONG *)(g_bar0_va + off) = v;
}

/* ---- Serialized 16-bit DevHlp context hook (SMP-safe with OS/2 TCPIP/SOCKETS.SYS) --- */
static ULONG  g_hook;
static USHORT g_hook_ok;
ULONG         g_hook_runs, g_hook_ms;
USHORT        g_hook_armfail, g_lat_max;
ULONG         g_lat_n;
ULONG         g_lat_sum;
static ULONG  g_irq_t;

int hook_init(void)
{
   USHORT rc;

   if (g_hook_ok)
      return 0;
   KernSerialize16BitDD();
   rc = dd_dh_alloc_ctxhook(dd_ctxhook_offset(), &g_hook);
   KernUnserialize16BitDD();
   if (rc != 0)
      return -1;
   g_hook_ok = 1;
   return 0;
}

void hook_arm(void)
{
   if (g_hook_ok && dd_dh_arm_ctxhook(0UL, g_hook) != 0)
      g_hook_armfail++;
}

/* Called from startup16.asm:ctxhook_entry_16 -> rt32.asm:CTXHOOK32_ */
void __cdecl dd_hook_c(void)
{
   ULONG  t_in = qc_ms();
   USHORT d = (USHORT)(t_in - g_irq_t);

   if (d < 1000) {
      if (d > g_lat_max) g_lat_max = d;
      g_lat_sum += d;
      g_lat_n++;
   }
   g_hook_runs++;
   ath_hook();
   ndis_hook_deliver();
   g_hook_ms += qc_ms() - t_in;
}

/* Interrupt time (called from startup16.asm:irq_entry_16 -> rt32.asm:IRQ32_). */
USHORT __cdecl dd_irq_c(void)
{
   if (!g_bar0_va || !ath_irq()) {
      g_irq_spurious++;
      return 0;
   }
   g_irq_count++;
   g_irq_t = qc_ms();
   dd_dh_eoi(g_pci_irq);
   hook_arm();
   return 1;
}

int irq_hook(void)
{
   USHORT rc;

   if (g_irq_hooked)
      return 0;
   if (g_pci_irq == 0 || g_pci_irq == 0xFF)
      return -1;
   KernSerialize16BitDD();
   rc = dd_dh_setirq(dd_irq_offset(), g_pci_irq, 1);
   KernUnserialize16BitDD();
   if (rc)
      return -2;
   g_irq_hooked = 1;
   return 0;
}

void irq_unhook(void)
{
   if (g_irq_hooked) {
      KernSerialize16BitDD();
      dd_dh_unsetirq(g_pci_irq);
      KernUnserialize16BitDD();
      g_irq_hooked = 0;
   }
}
