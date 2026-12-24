/* Open-UV5R-Mini: KRYSTAL, a digging puzzle in caves that are different every time. The rules below, the pictures
 * and the cave maker are our own.
 *
 * Dig through the earth, collect the quartz crystals a radio needs and leave by the hatch, which opens when there
 * are enough. Stones and crystals fall when nothing holds them, and roll off each other. What falls on the digger
 * ends the try; what stands still over him is held up by him.
 *   stone     falls, rolls, can be pushed sideways
 *   clay      a brown ball: like a stone, but it breaks into earth when it lands
 *   spark     from cave SPARK_LEVEL on: drifts through the hollows and turns where it hits something. It seldom goes
 *             into a tunnel the digger made, or for the digger; walking into it is deadly. A fall on it leaves a crystal
 *   battery   one more blast. A blast (5) clears one square in front of the digger: stone, clay, wall or spark
 *
 * A cave is made from one number (the seed): the same number is the same cave, so a try can be repeated. The maker
 * lets the stones settle, then checks that the hatch and enough crystals can be reached around stones and walls. That
 * is no proof that it can be finished (stones move), so a lost try offers another cave (0).
 *
 * It opens with an intro of about two seconds, drawn from the same pictures; any key ends it.
 *
 * The game moves in steps of STEP_MS. The cave is CW x CH squares, the screen shows VW x VH of them. The best score,
 * the cave and the sound setting are kept (app/appdata.h) when the system can. */
#include "app/userapp.h"
#include "app/app.h"
#include "app/keys.h"

#define APP_VERSION "1.2"
#define APP_AUTHOR  "@michalsiman"
#define APP_SYSTEM  "1.0.18"
#define APP_QUIET   1

#define CW 32
#define CH 24
#define VW 16
#define VH 13
#define VY 12                            /* the first pixel row of the cave */
#define TILE 8
#define STEP_MS   130u
#define REPEAT_MS 230u                   /* a key held this long walks on; a shorter press is one square */
#define SAVE_KEY  0x4B525931u            /* "KRY1" */
#define LIVES_MAX 9
#define SPARK_LEVEL 4u                   /* the first cave with a spark */
#define SPARK_STEPS 4u                   /* a spark moves in one step of so many */
#define SPARK_SHY   8u                   /* one time in so many it goes into a dug square, or for the digger */

/* a square: what it is, and flags */
enum { EMPTY, EARTH, STEEL, WALL, STONE, CLAY, CRYSTAL, BATTERY, SPARK, HATCH, HERO, DEAD };
#define KIND  0x0Fu
#define FALLS 0x10u                      /* it fell in the last step */
#define DUG   0x10u                      /* the same bit on EMPTY, and on a spark there: the digger made this square */
#define DONE  0x20u                      /* moved in this step already; in the maker: can be reached */
#define DIR_SHIFT 6                      /* a spark's direction, 0-3 */

enum { UP, RIGHT, DOWN, LEFT, NODIR };
static const int8_t STEP_TO[4] = { -CW, 1, CW, -1 };

typedef struct {
	uint8_t  c[CW * CH];
	uint32_t rnd;
	uint16_t at;                         /* the digger */
	uint16_t steps;
	uint8_t  got, need, blasts;
	uint8_t  face, side;                 /* the way the digger looks; side: LEFT or RIGHT, for the picture */
	uint8_t  push;                       /* steps against a stone */
	uint8_t  dead, won;
	uint8_t  noise;                      /* NOISE_* of this step */
	uint16_t points;                     /* of this step */
} Cave_t;
enum { NOISE_NO, NOISE_LAND, NOISE_GET, NOISE_BLAST, NOISE_OPEN };

typedef struct {
	uint32_t best, score, seed;
	uint8_t  level, lives, silent, spare;   /* level 0: no game to go on with */
} Rec_t;

enum { ST_TITLE, ST_MAKE, ST_PLAY, ST_PAUSE, ST_LOST, ST_WON, ST_OVER, ST_INTRO };

static Cave_t   g;
static Rec_t    s_rec;
static uint8_t  s_shown[VW * VH];        /* the picture on each square of the screen, +1 */
static uint8_t  s_st, s_cx, s_cy, s_want, s_make, s_save_try;
static bool     s_all, s_line, s_newbest;
static uint16_t s_bonus;
static uint32_t s_next, s_pressed, s_save_at, s_intro_at;
static uint8_t  s_intro_row, s_intro_col, s_intro_hits, s_intro_gems;

/* ------------------------------------------------------------------------------------------------ the cave */
static uint32_t rnd(uint32_t n)
{
	g.rnd = g.rnd * 1664525u + 1013904223u;
	return (g.rnd >> 12) % n;
}

