/* Open-UV5R-Mini: KISS TNC, a general packet radio TNC (1200 bit/s AFSK, AX.25) for any KISS host.
 *
 * A host (Linux kissattach / ax25 tools, LinBPQ, Pat/Winlink, Direwolf-style clients, Xastir, YAAC, APRSdroid,
 * Paracon, QtTermTCP, Reticulum, ...) speaks KISS to the radio over the programming cable (115200 8N1) or over
 * Bluetooth LE (the system's serial service, Nordic UART). The host does all of AX.25 (connected mode to BBSs,
 * file transfer, APRS, digipeating, NET/ROM ...); the radio is the modem and the channel access:
 *
 *   host --KISS--> parser (per link) --> checks --> TX queue (16 frames, 16 KB scratch RAM)
 *        --> p-persistence CSMA (DCD = RADIO_Carrier) --> RADIO_StartTx --> one key-up, every queued frame
 *            (afsk_send: flags, bit stuffing, NRZI, Bell 202 1200/2200 Hz on the BK4819's tone generator)
 *   air --> BK4819 FSK modem (FSKRX_Start arms it) --> this app reads the FIFO itself --> 4 HDLC receivers
 *        --> FCS check --> KISS --> every link that is up
 *
 * Why the receiver is the app's own and not FSKRX_Poll: the system's AX.25 receiver (radio/ax25.c) drops frames
 * under AX25_MIN_FRAME = 18 bytes with the FCS. Every AX.25 supervisory and unnumbered frame without digipeaters
 * (SABM, UA, DISC, DM, RR, RNR, REJ) is 15 bytes + FCS = 17, so a connection to a BBS could never be made. Here the
 * minimum is 15 + 2 and the maximum 330 + 2 (10 addresses, control, PID, 256 bytes of information).
 *
 * KISS: data (0), TXDELAY (1), P (2), SLOTTIME (3), TXTAIL (4), FULLDUPLEX (5), RETURN (0xFF, ignored), and
 * ACKMODE (0x0C, as BPQ uses it: two id bytes, then the frame; the TNC answers with the id once the frame is on the
 * air). Port 0 only. Reticulum's READY (0x0F) can be switched on with key 3.
 *
 * Radio control over SETHARDWARE (6): KISS leaves command 6 to each TNC, and there is no common standard for tuning a
 * radio through it. The sub-commands here are MeshCore's KISS modem protocol (docs/kiss_modem_protocol.md in
 * meshcore-dev/MeshCore), so a host written for it works: the first byte is the sub-command, numbers are little
 * endian, an answer is the sub-command | 0x80, 0xF1 + a code is an error. Frequency and bandwidth (SetRadio 0x09,
 * GetRadio 0x0B), TX power (SetTxPower 0x0A, GetTxPower 0x0C), RSSI, channel busy, version, counters, battery, name,
 * ping and capabilities. RNode's own frequency commands are KISS 1, 2 and 3: TXDELAY, P and SLOTTIME for every other
 * TNC, so they cannot be used here. What the host tunes lasts while the app is open: the VFO is put back on EXIT
 * and nothing is saved meanwhile (APP_HoldSaves), as the APRS app does.
 *
 * Frequency list (MENU): the radio as set, a few packet frequencies, and three of the user's own typed on the keypad;
 * * and # there set bandwidth and power. The choice is kept and applied each time the app opens; on EXIT the side's
 * VFO comes back as it was, as with the host's tuning.
 *
 * Keys: MENU frequency list, * RX modem 1K2 (Bell 202 1200/2200, the default) <-> 1K2 ALT (1200/2400), both 1200 bit/s, 1 AX.25 check on/off, 3 READY flow control on/off, 5 Bluetooth pairing,
 * 0 counters to 0, EXIT back. The three settings are kept (one flash write per key press, never per frame).
 */
#include <stddef.h>
#include "app/userapp.h"
#include "app/scratch.h"
#include "radio/ax25.h"
#include "radio/fskrx.h"
#include "driver/bk4819.h"
#include "store/calib.h"                 /* POWER_HIGH, POWER_LOW */
#define APP_BT 1                         /* under BLUETOOTH: the system lends the app the Bluetooth link */
#include "app/btpair.h"
#include "bt/bt.h"
#include "app/monitor.h"

#define APP_VERSION "1.0"
#define APP_SYSTEM  "1.0.22"
#define APP_WARN    "Experimental, not tried on a radio yet. Receive is the BK4819's own FSK modem, not checked against Bell 202 on air."

/* ------------------------------------------------------------------ sizes */
#define FRAME_MAX   330u                 /* AX.25: 10 addresses (70), control, PID, 256 information + spare */
#define FRAME_MIN   15u                  /* two addresses and a control byte: SABM, UA, RR ... */
#define AIR_MAX     (FRAME_MAX + 2u)     /* with the FCS */
#define QN          16u                  /* frames waiting for the air */
#define BURST_MAX   8u                   /* frames in one key-up at most */
#define BURST_MS    8000u                /* and air time in one key-up at most */
#define BT_RING     2048u                /* Bluetooth bytes between the stack's callback and the tick */
#define READ_MAX    64u
#define DRAIN_MAX   16u                  /* cable reads per tick */
#define RX_FULL_WORDS 4u                 /* FSKRX's "almost full" interrupt: 4 FIFO words */
#define RX_LEN      250u                 /* FSKRX_LEN: bytes after a sync word, then it is armed again */
#define RX_TAIL_MS  400u
#define RX_FLIP_MS  1500u
#define QUIET_MS    40u                  /* the cable quiet this long before a key-up (the host's burst is in) */
#define BT_QUIET_MS 20u
#define DEDUP_MS    300u                 /* the same frame from two of the receivers */
#define NRX         8u                   /* receivers: 2 byte orders x 2 bit orders x (NRZI line levels, or bits as they are) */
#define RAW_WORDS   128u                 /* FIFO words kept of a packet for a dump: 256 bytes, the chip's whole window */

#define LINK_CABLE  0u
#define LINK_BT     1u

#define KISS_FEND   0xC0u
#define KISS_FESC   0xDBu
#define KISS_TFEND  0xDCu
#define KISS_TFESC  0xDDu
#define KISS_DATA   0x00u
#define KISS_TXDELAY 0x01u
#define KISS_P      0x02u
#define KISS_SLOT   0x03u
#define KISS_TXTAIL 0x04u
#define KISS_FULLDUP 0x05u
#define KISS_SETHW  0x06u
#define KISS_ACKMODE 0x0Cu
#define KISS_READY  0x0Fu

#define CONF_KEY    0x4B544E32u          /* "KTN2": every setting in one record (the store keeps one an app) */
#define OLD_KEY     0x4B544E43u          /* "KTNC": 0.1-0.3, the modem settings alone */
#define SAVE_TRY_MS 1000u                /* the store takes one save in 5 s: a change waits, tried again each second */

/* SETHARDWARE sub-commands, MeshCore's numbers; the answer is the command | 0x80 */
#define HW_SET_RADIO    0x09u            /* freq Hz (4) [, bandwidth Hz (4) [, SF, CR: ignored]] -> Radio */
#define HW_SET_TX_POWER 0x0Au            /* dBm (1) -> TxPower */
#define HW_GET_RADIO    0x0Bu            /* -> freq Hz (4), bandwidth Hz (4), SF 0, CR 0 */
#define HW_GET_TX_POWER 0x0Cu            /* -> dBm (1), nominal: 37 high, 30 low */
#define HW_GET_RSSI     0x0Du            /* -> dBm (1, signed) */
#define HW_IS_BUSY      0x0Eu            /* -> 1 busy, 0 free */
#define HW_GET_VERSION  0x11u            /* -> version (1), 0 */
#define HW_GET_STATS    0x12u            /* -> received (4), sent (4), FCS errors (4) */
#define HW_GET_BATTERY  0x13u            /* -> mV (2) */
#define HW_GET_NAME     0x16u            /* -> text */
#define HW_PING         0x17u            /* -> nothing */
#define HW_GET_CAPS     0x1Bu            /* -> feature bits (4): none of MeshCore's */
#define HW_GET_RAW_RX   0x40u            /* ours: -> words (1), flags per receiver (8), then the FIFO words, little endian */
#define HW_ERROR        0xF1u            /* + code */
#define HW_ERR_LENGTH   0x01u
#define HW_ERR_PARAM    0x02u
#define HW_ERR_UNKNOWN  0x05u
#define HW_VERSION      1u
#define DBM_HIGH        37               /* about 5 W: the radio has two levels, not dBm */
#define DBM_LOW         30               /* about 1 W */
#define DBM_SPLIT       34               /* a request this high or above is HIGH */
#define BW_NARROW_MAX   18750u           /* Hz: up to here NARROW (12.5 kHz), above WIDE (25 kHz) */
#define BW_MAX          50000u

