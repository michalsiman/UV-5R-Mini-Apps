# KISS TNC: stručný návod

Univerzální KISS TNC pro Open-UV5R-Mini: AX.25 1200 Bd (AFSK Bell 202) pro libovolný KISS program. Spojení s BBS,
přenos souborů, NET/ROM, APRS. Celé AX.25 dělá program v PC nebo telefonu, rádio je modem a stará se o přístup
ke kanálu (CSMA). Podrobnosti jsou v `README.md`.

**Stav: experimentální, na rádiu zatím nevyzkoušeno.** Ověřeno v emulátoru firmwaru (vysílání bit po bitu, příjem
z FSK FIFO, ACKMODE, CSMA, ladění přes KISS). Největší otevřená otázka je, jak dobře FSK modem čipu BK4819 přijímá Bell 202 naživo.

## Instalace a spuštění

1. Na webu projektu otevři **Make an app**, vlož `kiss_tnc.c` a dej Build and install.
2. Nalaď packetovou frekvenci na vybrané straně (A/B). Aplikace použije její VFO nebo kanál.
3. **MENU → BLUETOOTH → KISS TNC**. Je v menu Bluetooth, protože jen tam systém půjčí aplikaci Bluetooth. Kabel
   funguje také.
4. Připoj PC programovacím kabelem (115200 8N1) nebo přes Bluetooth LE (`tools/ble_serial.py` z repozitáře firmwaru
   udělá TCP port 5005).

**Frekvence přímo v aplikaci:** `MENU` otevře seznam: `RADIO AS SET` (jak je nastavené rádio), 144.800 APRS EU,
144.390 APRS US, 145.825 ISS a vlastní `OWN1`–`OWN3`. Šipkami vyber, `MENU` potvrdí. Na řádku OWN napiš šest číslic,
třeba `433625` = 433,625 MHz. V seznamu `*` přepíná šířku pásma (rádio / 12,5 / 25 kHz) a `=` výkon (rádio / HIGH / LOW). Klávesu `#` si firmware bere jako F.
Volba se pamatuje a použije při každém otevření aplikace. Po EXIT je rádio zpět, jak bylo.

Klávesy: `*` přijímací profil `1K2 2X` (výchozí: čip jen vzorkuje dvojnásobnou rychlostí 2400 a bity hledá aplikace, převzato z TNC BLE 0.6 od @jpontius) → `1K2 A` (demodulátor 1200/1800 Hz jako TA1JS) → `1K2 B` (demodulátor 1200/2400 Hz, jinak stejně) → `1K2 ALT`, `2` zesílení FSK přijímače `G0`–`G3` (výchozí G3), `1` kontrola AX.25 zap/vyp, `3` READY pro Reticulum,
`5` párování Bluetooth, `0` nulování čítačů, `EXIT` konec.

## Když příjem nic nedekóduje

Řádek `SYNC … W … FL …` ukazuje, kam až příjem dojde:
* `SYNC n/c`: kolik packetů modem čipu zachytil, `c` z nich při nosné. Zachycení bez nosné je jen šum.
* `W`: kolik slov (po 2 bajtech) se z posledního packetu přečetlo, nejvýš 125.
* `FL`: kolik příznaků HDLC (`0x7E`) v nich dekodér našel. Kolem 8 je náhoda (šum). Skutečný packet má na začátku desítky příznaků, takže FL nad 20 znamená, že demodulátor bity chytá.
* `BAD` na řádku `RX`: rámce, které se našly, ale nesedí jim kontrolní součet.

