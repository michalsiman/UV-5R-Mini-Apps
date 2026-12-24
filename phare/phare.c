/* Open-UV5R-Mini: PHARE (a lighthouse), a small fox hunt for two radios, or radio orienteering (ARDF) for more.
 *
 * SERVER hides: it sends one Morse letter over and over on the selected side's frequency (simplex, a channel's shift is
 * not used), as a real CW carrier keyed on and off, and after it a long dash if wanted, so there is time to turn an
 * antenna. COMPANION hunts: it hears the carrier as a 700 Hz tone, reads the letter from the signal strength and shows
 * how strong the marks are (the gaps do not count). The direction comes from a directional antenna: turn it, compare.
 *
 * MODE says what a SERVER is: SINGLE one letter with a pause; RACE one of 2 to 5 foxes on one frequency, MOE, MOI, MOS,
 * MOH, MO5, each in its own slot in turn; FINISH the beacon at the finish, MO, on a frequency of its own. The foxes keep
 * step by their own clocks: START on all of them together, then * and # move a clock by a second until the screens
 * agree. A slot ends 3 s early, which covers the rest. DELAY gives time to hide them. A COMPANION in RACE takes the
 * step from what it hears: a fox after a silence is a slot's start.
 *
 * The carrier is keyed, not a tone on FM, because the receive side can read it: the signal strength (REG_67) follows a
 * keyed carrier within about 10 ms, while no register is known to follow a tone. An ordinary FM radio hears the noise
 * go quiet and no tone.
 *
 * What SERVER never does:
 *  - go on longer than MAX TIME, 3 hours at most: it signs off before the end and the carrier is cut at the limit in any
 *    case. Only a person starts it again.
 *  - send without a call sign. "DE CALL" goes out first, at least every 10 minutes, and at the end.
 *  - go on after EXIT, a call, the power switch or a low battery: leave() ends it, it has no background.
 *  - go on the air past the radio's own checks (TX LOCK, calibration, key lock, busy lock): the guarded RF table asks
 *    them before every mark. With POWER HIGH the pause is at least twice as long as what was sent, against heat.
 *
 * Keys, settings: UP / DOWN the row, * and # change it, MENU the next value (CALL: type it, START: go), digits a
 * frequency on FREQ (6, MHz and kHz). SERVER: MENU or EXIT signs off, again: off at once; RACE: * and # the clock. COMPANION: UP / DOWN tune,
 * 1 to 5 a fox found (RACE), # clears the best level and the bars, EXIT back.
 *
 * Mistakes: https://github.com/michalsiman/UV-5R-Mini-Apps/issues */
#include "app/userapp.h"
#include "app/rf.h"
#include "radio/morse.h"

#define APP_VERSION "1.1"
#define APP_AUTHOR  "@michalsiman"
#define APP_SYSTEM  "1.0.25"
#define APP_RF      "TX"                 /* the app image must declare guarded RF */
#define APP_WARN    "SERVER transmits by itself, up to 3 hours. Licence and call sign needed. Try it into a dummy load first."

/* ---- settings */
#define KEY_REC  0x32454850u             /* "PHE2" */
#define CALL_MAX 10u
typedef struct {
	uint8_t role, letter, every, wpm, dash, high, limit;
	uint8_t mode, fox, foxes, slot, delay;   /* fox: 0 is MOE; foxes: how many take turns */
	char    call[CALL_MAX + 2u];
} Rec_t;
enum { SERVER, COMPANION };
enum { SINGLE, RACE, FINISH, MODES };
#define FOXES 5u