static unsigned kind(int i) { return g.c[i] & KIND; }
static bool heavy(unsigned k) { return k == STONE || k == CLAY || k == CRYSTAL; }

/* The stones, the crystals and the sparks, one step. From the bottom up, so that a pile falls together. */
static void physics(void)
{
	bool sparks = g.steps % SPARK_STEPS == 0u;

	for (int i = CW * (CH - 1) - 1; i >= CW; i--) {
		uint8_t  v = g.c[i];
		unsigned k = v & KIND;

		if (v & DONE) {
			g.c[i] = (uint8_t)(v & ~DONE);
			continue;
		}
		if (heavy(k)) {
			unsigned below = kind(i + CW);
			int to = 0;

			if (below == EMPTY)
				to = i + CW;
			else if ((v & FALLS) && below == HERO) {
				g.c[i + CW] = DEAD;
				g.dead = 1;
			} else if ((v & FALLS) && below == SPARK) {
				g.c[i + CW] = CRYSTAL;
				g.points = (uint16_t)(g.points + 50u);
				g.noise = NOISE_BLAST;
			} else if (heavy(below) && !(g.c[i + CW] & FALLS)) {
				if (kind(i - 1) == EMPTY && kind(i + CW - 1) == EMPTY)
					to = i - 1;
				else if (kind(i + 1) == EMPTY && kind(i + CW + 1) == EMPTY)
					to = i + 1;
			}
			if (to) {
				g.c[i] = EMPTY;
				/* only a square to the left is still to come in this pass */
				g.c[to] = (uint8_t)(k | FALLS | (to == i - 1 ? DONE : 0u));
			} else if (v & FALLS) {
				g.c[i] = (uint8_t)(k == CLAY ? EARTH : k);
				if (!g.noise)
					g.noise = NOISE_LAND;
			}
		} else if (k == SPARK && sparks) {
			unsigned d = v >> DIR_SHIFT, turn = rnd(2) ? 1u : 3u, try[4] = { d, (d + turn) & 3u, (d + turn + 2u) & 3u, (d + 2u) & 3u };

			for (int n = 0; n < 4; n++) {
				int to = i + STEP_TO[try[n]];

				if ((kind(to) == HERO || g.c[to] == (EMPTY | DUG)) && rnd(SPARK_SHY))
					continue;
				if (kind(to) == HERO) {
					g.c[to] = DEAD;
					g.dead = 1;
				} else if (kind(to) == EMPTY) {
					g.c[i] = (uint8_t)(EMPTY | (v & DUG));
					g.c[to] = (uint8_t)(SPARK | (g.c[to] & DUG) | try[n] << DIR_SHIFT | (to < i ? DONE : 0u));
				} else
					continue;
				break;
			}
		}
	}
}

static void hero_to(int to)
{
	g.c[g.at] = EMPTY | DUG;
	g.at = (uint16_t)to;
	g.c[to] = HERO;
}

/* The digger, one step in a direction. */
static void walk(unsigned d)
{
	int to = g.at + STEP_TO[d];
	uint8_t v = g.c[to];

	if (g.face != d)
		g.push = 0;
	g.face = (uint8_t)d;
	if (d == LEFT || d == RIGHT)
		g.side = (uint8_t)d;
	switch (v & KIND) {
	case CRYSTAL:
		g.got++;
		g.points = (uint16_t)(g.points + (g.got > g.need ? 20u : 10u));
		g.noise = g.got == g.need ? NOISE_OPEN : NOISE_GET;
		hero_to(to);
		break;
	case BATTERY:
		if (g.blasts < 9u)
			g.blasts++;
		g.noise = NOISE_GET;
		hero_to(to);
		break;
	case EMPTY:
	case EARTH:
		hero_to(to);
		break;
	case SPARK:
		g.c[g.at] = DEAD;
		g.dead = 1;
		break;
	case HATCH:
		if (g.got >= g.need) {
			hero_to(to);
			g.won = 1;
		}
		break;
	case STONE:
	case CLAY:
		if ((d == LEFT || d == RIGHT) && !(v & FALLS) && kind(to + STEP_TO[d]) == EMPTY && ++g.push >= 2u) {
			g.push = 0;
			g.c[to + STEP_TO[d]] = v;
			hero_to(to);
		}
		return;
	default:
		break;
	}
	g.push = 0;
}

static void blast(void)
{
	int to = g.at + STEP_TO[g.face];
	unsigned k = kind(to);

	if (!g.blasts || (k != STONE && k != CLAY && k != WALL && k != SPARK))
		return;
	g.blasts--;
	g.c[to] = EMPTY | DUG;
	g.noise = NOISE_BLAST;
}

/* One step of the game: want is UP to LEFT, NODIR, or BLAST. */
#define BLAST 5
static void step(unsigned want)
{
	g.noise = NOISE_NO;
	g.points = 0;
	g.steps++;
	if (want < NODIR)
		walk(want);
	else {
		g.push = 0;
		if (want == BLAST)
			blast();
	}
	if (!g.dead && !g.won)
		physics();
}

