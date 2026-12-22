/* Title screen menu: a Mods item under Options.
 *
 * The title menu (sub_00138CAD updates it, sub_00136D10 draws it; this:
 * +0x18 cursor, +0x1C first row shown, +0x20 glow pulse, +0x90 sprite
 * renderer, +0x94 the title sprite array, +0x568 Challenge Mode unlocked)
 * is a list of three rows that scrolls to a fourth, Challenge Mode, once
 * that is unlocked. Each row is a 216x24 image from texture 25 of the title
 * sprites (3 New Game, 4 Load Game, 5 Options, 6 Challenge Mode; glowing
 * versions 11-14), drawn from the tables at 0x22A044 (rows) and 0x22A074
 * (glow for the cursor), with the tube (7, 8) at 0x22A104 behind the cursor
 * and the copyright (sprite 2) under it all at y 408.
 *
 * Here every row is shown without scrolling, Mods is the last row, and the
 * copyright moves to y 450. MODS is cut from the game's own letters: the
 * box's left end and "MOD" from Challenge Mode, "S" with the box's right end
 * from Options, and the same letters from the glowing versions. The title's
 * cursor helper (sub_000153B0, the input object's vtable +0x68) gets a
 * maximum one higher, and A on Mods is kept from the game's item switch
 * (Challenge Mode is case 3). */
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RECOMP_GENERATED_CODE
#include "recomp/gen/recomp_funcs.h"
#include "gv_mods.h"
#define TM_CURSOR       0x18u
#define TM_TOP          0x1Cu
#define TM_PULSE        0x20u
#define TM_RENDERER     0x90u
#define TM_SPRITES      0x94u
#define TM_CHALLENGE    0x568u
#define TM_ROWS         0x0022A044u    /* 3 rows when the top row is New Game */
#define TM_GLOW         0x0022A074u    /* glowing row for the cursor, 16 bytes each */
#define TM_TUBE         0x0022A104u    /* tube and its glow */
#define TM_TUBE_GLOW_COLOR 0x0022A11Cu
#define TM_TUBE_Y0      0x001EDB4Cu    /* float: the tube's y for the top row */
#define TM_ROW_Y0       312
#define TM_ROW_STEP     28
#define TM_COPYRIGHT_DY 42             /* 408 -> 450 */
#define TM_HIDDEN_CUR   5              /* the game's switch ignores cursor > 3 */
#define TM_CURSOR_RET_CHALLENGE 0x001392A2u   /* helper call with maximum 3 */
#define TM_CURSOR_RET_PLAIN     0x001392B0u   /* helper call with maximum 2 */
#define TM_DECIDE_RET   0x001390CEu    /* sub_00136860(0x10B) just before the switch */

void sub_000C3EA0(void);   /* the sprite renderer's draw-a-list method */
void sub_0011C7D0(void);   /* text renderer constructor (this; ret) */
void sub_0011CC70(void);   /* text renderer draw (this; alpha, text, 0, params, 1; ret 20) */
void sub_00136860(void);   /* the title menu's sounds (this; id; ret 4) */
uint32_t xbox_ContigAlloc(uint32_t size, uint32_t alignment);

/* The Mods pages (gv_mods.c: the pause menu's pages, in title mode). */
void gv_mods_title_open(void);
int gv_mods_title_is_open(void);
void gv_mods_title_close(void);
int gv_mods_title_row(void);
int gv_mods_title_count(void);
void gv_mods_title_set_row(int row);
int gv_mods_title_rows(const char **title, char items[][40]);
void gv_mods_title_a(void);
void gv_mods_title_b(void);
void gv_mods_title_slide(int dir);

/* The Mods pages on the title screen: the menu rows give way to the page's
 * title and rows in the game's font (a text renderer of our own, as the
 * pause menu makes one: 0x2103C bytes, sub_0011C7D0, drawn by sub_0011CC70
 * with the pause menu's parameters), the tube stretched behind the cursor
 * row (its brass ends kept, the glass widened). The title's input queries
 * are answered for it while the pages are open: decide (vtable +0x5C)
 * picks a row, cancel (+0x64) goes back a page, the other check (+0x00)
 * says no, and the cursor helper (+0x68) moves the page's cursor, so the
 * game's own repeat and move sound come with it; left/right slide. */
