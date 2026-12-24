/* Open-UV5R-Mini: PHARE (a lighthouse), a small fox hunt for two radios.
 *
 * SERVER hides: it sends one Morse letter over and over on the selected side's frequency (simplex, a channel's shift is
 * not used), as a real CW carrier keyed on and off, and after it a long dash if wanted, so there is time to turn an
 * antenna. COMPANION hunts: it hears the carrier as a 700 Hz tone, reads the letter from the signal strength and shows
 * how strong the marks are (the gaps do not count). The direction comes from a directional antenna: turn it, compare.
 *
 * The carrier is keyed, not a tone on FM, because the receive side can read it: the signal strength (REG_67) follows a
 * keyed carrier within about 10 ms, while no register is known to follow a tone. An ordinary FM radio hears the noise
 * go quiet and no tone.
 *
 * What SERVER never does:
 *  - go on longer than MAX TIME, 3 hours at most: it signs off before the end and the carrier is cut at the limit in any
 *    case. Only a person starts it again.
 *  - send without a call sign. "DE CALL" goes out first, at least every 10 minutes (here about 7), and at the end.
 *  - go on after EXIT, a call, the power switch or a low battery: leave() ends it, it has no background.
 *  - go on the air past the radio's own checks (TX LOCK, calibration, key lock, busy lock): the guarded RF table asks
 *    them before every mark. With POWER HIGH the pause is at least twice as long as what was sent, against heat.
 *
 * Keys, settings: UP / DOWN the row, * and # change it, MENU the next value (CALL: type it, START: go), digits a
 * frequency on FREQ (6, MHz and kHz). SERVER: MENU or EXIT signs off, again: off at once. COMPANION: UP / DOWN tune,
 * # clears the best level and the bars, EXIT back.
 *
 * Mistakes: https://github.com/michalsiman/UV-5R-Mini-Apps/issues */
#include "app/userapp.h"
#include "app/rf.h"
#include "radio/morse.h"

#define APP_VERSION "1.0"
#define APP_AUTHOR  "@michalsiman"
#define APP_SYSTEM  "1.0.25"
#define APP_RF      "TX"                 /* the app image must declare guarded RF */
#define APP_WARN    "SERVER transmits by itself, up to 3 hours. Licence and call sign needed. Try it into a dummy load first."

/* ---- settings */
#define KEY_REC  0x31454850u             /* "PHE1" */
#define CALL_MAX 10u
typedef struct {
	uint8_t role, letter, every, wpm, dash, high, limit, spare;
	char    call[CALL_MAX + 2u];
} Rec_t;
enum { SERVER, COMPANION };

/* no E and T: one dot or one dash is what noise makes, COMPANION does not take them for a beacon */
static const char    LETTERS[] = "ABCDFGHIJKLMNOPQRSUVWXYZ";
static const uint8_t EVERY_S[] = { 5, 10, 15, 20, 30, 45, 60 };
static const uint8_t DASH_S[]  = { 0, 2, 3, 5 };       /* over 1.5 s: the decoder drops it, it is not a T */
static const uint8_t LIMIT_MIN[] = { 15, 30, 60, 90, 120, 180 };
#define N(a) (sizeof (a) / sizeof (a)[0])
#define WPM_MIN 8u
#define WPM_MAX 15u
#define LIMIT_MAX_MS (180u * 60000u)     /* 3 hours, whatever a table or a record says */
#define ID_MS        (7u * 60000u)       /* a call sign when the last is this old: the next chance is under 2 min away */
#define SIGNOFF_MS   100000u             /* before the end: the longest letter with a call sign, then the last one */
#define PREP_MS      25u                 /* tuned this long before a mark (it takes 8 to 19) */
#define MARK_MS      10000u              /* the longest mark the RF table lets through */

static Rec_t R;
static const RfFeature_t      *s_rf;
static const InputFeature_t   *s_in;
static const StorageFeature_t *s_store;
static bool s_dirty;

enum { ST_SET, ST_TYPE, ST_SERVER, ST_HUNT };
static uint8_t     s_st, s_sel;
static bool        s_draw, s_ptt;
static const char *s_why;                /* a message on the last START or the end */
static uint16_t    s_sec_ms, s_save_ms;
static uint32_t    s_typed;
static uint8_t     s_typed_n;
static TextEntry_t s_te;
static char        s_edit[CALL_MAX + 1u];

/* ---- small things */
static bool same(const char *a, const char *b)
{
	while (*a && *a == *b)
		a++, b++;
	return *a == *b;
}

static unsigned len(const char *s)
{
	unsigned n = 0;
	while (s[n])
		n++;
	return n;
}

