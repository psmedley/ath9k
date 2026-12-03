/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * compat.h - the small part of the Linux kernel API that the ath9k hardware layer (src/hal) uses,
 * mapped onto the OS/2 driver runtime (Open Watcom wcc386, flat 32-bit Ring 0, no C library).
 *
 * Force-included into every file in src/hal (-fi=compat/compat.h). The <linux/...> and <net/...>
 * headers the Linux sources include are empty files in src/compat; everything they would provide is
 * here. The hardware layer is compiled for one chip family: AR9300-generation PCIe (AR9565/QCA9565).
 */
#ifndef ATH_COMPAT_H
#define ATH_COMPAT_H

#include <stdarg.h>

/* ---- configuration (the Kconfig choices of this port) --------------------------------------- */
#define CONFIG_ATH9K_PCOEM 1            /* AR9462/AR9485/AR9565 code paths                     */
#undef  CONFIG_ATH9K_BTCOEX_SUPPORT     /* no MCI / BT coexistence                              */
#undef  CONFIG_ATH9K_WOW
#undef  CONFIG_ATH9K_DYNACK
#undef  CONFIG_ATH9K_DEBUGFS
#undef  CONFIG_ATH_DEBUG
#undef  CONFIG_ATH9K_RFKILL

/* ---- types ---------------------------------------------------------------------------------- */
typedef unsigned char      u8;
typedef unsigned short     u16;
typedef unsigned int       u32;
typedef unsigned long long u64;
typedef signed char        s8;
typedef short              s16;
typedef int                s32;
typedef long long          s64;
typedef signed char        int8_t;
typedef short              int16_t;
typedef int                int32_t;
typedef unsigned char      uint8_t;
typedef unsigned short     uint16_t;
typedef unsigned int       uint32_t;
typedef u8  u_int8_t;
typedef u16 u_int16_t;
typedef u32 u_int32_t;
typedef long off_t;
typedef u16 __le16;
typedef u32 __le32;
typedef u16 __be16;
typedef u32 __be32;
typedef unsigned int       size_t;
typedef int                ssize_t;
typedef _Bool              bool;
typedef unsigned int       gfp_t;
typedef s64                ktime_t;
typedef u32                dma_addr_t;
typedef struct { int counter; } atomic_t;
typedef int                spinlock_t;

#define true  1
#define false 0
#ifndef NULL
#define NULL  ((void *)0)
#endif

/* ---- attributes and annotations ------------------------------------------------------------- */
#define __packed
#define __aligned(x)
#define __attribute__(x)
#define __printf(a, b)
#define __must_check
#define __maybe_unused
#define __always_inline     inline
#define __iomem
#define __force
#define __init
#define __exit
#define __user
#define noinline
#define fallthrough         do {} while (0)
#define likely(x)           (x)
#define unlikely(x)         (x)
#define MODULE_AUTHOR(x)
#define MODULE_DESCRIPTION(x)
#define MODULE_LICENSE(x)
#define EXPORT_SYMBOL(x)
#define EXPORT_SYMBOL_GPL(x)
#define MODULE_PARM_DESC(a, b)
#define READ_ONCE(x)        (x)
#define WRITE_ONCE(x, v)    ((x) = (v))
#define struct_group(NAME, ...) union { struct { __VA_ARGS__ }; struct { __VA_ARGS__ } NAME; }
#define BUILD_BUG_ON(c)     typedef char __bbo_##__LINE__[(c) ? -1 : 1]

/* ---- bits and arithmetic -------------------------------------------------------------------- */
#define BIT(n)              (1U << (n))
#define BITS_PER_LONG       32
#define GENMASK(h, l)       (((~0U) << (l)) & (~0U >> (31 - (h))))
#define ARRAY_SIZE(a)       (sizeof(a) / sizeof((a)[0]))
#define min(a, b)           (((a) < (b)) ? (a) : (b))
#define max(a, b)           (((a) > (b)) ? (a) : (b))
#define min_t(t, a, b)      (((t)(a) < (t)(b)) ? (t)(a) : (t)(b))
#define max_t(t, a, b)      (((t)(a) > (t)(b)) ? (t)(a) : (t)(b))
#define clamp(v, lo, hi)    min(max(v, lo), hi)
#define clamp_t(t, v, lo, hi) min_t(t, max_t(t, v, lo), hi)
#define clamp_val(v, lo, hi) clamp(v, lo, hi)
#define abs(x)              (((x) < 0) ? -(x) : (x))
#define DIV_ROUND_UP(n, d)  (((n) + (d) - 1) / (d))
#define DIV_ROUND_CLOSEST(x, d) (((x) + ((d) / 2)) / (d))
#define roundup(x, y)       ((((x) + ((y) - 1)) / (y)) * (y))
#define swap(a, b)          do { int __t = (a); (a) = (b); (b) = __t; } while (0)
static inline int fls(unsigned int x) { int r = 0; while (x) { r++; x >>= 1; } return r; }
static inline int ffs(unsigned int x) { int r = 1; if (!x) return 0; while (!(x & 1)) { x >>= 1; r++; } return r; }
static inline unsigned int hweight32(unsigned int x) { unsigned int n = 0; while (x) { n += x & 1; x >>= 1; } return n; }
static inline s32 sign_extend32(u32 v, int idx) { int sh = 31 - idx; return (s32)(v << sh) >> sh; }
#define hweight8(x)         hweight32((u8)(x))
#define hweight16(x)        hweight32((u16)(x))
#define __ffs(x)            (ffs(x) - 1)