#define TM_TEXT_SIZE    0x2103Cu
#define TM_SND_DECIDE   0x10B
#define TM_SND_CANCEL   0x10D
#define TM_RET_IDLE     0x001390A7u
#define TM_RET_DECIDE   0x001390BAu
#define TM_RET_CANCEL   0x0013925Bu
#define TM_PAGE_Y       378          /* the page block's centre */
#define TM_LINE         24           /* the font's line height */
#define TM_CHAR         10           /* and character width */
#define TM_BOX_PAD      25           /* box edge to text */
#define TM_TUBE_OUT     30           /* tube end past the box edge */

static struct {
    uint32_t buf, sprites, list, params;
    uint32_t menu;
    uint64_t drawn_ms;
    int mods_chosen;           /* A on Mods */
    uint32_t text;             /* our text renderer */
} g_tm;

/* Our sprite objects (32 bytes: 1, texture, u0, v0, u1, v1, width, height),
 * texture coordinates in pixels of the 512x512 title texture. */
#define TM_PIECES 11
static const struct { int u0, v0, u1, v1; } k_tm_pieces[TM_PIECES] = {
    {  32, 168,  36, 192 },   /* 0: box left end (Challenge Mode) */
    { 131, 168, 170, 192 },   /* 1: "MOD" on the box */
    { 132, 144, 149, 168 },   /* 2: "S" and the box's right end (Options) */
    { 426, 168, 467, 192 },   /* 3: glowing "MOD" */
    { 431, 144, 441, 168 },   /* 4: glowing "S" */
    {   0, 192,  34, 232 },   /* 5: tube, left end */
    {  34, 192, 180, 232 },   /* 6: tube, glass (stretched) */
    { 180, 192, 216, 232 },   /* 7: tube, right end */
    {   0, 232,  34, 272 },   /* 8: tube glow, left end */
    {  34, 232, 180, 272 },   /* 9: tube glow, glass (stretched) */
    { 180, 232, 216, 272 },   /* 10: tube glow, right end */
};
static const int k_tm_piece_x[5] = { 290, 294, 333, 292, 335 };

static int tm_init(uint32_t game_sprites)
{
    if (g_tm.buf) {
        /* The title is loaded again after leaving a game, with a new texture
         * for its sprites. Our pieces copy the game's row sprite header (its
         * first word and texture), so follow it each time; copied once they
         * kept the first title's texture and the MODS row drew as a white box
         * (operator, 2026-12-17: New Game, quit, back at the title). */
        static int reported;
        for (int i = 0; i < TM_PIECES; i++) {
            uint32_t o = g_tm.sprites + 32u * i;
            uint32_t want[8];
            float f[6];
            f[0] = k_tm_pieces[i].u0 / 512.0f;
            f[1] = k_tm_pieces[i].v0 / 512.0f;
            f[2] = k_tm_pieces[i].u1 / 512.0f;
            f[3] = k_tm_pieces[i].v1 / 512.0f;
            f[4] = (float)(k_tm_pieces[i].u1 - k_tm_pieces[i].u0);
            f[5] = (float)(k_tm_pieces[i].v1 - k_tm_pieces[i].v0);
            want[0] = MEM32(game_sprites + 3 * 32);
            want[1] = MEM32(game_sprites + 3 * 32 + 4);
            memcpy(&want[2], f, sizeof(f));
            for (int w = 0; w < 8; w++) {
                if (MEM32(o + 4u * w) != want[w]) {
                    if (reported < 20) {
                        reported++;
                        fprintf(stderr, "[TITLE] Mods row: piece %d word %d was %08X, should be %08X (sprites %08X)\n",
                                i, w, MEM32(o + 4u * w), want[w], g_tm.sprites);
                    }
                    MEM32(o + 4u * w) = want[w];
                }
            }
        }
        return 1;
    }
    g_tm.buf = xbox_ContigAlloc(4096, 16);
    if (!g_tm.buf)
        return 0;
    g_tm.sprites = g_tm.buf;
    g_tm.list = g_tm.buf + 0x200;     /* list entries, 16 bytes each */
    g_tm.params = g_tm.buf + 0x400;   /* sprite draw params; text params at +0x20 */
    for (int i = 0; i < TM_PIECES; i++) {
        uint32_t o = g_tm.sprites + 32u * i;
        MEM32(o) = MEM32(game_sprites + 3 * 32);           /* as the game's rows */
        MEM32(o + 4) = MEM32(game_sprites + 3 * 32 + 4);   /* texture 25 */
        MEMF(o + 8) = k_tm_pieces[i].u0 / 512.0f;
        MEMF(o + 12) = k_tm_pieces[i].v0 / 512.0f;
        MEMF(o + 16) = k_tm_pieces[i].u1 / 512.0f;
        MEMF(o + 20) = k_tm_pieces[i].v1 / 512.0f;
        MEMF(o + 24) = (float)(k_tm_pieces[i].u1 - k_tm_pieces[i].u0);
        MEMF(o + 28) = (float)(k_tm_pieces[i].v1 - k_tm_pieces[i].v0);
    }
    fprintf(stderr, "[TITLE] Mods row: sprites at %08X (texture %u)\n", g_tm.sprites,
            MEM32(g_tm.sprites + 4));
    return 1;
}

