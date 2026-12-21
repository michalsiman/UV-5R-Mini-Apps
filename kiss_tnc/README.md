# KISS TNC

A general packet radio TNC for Open-UV5R-Mini: 1200 bit/s AFSK (Bell 202), AX.25, for any program that speaks
**KISS**. The host program handles AX.25 itself: connected mode to a BBS, file transfer (YAPP, 7plus, …), NET/ROM,
APRS, digipeating. The radio is the modem and handles channel access (CSMA).

```
host (Linux AX.25, LinBPQ, Pat, QtTermTCP, Xastir, YAAC, APRSdroid, Reticulum…)
   │  KISS: programming cable 115200 8N1, or Bluetooth LE (Nordic UART service)
   ▼
UV-5R Mini, KISS TNC app ── queue of 16 frames, p-persistence CSMA, one key-up per burst
   ▼
BK4819: AFSK 1200/2200 Hz out (tone generator), FSK modem in, our own HDLC receiver
```

> **Status: experimental. It has not been tried on a radio yet.** Everything below has been checked in the
> firmware's own emulator (see *Tests*). Nobody has checked on the air yet whether the BK4819's FSK modem receives Bell 202 AFSK
> well (see *Limits*).

## On the radio

1. Install the app: on the site's **Make an app** page paste `kiss_tnc.c`, then Build and install (once it is in
   UV-5R-Mini-Apps, from the Apps page).
