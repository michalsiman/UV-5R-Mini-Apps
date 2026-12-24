// MEENER: ten rooms of a mine. Take every lamp, dodge what moves, reach the door before the air runs out.

/* A platform game in the manner of the home computer classics of 1983. The rooms, their names, the pictures, the
 * tune and the code are our own.
 *
 * The keypad gives one key at a time (driver/keyboard.c), so a jump key pressed while 4 or 6 is held would hide it or be
 * hidden by it. PTT is a contact of its own: it is claimed (app/input.h) for as long as the app is open and jumps
 * instead of transmitting. 7 and 9 jump to a side with one key; 8 jumps where the miner was just going.
 *
 * The game (Game_t, room_load, game_step) knows nothing of the screen or the radio, so a program on a PC can play it.
 * A room is 32 x 24 cells of 4 pixels; one step is 30 ms. What moves is drawn over the room pixel by pixel in the
 * rectangle that changed: no flicker and no picture in RAM. */
#include "app/userapp.h"

#define APP_VERSION "1.2"
#define APP_AUTHOR  "@michalsiman"
#define APP_SYSTEM  "1.0.22"
#define APP_NEEDS   "SYS_FEATURE_INPUT"

#define COLS      32
#define ROWS      24
#define CELL      4
#define ROOM_W    (COLS * CELL)
#define ROOM_H    (ROWS * CELL)
#define ROOM_Y    12                        /* the room's first pixel row on the screen */
#define ROOMS     10
#define STEP_MS   30
#define MAN_H     10
#define LIVES     3
#define MAX_CRUMB 48
#define MAX_ITEM  5
#define MAX_GUARD 4
#define CRUMB_AT  16                        /* s_map: from here on a crumbling cell, its number in Game_t crumb */
#define CRUMB_OUT 14                        /* steps on it until it is gone */
#define FALL_MAX  36                        /* pixels: a longer fall ends it (two storeys are 32) */
#define GRAZE     3                         /* pixels: a guard this far over his edge only brushes him */
#define EXTRA_AT  10000u                    /* points for another life */

enum { C_AIR, C_PLAT, C_WALL, C_BELTL, C_BELTR, C_SPIKE, C_HANG, C_CRUMB, C_PILLAR };   /* C_PILLAR: a wall downwards */
enum { G_CART, G_BAT, G_BUG, G_WAVE, G_DRIP, G_PRESS };
enum { VERT = 1, BACK = 2, SLOW = 4 };      /* moves up and down; starts towards lo; every other step */
enum { EV_ITEM = 1, EV_JUMP = 2, EV_DEAD = 4, EV_CLEAR = 8, EV_LAND = 16 };

typedef struct { uint8_t type, x, y, len; } Op_t;                   /* cells */
typedef struct { uint8_t kind, flags, lo, hi, at, other; } Mob_t;   /* pixels: from lo to hi, at first; other: the fixed axis */
typedef struct {
	char     name[14];
	uint8_t  air;                       /* seconds */
	uint8_t  sx, sy, face;              /* the start: a cell, sy the row he stands on; 0 looks right */
	uint8_t  ex, ey;                    /* the door: a cell, ey the row it stands on */
	uint16_t plat, wall, crumb;         /* colors */
	Op_t     op[22];
	uint8_t  item[MAX_ITEM][2];         /* cells; x 0 and y 0: none */
	Mob_t    mob[MAX_GUARD];            /* hi 0: none */
} Room_t;

#define RED    RGB565(232, 48, 48)
#define ORANGE RGB565(240, 144, 32)
#define YELLOW RGB565(248, 224, 64)
#define GREEN  RGB565(64, 200, 80)
#define CYAN   RGB565(64, 208, 232)
#define BLUE   RGB565(72, 112, 240)
#define PURPLE RGB565(184, 88, 224)
#define BROWN  RGB565(176, 104, 56)
#define STONE  RGB565(136, 136, 152)
#define WHITE  RGB565(248, 248, 248)
#define BLACK  RGB565(0, 0, 0)