/* "145.5125": at least three decimals */
static char *put_freq(char *o, uint32_t f)
{
	uint32_t k = f % 100000u;
	char *e;

	o = PutInt(o, (int)(f / 100000u));
	*o++ = '.';
	for (uint32_t d = 10000u; d; d /= 10u)
		*o++ = (char)('0' + k / d % 10u);
	e = o;
	while (e[-1] == '0' && e > o - 2)
		e--;
	*e = 0;
	return e;
}

static char *put2(char *o, uint32_t v)
{
	*o++ = (char)('0' + v / 10u % 10u);
	*o++ = (char)('0' + v % 10u);
	*o = 0;
	return o;
}

static char *put_time(char *o, uint32_t s)   /* "2:59:07" */
{
	o = PutInt(o, (int)(s / 3600u));
	*o++ = ':';
	o = put2(o, s / 60u % 60u);
	*o++ = ':';
	return put2(o, s % 60u);
}

static void ptt(bool on)                 /* PTT does nothing while it sends or hunts */
{
	if (!s_in || on == s_ptt)
		return;
	if (on)
		s_ptt = s_in->claim(INPUT_PTT);
	else {
		s_in->release(INPUT_PTT);
		s_ptt = false;
	}
}

static bool call_ok(void)                /* a letter and a digit, 3 characters and more */
{
	bool a = false, d = false;

	for (const char *p = R.call; *p; p++) {
		a |= *p >= 'A' && *p <= 'Z';
		d |= *p >= '0' && *p <= '9';
	}
	return a && d && len(R.call) >= 3u;
}

static void save(void)
{
	if (!s_store)
		s_dirty = false;                 /* an older system: it lasts until the app closes */
	else if (s_dirty)
		s_dirty = s_store->save(KEY_REC, &R, sizeof R) != sizeof R;   /* at most one in 5 s: tried again */
}

static void load(void)
{
	Rec_t r;

	memset(&R, 0, sizeof R);
	R.letter = 4;                        /* F */
	R.every = 1;
	R.wpm = 10;
	R.dash = 2;
	R.limit = 2;
	if (!s_store || s_store->load(KEY_REC, &r, sizeof r) != sizeof r)
		return;
	if (r.role > COMPANION || r.letter >= N(LETTERS) - 1u || r.every >= N(EVERY_S) || r.wpm < WPM_MIN || r.wpm > WPM_MAX ||
	    r.dash >= N(DASH_S) || r.high > 1u || r.limit >= N(LIMIT_MIN))
		return;
	r.call[CALL_MAX] = 0;
	R = r;
}

/* ------------------------------------------------------------------------------------------- SERVER */
enum { TX_IDLE, TX_TEXT, TX_GAP, TX_DASH };
static struct {
	MorseSend_t ms;
	char        text[CALL_MAX + 8u];     /* "DE OK1ABC/P F" */
	uint32_t    start, last, next, id_at, tx_at;
	uint16_t    left;                    /* TX_GAP, TX_DASH */
	uint16_t    sent;
	uint8_t     h, st;
	bool        keyed, ready, with_id, had_id, bye, final;
	bool        shown;                   /* the parts of the screen that stay */
	const char *wait;                    /* why the last try was refused: tried again */
} T;

static uint32_t limit_ms(void)
{
	uint32_t v = LIMIT_MIN[R.limit] * 60000u;
	return v > LIMIT_MAX_MS ? LIMIT_MAX_MS : v;
}

static void tx_off(void)                 /* the carrier off and the radio receiving, from any state */
{
	if (T.h) {
		if (T.keyed)
			(void)s_rf->key(T.h, false);
		s_rf->release(T.h);
	}
	T.h = 0;
	T.keyed = T.ready = false;
	T.st = TX_IDLE;
}

static void server_end(const char *why)
{
	tx_off();
	(void)s_rf->session(false);
	ptt(false);
	s_why = why;
	s_st = ST_SET;
	s_draw = true;
}

/* refused: what passes by itself is tried again, anything else ends it */
static void tx_fail(const char *why)
{
	static const char *const SOFT[] = { "KEYS LOCKED", "CABLE ACTIVE", "CHANNEL BUSY", "SERIAL WAIT", "CORE HAS RADIO", "RADIO TAKEN" };

	why = why ? why : "TX REFUSED";
	tx_off();
	for (unsigned i = 0; i < N(SOFT); i++)
		if (same(why, SOFT[i])) {
			T.wait = why;
			T.next = gAppsUptimeMs + 2000u;
			s_draw = true;
			return;
		}
	server_end(why);
}

static bool tx_prepare(void)
{
	if (!T.ready && !s_rf->prepare(T.h)) {
		tx_fail(s_rf->why());
		return false;
	}
	T.ready = true;
	return true;
}