/* no E and T: one dot or one dash is what noise makes, COMPANION does not take them for a beacon */
static const char    LETTERS[] = "ABCDFGHIJKLMNOPQRSUVWXYZ";
static const uint8_t EVERY_S[] = { 5, 10, 15, 20, 30, 45, 60 };
static const uint8_t DASH_S[]  = { 0, 2, 3, 5 };       /* over 1.5 s: the decoder drops it, it is not a T */
static const uint8_t LIMIT_MIN[] = { 15, 30, 60, 90, 120, 180 };
static const uint8_t SLOT_S[]  = { 20, 30, 60 };
static const uint8_t DELAY_MIN[] = { 0, 1, 5, 10, 15, 30, 45, 60 };
static const char    FOX[]     = "EISH5";              /* after MO: one dot to five */
#define N(a) (sizeof (a) / sizeof (a)[0])
#define WPM_MIN 8u
#define WPM_MAX 15u
#define LIMIT_MAX_MS (180u * 60000u)     /* 3 hours, whatever a table or a record says */
#define ID_MS        (7u * 60000u)       /* a call sign when the last is this old: the next chance is under 2 min away */
#define ID_MAX_MS    (10u * 60000u)
#define GUARD_MS     3000u               /* a slot ends this much early: the foxes' clocks differ */
#define FINISH_MS    3000u               /* between two MO */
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
	R.foxes = FOXES;
	R.slot = 2;
	if (!s_store || s_store->load(KEY_REC, &r, sizeof r) != sizeof r)
		return;
	if (r.role > COMPANION || r.letter >= N(LETTERS) - 1u || r.every >= N(EVERY_S) || r.wpm < WPM_MIN || r.wpm > WPM_MAX ||
	    r.dash >= N(DASH_S) || r.high > 1u || r.limit >= N(LIMIT_MIN) || r.mode >= MODES || r.foxes < 2u || r.foxes > FOXES ||
	    r.fox >= r.foxes || r.slot >= N(SLOT_S) || r.delay >= N(DELAY_MIN))
		return;
	r.call[CALL_MAX] = 0;
	R = r;
}