/* Storeys are 4 rows (16 pixels) apart: a jump rises 18. */
static const Room_t ROOM[ROOMS] = {
	{ "FIRST SHIFT", 75, 1, 23, 0, 29, 23, RED, STONE, BROWN,
	  { { C_PLAT, 0, 23, 32 }, { C_PLAT, 20, 19, 12 }, { C_PLAT, 4, 15, 7 }, { C_CRUMB, 11, 15, 4 }, { C_PLAT, 15, 15, 9 },
	    { C_PLAT, 0, 11, 6 }, { C_PLAT, 24, 11, 8 }, { C_PLAT, 8, 7, 14 }, { C_SPIKE, 12, 22, 2 }, { C_SPIKE, 14, 6, 1 } },
	  { { 30, 17 }, { 1, 9 }, { 17, 5 }, { 30, 9 }, { 13, 13 } },
	  { { G_CART, SLOW, 64, 80, 64, 52 } } },
	{ "PONY STABLE", 80, 1, 23, 0, 29, 7, BROWN, STONE, YELLOW,
	  { { C_PLAT, 0, 23, 32 }, { C_PLAT, 3, 19, 6 }, { C_CRUMB, 11, 19, 6 }, { C_PLAT, 19, 19, 5 }, { C_PLAT, 27, 19, 5 },
	    { C_PLAT, 24, 15, 5 }, { C_BELTL, 10, 15, 11 }, { C_PLAT, 1, 15, 6 }, { C_PLAT, 0, 11, 4 }, { C_CRUMB, 7, 11, 4 },
	    { C_PLAT, 13, 11, 7 }, { C_PLAT, 22, 11, 4 }, { C_PLAT, 27, 7, 5 }, { C_PLAT, 7, 7, 13 }, { C_HANG, 15, 16, 1 },
	    { C_SPIKE, 21, 22, 1 } },
	  { { 30, 17 }, { 13, 17 }, { 1, 9 }, { 12, 5 }, { 23, 9 } },
	  { { G_BUG, 0, 32, 72, 32, 84 }, { G_BUG, SLOW, 28, 64, 64, 20 } } },
	{ "BAT GALLERY", 85, 29, 23, 1, 1, 7, PURPLE, STONE, BROWN,
	  { { C_PLAT, 0, 23, 32 }, { C_PLAT, 22, 19, 5 }, { C_PLAT, 13, 19, 6 }, { C_PLAT, 3, 19, 6 }, { C_PLAT, 0, 15, 4 },
	    { C_PLAT, 7, 15, 6 }, { C_CRUMB, 16, 15, 5 }, { C_PLAT, 24, 15, 8 }, { C_PLAT, 20, 11, 7 }, { C_PLAT, 10, 11, 6 },
	    { C_PLAT, 0, 7, 8 }, { C_PLAT, 26, 7, 6 }, { C_SPIKE, 10, 22, 2 }, { C_SPIKE, 3, 18, 1 } },
	  { { 1, 13 }, { 18, 13 }, { 30, 5 }, { 13, 9 }, { 2, 21 } },
	  { { G_BAT, 0, 24, 96, 24, 77 }, { G_BAT, BACK, 32, 104, 104, 44 }, { G_BAT, SLOW, 40, 92, 40, 12 } } },
	{ "SORTING HALL", 85, 1, 7, 0, 1, 23, GREEN, STONE, BROWN,
	  { { C_PLAT, 0, 23, 6 }, { C_BELTL, 6, 23, 20 }, { C_PLAT, 26, 23, 6 }, { C_PLAT, 0, 7, 5 }, { C_BELTR, 5, 7, 16 },
	    { C_PLAT, 25, 11, 7 }, { C_BELTL, 8, 11, 14 }, { C_PLAT, 0, 15, 6 }, { C_BELTR, 8, 15, 14 }, { C_PLAT, 0, 11, 5 },
	    { C_PLAT, 25, 15, 5 }, { C_BELTL, 9, 19, 14 }, { C_PLAT, 2, 19, 5 }, { C_PLAT, 26, 19, 6 }, { C_SPIKE, 13, 6, 1 },
	    { C_SPIKE, 14, 18, 1 } },
	  { { 30, 9 }, { 15, 9 }, { 1, 9 }, { 30, 17 }, { 11, 13 } },
	  { { G_CART, 0, 36, 80, 36, 52 }, { G_CART, BACK, 32, 96, 96, 84 }, { G_BUG, SLOW, 44, 72, 72, 36 } } },
	{ "PUMP ROOM", 85, 1, 23, 0, 29, 23, BLUE, STONE, ORANGE,
	  { { C_PLAT, 0, 23, 32 }, { C_PLAT, 0, 19, 5 }, { C_PLAT, 8, 19, 5 }, { C_PLAT, 16, 19, 5 }, { C_PLAT, 24, 19, 8 },
	    { C_PLAT, 4, 15, 5 }, { C_PLAT, 12, 15, 5 }, { C_PLAT, 20, 15, 5 }, { C_PLAT, 28, 15, 4 }, { C_PLAT, 0, 11, 5 },
	    { C_PLAT, 8, 11, 5 }, { C_PLAT, 16, 11, 5 }, { C_PLAT, 24, 11, 5 }, { C_PLAT, 4, 7, 5 }, { C_CRUMB, 12, 7, 5 },
	    { C_PLAT, 20, 7, 5 } },
	  { { 1, 9 }, { 14, 5 }, { 30, 13 }, { 22, 5 }, { 10, 17 } },
	  { { G_PRESS, VERT, 2, 84, 2, 38 }, { G_PRESS, VERT | BACK, 2, 84, 60, 70 }, { G_PRESS, VERT, 2, 84, 40, 102 } } },
	{ "LOOSE ROCK", 80, 1, 23, 0, 1, 7, ORANGE, STONE, YELLOW,
	  { { C_PLAT, 0, 23, 9 }, { C_SPIKE, 9, 23, 15 }, { C_PLAT, 24, 23, 8 }, { C_CRUMB, 9, 20, 5 }, { C_CRUMB, 17, 20, 5 },
	    { C_PLAT, 27, 19, 5 }, { C_CRUMB, 20, 16, 5 }, { C_PLAT, 12, 15, 5 }, { C_CRUMB, 4, 15, 5 }, { C_PLAT, 0, 12, 3 },
	    { C_CRUMB, 6, 10, 5 }, { C_PLAT, 14, 9, 5 }, { C_CRUMB, 21, 8, 5 }, { C_PLAT, 28, 7, 4 }, { C_PLAT, 0, 7, 4 },
	    { C_CRUMB, 9, 6, 3 } },
	  { { 30, 17 }, { 30, 5 }, { 1, 10 }, { 6, 13 }, { 22, 14 } },
	  { { G_BAT, 0, 28, 88, 28, 42 }, { G_BAT, SLOW | BACK, 40, 80, 80, 12 } } },
	{ "DRIP CAVERN", 90, 29, 23, 1, 29, 7, GREEN, BROWN, YELLOW,
	  { { C_PLAT, 0, 23, 32 }, { C_PLAT, 5, 19, 22 }, { C_PLAT, 0, 15, 10 }, { C_CRUMB, 10, 15, 4 }, { C_PLAT, 14, 15, 13 },
	    { C_PLAT, 28, 11, 4 }, { C_PLAT, 5, 11, 20 }, { C_PLAT, 0, 7, 6 }, { C_PLAT, 9, 7, 5 }, { C_CRUMB, 17, 7, 4 },
	    { C_PLAT, 26, 7, 6 }, { C_HANG, 9, 20, 1 }, { C_HANG, 18, 20, 1 }, { C_SPIKE, 13, 18, 1 }, { C_SPIKE, 20, 14, 1 } },
	  { { 6, 17 }, { 1, 5 }, { 25, 13 }, { 11, 5 }, { 1, 21 } },
	  { { G_DRIP, VERT, 48, 84, 48, 56 }, { G_DRIP, VERT | SLOW, 32, 68, 50, 88 }, { G_BUG, 0, 28, 88, 28, 36 },
	    { G_DRIP, VERT, 0, 36, 10, 60 } } },
	{ "OLD SMELTER", 95, 1, 23, 0, 29, 23, RED, ORANGE, BROWN,
	  { { C_PLAT, 0, 23, 32 }, { C_PILLAR, 23, 12, 11 }, { C_PLAT, 0, 19, 4 }, { C_PLAT, 7, 19, 13 }, { C_PLAT, 3, 15, 5 },
	    { C_BELTR, 10, 15, 13 }, { C_PLAT, 0, 11, 6 }, { C_CRUMB, 9, 11, 5 }, { C_PLAT, 16, 11, 9 }, { C_PLAT, 5, 7, 6 },
	    { C_PLAT, 13, 7, 6 }, { C_PLAT, 28, 11, 4 }, { C_PLAT, 24, 15, 5 }, { C_PLAT, 28, 19, 4 }, { C_PLAT, 22, 7, 7 },
	    { C_SPIKE, 13, 18, 1 }, { C_SPIKE, 17, 22, 1 } },
	  { { 21, 21 }, { 21, 13 }, { 1, 9 }, { 15, 5 }, { 30, 9 } },
	  { { G_CART, 0, 32, 72, 32, 68 }, { G_CART, BACK, 24, 80, 80, 84 }, { G_WAVE, SLOW, 64, 88, 64, 36 },
	    { G_DRIP, VERT, 30, 84, 30, 104 } } },
	{ "RADIO MAST", 95, 1, 23, 0, 15, 3, CYAN, WHITE, YELLOW,
	  { { C_PLAT, 0, 23, 32 }, { C_PLAT, 4, 19, 7 }, { C_PLAT, 21, 19, 7 }, { C_PLAT, 12, 16, 8 }, { C_PLAT, 0, 15, 6 },
	    { C_PLAT, 26, 15, 6 }, { C_CRUMB, 7, 12, 4 }, { C_CRUMB, 21, 12, 4 }, { C_PLAT, 13, 9, 6 }, { C_PLAT, 0, 8, 5 },
	    { C_PLAT, 27, 8, 5 }, { C_PLAT, 7, 6, 4 }, { C_PLAT, 21, 6, 4 }, { C_PLAT, 13, 3, 6 }, { C_SPIKE, 15, 22, 2 },
	    { C_CRUMB, 3, 11, 2 }, { C_CRUMB, 27, 11, 2 } },
	  { { 1, 13 }, { 30, 13 }, { 1, 6 }, { 30, 6 }, { 16, 14 } },
	  { { G_WAVE, 0, 16, 104, 60, 26 }, { G_WAVE, BACK, 20, 100, 60, 68 }, { G_WAVE, SLOW, 24, 96, 24, 84 } } },
	{ "LAST LIFT", 100, 1, 7, 0, 29, 7, YELLOW, STONE, ORANGE,
	  { { C_PLAT, 0, 23, 32 }, { C_PILLAR, 25, 0, 12 }, { C_PLAT, 0, 7, 5 }, { C_CRUMB, 7, 7, 5 }, { C_PLAT, 14, 7, 6 },
	    { C_PLAT, 21, 11, 4 }, { C_BELTL, 6, 11, 12 }, { C_PLAT, 0, 11, 3 }, { C_PLAT, 0, 15, 8 }, { C_BELTR, 10, 15, 10 },
	    { C_PLAT, 22, 15, 5 }, { C_PLAT, 4, 19, 6 }, { C_CRUMB, 12, 19, 6 }, { C_PLAT, 20, 19, 8 }, { C_PLAT, 28, 15, 4 },
	    { C_PLAT, 26, 11, 4 }, { C_PLAT, 28, 7, 4 }, { C_SPIKE, 18, 22, 1 }, { C_SPIKE, 5, 14, 1 } },
	  { { 18, 5 }, { 23, 9 }, { 1, 13 }, { 14, 17 }, { 2, 21 } },
	  { { G_CART, 0, 24, 64, 64, 36 }, { G_BAT, 0, 40, 88, 40, 52 }, { G_CART, 0, 32, 60, 32, 84 },
	    { G_PRESS, VERT | SLOW, 30, 84, 84, 104 } } },
};