static bool tx_key(bool on)
{
	if (on && !tx_prepare())
		return false;
	if (!s_rf->key(T.h, on)) {
		tx_fail(s_rf->why());
		return false;
	}
	T.keyed = on;
	if (!on)
		T.ready = false;                 /* receive again: prepared anew before the next mark */
	return true;
}

static void tx_begin(void)
{
	uint32_t now = gAppsUptimeMs;
	char *o = T.text;

	T.final = T.bye;
	T.with_id = T.final || !T.had_id || now - T.id_at >= ID_MS;
	if (T.with_id)
		o = Put(Put(o, "DE "), R.call);
	if (!T.final) {
		if (T.with_id)
			*o++ = ' ';
		*o++ = LETTERS[R.letter];
	}
	*o = 0;
	APP_OwnSide();
	T.h = s_rf->request(APP_Vfo()->freq, R.high ? RF_POWER_HIGH : RF_POWER_LOW, RF_MODE_CW, MARK_MS);
	if (!T.h) {
		tx_fail(s_rf->why());
		return;
	}
	(void)s_rf->session(true);
	T.wait = 0;
	T.st = TX_TEXT;
	T.last = T.tx_at = now;
	MORSE_SendStart(&T.ms, T.text, R.wpm, 60);
	s_draw = true;
}

static void tx_done(void)
{
	uint32_t now = gAppsUptimeMs, on = now - T.tx_at, pause = EVERY_S[R.every] * 1000u;

	tx_off();
	(void)s_rf->session(true);           /* release() ended it: it keeps the radio awake in the pause */
	if (T.with_id) {
		T.had_id = true;
		T.id_at = T.tx_at;
	}
	if (T.final) {
		server_end(now - T.start + SIGNOFF_MS >= limit_ms() ? "TIME UP" : "STOPPED");
		return;
	}
	T.sent++;
	if (R.high && pause < 2u * on)
		pause = 2u * on;
	T.next = now + pause;
	s_draw = true;
}

static void server_start(void)
{
	s_draw = true;
	if (!s_rf || !call_ok()) {
		s_why = s_rf ? "SET YOUR CALL FIRST" : "NEEDS NEWER SYSTEM";
		return;
	}
	save();
	memset(&T, 0, sizeof T);
	T.start = T.next = gAppsUptimeMs;
	s_why = 0;
	s_st = ST_SERVER;
	ptt(true);
	(void)s_rf->session(true);
}

static void server_tick(void)
{
	uint32_t now = gAppsUptimeMs, dt;
	uint16_t dot = MORSE_DotMs(R.wpm), before, over;
	MorseEvent_t e;

	if (now - T.start >= limit_ms()) {   /* whatever it is doing */
		server_end("TIME UP");
		return;
	}
	if (T.st == TX_IDLE) {
		if (!T.bye && now - T.start + SIGNOFF_MS >= limit_ms()) {
			T.bye = true;
			T.next = now;
		}
		if ((int32_t)(now - T.next) >= 0)
			tx_begin();
		return;
	}
	if (T.keyed && RADIO_State() != RADIO_TX) {     /* the time-out timer, the battery or the link ended it */
		const char *w = s_rf->why();
		T.keyed = false;
		tx_fail(w && !same(w, "OK") ? w : "TX ENDED");
		return;
	}
	dt = now - T.last;
	if (!dt)
		return;
	T.last = now;
	if (dt > 1000u)
		dt = 1000u;
	if (T.st == TX_TEXT) {
		char next = T.text[T.ms.ch];

		before = T.ms.left;
		if (!T.ms.on && next && next != ' ' && !T.ready && before > dt && before <= dt + PREP_MS)
			if (!tx_prepare())
				return;
		e = MORSE_SendTick(&T.ms, (uint16_t)dt);
		over = dt > before ? (uint16_t)(dt - before) : 0;
		if (e == MORSE_ON && !tx_key(true))
			return;
		if (e == MORSE_OFF && !tx_key(false))
			return;
		if (e == MORSE_DONE) {
			if (T.final || !DASH_S[R.dash]) {
				tx_done();
				return;
			}
			T.st = TX_GAP;
			T.left = (uint16_t)(5u * dot);   /* with the three behind the letter: a word's gap */
		} else if (e != MORSE_NONE)      /* a late tick does not stretch the next element */
			T.ms.left = T.ms.left > over ? (uint16_t)(T.ms.left - over) : 0;
		return;
	}
	if (T.left > dt) {
		T.left = (uint16_t)(T.left - dt);
		if (T.st == TX_GAP && !T.ready && T.left <= PREP_MS)
			(void)tx_prepare();
		return;
	}
	if (T.st == TX_GAP) {
		if (tx_key(true)) {
			T.st = TX_DASH;
			T.left = (uint16_t)(DASH_S[R.dash] * 1000u);
		}
	} else if (tx_key(false))
		tx_done();
}

