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
UCHAR  g_pci_rev, g_pci_irq, g_pci_cls, g_pci_pin, g_irq_force;
UCHAR  g_pci_line;                                  /* the legacy line from config space at INIT (the PSD zeroes 0x3C) */
UCHAR  g_msi, g_msi_irq, g_nomsi, g_norm;           /* MSI vector from ACPI.PSD; PROTOCOL.INI MSI = 0 / RM = 0 turn them off */
USHORT g_psd_attach_rc = 0xFFFF, g_msi_stage;
USHORT g_msi_sirq = 0xEEEE, g_irq_calls, g_msi_ar = 0xEEEE;
long   g_msi_rc = -99;
ULONG  g_psd_tbl;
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
               g_pci_line = r.b[0];
               g_pci_pin = r.b[1];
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
      if (g_msi) {                                     /* an MSI vector is ours alone: always acknowledge it */
         dd_dh_eoi(g_pci_irq);
         return 1;
      }
      return 0;
   }
   g_irq_count++;
   g_irq_t = qc_ms();
   dd_dh_eoi(g_pci_irq);
   hook_arm();
   return 1;
}

/* ---- MSI through ACPI.PSD (the interface OS/2's own AHCI/NVMe/e1000 drivers use: PsdMsiAlloc in Drv32) --------------
 * msi_init (INIT time) finds the ACPICA$ IDC. msi_alloc (bring-up) fetches the PSD function table, negotiates the interface
 * version and asks function 0 for one MSI vector for our bus/device/function; the PSD programs the card's MSI capability.
 * Find a device driver's IDC entry by walking the driver chain, like Drv32's Dev32Help_FindDD (DevHlp AttachDD faults inside
 * the kernel when it meets a header whose selector is not valid yet). att = { ofs, cs, idcofs, idccs, 0, ds } */
static UCHAR *rb_lin;
static ULONG  rb_far;

static int idc_setup(void)
{
   if (rb_lin)
      return 0;
   rb_far = dd_rm16_far();
   rb_lin = (UCHAR *)rt_virt16_to_lin(rb_far);
   return rb_lin ? 0 : -1;
}

static int drv_find(const char *name8, USHORT *att)
{
   UCHAR *base, *h;
   ULONG  nx;
   USHORT n, i;

   base = (UCHAR *)KernSelToFlat(0x700000UL);
   if (!base)
      return -1;
   h = base + *(USHORT *)(base + *(USHORT *)(base + 0x0A));
   for (n = 0; n < 64 && h; n++) {
      for (i = 0; i < 8 && h[0x0A + i] == (UCHAR)name8[i]; i++) ;
      if (i == 8) {
         att[0] = *(USHORT *)(h + 6);
         att[1] = *(USHORT *)(h + 0x12);
         att[2] = *(USHORT *)(h + 8);
         att[3] = *(USHORT *)(h + 0x12);
         att[4] = 0;
         att[5] = *(USHORT *)(h + 0x14);
         return 0;
      }
      nx = *(ULONG *)h;
      if (nx == 0xFFFFFFFFUL)
         break;
      h = (UCHAR *)KernSelToFlat(nx);
   }
   return -2;
}

/* ---- Resource Manager registration (RESMGR$), the same calls Drv32's Rm1* wrappers make --------------------------------
 * The structures live in the DATA16 block rm_blk (the RM wants 16:16 pointers). Layout of that 256-byte block: */
#define RB_HDRV   0x00        /* ULONG driver handle                    */
#define RB_HADP   0x04        /* ULONG adapter handle                   */
#define RB_AHRES  0x08        /* AHRESOURCE: ULONG count, handles       */
#define RB_DRV    0x20        /* DRIVERSTRUCT (28 bytes)                */
#define RB_ADS    0x40        /* ADAPTERSTRUCT (24 bytes)               */
#define RB_ADJ    0x58        /* ADJUNCT (10 bytes)                     */
#define RB_RES    0x68        /* RESOURCESTRUCT (20 bytes)              */
#define RB_HRES   0x80        /* ULONG resource handle (out)            */
#define RB_NAME   0x90
#define RB_DESC   0xA0
#define RB_VEND   0xC0
#define RB_ADESC  0xD0        /* up to 0xFF: 47 characters              */
USHORT g_rm_stage;
long   g_rm_rc = -1, g_rm_irq_rc = -1;