/* ------------------------------------------------------------------------------------------------ the maker */
static void put_on(unsigned what, unsigned on, unsigned n)
{
	for (unsigned tries = 0; n && tries < 600u; tries++) {
		unsigned i = CW + rnd(CW * (CH - 2));

		if (g.c[i] == on) {
			g.c[i] = (uint8_t)(what | (what == SPARK ? rnd(4) << DIR_SHIFT : 0u));
			n--;
		}
	}
}

static void room(int x, int y, int w, int h, unsigned what)
{
	for (int r = y; r < y + h; r++)
		for (int c = x; c < x + w; c++)
			if (r > 0 && c > 0 && r < CH - 1 && c < CW - 1)
				g.c[r * CW + c] = (uint8_t)what;
}

static bool reach(int i)
{
	unsigned k = kind(i);

	if ((g.c[i] & DONE) || k == STEEL || k == WALL || k == STONE || k == CLAY || k == HATCH)
		return false;
	if (!((g.c[i - 1] | g.c[i + 1] | g.c[i - CW] | g.c[i + CW]) & DONE))
		return false;
	g.c[i] |= DONE;
	return true;
}

/* One try at the cave of a seed; false: not a good one. A few ms on the radio. */
static bool make(uint32_t seed, unsigned level)
{
	unsigned need = 8u + 2u * level, stones = 95u + 10u * level, near = 0;
	int hx, hy, ex, ey;
	bool more = true, hatch;

	if (need > 30u)
		need = 30u;
	if (stones > 175u)
		stones = 175u;
	memset(&g, 0, sizeof g);
	g.rnd = seed * 2654435761u ^ level * 40503u;
	(void)rnd(2);
	for (int i = 0; i < CW * CH; i++)
		g.c[i] = i < CW || i >= CW * (CH - 1) || i % CW == 0 || i % CW == CW - 1 ? STEEL : EARTH;
	/* walls with a gap, across or down */
	for (unsigned n = 2u + rnd(4); n; n--) {
		int len = 6 + (int)rnd(9), gap = 1 + (int)rnd((uint32_t)len - 2u);

		if (rnd(3)) {
			int x = 1 + (int)rnd(CW - 8), y = 4 + (int)rnd(CH - 8);
			room(x, y, len, 1, WALL);
			room(x + gap, y, 2, 1, EARTH);
		} else {
			int x = 4 + (int)rnd(CW - 8), y = 1 + (int)rnd(CH - 8);
			room(x, y, 1, len, WALL);
			room(x, y + gap, 1, 2, EARTH);
		}
	}
	/* hollows, where stones fall and sparks run */
	for (unsigned n = 3u + rnd(3); n; n--) {
		int w = 4 + (int)rnd(6), h = 2 + (int)rnd(3);
		room(1 + (int)rnd(CW - 6), 2 + (int)rnd(CH - 6), w, h, EMPTY);
	}
	put_on(STONE, EARTH, stones);
	put_on(CLAY, EARTH, 8u + level);
	put_on(CRYSTAL, EARTH, need + need / 2u + 6u);
	put_on(BATTERY, EARTH, 2);
	put_on(EMPTY, EARTH, 20);
	hx = 3 + (int)rnd(CW - 6);
	hy = 2 + (int)rnd(CH - 5);
	do {
		ex = 1 + (int)rnd(CW - 2);
		ey = 1 + (int)rnd(CH - 2);
	} while ((ex > hx ? ex - hx : hx - ex) + (ey > hy ? ey - hy : hy - ey) < 14);
	room(hx - 1, hy - 1, 3, 3, EARTH);
	g.at = (uint16_t)(hy * CW + hx);
	g.c[g.at] = HERO;
	g.c[ey * CW + ex] = HATCH;
	/* what hangs in the air comes down before the game starts */
	for (int n = 0; n < CH; n++)
		physics();
	for (int i = 0; i < CW * CH; i++)
		g.c[i] &= KIND;
	if (level >= SPARK_LEVEL)
		put_on(SPARK, EMPTY, level > SPARK_LEVEL + 5u ? 6u : level - SPARK_LEVEL + 1u);
	/* what can be reached without moving a stone */
	g.c[g.at] |= DONE;
	while (more) {
		more = false;
		for (int i = CW; i < CW * (CH - 1); i++)
			more |= reach(i);
		for (int i = CW * (CH - 1) - 1; i >= CW; i--)
			more |= reach(i);
	}
	ex += ey * CW;
	hatch = (g.c[ex - 1] | g.c[ex + 1] | g.c[ex - CW] | g.c[ex + CW]) & DONE;
	for (int i = 0; i < CW * CH; i++) {
		near += (g.c[i] & DONE) && kind(i) == CRYSTAL;
		g.c[i] = (uint8_t)(g.c[i] & ~DONE);
	}
	g.need = (uint8_t)need;
	g.blasts = 2;
	g.face = g.side = RIGHT;
	g.noise = g.dead = 0;
	g.points = g.steps = 0;
	return hatch && !g.won && near >= need + need / 4u;
}