static void server_key(KEY_Code_t k)
{
	if (k != KEY_ACT_EXIT && k != KEY_ACT_MENU)
		return;
	if (T.bye || !T.had_id) {            /* the second time, or nothing was sent yet */
		server_end("STOPPED");
		return;
	}
	T.bye = true;
	if (T.st != TX_IDLE) {
		tx_off();
		(void)s_rf->session(true);
	}
	T.next = gAppsUptimeMs + 200u;
	s_draw = true;
}

/* only between transmissions and as one starts: drawing would shift the marks */
static void server_draw(bool full)
{
	char b[24], *o;
	uint32_t now = gAppsUptimeMs, gone = now - T.start, all = limit_ms();

	if (full) {
		Clear("PHARE", "SERVER");
		b[0] = LETTERS[R.letter];
		b[1] = 0;
		UI_PrintString(b, 8, 18, COLOR_ACCENT, COLOR_BG, 4);
	}
	put_freq(b, APP_Vfo()->freq);
	UI_PrintPadded(b, 44, 18, COLOR_TEXT, COLOR_BG, 13);
	UI_PrintPadded(R.call, 44, 30, COLOR_INFO, COLOR_BG, 13);
	UI_PrintPadded(R.high ? "HIGH POWER" : "LOW POWER", 44, 42, R.high ? COLOR_WARN : COLOR_DIM, COLOR_BG, 13);
	if (T.st != TX_IDLE)
		Print(4, T.with_id ? "ON AIR WITH CALL" : "ON AIR", COLOR_TX);
	else if (T.wait)
		Print(4, T.wait, COLOR_WARN);
	else {
		uint32_t s = (int32_t)(T.next - now) > 0 ? (T.next - now + 999u) / 1000u : 0;
		Put(PutInt(Put(b, "NEXT IN "), (int)s), " S");
		Print(4, b, COLOR_TEXT);
	}
	PutInt(Put(b, "SENT "), T.sent);
	Print(5, b, COLOR_DIM);
	o = Put(b, "ENDS IN ");
	put_time(o, gone < all ? (all - gone) / 1000u : 0);
	Print(6, b, COLOR_DIM);
	Print(9, T.bye ? "SIGNING OFF  EXIT CUT" : "EXIT STOPS", COLOR_DIM);
}

/* ------------------------------------------------------------------------------------------- COMPANION */
#define BARS 21
#define GRAPH_Y 76
#define GRAPH_H 26
static struct {
	MorseDec_t dec;
	uint32_t   last, heard_at;           /* the last mark that counted */
	uint16_t   floor, peak;              /* 8ths of an RSSI step (0.5 dB) */
	uint16_t   level;                    /* the marks now, 8ths; 0: nothing heard yet */
	uint16_t   best, run_best;
	uint16_t   past[2];
	uint16_t   wait_ms, ten_ms, on_ms, off_ms, run_ms, draw_ms;
	uint8_t    bar[BARS], bars;
	uint8_t    run_n;
	char       run_c, letter, cand;      /* the beacon's: a letter that stands alone */
	char       text[22];
	bool       key;
} H;

static void hunt_reset(bool all)         /* all: another frequency; else only the best and the bars */
{
	if (all) {
		memset(&H, 0, sizeof H);
		H.wait_ms = 150;                 /* the receiver settles */
		H.last = gAppsUptimeMs;
		MORSE_DecReset(&H.dec);
		H.dec.dot = MORSE_DotMs(R.wpm);
		H.dec.dash = (uint16_t)(3u * H.dec.dot);
	}
	H.best = 0;
	H.bars = 0;
	s_draw = true;
}

static void hunt_start(void)
{
	s_draw = true;
	APP_OwnSide();
	if (!s_rf || !s_rf->overlay(RF_OVERLAY_USB)) {
		s_why = s_rf ? s_rf->why() : "NEEDS NEWER SYSTEM";
		return;
	}
	save();
	s_why = 0;
	s_st = ST_HUNT;
	ptt(true);
	hunt_reset(true);
}

static void hunt_end(void)
{
	(void)s_rf->overlay(RF_OVERLAY_OFF);
	ptt(false);
	s_st = ST_SET;
	s_draw = true;
}

static int dbm(uint16_t level) { return level / 16 - 160; }

/* every 10 ms: is there a carrier, against the noise and, for a strong one, half way up to it: the reading takes some
 * ms to follow, and the marks keep their length that way */