/* ---------------------------------------------------------------- the game */

typedef struct {
	int16_t  x, y;                      /* the miner's top left pixel in the room: 8 x 10, his body the 6 in the middle */
	int8_t   dx;                        /* in the air: where the jump goes */
	uint8_t  jump;                      /* 1 up: the step of the jump; 0: on the ground or falling */
	bool     air;                       /* not on the ground */
	uint8_t  face;                      /* 1: looks left */
	int16_t  from;                      /* the height the jump or the fall began at */
	uint16_t left;                      /* air: steps */
	uint8_t  items;                     /* bit i: item i still there */
	int8_t   mx[MAX_GUARD], md[MAX_GUARD];   /* the guards: where on their way, the direction */
	uint8_t  t;                         /* steps, for the slow ones and the pictures */
	uint8_t  crumb[MAX_CRUMB];
} Game_t;

static uint8_t s_map[ROWS][COLS];
static Game_t  s_g;
static const Room_t *s_r;

/* the jump: pixels up at each step, then the same down again; 18 in all */
static const int8_t RISE[14] = { 2, 2, 2, 2, 2, 1, 2, 1, 1, 1, 1, 0, 1, 0 };

static const uint8_t MAN[3][MAN_H] = {      /* looks right; the high bit is the left pixel */
	{ 0x38, 0x3E, 0x34, 0x3C, 0x18, 0x3C, 0x7E, 0x3C, 0x24, 0x36 },   /* stands */
	{ 0x38, 0x3E, 0x34, 0x3C, 0x18, 0x3C, 0x3C, 0x18, 0x18, 0x1C },   /* legs together */
	{ 0x38, 0x3E, 0x34, 0x3C, 0x18, 0x7E, 0x3C, 0x3C, 0x66, 0x42 },   /* a stride, a jump */
};
static const uint8_t MOB[6][2][8] = {
	{ { 0x00, 0x5A, 0xFF, 0xFF, 0x7E, 0x7E, 0xE7, 0x42 }, { 0x00, 0x2C, 0xFF, 0xFF, 0x7E, 0x7E, 0xE7, 0x24 } },   /* cart */
	{ { 0x00, 0xC3, 0xE7, 0xFF, 0x7E, 0x3C, 0x24, 0x00 }, { 0x24, 0x3C, 0x7E, 0xFF, 0xE7, 0xC3, 0x81, 0x00 } },   /* bat */
	{ { 0x00, 0x24, 0x18, 0x3C, 0x7E, 0xDB, 0x7E, 0xA5 }, { 0x00, 0x42, 0x18, 0x3C, 0x7E, 0xDB, 0x7E, 0x5A } },   /* bug */
	{ { 0x3C, 0x42, 0x99, 0xA5, 0xA5, 0x99, 0x42, 0x3C }, { 0x00, 0x3C, 0x42, 0x5A, 0x5A, 0x42, 0x3C, 0x00 } },   /* wave */
	{ { 0x10, 0x10, 0x38, 0x38, 0x7C, 0x7C, 0x7C, 0x38 }, { 0x10, 0x10, 0x38, 0x38, 0x6C, 0x5C, 0x7C, 0x38 } },   /* drip */
	{ { 0x18, 0x18, 0x7E, 0xFF, 0xDB, 0xFF, 0x7E, 0x24 }, { 0x18, 0x18, 0x7E, 0xFF, 0xE7, 0xFF, 0x7E, 0x24 } },   /* press */
};
static const uint8_t LAMP[7] = { 0x30, 0x48, 0x78, 0x48, 0x68, 0x48, 0x78 };   /* an item: 6 x 7, from its cell's corner */
static const uint8_t DOOR[12] = { 0xFF, 0x81, 0xBD, 0xA5, 0xBD, 0x81, 0xBD, 0xA5, 0xA5, 0xBD, 0x81, 0xFF };

static void room_load(Game_t *g, int n)
{
	const Room_t *r = s_r = &ROOM[n];
	uint8_t crumbs = 0;

	memset(s_map, 0, sizeof s_map);
	memset(g, 0, sizeof *g);
	for (unsigned i = 0; i < sizeof r->op / sizeof r->op[0]; i++) {
		const Op_t *o = &r->op[i];
		for (uint8_t k = 0; k < o->len; k++) {
			if (o->type == C_PILLAR)
				s_map[o->y + k][o->x] = C_WALL;
			else if (o->type != C_CRUMB)
				s_map[o->y][o->x + k] = o->type;
			else if (crumbs < MAX_CRUMB)
				s_map[o->y][o->x + k] = (uint8_t)(CRUMB_AT + crumbs++);
		}
	}
	for (int i = 0; i < MAX_ITEM; i++)
		if (r->item[i][0] | r->item[i][1])
			g->items |= (uint8_t)(1u << i);
	for (int i = 0; i < MAX_GUARD; i++) {
		g->mx[i] = (int8_t)r->mob[i].at;
		g->md[i] = r->mob[i].flags & BACK ? -1 : 1;
	}
	g->x = (int16_t)(r->sx * CELL);
	g->y = g->from = (int16_t)(r->sy * CELL - MAN_H);
	g->face = r->face;
	g->left = (uint16_t)(r->air * 1000u / STEP_MS);
}

/* what is in a cell; a crumbled one is air, outside the room is a wall at the sides and air above and below */
static uint8_t cell(const Game_t *g, int cx, int cy)
{
	uint8_t c;

	if (cx < 0 || cx >= COLS)
		return C_WALL;
	if (cy < 0 || cy >= ROWS)
		return C_AIR;
	c = s_map[cy][cx];
	return c >= CRUMB_AT && g->crumb[c - CRUMB_AT] >= CRUMB_OUT ? C_AIR : c;
}

/* the body, columns x + 1 to x + 6, at pixel rows y to y + 9: in a wall, or out of the room at a side? */
static bool blocked(const Game_t *g, int x, int y)
{
	if (x < 0 || x > ROOM_W - 8)
		return true;
	for (int cy = y >> 2; cy <= (y + MAN_H - 1) >> 2; cy++)
		for (int cx = (x + 1) >> 2; cx <= (x + 6) >> 2; cx++)
			if (cell(g, cx, cy) == C_WALL)
				return true;
	return false;
}

/* what the feet at y stand on: 0 nothing, else 1, or 2 a belt to the left, 3 one to the right */
static int ground(const Game_t *g, int x, int y)
{
	int on = 0;

	if ((y + MAN_H) & (CELL - 1))
		return 0;
	for (int cx = (x + 1) >> 2; cx <= (x + 6) >> 2; cx++) {
		uint8_t c = cell(g, cx, (y + MAN_H) >> 2);
		if (c == C_BELTL)
			on = 2;
		else if (c == C_BELTR)
			on = 3;
		else if ((c == C_PLAT || c == C_WALL || c >= CRUMB_AT) && !on)
			on = 1;
	}
	return on;
}