/* ------------------------------------------------------------------------------------------------ pictures */
/* 8 x 8, a letter a pixel: see color(). In the order of the kinds, then the other looks. */
enum { P_SPARK2 = DEAD + 1, P_OPEN, P_OPEN2, P_LEFT, P_LEFT2, P_RIGHT2, P_COUNT };
static const char PICS[P_COUNT][65] = {
	[EMPTY]    = "                                                                ",
	[EARTH]    = "eeeeeeeeeeEeeeeeeeeeeeEeeeeeeeeeEeeeEeeeeeeeeeeeeeEeeeEeeeeeeeee",
	[STEEL]    = "ssssssssssddddsssddssdssdssssdsssssdsssssssdsssddsssddssssssssss",
	[WALL]     = "bbbbbbb bbbbbbb bbbbbbb         bbb bbbbbbb bbbbbbb bbbb        ",
	[STONE]    = "  gggg  gWWggggggWgggggDgggggggDgggggDDDggggDD gDDDDD  DDDD     ",
	[CLAY]     = "  cccc   cCCccc cCCcccccccccxccccccxcccxccccxccx cccxxx   xxxx  ",
	[CRYSTAL]  = "   WW     WqqW   WqqqqW  qQqqQq  qQqqQq   qQQq     qq           ",
	[BATTERY]  = "  dddd   nnnnnn  nnnYnn  nnYnnn  nYYYYn  nnnYnn  nnYnnn  nnnnnn ",
	[SPARK]    = "m  mm  m m m  m   mWWm  mmWWWWmm  mWWm   m m  m m  mm  m        ",
	[HATCH]    = "dddddddddDDDDDDddDddddDddDdDDdDddDdDDdDddDddddDddDDDDDDddddddddd",
	[HERO]     = "  yyyW   yyyyyy   hhkh    hhhh   BBBBBh  hBBB     BBB     b b   ",
	[DEAD]     = "r  r  r  r y r    yyy  r yyWyy r  yyyy    y y r  r  r  r        ",
	[P_SPARK2] = "   mm     m  m   m WW m m WWWW mm WWWW m m WW m   m  m     mm   ",
	[P_OPEN]   = "GGGGGGGGG      GG  GG  GG GGGG GGGGGGGGGG  GG  GG  GG  GGGGGGGGG",
	[P_OPEN2]  = "GGGGGGGGG  GG  GG GGGG GGGGGGGGGG  GG  GG  GG  GG      GGGGGGGGG",
	[P_LEFT]   = "  Wyyy   yyyyyy   hkhh    hhhh   hBBBBB    BBBh    BBB     b b  ",
	[P_LEFT2]  = "  Wyyy   yyyyyy   hkhh    hhhh    BBBBh   hBBB    BB BB   b   b ",
	[P_RIGHT2] = "  yyyW   yyyyyy   hhkh    hhhh   hBBBB    BBBh   BB BB   b   b  ",
};

static uint16_t color(char c)
{
	switch (c) {
	case 'e': return RGB565(92, 60, 32);     /* earth */
	case 'E': return RGB565(140, 96, 56);
	case 's': return RGB565(48, 60, 84);     /* the edge */
	case 'd': return RGB565(88, 104, 132);
	case 'b': return RGB565(150, 62, 48);    /* wall */
	case 'g': return RGB565(150, 154, 160);  /* stone */
	case 'D': return RGB565(84, 88, 98);
	case 'W': return RGB565(255, 255, 255);
	case 'c': return RGB565(208, 128, 52);   /* clay */
	case 'C': return RGB565(248, 192, 120);
	case 'x': return RGB565(112, 60, 24);
	case 'q': return RGB565(80, 220, 255);   /* quartz */
	case 'Q': return RGB565(24, 140, 220);
	case 'n': return RGB565(20, 120, 60);    /* battery */
	case 'Y': return RGB565(255, 240, 80);
	case 'y': return RGB565(255, 210, 0);
	case 'r': return RGB565(255, 40, 40);
	case 'm': return RGB565(255, 80, 230);   /* spark */
	case 'h': return RGB565(240, 180, 140);  /* the digger */
	case 'k': return RGB565(60, 30, 30);
	case 'B': return RGB565(60, 110, 255);
	case 'G': return RGB565(0, 230, 90);     /* the open hatch */
	default:  return COLOR_BG;
	}
}