/* ------------------------------------------------------------------------------------------- SERVER */
enum { TX_IDLE, TX_TEXT, TX_GAP, TX_DASH };
static struct {
	MorseSend_t ms;
	char        text[CALL_MAX + 8u];     /* "DE OK1ABC/P MOE" */
	uint32_t    start, last, next, id_at, tx_at;   /* start: MAX TIME counts from here, after DELAY */
	uint32_t    sync, done;              /* RACE: when the first slot begins; the slot already used, + 1 */
	uint16_t    left;                    /* TX_GAP, TX_DASH */
	uint16_t    sent;
	uint8_t     h, st;
	bool        keyed, ready, with_id, had_id, bye, final, aired;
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

static uint32_t slot_ms(void) { return SLOT_S[R.slot] * 1000u; }
static uint32_t cycle_ms(void) { return slot_ms() * R.foxes; }

/* how long a text takes, the gap to a next word in it */
static uint32_t text_ms(const char *t)
{
	MorseSend_t m;                       /* the sender itself, run through at once */
	uint32_t n = 4u * MORSE_DotMs(R.wpm);

	MORSE_SendStart(&m, t, R.wpm, 0);
	while (MORSE_SendTick(&m, 60000u) != MORSE_DONE)
		n += m.left;
	return n;
}

/* what goes out next: the call sign, the fox, both */
static void tx_text(bool id, bool code)
{
	char *o = T.text;

	if (id)
		o = Put(Put(o, "DE "), R.call);
	if (id && code)
		*o++ = ' ';
	if (code && R.mode == SINGLE)
		*o++ = LETTERS[R.letter];
	else if (code) {
		o = Put(o, "MO");
		if (R.mode == RACE)
			*o++ = FOX[R.fox];
	}
	*o = 0;
}

/* RACE: the next text of this slot, false: nothing more fits. The last slot before MAX TIME ends with the call sign */
static bool race_text(uint32_t now, bool first)
{
	uint32_t in = (now - T.sync) % slot_ms(), left = slot_ms() - GUARD_MS, code, id;
	bool last = now - in + cycle_ms() + slot_ms() - T.start > limit_ms();

	left = left > in ? left - in : 0;
	tx_text(true, false);
	id = text_ms(T.text);
	tx_text(false, true);
	code = text_ms(T.text);
	T.final = false;
	if (first && !last && (!T.had_id || now - T.id_at + cycle_ms() + slot_ms() >= ID_MAX_MS)) {
		T.with_id = true;
		tx_text(true, true);
		return left >= id + code;
	}
	if (last && left < code + id) {
		T.final = T.with_id = true;
		tx_text(true, false);
		return true;
	}
	return left >= code;
}

static void tx_begin(void)
{
	uint32_t now = gAppsUptimeMs;

	T.with_id = false;
	if (R.mode == RACE && !T.bye) {
		if (!race_text(now, true)) {
			T.done = (now - T.sync) / slot_ms() + 1u;
			return;
		}
	} else {
		T.final = T.bye;
		T.with_id = T.final || !T.had_id || now - T.id_at >= ID_MS;
		tx_text(T.with_id, !T.final);
	}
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
	uint32_t now = gAppsUptimeMs, on = now - T.tx_at, pause = R.mode == FINISH ? FINISH_MS : EVERY_S[R.every] * 1000u;

	tx_off();
	(void)s_rf->session(true);           /* release() ended it: it keeps the radio awake in the pause */
	if (T.with_id) {
		T.had_id = true;
		T.id_at = T.tx_at;
	}
	if (T.final) {
		server_end(T.bye && now - T.start + SIGNOFF_MS < limit_ms() ? "STOPPED" : "TIME UP");
		return;
	}
	T.sent++;
	T.done = (now - T.sync) / slot_ms() + 1u;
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
	if (R.mode == RACE) {
		uint32_t need;
		tx_text(true, true);
		need = text_ms(T.text);
		if (need + GUARD_MS + 500u > slot_ms()) {
			s_why = "LONGER SLOT OR FASTER";
			return;
		}
	}
	save();
	memset(&T, 0, sizeof T);
	T.sync = T.next = gAppsUptimeMs + DELAY_MIN[R.delay] * 60000u;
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

	if (!T.aired) {                      /* DELAY: not a sound until then */
		if ((int32_t)(now - T.sync) < 0)
			return;
		T.aired = true;
		T.start = now;
	}
	if (now - T.start >= limit_ms()) {   /* whatever it is doing */
		server_end("TIME UP");
		return;
	}
	if (T.st == TX_IDLE) {
		if (R.mode == RACE && !T.bye) {
			uint32_t slot;
			if ((int32_t)(now - T.sync) < 0)     /* the clock was put back */
				return;
			slot = (now - T.sync) / slot_ms();
			if (slot % R.foxes == R.fox && T.done != slot + 1u && (int32_t)(now - T.next) >= 0)
				tx_begin();
			return;
		}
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
		if (e == MORSE_DONE && R.mode == RACE && !T.final) {
			if (T.with_id) {
				T.had_id = true;
				T.id_at = T.tx_at;
				T.with_id = false;
			}
			if (race_text(now, false))       /* again, a word's gap on */
				MORSE_SendStart(&T.ms, T.text, R.wpm, (uint16_t)(4u * dot));
			else
				tx_done();
			return;
		}
		if (e == MORSE_DONE) {
			if (T.final || R.mode != SINGLE || !DASH_S[R.dash]) {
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
	if (R.mode == RACE && !T.bye && T.st == TX_IDLE && (k == KEY_STAR || k == KEY_HASH)) {
		T.sync += k == KEY_STAR ? 1000u : (uint32_t)-1000;   /* the slots only, MAX TIME stays */
		s_draw = true;
		return;
	}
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
		b[0] = R.mode == RACE ? (char)('1' + R.fox) : R.mode == FINISH ? 'M' : LETTERS[R.letter];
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
	else if (!T.aired) {
		put_time(Put(b, "STARTS IN "), (int32_t)(T.sync - now) > 0 ? (T.sync - now + 999u) / 1000u : 0);
		Print(4, b, COLOR_WARN);
	} else {
		uint32_t s = (int32_t)(T.next - now) > 0 ? (T.next - now + 999u) / 1000u : 0;
		if (R.mode == RACE && !T.bye) {
			uint32_t at = R.fox * slot_ms(), in = (now - T.sync) % cycle_ms();
			s = ((at > in ? at - in : at + cycle_ms() - in) + 999u) / 1000u;
		}
		Put(PutInt(Put(b, "NEXT IN "), (int)s), " S");
		Print(4, b, COLOR_TEXT);
	}
	PutInt(Put(b, "SENT "), T.sent);
	Print(5, b, COLOR_DIM);
	o = Put(b, "ENDS IN ");
	put_time(o, !T.aired ? all / 1000u : gone < all ? (all - gone) / 1000u : 0);
	Print(6, b, COLOR_DIM);
	if (R.mode == RACE) {                /* the same on every fox: the slot now and the seconds in it */
		uint32_t in = (now - T.sync) % cycle_ms();
		if (T.aired && (int32_t)(now - T.sync) >= 0)
			PutInt(Put(PutInt(Put(b, "SLOT "), (int)(in / slot_ms() + 1u)), "  SEC "), (int)(in % slot_ms() / 1000u));
		else
			Put(b, "* # CLOCK 1 S");
		Print(7, b, COLOR_INFO);
	}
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
	char       word[4];                  /* the word being heard */
	uint32_t   from;                     /* RACE: when this transmission began, after a silence */
	uint16_t   quiet_ms;
	int8_t     cur, maybe;               /* RACE: the fox heard + 1, 6 MO, 0 none yet; read once */
	bool       key, slot_start;
} H;
static struct {                              /* RACE: kept over a retune and EXIT, until the app closes */
	uint32_t sync;
	uint16_t best[FOXES];
	uint8_t  found;                      /* a bit each */
	bool     synced;
} C;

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

static void race_best(void)
{
	if (H.cur >= 1 && H.cur <= (int)FOXES && H.run_best > C.best[H.cur - 1])
		C.best[H.cur - 1] = H.run_best;
}

/* a whole word: MO and a fox's letter, or MO alone. It counts read twice in one transmission, or once if it is that
 * fox's turn: a fade makes an S an I */
static void race_word(void)
{
	int8_t k = 0;
	uint32_t slot = slot_ms();

	if (H.word[0] != 'M' || H.word[1] != 'O')
		return;
	if (H.run_n == 2u)
		k = FOXES + 1;
	else if (H.run_n == 3u)
		for (unsigned i = 0; i < R.foxes; i++)
			if (H.word[2] == FOX[i])
				k = (int8_t)(i + 1u);
	if (!k)
		return;
	if (k != H.maybe && !(C.synced && k <= (int)FOXES && (H.from + slot / 2u - C.sync) % cycle_ms() / slot == (uint32_t)(k - 1))) {
		H.maybe = k;
		return;
	}
	H.maybe = H.cur = k;
	if (k <= (int)FOXES && H.slot_start) {
		C.sync = H.from - (uint32_t)(k - 1) * slot - 60u;
		C.synced = true;
	}
	race_best();
}

static void hunt_char(char c)
{
	if (c != ' ') {
		if (H.run_n < 3u)
			H.word[H.run_n] = c;
		H.run_n = H.run_n < 200u ? (uint8_t)(H.run_n + 1u) : H.run_n;
		H.run_c = c;
	} else {
		if (R.mode == RACE)
			race_word();
		else if (H.run_n == 1u && H.run_c != 'E' && H.run_c != 'T' && H.run_c != '*') {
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

/* "1 -87  2*-101 3 ----": the best of each fox, * found; whose turn it is */
static void race_draw(void)
{
	char b[24], *o = b;

	for (unsigned i = 0; i < R.foxes; i++) {
		char *e = o + 7;
		*o++ = (char)('1' + i);
		*o++ = (C.found >> i & 1u) ? '*' : ' ';
		o = C.best[i] ? PutInt(o, dbm(C.best[i])) : Put(o, "---");
		while (o < e)
			*o++ = ' ';
		*o = 0;
		if (i == 2u || i + 1u == R.foxes) {
			Print(i < 3u ? 5 : 6, b, COLOR_INFO);
			o = b;
		}
	}
	if (C.synced) {
		uint32_t in = (gAppsUptimeMs - C.sync) % cycle_ms(), slot = in / slot_ms();
		o = PutInt(Put(b, "TURN "), (int)slot + 1);
		o = PutInt(Put(o, " THEN "), (int)((slot + 1u) % R.foxes) + 1);
		Put(PutInt(Put(o, " IN "), (int)((slot_ms() - in % slot_ms() + 999u) / 1000u)), "S");
	} else
		Put(b, "WAITING FOR A FOX");
	Print(7, b, C.synced ? COLOR_TEXT : COLOR_DIM);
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
	if (R.mode == RACE)
		b[0] = H.cur > (int)FOXES ? 'M' : H.cur ? (char)('0' + H.cur) : '-';
	else
		b[0] = H.letter ? H.letter : '-';
	b[1] = 0;
	UI_PrintString(b, 4, 16, b[0] != '-' ? COLOR_ACCENT : COLOR_FAINT, COLOR_BG, 4);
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

	if (R.mode == RACE)
		race_draw();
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
	if (R.mode == RACE)                  /* the foxes' table is there */
		return;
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
	race_best();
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
	if (H.key && !was) {
		if (H.quiet_ms >= 2200u) {       /* longer than any gap in a slot: another slot, or another fox */
			H.slot_start = true;
			H.from = now;
			H.cur = H.maybe = 0;
		}
		H.quiet_ms = 0;
	} else if (!H.key && H.quiet_ms < 60000u)
		H.quiet_ms = (uint16_t)(H.quiet_ms + dt);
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
	} else if (k == KEY_HASH) {
		hunt_reset(false);
		memset(C.best, 0, sizeof C.best);
		H.run_best = 0;
	} else if (R.mode == RACE && KEY_Digit(k) >= 1 && KEY_Digit(k) <= (int)R.foxes) {
		C.found ^= (uint8_t)(1u << (KEY_Digit(k) - 1));
		s_draw = true;
	}
}

/* ------------------------------------------------------------------------------------------- settings */
enum { ROW_ROLE, ROW_MODE, ROW_FREQ, ROW_LETTER, ROW_FOX, ROW_FOXES, ROW_SLOT, ROW_CALL, ROW_EVERY, ROW_SPEED, ROW_DASH, ROW_POWER,
       ROW_DELAY, ROW_LIMIT, ROW_START, ROWS };
static const char *const LABEL[ROWS] = { "ROLE", "MODE", "FREQ", "LETTER", "FOX", "FOXES", "SLOT", "CALL", "PAUSE", "SPEED", "DASH", "POWER",
       "DELAY", "MAX TIME", "START" };
#define B(r) (1u << (r))
#define ALWAYS (B(ROW_ROLE) | B(ROW_MODE) | B(ROW_FREQ) | B(ROW_SPEED) | B(ROW_START))
#define SENDS  (ALWAYS | B(ROW_CALL) | B(ROW_POWER) | B(ROW_DELAY) | B(ROW_LIMIT))
static const uint16_t SHOWN[2][MODES] = {
	{ SENDS | B(ROW_LETTER) | B(ROW_EVERY) | B(ROW_DASH), SENDS | B(ROW_FOX) | B(ROW_FOXES) | B(ROW_SLOT), SENDS },
	{ ALWAYS, ALWAYS | B(ROW_FOXES) | B(ROW_SLOT), ALWAYS },
};
static uint8_t s_top;                    /* the first row on the screen, of LINES */
#define LINES 10u

static unsigned row_at(unsigned i)       /* the i-th row shown now; ROWS: there is none */
{
	for (unsigned r = 0; r < ROWS; r++)
		if ((SHOWN[R.role][R.mode] >> r & 1u) && !i--)
			return r;
	return ROWS;
}

static unsigned rows(void)
{
	unsigned n = 0;
	while (row_at(n) < ROWS)
		n++;
	return n;
}

static uint8_t turn(uint8_t v, int d, unsigned n) { return (uint8_t)((v + n + (unsigned)d) % n); }

static void change(unsigned row, int d)
{
	switch (row) {
	case ROW_ROLE:
		R.role ^= 1u;
		if (R.role == COMPANION && R.mode == FINISH)
			R.mode = RACE;               /* it hears MO there too */
		break;
	case ROW_MODE:   R.mode = turn(R.mode, d, R.role == COMPANION ? 2u : MODES); break;
	case ROW_FOX:    R.fox = turn(R.fox, d, R.foxes); break;
	case ROW_FOXES:
		R.foxes = (uint8_t)(2u + turn((uint8_t)(R.foxes - 2u), d, FOXES - 1u));
		R.fox = R.fox < R.foxes ? R.fox : (uint8_t)(R.foxes - 1u);
		C.synced = false;
		break;
	case ROW_SLOT:   R.slot = turn(R.slot, d, N(SLOT_S)); C.synced = false; break;
	case ROW_DELAY:  R.delay = turn(R.delay, d, N(DELAY_MIN)); break;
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
	if (s_sel < s_top)
		s_top = s_sel;
	if (s_sel >= s_top + LINES)
		s_top = (uint8_t)(s_sel - LINES + 1u);
	if (s_why && rows() > LINES)
		s_top = (uint8_t)(rows() - LINES);   /* it is said on the START row */
	if (s_top + LINES > rows())
		s_top = rows() > LINES ? (uint8_t)(rows() - LINES) : 0;
	for (unsigned i = s_top; i < rows() && i < s_top + LINES; i++) {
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
		case ROW_MODE:   Put(v, R.mode == RACE ? "RACE" : R.mode == FINISH ? "FINISH MO" : "SINGLE"); break;
		case ROW_FOX:    o = Put(PutInt(v, R.fox + 1), " MO"); *o++ = FOX[R.fox]; *o = 0; break;
		case ROW_FOXES:  PutInt(v, R.foxes); break;
		case ROW_SLOT:   Put(PutInt(v, SLOT_S[R.slot]), " S"); break;
		case ROW_DELAY:  if (R.delay) Put(PutInt(v, DELAY_MIN[R.delay]), " MIN"); else Put(v, "OFF"); break;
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
			Print((int)(i - s_top), s_why, COLOR_WARN);
			continue;
		}
		o = Put(Put(b, on ? ">" : " "), LABEL[row]);
		while (o < b + 10)
			*o++ = ' ';
		Put(o, v);
		Print((int)(i - s_top), b, on ? COLOR_ACCENT : row == ROW_CALL && !R.call[0] ? COLOR_WARN : COLOR_TEXT);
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
	s_sel = s_top = 0;
	memset(&C, 0, sizeof C);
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
	"1-5  FOX FOUND\n"
	"MENU  NEXT OR START\n"
	"0-9  TYPE FREQ\n"
	"EXIT  STOP OR LEAVE\n"
	"SERVER SENDS A CW\nLETTER AND SIGNS IT\n"
	"COMPANION READS IT\nAND SHOWS ITS LEVEL\n"
	"SAME SPEED, FOXES\nAND SLOT ON ALL\n"
	"RACE: START ALL AT\nONCE, * # THE CLOCK", busy);