/* little-endian x86: byte order helpers are identities */
#define le16_to_cpu(x)      ((u16)(x))
#define le32_to_cpu(x)      ((u32)(x))
#define cpu_to_le16(x)      ((u16)(x))
#define cpu_to_le32(x)      ((u32)(x))
#define le16_to_cpus(p)     do {} while (0)
#define le32_to_cpus(p)     do {} while (0)
#define swab16(x)           ((u16)((((u16)(x) & 0xFF) << 8) | (((u16)(x) >> 8) & 0xFF)))
#define swab32(x)           ((u32)((((u32)(x) & 0xFF) << 24) | (((u32)(x) & 0xFF00) << 8) | \
                                   (((u32)(x) >> 8) & 0xFF00) | (((u32)(x) >> 24) & 0xFF)))
#define be16_to_cpu(x)      swab16(x)
#define be32_to_cpu(x)      swab32(x)
#define cpu_to_be16(x)      swab16(x)
#define cpu_to_be32(x)      swab32(x)
static inline u16 get_unaligned_le16(const void *p) { const u8 *b = (const u8 *)p; return (u16)(b[0] | (b[1] << 8)); }
static inline u32 get_unaligned_le32(const void *p) { const u8 *b = (const u8 *)p; return (u32)b[0] | ((u32)b[1] << 8) | ((u32)b[2] << 16) | ((u32)b[3] << 24); }
static inline u16 get_unaligned_be16(const void *p) { const u8 *b = (const u8 *)p; return (u16)((b[0] << 8) | b[1]); }
static inline u32 get_unaligned_be32(const void *p) { const u8 *b = (const u8 *)p; return ((u32)b[0] << 24) | ((u32)b[1] << 16) | ((u32)b[2] << 8) | (u32)b[3]; }
static inline void put_unaligned_le16(u16 v, void *p) { u8 *b = (u8 *)p; b[0] = (u8)v; b[1] = (u8)(v >> 8); }
static inline void put_unaligned_le32(u32 v, void *p) { u8 *b = (u8 *)p; b[0] = (u8)v; b[1] = (u8)(v >> 8); b[2] = (u8)(v >> 16); b[3] = (u8)(v >> 24); }

/* ---- bitmaps (unsigned long = 32 bits) ------------------------------------------------------- */
#define BITS_TO_LONGS(n)    (((n) + 31) / 32)
#define DECLARE_BITMAP(name, bits) unsigned long name[BITS_TO_LONGS(bits)]
static inline void set_bit(int nr, volatile unsigned long *a) { a[nr >> 5] |= 1UL << (nr & 31); }
static inline void clear_bit(int nr, volatile unsigned long *a) { a[nr >> 5] &= ~(1UL << (nr & 31)); }
static inline int test_bit(int nr, const volatile unsigned long *a) { return (a[nr >> 5] >> (nr & 31)) & 1; }
static inline int test_and_clear_bit(int nr, volatile unsigned long *a) { int o = test_bit(nr, a); clear_bit(nr, a); return o; }
static inline int test_and_set_bit(int nr, volatile unsigned long *a) { int o = test_bit(nr, a); set_bit(nr, a); return o; }
#define for_each_set_bit(bit, addr, size) \
	for ((bit) = 0; (bit) < (size); (bit)++) if (!test_bit(bit, addr)) {} else
#define assign_bit(nr, a, v) ((v) ? set_bit(nr, a) : clear_bit(nr, a))
#define __set_bit           set_bit
#define __clear_bit         clear_bit