/* One list entry: rectangle, colour, sprite index (in whichever array the
 * list is drawn with). */
static void tm_entry_flags(uint32_t e, int x0, int y0, int x1, int y1, uint32_t sprite,
                           uint32_t flags)
{
    MEM32(e) = ((uint32_t)(uint16_t)y0 << 16) | (uint16_t)x0;
    MEM32(e + 4) = ((uint32_t)(uint16_t)y1 << 16) | (uint16_t)x1;
    MEM32(e + 8) = 0xFFFFFFFFu;
    MEM32(e + 12) = (sprite << 16) | flags;   /* flags 0x100: additive, as the tube's glow */
}

static void tm_entry(uint32_t e, int x0, int y0, int x1, int y1, uint32_t sprite)
{
    tm_entry_flags(e, x0, y0, x1, y1, sprite, 0);
}

/* renderer->draw_list(sprites, params, list, count, 1), params = x, y,
 * layer 0x20, colour (multiplied into each entry's). */
static void tm_draw(uint32_t renderer, uint32_t sprites, float x, float y, uint32_t color,
                    uint32_t list, uint32_t count)
{
    uint32_t p = g_tm.params;
    MEMF(p) = x;
    MEMF(p + 4) = y;
    MEM32(p + 8) = 0x20;
    MEM32(p + 12) = color;
    PUSH32(g_esp, 1);
    PUSH32(g_esp, count);
    PUSH32(g_esp, list);
    PUSH32(g_esp, p);
    PUSH32(g_esp, sprites);
    PUSH32(g_esp, 0x00136D10u);   /* return address, popped by its ret */
    g_ecx = renderer;
    sub_000C3EA0();
}

static int tm_mods_row(uint32_t menu)
{
    return MEM32(menu + TM_CHALLENGE) ? 4 : 3;
}

/* A text renderer of our own, made as the pause menu makes its. */
static uint32_t tm_text_renderer(void)
{
    uint32_t o;
    if (g_tm.text)
        return g_tm.text;
    o = xbox_ContigAlloc(TM_TEXT_SIZE + 64, 16);
    if (!o)
        return 0;
    for (uint32_t i = 0; i < TM_TEXT_SIZE + 64; i += 4)
        MEM32(o + i) = 0;
    PUSH32(g_esp, 0x00136D10u);
    g_ecx = o;
    sub_0011C7D0();
    g_tm.text = o;
    fprintf(stderr, "[TITLE] text renderer at %08X\n", o);
    return o;
}

/* Text in the game's font and box, centred on (x, y), lines split by
 * '\r', with the pause menu's parameters (2, x, y, 1, 32, 32, colour). */
static void tm_text(float x, float y, uint32_t color, const char *str)
{
    uint32_t r = tm_text_renderer(), b = g_tm.buf + 0xA00u, p = g_tm.params + 0x20, one;
    float f1 = 1.0f;
    size_t n = strlen(str);
    if (!r)
        return;
    if (n > 0x5F0)
        n = 0x5F0;
    for (size_t i = 0; i < n; i++)
        MEM8(b + i) = (uint8_t)str[i];
    MEM8(b + n) = 0;
    MEM8(b + n + 1) = 0;
    MEM32(p) = 2;
    MEMF(p + 4) = x;
    MEMF(p + 8) = y;
    MEM32(p + 12) = 1;
    MEMF(p + 16) = 32.0f;
    MEMF(p + 20) = 32.0f;
    MEM32(p + 24) = color;
    memcpy(&one, &f1, 4);
    PUSH32(g_esp, 1);
    PUSH32(g_esp, p);
    PUSH32(g_esp, 0);
    PUSH32(g_esp, b);
    PUSH32(g_esp, one);
    PUSH32(g_esp, 0x00136D10u);
    g_ecx = r;
    sub_0011CC70();
}

