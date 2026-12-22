// KISS TNC end to end in the firmware's own emulator (emu/boot_chain.py with boot_chain-hexuart.diff applied).
//   cd <Open-UV5R-Mini checkout, built with make> && ISA=<pi32v2-isa> LLVM=<pi32v2-llvm> node <this> <kiss_tnc.c>
// The app is built with the pi32v2-llvm release as the page builds it, put on the external flash, opened with the
// = key, and driven over the cable with exact bytes. What it transmits is read back from the BK4819's tone words
// (#afsk: the bits with NRZI undone) and decoded as HDLC; what it receives is put into the BK4819's FSK FIFO.
import { spawn } from 'node:child_process';
import { createInterface } from 'node:readline';
import { readFileSync, mkdirSync } from 'node:fs';
import { resolve } from 'node:path';
import { buildNative } from './nbuild.mjs';

const { LineLink } = await import(resolve('web/lib/remote.js'));
const { readConf, readSection, readOptions, putSetting } = await import(resolve('web/lib/settings.js'));
const { extImage } = await import(resolve('tests/userbuild.mjs'));
const ISA = resolve(process.env.ISA || '../pi32v2-isa'), LLVM = resolve(process.env.LLVM || '../pi32v2-llvm');
let bad = 0;
const check = (ok, what) => { bad += !ok; console.log((ok ? 'ok    ' : 'FAIL  ') + what); };
const sleep = ms => new Promise(r => setTimeout(r, ms));
const hex = b => Buffer.from(b).toString('hex');

// ---------------------------------------------------------------- AX.25 / HDLC / KISS
function fcs(b) { let c = 0xFFFF; for (const x of b) { c ^= x; for (let k = 0; k < 8; k++) c = c & 1 ? (c >> 1) ^ 0x8408 : c >> 1; } return ~c & 0xFFFF; }
function addr(call, last, cmd = false) {
  const [c, ssid = '0'] = call.split('-'), o = [];
  for (let i = 0; i < 6; i++) o.push((c.charCodeAt(i) || 32) << 1);
  o.push(0x60 | (cmd ? 0x80 : 0) | (Number(ssid) << 1) | (last ? 1 : 0));
  return o;
}
const frame = (dst, src, ctl, info = null, pid = 0xF0) => [...addr(dst, false, true), ...addr(src, true), ctl, ...(info ? [pid, ...info] : [])];
const SABM = frame('OK0BBS', 'OK1ABC-1', 0x3F);
const UA = frame('OK1ABC-1', 'OK0BBS', 0x73);
const kiss = (cmd, d) => { const o = [0xC0, cmd]; for (const x of d) o.push(...(x === 0xC0 ? [0xDB, 0xDC] : x === 0xDB ? [0xDB, 0xDD] : [x])); o.push(0xC0); return o; };
function unkiss(bytes) {               // every frame in a byte stream: [{cmd, data}]
  const out = []; let cur = null, esc = false;
  for (const b of bytes) {
    if (b === 0xC0) { if (cur && cur.length) out.push({ cmd: cur[0], data: cur.slice(1) }); cur = []; continue; }
    if (!cur) continue;
    if (b === 0xDB) { esc = true; continue; }
    cur.push(esc ? (b === 0xDC ? 0xC0 : b === 0xDD ? 0xDB : b) : b); esc = false;
  }
  return out;
}
function hdlcDecode(bits) {            // bits with NRZI undone -> frames with a good FCS (FCS left off)
  const out = []; let sr = 0, inF = false, cur = [], byte = 0, n = 0, ones = 0;
  for (const ch of bits) {
    const b = ch === '1' ? 1 : 0;
    sr = (sr >> 1 | b << 7) & 0xFF;
    if (sr === 0x7E) {
      if (inF && cur.length >= 4 && n === 7) {
        const d = cur.slice(0, -2);
        if (fcs(d) === (cur.at(-2) | cur.at(-1) << 8)) out.push(d); else out.push({ badfcs: cur });
      }
      inF = true; cur = []; n = 0; ones = 0; continue;
    }
    if (!inF) continue;
    if (b) { if (++ones >= 7) { inF = false; continue; } } else { if (ones === 5) { ones = 0; continue; } ones = 0; }
    byte = byte >> 1 | b << 7; if (++n === 8) { cur.push(byte & 0xFF); n = 0; }
  }
  return out;
}
function fifoOf(f, pre = 6, post = 3) { // what the chip's FIFO would hold: line levels, stream order, low bit first
  const bits = [];
  const flag = () => { for (let i = 0; i < 8; i++) bits.push((0x7E >> i) & 1); };
  for (let i = 0; i < pre; i++) flag();
  let ones = 0;
  for (const x of [...f, fcs(f) & 255, fcs(f) >> 8]) for (let i = 0; i < 8; i++) {
    const b = (x >> i) & 1; bits.push(b);
    if (b) { if (++ones === 5) { bits.push(0); ones = 0; } } else ones = 0;
  }
  for (let i = 0; i < post; i++) flag();
  let lv = 0; const levels = bits.map(b => (b ? lv : (lv ^= 1)));
  const out = [];
  for (let i = 0; i < levels.length; i += 8) { let v = 0; for (let k = 0; k < 8; k++) v |= (levels[i + k] ?? lv) << k; out.push(v); }
  if (out.length & 1) out.push(lv ? 0xFF : 0);
  return out;
}

