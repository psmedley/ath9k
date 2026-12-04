# Provenance

| Part | Source | Licence |
|---|---|---|
| `src/os2/*` (device headers, strategy, INIT, PCI, DMA memory, NDIS 2.0.1, GenMAC OIDs, status device, 16/32 thunks and runtime) | [QCA6174 driver for OS/2](https://github.com/psmedley/qca6174) (mixed 16/32-bit branch), itself derived from the OS2World RTL88EU/RTL8821AU drivers, iwlwifi `exp/mixed-16-32`, uniaud32 and MultiMac. Adapted here: PCI match and BAR sizing for 168C:0036, no firmware upload, ath9k status text and debug commands, NIF/device names | GPL-2.0-only |
| `src/hal/*` | Linux `drivers/net/wireless/ath/ath9k` (hw.c/.h, mac.c/.h, calib.c/.h, eeprom.c/.h, ani.c/.h, ar9003_*.c/.h, ar9565_1p0/1p1 initvals, reg*.h, hw-ops.h) and `drivers/net/wireless/ath` (hw.c as `ath_hw.c`, the key cache part of key.c as `ath_key.c`, regd.c as `regd_os2.c` without the cfg80211 parts, regd.h, regd_common.h, reg.h, ath.h), tree of 2 Dec 2026 (commit d06ce6f1eb5e). Changes: includes made local, chip checks folded to AR9565, mac80211/cfg80211/debugfs/BTCOEX/WoW/DFS parts removed, GNU C extensions rewritten for Open Watcom | ISC |
| MSI through ACPI.PSD and Resource Manager registration (`os2/pci.c` msi/rm parts, `psd_idc_16`/`rm_idc_16` in `os2/startup16.asm`, `dd_psd_call`/`dd_rm_call` in `os2/rt32.asm`) | from psmedley's OS/2 iwlwifi driver (following the calls Drv32-based OS/2 drivers make), adapted for ATH9K: names, legacy-line restore on fallback, no timer poll | GPL-2.0-only |
| `src/ath/ar9565_cards.h` | AR9565 entries of Linux `ath9k/pci.c` `ath_pci_id_table`, extracted by a script | ISC |
| `src/ath/main.c`, `recv.c`, `xmit.c` | written for this driver following Linux `ath9k/init.c`, `pci.c`, `main.c`, `link.c`, `recv.c`, `xmit.c`, `common.c` (sequence of hardware-layer calls, interrupt masks, receive filter, EDMA ring handling, rate series and durations) | GPL-2.0-only (ISC-derived parts) |
| `src/ath/sta.c` | written for this driver; scan table, join, EAPOL queue and RSN element follow the QCA6174 driver's `ath_sta.c`; frame formats from IEEE 802.11-2020 | GPL-2.0-only |
| `src/compat/*`, `src/ath/rt.c` | written for this driver | GPL-2.0-only |

No firmware is needed or included.

The combined work is distributed under GPL-2.0-only (`COPYING`); the ISC-licensed Linux parts are
compatible with that and keep their copyright notices.