static void rb_str(UCHAR off, const char *s)
{
   UCHAR *d = rb_lin + off;

   while ((*d++ = (UCHAR)*s++) != 0) ;
}

static ULONG rb_rd(UCHAR off) { return *(ULONG *)(rb_lin + off); }
static void  rb_wr16(USHORT off, USHORT v) { *(USHORT *)(rb_lin + off) = v; }
static void  rb_wr32(USHORT off, ULONG v) { *(ULONG *)(rb_lin + off) = v; }

/* RM calls take C-ordered argument bytes (first argument first) */
static long rm_call(ULONG fn, ULONG *args, ULONG nbytes)
{
   long rc;

   KernSerialize16BitDD();
   rc = (long)dd_rm_call(fn, args, nbytes);
   KernUnserialize16BitDD();
   return rc;
}

/* Register the driver and the adapter (PCI network controller) with the Resource Manager. INIT time. */
void rm_register(void)
{
   ULONG buf[5];
   long  rc;

   g_rm_stage = 1;
   if (idc_setup() || drv_find("RESMGR$ ", (USHORT *)(rb_lin + 256)))
      return;
   g_rm_stage = 2;
   rb_str(RB_NAME, "ATH9K.OS2");
   rb_str(RB_DESC, "Qualcomm Atheros WiFi NDIS driver");
   rb_str(RB_VEND, "psmedley");
   rb_str(RB_ADESC, "Qualcomm Atheros QCA9565 802.11n WLAN");
   rb_wr32(RB_DRV + 0, rb_far + RB_NAME);             /* DrvrName     */
   rb_wr32(RB_DRV + 4, rb_far + RB_DESC);             /* DrvrDescript */
   rb_wr32(RB_DRV + 8, rb_far + RB_VEND);             /* VendorName   */
   rb_lin[RB_DRV + 12] = 0;                           /* MajorVer     */
   rb_lin[RB_DRV + 13] = 1;                           /* MinorVer     */
   rb_wr16(RB_DRV + 14, 2026);                        /* Date: year, month, day */
   rb_lin[RB_DRV + 16] = 12;
   rb_lin[RB_DRV + 17] = 4;
   rb_wr16(RB_DRV + 18, 0);                           /* DrvrFlags  DRF_STATIC  */
   rb_wr16(RB_DRV + 20, 4);                           /* DrvrType   DRT_NETWORK */
   rb_wr16(RB_DRV + 22, 0);                           /* DrvrSubType            */
   rb_wr32(RB_DRV + 24, 0);                           /* DrvrCallback           */
   buf[0] = rb_far + RB_DRV;
   buf[1] = rb_far + RB_HDRV;
   rc = rm_call(2, buf, 8);                           /* RMCreateDriver(pDriver, &hDriver) */
   g_rm_rc = rc;
   if (rc)
      return;
   g_rm_stage = 3;
   rb_wr32(RB_ADJ + 0, 0);                            /* ADJUNCT: pNextAdj, AdjLength, AdjType, Adapter_Number */
   rb_wr16(RB_ADJ + 4, 10);
   rb_wr16(RB_ADJ + 6, 2);                            /* ADJ_ADAPTER_NUMBER */
   rb_wr16(RB_ADJ + 8, 0);
   rb_wr32(RB_ADS + 0, rb_far + RB_ADESC);            /* AdaptDescriptName */
   rb_wr16(RB_ADS + 4, 0);                            /* AdaptFlags: AS_NO16MB_ADDRESS_LIMIT */
   rb_wr16(RB_ADS + 6, 2);                            /* BaseType AS_BASE_NETWORK */
   rb_wr16(RB_ADS + 8, 0x80);                         /* SubType  AS_SUB_OTHER (wireless) */
   rb_wr16(RB_ADS + 10, 0);                           /* InterfaceType */
   rb_wr16(RB_ADS + 12, 4);                           /* HostBusType AS_HOSTBUS_PCI */
   rb_wr16(RB_ADS + 14, 0x30);                        /* HostBusWidth 32 bit */
   rb_wr32(RB_ADS + 16, rb_far + RB_ADJ);             /* pAdjunctList */
   rb_wr32(RB_ADS + 20, 0);
   rb_wr32(RB_AHRES, 0);                              /* no resources yet: the interrupt is added once it is hooked */
   buf[0] = rb_rd(RB_HDRV);                           /* RMCreateAdapter(hDriver, &hAdapter, pAdapter, hDevice, pAhResources) */
   buf[1] = rb_far + RB_HADP;
   buf[2] = rb_far + RB_ADS;
   buf[3] = 0;
   buf[4] = rb_far + RB_AHRES;
   rc = rm_call(4, buf, 20);
   g_rm_rc = rc;
   if (rc)
      return;
   g_rm_stage = 4;
}