function fifoOf2(f, pre = 6, post = 3) { // 2X: the chip samples at 2400: each line level twice, bytes in time order, high bit first
  const one = fifoOf(f, pre, post), lv = [];
  for (const v of one) for (let k = 0; k < 8; k++) { const b = (v >> k) & 1; lv.push(b, b); }
  const out = [];
  for (let i = 0; i < lv.length; i += 8) { let v = 0; for (let k = 0; k < 8; k++) v |= (lv[i + k] ?? 0) << (7 - k); out.push(v); }
  if (out.length & 1) out.push(out[out.length - 1] & 1 ? 0xFF : 0);
  return out;
}

// ---------------------------------------------------------------- the emulator
class Emu extends LineLink {
  constructor(ext) {
    super();
    this.texts = []; this.afsk = []; this.uart = []; this.app = false; this.keyups = 0;
    this.p = spawn('python', ['emu/boot_chain.py', '--isa', ISA, '--tools', `${LLVM}/bin`, '--serve', '--texts', '--hexuart', '--calib', '--ext', ext],
      { stdio: ['pipe', 'pipe', 'inherit'] });
    createInterface({ input: this.p.stdout }).on('line', l => {
      if (l.startsWith('#text ')) this.texts.push(l.slice(6).split(' ').slice(2).join(' '));
      else if (l.startsWith('#afsk ')) this.afsk.push(l.slice(6));
      else if (l === '#keyup') this.keyups++;
      else if (l.startsWith('#uart-out ')) { const b = Buffer.from(l.slice(10), 'hex'); if (this.app) this.uart.push(...b); else this.gotText(b.toString('latin1')); }
      else if (l.startsWith('EXT WRITE OUTSIDE') || /Traceback|Error/.test(l)) console.log('EMU: ' + l);
    });
  }
  async write(b) { this.p.stdin.write(new TextDecoder().decode(b).replace(/\r\n/, '\n') + '\n\n'); }
  raw(line) { this.p.stdin.write(line + '\n'); }
  bytes(b) { this.raw('HEX ' + hex(b)); }
  cmd(c) { return super.cmd(c, 8000); }
  async state() { return (await this.cmd('state'))[0]; }
  async key(k, ms = 70) { await this.cmd(`key ${k} ${ms}`); await sleep(ms + 150); }
  async home() { for (let i = 0; i < 5 && !(await this.state()).includes('screen MAIN'); i++) await this.key('EXIT'); }
  async set(n, what) {
    const s = (await readConf(this)).sections.find(x => x.name === 'BUTTON MAP');
    const r = (await readSection(this, s.id)).find(x => x.name === n), o = await readOptions(this, r);
    const got = await putSetting(this, r.id, o.indexOf(what));
    check(got.value === what, `${n}: ${got.value}`);
  }
  press(k) { this.raw(`KEY ${k}`); }
  async idle(n = 10) { for (let i = 0; i < n; i++) { this.raw(''); await sleep(20); } }
  end() { this.p.stdin.write('QUIT\n'); this.p.kill(); }
}
async function until(r, pred, why, ms = 20000) {
  const t = Date.now();
  while (Date.now() - t < ms) { const v = pred(); if (v) return v; this_tick(r); await sleep(20); }
  check(false, `${why}: timed out (texts: ${r.texts.slice(-8).join(' | ')})`);
  return undefined;
}
const this_tick = r => r.raw('');
const lastText = (r, re) => r.texts.filter(t => re.test(t)).pop();

