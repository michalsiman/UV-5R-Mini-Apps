/* Open-UV5R-Mini: LOCKEE, a radio locked to a few channels, for children, a company or an event: whoever holds it can
 * only step through the channels its owner chose, transmit, turn the volume knob and turn it off and on.
 *
 * It is a home screen (APP_HOME, docs/HOME-APPS.md): set as HOME APP it opens at power-on and never leaves by itself.
 * No VFO, no A/B, no dual watch (an app with the receiver to itself: dual watch waits while it is open), no menu.
 * The owner's PIN (4 digits, MENU on the main screen) opens its settings: the first and the last channel, a new PIN,
 * and the radio's own menu (leaving that menu comes back here, locked).
 *
 * It guards against fingers, not against someone who knows the radio: EXIT held at power-on starts the normal screen
 * for that run, and the web page and CHIRP can program the radio over the cable as before.
 *
 * Keys: UP / DOWN the next channel in the range (empty memories skipped), PTT transmits on the channel shown, MENU
 * asks for the PIN; the volume is the knob's. The radio's own key lock (* held) works as everywhere: only PTT
 * then. In the settings UP / DOWN choose, digits type a channel, MENU changes, EXIT locks; ABOUT there (the
 * owner's only) says how it behaves, what to do with a forgotten PIN, and its limits. Wrong PIN three times: a
 * minute's wait. The settings lock themselves after a minute alone. */
#include "app/userapp.h"
#include "app/app.h"
#include "app/keys.h"
#include "app/appdata.h"
#include "module/feature.h"
#include "radio/radio.h"
#include "driver/st7735s.h"
#include "ui/helper.h"
#include "ui/screen_apps.h"

#define APP_HOME    1
#define APP_VERSION "1.1"
#define APP_AUTHOR  "@michalsiman"
#define APP_SYSTEM  "1.0.26"
#define APP_WARN    "Guards against fingers only: EXIT held at power-on starts the normal screen. Keep the PIN."

#define CHAR_W 6                         /* a letter of UI_PrintString at size 1 */

/* ---- what is kept: the PIN, the range of channels (0-based) */
#define KEY_REC 0x4C4B4531u              /* "LKE1" */
typedef struct {
	uint8_t  pin[4];                     /* digits */
	uint16_t first, last;
	uint8_t  spare[2];
} Rec_t;

static const StorageFeature_t *s_store;
static Rec_t s_rec;
static bool  s_dirty;

enum { ST_MAIN, ST_PIN, ST_ADMIN, ST_NEWPIN, ST_AGAIN, ST_ABOUT };
static int      s_st;
static uint8_t  s_in[4], s_in_n;         /* the digits typed */
static uint8_t  s_new[4];                /* a new PIN, until it is typed again */
static uint8_t  s_wrong;                 /* wrong PINs in a row */
static uint32_t s_wait_ms;               /* after three: no PIN until this is 0 */
static uint32_t s_idle_ms;               /* since the last key, in the PIN and the settings */
static uint16_t s_look_ms, s_save_ms;
static bool     s_have;                  /* a PIN was chosen: the app is locked */
static int      s_sel, s_num, s_num_n;   /* the settings' row; a channel number being typed */
static int      s_state = -1;            /* receiving / sending, as drawn */
static bool     s_full, s_draw, s_none;  /* s_none: no channel in the range has anything in it */
static char     s_big[14], s_small[22];

static void copy(char *d, const char *s, unsigned n)
{
	while (n-- > 1 && *s)
		*d++ = *s++;
	*d = 0;
}

static unsigned len(const char *s)
{
	unsigned n = 0;

	while (s[n])
		n++;
	return n;
}

static bool same(const char *a, const char *b)
{
	while (*a && *a == *b)
		a++, b++;
	return *a == *b;
}

/* "007" */
static char *put3(char *o, int v)
{
	o[0] = (char)('0' + v / 100 % 10);
	o[1] = (char)('0' + v / 10 % 10);
	o[2] = (char)('0' + v % 10);
	o[3] = 0;
	return o + 3;
}

/* ---- drawing: each line has a slot that remembers where it was, so a new text clears only what the old one covered */
enum { SLOT_NAME, SLOT_SMALL, SLOT_STATE, SLOT_NOTE, SLOTS };
typedef struct { int x, y, w, h; } Spot_t;
static Spot_t s_old[SLOTS];

static void wipe(const char *title)
{
	ST7735S_FillRect(0, 0, 128, 128, COLOR_BG);
	UI_TitleBar(title, "");
	for (int i = 0; i < SLOTS; i++)
		s_old[i].w = 0;
}

