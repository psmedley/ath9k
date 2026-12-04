# Architecture

## 1. Layers

```
 Wireless LAN Monitor / wpa_supplicant        TCP/IP, NetBEUI
        | DosDevIOCtl 99h (GenMAC OIDs)            | NDIS 2.0.1
   os2/genmac.c                               os2/ndis.c, os2/ndis16.asm
        \_____________________  ___________________/
                              \/
                         ath/sta.c        station: scan, join, keys, EAPOL, 802.11 <-> Ethernet
                 ath/recv.c  ath/xmit.c   EDMA receive FIFOs, transmit FIFO + status ring, rates
                         ath/main.c       bring-up, resets, ISR, service path, calibration, keys
                         src/hal/*        Linux ath9k hardware layer (AR9565 only)
                         os2/pci.c        BAR0 MMIO (ath_rd/ath_wr), INTx, context hook
```

`src/os2` is shared with the QCA6174 driver (see its documentation for the 16/32-bit LX layout, the
strategy and INIT path, the NDIS and GenMAC plumbing). This document covers what is specific to ath9k.

## 2. The hardware layer

The files in `src/hal` are the Linux ath9k/ath sources. They are compiled with `compat/compat.h` forced
in, which supplies the Linux types, bit helpers, byte order, `udelay`/`msleep`/`jiffies`, no-op locks and
logging, and the few cfg80211 structures the hardware layer touches (`struct ieee80211_channel`).
`hal/reg.h` folds the `AR_SREV_*` chip tests to constants for AR9565, so the compiler removes everything
for other chips; `hal/ar9003_hw.c` selects the AR9565 1.0/1.1 initvals and the tx/rx gain tables by the
EEPROM gain index, as Linux does.

`ath/main.c` fills `struct ath_hw` / `struct ath_common` as `ath9k_init_softc` does: register ops
(`ath_rd`/`ath_wr` on the mapped BAR0, read-modify-write with interrupts off), PCI bus ops (cache line
size, EEPROM read through `AR_EEPROM_STATUS_DATA`), no-op power-save ops, the 14 2.4 GHz channels
(always HT20 flags; max power 20 dBm). Then `ath9k_hw_init`, the PC-OEM card fixups for the subsystem ID
(antenna diversity capability, D3/L1 workaround, `pll_pwrsave`), the regulatory domain from the EEPROM,
the key cache reset (`ath9k_cmn_init_crypto`), the MAC address (EEPROM, or `NETADDRESS`), DMA rings,
and the first `ath9k_hw_reset` on channel 1 (or `CHANNEL=`).

## 3. Interrupt setup and the Resource Manager

At INIT the driver finds ACPI.PSD's IDC entry (`ACPICA$`) by walking the device driver chain, and
registers itself and the adapter with the Resource Manager (`RESMGR$`: RMCreateDriver,
RMCreateAdapter), the way Drv32-based drivers do. At bring-up, before the first hardware reset,
`irq_hook` asks the PSD for one MSI vector for the card's bus/device/function (the PSD programs the
card's MSI capability) and installs the handler on it with DevHlp SetIRQ (not shared). It then sets
`ah->msi_enabled`, so the hardware layer turns on the chip's own MSI path in every reset
(`AR_INTCFG`, `AR_PCIE_MSI`, `AR_INTR_PRIO_ASYNC_*`), as Linux ath9k does with `use_msi=1`. If no
vector is given or SetIRQ refuses it, MSI is switched off again in the card, the saved interrupt line
is written back to config offset 0x3C (the PSD clears it), and the legacy line is hooked as shared.
The interrupt in use is added to the adapter's RM resources. `MSI = 0`, `IRQ = n` and `RM = 0` in
PROTOCOL.INI change this; the `IRQ= ... MSI=... RM=...` status line shows what happened.

Note: Linux uses INTx for ath9k by default and MSI only on machines where INTx is known not to work.
If MSI misbehaves on a machine, `MSI = 0` gives the Linux default.

## 4. Execution contexts

* **Interrupt** (`ath_irq`, from `os2/pci.c`): `ath9k_hw_intrpend`, `ath9k_hw_getisr`, mask with
  `ah->imask`; TXURN raises the trigger level, RXEOL masks RXEOL/RXORN, FATAL/BB watchdog request a reset;
  if work was found the chip's interrupts are killed (`ath9k_hw_kill_interrupts`) and the context hook armed.
  This is `ath_isr`.