static int man_pic(const Game_t *g)
{
	return g->air ? 2 : (g->x >> 1) % 3;
}

static uint8_t mirror(uint8_t b)
{
	b = (uint8_t)(b >> 4 | b << 4);
	b = (uint8_t)((b & 0xCC) >> 2 | (b & 0x33) << 2);
	return (uint8_t)((b & 0xAA) >> 1 | (b & 0x55) << 1);
}

static uint8_t man_row(const Game_t *g, int row)
{
	uint8_t b = MAN[man_pic(g)][row];
	return g->face ? mirror(b) : b;
}

static void mob_at(const Game_t *g, int i, int *x, int *y)
{
	const Mob_t *m = &s_r->mob[i];
	bool v = m->flags & VERT;
	*x = v ? m->other : g->mx[i];
	*y = v ? g->mx[i] : m->other;
}

static uint8_t mob_row(const Game_t *g, int i, int row)
{
	uint8_t b = MOB[s_r->mob[i].kind][g->t >> 3 & 1][row];
	return !(s_r->mob[i].flags & VERT) && g->md[i] < 0 ? mirror(b) : b;
}

/* a guard on the miner: their 8 x 8 and 8 x 10 rectangles, with GRAZE pixels forgiven on every side */
static bool caught(const Game_t *g)
{
	for (int i = 0; i < MAX_GUARD; i++) {
		int x, y;
		if (!s_r->mob[i].hi)
			continue;
		mob_at(g, i, &x, &y);
		if (x - g->x < 8 - GRAZE && g->x - x < 8 - GRAZE && y - g->y < MAN_H - GRAZE && g->y - y < 8 - GRAZE)
			return true;
	}
	return false;
}

/* spikes: only the middle of the body, and two pixels deep, so that brushing a bush or a stone is forgiven */
static bool stung(const Game_t *g)
{
	for (int cy = g->y >> 2; cy <= (g->y + MAN_H - 1) >> 2; cy++)
		for (int cx = (g->x + 3) >> 2; cx <= (g->x + 4) >> 2; cx++) {
			uint8_t c = cell(g, cx, cy);
			if ((c == C_SPIKE && g->y + MAN_H - 1 >= cy * CELL + 2) || (c == C_HANG && g->y <= cy * CELL + 1))
				return true;
		}
	return false;
}

/* One step: dir -1, 0 or 1, and jump. -> the EV_ bits */
static int game_step(Game_t *g, int dir, bool jump)
{
	int ev = 0, on, dx = 0, dy = 0;

	g->t++;
	for (int i = 0; i < MAX_GUARD; i++) {
		const Mob_t *m = &s_r->mob[i];
		if (!m->hi || ((m->flags & SLOW) && (g->t & 1)))
			continue;
		if (g->mx[i] >= m->hi)
			g->md[i] = -1;
		else if (g->mx[i] <= m->lo)
			g->md[i] = 1;
		g->mx[i] = (int8_t)(g->mx[i] + g->md[i]);
	}

	on = g->air ? 0 : ground(g, g->x, g->y);
	if (!g->air && !on) {                   /* walked off, or it crumbled */
		g->air = true;
		g->jump = 0;
		g->dx = 0;
		g->from = g->y;
	}
	if (!g->air) {
		int belt = on == 2 ? -1 : on == 3 ? 1 : 0;
		dx = dir && belt && dir != belt ? 0 : dir ? dir : belt;   /* against a belt he stays where he is */
		if (dir)
			g->face = dir < 0;
		for (int cx = (g->x + 1) >> 2; cx <= (g->x + 6) >> 2; cx++) {
			uint8_t c = cell(g, cx, (g->y + MAN_H) >> 2);
			if (c >= CRUMB_AT)
				g->crumb[c - CRUMB_AT]++;
		}
		if (jump) {
			g->air = true;
			g->jump = 1;
			g->dx = (int8_t)(dir ? dir : belt);
			g->from = g->y;
			ev |= EV_JUMP;
			dx = g->dx;
		}
	} else
		dx = g->dx;

	if (dx && !blocked(g, g->x + dx, g->y))
		g->x = (int16_t)(g->x + dx);
	if (g->air) {
		if (!g->jump)
			dy = 2;
		else if (g->jump <= 14)
			dy = -RISE[g->jump - 1];
		else
			dy = RISE[28 - g->jump];
		if (g->jump && ++g->jump > 28) {
			g->jump = 0;                    /* past where it began: straight down */
			g->dx = 0;
		}
		for (; dy < 0; dy++) {
			if (blocked(g, g->x, g->y - 1)) {   /* the head on a wall: down from here */
				g->jump = 0;
				g->dx = 0;
				break;
			}
			g->y--;
		}
		for (; dy > 0; dy--) {
			if (ground(g, g->x, g->y)) {
				g->air = false;
				g->jump = 0;
				ev |= g->y - g->from > FALL_MAX ? EV_DEAD : EV_LAND;
				break;
			}
			g->y++;
		}
		if (g->y > ROOM_H)
			ev |= EV_DEAD;
	}

	for (int i = 0; i < MAX_ITEM; i++)
		if (g->items >> i & 1u) {
			int ix = s_r->item[i][0] * CELL, iy = s_r->item[i][1] * CELL;
			if (g->x + 7 > ix && g->x + 1 < ix + 6 && g->y + MAN_H > iy && g->y < iy + 7) {
				g->items &= (uint8_t)~(1u << i);
				ev |= EV_ITEM;
			}
		}
	if (caught(g) || stung(g))
		ev |= EV_DEAD;
	if (g->left)
		g->left--;
	else
		ev |= EV_DEAD;
	if (!g->items && !(ev & EV_DEAD)) {
		int ex = s_r->ex * CELL, ey = s_r->ey * CELL;
		if (g->x > ex - 4 && g->x < ex + 4 && g->y + MAN_H <= ey && g->y + MAN_H > ey - 8)
			ev |= EV_CLEAR;
	}
	return ev;
}

/* ---------------------------------------------------------------- the picture */

static const uint16_t TILE[] = {            /* 4 x 4, the high bit is the top left pixel */
	[C_AIR] = 0, [C_PLAT] = 0xFFA0, [C_WALL] = 0xF7BD, [C_BELTL] = 0xF0F0, [C_BELTR] = 0xF0F0, [C_SPIKE] = 0x446E, [C_HANG] = 0xE644,
};
static const uint16_t MOB_COLOR[] = { ORANGE, PURPLE, GREEN, YELLOW, CYAN, STONE };
static const uint16_t BLINK[4] = { YELLOW, WHITE, CYAN, WHITE };