/* Add the interrupt we hooked (legacy line with its PCI pin, or the MSI vector) to the adapter's RM resources. */
static void rm_irq_register(UCHAR level, UCHAR shared)
{
   ULONG  buf[4];
   UCHAR *a = (UCHAR *)buf;
   ULONG  v;
   USHORT i, k;
   long   rc;

   if (g_rm_stage < 4)
      return;
   for (i = 0; i < 20; i += 4)
      rb_wr32(RB_RES + i, 0);
   rb_wr32(RB_RES + 0, 2);                            /* RS_TYPE_IRQ */
   rb_wr16(RB_RES + 4, level);                        /* IRQLevel    */
   rb_wr16(RB_RES + 6, g_msi ? 0 : g_pci_pin);        /* PCIIrqPin (1 = INTA ...), 0 for MSI */
   rb_wr16(RB_RES + 8, shared ? 4 : 1);               /* RS_IRQ_SHARED / RS_IRQ_EXCLUSIVE */
   rb_wr32(RB_HRES, 0);
   buf[0] = rb_rd(RB_HDRV);                           /* RMAllocResource(hDriver, &hRes, pRes) */
   buf[1] = rb_far + RB_HRES;
   buf[2] = rb_far + RB_RES;
   rc = rm_call(8, buf, 12);
   g_rm_irq_rc = rc;
   if (rc)
      return;
   for (k = 0; k < 16; k++)                           /* RMModifyResources(hDriver, hAdapter, RM_MODIFY_ADD, hRes) */
      a[k] = 0;
   v = rb_rd(RB_HDRV);   for (k = 0; k < 4; k++) a[k]      = (UCHAR)(v >> (8 * k));
   v = rb_rd(RB_HADP);   for (k = 0; k < 4; k++) a[4 + k]  = (UCHAR)(v >> (8 * k));
   v = rb_rd(RB_HRES);   for (k = 0; k < 4; k++) a[10 + k] = (UCHAR)(v >> (8 * k));
   g_rm_irq_rc = rm_call(0x1B, buf, 14);
}

/* The PSD is cdecl but does not preserve ebx/esi/edi (and its stack handling is not trusted): save every register and the
 * stack pointer in globals around the call and restore them after it. Serialised: one bring-up at a time (nic_lock). */
ULONG  g_psd_esp, g_psd_ret, g_msi_cnt, g_psd_req[2];
USHORT g_msi_addr[4];
UCHAR  g_msi_v;
extern int psd_call3(ULONG fn, void *a, void *b, void *c);
#pragma aux psd_call3 = "pushad" "mov g_psd_esp,esp" "push ecx" "push ebx" "push edx" "call eax" "mov esp,g_psd_esp" "mov g_psd_ret,eax" "popad" "mov eax,g_psd_ret" parm [eax] [edx] [ebx] [ecx] value [eax] modify [eax ebx ecx edx esi edi];
extern int psd_call1(ULONG fn, void *a);
#pragma aux psd_call1 = "pushad" "mov g_psd_esp,esp" "push edx" "call eax" "mov esp,g_psd_esp" "mov g_psd_ret,eax" "popad" "mov eax,g_psd_ret" parm [eax] [edx] value [eax] modify [eax ebx ecx edx esi edi];
static UCHAR g_psd_ver[0x24];

/* INIT time: find ACPI.PSD's IDC (ACPICA$) */
void msi_init(void)
{
   g_psd_attach_rc = (USHORT)(idc_setup() || drv_find("ACPICA$ ", (USHORT *)(rb_lin + 268)));
}