/* centered, as large as the width lets it be (most at most); "" clears the slot */
static void line(const char *t, int y, int most, uint16_t color, int slot)
{
	int n = (int)len(t), size = most, x = 0, w = 0, h = 8;
	Spot_t o = s_old[slot];

	if (n) {
		while (size > 1 && n * CHAR_W * size > 128)
			size--;
		w = n * CHAR_W * size;
		x = (128 - w) / 2;
		h = 8 * size;
	}
	if (o.w && (o.y != y || o.h != h || !n)) {
		ST7735S_FillRect((uint8_t)o.x, (uint8_t)o.y, (uint8_t)o.w, (uint8_t)o.h, COLOR_BG);
		o.w = 0;
	}
	if (n)
		UI_PrintString(t, (uint8_t)x, (uint8_t)y, color, COLOR_BG, (uint8_t)size);
	if (o.w && o.x < x)
		ST7735S_FillRect((uint8_t)o.x, (uint8_t)y, (uint8_t)(x - o.x), (uint8_t)h, COLOR_BG);
	if (o.w && o.x + o.w > x + w)
		ST7735S_FillRect((uint8_t)(x + w), (uint8_t)y, (uint8_t)(o.x + o.w - x - w), (uint8_t)h, COLOR_BG);
	s_old[slot].x = x;
	s_old[slot].y = y;
	s_old[slot].w = w;
	s_old[slot].h = h;
}

/* ---- keeping it */
static void save(void)
{
	s_dirty = !s_store || s_store->save(KEY_REC, &s_rec, sizeof s_rec) != sizeof s_rec;
	if (!s_store)
		s_dirty = false;                 /* an older system: it lasts until the radio is turned off */
}

static bool load(void)
{
	if (s_store && s_store->load(KEY_REC, &s_rec, sizeof s_rec) == sizeof s_rec && s_rec.first <= s_rec.last
	    && s_rec.last < CHANNEL_COUNT && s_rec.pin[0] <= 9 && s_rec.pin[1] <= 9 && s_rec.pin[2] <= 9 && s_rec.pin[3] <= 9)
		return true;
	s_rec.first = 0;                     /* PMR446's 16 channels in memories 1 to 16 is the usual case */
	s_rec.last = 15;
	return false;
}

/* ---- the channel: always a memory in the range */
static bool in_range(int ch) { return ch >= (int)s_rec.first && ch <= (int)s_rec.last; }

/* the next memory with something in it from ch in dir, round the range; false: none */
static bool step(int ch, int dir)
{
	int n = (int)s_rec.last - (int)s_rec.first + 1;

	if (!in_range(ch))
		ch = dir > 0 ? (int)s_rec.first - 1 : (int)s_rec.last + 1;
	for (int i = 0; i < n; i++) {
		ch += dir;
		if (ch > (int)s_rec.last)
			ch = s_rec.first;
		if (ch < (int)s_rec.first)
			ch = s_rec.last;
		if (APP_TuneChannel(ch))
			return true;
	}
	return false;
}

/* back into the range if anything (the web page, CHIRP, the radio's menu) took it out */
static void hold(void)
{
	if (RADIO_State() == RADIO_TX)
		return;
	if (!APP_ChannelMode())
		APP_SetChannelMode(true);
	if (!APP_ChannelMode() || !in_range(APP_Channel()))
		s_none = !step(-1, 1);
	else
		s_none = false;
}

/* ---- the screens */
static const char *const ROWS[] = { "FIRST CH", "LAST CH", "CHANGE PIN", "ABOUT", "RADIO MENU", "LOCK" };
#define NROWS 6