static uint16_t room_pixel(const Game_t *g, int x, int y)
{
	int d = x - g->x, r = y - g->y, cx = x >> 2, cy = y >> 2, sx = x & 3, sy = y & 3;
	uint8_t c;

	if (d >= 0 && d < 8 && r >= 0 && r < MAN_H && (man_row(g, r) & 0x80u >> d))
		return r < 2 ? YELLOW : r < 5 ? RGB565(248, 192, 152) : r < 8 ? BLUE : WHITE;
	for (int i = 0; i < MAX_GUARD; i++)
		if (s_r->mob[i].hi) {
			int mx, my;
			mob_at(g, i, &mx, &my);
			d = x - mx;
			r = y - my;
			if (d >= 0 && d < 8 && r >= 0 && r < 8 && (mob_row(g, i, r) & 0x80u >> d))
				return MOB_COLOR[s_r->mob[i].kind];
		}
	for (int i = 0; i < MAX_ITEM; i++)
		if (g->items >> i & 1u) {
			d = x - s_r->item[i][0] * CELL;
			r = y - s_r->item[i][1] * CELL;
			if (d >= 0 && d < 8 && r >= 0 && r < 7 && (LAMP[r] & 0x80u >> d))
				return BLINK[((g->t >> 3) + i) & 3];
		}
	d = x - s_r->ex * CELL;
	r = y - (s_r->ey * CELL - 12);
	if (d >= 0 && d < 8 && r >= 0 && r < 12) {
		bool set = DOOR[r] & 0x80u >> d;
		if (!g->items)                      /* open: it flashes */
			return set == (g->t >> 3 & 1) ? GREEN : BLACK;
		if (set)
			return STONE;
	}
	c = cell(g, cx, cy);
	if (c == C_AIR)
		return BLACK;
	if (c >= CRUMB_AT) {                    /* it sinks away as he stands on it */
		int gone = g->crumb[c - CRUMB_AT] * 4 / CRUMB_OUT;
		return sy >= gone && (0xFDB2u << ((sy - gone) * 4 + sx) & 0x8000u) ? s_r->crumb : BLACK;
	}
	if (c == C_BELTL || c == C_BELTR) {
		int turn = (c == C_BELTL ? x + (g->t >> 2) : x - (g->t >> 2)) & 3;
		return sy == 0 || sy == 2 ? (turn < 2 ? WHITE : STONE) : BLACK;
	}
	if (!(TILE[c] << (sy * 4 + sx) & 0x8000u))
		return BLACK;
	return c == C_PLAT ? s_r->plat : c == C_WALL ? s_r->wall : c == C_SPIKE ? GREEN : STONE;
}

static void draw(int x, int y, int w, int h)   /* room pixels; what is outside is cut off */
{
	if (x < 0) { w += x; x = 0; }
	if (y < 0) { h += y; y = 0; }
	if (x + w > ROOM_W) w = ROOM_W - x;
	if (y + h > ROOM_H) h = ROOM_H - y;
	if (w <= 0 || h <= 0)
		return;
	ST7735S_SetWindow((uint8_t)x, (uint8_t)(ROOM_Y + y), (uint8_t)w, (uint8_t)h);
	for (int j = y; j < y + h; j++)
		for (int i = x; i < x + w; i++)
			ST7735S_PushPixel(room_pixel(&s_g, i, j));
	ST7735S_End();
}

/* something w x h that went from one place to the other (at most a few pixels, or it was put there) */
static void draw_move(int x0, int y0, int x1, int y1, int w, int h)
{
	int x = x0 < x1 ? x0 : x1, y = y0 < y1 ? y0 : y1;
	draw(x, y, (x0 > x1 ? x0 : x1) + w - x, (y0 > y1 ? y0 : y1) + h - y);
}

/* ---------------------------------------------------------------- the app */

enum { INTRO, TITLE, READY, PLAY, PAUSE, DYING, CLEAR, OVER, DONE };
enum { SOUND_ALL, SOUND_FX, SOUND_OFF };

#define KEEP_KEY 0x4D454E31u                /* "MEN1": what the external flash keeps */
#define IDLE_MS  20000u                     /* no key this long while playing: a pause (the radio may go to sleep) */
#define WALK_KEEP 5                         /* steps a direction still counts for a jump after its key is let go */
#define MY_KEYS  (INPUT_PTT | INPUT_BIT(KEY_1) | INPUT_BIT(KEY_2) | INPUT_BIT(KEY_3) | INPUT_BIT(KEY_4) | INPUT_BIT(KEY_5) | \
                  INPUT_BIT(KEY_6) | INPUT_BIT(KEY_7) | INPUT_BIT(KEY_8) | INPUT_BIT(KEY_9))
#define LEFT_KEYS  (INPUT_BIT(KEY_4) | INPUT_BIT(KEY_1) | INPUT_BIT(KEY_7))
#define RIGHT_KEYS (INPUT_BIT(KEY_6) | INPUT_BIT(KEY_3) | INPUT_BIT(KEY_9))
#define JUMP_KEYS  (MY_KEYS & ~(INPUT_BIT(KEY_4) | INPUT_BIT(KEY_6)))

static struct { uint32_t best; uint8_t room, sound, spare[2]; } s_keep;   /* the furthest room, from 0 */
static const InputFeature_t   *s_in;
static const StorageFeature_t *s_store;
static uint32_t s_score, s_extra;           /* the next extra life */
static uint32_t s_hit;                      /* contacts pressed since the last step, so that a short tap counts */
static uint32_t s_key_ms;                   /* a key was last down */
static uint16_t s_ms, s_wait;
static uint8_t  s_state, s_room, s_first, s_lives, s_round;
static uint8_t  s_note, s_note_t, s_fx, s_fx_t;
static uint8_t  s_band;                     /* the room is being drawn: the next band, from 1; 0: it is all there */
static uint8_t  s_airbar;                   /* the bar's length on the screen */
static int8_t   s_dir;
static uint8_t  s_dir_age;
static bool     s_dirty, s_redraw;
static uint32_t s_t0;                       /* the intro began */
static uint16_t s_now, s_said;              /* the frame being drawn, in ms from there; its last sound */

/* The tune, our own: eighths, in half tones from B4; -1 is a rest */
static const int8_t TUNE[32] = { 5, -1, 8, 5, 10, -1, 8, 5, 3, -1, 6, 3, 8, -1, 6, 3, 1, 5, 8, 5, 12, -1, 10, 8, 10, 8, 5, 3, 5, -1, -1, -1 };
static const uint16_t PITCH[13] = { 494, 523, 554, 587, 622, 659, 698, 740, 784, 831, 880, 932, 988 };

enum { FX_NONE, FX_JUMP, FX_ITEM, FX_DEAD, FX_CLEAR };

static void sound_tick(void)                /* one step: 30 ms */
{
	bool quiet = RADIO_State() != RADIO_RX;   /* somebody is heard: no noise over it */

	if (s_fx) {
		uint8_t n = s_fx_t++, len = s_fx == FX_JUMP ? 14 : s_fx == FX_ITEM ? 4 : 22;
		uint16_t hz = s_fx == FX_JUMP ? (uint16_t)(500 + 40 * (n < 7 ? n : 14 - n)) : s_fx == FX_ITEM ? (uint16_t)(1200 + 250 * n)
		            : s_fx == FX_DEAD ? (uint16_t)(900 - 32 * n) : (uint16_t)(600 + 110 * (n % 6) + 20 * n);
		if (!(n & 1) && !quiet && s_keep.sound != SOUND_OFF)
			RADIO_Beep(hz, s_fx == FX_JUMP ? 20 : 50);
		if (s_fx_t >= len)
			s_fx = FX_NONE;
	}
	if (s_state == PLAY && ++s_note_t >= 7) {
		int8_t n = TUNE[s_note];
		s_note_t = 0;
		s_note = (uint8_t)((s_note + 1) % sizeof TUNE);
		if (n >= 0 && !s_fx && !quiet && s_keep.sound == SOUND_ALL)
			RADIO_Beep(PITCH[n], 150);
	}
}

static void fx(uint8_t what)
{
	s_fx = what;
	s_fx_t = 0;
}

static void show_score(void)
{
	char b[12];
	PutInt(b, (int)s_score);
	UI_TitleRight(b, COLOR_WARN);
}