static void picture(unsigned p, int x, int y)
{
	const char *c = PICS[p];

	ST7735S_SetWindow((uint8_t)x, (uint8_t)y, TILE, TILE);
	for (int i = 0; i < TILE * TILE; i++)
		ST7735S_PushPixel(color(c[i]));
	ST7735S_End();
}

static unsigned looks(int i)
{
	unsigned k = kind(i);

	if (k == SPARK && (g.steps & 2u))
		return P_SPARK2;
	if (k == HATCH && g.got >= g.need)
		return g.steps & 4u ? P_OPEN : P_OPEN2;
	if (k == HERO) {
		bool other = ((unsigned)i % CW + (unsigned)i / CW) & 1u;
		return g.side == LEFT ? (other ? P_LEFT2 : P_LEFT) : other ? P_RIGHT2 : HERO;
	}
	return k;
}

static int near_to(int from, int at, int view, int size)
{
	int lo = at - view / 2 - 1, hi = lo + 2;     /* the digger may be a square off the middle */
	int to = from < lo ? lo : from > hi ? hi : from;

	return to < 0 ? 0 : to > size - view ? size - view : to;
}

/* The part of the cave on the screen: it follows the digger, a square at a time, and stops at the cave's edges. */
static void look_at(bool centre)
{
	int x = g.at % CW, y = g.at / CW;

	s_cx = (uint8_t)near_to(centre ? x - VW / 2 : s_cx, x, VW, CW);
	s_cy = (uint8_t)near_to(centre ? y - VH / 2 : s_cy, y, VH, CH);
}

static void draw_cave(void)
{
	for (int y = 0; y < VH; y++)
		for (int x = 0; x < VW; x++) {
			unsigned p = looks((s_cy + y) * CW + s_cx + x);

			if (s_shown[y * VW + x] == p + 1u)
				continue;
			s_shown[y * VW + x] = (uint8_t)(p + 1u);
			picture(p, x * TILE, VY + y * TILE);
		}
}

static char *put_u32(char *o, uint32_t v) { return PutInt(o, (int)(v > 999999u ? 999999u : v)); }

static void bottom(void)
{
	char b[40], *o = b;
	uint16_t c = COLOR_WARN;

	switch (s_st) {
	case ST_PLAY:
		o = PutInt(Put(o, "LIFE "), s_rec.lives);
		o = PutInt(Put(o, " BLAST "), g.blasts);
		put_u32(Put(o, " "), s_rec.score);
		c = COLOR_TEXT;
		break;
	case ST_PAUSE: Put(o, "5 GO ON  0 GIVE UP"); break;
	case ST_LOST:  Put(o, "5 AGAIN  0 OTHER CAVE"); c = COLOR_TX; break;
	case ST_WON:   Put(PutInt(Put(o, "DONE +"), s_bonus), "  5 NEXT"); c = COLOR_RX; break;
	case ST_OVER:  o = put_u32(Put(o, s_newbest ? "NEW BEST " : "GAME OVER "), s_rec.score); Put(o, "  5"); break;
	default: *o = 0; break;
	}
	UI_PrintPadded(b, 1, 119, c, COLOR_BG, 21);
}

static void counter(void)
{
	char b[12];

	PutInt(Put(PutInt(b, g.got), "/"), g.need);
	UI_TitleRight(b, g.got >= g.need ? COLOR_RX : COLOR_INFO);
}

static void legend(int x, int y, unsigned p, const char *t)
{
	picture(p, x, y);
	UI_PrintString(t, (uint8_t)(x + 12), (uint8_t)y, COLOR_DIM, COLOR_BG, 1);
}

static void title(void)
{
	char b[24];

	Clear("KRYSTAL", APP_VERSION);
	for (int x = 0; x < VW; x++) {
		picture(x % 5 == 2 ? CRYSTAL : x % 3 ? EARTH : STONE, x * TILE, 13);
		picture(x == 6 ? HERO : x < 6 ? EMPTY : EARTH, x * TILE, 21);
	}
	legend(2, 34, CRYSTAL, "COLLECT");
	legend(66, 34, P_OPEN, "THEN OUT");
	legend(2, 45, STONE, "FALLS");
	legend(66, 45, CLAY, "BREAKS");
	legend(2, 56, SPARK, "KILLS");
	legend(66, 56, BATTERY, "+1 BLAST");
	UI_PrintString("2 4 6 8 WALK  5 BLAST", 1, 69, COLOR_TEXT, COLOR_BG, 1);
	put_u32(Put(b, "BEST "), s_rec.best);
	UI_PrintString(b, 1, 82, COLOR_INFO, COLOR_BG, 1);
	UI_PrintPadded(s_rec.silent ? "# SOUND OFF" : "# SOUND ON", 1, 93, COLOR_DIM, COLOR_BG, 21);
	if (s_rec.level) {
		PutInt(Put(b, "5 GO ON, CAVE "), s_rec.level);
		UI_PrintString(b, 1, 106, COLOR_WARN, COLOR_BG, 1);
		UI_PrintString("0 NEW GAME", 1, 117, COLOR_WARN, COLOR_BG, 1);
	} else
		UI_PrintString("5 START", 1, 106, COLOR_WARN, COLOR_BG, 1);
}