* **Service** (`ath_service`, from the context hook and from every GenMAC request): a single-owner loop
  (a CPU that finds it busy leaves a note) that does the queued reset, both receive queues, the transmit
  status ring, re-enables RXEOL and resumes interrupts (`ath9k_tasklet`), runs calibration/ANI while
  associated (`ath_ani_calibrate`: short calibration every second until done, long every 30 s, ANI at the
  hardware layer's poll interval, re-validation every 20 minutes) and every 100 ms `sta_tick`.
  Because the request path also runs it, the driver works (slowly) even without interrupts.
  Resets busy-wait instead of sleeping, since the hook must not block.
* **Request** (GenMAC IOCtl, `\DEV\WRND32$` writes; under `nic_lock`): bring-up, scan, join, leave, keys.
  These may wait (`ath_wait`, `ath_settle`, which keep running the service path).
* **NDIS transmit** (any context): `sta_tx` -> `tx_frame`, which never waits (`-2` = busy).

## 5. Resets and channels

`hw_reset` follows `ath_reset_internal`: interrupts off, `rx_stop` (`ath_stoprecv`: abort PCU receive,
filter 0, stop receive DMA), `tx_drain` (abort transmit DMA, buffers back), `ath9k_hw_reset(ah, chan,
caldata, fastcc)` (fast channel change when scanning; a failed fast change is retried as a full reset),
BSSID/AID, `rx_start` (`ath_edma_start_recv` + `ath_opmode_init`), transmit power limit 20 dBm, interrupt
mask, interrupts on. Calibration data (`caldata`) is kept for the operating channel and not used while
scanning, as Linux does for off-channel work.

## 6. Receive (`ath/recv.c`)

AR9003 receive is "EDMA": two FIFOs (high priority 16 entries, low priority up to 128) take buffer
addresses; the hardware writes a 48-byte status at the start of each buffer. The driver keeps 16 + 48
buffers of 4 KB (3904 bytes usable as `rx_bufsize`, enough for a 3839-byte A-MSDU) as a ring per queue:
the oldest buffer is examined with `ath9k_hw_process_rxdesc_edma`, the frame handed on, the same buffer
given back to its FIFO at once. A corrupt status skips that buffer and the next (as Linux). Frames that
did not fit (`rs_more`) are dropped with their continuation.

Accepted frames: no error other than decrypt/MIC/key-miss; decrypt or MIC errors are dropped. A protected
frame counts as decrypted if the hardware reports a key index, or its key id is installed (group keys).
The 4-byte header padding is removed, the FCS cut. Signal = noise floor + `rs_rssi`.

The receive filter is `UCAST|BCAST|MCAST|CONTROL_WRAPPER` plus `BEACON` (all beacons, not associated)
or `MYBEACON` (associated), with bssid mask all-ones and multicast filter open.

## 7. Transmit (`ath/xmit.c`)

One hardware queue (best effort, default contention parameters) carries everything. 32 buffers of 2.5 KB,
each starting with its `ar9003_txc` descriptor (filled by `ath9k_hw_set_txdesc`). The queue's FIFO takes 8
entries; each frame is its own entry, the rest wait in software. Completions arrive in order in a 64-entry
status ring (`ath9k_hw_setup_statusring`, read with `ath9k_hw_txprocdesc`).

Per frame (`ath_tx_fill_desc`/`ath_buf_set_rate`): header padded to 4 bytes, `pkt_len` = frame + FCS (+8
for the CCMP MIC the hardware appends), interrupt request, clear-dest-mask, duration update, key index and
AES key type for protected frames, up to four rate series with durations from `ath9k_hw_computetxtime`
(legacy) or `ath_pkt_duration` (MCS, 20 MHz, long GI), transmit power `MAX_RATE_POWER` (TPC off, as
Linux), CTS-to-self before OFDM frames when the AP signals ERP protection.

Rate control: the AP's rates form a ladder (its MCS 0-7 on an HT link, otherwise its legacy rates by
speed). Data frames use series 0 = current step x3, then the two steps below x2, then the lowest basic
rate x3. Ten successes on series 0 step up; two failures (one right after stepping up) step down.
Management, EAPOL and group-addressed frames go at the lowest basic rate.

## 8. Station (`ath/sta.c`)

* **Scan**: channels 1-11 actively (two probe requests at 1 Mb/s, ~90 ms per channel), 12-13 passively
  outside FCC domains (`ath_max_channel`). Beacons and probe responses fill a 24-entry table (BSSID, SSID,
  channel from the DS element, RSSI, privacy, HT, the beacon body for the Wireless LAN Monitor).
* **Join**: best RSSI among entries with the wanted SSID (and BSSID / `CHANNEL=` if set). Tune, set the
  BSSID filter, deauthenticate (clears stale state at the AP), open-system authentication (3 tries),
  association request with rates, RSN element (WPA2-PSK, CCMP), HT capabilities (HT20, short GI 20,
  MCS 0-7, SM power save off) and WMM information element when the AP offers HT or WMM. From the response:
  QoS (WMM), HT, rates, slot time, preamble, ERP protection; then AID into the hardware.
* **Keys**: the pairwise key goes into key cache slot 4 with the AP's address, group keys into slots 1-3
  (by key id, no address), both AES-CCM. Transmit uses slot 4; the driver builds the CCMP header with a
  48-bit packet number, the hardware encrypts and adds the MIC.
* **Data**: Ethernet -> QoS data (TID 0) or data, To-DS, RFC 1042 SNAP; received data From-DS only, from
  the BSSID, null frames dropped, retransmissions with a sequence number already seen dropped, A-MSDU
  split into subframes, unprotected frames other than EAPOL dropped once keys are in use. EAPOL never goes
  to the stack but into a 4-entry queue that the supplicant reads (GenMAC private OIDs).
* **Block Ack**: ADDBA requests are answered with status 37 (declined), so the AP sends no aggregates.
* **Link loss**: deauthentication/disassociation from the AP, or no beacon for 6 s (after 2 s the AP is
  probed with a directed probe request every second).

## 9. Limits and next steps

* No 40 MHz, no A-MPDU, no Block Ack, no short GI on transmit, single stream (the chip is 1x1).
* No antenna-diversity algorithm (`ath9k/antenna.c`) and no Bluetooth coexistence: the WB335 combo cards
  share the antenna with Bluetooth; with BT idle this is harmless.
* No power save, no replay counter check on receive, no WMM parameter update from the AP.
* No PAPRD (`ar9003_is_paprd_enabled` returns false) and no TX power control per rate.
* Single queue: no per-AC prioritisation.