// ---------------------------------------------------------------- the test
const code = readFileSync(process.argv[2], 'utf8');
const b = await buildNative(resolve('.'), LLVM, code);
check(b.m && !b.complaints.length, `KISS TNC builds: ${b.m ? b.m.size + ' bytes' : b.err + '\n' + b.log.join('\n')}`);
mkdirSync('build/tmp', { recursive: true });
const ext = resolve(extImage([b.m], 'build/tmp/kiss_ext.bin'));
const r = new Emu(ext);
await r.cmd('ping');
await r.home();
await r.set('= PRESS', 'KISS TNC');
await r.key('EQ');
r.app = true;                            // from here on the cable is the app's: bytes, not monitor lines
check(!!(await until(r, () => lastText(r, /^CABLE OPEN/), 'the app opens and claims the cable')), 'KISS TNC opens and has the cable');
console.log('      screen: ' + r.texts.slice(-10).join(' | '));
await r.idle(5);

// KISS parameters
r.bytes([...kiss(0x01, [10]), ...kiss(0x02, [255]), ...kiss(0x03, [5])]);
check(!!(await until(r, () => lastText(r, /^TD100 P255 SL50/), 'the parameters')), 'TXDELAY 100 ms, P 255, SLOTTIME 50 ms reach the screen');

// a SABM: 15 bytes, the frame the system's own receiver could never take
const nAfsk = () => r.afsk.length;
let a0 = nAfsk();
r.bytes(kiss(0x00, SABM));
await until(r, () => nAfsk() > a0, 'the SABM goes on the air');
let got = hdlcDecode(r.afsk.slice(a0).join(''));
check(got.length === 1 && hex(got[0]) === hex(SABM), `the SABM on the air, bit for bit through flags, stuffing, NRZI and FCS (${got.length} frame)`);
{ const flags = (r.afsk[a0].match(/^0*?((01111110)+)/) || ['', ''])[1].length / 8; check(flags >= 14, `TXDELAY 100 ms is ${flags} flags in front (15 expected)`); }

// ACKMODE: the id comes back once it is sent
a0 = nAfsk(); let u0 = r.uart.length;
const I1 = frame('OK0BBS', 'OK1ABC-1', 0x10, [...Buffer.from('HELLO BBS\r')]);
r.bytes(kiss(0x0C, [0x12, 0x34, ...I1]));
await until(r, () => nAfsk() > a0 && r.uart.length > u0, 'the ACKMODE frame');
got = hdlcDecode(r.afsk.slice(a0).join(''));
check(got.length === 1 && hex(got[0]) === hex(I1), 'the ACKMODE frame is sent without its id');
check(unkiss(r.uart.slice(u0)).some(f => f.cmd === 0x0C && hex(f.data) === '1234'), `and the id comes back: ${hex(r.uart.slice(u0))}`);

// a window: four I frames in one write, one key-up; a 0xC0 and 0xDB in the data (escapes)
a0 = nAfsk(); const k0 = r.keyups;
const win = [0, 1, 2, 3].map(i => frame('OK0BBS', 'OK1ABC-1', i << 1, [...Buffer.from(`LINE ${i} `), 0xC0, 0xDB, ...Array(100).fill(65 + i)]));
r.bytes(win.flatMap(f => kiss(0x00, f)));
await until(r, () => hdlcDecode(r.afsk.slice(a0).join('')).length >= 4, 'the window of four');
got = hdlcDecode(r.afsk.slice(a0).join(''));
check(got.length === 4 && got.every((f, i) => hex(f) === hex(win[i])), 'four I frames (with escaped C0 and DB) on the air, in order');
check(r.keyups - k0 === 1, `and in one key-up (${r.keyups - k0})`);
check(!!(await until(r, () => lastText(r, /^RX 0 TX 6 BAD 0$/), 'the counters')), 'TX 6');

// the biggest AX.25 frame: 8 digipeaters and 256 bytes of information
a0 = nAfsk();
const big = [...addr('OK0BBS', false, true), ...addr('OK1ABC-1', false), ...[1, 2, 3, 4, 5, 6, 7, 8].flatMap(i => addr(`DIGI${i}`, i === 8)), 0x03, 0xF0, ...Array.from({ length: 256 }, (_, i) => i & 255)];
r.bytes(kiss(0x00, big));
await until(r, () => hdlcDecode(r.afsk.slice(a0).join('')).length >= 1, 'the biggest frame');
got = hdlcDecode(r.afsk.slice(a0).join(''));
check(got.length === 1 && hex(got[0]) === hex(big), `the largest AX.25 frame (${big.length} bytes) on the air`);