static void hunt_level(void)
{
	uint16_t r = (uint16_t)(RADIO_Rssi() * 8u), on, off, half, was;

	if (!r)
		return;
	if (!H.floor)
		H.floor = H.peak = r;
	if (H.key) {
		if (r < H.floor)
			H.floor = r;
		if (H.on_ms >= 15000u)           /* not a mark: the place got noisier, or a carrier stays */
			H.floor = H.peak = r;
	} else if (r < H.floor)
		H.floor = (uint16_t)(H.floor - (H.floor - r + 7u) / 8u);
	else
		H.floor = (uint16_t)(H.floor + (r - H.floor + 32u) / 64u);
	if (r > H.peak)
		H.peak = r;
	else
		H.peak = (uint16_t)(H.peak - (H.peak - r + 63u) / 64u);
	half = (uint16_t)(H.peak > H.floor ? (H.peak - H.floor) / 2u : 0u);
	on = half > 96u ? half : 96u;        /* 6 dB over the noise at least */
	off = (uint16_t)(on - 32u);
	H.key = r >= H.floor + (H.key ? off : on);
	if (!H.key) {
		H.on_ms = 0;
		H.off_ms = H.off_ms < 60000u ? (uint16_t)(H.off_ms + 10u) : H.off_ms;
		return;
	}
	H.off_ms = 0;
	H.on_ms = (uint16_t)(H.on_ms + 10u);
	/* the reading of 20 ms ago: a mark's end is seen late, and what fell by then is not its level */
	was = H.past[0];
	H.past[0] = H.past[1];
	H.past[1] = r;
	if (H.on_ms < 70u)                   /* it is still rising */
		return;
	H.level = H.on_ms < 80u || !H.level ? was : (uint16_t)((H.level * 3u + was + 2u) / 4u);
	H.heard_at = gAppsUptimeMs;
	H.run_ms = H.run_ms < 60000u ? (uint16_t)(H.run_ms + 10u) : H.run_ms;
	if (H.level > H.run_best)
		H.run_best = H.level;
	if (H.level > H.best)
		H.best = H.level;
}

static uint8_t bar_of(uint16_t level, uint8_t full)      /* -130 to -40 dBm */
{
	int v = dbm(level) + 130;
	return (uint8_t)((v < 0 ? 0 : v > 90 ? 90 : v) * full / 90);
}

static void hunt_char(char c)
{
	if (c != ' ') {
		H.run_n = H.run_n < 200u ? (uint8_t)(H.run_n + 1u) : H.run_n;
		H.run_c = c;
	} else {
		if (H.run_n == 1u && H.run_c != 'E' && H.run_c != 'T' && H.run_c != '*') {
			if (!H.letter || H.run_c == H.cand)
				H.letter = H.run_c;      /* alone: the beacon's; a call sign is longer */
			H.cand = H.run_c;            /* another one counts the second time: a fade cuts a letter short */
		}
		H.run_n = 0;
	}
	for (unsigned i = 0; i < 20u; i++)
		H.text[i] = H.text[i + 1u] ? H.text[i + 1u] : ' ';
	H.text[20] = c;
}

static void hunt_draw(bool full)
{
	char b[24], *o;
	uint32_t ago = (gAppsUptimeMs - H.heard_at) / 1000u;
	bool     fresh = H.level && gAppsUptimeMs - H.heard_at < 1500u;
	uint8_t  w, m;

	if (full) {
		put_freq(b, APP_Vfo()->freq);
		Clear("PHARE", b);
	}
	b[0] = H.letter ? H.letter : '-';
	b[1] = 0;
	UI_PrintString(b, 4, 16, H.letter ? COLOR_ACCENT : COLOR_FAINT, COLOR_BG, 4);
	if (H.level)
		o = PutInt(b, dbm(H.level));
	else
		o = Put(b, "----");
	while (o < b + 4)
		*o++ = ' ';
	*o = 0;
	UI_PrintString(b, 36, 16, fresh ? COLOR_TEXT : COLOR_DIM, COLOR_BG, 3);
	UI_PrintString("DBM", 109, 30, COLOR_DIM, COLOR_BG, 1);
	o = b;
	if (H.level) {                       /* S9 = -93 dBm, 6 dB a step (IARU Region 1, over 30 MHz) */
		int d = dbm(H.level) + 93, s = d >= 0 ? 9 : 9 - (-d + 5) / 6;
		o = PutInt(Put(o, "S"), s < 0 ? 0 : s);
		if (d >= 10)
			o = PutInt(Put(o, "+"), d / 10 * 10);
	}
	*o = 0;
	UI_PrintPadded(b, 36, 42, COLOR_INFO, COLOR_BG, 6);
	b[0] = 0;
	if (H.best)
		PutInt(Put(b, "BEST "), dbm(H.best));
	UI_PrintPadded(b, 74, 42, COLOR_RX, COLOR_BG, 9);

	w = fresh ? bar_of(H.level, 124) : 0;
	m = H.best ? bar_of(H.best, 122) : 0;
	if (w)
		ST7735S_FillRect(2, 56, w, 10, COLOR_RX);
	if (w < 124u)
		ST7735S_FillRect((uint8_t)(2u + w), 56, (uint8_t)(124u - w), 10, COLOR_FAINT);
	if (H.best)
		ST7735S_FillRect((uint8_t)(2u + m), 56, 2, 10, COLOR_WARN);
	ST7735S_FillRect(0, 54, 128, 2, COLOR_BG);
	ST7735S_FillRect(0, 66, 128, 2, COLOR_BG);
	if (H.best) {
		ST7735S_FillRect((uint8_t)(2u + m), 54, 2, 2, COLOR_WARN);
		ST7735S_FillRect((uint8_t)(2u + m), 66, 2, 2, COLOR_WARN);
	}

	if (H.key)
		Print(8, "SIGNAL", COLOR_RX);
	else if (!H.level)
		Print(8, "LISTENING", COLOR_DIM);
	else {
		Put(PutInt(Put(b, "HEARD "), (int)(ago > 9999u ? 9999u : ago)), " S AGO");
		Print(8, b, COLOR_DIM);
	}
	Print(9, H.text[20] ? H.text : "", COLOR_TEXT);
}