static void add(uint32_t points)
{
	s_score += points;
	if (s_score >= s_extra) {
		s_extra += EXTRA_AT;
		if (s_lives < 9)
			s_lives++;
	}
	show_score();
}

static void bottom(const char *text, uint16_t color)
{
	UI_PrintPadded(text, 2, 118, color, COLOR_BG, 21);
}

static void show_line(void)                 /* below the air: the room and the lives, or what is going on */
{
	char b[24], *o;

	if (s_state == READY)
		bottom("READY? PRESS A KEY", COLOR_ACCENT);
	else if (s_state == PAUSE)
		bottom("PAUSED    MENU: GO ON", COLOR_WARN);
	else if (s_state == OVER)
		bottom("GAME OVER    MENU: OK", COLOR_TX);
	else if (s_state == DONE)
		bottom("ALL ROOMS!   MENU: ON", COLOR_RX);
	else {
		o = PutInt(b, s_room + 1);
		*o++ = ' ';
		o = Put(o, s_r->name);
		while (o < b + 17)
			*o++ = ' ';
		o = Put(o, "X ");
		PutInt(o, s_lives);
		bottom(b, COLOR_TEXT);
	}
}

static void show_air(bool all)
{
	uint8_t w = (uint8_t)(s_g.left * 100u / (s_r->air * 1000u / STEP_MS));
	uint16_t c = w < 25 ? COLOR_TX : COLOR_RX;

	if (all) {
		UI_PrintString("AIR", 2, 109, COLOR_DIM, COLOR_BG, 1);
		ST7735S_FillRect(24, 110, 100, 5, COLOR_FAINT);
		s_airbar = 0;
	}
	if (w > 100)
		w = 100;
	if (w == s_airbar)
		return;
	if (w < s_airbar)
		ST7735S_FillRect((uint8_t)(24 + w), 110, (uint8_t)(s_airbar - w), 5, COLOR_FAINT);
	if (w > s_airbar || w == 24)
		ST7735S_FillRect(24, 110, w, 5, c);
	s_airbar = w;
}

static void show_title(void)
{
	char b[24], *o;

	Clear("MEENER", "");
	PrintBig(18, "MEENER", COLOR_ACCENT);
	Print(3, "TEN ROOMS OF A MINE", COLOR_DIM);
	o = Put(b, "BEST   ");
	PutInt(o, (int)s_keep.best);
	Print(4, b, COLOR_WARN);
	o = Put(b, "UP/DN  ROOM ");
	PutInt(o, s_first + 1);
	Print(6, b, s_keep.room ? COLOR_TEXT : COLOR_FAINT);
	o = Put(b, "*      SOUND ");
	Put(o, s_keep.sound == SOUND_ALL ? "ALL" : s_keep.sound == SOUND_FX ? "NO TUNE" : "OFF");
	Print(7, b, COLOR_TEXT);
	if (s_in) {
		Print(8, "4 6 WALK, PTT JUMP", COLOR_TEXT);
		Print(9, "MENU   PLAY", COLOR_RX);
	} else
		Print(9, "NEEDS A NEWER SYSTEM", COLOR_TX);
}

static void room_enter(void)
{
	room_load(&s_g, s_room);
	for (uint8_t i = 0; i < s_round && i < 3; i++)   /* the mine again: less air */
		s_g.left = (uint16_t)(s_g.left - s_g.left / 5u);
	s_state = READY;
	s_dir = 0;
	s_dir_age = WALK_KEEP;
	s_hit = 0;
	s_ms = 0;
	s_redraw = true;
}

static void game_new(void)
{
	s_score = 0;
	s_extra = EXTRA_AT;
	s_lives = LIVES;
	s_round = 0;
	s_room = s_first;
	s_note = s_note_t = 0;
	room_enter();
}

static void keep_best(void)
{
	if (s_score > s_keep.best) {
		s_keep.best = s_score;
		s_dirty = true;
	}
}

static void keep_save(void)                 /* refused within 5 s of the last one: s_dirty stays and it is tried again */
{
	if (s_dirty && (!s_store || s_store->save(KEEP_KEY, &s_keep, sizeof s_keep) == sizeof s_keep))
		s_dirty = false;
}

static void claim(void)                     /* the contacts are the radio's again after a sleep: take them each time */
{
	if (s_in) {
		s_in->release(MY_KEYS);
		s_in->claim(MY_KEYS);
	}
}

static void enter(void)
{
	const InputFeature_t *in = (const InputFeature_t *)SYS_Feature(SYS_FEATURE_INPUT, 1);
	const StorageFeature_t *st = (const StorageFeature_t *)SYS_Feature(SYS_FEATURE_STORE, 1);

	s_in = in && in->size >= offsetof(InputFeature_t, release) + sizeof in->release ? in : 0;
	s_store = st && st->size >= offsetof(StorageFeature_t, save) + sizeof st->save ? st : 0;
	if (!s_store || s_store->load(KEEP_KEY, &s_keep, sizeof s_keep) != sizeof s_keep)
		memset(&s_keep, 0, sizeof s_keep);
	if (s_keep.room >= ROOMS)
		s_keep.room = 0;
	if (s_keep.sound > SOUND_OFF)
		s_keep.sound = SOUND_ALL;
	s_first = 0;
	s_state = INTRO;
	s_t0 = gAppsUptimeMs;
	s_said = 0;
	s_hit = 0;
	s_band = 0;
	s_r = &ROOM[0];
	claim();
}

static void leave(void)
{
	if (s_state != TITLE && s_state != INTRO)
		keep_best();
	keep_save();
	if (s_in)
		s_in->release(MY_KEYS);
}

/* ---------------------------------------------------------------- the intro */

/* About two seconds, any key ends it: a spark runs along a fuse and lights the rock, the charge goes off, and through the
 * hole come the name and the miner with a bat after him. Every pixel is worked out from the time, one band of the screen
 * a tick, so it takes as long on a slow radio, with fewer frames. */
#define T_BANG  650                         /* ms */
#define T_OPEN  720                         /* the flash is over */
#define T_RUN   1050
#define T_END   2300
#define BANDS   4
#define BAND_H  (LCD_HEIGHT / BANDS)
#define DEBRIS  28
#define FUSE_Y  70
#define NAME_X  10
#define NAME_Y  38
#define FLOOR_Y 108

static const uint8_t NAME[6][7] = {         /* 5 x 7, drawn 3 times as large */
	{ 0x11, 0x1B, 0x1F, 0x15, 0x11, 0x11, 0x11 }, { 0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F },
	{ 0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F }, { 0x11, 0x19, 0x19, 0x15, 0x13, 0x13, 0x11 },
	{ 0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F }, { 0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11 },
};

static uint32_t hash(uint32_t v)
{
	v = (v ^ 0x9E37u) * 2654435761u;
	return v ^ v >> 15;
}

static bool name_at(int x, int y)
{
	int c, i;

	x -= NAME_X;
	y -= NAME_Y;
	if (x < 0 || y < 0 || y >= 21)
		return false;
	c = x / 3;
	i = c / 6;
	return i < 6 && c % 6 < 5 && (NAME[i][y / 3] & 0x10u >> c % 6);
}

static uint16_t rock(int x, int y, int light)   /* light: 0 to 255 */
{
	int row = y >> 3, bx = x + (row & 1 ? 6 : 0);
	int v = 60 + (int)(hash((uint32_t)(bx / 12 * 31 + row * 977)) & 31u) + (int)(hash((uint32_t)(x * 131 + y * 7)) & 15u);

	if (!(y & 7) || !(bx % 12))
		v = 28;                             /* the cracks between the stones */
	v = v * light >> 8;
	return RGB565(v * 5 / 4, v, v * 3 / 4);
}

