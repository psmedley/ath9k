/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * rt.c - the small C runtime the Linux ath9k hardware layer expects (see compat/compat.h):
 * string functions, a minimal snprintf, sort, a few temporary allocations, delays and time.
 * No C library is linked into the driver.
 */
#include "compat.h"
#include "drv.h"

/* ---- memory and strings -------------------------------------------------------------------- */
void *memcpy(void *d, const void *s, size_t n)
{
   u8 *dp = d;
   const u8 *sp = s;

   while (n--)
      *dp++ = *sp++;
   return d;
}

void *memmove(void *d, const void *s, size_t n)
{
   u8 *dp = d;
   const u8 *sp = s;

   if (dp < sp || dp >= sp + n)
      while (n--)
         *dp++ = *sp++;
   else
      while (n--)
         dp[n] = sp[n];
   return d;
}

void *memset(void *d, int c, size_t n)
{
   u8 *dp = d;

   while (n--)
      *dp++ = (u8)c;
   return d;
}

int memcmp(const void *a, const void *b, size_t n)
{
   const u8 *x = a, *y = b;

   for (; n; n--, x++, y++)
      if (*x != *y)
         return (int)*x - (int)*y;
   return 0;
}

size_t strlen(const char *s)
{
   size_t n = 0;

   while (s[n])
      n++;
   return n;
}

/* %d %i %u %x %X %s %c %p and %%, with optional '0', width and 'l'/'h'/'z' (all 32-bit) */
int vsnprintf(char *buf, size_t size, const char *fmt, va_list ap)
{
   size_t n = 0;

#define PUT(ch) do { if (n + 1 < size) buf[n] = (char)(ch); n++; } while (0)
   for (; *fmt; fmt++) {
      char tmp[12];
      int  w = 0, zero = 0, k = 0, neg = 0;
      unsigned long v;
      const char *s;

      if (*fmt != '%') { PUT(*fmt); continue; }
      fmt++;
      if (*fmt == '0') { zero = 1; fmt++; }
      while (*fmt >= '0' && *fmt <= '9')
         w = w * 10 + (*fmt++ - '0');
      while (*fmt == 'l' || *fmt == 'h' || *fmt == 'z')
         fmt++;
      switch (*fmt) {
      case 'd': case 'i':
         {
            long sv = va_arg(ap, long);

            if (sv < 0) { neg = 1; v = (unsigned long)(-sv); } else v = (unsigned long)sv;
         }
         do { tmp[k++] = (char)('0' + v % 10); v /= 10; } while (v);
         break;
      case 'u':
         v = va_arg(ap, unsigned long);
         do { tmp[k++] = (char)('0' + v % 10); v /= 10; } while (v);
         break;
      case 'x': case 'X': case 'p':
         v = va_arg(ap, unsigned long);
         do { tmp[k++] = "0123456789abcdef"[v & 15]; v >>= 4; } while (v);
         break;
      case 'c':
         PUT(va_arg(ap, int));
         continue;
      case 's':
         s = va_arg(ap, const char *);
         if (!s) s = "(null)";
         while (*s) PUT(*s++);
         continue;
      case 0:
         fmt--;
         continue;
      default:
         PUT(*fmt);
         continue;
      }
      if (neg) { if (zero) { PUT('-'); w--; } else tmp[k++] = '-'; }
      while (w > k) { PUT(zero ? '0' : ' '); w--; }
      while (k) PUT(tmp[--k]);
   }
   if (size)
      buf[n < size ? n : size - 1] = 0;
#undef PUT
   return (int)n;
}

int snprintf(char *buf, size_t n, const char *fmt, ...)
{
   va_list ap;
   int r;

   va_start(ap, fmt);
   r = vsnprintf(buf, n, fmt, ap);
   va_end(ap);
   return r;
}

/* insertion sort: the hardware layer sorts a handful of noise floor readings */
void sort(void *base, size_t num, size_t size, int (*cmp)(const void *, const void *), void *swp)
{
   u8 *b = base, t[16];
   size_t i, j;

   (void)swp;
   if (size > sizeof(t))
      return;
   for (i = 1; i < num; i++) {
      memcpy(t, b + i * size, size);
      for (j = i; j > 0 && cmp(b + (j - 1) * size, t) > 0; j--)
         memcpy(b + j * size, b + (j - 1) * size, size);
      memcpy(b + j * size, t, size);
   }
}

/* ---- allocations: a few temporary 2 KB blocks (EEPROM/OTP image, register lists) --------- */
#define KSLOTS  4
#define KSLOTSZ 2048
static u32 g_kpool[KSLOTS][KSLOTSZ / 4];
static u8  g_kused[KSLOTS];
USHORT     g_kfail;

void *kzalloc(size_t n, gfp_t f)
{
   USHORT i;

   (void)f;
   if (n <= KSLOTSZ)
      for (i = 0; i < KSLOTS; i++)
         if (!g_kused[i]) {
            g_kused[i] = 1;
            memset(g_kpool[i], 0, n);
            return g_kpool[i];
         }
   g_kfail++;
   return NULL;
}

void kfree(const void *p)
{
   USHORT i;

   for (i = 0; i < KSLOTS; i++)
      if (p == (const void *)g_kpool[i])
         g_kused[i] = 0;
}

/* ---- time ---------------------------------------------------------------------------------- */
unsigned long ath_jiffies(void)
{
   return qc_ms();
}

void ath_udelay(unsigned long us)
{
   while (us > 30000UL) {
      dd_iodelay(30000);
      us -= 30000UL;
   }
   if (us)
      dd_iodelay((USHORT)us);
}

void ath_mdelay(unsigned long ms)
{
   while (ms--)
      dd_iodelay(1000);
}

/* The hardware layer can run from the context hook (fatal-error reset), where blocking is not
 * allowed: msleep is a busy wait. It is used only for a few milliseconds around chip resets. */
void ath_msleep(unsigned long ms)
{
   ath_mdelay(ms);
}

/* ---- misc ---------------------------------------------------------------------------------- */
void ath_printk(const char *level, const struct ath_common *common, const char *fmt, ...)
{
   (void)level; (void)common; (void)fmt;
}

void eth_random_addr(u8 *addr)
{
   ULONG t = qc_ms() ^ 0x5A3C96E1UL;
   USHORT i;

   for (i = 0; i < 6; i++) {
      t = t * 1103515245UL + 12345UL;
      addr[i] = (u8)(t >> 16);
   }
   addr[0] &= 0xFE;                                  /* unicast            */
   addr[0] |= 0x02;                                  /* locally administered */
}