static int msi_alloc(UCHAR *irq)
{
   ULONG tbl;
   int   rc;

   g_msi_cnt = 1;
   g_msi_v = 0;
   g_msi_stage = 1;
   if (g_psd_attach_rc)
      return -1;
   if (!g_psd_tbl) {
      KernSerialize16BitDD();
      tbl = dd_psd_call();
      KernUnserialize16BitDD();
      g_msi_stage = 2;
      if (!tbl || *(ULONG *)tbl != 0x8CUL)
         return -2;
      g_psd_req[0] = 0x8DUL;
      g_psd_req[1] = (ULONG)(void *)g_psd_ver;
      psd_call1(*(ULONG *)(tbl + 0x84), g_psd_req);
      g_psd_tbl = tbl;
   }
   g_msi_stage = 3;
   g_msi_addr[0] = 0;
   g_msi_addr[1] = (USHORT)(g_pci_bdf >> 8);
   g_msi_addr[2] = (USHORT)((g_pci_bdf >> 3) & 0x1F);
   g_msi_addr[3] = (USHORT)(g_pci_bdf & 7);
   rc = psd_call3(*(ULONG *)(g_psd_tbl + 4), g_msi_addr, &g_msi_cnt, &g_msi_v);
   g_msi_rc = rc;
   if (rc || !g_msi_v)
      return -3;
   *irq = g_msi_v;
   g_msi_stage = 4;
   return 0;
}

/* Back to the legacy line: MSI enable off in the card's MSI capability, interrupt line register restored. */
static void msi_off(void)
{
   UCHAR  cap = (UCHAR)(pci_cfg_rd16(0x34) & 0xFC);
   USHORT guard = 0;

   while (cap && guard++ < 48) {
      ULONG c = pci_cfg_rd32(cap);

      if ((c & 0xFF) == 0x05) {
         pci_cfg_wr16((UCHAR)(cap + 2), (USHORT)((c >> 16) & ~0x0001UL));
         break;
      }
      cap = (UCHAR)((c >> 8) & 0xFC);
   }
   pci_cfg_wr16(0x3C, (USHORT)(g_pci_line | ((USHORT)g_pci_pin << 8)));
}

/* Bring-up: hook an MSI vector if ACPI.PSD gives one (unless MSI = 0 or IRQ = n in PROTOCOL.INI), else the legacy line. */
int irq_hook(void)
{
   USHORT rc;
   UCHAR  mv = 0;

   g_irq_calls++;
   if (g_irq_hooked)
      return 0;
   if (g_irq_force)                                   /* PROTOCOL.INI IRQ = n: the line the card really uses */
      g_pci_irq = g_irq_force;
   if (!g_nomsi && !g_irq_force) {
      int ar = 0;

      if (!g_msi_irq)
         ar = msi_alloc(&mv);
      else
         mv = g_msi_irq;
      g_msi_ar = (USHORT)ar;
      if (ar == 0) {
         g_msi_irq = mv;
         g_msi_stage = 7;
         KernSerialize16BitDD();
         rc = dd_dh_setirq(dd_irq_offset(), mv, 0);
         KernUnserialize16BitDD();
         g_msi_sirq = rc;
         if (rc == 0) {
            g_msi = 1;
            g_pci_irq = mv;
            g_irq_hooked = 1;
            rm_irq_register(mv, 0);
            return 0;
         }
         g_msi_stage = 5;                             /* vector allocated but SetIRQ refused: back to the legacy line */
         msi_off();
      } else if (g_psd_tbl) {
         msi_off();                                   /* in case the PSD changed the card on the way */
      }
   }
   g_msi = 0;
   if (!g_irq_force)
      g_pci_irq = g_pci_line;
   if (g_pci_irq == 0 || g_pci_irq == 0xFF)
      return -1;
   KernSerialize16BitDD();
   rc = dd_dh_setirq(dd_irq_offset(), g_pci_irq, 1);
   KernUnserialize16BitDD();
   if (rc)
      return -2;
   g_irq_hooked = 1;
   rm_irq_register(g_pci_irq, 1);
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