// channel access: a signal on the channel holds the frame back until it is gone
r.raw('RX 1');
await r.idle(10);
a0 = nAfsk();
r.bytes(kiss(0x00, SABM));
await r.idle(60);
check(nAfsk() === a0 && !!lastText(r, /^WAITING {2}QUEUE 1$/), `busy channel: the frame waits (${lastText(r, /QUEUE/)})`);
r.raw('RX 0');
await until(r, () => nAfsk() > a0, 'the frame after the channel clears');
check(hdlcDecode(r.afsk.slice(a0).join('')).length === 1, 'and goes once the channel is free');

// broken frames are not sent: bad address bytes, too short; another port is not ours
a0 = nAfsk();
r.bytes([...kiss(0x00, [1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16]), ...kiss(0x00, [0x9E, 0x96]), ...kiss(0x10, SABM)]);
check(!!(await until(r, () => lastText(r, /^IN \d+ DROP 2 /), 'the drops')), 'a frame with bad addresses and a short one: DROP 2');
await r.idle(30);
check(nAfsk() === a0, 'and nothing of them, nor of port 1, went on the air');

// receive: a UA (15 bytes) and an I frame with 180 bytes of information, put into the FSK modem's FIFO
u0 = r.uart.length;
r.raw('FSK ' + hex(fifoOf2(UA)));
await until(r, () => unkiss(r.uart.slice(u0)).length >= 1, 'the UA from the air');
let fr = unkiss(r.uart.slice(u0));
check(fr.length === 1 && fr[0].cmd === 0 && hex(fr[0].data) === hex(UA), `the UA (15 bytes) heard and handed to the host: ${fr[0] && hex(fr[0].data)}`);
u0 = r.uart.length;
const I2 = frame('OK1ABC-1', 'OK0BBS', 0x12, Array.from({ length: 180 }, (_, i) => i === 7 ? 0xC0 : 32 + (i % 90)));
const fifo = fifoOf2(I2);
check(fifo.length <= 2042, `an I frame with 180 bytes of information fits the 2X window, 2042 bytes (${fifo.length})`);
r.raw('FSK ' + hex(fifo));
await until(r, () => unkiss(r.uart.slice(u0)).length >= 1, 'the I frame from the air');
fr = unkiss(r.uart.slice(u0));
check(fr.length === 1 && hex(fr[0].data) === hex(I2), 'the I frame heard whole, its 0xC0 escaped for the host');
check(!!(await until(r, () => lastText(r, /^RX 2 /), 'RX count')), 'RX 2');
check(!!(await until(r, () => lastText(r, /^SYNC 2\//), 'SYNC count')), `the chip's sync words are counted: ${lastText(r, /^SYNC/)}`);
console.log('      heard line: ' + lastText(r, /^OK0BBS>/));

// known system issue: the debug monitor reads every cable byte too, so a text line "!cmd" inside a frame's data runs
u0 = r.uart.length;
r.bytes(kiss(0x00, frame('OK0BBS', 'OK1ABC-1', 0x14, [...Buffer.from('X\r!ping\r')])));
await r.idle(80);
const said = Buffer.from(r.uart.slice(u0)).toString('latin1');
console.log(`INFO  monitor answered to "!ping" inside a data frame: ${JSON.stringify(said.replace(/[^\x20-\x7e]/g, '.'))}`);

// READY (Reticulum) off by default: nothing but data and ACKMODE came out
check(!unkiss(r.uart).some(f => f.cmd === 0x0F), 'no READY frames unless switched on (3)');

// radio control over SETHARDWARE (6), MeshCore's sub-commands: answer = sub-command | 0x80, 0xF1 + code = error
const le32 = v => [v & 255, v >> 8 & 255, v >> 16 & 255, v >>> 24];
const rd32 = (d, i) => (d[i] | d[i + 1] << 8 | d[i + 2] << 16 | d[i + 3] << 24) >>> 0;
async function hw(sub, args = [], why = `sub-command ${sub.toString(16)}`) {
  const s0 = r.uart.length;
  r.bytes(kiss(0x06, [sub, ...args]));
  await until(r, () => unkiss(r.uart.slice(s0)).some(f => f.cmd === 0x06), why);
  const f = unkiss(r.uart.slice(s0)).find(x => x.cmd === 0x06);
  return f ? f.data : [];
}
let d = await hw(0x0B, [], 'GetRadio');
const f0 = rd32(d, 1);
check(d[0] === 0x8B && d.length === 11 && f0 > 18e6 && [12500, 25000].includes(rd32(d, 5)), `GetRadio: ${f0} Hz, ${rd32(d, 5)} Hz wide (${hex(d)})`);
d = await hw(0x0C, [], 'GetTxPower');
const p0 = d[1];
check(d[0] === 0x8C && [30, 37].includes(p0), `GetTxPower: ${p0} dBm`);
d = await hw(0x09, [...le32(433500000), ...le32(12500)], 'SetRadio');
check(d[0] === 0x8B && rd32(d, 1) === 433500000 && rd32(d, 5) === 12500, `SetRadio 433.500 MHz narrow answers with the radio as it is now: ${hex(d)}`);
check(!!(await until(r, () => lastText(r, /^433\.5\d* N .*HOST$/), 'the new frequency on the screen')), `and the screen shows it: ${lastText(r, /HOST$/)}`);
d = await hw(0x09, [...le32(144800000)], 'SetRadio without bandwidth');
check(d[0] === 0x8B && rd32(d, 1) === 144800000 && rd32(d, 5) === 12500, `SetRadio 144.800 MHz, bandwidth left as it was: ${rd32(d, 1)} ${rd32(d, 5)}`);
d = await hw(0x09, [...le32(144800000), ...le32(25000), 0, 0], 'SetRadio wide with SF and CR');
check(rd32(d, 5) === 25000, 'SetRadio 25 kHz: wide');
d = await hw(0x0A, [30], 'SetTxPower low');
check(d[0] === 0x8C && d[1] === 30, `SetTxPower 30 dBm: LOW (${hex(d)})`);
check(!!(await until(r, () => lastText(r, / W LOW HOST$/), 'LOW on the screen')), 'and LOW on the screen');
d = await hw(0x0A, [40], 'SetTxPower high');
check(d[1] === 37, `SetTxPower 40 dBm: HIGH, 37 nominal (${hex(d)})`);
d = await hw(0x09, [...le32(700000000), ...le32(12500)], 'a frequency outside the bands');
check(hex(d) === 'f102', `700 MHz refused: InvalidParam (${hex(d)})`);
d = await hw(0x09, [1, 2], 'a short SetRadio');
check(hex(d) === 'f101', `a short SetRadio: InvalidLength (${hex(d)})`);
d = await hw(0x55, [], 'an unknown sub-command');
check(hex(d) === 'f105', `an unknown sub-command: UnknownCmd (${hex(d)})`);
d = await hw(0x17, [], 'Ping');
check(hex(d) === '97', 'Ping: Pong');
d = await hw(0x11, [], 'GetVersion');
check(hex(d) === '910100', `GetVersion: ${hex(d)}`);
d = await hw(0x12, [], 'GetStats');
check(d[0] === 0x92 && rd32(d, 1) === 2 && rd32(d, 5) >= 9, `GetStats: RX ${rd32(d, 1)} TX ${rd32(d, 5)} FCS errors ${rd32(d, 9)}`);
d = await hw(0x16, [], 'GetDeviceName');
check(d[0] === 0x96 && Buffer.from(d.slice(1)).toString() === 'UV-5R MINI KISS TNC', `GetDeviceName: ${Buffer.from(d.slice(1)).toString()}`);
d = await hw(0x0E, [], 'IsChannelBusy');
check(hex(d) === '8e00', `IsChannelBusy: ${hex(d)}`);
d = await hw(0x0D, [], 'GetCurrentRssi');
check(d[0] === 0x8D && d.length === 2, `GetCurrentRssi: ${(d[1] << 24) >> 24} dBm`);
d = await hw(0x13, [], 'GetBattery');
check(d[0] === 0x93 && d.length === 3, `GetBattery: ${d[1] | d[2] << 8} mV`);
d = await hw(0x40, [], 'GetRawRx');
check(d[0] === 0xC0 && d[1] > 0 && d.length === 10 + 2 * d[1] && d.slice(2, 10).some(x => x > 0), `GetRawRx: ${d[1]} FIFO words of the last packet, flags per receiver ${d.slice(2, 10).join(' ')}`);
check(!!lastText(r, /^SYNC \d+\/\d+ W \d+ FL [1-9]/), `the screen: ${lastText(r, /^SYNC/)}`);
d = await hw(0x1B, [], 'GetCapabilities');
check(hex(d) === '9b00000000', `GetCapabilities: ${hex(d)}`);
// still a modem on the new frequency: it sends and hears
a0 = nAfsk();
r.bytes(kiss(0x00, SABM));
await until(r, () => nAfsk() > a0, 'a frame after retuning');
check(hex(hdlcDecode(r.afsk.slice(a0).join(''))[0] || []) === hex(SABM), 'after retuning a frame still goes on the air');
u0 = r.uart.length;
r.raw('FSK ' + hex(fifoOf2(UA)));
await until(r, () => unkiss(r.uart.slice(u0)).some(f => f.cmd === 0), 'a frame heard after retuning');
check(unkiss(r.uart.slice(u0)).some(f => f.cmd === 0 && hex(f.data) === hex(UA)), 'and frames are still heard');

// 9: the raw view of the last packet's FIFO words, for a photo
{
  const K9 = 19, t9 = r.texts.length;
  r.press(K9); await r.idle(75);
  const v = r.texts.slice(t9);
  check(v.some(t => /^P1\/5 W \d+ 1K2 2X G3/.test(t)) && v.some(t => /^[0-9A-F]{4} [0-9A-F]{4} [0-9A-F]{4} [0-9A-F]{4}$/.test(t)), `9 shows the raw words: ${v.slice(0, 6).join(' | ')}`);
  r.press(7); await r.idle(75);
  check(r.texts.slice(t9).some(t => /^P2\/5/.test(t)), 'DOWN: the next page');
  r.press(8); await r.idle(75);
  check(!!(await until(r, () => r.texts.slice(t9).some(t => /^MENU FREQ/.test(t)), 'back from the raw view')), 'EXIT: back');
}

// * cycles the receive profile (2X, A, B, ALT), 2 the FSK RX gain (0-3); back to 2X G3 after
{
  const t = r.texts.length, pr = async k => { r.press(k); await r.idle(75); };
  await pr(12);
  check(!!(await until(r, () => r.texts.slice(t).some(x => /^1K2 A G3 /.test(x)), 'profile A')), '* : 1K2 A');
  await pr(10);
  check(!!(await until(r, () => r.texts.slice(t).some(x => /^1K2 A G0 /.test(x)), 'gain 0')), '2 : gain 0');
  await pr(12);
  check(!!(await until(r, () => r.texts.slice(t).some(x => /^1K2 B G0 /.test(x)), 'B')), '* : 1K2 B');
  await pr(12);
  check(!!(await until(r, () => r.texts.slice(t).some(x => /^1K2 ALT G0 /.test(x)), 'ALT')), '* : 1K2 ALT');
  await pr(12); await pr(10); await pr(10); await pr(10);
  check(!!(await until(r, () => lastText(r, /^1K2 /)?.startsWith('1K2 2X G3 '), 'back to 2X G3')), `and back: ${lastText(r, /^1K2 /)}`);
}

// 6: the receive test table; 4 starts AUTO (shown on the main screen too), 4 again stops it
{
  const t = r.texts.length, pr = async k => { r.press(k); await r.idle(75); };
  await pr(15);
  check(!!(await until(r, () => r.texts.slice(t).some(x => /^X3< +\d+ +\d+ +\d+ +\d+/.test(x)), 'table')), `6 shows the table: ${r.texts.slice(t).filter(x => /^(P1|    PKT|X[0-3])/.test(x)).slice(0, 6).join(' | ')}`);
  await pr(13);
  check(!!(await until(r, () => r.texts.slice(t).some(x => /^P1\/3 AUTO X3 \d+S/.test(x)), 'auto')), '4: AUTO with the seconds left');
  await pr(7);
  check(!!(await until(r, () => r.texts.slice(t).some(x => /^B3 /.test(x)), 'page 2')), 'DOWN: page 2 (B)');
  await pr(8);
  check(!!(await until(r, () => lastText(r, /^AUTO 1K2 2X G3 /), 'main AUTO')), 'EXIT: the main screen says AUTO');
  await pr(13);
  check(!!(await until(r, () => lastText(r, /^1K2 2X G3 /), 'auto off')), '4 again: AUTO off');
}

// the frequency list (MENU): a preset, an own frequency typed in, the bandwidth; kept for the next time
const K = { MENU: 5, UP: 6, DOWN: 7, EXIT: 8, STAR: 12, HASH: 20, EQ: 0, 0: 16, 1: 9, 2: 10, 3: 11, 4: 13, 5: 14, 6: 15, 7: 17, 8: 18, 9: 19 };
async function keys(...ks) { for (const k of ks) { r.press(K[k]); await r.idle(75); } }   // a key is held 60 polls
await keys('MENU');
check(!!(await until(r, () => lastText(r, /APRS EU$/), 'the list')), `MENU opens the list: ${r.texts.slice(-10).join(' | ')}`);
await keys('DOWN', 'MENU');
d = await hw(0x0B, [], 'GetRadio after the preset');
check(rd32(d, 1) === 144800000, `the preset 144.800 APRS EU is tuned (${rd32(d, 1)})`);
check(!!(await until(r, () => lastText(r, /^144\.800 [NW] (HIGH|LOW)$/), 'the preset on the screen')), `the main screen shows it, without HOST: ${lastText(r, /^144\.8/)}`);
await keys('MENU');
await keys('DOWN', 'DOWN', 'DOWN', '4', '3', '3', '6', '2', '5');
d = await hw(0x0B, [], 'GetRadio after OWN1');
check(rd32(d, 1) === 433625000, `OWN 1 typed as 433625 is tuned: ${rd32(d, 1)}`);
await keys('MENU', 'STAR');
d = await hw(0x0B, [], 'GetRadio after * in the list');
check(rd32(d, 5) === 12500, `* in the list: 12.5 kHz (${rd32(d, 5)})`);
check(!!lastText(r, /^\*BW:12\.5 =PW:RADIO$/), `the list says so: ${lastText(r, /BW:/)}`);
await keys('EQ');
check(!!(await until(r, () => /=PW:HIGH$/.test(lastText(r, /BW:/) || ''), '= power')), `= in the list: power ${lastText(r, /BW:/)}`);
await keys('EQ', 'EQ');
check(!!(await until(r, () => /=PW:RADIO$/.test(lastText(r, /BW:/) || ''), '= power back')), 'and back to RADIO');
await keys('UP', '7', 'EXIT');
check(!!(await until(r, () => lastText(r, /^MENU FREQ/), 'back from the list')), 'EXIT leaves the list (a preset ignores digits)');
d = await hw(0x0B, [], 'GetRadio after leaving the list');
check(rd32(d, 1) === 433625000, 'and the frequency stays');

// EXIT gives the cable back
r.press(8);
await r.idle(20);
r.app = false;
const st = await r.state();
check(st.includes('screen MAIN'), 'EXIT leaves, and the monitor answers on the cable again');
console.log('      state after EXIT: ' + st);
console.log('      main screen: ' + r.texts.slice(-6).join(' | '));
{ const mhz = (f0 / 1e6).toFixed(3), now = (st.match(/freq (\S+)/) || [])[1]; check(now === mhz, `the VFO is back on ${mhz} MHz after EXIT (${now})`); }

// opened again: the list's choice comes back on its own (on a radio: the emulator's image has no sectors for app data,
// so its store refuses and this is only shown)
const t0 = r.texts.length;
await r.key('EQ');
r.app = true;
await until(r, () => r.texts.slice(t0).some(t => /^CABLE OPEN/.test(t)), 'the app opens again');
await r.idle(20);
d = await hw(0x0B, [], 'GetRadio after opening again');
console.log(`INFO  opened again on ${rd32(d, 1)} Hz, ${rd32(d, 5)} Hz wide (433625000 12500 where the store keeps it)`);
await keys('MENU', 'MENU');
d = await hw(0x0B, [], 'GetRadio on the saved choice');
check(rd32(d, 1) === f0 || rd32(d, 1) === 433625000, `MENU MENU: the choice the store has (${rd32(d, 1)})`);
r.press(8);
await r.idle(20);
r.app = false;
{ const s2 = await r.state(), now = (s2.match(/freq (\S+)/) || [])[1]; check(s2.includes('screen MAIN') && now === (f0 / 1e6).toFixed(3), `EXIT: back on ${now}`); }
r.end();
console.log(bad ? `FAIL: ${bad}` : 'kiss_emu: all passed');
process.exit(bad ? 1 : 0);