/* the frequency list */
#define NPRE        3u
#define NOWN        3u
#define NSEL        (1u + NPRE + NOWN)   /* RADIO, the presets, the user's own */
#define AS_RADIO    0xFFu
static const uint32_t PRE_F[NPRE] = { 14480000u, 14439000u, 14582500u };   /* 10 Hz */
static const char *const PRE_N[NPRE] = { " APRS EU", " APRS US", " ISS" };
typedef struct {                         /* what is kept */
	uint8_t  sel, narrow, power;         /* the list's choice; narrow, power: 0/1, or AS_RADIO */
	uint8_t  rxmode, check, ready, pad[2];
	uint32_t own[NOWN];                  /* 10 Hz; 0 = empty */
} Conf_t;

/* ------------------------------------------------------------------ the scratch RAM */
typedef struct {
	uint16_t len;                        /* with the FCS; 0: free */
	uint8_t  link, ack;                  /* where it came from; ACKMODE */
	uint8_t  id[2];
	uint8_t  d[AIR_MAX];
} Slot_t;

typedef struct {
	uint8_t  buf[FRAME_MAX + 3u];        /* the frame being read (ACKMODE: 2 id bytes first) */
	uint16_t pos;
	uint8_t  cmd;
	bool     in, got_cmd, esc, over;
} Kiss_t;

typedef struct {                         /* one HDLC receiver: one of the four byte and bit orders */
	uint8_t  buf[AIR_MAX];
	uint16_t n;
	uint8_t  sr, byte, bits, ones;
	bool     last, in;
	uint16_t flags;                      /* flags seen in this packet (diagnostics) */
} Hdlc_t;

typedef struct {
	volatile uint16_t bt_w, bt_r;        /* the callback writes bt_w, the tick bt_r */
	volatile uint8_t  bt_lost;           /* bytes were dropped: the callback takes none until the ring is read empty */
	uint8_t  bt_ring[BT_RING];
	Kiss_t   kiss[2];
	Slot_t   q[QN];
	Hdlc_t   rx[NRX];
	uint16_t raw[RAW_WORDS];             /* this packet's FIFO words, as read */
	uint16_t raw_last[RAW_WORDS];        /* the last whole packet's, for SETHARDWARE 0x40 */
	uint8_t  rx_out[AIR_MAX];
	uint8_t  esc[2u * AIR_MAX + 8u];
} Work_t;

/* ------------------------------------------------------------------ the app's own RAM (kept small) */
static Work_t  *W;
static const SerialFeature_t *s_ser;
static bool     s_open, s_claimed, s_bt, s_redraw, s_keyed;
static uint8_t  s_head, s_count;         /* the queue: oldest slot, how many */
static uint8_t  s_rxmode, s_check, s_ready;
/* receive profiles: 2X the chip samples at 2400 and the app finds the bits (as @jpontius's TNC BLE 0.6), A and B its
 * 1200 bit clock with the 1200/1800 or 1200/2400 demodulator, ALT 1200/2400 with a 32-bit sync */
#define P_2X  0u
#define P_A   1u
#define P_B   2u
#define P_ALT 3u
#define NPROF 4u
#define X2_CLOCK 24778u                  /* REG_72: a 2400 Hz bit clock, two samples a line bit */
#define X2_SYNC  0xFFFCu                 /* two flags at two samples a bit */
#define X2_WIN_MS 5000u                  /* a ~2 kB window older than this restarts in a quiet moment */
static uint8_t  s_prof, s_gain = 3u;     /* receive profile, FSK RX gain 0-3 */
static uint8_t  s_ph;                    /* 2X: which of the two sample streams the next sample is */
static uint32_t s_flagms, s_quietms, s_winms;   /* 2X: the last flag pair, the last carrier, the window's start */
static uint16_t s_csync;                  /* sync words found while a carrier was there */
static const char *const PROF[NPROF] = { "1K2 2X", "1K2 A", "1K2 B", "1K2 ALT" };
/* 4: AUTO tries the 16 profile x gain pairs in turn, AUTO_MS each; 6 shows what each got (packets with a carrier) */
#define NCOMBO   16u
#define AUTO_MS  60000u
typedef struct { uint16_t n, flsum, flmax, rx; } Combo_t;
static Combo_t  s_cst[NCOMBO];
static bool     s_auto, s_lastc;
static uint32_t s_auto_t;
static uint8_t  s_statview;              /* 6: the table, page 1..2; 0 = off */
static uint16_t s_txdelay, s_slot;  /* ms */
static uint8_t  s_persist;
static bool     s_fulldup;
static uint32_t s_next, s_cable_ms, s_bt_ms, s_draw_ms;
static const char *s_why;
static uint32_t s_rx, s_tx, s_in, s_drop, s_bad, s_den;
static uint16_t s_dedup_crc, s_dedup_len;
static uint32_t s_dedup_ms;
/* receive state */
static bool     s_rx_on, s_inv, s_in_packet;
static uint16_t s_syncs;                 /* sync words the chip's modem found: how far receive gets */
static uint16_t s_wl, s_fl, s_rawn;      /* the last packet: FIFO words read, most flags one receiver saw, words kept */
static uint8_t  s_flk[NRX];
static uint8_t  s_rawview;               /* 9: the last packet's FIFO words on the screen, page 1..; 0 = off */
#define RAW_ROWS    7u
#define RAW_PER_ROW 4u
#define RAW_PAGES   ((RAW_WORDS + RAW_ROWS * RAW_PER_ROW - 1u) / (RAW_ROWS * RAW_PER_ROW))
static uint16_t s_chip, s_r73_was;       /* REG_00: 0x4819 or 0x4829; REG_73 before this app set it */
static bool     s_r73_set;
static uint16_t s_words;
static uint32_t s_rx_t;
static char     s_heard[22];
static char     s_pair[22];
/* the host tuned the radio: the VFO as it was, back on EXIT */
static bool     s_tuned, s_host;
static Vfo_t    s_vfo_was;
static Conf_t   s_fc;
static bool     s_dirty;                 /* a change not in the store yet */
static uint32_t s_save_ms;
static bool     s_list, s_clear;         /* the frequency list is on the screen; draw it all */
static uint8_t  s_cur, s_typed;          /* the list's cursor; digits typed */
static uint32_t s_khz;                   /* what was typed, in kHz */

static void rx_arm(void);

/* ------------------------------------------------------------------ helpers */
static uint16_t fcs(const uint8_t *p, unsigned n)   /* CRC-16/X.25, as AX.25 sends it, low byte first */
{
	uint16_t c = 0xFFFFu;

	while (n--) {
		c ^= *p++;
		for (int k = 0; k < 8; k++)
			c = (c & 1u) ? (uint16_t)(c >> 1 ^ 0x8408u) : (uint16_t)(c >> 1);
	}
	return (uint16_t)~c;
}

static const StorageFeature_t *store(void)
{
	const StorageFeature_t *st = (const StorageFeature_t *)SYS_Feature(SYS_FEATURE_STORE, APPDATA_FEATURE_REV);
	return st && st->size >= sizeof *st ? st : 0;
}

static void conf_save(void)
{
	s_dirty = true;                      /* tick() writes it once the store takes it */
	s_save_ms = gAppsUptimeMs - SAVE_TRY_MS;
}

static void conf_flush(void)
{
	const StorageFeature_t *st = store();

	s_save_ms = gAppsUptimeMs;
	if (!s_dirty)
		return;
	s_fc.rxmode = s_prof == P_ALT ? 1u : s_prof == P_B ? 2u : s_prof == P_A ? 3u : 0u;   /* 0 was A before 1.0 */
	s_fc.pad[0] = (uint8_t)(s_gain ^ 3u);
	s_fc.check = s_check;
	s_fc.ready = s_ready;
	if (!st || st->save(CONF_KEY, &s_fc, sizeof s_fc) == sizeof s_fc)
		s_dirty = false;
}

/* An AX.25 frame as AX.25 says: 2 to 10 addresses (the last with bit 0 set), letters, digits and spaces in the call
 * signs, then at least a control byte. Bytes lost on the way make most broken frames fail here; the FCS this TNC adds
 * would otherwise make them look good on the air. */