/* ABOUT, for the owner only (behind the PIN: it says how to get past the lock): pages of 10 lines, "*" a heading */
static const char *const ABOUT[] = {
	"*HOW IT WORKS",
	"UP/DN: THE CHANNELS",
	" OF THE RANGE ONLY,",
	" EMPTY ONES SKIPPED",
	"BOTH PTT SEND ON THE",
	" CHANNEL SHOWN",
	"NO VFO, A/B, DUAL",
	" WATCH OR MENU",
	"VOLUME: THE KNOB",
	"HOLD *: KEY LOCK",
	"*HOME SCREEN",
	"SET AS HOME APP, IT",
	" OPENS AT POWER-ON",
	"RADIO MENU HERE: THE",
	" RADIO'S OWN, THEN",
	" BACK HERE, LOCKED",
	"TO TURN IT OFF:",
	" SYSTEM, HOME APP,",
	" NORMAL",
	"",
	"*THE PIN",
	"3 WRONG: 1 MIN WAIT",
	"SETTINGS LOCK AFTER",
	" 1 MIN WITH NO KEY",
	"FORGOT IT: HOLD EXIT",
	" AT POWER-ON, SET",
	" HOME APP NORMAL,",
	" DELETE LOCKEE AND",
	" INSTALL IT AGAIN",
	"",
	"*ITS LIMITS",
	"EXIT HELD AT POWER-ON",
	" SKIPS LOCKEE ONCE",
	"CABLE PROGRAMMING",
	" STILL WORKS",
	"KEEP THESE PAGES AND",
	" THE PIN TO YOURSELF",
	"",
	"",
	"",
	"*MISTAKES",
	"GITHUB ISSUES:",
	"MICHALSIMAN/",
	" UV-5R-MINI-APPS",
};
#define ABOUT_N    (int)(sizeof ABOUT / sizeof ABOUT[0])
#define ABOUT_PAGES ((ABOUT_N + 9) / 10)
static int s_page;

static void draw_about(void)
{
	static char t[8];
	char *o = APPS_PutInt(t, s_page + 1);

	*o++ = '/';
	APPS_PutInt(o, ABOUT_PAGES);
	UI_TitleBar("ABOUT", t);
	for (int i = 0; i < 10; i++) {
		int n = s_page * 10 + i;
		const char *l = n < ABOUT_N ? ABOUT[n] : "";
		Print(i, l[0] == '*' ? l + 1 : l, l[0] == '*' ? COLOR_ACCENT : COLOR_TEXT);
	}
}

static void draw_admin(void)
{
	for (int i = 0; i < NROWS; i++) {
		char v[8] = "";
		uint16_t c = i == s_sel ? COLOR_ACCENT : COLOR_TEXT;
		int y = 18 + i * 14;

		if (i == 0 || i == 1) {
			if (i == s_sel && s_num_n) {         /* the digits typed so far, at the right: "_12" */
				put3(v, s_num);
				for (int k = 0; k < 3 - s_num_n; k++)
					v[k] = '_';
			} else
				put3(v, (i == 0 ? s_rec.first : s_rec.last) + 1);
		}
		ST7735S_FillRect(0, (uint8_t)(y - 2), 128, 12, i == s_sel ? COLOR_BAR : COLOR_BG);
		UI_PrintString(ROWS[i], 4, (uint8_t)y, c, i == s_sel ? COLOR_BAR : COLOR_BG, 1);
		if (v[0])
			UI_PrintString(v, (uint8_t)(124 - (int)len(v) * CHAR_W), (uint8_t)y, i == s_sel && s_num_n ? COLOR_WARN : COLOR_DIM,
			               i == s_sel ? COLOR_BAR : COLOR_BG, 1);
	}
	UI_PrintString("EXIT LOCKS", 34, 110, COLOR_DIM, COLOR_BG, 1);
}

static void draw_pin(void)
{
	char t[8];
	const char *ask = s_st == ST_NEWPIN ? "NEW PIN" : s_st == ST_AGAIN ? "PIN AGAIN" : "PIN";

	for (int i = 0; i < 4; i++)
		t[i] = i < s_in_n ? '*' : '_';
	t[4] = 0;
	line(ask, 30, 2, COLOR_TEXT, SLOT_SMALL);
	if (s_wait_ms) {
		static char w[12];
		char *o = Put(w, "WAIT ");
		o = APPS_PutInt(o, (int)((s_wait_ms + 999u) / 1000u));
		Put(o, " S");
		line(w, 60, 2, COLOR_WARN, SLOT_NAME);
	} else
		line(t, 56, 4, COLOR_ACCENT, SLOT_NAME);
	line(s_st == ST_PIN ? "EXIT BACK" : s_st == ST_NEWPIN ? "4 DIGITS" : "", 104, 1, COLOR_DIM, SLOT_NOTE);
}

/* the main screen: what to show now; true: it changed */
static bool look(void)
{
	char big[14] = "", small[22] = "", num[4];
	int ch = APP_Channel();

	if (s_none) {
		copy(big, "EMPTY", sizeof big);
		copy(small, "NO CHANNEL", sizeof small);
	} else if (ch >= 0) {
		const char *name = APP_ChannelName();
		char *o;

		put3(num, ch + 1);
		o = Put(small, "CH ");
		Put(o, num);
		if (name && name[0] && name[0] != ' ')
			copy(big, name, sizeof big);
		else
			copy(big, num, sizeof big);
	}
	if (same(big, s_big) && same(small, s_small))
		return false;
	copy(s_big, big, sizeof s_big);
	copy(s_small, small, sizeof s_small);
	return true;
}