static void go(unsigned st)
{
	s_st = (uint8_t)st;
	s_line = true;
	s_want = NODIR;
}

static void beep(uint16_t hz, uint16_t ms)
{
	if (!s_rec.silent)
		RADIO_Beep(hz, ms);
}

/* ------------------------------------------------------------------------------------------------ the intro */
/* The digger runs through the rock and a hall opens behind him (rows HALL to HALL + 4), the seven letters fall into it
 * one after another, a shine runs over them and crystals light up on the floor. Times in ms from the start. */
#define HALL       5
#define HALL_H     32                    /* pixels for the letters; the floor row is below */
#define LETTERS    7
#define LETTER_W   18
#define COLUMN_MS  42u                   /* the digger's way past one square */
#define FALL_AT(i) (330u + 105u * (unsigned)(i))
#define FALL_MS    220u
#define SHINE_AT   1300u
#define INTRO_MS   2150u

static const uint8_t LETTER[LETTERS][7] = {     /* 5 x 7, bit 4 is the left */
	{ 0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11 },   /* K */
	{ 0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11 },   /* R */
	{ 0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04 },   /* Y */
	{ 0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E },   /* S */
	{ 0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04 },   /* T */
	{ 0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11 },   /* A */
	{ 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F },   /* L */
};

static bool lit(int i, int x, int y)
{
	return x >= 0 && y >= 0 && x < 15 && y < 21 && (LETTER[i][y / 3] >> (4 - x / 3) & 1);
}

/* Letter i with its top at row y of the hall, its whole column in one go, so nothing flickers. shine: the place of a
 * white band that runs down to the left, in pixels of the screen. */
static void letter(int i, int y, int shine)
{
	int left = 1 + i * LETTER_W;

	ST7735S_SetWindow((uint8_t)left, HALL * TILE, LETTER_W, HALL_H);
	for (int r = 0; r < HALL_H; r++)
		for (int c = 0; c < LETTER_W; c++) {
			int ly = r - y, at = left + c + r - shine;
			uint16_t color = COLOR_BG;

			if (lit(i, c, ly)) {
				if ((at >= 0 && at < 18) || !lit(i, c - 1, ly) || !lit(i, c, ly - 1))
					color = RGB565(255, 255, 255);
				else
					color = RGB565(110 - 5 * ly, 235 - 7 * ly, 255 - 2 * ly);
			} else if (lit(i, c - 1, ly - 1))
				color = RGB565(16, 40, 96);      /* its shadow */
			ST7735S_PushPixel(color);
		}
	ST7735S_End();
}

static unsigned rock(int x, int y)
{
	unsigned n = (unsigned)(x * 7 + y * 13 + x * y * 5) % 23u;

	return n == 3u || n == 11u ? STONE : n == 7u ? CLAY : n == 17u ? CRYSTAL : EARTH;
}

static void intro_start(void)
{
	s_intro_row = s_intro_col = s_intro_hits = s_intro_gems = 0;
	go(ST_INTRO);
}

static void intro(void)
{
	static const uint16_t NOTES[LETTERS] = { 523, 587, 659, 784, 880, 1047, 1319 };
	uint32_t t;

	if (s_intro_row < VW) {                      /* the rock first, two rows a tick */
		for (int n = 0; n < 2; n++, s_intro_row++)
			for (int x = 0; x < VW; x++)
				picture(rock(x, s_intro_row), x * TILE, s_intro_row * TILE);
		s_intro_at = s_next = gAppsUptimeMs;
		return;
	}
	if ((int32_t)(gAppsUptimeMs - s_next) < 0)
		return;
	s_next = gAppsUptimeMs + 30u;
	t = gAppsUptimeMs - s_intro_at;
	if (t >= INTRO_MS) {
		go(ST_TITLE);
		s_all = true;
		return;
	}
	while (s_intro_col <= VW && t >= s_intro_col * COLUMN_MS) {
		int x = s_intro_col++;

		if (x > 0)
			picture(EMPTY, (x - 1) * TILE, (HALL + 4) * TILE);
		if (x < VW) {
			ST7735S_FillRect((uint8_t)(x * TILE), HALL * TILE, TILE, HALL_H, COLOR_BG);
			picture(x & 1 ? P_RIGHT2 : HERO, x * TILE, (HALL + 4) * TILE);
		}
	}
	for (int i = 0; i < LETTERS; i++) {
		uint32_t f = t - FALL_AT(i);
		bool down = s_intro_hits >> i & 1;

		if (t < FALL_AT(i) || (down && t < SHINE_AT))
			continue;
		if (f < FALL_MS)
			letter(i, (int)(f * f * 30u / (FALL_MS * FALL_MS)) - 21, -99);
		else {
			letter(i, 9, t < SHINE_AT ? -99 : (int)((t - SHINE_AT) / 3u) - 18);
			if (!down) {
				s_intro_hits |= (uint8_t)(1u << i);
				beep(NOTES[i], 60);
			}
		}
	}
	while (s_intro_gems < VW / 2 && t >= SHINE_AT + s_intro_gems * 50u)
		picture(CRYSTAL, s_intro_gems++ * 2 * TILE + TILE / 2, (HALL + 4) * TILE);
}