/* ---- memory and strings (os2/rt.c) ----------------------------------------------------------- */
void  *memcpy(void *d, const void *s, size_t n);
void  *memset(void *d, int c, size_t n);
void  *memmove(void *d, const void *s, size_t n);
int    memcmp(const void *a, const void *b, size_t n);
size_t strlen(const char *s);
int    snprintf(char *buf, size_t n, const char *fmt, ...);
int    vsnprintf(char *buf, size_t n, const char *fmt, va_list ap);
#define scnprintf           snprintf
#define ether_addr_copy(d, s) memcpy((d), (s), 6)
#define eth_zero_addr(a)    memset((a), 0, 6)
static inline bool is_valid_ether_addr(const u8 *a)
{
	return !(a[0] & 1) && (a[0] | a[1] | a[2] | a[3] | a[4] | a[5]);
}
#define is_multicast_ether_addr(a) (((const u8 *)(a))[0] & 1)
#define is_broadcast_ether_addr(a) ((((const u8 *)(a))[0] & ((const u8 *)(a))[1] & ((const u8 *)(a))[2] & ((const u8 *)(a))[3] & ((const u8 *)(a))[4] & ((const u8 *)(a))[5]) == 0xFF)
#define ETH_ALEN            6
#define GFP_KERNEL          0
#define GFP_ATOMIC          0
void  *kzalloc(size_t n, gfp_t f);      /* small permanent allocations (os2/rt.c)               */
void   kfree(const void *p);
#define kmalloc_objs(t, n)  kzalloc(sizeof(t) * (n), 0)
#define kzalloc_obj(t)      kzalloc(sizeof(t), 0)
#define kcalloc(n, s, f)    kzalloc((n) * (s), f)
#define kmalloc(n, f)       kzalloc(n, f)
#define devm_kzalloc(d, n, f) kzalloc(n, f)
void   sort(void *base, size_t num, size_t size, int (*cmp)(const void *, const void *), void *swp);

/* ---- errno, cpus ---------------------------------------------------------------------------- */
#define EPERM 1
#define ENOENT 2
#define EIO 5
#define ENOMEM 12
#define EBUSY 16
#define ENODEV 19
#define EINVAL 22
#define ENOSPC 28
#define ERANGE 34
#define EOPNOTSUPP 95
#define ETIMEDOUT 110
#define EINPROGRESS 115
#define NR_CPUS 1
#define num_possible_cpus() 1
#define IS_ERR(p) 0
#define PTR_ERR(p) 0
#define PTR_ERR_OR_ZERO(p) 0

/* rate PHY types (ath9k.h) */
enum { WLAN_RC_PHY_OFDM, WLAN_RC_PHY_CCK };

/* ---- time ------------------------------------------------------------------------------------ */
unsigned long ath_jiffies(void);        /* milliseconds (os2/strat.c qc_ms)                     */
void   ath_udelay(unsigned long us);
void   ath_mdelay(unsigned long ms);
void   ath_msleep(unsigned long ms);    /* blocks at task time, busy-waits otherwise            */
#define HZ                  1000
#define jiffies             ath_jiffies()
#define msecs_to_jiffies(m) ((unsigned long)(m))
#define jiffies_to_msecs(j) ((unsigned int)(j))
#define usecs_to_jiffies(u) (((unsigned long)(u) + 999) / 1000)
#define time_after(a, b)    ((long)((b) - (a)) < 0)
#define time_before(a, b)   time_after(b, a)
#define time_is_before_jiffies(a) time_after(jiffies, a)
#define udelay(us)          ath_udelay(us)
#define ndelay(ns)          ath_udelay(1)
#define mdelay(ms)          ath_mdelay(ms)
#define msleep(ms)          ath_msleep(ms)
#define usleep_range(a, b)  ath_udelay(a)
#define ktime_get_raw()     ((ktime_t)0)
#define ktime_us_delta(a, b) 0

/* ---- diagnostics ----------------------------------------------------------------------------- */
#define WARN_ON(c)          (!!(c))
#define WARN_ON_ONCE(c)     (c)
#define WARN_ONCE(c, ...)   (c)
#define WARN(c, ...)        (c)
#define BUG_ON(c)           ((void)(c))
#define BUG()               ((void)0)
#define KERN_EMERG          "0"
#define KERN_ALERT          "1"
#define KERN_CRIT           "2"
#define KERN_ERR            "3"
#define KERN_WARNING        "4"
#define KERN_NOTICE         "5"
#define KERN_INFO           "6"
#define KERN_DEBUG          "7"
#define printk(...)         ((void)0)
#define pr_err(...)         ((void)0)
#define pr_warn(...)        ((void)0)
#define pr_info(...)        ((void)0)
#define pr_debug(...)       ((void)0)
#define dev_err(d, ...)     ((void)0)
#define dev_warn(d, ...)    ((void)0)
#define dev_info(d, ...)    ((void)0)

