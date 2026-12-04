# ATH9K for OS/2 and ArcaOS

A native driver for the **Qualcomm Atheros QCA9565 / AR9565** 802.11n PCIe WiFi adapter (`168C:0036`,
WB335 family: Dell Wireless 1707, Lenovo, ASUS, Acer, Toshiba, Killer N1705 and many half-size mini PCIe and
M.2 laptop cards) for OS/2 and ArcaOS. This is the 1x1, 2.4 GHz chip handled on Linux by **ath9k**.

It has the same shape as the [QCA6174 driver for OS/2](https://github.com/psmedley/qca6174), whose mixed
16/32-bit framework it reuses:

* a **GenMAC-compatible device** (`\DEV\WRND32$`, DosDevIOCtl category 99h OID GET/SET), so the ArcaOS
  **Wireless LAN Monitor** (XWLAN) and `wpa_supplicant` can drive it, and
* an **NDIS 2.0.1 MAC** (`ATH9K_NIF`), so the OS/2 TCP/IP stack binds to it as `lanN`.

The chip side is the **Linux ath9k hardware layer** (`src/hal`: hw.c, the AR9003 PHY/MAC/EEPROM/calibration
code, ANI, the AR9565 initvals, regulatory and key cache), compiled nearly unchanged with a small Linux
compatibility header and specialised for the AR9565 at compile time. On top of it, `src/ath` does what the
ath9k driver core and mac80211 do for one station. The AR9565 needs **no firmware**.

> **Status: written, builds cleanly, untested on hardware.** Read [docs/TESTING.md](docs/TESTING.md) before
> trying it. The driver state can be read from `\DEV\WRND32$` at any time; a COM1 cable or VM serial port
> shows progress messages.

## What it does

| Part | Code | Status |
|---|---|---|
| Find the card, size and map BAR0, DMA memory | `os2/pci.c`, `os2/mem.c` | written |
| Interrupt: MSI vector from ACPI.PSD, else the legacy line; context hook; Resource Manager registration | `os2/pci.c`, `os2/startup16.asm`, `os2/rt32.asm` | written |
| Chip init: reset, PLL, ini tables, OTP/EEPROM (MAC address, calibration, regdomain), keycache | `hal/*` (Linux), `ath/main.c` | written |
| Channel changes, calibration (short/long), ANI, fatal-error and watchdog resets | `hal/*`, `ath/main.c` | written |
| Receive: two EDMA FIFOs (HP/LP), 4 KB buffers, hardware CCMP decryption | `ath/recv.c` | written |
| Transmit: EDMA FIFO + status ring, 4-series multi-rate retry, simple rate control (legacy and MCS 0-7) | `ath/xmit.c` | written |
| Scan (channels 1-11 active, 12-13 passive outside FCC domains), BSS list to the Wireless LAN Monitor | `ath/sta.c`, `os2/genmac.c` | written |
| Join: open-system authentication, association with HT20 + WMM or legacy | `ath/sta.c` | written |
| WPA2-PSK: EAPOL queue to the supplicant, CCMP keys in the hardware key cache | `ath/sta.c`, `ath/main.c` | written |
| Data: 802.11 <-> Ethernet (RFC 1042), QoS, A-MSDU receive, duplicate detection | `ath/sta.c` | written |

Not done: 40 MHz, A-MPDU (Block Ack requests are declined), antenna-diversity algorithm, Bluetooth
coexistence, power save, PAPRD, WPA3/WPA1/TKIP/WEP, roaming, AP/IBSS mode, 5 GHz (the chip has none).
See [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md).

## Install (for testing)

1. Copy `bin\ATH9K.OS2` and `install\ATH9K.NIF` to `C:\IBMCOM\MACS`.
2. `CONFIG.SYS`: `DEVICE=C:\IBMCOM\MACS\ATH9K.OS2 /V` (only one `WRND32$` driver can be loaded: remove
   GenMAC or another WiFi driver line).
3. `PROTOCOL.INI`: bind `ATH9K_NIF` as in `install\PROTOCOL.INI.example`.
4. `STARTUP.CMD`: the `echo up > \DEV\WRND32$` line from `install\STARTUP.CMD.example` (optional: without it
   the adapter starts on the first Wireless LAN Monitor / wpa_supplicant request).
5. Reboot. `copy \DEV\WRND32$ con` prints the driver state. Once the state shows `READY`, `install\ATHMAC.CMD`
   copies the adapter's address into `PROTOCOL.INI` as `NETADDRESS` (recommended, see TESTING.md).

Debug commands (each one line written to `\DEV\WRND32$`, results on COM1 and in the status text):
`up`, `down`, `scan`, `join <ssid>` (open networks), `leave`, `ch <n>`, `r <hex offset>`, `w <hex offset> <hex value>`.

## Building

Open Watcom 2.0. Linux: `WATCOM` set, `binl64` on the `PATH`, then `make -C src`. OS/2: `src\build.cmd`.
See [BUILD.md](BUILD.md).

## Licence

GPL-2.0-only (`COPYING`). The OS/2 framework comes from the QCA6174 driver for OS/2 (GPL-2.0-only); the
hardware layer is Linux ath9k / ath (ISC). See [PROVENANCE.md](PROVENANCE.md).