static bool ax25_ok(const uint8_t *f, unsigned n)
{
	unsigned a = 0;

	for (;;) {
		if ((a + 1u) * 7u > n || a >= 10u)
			return false;
		for (unsigned i = 0; i < 6u; i++) {
			uint8_t c = f[a * 7u + i];
			if (c & 1u)
				return false;
			c >>= 1;
			if (!(c == ' ' || (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z')))
				return false;
		}
		if (f[a * 7u + 6u] & 1u)
			break;
		a++;
	}
	return a >= 1u && (a + 1u) * 7u < n;  /* two addresses at least, and a control byte */
}

/* ------------------------------------------------------------------ to the host */
static void link_write(uint8_t link, const uint8_t *b, unsigned n)
{
	if (link == LINK_CABLE) {
		if (s_claimed && s_ser)
			s_ser->write(b, (uint16_t)n);
	} else if (s_bt && BT_IsConnected())
		BT_Send(b, (uint16_t)n);
}

static void kiss_out(uint8_t link, uint8_t cmd, const uint8_t *d, unsigned n)
{
	uint8_t *e = W->esc;
	unsigned k = 0;

	e[k++] = KISS_FEND;
	e[k++] = cmd;
	for (unsigned i = 0; i < n; i++) {
		if (d[i] == KISS_FEND)
			e[k++] = KISS_FESC, e[k++] = KISS_TFEND;
		else if (d[i] == KISS_FESC)
			e[k++] = KISS_FESC, e[k++] = KISS_TFESC;
		else
			e[k++] = d[i];
	}
	e[k++] = KISS_FEND;
	link_write(link, e, k);
}

static void ready(uint8_t link)
{
	static const uint8_t r[4] = { KISS_FEND, KISS_READY, 0x01u, KISS_FEND };
	if (s_ready)
		link_write(link, r, sizeof r);
}

/* ------------------------------------------------------------------ radio control (SETHARDWARE) */
static void put32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8), p[2] = (uint8_t)(v >> 16), p[3] = (uint8_t)(v >> 24);
}

static uint32_t get32(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void hw_reply(uint8_t link, uint8_t code, const uint8_t *d, unsigned n)
{
	uint8_t r[24];

	if (n > sizeof r - 1u)
		n = sizeof r - 1u;
	r[0] = code;
	for (unsigned i = 0; i < n; i++)
		r[1u + i] = d[i];
	kiss_out(link, KISS_SETHW, r, n + 1u);
}

static void hw_error(uint8_t link, uint8_t e)
{
	hw_reply(link, HW_ERROR, &e, 1u);
}

static const Vfo_t *vfo(void)
{
	const Vfo_t *v = APP_Vfo();
	return v ? v : &gVfo;
}

static void hw_radio(uint8_t link)
{
	const Vfo_t *v = vfo();
	uint8_t d[10];

	put32(d, v->freq * 10u);
	put32(d + 4, v->narrow ? 12500u : 25000u);
	d[8] = d[9] = 0;                     /* LoRa's SF and CR: none here */
	hw_reply(link, (uint8_t)(HW_GET_RADIO | 0x80u), d, sizeof d);
}

static void hw_power(uint8_t link)
{
	uint8_t d = (uint8_t)(vfo()->power == POWER_LOW ? DBM_LOW : DBM_HIGH);
	hw_reply(link, (uint8_t)(HW_GET_TX_POWER | 0x80u), &d, 1u);
}

/* the first change: the side the user had selected, kept to be put back */
static void radio_take(void)
{
	if (s_tuned)
		return;
	APP_OwnSide();
	s_vfo_was = gVfo;
	APP_HoldSaves(true);
	s_tuned = true;
}

/* the side as the user had it again */
static void radio_restore(void)
{
	if (!s_tuned)
		return;
	gVfo = s_vfo_was;
	RADIO_Apply();
	APP_HoldSaves(false);
	s_tuned = false;
}

static void simplex(uint32_t f10)
{
	gVfo.freq = f10;
	gVfo.tx_freq = 0;                    /* simplex, as packet is */
	gVfo.rx_only = false;
	gVfo.rx_tone = gVfo.tx_tone = 0;
	gVfo.mod = MOD_FM;
	gVfo.wfm = false;
	gVfo.ptt_id = 0;
}

static void radio_apply(void)
{
	RADIO_Apply();
	if (s_open && !s_keyed)
		rx_arm();                        /* RADIO_Apply sets the chip up for voice */
	s_redraw = true;
}

static void hw_cmd(uint8_t link, const uint8_t *f, unsigned n, bool over)
{
	uint8_t d[12];

	if (over || n < 1u) {
		hw_error(link, HW_ERR_LENGTH);
		return;
	}
	switch (f[0]) {
	case HW_SET_RADIO: {
		uint32_t f10, bw = 0;
		if (n < 5u) {
			hw_error(link, HW_ERR_LENGTH);
			return;
		}
		f10 = (get32(f + 1) + 5u) / 10u;    /* Hz to the radio's 10 Hz */
		if (n >= 9u)
			bw = get32(f + 5);           /* 0: as it is */
		if (!FREQ_OK(f10) || bw > BW_MAX) {
			hw_error(link, HW_ERR_PARAM);
			return;
		}
		radio_take();
		s_host = true;
		simplex(f10);
		if (bw)
			gVfo.narrow = bw <= BW_NARROW_MAX;
		radio_apply();
		hw_radio(link);
		return;
	}
	case HW_SET_TX_POWER:
		if (n < 2u) {
			hw_error(link, HW_ERR_LENGTH);
			return;
		}
		radio_take();
		s_host = true;
		gVfo.power = (int8_t)f[1] >= DBM_SPLIT ? POWER_HIGH : POWER_LOW;
		radio_apply();
		hw_power(link);
		return;
	case HW_GET_RADIO:
		hw_radio(link);
		return;
	case HW_GET_TX_POWER:
		hw_power(link);
		return;
	case HW_GET_RSSI: {
		int dbm = (int)RADIO_Rssi() / 2 - 160;
		d[0] = (uint8_t)(int8_t)(dbm < -128 ? -128 : dbm > 127 ? 127 : dbm);
		hw_reply(link, (uint8_t)(HW_GET_RSSI | 0x80u), d, 1u);
		return;
	}
	case HW_IS_BUSY:
		d[0] = RADIO_Carrier() || s_in_packet ? 1u : 0u;
		hw_reply(link, (uint8_t)(HW_IS_BUSY | 0x80u), d, 1u);
		return;
	case HW_GET_VERSION:
		d[0] = HW_VERSION;
		d[1] = 0;
		hw_reply(link, (uint8_t)(HW_GET_VERSION | 0x80u), d, 2u);
		return;
	case HW_GET_STATS:
		put32(d, s_rx);
		put32(d + 4, s_tx);
		put32(d + 8, s_bad);
		hw_reply(link, (uint8_t)(HW_GET_STATS | 0x80u), d, 12u);
		return;
	case HW_GET_BATTERY: {
		uint16_t mv = BATTERY_Millivolts();
		d[0] = (uint8_t)mv;
		d[1] = (uint8_t)(mv >> 8);
		hw_reply(link, (uint8_t)(HW_GET_BATTERY | 0x80u), d, 2u);
		return;
	}
	case HW_GET_NAME: {
		static const char name[] = "UV-5R MINI KISS TNC";
		hw_reply(link, (uint8_t)(HW_GET_NAME | 0x80u), (const uint8_t *)name, sizeof name - 1u);
		return;
	}
	case HW_PING:
		hw_reply(link, (uint8_t)(HW_PING | 0x80u), 0, 0);
		return;
	case HW_GET_RAW_RX: {                /* the last packet's FIFO words: what the chip gave, to find out how to read it */
		uint8_t *o = W->rx_out;          /* not in use between packets: rx_frame copies into it */
		unsigned k = 0;
		o[k++] = (uint8_t)(HW_GET_RAW_RX | 0x80u);
		o[k++] = (uint8_t)s_rawn;
		for (unsigned i = 0; i < NRX; i++)
			o[k++] = s_flk[i];
		for (unsigned i = 0; i < s_rawn && k + 2u <= AIR_MAX; i++) {
			o[k++] = (uint8_t)W->raw_last[i];
			o[k++] = (uint8_t)(W->raw_last[i] >> 8);
		}
		kiss_out(link, KISS_SETHW, o, k);
		return;
	}
	case HW_GET_CAPS:
		put32(d, 0);
		hw_reply(link, (uint8_t)(HW_GET_CAPS | 0x80u), d, 4u);
		return;
	default:
		hw_error(link, HW_ERR_UNKNOWN);
		return;
	}
}

/* ------------------------------------------------------------------ the frequency list */
static uint32_t sel_freq(unsigned i)     /* 0: the radio as set (also an empty own one) */
{
	if (i >= 1u && i <= NPRE)
		return PRE_F[i - 1u];
	if (i > NPRE && i < NSEL)
		return s_fc.own[i - 1u - NPRE];
	return 0;
}

static void conf_load(void)
{
	const StorageFeature_t *st = store();

	if (!st || st->load(CONF_KEY, &s_fc, sizeof s_fc) != sizeof s_fc || s_fc.sel >= NSEL) {
		uint8_t c[3] = { 0, 1, 0 };
		for (unsigned i = 0; i < sizeof s_fc; i++)
			((uint8_t *)&s_fc)[i] = 0;
		if (st)
			st->load(OLD_KEY, c, sizeof c);   /* an older version's */
		s_fc.narrow = s_fc.power = AS_RADIO;
		s_fc.rxmode = c[0];
		s_fc.check = c[1];
		s_fc.ready = c[2];
	}
	s_prof = s_fc.rxmode == 1u ? P_ALT : s_fc.rxmode == 2u ? P_B : s_fc.rxmode == 3u ? P_A : P_2X;
	s_rxmode = s_prof == P_ALT;
	s_gain = (uint8_t)((s_fc.pad[0] ^ 3u) & 3u);
	s_check = s_fc.check ? 1u : 0u;
	s_ready = s_fc.ready ? 1u : 0u;
	for (unsigned i = 0; i < NOWN; i++)
		if (!FREQ_OK(s_fc.own[i]))
			s_fc.own[i] = 0;
	if (s_fc.narrow != AS_RADIO)
		s_fc.narrow &= 1u;
	if (s_fc.power != AS_RADIO)
		s_fc.power &= 1u;
}

/* the list's choice on the radio: from the side as the user had it each time */
static void freq_apply(void)
{
	uint32_t f = sel_freq(s_fc.sel);

	radio_restore();
	s_host = false;
	if (f || s_fc.narrow != AS_RADIO || s_fc.power != AS_RADIO) {
		radio_take();
		if (f)
			simplex(f);
		if (s_fc.narrow != AS_RADIO)
			gVfo.narrow = s_fc.narrow != 0u;
		if (s_fc.power != AS_RADIO)
			gVfo.power = s_fc.power;
	}
	radio_apply();
	s_why = RADIO_TxRefusal();           /* say at once if it may not transmit there (TX LOCK, no calibration ...) */
}

static void list_key(KEY_Code_t k)
{
	bool own = s_cur > NPRE;

	switch (k) {
	case KEY_UP:
		s_cur = (uint8_t)((s_cur + NSEL - 1u) % NSEL);
		s_typed = 0;
		break;
	case KEY_DOWN:
		s_cur = (uint8_t)((s_cur + 1u) % NSEL);
		s_typed = 0;
		break;
	case KEY_MENU:
		if (own && !s_fc.own[s_cur - 1u - NPRE]) {
			s_why = "TYPE THE MHZ FIRST";
			break;
		}
		s_fc.sel = s_cur;
		conf_save();
		freq_apply();
		s_list = false;
		s_clear = true;
		break;
	case KEY_STAR:                       /* bandwidth: as the radio, 12.5, 25 kHz */
		s_fc.narrow = s_fc.narrow == AS_RADIO ? 1u : s_fc.narrow ? 0u : AS_RADIO;
		conf_save();
		freq_apply();
		break;
	case KEY_EQUALS:                     /* power: as the radio, HIGH, LOW (# is the system's F key: F ▲ sends it) */
	case KEY_HASH:
		s_fc.power = s_fc.power == AS_RADIO ? (uint8_t)POWER_HIGH : s_fc.power == POWER_HIGH ? (uint8_t)POWER_LOW : AS_RADIO;
		conf_save();
		freq_apply();
		break;
	case KEY_EXIT:
		if (s_typed)
			s_typed = 0;
		else {
			s_list = false;
			s_clear = true;
		}
		break;
	default: {
		static const KEY_Code_t D[10] = { KEY_0, KEY_1, KEY_2, KEY_3, KEY_4, KEY_5, KEY_6, KEY_7, KEY_8, KEY_9 };
		unsigned d = 10u;
		for (unsigned i = 0; i < 10u; i++)
			if (D[i] == k)
				d = i;
		if (d == 10u || !own)
			break;
		s_khz = s_typed ? s_khz * 10u + d : d;
		if (++s_typed < 6u)
			break;
		s_typed = 0;                     /* six digits: MHz and kHz, 433625 = 433.625 MHz */
		if (!FREQ_OK(s_khz * 100u)) {
			s_why = "NOT A FREQUENCY HERE";
			break;
		}
		s_fc.own[s_cur - 1u - NPRE] = s_khz * 100u;
		s_fc.sel = s_cur;
		conf_save();
		freq_apply();
		s_list = false;
		s_clear = true;
		break;
	}
	}
	s_redraw = true;
}

/* ------------------------------------------------------------------ from the host */
static void frame_end(uint8_t link, Kiss_t *k)
{
	uint8_t port = (uint8_t)(k->cmd >> 4), c = (uint8_t)(k->cmd & 0x0Fu);
	const uint8_t *f = k->buf;
	unsigned n = k->pos, skip = 0;
	Slot_t *s;

	if (k->cmd == 0xFFu || port != 0u)
		return;                          /* RETURN, or another port: not ours */
	if (c == KISS_SETHW) {
		hw_cmd(link, f, n, k->over);
		return;
	}
	if (c != KISS_DATA && c != KISS_ACKMODE) {
		if (n >= 1u) {
			uint8_t v = f[0];
			switch (c) {
			case KISS_TXDELAY: s_txdelay = (uint16_t)(v * 10u); break;
			case KISS_P:       s_persist = v; break;
			case KISS_SLOT:    s_slot = (uint16_t)(v * 10u); break;
			case KISS_TXTAIL:  break;    /* the tail is always three flags (afsk_send) */
			case KISS_FULLDUP: s_fulldup = v != 0u; break;
			default: break;
			}
			s_redraw = true;
		}
		return;
	}
	s_in++;
	if (c == KISS_ACKMODE)
		skip = 2u;
	if (k->over || n < skip + FRAME_MIN || (s_check && !ax25_ok(f + skip, n - skip))) {
		s_drop++;
		ready(link);
		s_redraw = true;
		return;
	}
	if (s_count >= QN) {                 /* full: the host sends it again */
		s_drop++;
		ready(link);
		s_redraw = true;
		return;
	}
	s = &W->q[(s_head + s_count) % QN];
	n -= skip;
	for (unsigned i = 0; i < n; i++)
		s->d[i] = f[skip + i];
	{
		uint16_t x = fcs(s->d, n);
		s->d[n] = (uint8_t)x;
		s->d[n + 1u] = (uint8_t)(x >> 8);
	}
	s->len = (uint16_t)(n + 2u);
	s->link = link;
	s->ack = c == KISS_ACKMODE;
	s->id[0] = f[0];
	s->id[1] = f[1];
	if (!s_count)
		s_next = gAppsUptimeMs;          /* channel access starts now */
	s_count++;
	s_redraw = true;
}

static void kiss_byte(uint8_t link, uint8_t b)
{
	Kiss_t *k = &W->kiss[link];

	if (b == KISS_FEND) {
		if (k->in && k->got_cmd)
			frame_end(link, k);
		k->in = true;
		k->got_cmd = k->esc = k->over = false;
		k->pos = 0;
		return;
	}
	if (!k->in)
		return;                          /* between frames, or after lost bytes: up to the next FEND */
	if (b == KISS_FESC) {
		k->esc = true;
		return;
	}
	if (k->esc) {
		k->esc = false;
		b = b == KISS_TFEND ? KISS_FEND : b == KISS_TFESC ? KISS_FESC : b;
	}
	if (!k->got_cmd) {
		k->cmd = b;
		k->got_cmd = true;
		return;
	}
	if (k->pos < sizeof k->buf)
		k->buf[k->pos++] = b;
	else
		k->over = true;
}

static void kiss_resync(uint8_t link)
{
	W->kiss[link].in = false;            /* what was being read is incomplete: wait for the next FEND */
}

/* Bluetooth's callback: it only keeps the bytes. */
static void bt_receive(const uint8_t *d, uint16_t n)
{
	Work_t *w = W;

	if (!w)
		return;
	for (uint16_t i = 0; i < n; i++) {
		uint16_t nx = (uint16_t)((w->bt_w + 1u) % BT_RING);
		if (w->bt_lost || nx == w->bt_r) {
			w->bt_lost = 1;
			return;
		}
		w->bt_ring[w->bt_w] = d[i];
		w->bt_w = nx;
	}
}

/* ------------------------------------------------------------------ receive: the BK4819's FSK FIFO, our own HDLC */
/* The 0x4829 chip version (FD6818B) syncs FSK only with REG_73 = 0x4682 (system 1.0.24, f9b8e79: "FSK from the other
 * version never synced with REG_73 at 0x6681"). Systems before 1.0.24 leave it at the init value: set here for this app,
 * put back on EXIT. Nothing changes on the 0x4819, or where the system already has it. */
#define CHIP_4829   0x4829u
#define REG73_4829  0x4682u
static void chip_fix(void)
{
	uint16_t v;

	if (s_chip != CHIP_4829 || (v = BK4819_ReadRegister(0x73u)) == REG73_4829)
		return;
	if (!s_r73_set) {
		s_r73_was = v;
		s_r73_set = true;
	}
	BK4819_WriteRegister(0x73u, REG73_4829);
}

static void rx_arm(void)
{
	chip_fix();                          /* RADIO_Apply may have written the init value back */
	if (s_rxmode)
		FSKRX_SetSync(s_inv ? 0x0101u : 0xFEFEu, s_inv ? 0x0101u : 0xFEFEu);
	else if (s_prof == P_2X)
		FSKRX_SetSync(X2_SYNC, X2_SYNC);
	else
		FSKRX_SetSync(0, 0);
	FSKRX_Start(s_rxmode);               /* the chip armed as the system's APRS receiver arms it */
	{
		/* REG_58: bits 12-10 RX mode (7 FFSK 1200/1800, 4 FFSK 1200/2400), 9-8 RX gain, 3-1 RX bandwidth */
		uint16_t r = BK4819_ReadRegister(BK4819_REG_58);
		uint16_t n = (uint16_t)((r & ~(3u << 8)) | (uint16_t)s_gain << 8);
		if (s_prof == P_B)
			n = (uint16_t)((n & ~(7u << 10) & ~(7u << 1)) | 4u << 10 | 3u << 1);
		if (s_prof == P_2X) {
			/* 2X: a 2400 bit clock (two samples a bit; at 1200 the free-running clock lands anywhere in a bit)
			 * and the longest window (REG_5D bits 7-5: about 2 kB, 6.8 s) */
			BK4819_WriteRegister(BK4819_REG_72, X2_CLOCK);
			BK4819_WriteRegister(BK4819_REG_5D, (uint16_t)(BK4819_ReadRegister(BK4819_REG_5D) | 0x00E0u));
			r = (uint16_t)~n;            /* restart the FIFO below */
		}
		if (n != r) {
			uint16_t r59 = s_rxmode ? (uint16_t)(1u << 3) : 0u;
			BK4819_WriteRegister(BK4819_REG_58, n);
			BK4819_WriteRegister(BK4819_REG_59, (uint16_t)(0x4000u | r59));
			BK4819_WriteRegister(BK4819_REG_59, (uint16_t)(0x1000u | r59));
		}
	}
	BK4819_TakeFlags(BK4819_INT_FSK_RX);
	s_rx_on = true;
	s_in_packet = false;
	s_words = 0;
	s_rx_t = gAppsUptimeMs;
	s_ph = 0;
}

static void rx_stop(void)
{
	if (s_rx_on)
		FSKRX_Stop();
	s_rx_on = false;
}

static void hdlc_init(Hdlc_t *r)
{
	r->n = 0;
	r->sr = r->byte = r->bits = r->ones = 0;
	r->last = false;
	r->in = false;
	r->flags = 0;
}

/* one line level; returns a frame's length (FCS checked and left off) when one ends */
static unsigned hdlc_bit(Hdlc_t *r, bool level, bool direct)
{
	uint8_t bit = direct ? level : level == r->last;   /* NRZI: no change is a 1; direct: the chip undid it */

	r->last = level;
	r->sr = (uint8_t)(r->sr >> 1 | bit << 7);
	if (r->sr == 0x7Eu) {
		unsigned got = 0;
		if (r->flags < 0xFFFFu)
			r->flags++;
		if (r->in && !r->n && r->bits == 7u)
			s_flagms = gAppsUptimeMs;    /* flag after flag: a preamble or a frame's end */
		if (r->in && r->n >= FRAME_MIN + 2u && r->bits == 7u
		    && fcs(r->buf, r->n - 2u) == (uint16_t)(r->buf[r->n - 2u] | r->buf[r->n - 1u] << 8))
			got = r->n - 2u;
		else if (r->in && r->n >= FRAME_MIN + 2u && r->bits == 7u)
			s_bad++;
		r->in = true;
		r->n = 0;
		r->bits = r->ones = 0;
		return got;
	}
	if (!r->in)
		return 0;
	if (bit) {
		if (++r->ones >= 7u) {           /* abort, or the line went idle */
			r->in = false;
			return 0;
		}
	} else {
		if (r->ones == 5u) {             /* the stuffed 0 */
			r->ones = 0;
			return 0;
		}
		r->ones = 0;
	}
	r->byte = (uint8_t)(r->byte >> 1 | bit << 7);
	if (++r->bits == 8u) {
		r->bits = 0;
		if (r->n >= AIR_MAX) {
			r->in = false;
			return 0;
		}
		r->buf[r->n++] = r->byte;
	}
	return 0;
}

static void heard(const uint8_t *f, unsigned n)
{
	char t[96];
	unsigned l = AX25_ToText(f, n, t, sizeof t), i;

	for (i = 0; i < l && i < sizeof s_heard - 1u; i++)
		s_heard[i] = t[i] >= 'a' && t[i] <= 'z' ? (char)(t[i] - 32) : t[i];
	s_heard[i] = 0;
}

static void rx_frame(const uint8_t *f, unsigned n)
{
	uint16_t c = fcs(f, n);

	if (c == s_dedup_crc && n == s_dedup_len && gAppsUptimeMs - s_dedup_ms < DEDUP_MS)
		return;                          /* the same frame from another of the four orders */
	s_dedup_crc = c;
	s_dedup_len = (uint16_t)n;
	s_dedup_ms = gAppsUptimeMs;
	s_rx++;
	s_cst[s_prof * 4u + s_gain].rx++;
	heard(f, n);
	kiss_out(LINK_CABLE, KISS_DATA, f, n);
	kiss_out(LINK_BT, KISS_DATA, f, n);
	s_redraw = true;
}

static void rx_level(unsigned k, bool level, bool direct)
{
	unsigned got = hdlc_bit(&W->rx[k], level, direct);

	if (got) {
		for (unsigned j = 0; j < got; j++)
			W->rx_out[j] = W->rx[k].buf[j];
		rx_frame(W->rx_out, got);
	}
}

static void rx_byte(unsigned k, uint8_t b)
{
	for (int i = 0; i < 8; i++)
		rx_level(k, ((k & 1u) ? (b >> i & 1) : (b >> (7 - i) & 1)) != 0, (k & 4u) != 0);
}

static void rx_word(uint16_t w)
{
	uint8_t hi = (uint8_t)(w >> 8), lo = (uint8_t)w;

	if (s_words < RAW_WORDS)
		W->raw[s_words] = w;
	s_words++;
	if (s_prof == P_2X) {                /* low byte first, its high bit first; the samples take turns: two streams */
		uint8_t b2[2] = { lo, hi };
		for (unsigned i = 0; i < 2u; i++)
			for (int k = 7; k >= 0; k--) {
				rx_level(s_ph, (b2[i] >> k & 1u) != 0, false);
				s_ph ^= 1u;
			}
		return;
	}
	for (unsigned k = 0; k < NRX; k++) { /* k bit 2: bits as they are; bit 1: low byte first; bit 0: low bit first */
		rx_byte(k, (k & 2u) ? lo : hi);
		rx_byte(k, (k & 2u) ? hi : lo);
	}
}

/* a packet's end: what it gave, for the screen and the dump */
static void rx_end(void)
{
	if (s_rawview)
		s_clear = true;                  /* a new packet on the page shown */
	s_wl = s_words;
	s_fl = 0;
	for (unsigned k = 0; k < NRX; k++) {
		uint16_t n = W->rx[k].flags;
		s_flk[k] = (uint8_t)(n > 255u ? 255u : n);
		if (n > s_fl)
			s_fl = n;
	}
	if (s_lastc) {
		Combo_t *c = &s_cst[s_prof * 4u + s_gain];
		c->n++;
		c->flsum = (uint16_t)(c->flsum + s_fl);
		if (s_fl > c->flmax)
			c->flmax = s_fl;
	}
	s_rawn = s_words < RAW_WORDS ? s_words : (uint16_t)RAW_WORDS;
	for (unsigned i = 0; i < s_rawn; i++)
		W->raw_last[i] = W->raw[i];
	s_redraw = true;
}

static void rx_poll(void)
{
	uint16_t f;

	if (!s_rx_on)
		return;
	if ((BK4819_ReadRegister(BK4819_REG_3F) & BK4819_INT_FSK_RX) != BK4819_INT_FSK_RX || !(BK4819_ReadRegister(BK4819_REG_58) & 1u)
	    || (s_prof == P_2X && BK4819_ReadRegister(BK4819_REG_72) != X2_CLOCK)) {
		rx_arm();                        /* the system took the chip back (RADIO_Apply, the DTMF decoder) */
		return;
	}
	if (RADIO_Carrier())
		s_quietms = gAppsUptimeMs;
	f = BK4819_TakeFlags(BK4819_INT_FSK_RX);
	if (f & BK4819_INT_FSK_SYNC) {
		s_syncs++;
		s_lastc = RADIO_Carrier();
		if (s_lastc)
			s_csync++;
		s_redraw = true;
		s_in_packet = true;
		s_words = 0;
		s_rx_t = s_winms = gAppsUptimeMs;
		s_ph = 0;
		for (unsigned k = 0; k < NRX; k++)
			hdlc_init(&W->rx[k]);
	}
	if (f & BK4819_INT_FSK_FULL) {
		s_rx_t = gAppsUptimeMs;
		for (unsigned i = 0; i < RX_FULL_WORDS; i++)
			rx_word(BK4819_ReadRegister(BK4819_REG_5F));
	}
	if (f & BK4819_INT_FSK_RX_DONE) {
		while (s_words < (RX_LEN + 1u) / 2u)
			rx_word(BK4819_ReadRegister(BK4819_REG_5F));
		rx_end();
		rx_arm();
	} else if (s_in_packet && gAppsUptimeMs - s_rx_t > RX_TAIL_MS) {
		for (unsigned i = 0; i < 8u; i++)
			rx_word(BK4819_ReadRegister(BK4819_REG_5F));
		rx_end();
		rx_arm();
	} else if (s_prof == P_2X && s_in_packet && gAppsUptimeMs - s_winms >= X2_WIN_MS
	           && gAppsUptimeMs - s_quietms >= 300u && gAppsUptimeMs - s_flagms >= 1000u) {
		rx_end();                        /* 2X: the sync was most likely noise; start a new window while it is quiet */
		rx_arm();
	} else if (!s_in_packet && s_rxmode && gAppsUptimeMs - s_rx_t > RX_FLIP_MS) {
		s_inv = !s_inv;                  /* 1200/2400: the two sync words take turns */
		rx_arm();
	}
}

/* ------------------------------------------------------------------ transmit */
static void queue_drop_all(void)
{
	while (s_count) {
		Slot_t *s = &W->q[s_head];
		ready(s->link);
		s->len = 0;
		s_head = (uint8_t)((s_head + 1u) % QN);
		s_count--;
		s_den++;
	}
}

/* Bell 202 AFSK, sent by the app itself. RADIO_SendAfsk (system <= 1.0.22) turns the BK4819's local monitor on for it
 * (REG_30 = 0, then 0xC3FA, AF on): on these radios that path gave a pop and no tone (issue 96), and a radio keyed up
 * with no modulation (2026-12-19). RADIO_TxTone(17, false) is the path the roger beep and DTMF were fixed to: the
 * generator on, mic out, REG_30 = 0xC3FA written straight, no monitor. Its tone 1 word (REG_71) is then changed at each
 * bit: 1200 Hz mark, 2200 Hz space, NRZI, bit stuffing, 1200 bits a second on the system clock. */
typedef struct {
	uint32_t t0, k, tps;
	uint16_t mark, space;
	uint8_t  ones;
	bool     lv;
} Afsk_t;

static uint16_t tone_word(uint32_t hz)   /* BK4819_ToneWord */
{
	return (uint16_t)((hz * 1032444u + 50000u) / 100000u);
}

static void afsk_bit(Afsk_t *a, unsigned bit)
{
	if (!bit)
		a->lv = !a->lv;                  /* NRZI: a 0 changes the tone */
	BK4819_WriteRegister(BK4819_REG_71, a->lv ? a->mark : a->space);
	BK4819_WriteRegister(BK4819_REG_72, 0);   /* tone 2 kept silent, as TNC BLE does */
	a->k++;
	while (SYSTEM_Raw() - a->t0 < a->k * (a->tps / 8u) / 150u)   /* k / 1200 s */
		;
	if (!(a->k & 63u))
		SYSTEM_WatchdogClear();
}

static void afsk_byte(Afsk_t *a, uint8_t b, bool stuff)
{
	for (unsigned i = 0; i < 8u; i++) {
		unsigned bit = b >> i & 1u;
		afsk_bit(a, bit);
		if (!stuff)
			continue;
		if (bit && ++a->ones == 5u) {
			afsk_bit(a, 0);              /* five 1s: a 0 after them */
			a->ones = 0;
		} else if (!bit)
			a->ones = 0;
	}
}

/* one frame (with its FCS) while keyed: pre flags, the frame, 3 flags */
static bool afsk_send(const uint8_t *f, unsigned n, unsigned pre)
{
	Afsk_t a;

	if (!RADIO_TxTone(17, false))        /* the tone generator on the air, no local monitor */
		return false;
	a.tps = SYSTEM_TicksPerSec();
	a.mark = tone_word(1200u);
	a.space = tone_word(2200u);
	a.k = 0;
	a.ones = 0;
	a.lv = true;
	a.t0 = SYSTEM_Raw();
	for (unsigned i = 0; i < pre; i++)
		afsk_byte(&a, 0x7Eu, false);
	for (unsigned i = 0; i < n; i++)
		afsk_byte(&a, f[i], true);
	for (unsigned i = 0; i < 3u; i++)
		afsk_byte(&a, 0x7Eu, false);
	RADIO_TxToneOff();
	return true;
}

/* every queued frame (up to BURST_MAX / BURST_MS) in one key-up, keyed and unkeyed in this call as the APRS app does */
static void burst(void)
{
	unsigned pre = ((uint32_t)s_txdelay * 3u + 19u) / 20u, sent = 0;   /* one flag is 6.67 ms */
	uint32_t ms = 0;

	if (pre < 4u)
		pre = 4u;
	if (pre > 150u)
		pre = 150u;
	while (s_count && sent < BURST_MAX) {
		Slot_t *s = &W->q[s_head];
		uint32_t t = ((uint32_t)s->len * 10u + pre * 8u + 24u) * 1000u / 1200u;   /* bits with stuffing room */
		if (sent && ms + t > BURST_MS)
			break;
		if (!afsk_send(s->d, s->len, pre)) {
			s_why = "SEND FAILED";
			break;
		}
		SYSTEM_WatchdogClear();
		ms += t;
		s_tx++;
		if (s->ack)
			kiss_out(s->link, KISS_ACKMODE, s->id, 2u);
		ready(s->link);
		s->len = 0;
		s_head = (uint8_t)((s_head + 1u) % QN);
		s_count--;
		sent++;
		pre = 4u;                        /* between frames: a few flags */
	}
	RADIO_EndTx();
	s_keyed = false;
	rx_arm();
	s_next = gAppsUptimeMs + s_slot;     /* the next burst waits its turn */
	s_redraw = true;
}

static void channel_access(void)
{
	uint32_t now = gAppsUptimeMs;

	if (!s_count || (int32_t)(now - s_next) < 0)
		return;
	if (now - s_cable_ms < QUIET_MS || now - s_bt_ms < BT_QUIET_MS) {
		s_next = now + 10u;              /* the host is still sending: let the burst come in whole */
		return;
	}
	if (!s_fulldup) {
		if (RADIO_Carrier() || s_in_packet) {
			s_next = now + s_slot;       /* busy: try again a slot later */
			return;
		}
		if (s_persist < 255u && (unsigned)Random(256) > s_persist) {
			s_next = now + s_slot;
			return;
		}
	}
	APP_OwnSide();                       /* dual watch may be looking at the other side */
	if ((s_why = RADIO_TxRefusal()) != 0) {
		queue_drop_all();                /* the band, the TX lock, calibration ...: it will not change by waiting */
		s_redraw = true;
		return;
	}
	rx_stop();
	{
		uint16_t tone = gVfo.tx_tone;    /* no sub-audio tone or PTT ID over packet, as the APRS app sends */
		uint8_t  pid = gVfo.ptt_id;
		bool ok;

		gVfo.tx_tone = 0;
		gVfo.ptt_id = 0;
		ok = RADIO_StartTx();
		if (ok) {
			s_keyed = true;
			s_why = 0;
			burst();
		}
		gVfo.tx_tone = tone;
		gVfo.ptt_id = pid;
		if (!ok) {
			s_why = "TX REFUSED";
			rx_arm();
			queue_drop_all();
			s_redraw = true;
		}
	}
}

/* ------------------------------------------------------------------ screen */
static char *put(char *o, const char *s) { while (*s) *o++ = *s++; *o = 0; return o; }
static char *num(char *o, uint32_t v) { return PutInt(o, (int)v); }

static char *freq_line(char *o, const Vfo_t *v)
{
	o = v ? APPS_FormatMhz(o, v->freq) : put(o, "?");
	if (v) {
		o = put(o, v->narrow ? " N" : " W");
		o = put(o, v->power == POWER_LOW ? " LOW" : " HIGH");
	}
	return o;
}

static void draw_list(bool full)
{
	char b[32], *o;

	if (full)
		Clear("FREQUENCY", "");
	o = freq_line(b, APP_Vfo());
	put(o, s_host ? " HOST" : "");
	Print(0, b, COLOR_ACCENT);
	for (unsigned i = 0; i < NSEL; i++) {
		uint32_t f = sel_freq(i);
		o = b;
		*o++ = i == s_cur ? '>' : ' ';
		*o++ = i == s_fc.sel ? '*' : ' ';
		if (i > NPRE) {
			o = put(o, "OWN");
			*o++ = (char)('0' + i - NPRE);
			*o++ = ' ';
			*o = 0;
		}
		if (!i)
			o = put(o, "RADIO AS SET");
		else if (!f)
			o = put(o, "---.---");
		else
			o = APPS_FormatMhz(o, f);
		if (i >= 1u && i <= NPRE)
			o = put(o, PRE_N[i - 1u]);
		Print(1u + i, b, i == s_cur ? COLOR_TEXT : COLOR_DIM);
	}
	o = put(b, "*BW:");
	o = put(o, s_fc.narrow == AS_RADIO ? "RADIO" : s_fc.narrow ? "12.5" : "25");
	o = put(o, " =PW:");
	put(o, s_fc.power == AS_RADIO ? "RADIO" : s_fc.power == POWER_LOW ? "LOW" : "HIGH");
	Print(8, b, COLOR_DIM);
	if (s_typed) {
		uint32_t v = s_khz;
		char d[6];
		for (unsigned i = 0; i < 6u; i++)
			d[i] = '_';
		for (unsigned i = s_typed; i-- > 0;) {
			d[i] = (char)('0' + v % 10u);
			v /= 10u;
		}
		o = put(b, "MHZ ");
		for (unsigned i = 0; i < 6u; i++) {
			if (i == 3u)
				*o++ = '.';
			*o++ = d[i];
		}
		*o = 0;
		Print(9, b, COLOR_INFO);
	} else
		Print(9, s_why ? s_why : s_cur > NPRE ? "0-9 TYPE  MENU SET" : "MENU SET  EXIT BACK", s_why ? COLOR_WARN : COLOR_DIM);
}

static char *hex4(char *o, uint16_t v)
{
	for (int i = 12; i >= 0; i -= 4)
		*o++ = "0123456789ABCDEF"[v >> i & 15u];
	*o = 0;
	return o;
}

/* receive diagnostics for a photo: the words of the last packet the chip's modem synced on, as the FIFO gave them */
static void draw_raw(bool full)
{
	char b[32], *o;
	unsigned first = (s_rawview - 1u) * RAW_ROWS * RAW_PER_ROW;

	if (full)
		Clear("RAW RX", "");
	o = put(b, "P");
	o = num(o, s_rawview);
	o = put(o, "/");
	o = num(o, RAW_PAGES);
	o = put(o, " W ");
	o = num(o, s_wl);
	*o++ = ' ';
	o = put(o, PROF[s_prof]);
	*o++ = ' ';
	*o++ = 'G';
	*o++ = (char)('0' + s_gain);
	*o = 0;
	put(o, "    ");
	Print(0, b, COLOR_ACCENT);
	for (unsigned h = 0; h < 2u; h++) {
		o = put(b, h ? "  " : "FL");
		for (unsigned k = 0; k < 4u; k++) {
			*o++ = ' ';
			o = num(o, s_flk[h * 4u + k]);
		}
		put(o, "      ");
		Print(1u + h, b, COLOR_DIM);
	}
	for (unsigned row = 0; row < RAW_ROWS; row++) {
		o = b;
		for (unsigned c = 0; c < RAW_PER_ROW; c++) {
			unsigned i = first + row * RAW_PER_ROW + c;
			if (c)
				*o++ = ' ';
			o = i < s_rawn ? hex4(o, W->raw_last[i]) : put(o, "    ");
		}
		*o = 0;
		Print(3u + row, b, COLOR_TEXT);
	}
}

static void draw_stat(bool full)
{
	char b[32], *o;
	unsigned first = (s_statview - 1u) * 6u;

	if (full)
		Clear("RX TEST", "");
	o = put(b, "P");
	o = num(o, s_statview);
	o = put(o, "/3 ");
	o = put(o, s_auto ? "AUTO " : "STOP ");
	*o++ = "XABL"[s_prof];
	*o++ = (char)('0' + s_gain);
	if (s_auto) {
		*o++ = ' ';
		o = num(o, (AUTO_MS - (gAppsUptimeMs - s_auto_t > AUTO_MS ? AUTO_MS : gAppsUptimeMs - s_auto_t)) / 1000u);
		*o++ = 'S';
	}
	put(o, "     ");
	Print(0, b, COLOR_ACCENT);
	Print(1, "    PKT AVG MAX RX", COLOR_DIM);
	for (unsigned r = 0; r < 6u; r++) {
		unsigned i = first + r;
		const Combo_t *c = &s_cst[i];
		if (i >= NCOMBO) {
			Print(2u + r, "                    ", COLOR_DIM);
			continue;
		}
		o = b;
		*o++ = "XABL"[i / 4u];
		*o++ = (char)('0' + i % 4u);
		*o++ = i == s_prof * 4u + s_gain ? '<' : ' ';
		for (unsigned k = 0; k < 4u; k++) {
			uint16_t v = k == 0 ? c->n : k == 1 ? (c->n ? (uint16_t)(c->flsum / c->n) : 0u) : k == 2 ? c->flmax : c->rx;
			char t[8], *e = num(t, v);
			unsigned w = (unsigned)(e - t);
			*o++ = ' ';
			for (; w < 3u; w++)
				*o++ = ' ';
			o = put(o, t);
		}
		put(o, "  ");
		Print(2u + r, b, i == s_prof * 4u + s_gain ? COLOR_TEXT : COLOR_DIM);
	}
	Print(8, "4 AUTO  0 CLEAR", COLOR_DIM);
	Print(9, "X 2X  L ALT  FL~8 NOISE", COLOR_DIM);
}

static void draw(bool full)
{
	char b[32], *o;
	const Vfo_t *v = APP_Vfo();

	if (s_statview) {
		draw_stat(full);
		return;
	}
	if (s_rawview) {
		draw_raw(full);
		return;
	}
	if (s_list) {
		draw_list(full);
		return;
	}
	if (full)
		Clear("KISS TNC", "");
	o = freq_line(b, v);
	put(o, s_host ? " HOST" : "");
	Print(0, b, COLOR_ACCENT);

	o = put(b, "CABLE ");
	o = put(o, !s_ser ? "NONE" : s_claimed ? "OPEN" : "BUSY");
	o = put(o, "  BT ");
	put(o, !s_bt ? "NONE" : BT_IsConnected() ? "LINK" : "WAIT");
	Print(1, b, COLOR_TEXT);

	o = put(b, "TD");
	o = num(o, s_txdelay);
	o = put(o, " P");
	o = num(o, s_persist);
	o = put(o, " SL");
	o = num(o, s_slot);
	put(o, s_fulldup ? " FD" : "");
	Print(2, b, COLOR_DIM);

	o = put(b, s_keyed ? "SENDING" : s_count ? "WAITING" : s_in_packet ? "HEARING" : "IDLE");
	o = put(o, "  QUEUE ");
	num(o, s_count);
	Print(3, b, s_keyed ? COLOR_TX : s_in_packet ? COLOR_RX : COLOR_TEXT);

	o = put(b, "RX ");
	o = num(o, s_rx);
	o = put(o, " TX ");
	o = num(o, s_tx);
	o = put(o, " BAD ");
	num(o, s_bad);
	Print(4, b, COLOR_TEXT);

	o = put(b, "IN ");
	o = num(o, s_in);
	o = put(o, " DROP ");
	o = num(o, s_drop);
	o = put(o, " DENY ");
	num(o, s_den);
	Print(5, b, s_drop || s_den ? COLOR_WARN : COLOR_TEXT);

	o = put(b, "SYNC ");                 /* packets the chip's modem found (with a carrier); the last one: FIFO words, HDLC flags */
	o = num(o, s_syncs);
	*o++ = '/';
	o = num(o, s_csync);
	o = put(o, " W ");
	o = num(o, s_wl);
	o = put(o, " FL ");
	num(o, s_fl);
	Print(6, b, COLOR_DIM);

	Print(7, s_heard, COLOR_INFO);
	if (s_why)
		Print(8, s_why, COLOR_WARN);
	else {
		o = put(b, s_auto ? "AUTO " : "");
		o = put(o, PROF[s_prof]);
		o = put(o, " G");
		*o++ = (char)('0' + s_gain);
		*o++ = ' ';
		*o = 0;
		o = put(o, s_check ? "AX25" : "ANY FRAME");
		put(o, s_ready ? " READY" : "");
		Print(8, b, COLOR_DIM);
	}
	Print(9, s_pair[0] && s_pair[0] != '5' ? s_pair : "MENU FREQ * MODEM", COLOR_DIM);
}

/* ------------------------------------------------------------------ the app */
static void enter(void)
{
	uint32_t len = 0;
	W = (Work_t *)(void *)SCRATCH_Get(&len);
	if (len < sizeof(Work_t))
		W = 0;
	if (W) {
		uint8_t *p = (uint8_t *)W;
		for (uint32_t i = 0; i < sizeof(Work_t); i++)
			p[i] = 0;
	}
	conf_load();
	s_dirty = false;
	s_txdelay = 300u;                    /* until the host says (KISS TXDELAY 30) */
	s_persist = 63u;
	s_slot = 100u;
	s_fulldup = false;
	s_head = s_count = 0;
	s_keyed = false;
	s_rx = s_tx = s_in = s_drop = s_bad = s_den = 0;
	s_why = W ? 0 : "NO SCRATCH RAM";
	s_chip = BK4819_ReadRegister(0x00u);
	s_r73_set = false;
	s_syncs = s_csync = s_wl = s_fl = s_rawn = 0;
	{
		char *o = put(s_heard, "RF CHIP ");
		for (int i = 12; i >= 0; i -= 4)
			*o++ = "0123456789ABCDEF"[s_chip >> i & 15u];
		*o = 0;
	}
	s_pair[0] = '5';
	s_pair[1] = 0;
	s_cable_ms = s_bt_ms = gAppsUptimeMs - 1000u;
	s_dedup_len = 0;
	s_tuned = s_host = s_list = s_clear = false;
	s_rawview = s_statview = 0;
	s_auto = false;
	s_typed = 0;
	s_open = W != 0;
	{
		const SerialFeature_t *f = (const SerialFeature_t *)SYS_Feature(SYS_FEATURE_SERIAL, SERIAL_FEATURE_REV);
		const uint16_t need = (uint16_t)(offsetof(SerialFeature_t, release) + sizeof(f->release));
		s_ser = f && f->size >= need ? f : 0;
	}
	s_claimed = s_open && s_ser && s_ser->claim();
	s_bt = s_open && BT_IsAvailable();
	BTPAIR_Enter();
	if (s_bt)
		BT_Init(bt_receive);
	s_inv = false;
	if (s_open) {
		freq_apply();                    /* the list's choice (RADIO AS SET: nothing changes) */
		if (!sel_freq(s_fc.sel) && s_why && s_fc.narrow == AS_RADIO && s_fc.power == AS_RADIO)
			s_why = 0;                   /* as the radio is: TX refusals show when it is tried */
		rx_arm();
	}
	s_redraw = true;
	s_draw_ms = 0;
}

static void leave(void)
{
	if (s_keyed)
		RADIO_EndTx();
	s_keyed = false;
	rx_stop();
	FSKRX_SetSync(0, 0);
	radio_restore();                     /* the list's and the host's tuning were for this app only */
	if (s_r73_set)
		BK4819_WriteRegister(0x73u, s_r73_was);
	conf_flush();                        /* a change of the last 5 s, if the store takes it now */
	BTPAIR_Leave();
	if (s_bt) {
#if MON_ENABLE
		if (gMonBt) {
			BT_Init(MON_BtReceive);      /* the remote control had the link: it gets it back */
		} else
#endif
			BT_Init(0);
	}
	if (s_ser && s_claimed)
		s_ser->release();
	s_claimed = s_bt = s_open = false;
	W = 0;
}

static AppsResult_t key(KEY_Code_t k)
{
	if (s_list) {
		list_key(k);
		return APPS_STAY;
	}
	if (s_statview) {
		if (k == KEY_UP || k == KEY_DOWN)
			s_statview = (uint8_t)(k == KEY_DOWN ? s_statview % 3u + 1u : (s_statview + 1u) % 3u + 1u);
		else if (k == KEY_EXIT || k == KEY_6)
			s_statview = 0;
		else if (k == KEY_4) {
			s_auto = !s_auto;
			s_auto_t = gAppsUptimeMs;
		} else if (k == KEY_0) {
			for (unsigned i = 0; i < NCOMBO; i++)
				s_cst[i].n = s_cst[i].flsum = s_cst[i].flmax = s_cst[i].rx = 0;
		}
		s_clear = true;
		return APPS_STAY;
	}
	if (s_rawview) {
		if (k == KEY_UP)
			s_rawview = (uint8_t)(s_rawview > 1u ? s_rawview - 1u : RAW_PAGES);
		else if (k == KEY_DOWN)
			s_rawview = (uint8_t)(s_rawview < RAW_PAGES ? s_rawview + 1u : 1u);
		else if (k == KEY_EXIT || k == KEY_9)
			s_rawview = 0;
		s_clear = true;
		return APPS_STAY;
	}
	if (k == KEY_6 && s_open) {
		s_statview = 1;
		s_clear = true;
		return APPS_STAY;
	}
	if (k == KEY_4 && s_open) {
		s_auto = !s_auto;
		s_auto_t = gAppsUptimeMs;
		s_redraw = true;
		return APPS_STAY;
	}
	if (k == KEY_9 && s_open) {
		s_rawview = 1;
		s_clear = true;
		return APPS_STAY;
	}
	if (k == KEY_MENU && s_open) {
		s_list = true;
		s_clear = true;
		s_cur = s_fc.sel;
		s_typed = 0;
		s_why = 0;
		s_redraw = true;
		return APPS_STAY;
	}
	if (BTPAIR_Key(k)) {
		s_redraw = true;
		return APPS_STAY;
	}
	switch (k) {
	case KEY_EXIT:
		return APPS_EXIT;
	case KEY_STAR:
		s_prof = (uint8_t)((s_prof + 1u) % NPROF);
		s_rxmode = s_prof == P_ALT;
		s_inv = false;
		if (s_open && !s_keyed)
			rx_arm();
		conf_save();
		break;
	case KEY_2:                          /* # is the system's F key; F ▲ still sends it */
	case KEY_HASH:
		s_gain = (uint8_t)((s_gain + 1u) & 3u);
		s_inv = false;
		if (s_open && !s_keyed)
			rx_arm();
		conf_save();
		break;
	case KEY_1:
		s_check ^= 1u;
		conf_save();
		break;
	case KEY_3:
		s_ready ^= 1u;
		conf_save();
		break;
	case KEY_0:
		s_rx = s_tx = s_in = s_drop = s_bad = s_den = 0;
		s_syncs = s_csync = s_wl = s_fl = 0;
		s_why = 0;
		break;
	default:
		return APPS_STAY;
	}
	s_redraw = true;
	return APPS_STAY;
}

static AppsResult_t tick(bool full)
{
	bool big;

	if (BTPAIR_Tick(s_pair, &big))
		s_redraw = true;
	if (!s_open) {
		if (full)
			draw(true);
		return APPS_STAY;
	}
	if (!s_keyed) {
		if (!s_claimed && s_ser && (s_claimed = s_ser->claim()) != 0) {
			kiss_resync(LINK_CABLE);
			s_redraw = true;
		}
		if (s_claimed) {
			uint8_t b[READ_MAX];
			for (unsigned r = 0; r < DRAIN_MAX; r++) {
				uint16_t n = s_ser->read(b, sizeof b);
				if (!n)
					break;
				s_cable_ms = gAppsUptimeMs;
				for (uint16_t i = 0; i < n; i++)
					kiss_byte(LINK_CABLE, b[i]);
			}
		}
		if (s_bt) {
			uint16_t w = W->bt_w;
			if (W->bt_r != w)
				s_bt_ms = gAppsUptimeMs;
			while (W->bt_r != w) {
				kiss_byte(LINK_BT, W->bt_ring[W->bt_r]);
				W->bt_r = (uint16_t)((W->bt_r + 1u) % BT_RING);
			}
			if (W->bt_lost && W->bt_r == W->bt_w) {
				kiss_resync(LINK_BT);    /* some were lost: drop the frame they were in */
				W->bt_lost = 0;
				s_drop++;
			}
		}
		rx_poll();
		if (s_auto && !s_in_packet && gAppsUptimeMs - s_auto_t >= AUTO_MS) {
			unsigned i = (s_prof * 4u + s_gain + 1u) % NCOMBO;
			s_prof = (uint8_t)(i / 4u);
			s_gain = (uint8_t)(i % 4u);
			s_rxmode = s_prof == P_ALT;
			s_inv = false;
			s_auto_t = gAppsUptimeMs;
			rx_arm();
			s_redraw = true;
		}
	}
	channel_access();
	if (s_dirty && !s_keyed && gAppsUptimeMs - s_save_ms >= SAVE_TRY_MS)
		conf_flush();
	if (s_statview && s_auto)
		s_redraw = true;            /* the seconds left */
	if (full || s_clear || (s_redraw && gAppsUptimeMs - s_draw_ms >= 200u
	                        && !(s_prof == P_2X && gAppsUptimeMs - s_flagms < 1500u))) {   /* 2X: no redraw while a packet comes in (the FIFO fills every 27 ms) */
		draw(full || s_clear);
		s_redraw = s_clear = false;
		s_draw_ms = gAppsUptimeMs;
	}
	return APPS_STAY;
}

USER_APP_RX("KISS TNC", enter, key, tick, leave,
            "KISS OVER CABLE 115200\nOR BLUETOOTH LE\nMENU FREQUENCY LIST\n9 RAW RX DATA\n* RX 2X / A / B / ALT\n2 RX GAIN 0-3\n4 AUTO RX TEST\n6 RX TEST TABLE\n1 AX25 CHECK\n3 READY ON/OFF\n5 PAIRING\n0 COUNTERS\nEXIT BACK");