/* ---- locks: the hardware layer runs under the driver's nic_lock / context hook --------------- */
#define spin_lock_init(l)   ((void)0)
#define spin_lock(l)        ((void)0)
#define spin_unlock(l)      ((void)0)
#define spin_lock_bh(l)     ((void)0)
#define spin_unlock_bh(l)   ((void)0)
#define spin_lock_irqsave(l, f)      ((void)(f = 0))
#define spin_unlock_irqrestore(l, f) ((void)(f))
#define atomic_set(a, v)    ((a)->counter = (v))
#define atomic_read(a)      ((a)->counter)
#define atomic_inc(a)       ((a)->counter++)
#define atomic_dec(a)       ((a)->counter--)
#define atomic_inc_and_test(a) (++(a)->counter == 0)
#define atomic_inc_return(a) (++(a)->counter)
#define atomic_dec_return(a) (--(a)->counter)

/* ---- cfg80211 / mac80211 vocabulary used by the hardware layer -------------------------------- */
enum nl80211_band { NL80211_BAND_2GHZ, NL80211_BAND_5GHZ, NL80211_BAND_60GHZ, NUM_NL80211_BANDS };
enum nl80211_iftype {
	NL80211_IFTYPE_UNSPECIFIED, NL80211_IFTYPE_ADHOC, NL80211_IFTYPE_STATION, NL80211_IFTYPE_AP,
	NL80211_IFTYPE_AP_VLAN, NL80211_IFTYPE_WDS, NL80211_IFTYPE_MONITOR, NL80211_IFTYPE_MESH_POINT,
	NL80211_IFTYPE_P2P_CLIENT, NL80211_IFTYPE_P2P_GO, NL80211_IFTYPE_P2P_DEVICE, NL80211_IFTYPE_OCB
};
enum nl80211_dfs_regions { NL80211_DFS_UNSET, NL80211_DFS_FCC, NL80211_DFS_ETSI, NL80211_DFS_JP };
enum nl80211_chan_width {
	NL80211_CHAN_WIDTH_20_NOHT, NL80211_CHAN_WIDTH_20, NL80211_CHAN_WIDTH_40,
	NL80211_CHAN_WIDTH_80, NL80211_CHAN_WIDTH_80P80, NL80211_CHAN_WIDTH_160,
	NL80211_CHAN_WIDTH_5, NL80211_CHAN_WIDTH_10
};
struct ieee80211_channel {
	enum nl80211_band band;
	u32 center_freq;
	u16 hw_value;
	u32 flags;
	int max_antenna_gain;
	int max_power;
	int max_reg_power;
};
#define IEEE80211_CHAN_DISABLED   BIT(0)
#define IEEE80211_CHAN_NO_IR      BIT(1)
#define IEEE80211_CHAN_RADAR      BIT(3)
struct ieee80211_hw;
struct ieee80211_vif;
struct ieee80211_sta;
struct ieee80211_key_conf;
struct ieee80211_hdr;
struct sk_buff;
struct device;
struct firmware { size_t size; const u8 *data; };
struct gpio_desc;
struct timer_list { int unused; };
#define gpiod_put(d)            ((void)0)
#define gpiod_get_value(d)      0
#define gpiod_set_value(d, v)   ((void)0)
void eth_random_addr(u8 *addr);         /* os2/rt.c                                             */
struct list_head { struct list_head *next, *prev; };
typedef u64 __be64;
enum rate_info_bw { RATE_INFO_BW_20, RATE_INFO_BW_5, RATE_INFO_BW_10, RATE_INFO_BW_40, RATE_INFO_BW_80, RATE_INFO_BW_160 };
#define RX_ENC_FLAG_SHORTPRE   BIT(0)
#define RX_ENC_FLAG_SHORT_GI   BIT(2)
#define RX_ENC_FLAG_HT_GF      BIT(3)
#define RX_ENC_FLAG_STBC_MASK  (BIT(4) | BIT(5))
#define RX_ENC_FLAG_LDPC       BIT(6)
#define RX_ENC_FLAG_BF         BIT(7)
#define RX_ENC_FLAG_STBC_SHIFT 4
#define FCS_LEN             4
#define WLAN_KEY_LEN_WEP40  5
#define WLAN_KEY_LEN_WEP104 13
#define WLAN_KEY_LEN_CCMP   16
#define WLAN_CIPHER_SUITE_CCMP 0x000FAC04

#endif