/* ------------------------------------------------------------------------------------------------ the game */
static const StorageFeature_t *store(void)
{
	return (const StorageFeature_t *)SYS_Feature(SYS_FEATURE_STORE, APPDATA_FEATURE_REV);
}

/* The system takes a save at most every 5 s: it is tried a few times, then left. */
static void save_soon(void)
{
	s_save_try = 4;
	s_save_at = gAppsUptimeMs;
}

static void save_now(void)
{
	const StorageFeature_t *st = store();

	if (!s_save_try || (int32_t)(gAppsUptimeMs - s_save_at) < 0)
		return;
	s_save_try--;
	s_save_at = gAppsUptimeMs + 5500u;
	if (!st || st->save(SAVE_KEY, &s_rec, sizeof s_rec) == sizeof s_rec)
		s_save_try = 0;
}

static void other_seed(void)
{
	s_rec.seed = s_rec.seed * 1103515245u + 12345u + (uint32_t)Random(0x10000);
}

static void open_cave(void)
{
	s_make = 0;
	go(ST_MAKE);
	save_soon();
}

static void new_game(void)
{
	s_rec.score = 0;
	s_rec.level = 1;
	s_rec.lives = 3;
	s_newbest = false;
	other_seed();
	open_cave();
}

static void points(uint32_t n)
{
	uint32_t was = s_rec.score / 1000u;

	if (!n)
		return;
	s_rec.score += n;
	if (s_rec.score / 1000u > was && s_rec.lives < LIVES_MAX)
		s_rec.lives++;
	if (s_rec.score > s_rec.best) {
		s_rec.best = s_rec.score;
		s_newbest = true;
	}
	s_line = true;
}

static void lost(void)
{
	beep(180, 250);
	s_rec.lives--;
	if (!s_rec.lives) {
		s_rec.level = 0;                 /* nothing to go on with */
		go(ST_OVER);
	} else
		go(ST_LOST);
	save_soon();
}

static void won(void)
{
	uint32_t s = g.steps * STEP_MS / 1000u;

	s_bonus = (uint16_t)(50u + (s < 150u ? 150u - s : 0u));
	points(s_bonus);
	beep(1500, 200);
	if (s_rec.level < 99u)
		s_rec.level++;
	other_seed();
	go(ST_WON);
	save_soon();
}

static unsigned dir_of(KEY_Code_t k)
{
	return k == KEY_2 || k == KEY_ACT_UP ? UP : k == KEY_8 || k == KEY_ACT_DOWN ? DOWN : k == KEY_4 ? LEFT : k == KEY_6 ? RIGHT : NODIR;
}

/* The direction held down now, on a system that shows the contacts (app/input.h). */
static unsigned held(void)
{
	static const uint8_t KEYS[] = { KEY_2, KEY_4, KEY_6, KEY_8, KEY_ACT_UP, KEY_ACT_DOWN };
	const InputFeature_t *in = (const InputFeature_t *)SYS_Feature(SYS_FEATURE_INPUT, INPUT_FEATURE_REV);
	uint32_t down = in ? in->down() : 0u;

	if (gAppsUptimeMs - s_pressed < REPEAT_MS)
		return NODIR;
	for (unsigned i = 0; i < sizeof KEYS; i++)
		if (down & INPUT_BIT(KEYS[i]))
			return dir_of((KEY_Code_t)KEYS[i]);
	return NODIR;
}

static void enter(void)
{
	const StorageFeature_t *st = store();

	if (!st || st->load(SAVE_KEY, &s_rec, sizeof s_rec) != sizeof s_rec || s_rec.level > 99u || s_rec.lives > LIVES_MAX
	    || (s_rec.level && !s_rec.lives))
		memset(&s_rec, 0, sizeof s_rec);
	s_save_try = 0;
	s_newbest = false;
	s_all = false;
	intro_start();
}

static void leave(void)
{
	save_now();
}