**Automatický test příjmu.** Klávesa `4` zapne `AUTO`: aplikace každou minutu přepne na další z 16 kombinací
(profil 2X/A/B/ALT × zesílení 0–3) a ke každé si zapisuje packety přijaté s nosnou. Klávesa `6` ukáže tabulku:
`PKT` počet packetů, `AVG` a `MAX` průměr a maximum příznaků HDLC (kolem 8 = šum, nad 20 = demodulátor chytá bity),
`RX` dobré rámce. `X` v tabulce znamená 2X, `L` ALT, `<` označuje právě zkoušenou kombinaci. Šipky stránkují, v tabulce `4`
zapne a vypne AUTO a `0` ji vynuluje. Nech běžet aspoň 15–30 minut na 144,800 a tabulku (všechny 3 stránky) vyfoť.

Klávesa `9` ukáže surová data posledního packetu (šipky stránkují, EXIT zpět). Stačí je vyfotit. Z PC je stáhne
`python3 tools/kissradio.py /dev/ttyUSB0 raw`.

Dokud se nic nepřijme, je pod tím vidět typ RF čipu (`RF CHIP 4819` nebo `4829`). Na čipu 4829 aplikace sama nastaví
registr `REG_73 = 0x4682`, bez kterého FSK nefunguje a který systémy starší než 1.0.24 nenastavují. Po EXIT ho vrátí.

## Doporučené nastavení hostitele

**PACLEN 128, MAXFRAME (okno) 2, TXDELAY 300 ms, SLOTTIME 100 ms, PERSIST 63.**

Linux, `/etc/ax25/axports`:

```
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

## Frekvence, šířka pásma a výkon z PC

Pro ovládání rádia přes KISS neexistuje společný standard. KISS na to vyhrazuje příkaz 6 (SETHARDWARE) a nechává ho
na každém TNC. Aplikace používá podpříkazy **protokolu KISS modemu MeshCore**, nejúplnější zveřejněné schéma (tabulka
je v README). Příkazy RNode použít nejde: leží na KISS 1, 2 a 3, tedy TXDELAY, P a SLOTTIME.

* `09` SetRadio: frekvence v Hz a šířka pásma v Hz (12500 úzké, 25000 široké), čísla little endian
* `0B` GetRadio: přečte frekvenci a šířku pásma
* `0A` / `0C`: nastaví / přečte výkon v dBm (34 a víc HIGH, méně LOW; čte se 37 nebo 30)
* dále RSSI, obsazenost kanálu, čítače, baterie, ping

Nastavení platí, dokud je aplikace otevřená. Po EXIT se VFO vrátí, jak bylo, a nic se mezitím neukládá. Na displeji
je pak `HOST`.

```bash
python3 tools/kissradio.py /dev/ttyUSB0 set 144.800 --bw 12.5 --power low
```

```bash
python3 tools/kissradio.py /dev/ttyUSB0 get
```

Skript spusť před `kissattach` nebo mezi relacemi. Sériový port může mít otevřený vždy jen jeden program. Přes
Bluetooth: `tcp:localhost:5005` s `ble_serial.py`.

LinBPQ: `PROTOCOL=KISS`, `KISSOPTIONS=ACKMODE`, `SPEED=115200`, `MAXFRAME=2`, `PACLEN=128` (viz README).

## Omezení

* Příjem `1K2 2X`: modem čipu vzorkuje linku 2400× za sekundu v oknech asi 2 kB (6,8 s) a aplikace dekóduje oba proudy vzorků. Stejně přijímá TNC BLE 0.6, které na rádiu s čipem 4829 dekódovalo 9 z 10 rámců. V této aplikaci to na vzduchu zatím nikdo neověřil.
* Profily A/B/ALT čtou jen 250 B po synchronizaci. Pro ně drž rámce do ~200 B a okno malé (MAXFRAME 1–2).
* Během vysílání se nečte kabel (vejde se ~540 B). Při MAXFRAME 2 a PACLEN 128 to nevadí.
* Systém (verze ≤ 1.0.22) čte bajty z kabelu i jako příkazy monitoru. Textový řádek začínající `!` uvnitř dat by se
  vykonal jako příkaz. Opravu obsahuje `firmware-fixes.diff`. Do té doby použij Bluetooth nebo takové řádky
  neposílej kabelem.