static void to_main(void)
{
	s_st = ST_MAIN;
	s_in_n = 0;
	s_num_n = 0;
	s_big[0] = s_small[0] = 0;
	s_state = -1;
	s_full = true;
	if (s_dirty)
		save();
}

static void enter(void)
{
	s_store = (const StorageFeature_t *)SYS_Feature(SYS_FEATURE_STORE, 1);
	s_dirty = false;
	s_wrong = 0;
	s_wait_ms = s_idle_ms = 0;
	s_look_ms = 0;
	s_sel = 0;
	s_save_ms = 0;
	if ((s_have = load())) {
		to_main();
		hold();
	} else {
		s_st = ST_NEWPIN;                /* the first time: the owner chooses a PIN before anything else */
		s_in_n = 0;
		s_full = true;
	}
}

static void leave(void)
{
	if (s_dirty)
		save();
}

static bool pin_ok(void)
{
	for (int i = 0; i < 4; i++)
		if (s_in[i] != s_rec.pin[i])
			return false;
	return true;
}

/* a whole PIN typed */
static void pin_done(void)
{
	s_in_n = 0;
	if (s_st == ST_NEWPIN) {
		for (int i = 0; i < 4; i++)
			s_new[i] = s_in[i];
		s_st = ST_AGAIN;
	} else if (s_st == ST_AGAIN) {
		bool ok = true;
		for (int i = 0; i < 4; i++)
			ok = ok && s_new[i] == s_in[i];
		if (ok) {
			for (int i = 0; i < 4; i++)
				s_rec.pin[i] = s_new[i];
			s_have = true;
			save();
			s_st = ST_ADMIN;
			s_sel = 0;
		} else {
			RADIO_Beep(400, 200);
			s_st = ST_NEWPIN;
		}
	} else if (pin_ok()) {
		s_wrong = 0;
		s_st = ST_ADMIN;
		s_sel = 0;
	} else {
		RADIO_Beep(400, 200);
		if (++s_wrong >= 3) {
			s_wrong = 0;
			s_wait_ms = 60000u;
		}
	}
	s_full = true;
}

/* a channel number typed in the settings (1-based on the screen) */
static void num_set(void)
{
	int ch = s_num - 1;

	s_num_n = 0;
	if (ch < 0 || ch >= (int)CHANNEL_COUNT) {
		RADIO_Beep(400, 120);
		return;
	}
	if (s_sel == 0) {
		s_rec.first = (uint16_t)ch;
		if (s_rec.last < s_rec.first)
			s_rec.last = s_rec.first;
	} else {
		s_rec.last = (uint16_t)ch;
		if (s_rec.first > s_rec.last)
			s_rec.first = s_rec.last;
	}
	s_dirty = true;
}

static AppsResult_t admin_key(KEY_Code_t k, int d)
{
	if (d >= 0 && s_sel <= 1) {
		s_num = s_num_n ? s_num * 10 + d : d;
		if (++s_num_n == 3)
			num_set();
	} else if (k == KEY_ACT_MENU && s_num_n)
		num_set();
	else if (k == KEY_ACT_EXIT && s_num_n)
		s_num_n = 0;
	else if (k == KEY_ACT_UP || k == KEY_ACT_DOWN) {
		s_num_n = 0;
		s_sel = (s_sel + (k == KEY_ACT_UP ? NROWS - 1 : 1)) % NROWS;   /* UP is the row above */
	} else if (k == KEY_ACT_MENU) {
		if (s_sel == 2) {
			s_st = ST_NEWPIN;
			s_in_n = 0;
			s_full = true;
		} else if (s_sel == 3) {
			s_st = ST_ABOUT;
			s_page = 0;
			s_full = true;
		} else if (s_sel == 4) {
			to_main();                   /* coming back from the radio's menu, it is locked */
			return APPS_EXIT;            /* the home app: the radio's menu; opened from APPS: back there */
		} else if (s_sel == 5)
			to_main();
	} else if (k == KEY_ACT_EXIT)
		to_main();
	return APPS_STAY;
}