static void hunt_bars(void)              /* one for each transmission, the newest at the right */
{
	for (int i = 0; i < BARS; i++) {
		int k = i - (BARS - H.bars);
		uint8_t h = k < 0 ? 0 : H.bar[k], x = (uint8_t)(1 + 6 * i);

		if (h < GRAPH_H)
			ST7735S_FillRect(x, GRAPH_Y, 5, (uint8_t)(GRAPH_H - h), COLOR_BG);
		if (h)
			ST7735S_FillRect(x, (uint8_t)(GRAPH_Y + GRAPH_H - h), 5, h, i == BARS - 1 ? COLOR_ACCENT : COLOR_DIM);
	}
}

static void hunt_run_end(void)           /* 1.5 s of quiet: the transmission is over */
{
	uint8_t h = bar_of(H.run_best, GRAPH_H);

	if (H.run_ms >= 100u && H.run_best) {
		if (H.bars == BARS) {
			for (unsigned i = 1; i < BARS; i++)
				H.bar[i - 1u] = H.bar[i];
			H.bars--;
		}
		H.bar[H.bars++] = h ? h : 1u;
		hunt_bars();
	}
	H.run_ms = H.run_best = 0;
	H.dec.hn = H.dec.hpos = 0;           /* the next one starts from the speed set here */
	H.dec.dot = MORSE_DotMs(R.wpm);
	H.dec.dash = (uint16_t)(3u * H.dec.dot);
}

static void hunt_tick(bool full)
{
	uint32_t now = gAppsUptimeMs, dt = now - H.last;
	bool was = H.key;
	char c;

	if (full || s_draw) {
		s_draw = false;
		hunt_draw(true);
		hunt_bars();
	}
	if (!dt)
		return;
	H.last = now;
	if (dt > 200u)
		dt = 200u;
	s_sec_ms = (uint16_t)(s_sec_ms + dt);
	if (s_sec_ms >= 1000u) {             /* the cable or an update may have taken it off */
		s_sec_ms = 0;
		(void)s_rf->overlay(RF_OVERLAY_USB);
	}
	if (H.wait_ms) {
		H.wait_ms = H.wait_ms > dt ? (uint16_t)(H.wait_ms - dt) : 0;
		return;
	}
	for (H.ten_ms = (uint16_t)(H.ten_ms + dt); H.ten_ms >= 10u; H.ten_ms = (uint16_t)(H.ten_ms - 10u))
		hunt_level();
	c = MORSE_DecTick(&H.dec, H.key, (uint16_t)dt);
	if (c)
		hunt_char(c);
	if (H.off_ms >= 1500u && (H.run_ms || H.dec.hn))
		hunt_run_end();
	H.draw_ms = (uint16_t)(H.draw_ms + dt);
	if (H.draw_ms >= 150u || c || was != H.key) {
		if (H.draw_ms >= 60u) {
			H.draw_ms = 0;
			hunt_draw(false);
		}
	}
}

static void hunt_key(KEY_Code_t k)
{
	if (k == KEY_ACT_EXIT)
		hunt_end();
	else if (k == KEY_ACT_UP || k == KEY_ACT_DOWN) {
		APP_Step(k == KEY_ACT_UP ? 1 : -1);
		hunt_reset(true);
	} else if (k == KEY_HASH)
		hunt_reset(false);
}