static AppsResult_t key(KEY_Code_t k)
{
	unsigned d = dir_of(k);

	if (k == KEY_ACT_EXIT)
		return APPS_EXIT;
	if (s_st == ST_INTRO) {                      /* any key: on to the title */
		go(ST_TITLE);
		s_all = true;
		return APPS_STAY;
	}
	if (k == KEY_HASH) {
		s_rec.silent = !s_rec.silent;
		beep(1000, 40);
		save_soon();
		if (s_st == ST_TITLE)
			UI_PrintPadded(s_rec.silent ? "# SOUND OFF" : "# SOUND ON", 1, 93, COLOR_DIM, COLOR_BG, 21);
		return APPS_STAY;
	}
	switch (s_st) {
	case ST_TITLE:
		if (k == KEY_0 || ((k == KEY_5 || k == KEY_ACT_MENU) && !s_rec.level))
			new_game();
		else if (k == KEY_5 || k == KEY_ACT_MENU)
			open_cave();
		break;
	case ST_PLAY:
		if (k == KEY_ACT_MENU)
			go(ST_PAUSE);
		else if (k == KEY_5)
			s_want = BLAST;
		else if (d != NODIR) {
			s_want = (uint8_t)d;
			s_pressed = gAppsUptimeMs;
		}
		break;
	case ST_PAUSE:
		if (k == KEY_0)
			lost();
		else if (k == KEY_5 || k == KEY_ACT_MENU)
			go(ST_PLAY);
		break;
	case ST_LOST:
		if (k == KEY_0)
			other_seed();
		if (k == KEY_0 || k == KEY_5 || k == KEY_ACT_MENU)
			open_cave();
		break;
	case ST_WON:
		if (k == KEY_5 || k == KEY_ACT_MENU)
			open_cave();
		break;
	case ST_OVER:
		if (k == KEY_5 || k == KEY_ACT_MENU) {
			go(ST_TITLE);
			s_all = true;
		}
		break;
	default:
		break;
	}
	return APPS_STAY;
}

/* ST_MAKE: a try in each tick, so that no tick is long. */
static void making(void)
{
	char b[12];
	unsigned n = s_make++;

	if (!make(s_rec.seed + n * 7919u, s_rec.level) && n < 250u)
		return;
	PutInt(Put(b, "CAVE "), s_rec.level);
	Clear(b, "");
	memset(s_shown, 0, sizeof s_shown);
	look_at(true);
	draw_cave();
	counter();
	s_next = gAppsUptimeMs + 600u;
	go(ST_PLAY);
}

static void playing(void)
{
	static const struct { uint16_t hz; uint8_t ms; } SOUNDS[] = { { 0, 0 }, { 120, 25 }, { 1200, 40 }, { 300, 90 }, { 1900, 150 } };
	uint8_t blasts = g.blasts, got = g.got;
	unsigned want = s_want;

	if ((int32_t)(gAppsUptimeMs - s_next) < 0)
		return;
	s_next = gAppsUptimeMs + STEP_MS;
	s_want = NODIR;
	step(want != NODIR ? want : held());
	points(g.points);
	if (g.noise)
		beep(SOUNDS[g.noise].hz, SOUNDS[g.noise].ms);
	s_line |= blasts != g.blasts;
	if (got != g.got)
		counter();
	look_at(false);
	draw_cave();
	if (g.dead)
		lost();
	else if (g.won)
		won();
}

static AppsResult_t tick(bool full)
{
	if (full || s_all) {
		s_all = false;
		if (s_st == ST_INTRO)
			intro_start();
		else if (s_st == ST_TITLE)
			title();
		else if (s_st != ST_MAKE) {
			char b[12];
			/* back from a call or the help page: the game waits */
			if (s_st == ST_PLAY)
				go(ST_PAUSE);
			PutInt(Put(b, "CAVE "), s_rec.level);
			Clear(b, "");
			memset(s_shown, 0, sizeof s_shown);
			draw_cave();
			counter();
			s_line = true;
		}
	}
	if (s_st == ST_INTRO)
		intro();
	else if (s_st == ST_MAKE)
		making();
	else if (s_st == ST_PLAY)
		playing();
	if (s_line && s_st < ST_INTRO && s_st != ST_TITLE && s_st != ST_MAKE) {
		s_line = false;
		bottom();
	}
	save_now();
	return APPS_STAY;
}

USER_APP("KRYSTAL", enter, key, tick, leave,
         "2 4 6 8  WALK, DIG\nUP/DN  WALK\n5  BLAST AHEAD\nMENU  PAUSE\n0  GIVE UP (PAUSE)\n#  SOUND\nEXIT  LEAVE\n"
         "PUSH STONES SIDEWAYS\nBLAST: STONE, WALL,\nCLAY OR SPARK");