/* The tube, `w` wide, centred on x 320, top at `y`: its ends as drawn, the
 * glass stretched; then its glow (additive) with the pulse. */
static void tm_tube(uint32_t renderer, int w, int y, uint32_t pulse)
{
    int x0 = 320 - w / 2, x1 = x0 + w;
    uint32_t e = g_tm.list + 16u * 16;
    for (int k = 0; k < 2; k++) {
        uint32_t first = k ? 8u : 5u, flags = k ? 0x100u : 0u;
        tm_entry_flags(e, x0, y, x0 + 34, y + 40, first, flags);
        tm_entry_flags(e + 16, x0 + 34, y, x1 - 36, y + 40, first + 1, flags);
        tm_entry_flags(e + 32, x1 - 36, y, x1, y + 40, first + 2, flags);
        tm_draw(renderer, g_tm.sprites, 0.0f, 0.0f, k ? pulse : 0xFFFFFFFFu, e, 3);
        e += 48;
    }
}

/* The open Mods page: one block of text in the game's font and box (as
 * the pause menu draws its pages): the page's title, then its rows; the
 * tube behind the cursor row, its brass ends just outside the box. The
 * font is 10 px a character and 24 px a line; the box is 25 px wider than
 * the text each side, the block centred on TM_PAGE_Y. */
static void tm_draw_page(uint32_t renderer, uint32_t pulse)
{
    char items[5][40], block[400];
    const char *title = "MODS";
    int n = gv_mods_title_rows(&title, items), row = gv_mods_title_row();
    int widest = (int)strlen(title), lines, w;
    size_t k = 0;
    float line0;
    if (row >= n)
        row = 0;
    k += (size_t)snprintf(block + k, sizeof(block) - k, "%s", title);
    for (int i = 0; i < n; i++) {
        int len = (int)strlen(items[i]);
        if (len > widest)
            widest = len;
        k += (size_t)snprintf(block + k, sizeof(block) - k, "\r%s", items[i]);
    }
    lines = n + 1;
    line0 = (float)TM_PAGE_Y - (float)TM_LINE * (float)(lines - 1) * 0.5f;
    w = TM_CHAR * widest + 2 * TM_BOX_PAD + 2 * TM_TUBE_OUT;
    tm_tube(renderer, w, (int)(line0 + (float)TM_LINE * (float)(row + 1)) - 20, pulse);
    tm_text(320.0f, (float)TM_PAGE_Y, 0xFFFFFFFFu, block);
}

/* A menu sound, as the title plays them. */
static void tm_sound(uint32_t id)
{
    if (!g_tm.menu)
        return;
    PUSH32(g_esp, id);
    PUSH32(g_esp, 0x00136D10u);
    g_ecx = g_tm.menu;
    sub_00136860();
}

/* The title's input queries while the pages are open (from the overrides
 * in recomp_manual.c). Each returns 1 when it answered for the title. */
int gv_title_query_idle(void)
{
    if (!gv_mods_title_is_open() || MEM32(g_esp) != TM_RET_IDLE)
        return 0;
    g_eax = 0;
    g_esp += 4;
    return 1;
}

/* After the real decide/cancel check ran for the title's call: act on it
 * and tell the title nothing was pressed. */
void gv_title_query_done(uint32_t ret, int cancel)
{
    if (!gv_mods_title_is_open() || ret != (cancel ? TM_RET_CANCEL : TM_RET_DECIDE))
        return;
    if (g_eax) {
        tm_sound(cancel ? TM_SND_CANCEL : TM_SND_DECIDE);
        if (cancel)
            gv_mods_title_b();
        else
            gv_mods_title_a();
    }
    g_eax = 0;
}