/* ------------------------------------------------------------------------------------------- settings */
enum { ROW_ROLE, ROW_FREQ, ROW_LETTER, ROW_CALL, ROW_EVERY, ROW_SPEED, ROW_DASH, ROW_POWER, ROW_LIMIT, ROW_START };
static const uint8_t ROWS_SERVER[] = { ROW_ROLE, ROW_FREQ, ROW_LETTER, ROW_CALL, ROW_EVERY, ROW_SPEED, ROW_DASH, ROW_POWER, ROW_LIMIT, ROW_START };
static const uint8_t ROWS_HUNT[]   = { ROW_ROLE, ROW_FREQ, ROW_SPEED, ROW_START };
static const char *const LABEL[]   = { "ROLE", "FREQ", "LETTER", "CALL", "PAUSE", "SPEED", "DASH", "POWER", "MAX TIME", "START" };

static unsigned rows(void) { return R.role == SERVER ? N(ROWS_SERVER) : N(ROWS_HUNT); }
static unsigned row_at(unsigned i) { return R.role == SERVER ? ROWS_SERVER[i] : ROWS_HUNT[i]; }

static uint8_t turn(uint8_t v, int d, unsigned n) { return (uint8_t)((v + n + (unsigned)d) % n); }

static void change(unsigned row, int d)
{
	switch (row) {
	case ROW_ROLE:   R.role ^= 1u; break;
	case ROW_FREQ:   APP_Step(d); return;
	case ROW_LETTER: R.letter = turn(R.letter, d, N(LETTERS) - 1u); break;
	case ROW_EVERY:  R.every = turn(R.every, d, N(EVERY_S)); break;
	case ROW_SPEED:  R.wpm = (uint8_t)(WPM_MIN + turn((uint8_t)(R.wpm - WPM_MIN), d, WPM_MAX - WPM_MIN + 1u)); break;
	case ROW_DASH:   R.dash = turn(R.dash, d, N(DASH_S)); break;
	case ROW_POWER:  R.high ^= 1u; break;
	case ROW_LIMIT:  R.limit = turn(R.limit, d, N(LIMIT_MIN)); break;
	default: return;
	}
	s_dirty = true;
}

static void typed_done(void)
{
	uint32_t khz = s_typed;

	for (unsigned i = s_typed_n; i < 6u; i++)
		khz *= 10u;
	s_typed_n = 0;
	s_why = APP_TuneFreq(khz * 100u) ? 0 : "NOT A FREQUENCY HERE";
}

static AppsResult_t set_key(KEY_Code_t k)
{
	unsigned row = row_at(s_sel);
	int d = KEY_Digit(k);

	s_draw = true;
	if (d >= 0) {
		if (row != ROW_FREQ)
			return APPS_STAY;
		s_why = 0;
		s_typed = s_typed_n ? s_typed * 10u + (uint32_t)d : (uint32_t)d;
		if (++s_typed_n == 6u)
			typed_done();
		return APPS_STAY;
	}
	if (s_typed_n) {
		if (k == KEY_ACT_MENU)
			typed_done();
		else
			s_typed_n = 0;
		return APPS_STAY;
	}
	if (k == KEY_ACT_EXIT)
		return APPS_EXIT;
	s_why = 0;
	if (k == KEY_ACT_UP || k == KEY_ACT_DOWN)
		s_sel = turn(s_sel, k == KEY_ACT_DOWN ? 1 : -1, rows());
	else if (k == KEY_STAR || k == KEY_HASH)
		change(row, k == KEY_HASH ? 1 : -1);
	else if (k == KEY_ACT_MENU) {
		if (row == ROW_START) {
			if (R.role == SERVER)
				server_start();
			else
				hunt_start();
		} else if (row == ROW_CALL) {
			memcpy(s_edit, R.call, sizeof s_edit);
			TEXT_Start(&s_te, s_edit, CALL_MAX, TEXT_NAME);
			s_st = ST_TYPE;
		} else
			change(row, 1);
	}
	return APPS_STAY;
}