2. Tune the selected side to the packet frequency (the app uses that side's VFO or channel; FM, 12.5 or 25 kHz), or
   let the host tune it over KISS (below).
3. Open **MENU → BLUETOOTH → KISS TNC**. It is listed under Bluetooth because the system lends Bluetooth only to
   apps listed there. The cable works too.
4. Connect the host: the programming cable (`/dev/ttyUSB0`, `COM3`, …, 115200 8N1) or Bluetooth (below).

| Key | What it does (kept across power-off) |
|---|---|
| `MENU` | frequency list: `RADIO AS SET`, 144.800 APRS EU, 144.390 APRS US, 145.825 ISS, and `OWN1`–`OWN3`. UP/DOWN pick, MENU sets; on an OWN line type six digits (`433625` = 433.625 MHz). `*` bandwidth (radio / 12.5 / 25 kHz), `=` power (radio / HIGH / LOW; `#` is the system's F key, F ▲ also works). The choice is applied each time the app opens; on EXIT the radio is back as it was |
| `*` | receive profile: `1K2 2X` (default: the chip only samples the line at 2400, two samples a bit, in ~2 kB windows synced on `0xFFFC`, and the app decodes both sample streams, as @jpontius's TNC BLE 0.6 does), `1K2 A` (the chip's FFSK 1200/1800 demodulator set up as TA1JS's UV-K5 firmware receives APRS), `1K2 B` (the 1200/2400 demodulator with the same framing), `1K2 ALT` (1200/2400 with a 32-bit sync). Bell 202's 2200 Hz is between the chip's tones; transmit is always Bell 202 |
| `4` / `6` | receive test: `4` AUTO tries the 16 profile x gain pairs, a minute each; `6` shows a table per pair of the packets heard with a carrier (`PKT`), the average and most HDLC flags in them (`AVG`, `MAX`: about 8 is noise) and good frames (`RX`). In the table: UP/DOWN pages, `4` AUTO on/off, `0` clears |
| `2` | FSK RX gain `G0`–`G3` (REG_58 bits 9-8, default 3) |
| `1` | AX.25 check on/off: on (default), frames that are not AX.25 are not sent; off for non-AX.25 KISS users |
| `3` | Reticulum READY (KISS 0x0F) flow control on/off (default off) |
| `5` | Bluetooth pairing mode |
| `0` | counters to 0 |
| `EXIT` | back; the cable and Bluetooth go back to the system |

Receive diagnostics: `SYNC n/c` counts the packets the chip's modem synced on, `c` of them with a carrier (a sync without one is noise); `W` the FIFO words read of the last one (125 at most); `FL` the most HDLC flags one of the 8 decoders found in them (NRZI line levels or bits as they are, x byte and bit orders; about 8 in 125 words is chance, a real packet's preamble gives tens); `BAD` frames found with a bad FCS; `RX` good frames. Key `9` shows the last packet's raw FIFO words (UP/DOWN pages), and SETHARDWARE `0x40` (`kissradio.py PORT raw`) gives them to a PC. Until something is heard the line under them shows the RF chip (`RF CHIP 4819` or `4829`); on the 0x4829 the app sets `REG_73 = 0x4682`, which FSK needs and which systems before 1.0.24 don't set, and puts it back on EXIT.

The screen shows the frequency, bandwidth (`N`/`W`), power (`HIGH`/`LOW`) and `HOST` once the host has retuned, the links (`CABLE OPEN`, `BT LINK`), the KISS parameters the host sent,
the state (`IDLE`, `WAITING` for the channel, `SENDING`, `HEARING`), the queue, counters (`RX`, `TX`, `IN` from the
host, `DROP`, `BAD FCS`, `DENY`), the last station heard, the RX profile and gain (`1K2 2X G3`), and why a transmission was refused (`NO TX PATH HERE`, the TX
lock, …).

### KISS

| Command | |
|---|---|
| `0x00` data | an AX.25 frame without its FCS; the radio adds the FCS |
| `0x01` TXDELAY, `0x02` P, `0x03` SLOTTIME | used (10 ms units; P 0–255). Defaults until the host sends them: 300 ms, 63, 100 ms |
| `0x04` TXTAIL | accepted; the tail is always three flags |
| `0x05` FULLDUPLEX | 1: no carrier sense |
| `0x0C` ACKMODE | as BPQ uses it: 2 id bytes, then the frame; the id comes back once the frame has been sent |
| `0x06` SETHARDWARE | radio control, below |
| `0xFF` | ignored |

Only port 0. Frames heard on the air go to every link that is up, the cable and Bluetooth. Packets are sent without
the side's sub-audio tone and PTT ID (as the APRS app sends).

### Radio control: frequency, bandwidth, power (KISS `0x06`)

KISS has no common standard for tuning a radio: it leaves command 6 (SETHARDWARE) to each TNC. The commands here
follow **MeshCore's KISS modem protocol** (`docs/kiss_modem_protocol.md` in
[meshcore-dev/MeshCore](https://github.com/meshcore-dev/MeshCore)), the most complete published scheme. A host
written for it works unchanged. RNode's frequency commands can't be used: they are KISS 1, 2 and 3, which are
TXDELAY, P and SLOTTIME on every other TNC.

The frame is `C0 06 <sub-command> <data> C0`. Numbers are little endian. An answer is `C0 06 <sub-command | 0x80>
<data> C0`; a Set is answered with the Get answer, so the host sees what the radio actually did. An error is
`C0 06 F1 <code> C0`: `01` wrong length, `02` invalid value, `05` unknown sub-command. Plain KISS hosts ignore
command 6 frames.

| Sub-command | Data | Answer |
|---|---|---|
| `09` SetRadio | frequency Hz (4) [, bandwidth Hz (4) [, SF, CR]] | `8B` |
| `0B` GetRadio | | `8B` frequency Hz (4), bandwidth Hz (4): 12500 narrow / 25000 wide, SF 0, CR 0 |
| `0A` SetTxPower | dBm (1): 34 and up HIGH, below LOW | `8C` |
| `0C` GetTxPower | | `8C` dBm (1): 37 HIGH, 30 LOW (nominal; the radio has two levels) |
| `0D` GetCurrentRssi | | `8D` dBm (1, signed) |
| `0E` IsChannelBusy | | `8E` 1 busy / 0 free |
| `11` GetVersion | | `91` 1, 0 |
| `12` GetStats | | `92` received (4), sent (4), FCS errors (4) |
| `13` GetBattery | | `93` mV (2) |
| `16` GetDeviceName | | `96` `UV-5R MINI KISS TNC` |
| `17` Ping | | `97` |
| `1B` GetCapabilities | | `9B` 0 (4) |

* SetRadio: the bandwidth may be left out, or 0, to keep it as it is. Up to 18750 Hz is narrow (12.5 kHz), above
  that wide (25 kHz). SF and CR (LoRa) are ignored. The frequency must be in the radio's range (18–660 and
  840–1300 MHz); whether it may transmit there is checked at each transmission, as for PTT (`DENY`).
* SetRadio makes the side simplex FM, without sub-audio tones or a TX shift.
* **What the host tunes lasts while the app is open.** On EXIT the side's VFO or channel comes back as it was, and
  nothing is saved meanwhile, as in the APRS app.

Example, 144.800 MHz narrow: `C0 06 09 00 79 A1 08 D4 30 00 00 C0` → `C0 06 8B 00 79 A1 08 D4 30 00 00 00 00 C0`.

`tools/kissradio.py` does it from a PC (pyserial for a serial port), before `kissattach` / LinBPQ open the port or
between sessions (one program at a time can have a serial port), or over Bluetooth through `ble_serial.py`:

```bash
python3 tools/kissradio.py /dev/ttyUSB0 set 144.800 --bw 12.5 --power low
```

```bash
python3 tools/kissradio.py /dev/ttyUSB0 get
```

```bash
python3 tools/kissradio.py tcp:localhost:5005 info
```

## Hosts

Short frames and a small window suit this modem (see *Limits*): **PACLEN 128, MAXFRAME (window) 2**.

### Linux AX.25 (kissattach): BBS, `call`, `axcall`, Pat, NET/ROM

`/etc/ax25/axports`:

```
# name  callsign   speed   paclen  window  description
uv5r    OK1ABC-1   115200  128     2       UV-5R Mini KISS TNC
```

```bash
sudo kissattach /dev/ttyUSB0 uv5r
```

```bash
sudo kissparms -p uv5r -t 300 -s 100 -r 63
```

```bash
axcall uv5r OK0BBS
```

### LinBPQ / BPQ32

```
PORT
 PORTNUM=1
 ID=UV-5R Mini 1200
 TYPE=ASYNC
 PROTOCOL=KISS
 KISSOPTIONS=ACKMODE
 COMPORT=/dev/ttyUSB0
 SPEED=115200
 TXDELAY=300
 SLOTTIME=100
 PERSIST=63
 MAXFRAME=2
 PACLEN=128
 FRACK=7000
 RESPTIME=1500
ENDPORT
```

### Bluetooth LE

The radio offers its Nordic UART service (paired devices only, by default). On a PC, `tools/ble_serial.py` from the firmware
repository makes it a TCP port. Programs that speak KISS over TCP (e.g. QtTermTCP, YAAC) connect to
`localhost:5005`. For kissattach, put a pseudo-terminal in front:

```bash
python tools/ble_serial.py --port 5005
```

```bash
socat PTY,link=/tmp/uv5r,raw,echo=0 TCP:127.0.0.1:5005
```

```bash
sudo kissattach /tmp/uv5r uv5r
```

Phones: an app that does KISS over a "BLE serial" (Nordic UART) link can use it directly. Not every APRS or packet app
can: some expect another BLE KISS service.

## Limits

* **Receive (2X) is not tried on the air in this app yet.** The radio's audio does not reach the processor, so the
  BK4819's FSK modem is used as a sampler: its bit clock at 2400 (`REG_72` 24778), two samples a line bit, ~2 kB
  windows (`REG_5D` bits 7-5), sync `0xFFFC`; the app undoes NRZI and finds HDLC frames in both sample streams. At the
  chip's 1200 clock (profiles A, B, ALT) the free-running clock samples anywhere in a bit, and raw dumps from a 0x4829
  radio were noise. The 2X way is @jpontius's (TNC BLE 0.6, 9 of 10 test frames on an NRFB radio). A radio with the
  [receive-audio wire](https://github.com/MegaTheLEGEND/Open-UV5R-Mini/blob/main/docs/RX-WIRE.md) could later use the
  firmware's software Bell 202 demodulator (`src/radio/afsk.c`) instead.
* **In profiles A, B and ALT the modem reads 250 bytes after each sync word**, then waits for the next one. That is enough for a frame of about
  200 bytes of information. A frame that crosses that window in a long burst from the other station is lost and repeated
  by AX.25. Hence PACLEN ≤ 128–200 and MAXFRAME 1–2, on both ends if you can.
* **Transmitting blocks the processor** (as the APRS app does). During a burst (at most 8 frames or 8 s) the cable is
  not read: the UART holds about 540 bytes, and anything beyond that is lost. With MAXFRAME 2 and PACLEN 128 that
  doesn't happen. Before each key-up the app waits until the cable has been quiet for 40 ms, so a host's whole window goes in one
  key-up.
* **The debug monitor on the cable (system ≤ 1.0.22).** The system also reads every cable byte as a possible
  `!command` line, so a text line beginning with `!` inside a frame (e.g. a BBS message) is run as a command. This was
  shown in the emulator: `!ping` answered `@pong`. `firmware-fixes.diff` stops that while an app has the cable. Until a
  system with the fix is out, use Bluetooth, or don't send lines beginning with `!` over the cable.
* Bluetooth: 20-byte notifications. During a long transmission the Bluetooth stack is not served, and whether a link
  survives an 8 s burst is not known.
* 1200 bit/s only. One KISS port.

## Tests

`tests/kiss_tnc_emu.mjs` runs the app in the firmware's emulator (`emu/boot_chain.py` with
`tests/boot_chain-hexuart.diff`: raw cable bytes, a moving `SYSTEM_Raw` clock, and the transmitted tones as bits). It
builds the app with the native pi32v2-llvm release the same way the "Make an app" page does (`tests/nbuild.mjs`). The
test opens the app, drives it over the cable with exact bytes and checks the following:

* KISS parameters reach the app; TXDELAY 100 ms becomes 15 flags
* a 15-byte SABM goes out bit for bit (HDLC flags, bit stuffing, NRZI, FCS), decoded back from the BK4819's tone words
* ACKMODE: the frame goes without its id, and the id comes back
* four I frames in one write (with 0xC0 and 0xDB in the data) go out in order **in one key-up**
* the largest AX.25 frame (8 digipeaters and 256 bytes, 328 bytes) goes out
* a signal on the channel holds a frame back until it is gone (CSMA)
* frames with bad addresses, too-short frames and frames for another port are dropped, and none of them is sent
* a 15-byte UA and an I frame with 180 bytes of information put into the FSK modem's FIFO come out of the KISS port
  whole. The system's own receiver (`AX25_MIN_FRAME` = 18) would drop the UA
* radio control: GetRadio/GetTxPower, SetRadio (433.500 narrow, 144.800 with the bandwidth kept, wide with SF and CR),
  SetTxPower low/high with the screen following, the errors (700 MHz, short, unknown), and every other Get; after
  retuning, frames still go out and are still heard
* EXIT hands the cable back, and the VFO is back on its frequency

```bash
cd Open-UV5R-Mini && make TOOLCHAIN=<pi32v2-llvm>/bin && git apply <this>/tests/boot_chain-hexuart.diff
```

```bash
ISA=../pi32v2-isa LLVM=<pi32v2-llvm> node <this>/tests/kiss_tnc_emu.mjs <this>/kiss_tnc.c
```

## Firmware fixes (`firmware-fixes.diff`)

* `src/app/app.c`: the debug monitor does not read the cable while an app has claimed it. Programming (the CHIRP hello)
  still comes first.
* `src/radio/ax25.h`: `AX25_MIN_FRAME` 18 → 17, so the system's own receiver takes AX.25 control frames too. The app
  does not need this, because it has its own receiver.

With both applied: `tests/aprs_host.py` passes (on Linux with `-std=gnu11` for `M_PI`), `tests/serial_emu.mjs`
passes, and the KISS test shows that the monitor no longer answers.

## Bench plan for a radio

1. Cable loopback: open the app, `kissparms`, watch `IN` go up, no RF (a dummy load or a TX-locked frequency: `DENY` and
   the reason on the screen).
2. TX into a dummy load / attenuator with a second receiver and Direwolf: frames decode, TXDELAY is right, the deviation
   is reasonable.
3. RX from Direwolf or a hardware TNC: `*` both modes, a 15-byte frame (`axcall` to a non-existent station sends SABMs),
   and 128- and 200-byte I frames.
4. A connection to a BBS, and a file transfer, with PACLEN 128 and MAXFRAME 2.