/* The title menu's draw (replaces sub_00136D10; this = ecx). */
void gv_title_draw(void)
{
    uint32_t m = g_ecx, renderer = MEM32(m + TM_RENDERER), game = MEM32(m + TM_SPRITES);
    uint32_t cur, pulse, c, e;
    int mods = tm_mods_row(m), challenge = mods == 4, y_m;
    float f;
    if (!tm_init(game))
        return;
    {
        static int once;
        uint32_t im = MEM32(0x00233D60u);
        if (!once++ && im)
            fprintf(stderr, "[TITLE] cursor helper: object %08X vtable %08X +0x68 = %08X\n",
                    im, MEM32(im), MEM32(MEM32(im) + 0x68));
    }
    {
        /* The pages belong to this showing of the menu: a new menu, or
         * one back after a gap (a demo, a game), starts with them shut. */
        uint64_t now = GetTickCount64();
        if (gv_mods_title_is_open() && (m != g_tm.menu || now - g_tm.drawn_ms > 500))
            gv_mods_title_close();
        g_tm.menu = m;
        g_tm.drawn_ms = now;
    }
    cur = MEM32(m + TM_CURSOR);
    if (cur == TM_HIDDEN_CUR)              /* A on Mods, last frame */
        MEM32(m + TM_CURSOR) = cur = (uint32_t)mods;
    if (cur > (uint32_t)mods)
        MEM32(m + TM_CURSOR) = cur = (uint32_t)mods;
    MEM32(m + TM_TOP) = 0;

    /* The glow pulse, as the game computes it. */
    c = (MEM32(m + TM_PULSE) + 1) & 0x3F;
    MEM32(m + TM_PULSE) = c;
    f = c < 16 ? (float)c * MEMF(0x001C378Cu)
               : MEMF(0x001C05C0u) - (float)(c - 16) * MEMF(0x001D437Cu);
    f *= MEMF(0x001B4EF8u);
    pulse = (((uint32_t)(int32_t)f & 0xFF) << 24) | 0xFFFFFFu;
    MEM32(TM_TUBE_GLOW_COLOR) = pulse;

    if (gv_mods_title_is_open()) {
        tm_draw_page(renderer, pulse);
        g_esp += 4;   /* ret */
        return;
    }

    tm_draw(renderer, game, 212.0f, MEMF(TM_TUBE_Y0) + (float)(TM_ROW_STEP * (int)cur),
            0xFFFFFFFFu, TM_TUBE, 2);
    tm_draw(renderer, game, 0.0f, 0.0f, 0xFFFFFFFFu, TM_ROWS, 3);
    y_m = TM_ROW_Y0 + TM_ROW_STEP * mods;
    e = g_tm.list;
    if (challenge) {
        tm_entry(e, 212, TM_ROW_Y0 + 3 * TM_ROW_STEP, 428, TM_ROW_Y0 + 3 * TM_ROW_STEP + 24, 6);
        tm_draw(renderer, game, 0.0f, 0.0f, 0xFFFFFFFFu, e, 1);
        e += 16;
    }
    for (int i = 0; i < 3; i++)
        tm_entry(e + 16u * i, k_tm_piece_x[i], y_m,
                 k_tm_piece_x[i] + k_tm_pieces[i].u1 - k_tm_pieces[i].u0, y_m + 24, (uint32_t)i);
    tm_draw(renderer, g_tm.sprites, 0.0f, 0.0f, 0xFFFFFFFFu, e, 3);
    e += 48;

    if (cur < 3) {
        tm_draw(renderer, game, 0.0f, 0.0f, pulse, TM_GLOW + 16u * cur, 1);
    } else if (challenge && cur == 3) {
        tm_entry(e, 211, TM_ROW_Y0 + 3 * TM_ROW_STEP, 427, TM_ROW_Y0 + 3 * TM_ROW_STEP + 24, 14);
        tm_draw(renderer, game, 0.0f, 0.0f, pulse, e, 1);
    } else {
        for (int i = 3; i < 5; i++)
            tm_entry(e + 16u * (i - 3), k_tm_piece_x[i], y_m,
                     k_tm_piece_x[i] + k_tm_pieces[i].u1 - k_tm_pieces[i].u0, y_m + 24,
                     (uint32_t)i);
        tm_draw(renderer, g_tm.sprites, 0.0f, 0.0f, pulse, e, 2);
    }
    g_esp += 4;   /* ret */
}

/* From the title's cursor helper sub_000153B0, before it runs. Returns 1
 * when the pages are open and the helper now moves their cursor. */
int gv_title_cursor(uint32_t ret)
{
    if (ret != TM_CURSOR_RET_CHALLENGE && ret != TM_CURSOR_RET_PLAIN)
        return 0;
    if (gv_mods_title_is_open()) {
        MEM32(g_esp + 4) = (uint32_t)gv_mods_title_row();
        MEM32(g_esp + 8) = (uint32_t)(gv_mods_title_count() - 1);
        return 1;
    }
    MEM32(g_esp + 8) += 1;   /* the maximum: one more row, Mods */
    return 0;
}

/* The title input object's "left pressed" / "right pressed" checks
 * (vtable +0x30 / +0x34: D-pad bits 0x04 / 0x08 on any pad, or the stick),
 * as its up/down (+0x28 / +0x2C) are read by the cursor helper. */