static AppsResult_t key(KEY_Code_t k)
{
	int d = KEY_Digit(k);

	s_draw = true;
	s_idle_ms = 0;
	switch (s_st) {
	case ST_MAIN:
		if (k == KEY_ACT_UP || k == KEY_ACT_DOWN) {
			if (!step(APP_Channel(), k == KEY_ACT_UP ? 1 : -1))
				RADIO_Beep(400, 120);
		} else if (k == KEY_ACT_MENU) {
			s_st = ST_PIN;
			s_in_n = 0;
			s_full = true;
		}
		return APPS_STAY;                /* everything else does nothing: no EXIT, no VFO, no A/B */
	case ST_PIN:
	case ST_NEWPIN:
	case ST_AGAIN:
		if (k == KEY_ACT_EXIT) {
			if (s_in_n)
				s_in_n = 0;
			else if (s_st == ST_PIN)
				to_main();
			else if (s_st == ST_AGAIN)
				s_st = ST_NEWPIN;
			else if (s_have)             /* a new PIN given up: the settings again, the old PIN stays */
				s_st = ST_ADMIN, s_full = true;
		} else if (d >= 0 && !s_wait_ms) {
			s_in[s_in_n++] = (uint8_t)d;
			if (s_in_n == 4)
				pin_done();
		}
		return APPS_STAY;
	case ST_ABOUT:
		if (k == KEY_ACT_UP || k == KEY_ACT_DOWN)
			s_page = (s_page + (k == KEY_ACT_UP ? ABOUT_PAGES - 1 : 1)) % ABOUT_PAGES;
		else if (k == KEY_ACT_EXIT || k == KEY_ACT_MENU)
			s_st = ST_ADMIN, s_full = true;
		return APPS_STAY;
	default:
		return admin_key(k, d);
	}
}

static AppsResult_t tick(bool full)
{
	RadioState_t r = RADIO_State();
	int state = r == RADIO_TX ? 2 : r == RADIO_RX_OPEN ? 1 : 0;

	if (s_wait_ms) {
		uint32_t was = s_wait_ms;
		s_wait_ms = s_wait_ms > APP_TICK_MS ? s_wait_ms - APP_TICK_MS : 0;
		if (s_st == ST_PIN && (was + 999u) / 1000u != (s_wait_ms + 999u) / 1000u)
			s_draw = true;
	}
	if (s_st != ST_MAIN && s_have && (s_idle_ms += APP_TICK_MS) >= 60000u)
		to_main();                       /* the PIN or the settings left alone: locked again */
	if (s_dirty && s_st == ST_MAIN && (s_save_ms += APP_TICK_MS) >= 1000u) {
		s_save_ms = 0;
		save();                          /* a save refused (at most one in 5 s): tried again */
	}
	full = full || s_full;
	s_full = false;
	if (s_st == ST_ADMIN) {
		if (full)
			wipe("LOCKEE");
		if (full || s_draw)
			draw_admin();
		s_draw = false;
		return APPS_STAY;
	}
	if (s_st == ST_ABOUT) {
		if (full || s_draw) {
			if (full)
				wipe("ABOUT");
			draw_about();
		}
		s_draw = false;
		return APPS_STAY;
	}
	if (s_st != ST_MAIN) {
		if (full)
			wipe("LOCKEE");
		if (full || s_draw)
			draw_pin();
		s_draw = false;
		return APPS_STAY;
	}
	if (full) {
		wipe("");
		s_big[0] = s_small[0] = 0;
		s_state = -1;
	}
	s_look_ms = (uint16_t)(s_look_ms + APP_TICK_MS);
	if (full || s_draw || s_look_ms >= 500u) {
		if (s_look_ms >= 500u) {
			s_look_ms = 0;
			hold();
		}
		if (look() || full) {
			line(s_big, 40, 4, COLOR_TEXT, SLOT_NAME);
			line(s_small, 80, 1, COLOR_DIM, SLOT_SMALL);
		}
		s_draw = false;
	}
	if (state != s_state) {
		s_state = state;
		line(state == 2 ? "SENDING" : state == 1 ? "RECEIVING" : "", 98, 2, state == 2 ? COLOR_WARN : COLOR_RX, SLOT_STATE);
	}
	return APPS_STAY;
}

static bool own_rx(void) { return true; }          /* dual watch waits, and a call does not cover it */

USER_APP_FULL("LOCKEE", enter, key, tick, leave, false, true,
              "UP/DN  CHANNEL\nPTT  TRANSMIT\nKNOB  VOLUME\nHOLD *  KEY LOCK\nMENU  OWNER PIN\n\nSETTINGS:\nUP/DN  ROW\n0-9  CHANNEL NUMBER\nMENU  CHANGE\nEXIT  LOCK",
              own_rx);