static uint16_t intro_pixel(int x, int y, int t)
{
	int dx = x - 64, dy = y - FUSE_Y, d2 = dx * dx + dy * dy;

	if (t < T_BANG) {                       /* the spark on its way */
		int sx = 56 * t / T_BANG, ex = x - sx, light = 230 - (ex * ex + dy * dy) / 5;

		if (dx >= -8 && dx < 8 && dy >= -7 && dy < 8)       /* three sticks and their band */
			return dy == -7 || (dx + 8) % 5 == 4 ? BLACK : dy >= -1 && dy <= 1 ? STONE : RED;
		if (dy == 0 && x > sx && x < 56)
			return RGB565(200, 184, 144);
		light += (int)(hash((uint32_t)t) & 31u);
		return light > 14 ? rock(x, y, light > 255 ? 255 : light) : rock(x, y, 14);
	}
	if (t >= T_OPEN) {                      /* the hole grows, its edge glows */
		int reach = (t - T_OPEN) / 4 - (int)(hash((uint32_t)((x >> 2) + (y >> 2) * 37)) & 15u);
		int hot = reach + 7;

		if (reach <= 0 || d2 >= reach * reach) {
			if (hot > 0 && d2 < hot * hot)
				return d2 < (hot - 4) * (hot - 4) ? YELLOW : ORANGE;
			return rock(x, y, 200);
		}
	} else
		return d2 < (t - T_BANG) * 60 ? WHITE : YELLOW;

	if (name_at(x, y)) {                    /* gold, and a glint that crosses it */
		int g = x + y - NAME_Y - (t - 1250) / 4;
		return g >= 0 && g < 9 ? WHITE : y < NAME_Y + 7 ? RGB565(255, 236, 120) : y < NAME_Y + 14 ? RGB565(248, 200, 48) : RGB565(208, 136, 24);
	}
	if (name_at(x - 2, y - 2))
		return RGB565(88, 48, 8);
	if (y >= FLOOR_Y && y < FLOOR_Y + 8)
		return TILE[C_PLAT] << (((y - FLOOR_Y) >> 1) * 4 + ((x >> 1) & 3)) & 0x8000u ? RED : BLACK;
	if (y >= FLOOR_Y - 20 && y < FLOOR_Y && t > T_RUN) {    /* he runs, twice as large as in the rooms */
		int mx = (t - T_RUN) * 160 / 1100 - 16, r = (y - (FLOOR_Y - 20)) >> 1, d = x - mx;
		if (d >= 0 && d < 16 && (MAN[t / 90 & 1 ? 2 : 1][r] & 0x80u >> (d >> 1)))
			return r < 2 ? YELLOW : r < 5 ? RGB565(248, 192, 152) : r < 8 ? BLUE : WHITE;
		d += 26;
		if (d >= 0 && d < 16 && r < 8 && (MOB[G_BAT][t / 120 & 1][r] & 0x80u >> (d >> 1)))
			return PURPLE;
	}
	return BLACK;
}

static void intro_band(uint8_t band)
{
	uint16_t line[LCD_WIDTH];
	int t = s_now, f = t - T_BANG;

	ST7735S_SetWindow(0, (uint8_t)(band * BAND_H), LCD_WIDTH, BAND_H);
	for (int y = band * BAND_H; y < (band + 1) * BAND_H; y++) {
		for (int x = 0; x < LCD_WIDTH; x++)
			line[x] = intro_pixel(x, y, t);
		if (t < T_BANG)                     /* sparks at the fuse's end */
			for (uint32_t i = 0; i < 10; i++) {
				uint32_t h = hash(i * 77u + (uint32_t)t);
				int sx = 56 * t / T_BANG + (int)(h & 15u) - 8, sy = FUSE_Y + (int)(h >> 5 & 15u) - 8;
				if (sy == y && sx >= 0 && sx < LCD_WIDTH)
					line[sx] = i & 1 ? WHITE : YELLOW;
			}
		else                                /* stones thrown out, falling */
			for (uint32_t i = 0; i < DEBRIS; i++) {
				uint32_t h = hash(i * 7919u + 5u);
				int size = 2 + (int)(h >> 24 & 3u);
				int sx = 64 + ((int)(h & 255u) - 128) * f / 900;
				int sy = FUSE_Y - (int)(h >> 9 & 127u) * f / 600 + f * f / 9000;
				if (y < sy || y >= sy + size)
					continue;
				for (int x = sx; x < sx + size; x++)
					if (x >= 0 && x < LCD_WIDTH)
						line[x] = f < 350 && (i & 1) ? ORANGE : i & 2 ? BROWN : STONE;
			}
		for (int x = 0; x < LCD_WIDTH; x++)
			ST7735S_PushPixel(line[x]);
	}
	ST7735S_End();
}

static void intro_sound(void)
{
	static const uint16_t HORN[4] = { 523, 659, 784, 1047 };
	int t = s_now, n;

	if (s_keep.sound == SOUND_OFF || RADIO_State() != RADIO_RX || (s_said && t < s_said + 60))
		return;
	if (t < T_BANG)                         /* the fuse hisses, */
		RADIO_Beep((uint16_t)(2400 + (hash((uint32_t)t) & 511u)), 15);
	else if (t < T_BANG + 420)              /* the charge rumbles, */
		RADIO_Beep((uint16_t)(420 - (t - T_BANG) / 2 + (int)(hash((uint32_t)t) & 63u)), 60);
	else {                                  /* and four notes for the name */
		n = (t - T_BANG - 420) / 130;
		if (n > 3 || (s_said && (s_said - T_BANG - 420) / 130 == n && s_said >= T_BANG + 420))
			return;
		RADIO_Beep(HORN[n], n == 3 ? 260 : 110);
	}
	s_said = (uint16_t)t;
}

static void intro_end(void)
{
	s_state = TITLE;
	s_band = 0;
	s_redraw = true;
}

static void intro_tick(void)
{
	if (!s_band) {                          /* a new frame: all its bands are of one moment */
		uint32_t t = gAppsUptimeMs - s_t0;
		if (s_hit || t >= T_END) {
			s_hit = 0;
			intro_end();
			return;
		}
		s_now = (uint16_t)t;
	}
	intro_sound();
	intro_band(s_band);
	s_band = (uint8_t)((s_band + 1) % BANDS);
}

static AppsResult_t key(KEY_Code_t k)
{
	if (s_state == INTRO && k != KEY_ACT_EXIT) {
		intro_end();
		return APPS_STAY;
	}
	if (k == KEY_ACT_EXIT) {
		if (s_state == TITLE || s_state == INTRO)
			return APPS_EXIT;
		if (s_state == PLAY) {              /* the first EXIT is a pause, so that a slip doesn't end a game */
			s_state = PAUSE;
			show_line();
			return APPS_STAY;
		}
		keep_best();
		s_state = TITLE;
		s_redraw = true;
		return APPS_STAY;
	}
	if (k == KEY_STAR) {
		s_keep.sound = (uint8_t)((s_keep.sound + 1) % 3);
		s_dirty = true;
		s_redraw = s_state == TITLE;
		return APPS_STAY;
	}
	if (s_state == TITLE) {
		if (k == KEY_ACT_UP || k == KEY_ACT_DOWN) {
			uint8_t n = (uint8_t)(s_keep.room + 1);
			s_first = (uint8_t)((s_first + (k == KEY_ACT_UP ? 1 : n - 1)) % n);
			s_redraw = true;
		} else if (k == KEY_ACT_MENU && s_in)
			game_new();
		return APPS_STAY;
	}
	if (k != KEY_ACT_MENU)
		return APPS_STAY;
	if (s_state == PLAY)
		s_state = PAUSE;
	else if (s_state == PAUSE) {
		s_state = PLAY;
		s_key_ms = gAppsUptimeMs;
	} else if (s_state == OVER) {
		s_state = TITLE;
		s_redraw = true;
		return APPS_STAY;
	} else if (s_state == DONE) {
		s_round++;
		s_room = 0;
		room_enter();
		return APPS_STAY;
	} else
		return APPS_STAY;
	show_line();
	return APPS_STAY;
}

