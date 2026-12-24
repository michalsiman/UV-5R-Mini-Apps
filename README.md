# Apps for the UV-5R Mini

The apps of [Open-UV5R-Mini](https://github.com/MegaTheLEGEND/Open-UV5R-Mini) that are not part of the firmware. Each one is a
single C file or, for the bigger ones, a few C or C++ files. Install them from the [Apps page](https://megathelegend.github.io/Open-UV5R-Mini/remote.html#apps): they go into
the radio's external flash and leave the main flash alone.

On the radio they are under **MENU → APPS** (the Bluetooth ones under **MENU → BLUETOOTH**), with a number beside each one:
type that number to jump to it. The numbers are the menu's, so they shift as apps are installed or deleted.

| App | What | Category |
| --- | --- | --- |
| [AES TEXT](aestext) | **Research only, for a dummy load.** Encrypted text in servers and channels | Digital |
| [ANTENNA](antenna) | antenna lengths for a frequency | Tools |
| [BITCHAT](bitchat) | the [Bitchat](https://github.com/permissionlesstech/bitchat) mesh over Bluetooth: public and private chats | Bluetooth |
| [BREAKOUT](breakout) | a game | Games |
| [CALC](calc) | a calculator | Tools |
| [CW BEACON](cwbeacon) | a line of Morse, once or every few minutes | Digital |
| [DMR](dmr) | **Experimental, not yet tried on a radio.** Both time slots: colour code, talkgroup, who talks, and the voice; text messages and trunked systems; receive only; needs the receive-audio wire | Listen |
| [DODGE](dodge) | a game | Games |
| [GLASS](glass) | hundreds of MHz on one screen; receive only | Listen |
| [KRYSTAL](krystal) | A digging puzzle: falling stones, crystals to collect, random caves | Games |
| [LEVEL](level) | signal levels, to compare antennas | Tools |
| [LOCKEE](lockee) | a radio locked to a few channels (children, a company, an event): channels and PTT only, a PIN for the owner; a home screen | Tools |
| [MDC ID](mdcid) | MDC1200 unit numbers; receive only | Digital |
| [MEENER](meener) | a platform game: ten rooms of a mine, lamps to take, air that runs out; PTT jumps and does not transmit | Games |
| [METRONOME](metronome) | 30 to 240 beats a minute | Tools |
| [MINES](mines) | a game | Games |
| [NEAR RPTRS](nearby) | Find and scan nearby FM repeaters with Bluetooth and the [Android companion](https://mini5r.repeater-scores.app/#phone). | Listen |
| [OK FREQS](okfreq) | Czech frequencies: calling, OK0 repeaters with shift and tone, shared channels, PMR446, air | Tools |
| [PAGER](pager-decoder) | **Experimental: run on a radio, no real page heard yet.** POCSAG 512/1200/2400 and FLEX 1600/3200/6400 pages; POCSAG can use the chip's own modem without the wire, FLEX needs the receive-audio wire | Listen |
| [PHARE](phare) | **Not yet tried on a radio.** A fox hunt: a radio keys a CW letter with your call sign, 3 hours at most, another reads it and shows its level. Or 2 to 5 foxes in turn and a finish beacon, as in radio orienteering | Tools |
| [REFLEX](reflex) | how fast are you | Games |
| [KISS TNC](kiss_tnc) | **Experimental: the 2X receive of 1.0 is not tried on air yet.** A general packet TNC: 1200 bit/s AX.25 for any KISS host (BBS, file transfer, APRS) over the cable or Bluetooth; the host can set frequency, bandwidth and power | Digital |
| [RNS TNC](rns_tnc) | **Experimental, not tried on a radio.** A KISS TNC for Reticulum: the programming cable in, AFSK out, MTU 224, no AX.25 header | Digital |
| [SAT](sat) | FM satellites with the Doppler shift followed; receive only | Listen |
| [TONECALL](tonecall) | tone bursts for repeaters | Tools |
| [ZONES](zones) | lists the zones (written by the CPS or Codeplug Studio) and a zone's channels, and puts the selected side in a zone; needs a system with the zone feature table | Tools |
| [APRS](aprs) | positions, stations heard and messages | Digital |
| [BLE SCAN](btscan), [BLE SPAM](blespam), [BT BEACON](btbeacon), [BT CHIRP](btchirp), [BT INFO](btinfo), [BT SERIAL](btserial), [FIND HUB](findhub) | Bluetooth tools | Bluetooth |
| [CHANNELS](chbook), [FREQ COPY](fcopy), [FREQ LIST](freqlist), [HAM REF](hamref), [MORSE](morseapp), [SIGNAL METER](meter), [SPECTRUM](spectrum), [TIMER](timer), [WATERFALL](waterfall) | were part of the system until 1.0.17 | Tools |
| [MARINE](marine), [SNAKE](snake), [SUB-GHZ](subghz), [TEXT](text) | were part of the system until 1.0.17 | Listen, Games, Digital |
| [TRUNK](trunk) | an experiment: the calls of a P25 trunked system, read from its control channel; no voice, receive only | Listen |

Most of these have only been tried on a PC and in an emulator. What was tried on a radio is in the firmware's
[testing.md](https://github.com/MegaTheLEGEND/Open-UV5R-Mini/blob/main/testing.md).

## An app's folder

| File | What |
| --- | --- |
| `manifest.json` | what the page needs to know about it |
| `NAME.c` | the app: one C file with a `USER_APP` line. Or several files, `.c`, `.cpp`, `.h` and `.hpp`, listed in the manifest |
| `NAME.png` | the picture on its card, square |

```json
{
  "name": "CALC",
  "title": "Calc",
  "version": "1.0",
  "author": "@octocat",
  "category": "Tools",
  "description": "A calculator with eight digits.",
  "source": "calc.c",
  "picture": "calc.png"
}
```

| In the manifest | What it is |
| --- | --- |
| `name` | the name on the radio, the same as in `USER_APP` |
| `title` | the name on the card |
| `version` | raise it with every change: the page offers an update when it is higher than the radio's |
| `author` | who made the app: one GitHub username with an `@`, as in a CODEOWNERS file, `"@octocat"`. The card links it to that profile (optional) |
| `category` | Tools, Listen, Digital, Games, Bluetooth or Other |
| `description` | the text on the card; supports `[label](https://example.com/)` links on updated installers |
| `source`, `picture` | the files. The folder, the source and the picture have the same name |
| `sources` | instead of `source` for several files: a list, the one with `USER_APP` first (`"sources": ["big.cpp", "part.cpp", "part.hpp"]`) |
| `news` | what this version brought, in a few words (optional) |
| `needs` | a system function that an older system may not have (optional) |
| `system` | the oldest system it installs on, "1.0.18" for example (optional). The site builds it only for that system and newer |
| `warning` | a warning on the card, with the same link format (optional) |
| `quiet` | `true`: its keys leave dual watch alone, for games (optional) |
| `id` | only for the apps that were part of the firmware once |

The site has a copy of this repository, made again once a day, and looks here when you open it: a change shows up on the Apps
page within minutes.

How to write one: [MAKE-APPS.md](https://github.com/MegaTheLEGEND/Open-UV5R-Mini/blob/main/docs/MAKE-APPS.md). Pull requests are
welcome. Your own apps can also stay in your own repository: paste its link on the Apps page.

## Checking a change

The tests are in the firmware's repository, which expects this one next to it (or its folder in `UV5R_APPS`):
`python tests/extra_host.py`, `node tests/userapp_host.mjs`, `node tests/bitchat_host.mjs`.

## Licence

[MIT with the Commons Clause](LICENSE.md). If you share it or something made from it, credit this project and link to
the original repository. You may use, copy, change and share these apps, also inside a business. You may
not sell them. This summary is not the licence; the text in [LICENSE.md](LICENSE.md) is.

Third-party code keeps its own licence, for example mbelib (ISC, the `MBELIB-COPYRIGHT` file beside it) and
`flashmap/flashmap.c` (Armel F4HWN, Apache-2.0, as its header says).