static void type_key(KEY_Code_t k)
{
	TextResult_t r = TEXT_Key(&s_te, k, gAppsUptimeMs);
	char *o = R.call;

	s_draw = true;
	if (r == TEXT_EDITING)
		return;
	s_st = ST_SET;
	if (r != TEXT_DONE)
		return;
	for (const char *p = s_edit; *p; p++)    /* what a call sign has */
		if ((*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '/')
			*o++ = *p;
	*o = 0;
	s_dirty = true;
}

static void set_draw(void)
{
	char b[24], v[16], *o;

	Clear("PHARE", s_st == ST_TYPE ? TEXT_ModeName(&s_te) : "* # SET");
	for (unsigned i = 0; i < rows(); i++) {
		unsigned row = row_at(i);
		bool on = i == s_sel;

		v[0] = 0;
		switch (row) {
		case ROW_ROLE:   Put(v, R.role == SERVER ? "SERVER" : "COMPANION"); break;
		case ROW_FREQ:
			if (on && s_typed_n) {
				uint32_t t = s_typed;
				for (unsigned n = 0; n < 7u; n++)
					v[n] = n == 3u ? '.' : '_';
				v[7] = 0;
				for (int n = s_typed_n - 1; n >= 0; n--, t /= 10u)
					v[n < 3 ? n : n + 1] = (char)('0' + t % 10u);
			} else
				put_freq(v, APP_Vfo()->freq);
			break;
		case ROW_LETTER: v[0] = LETTERS[R.letter]; v[1] = 0; break;
		case ROW_CALL:
			if (s_st == ST_TYPE)
				TEXT_Line(&s_te, v, CALL_MAX + 1u);
			else
				Put(v, R.call[0] ? R.call : "NOT SET");
			break;
		case ROW_EVERY:  Put(PutInt(v, EVERY_S[R.every]), " S"); break;
		case ROW_SPEED:  Put(PutInt(v, R.wpm), " WPM"); break;
		case ROW_DASH:   if (DASH_S[R.dash]) Put(PutInt(v, DASH_S[R.dash]), " S"); else Put(v, "OFF"); break;
		case ROW_POWER:  Put(v, R.high ? "HIGH" : "LOW"); break;
		case ROW_LIMIT:  Put(PutInt(v, LIMIT_MIN[R.limit]), " MIN"); break;
		default:         Put(v, on ? "MENU" : ""); break;
		}
		if (row == ROW_START && s_why) {
			Print((int)i, s_why, COLOR_WARN);
			continue;
		}
		o = Put(Put(b, on ? ">" : " "), LABEL[row]);
		while (o < b + 10)
			*o++ = ' ';
		Put(o, v);
		Print((int)i, b, on ? COLOR_ACCENT : row == ROW_CALL && !R.call[0] ? COLOR_WARN : COLOR_TEXT);
	}
}

/* ------------------------------------------------------------------------------------------- the app */
static void enter(void)
{
	const RfFeature_t *rf = (const RfFeature_t *)SYS_Feature(SYS_FEATURE_RF, RF_FEATURE_REV);

	s_rf = rf && rf->size >= offsetof(RfFeature_t, why) + sizeof rf->why ? rf : 0;
	s_in = (const InputFeature_t *)SYS_Feature(SYS_FEATURE_INPUT, INPUT_FEATURE_REV);
	s_store = (const StorageFeature_t *)SYS_Feature(SYS_FEATURE_STORE, 1);
	load();
	s_st = ST_SET;
	s_sel = 0;
	s_typed_n = 0;
	s_why = 0;
	s_ptt = s_dirty = false;
	s_draw = true;
}

static void leave(void)
{
	if (s_st == ST_SERVER)
		server_end(0);
	else if (s_st == ST_HUNT)
		hunt_end();
	else if (s_st == ST_TYPE)
		TEXT_End();
	s_st = ST_SET;
	save();
}

static AppsResult_t key(KEY_Code_t k)
{
	switch (s_st) {
	case ST_TYPE:   type_key(k); return APPS_STAY;
	case ST_SERVER: server_key(k); return APPS_STAY;
	case ST_HUNT:   hunt_key(k); return APPS_STAY;
	default:        return set_key(k);
	}
}

static AppsResult_t tick(bool full)
{
	uint8_t was = s_st;

	if (s_st == ST_SERVER) {
		server_tick();
		if (s_st != was)
			full = true;
		else {
			if (T.st == TX_IDLE && (s_sec_ms = (uint16_t)(s_sec_ms + APP_TICK_MS)) >= 1000u) {
				s_sec_ms = 0;
				(void)s_rf->session(true);   /* an update or the cable may have ended it */
				s_draw = true;
			}
			if (full || (s_draw && !T.keyed)) {
				server_draw(full || !T.shown);
				T.shown = true;
				s_draw = false;
			}
			return APPS_STAY;
		}
	}
	if (s_st == ST_HUNT) {
		hunt_tick(full);
		return APPS_STAY;
	}
	if (s_dirty && s_st == ST_SET && (s_save_ms = (uint16_t)(s_save_ms + APP_TICK_MS)) >= 1000u) {
		s_save_ms = 0;
		save();
	}
	if (full || s_draw) {
		s_draw = false;
		set_draw();
	}
	return APPS_STAY;
}

static bool busy(void) { return s_st == ST_SERVER || s_st == ST_HUNT; }   /* dual watch waits */

USER_APP_FULL("PHARE", enter, key, tick, leave, false, false,
	"UP/DN  ROW OR TUNE\n"
	"* #  CHANGE\n"
	"#  CLEAR BEST\n"
	"MENU  NEXT OR START\n"
	"0-9  TYPE FREQ\n"
	"EXIT  STOP OR LEAVE\n"
	"SERVER SENDS A CW\nLETTER AND SIGNS IT\n"
	"COMPANION READS IT\nAND SHOWS ITS LEVEL\n"
	"SAME SPEED ON BOTH", busy);