/* what the keys say, for one step */
static void steer(int *dir, bool *jump)
{
	uint32_t d = s_in->down() | s_hit;
	int now = d & LEFT_KEYS ? -1 : d & RIGHT_KEYS ? 1 : 0;

	s_hit = 0;
	*jump = (d & JUMP_KEYS) != 0;
	if (now) {
		s_dir = (int8_t)now;
		s_dir_age = 0;
	} else if (s_dir_age < WALK_KEEP)
		s_dir_age++;
	/* PTT is seen together with 4 and 6, so with it the direction is what is held now */
	*dir = now ? now : *jump && !(d & INPUT_PTT) && s_dir_age < WALK_KEEP ? s_dir : 0;
}

static void play_step(void)
{
	Game_t old = s_g;
	int dir, ev;
	bool jump;

	steer(&dir, &jump);
	ev = game_step(&s_g, dir, jump);

	draw_move(old.x, old.y, s_g.x, s_g.y, 8, MAN_H);
	for (int i = 0; i < MAX_GUARD; i++)
		if (s_r->mob[i].hi) {
			int x0, y0, x1, y1;
			mob_at(&old, i, &x0, &y0);
			mob_at(&s_g, i, &x1, &y1);
			if (x0 != x1 || y0 != y1 || !(s_g.t & 7))
				draw_move(x0, y0, x1, y1, 8, 8);
		}
	for (int i = 0; i < MAX_ITEM; i++)
		if (((old.items ^ s_g.items) >> i & 1u) || ((s_g.items >> i & 1u) && !(s_g.t & 7)))
			draw(s_r->item[i][0] * CELL, s_r->item[i][1] * CELL, 6, 7);
	if (!s_g.items && (old.items || !(s_g.t & 7)))
		draw(s_r->ex * CELL, s_r->ey * CELL - 12, 8, 12);
	if (!old.air)                           /* what he stood on may have crumbled */
		draw((old.x + 1) & ~3, old.y + MAN_H, 3 * CELL, CELL);
	if (!(s_g.t & 3))
		for (unsigned i = 0; i < sizeof s_r->op / sizeof s_r->op[0]; i++) {
			const Op_t *o = &s_r->op[i];
			if (o->type == C_BELTL || o->type == C_BELTR)
				draw(o->x * CELL, o->y * CELL, o->len * CELL, CELL);
		}
	show_air(false);

	if (ev & EV_JUMP)
		fx(FX_JUMP);
	if (ev & EV_ITEM) {
		uint8_t lives = s_lives;
		add(100);
		fx(FX_ITEM);
		if (lives != s_lives)
			show_line();
	}
	if (ev & EV_DEAD) {
		fx(FX_DEAD);
		s_state = DYING;
		s_wait = 800;
	} else if (ev & EV_CLEAR) {
		fx(FX_CLEAR);
		s_state = CLEAR;
		s_wait = 700;
	}
}

static void step(void)
{
	sound_tick();
	switch (s_state) {
	case READY:                             /* it waits for the first key */
		if (s_hit) {
			s_state = PLAY;
			s_key_ms = gAppsUptimeMs;
			show_line();
		}
		break;
	case PLAY:
		play_step();
		if (s_in->down())
			s_key_ms = gAppsUptimeMs;
		else if (gAppsUptimeMs - s_key_ms > IDLE_MS && s_state == PLAY) {
			s_state = PAUSE;
			show_line();
		}
		break;
	case DYING:                             /* he blinks out */
		s_wait = s_wait > STEP_MS ? (uint16_t)(s_wait - STEP_MS) : 0;
		if (s_wait / 100u & 1u)
			draw(s_g.x, s_g.y, 8, MAN_H);
		else if (s_g.y >= 0 && s_g.y + MAN_H <= ROOM_H)
			ST7735S_FillRect((uint8_t)s_g.x, (uint8_t)(ROOM_Y + s_g.y), 8, MAN_H, RED);
		if (s_wait)
			break;
		if (--s_lives) {
			room_enter();
			break;
		}
		draw(s_g.x, s_g.y, 8, MAN_H);
		keep_best();
		s_state = OVER;
		show_line();
		break;
	case CLEAR:                             /* the air that is left is points */
		if (s_g.left) {
			uint16_t n = s_g.left > 40u ? 40u : s_g.left;
			s_g.left = (uint16_t)(s_g.left - n);
			add(n / 4u);
			show_air(false);
			break;
		}
		if ((s_wait = s_wait > STEP_MS ? (uint16_t)(s_wait - STEP_MS) : 0) != 0)
			break;
		if (s_room + 1 < ROOMS) {
			s_room++;
			if (s_room > s_keep.room) {
				s_keep.room = s_room;
				s_dirty = true;
			}
			room_enter();
		} else {
			add(2000);
			keep_best();
			s_state = DONE;
			show_line();
		}
		break;
	default:
		break;
	}
}

static AppsResult_t tick(bool full)
{
	if (full) {                             /* opened, or back from the help page or a sleep */
		claim();
		if (s_state == PLAY)
			s_state = PAUSE;
		s_redraw = true;
	}
	if (s_in) {
		InputEdge_t e[8];
		for (uint8_t n = s_in->edges(e, 8), i = 0; i < n; i++)
			if (e[i].down && (INPUT_BIT(e[i].contact) & MY_KEYS))
				s_hit |= INPUT_BIT(e[i].contact);
	}
	if (s_state == INTRO) {
		s_redraw = false;
		intro_tick();
		return APPS_STAY;
	}
	if (s_redraw) {
		s_redraw = false;
		if (s_state == TITLE) {
			s_band = 0;
			show_title();
		} else {
			Clear("MEENER", "");
			show_score();
			show_air(true);
			show_line();
			s_band = 1;
			s_hit = 0;
		}
		return APPS_STAY;
	}
	if (s_band) {                           /* the room in six parts, one a tick */
		draw(0, (s_band - 1) * 16, ROOM_W, 16);
		s_band = (uint8_t)(s_band < 6 ? s_band + 1 : 0);
		return APPS_STAY;
	}
	if (s_dirty && (s_state == TITLE || s_state == OVER || s_state == DONE))
		keep_save();
	s_ms = (uint16_t)(s_ms + APP_TICK_MS);
	if (s_ms >= STEP_MS) {
		s_ms = (uint16_t)(s_ms - STEP_MS);
		if (s_ms > STEP_MS)                 /* a slow tick: the game slows down, it doesn't jump ahead */
			s_ms = 0;
		step();
	}
	return APPS_STAY;
}

USER_APP("MEENER", enter, key, tick, leave,
	"4 6  WALK\nPTT  JUMP\n8  JUMP\n7 9  JUMP ASIDE\nMENU  PLAY/PAUSE\n*  SOUND\nUP/DN  FIRST ROOM\nEXIT  PAUSE/LEAVE\n"
	"TAKE ALL LAMPS, THEN\nGO TO THE DOOR.\nPTT DOES NOT SEND\nWHILE IT IS OPEN.");