static int tm_input_check(uint32_t obj, uint32_t slot)
{
    void (*fn)(void) = recomp_lookup(MEM32(MEM32(obj) + slot));
    if (!fn)
        return 0;
    PUSH32(g_esp, 0x001392A2u);
    g_ecx = obj;
    fn();
    return g_eax != 0;
}

/* After the helper ran for the pages: their new row, the title's cursor
 * left where it was, and left/right on a slider row. */
void gv_title_cursor_done(uint32_t obj, uint32_t title_cursor)
{
    gv_mods_title_set_row((int)g_eax);
    if (tm_input_check(obj, 0x30))
        gv_mods_title_slide(-1);
    else if (tm_input_check(obj, 0x34))
        gv_mods_title_slide(+1);
    g_eax = title_cursor;
}

/* From sub_00136860 (a menu sound) on entry: the call just before the
 * title's item switch is A. On Mods the cursor is parked where the switch
 * ignores it, and the draw puts it back. */
void gv_title_decide(void)
{
    uint32_t m = g_ecx;
    if (MEM32(g_esp) != TM_DECIDE_RET || m != g_tm.menu)
        return;
    if (MEM32(m + TM_CURSOR) == (uint32_t)tm_mods_row(m)) {
        MEM32(m + TM_CURSOR) = TM_HIDDEN_CUR;
        g_tm.mods_chosen = 1;
        gv_mods_title_open();
        fprintf(stderr, "[TITLE] A on Mods: pages open\n");
    }
}

/* From the sprite record fill: the copyright (drawn by sub_00136C80,
 * return 0x136D02) goes to the bottom, below a fourth and fifth row. */
void gv_title_sprite(uint32_t rec, const uint32_t chain[4])
{
    if (chain[1] != 0x00136D02u)
        return;
    for (int k = 0; k < 4; k++)
        MEMF(rec + 0x24 + 8 * k) += (float)TM_COPYRIGHT_DY;
    if (gv_mods_title_is_open())
        for (int k = 0; k < 4; k++)
            MEM32(rec + 0x10 + 4 * k) &= 0x00FFFFFFu;   /* hidden under the pages */
}

/*
 * GV_SPRLOG=1: every 2D sprite record the game fills (sub_000C3BA0: record,
 * sprite, params, kind) is logged once per new combination of sprite, caller
 * chain and position as [SPRLOG], with the record's corners, colour and
 * layer and the sprite object's first 64 bytes. Used to find the title
 * menu's items, highlight and copyright. */

void gv_sprlog(uint32_t rec, const uint32_t chain[4], uint32_t spr, uint32_t kind)
{
    static int on = -1;
    static struct { uint32_t spr, chain[3]; int x, y; } k[600];
    static int nk;
    int x, y, i;
    if (on < 0)
        on = getenv("GV_SPRLOG") != NULL;
    if (!on || nk >= 600)
        return;
    x = (int)MEMF(rec + 0x20);
    y = (int)MEMF(rec + 0x24);
    for (i = 0; i < nk; i++)
        if (k[i].spr == spr && !memcmp(k[i].chain, chain, 12) && k[i].x == x && k[i].y == y)
            return;
    k[nk].spr = spr;
    memcpy(k[nk].chain, chain, 12);
    k[nk].x = x;
    k[nk].y = y;
    nk++;
    fprintf(stderr, "[SPRLOG] #%d ms=%llu spr %08X kind %08X chain %06X %06X %06X %06X "
            "corners (%.0f,%.0f) (%.0f,%.0f) (%.0f,%.0f) (%.0f,%.0f) col %08X layer %u\n  obj:",
            nk - 1, (unsigned long long)GetTickCount64(), spr, kind, chain[0], chain[1], chain[2],
            chain[3], MEMF(rec + 0x20), MEMF(rec + 0x24), MEMF(rec + 0x28), MEMF(rec + 0x2C),
            MEMF(rec + 0x30), MEMF(rec + 0x34), MEMF(rec + 0x38), MEMF(rec + 0x3C),
            MEM32(rec + 0x10), (unsigned)(MEM32(rec + 8) & 0xFFFF));
    for (i = 0; i < 16; i++)
        fprintf(stderr, " %08X", spr >= 0x10000 && spr < 0x04000000 ? MEM32(spr + 4 * i) : 0);
    fprintf(stderr, "\n");
}
