# Testing

The driver is untested on hardware. These steps are meant to find where it stops.

## 1. Before booting

* One AR9565 / QCA9565 card (`168C:0036`). `pcitool` or the ArcaOS hardware manager shows the IDs.
* Remove GenMAC and any other `WRND32$` driver from `CONFIG.SYS`.
* `DEVICE=C:\IBMCOM\MACS\ATH9K.OS2 /V` prints what it found during boot.
* A COM1 terminal (115200 8N1, or a VM serial port to a file) shows `[ATH9K ...]` progress lines.

## 2. Load

At boot the driver finds the card, sizes and maps BAR0 and allocates DMA memory; it does not touch the
chip yet. Expected boot text: the driver banner and `NDIS MAC registered`. Problems at this point are in
the OS/2 layer (PCI, memory, PROTOCOL.INI).

## 3. Bring up

```
echo up > \DEV\WRND32$
copy \DEV\WRND32$ con
```

Look at:

| Line | Expected |
|---|---|
| `PCI=... ID=168C:0036 SUB=... BARLEN=00080000` | the card; `CARD=` shows the Linux PC-OEM flags for its subsystem id |
| `STATE=0005 READY CHIP=AR9565 1.x MACVER=02C0` | hardware layer initialised; `STATE=0002`/`0003` with `FAILED`: see `LASTERR=` |
| `REGDOMAIN=... COUNTRY=..` | from the EEPROM/OTP |
| `MAC=... EEPROM=...` | the adapter's address (not 00:00:...) |
| `CH=1 NOISE=-1xx` | the first reset worked; noise around -110 to -95 |
| `IRQS=` | grows when frames arrive; `0` means no interrupt: the driver still works through polling, slowly |
| `IRQ=.. MSI=1/vv/stage7 ...` | `MSI=1`: an MSI vector `vv` from ACPI.PSD is in use. `MSI=0` with `stage`: 1 no ACPI.PSD, 2 PSD table not found, 3 allocation refused (`rc`), 5 SetIRQ refused (`sirq`); the legacy `LINE` is used then. If `IRQS=` stays 0 with MSI, try `MSI = 0` in PROTOCOL.INI, and with the line, `IRQ = n` |
| `RM=stage4/0000/irq0000` | registered with the Resource Manager (stage < 4 or non-zero codes: it was not; harmless for the driver) |
| `RX frames=... beacons=...` | grows within seconds near any access point |

`LASTERR=hardware init failed` with a negative number: the Linux errno from `ath9k_hw_init`
(-5 = EIO: reset/wake-up failed, -22 = EINVAL: EEPROM/OTP unreadable, -95 = unsupported MAC revision).

## 4. Scan

`echo scan > \DEV\WRND32$`, then `copy \DEV\WRND32$ con`: `SCAN channels=11` (or 13), `probes=`, and
`NET=` lines (channel, RSSI, S/O = secure/open, n/g, BSSID, SSID). `TX ok=` should grow (probe requests).
`TX err=`/`xretry=` growing with `ok=0` points at the transmit path.

## 5. Join an open network

`echo join MyOpenNet > \DEV\WRND32$`. `LINK=JOINED <ch> AID=...`. Otherwise `JFAIL=`:
1 not in scan table, 2 no authentication reply, 3 authentication refused, 4 no association reply,
5 association refused (`ASSOC=` status), 8 adapter not up, 9 channel change failed, 10 could not transmit.
Then set an IP address on `lanN` (`ifconfig lan0 ...` / DHCP) and ping. `RATE=` shows the rate in use,
`TXSERIES` how often each retry series ended a frame.

## 6. WPA2-PSK

Use the Wireless LAN Monitor or wpa_supplicant as with GenMAC. `RXSTA eapol=` counts handshake frames;
`PTK AUTHORIZED` appears when the pairwise key is in. `decrypt=` growing means received frames failed
CCMP: report it with the status text.

## 7. What to report

The full `copy \DEV\WRND32$ con` output at the point where things stop, the COM1 log if available, and
the card's subsystem ID.
