/* Prepared UI objects below 4 GiB (-no-pie). No renderer, game loop or ROM. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../hits.h"
#include "../../platform/platform.h"
#include "../item_strip.h"
int albw_strip_active(void) { return 0; }
int albw_strip_input(PlatInput *p, uint32_t edge, int ready)
{ (void)p; (void)edge; (void)ready; return 0; }

#define PTR(a) ((uint32_t)(uintptr_t)(a))
#define W(a,o) (*(uint32_t *)((uint8_t *)(a)+(o)))
#define F(a,o) (*(float *)((uint8_t *)(a)+(o)))
#define OPEN(a) ((a)[13] = (a)[14] = 3)
static _Alignas(4) uint8_t root[512], ui[1024], manager[180], freeze[64], pages[8];
static _Alignas(4) uint8_t box[8][32], pane[8][128], gear[128], body[336], items[820], warp[448], tab[112];
const uint32_t DAT_00476898 = 900;
static int visible, freezes, blocked, inspect;
static uint32_t cursor;
/* the game's cursor: object -> layout -> view -> base pane, and the frame pane found by name */
static _Alignas(4) uint8_t cursor_obj[32], cursor_layout[4], cursor_view[20], cursor_base[72], cursor_frame[72];
uint32_t *DAT_004501dc;
uint32_t func_005229AC(uint32_t layout, uint32_t *name)
{
    assert(layout == PTR(cursor_layout) && name == DAT_004501dc);
    return PTR(cursor_frame);
}
static uint32_t make_cursor(void)
{
    W(cursor_obj,0x1c) = PTR(cursor_layout);
    W(cursor_layout,0) = PTR(cursor_view);
    W(cursor_view,0x10) = PTR(cursor_base);
    return PTR(cursor_obj);
}
static int sounds;
const uint32_t DAT_004578f0 = 123;
const char s_SE_S_SELECT_004578f8[] = "SE_S_SELECT";
void func_00533078(uint32_t page, const uint32_t *name, unsigned flags)
{
    assert(page && !flags && name[0] == 123 && name[1] == PTR(s_SE_S_SELECT_004578f8));
    ++sounds;
}
/* Only the raw clamp and atan lookup are stand-ins. Link the actual
 * direction converter to exercise its two thresholds and diagonals. */
void func_003D4CD4(void *p) { (void)p; }
void func_003D4978(void *p) { (void)p; }
short *func_003D4C40(short *p, short *x, short *y, int a, int b)
{ *x = a; *y = b; return p; }
short *func_003D49C4(short *p, float *x, float *y, int a, int b, ...)
{ *x = a / 156.f; *y = b / 156.f; return p; }
int func_004905E0(float ratio)
{
    assert(ratio == 0 || ratio == 1);
    return ratio == 0 ? 0 : 0x20000000;
}
uint32_t data_007142C8[1], data_00712468[1], data_0070B850[1], data_00712450[1], data_0070B728[1];
const uint32_t DAT_0029d7d0 = 1234, DAT_001e3220 = 5678;
int albw_menu_input(PlatInput *, int);
void albw_menu_start(PlatInput *, int, int);
int albw_menu_page(void);
void albw_menu_info_key(PlatInput *, int);
int albw_menu_info_open(void);
extern uint32_t albw_input_reads;
uint32_t func_002BEEA8(uint32_t, uint32_t, uint32_t, uint32_t);
uint32_t func_00438C78(uint32_t);

void func_0014AE1C(uint32_t f, int v)
{
    assert(f == PTR(freeze) && freeze[34] != v);
    freezes += v ? 1 : -1;
    freeze[34] = v;
}
int func_00520B48(uint32_t p) { assert(p); return blocked; }
void func_0051A960(uint32_t u, uint32_t p) { assert(u == PTR(ui)); cursor = p; }
void func_00519098(uint32_t u) { assert(u == PTR(ui)); ++visible; }
void func_00518F7C(uint32_t u) { assert(u == PTR(ui)); --visible; }
void func_00463E98(uint32_t slot, int b, int c, int d)
{
    assert(slot == 123 && b == 1 && !c && !d);
    ++inspect;
}
static int items_tapped, gear_tapped;
uint32_t func_002BEEA8__decomp(uint32_t r, uint32_t b, uint32_t c, uint32_t d)
{
    if (W(root,0x140)) items_tapped += ((uint8_t *)(uintptr_t)W(root,0x140))[0x5f];
    if (W(root,0x130)) gear_tapped += ((uint8_t *)(uintptr_t)W(root,0x130))[0x5f];
    assert(!freeze[34] && !visible && r == PTR(root));
    return b + c + d;
}
uint32_t func_00438C78__decomp(uint32_t p) { return p; }
/* buttons with the rectangle the game gives them (rh_*, below): x0, y0, x1, y1 on the bottom screen */
enum { RH_CAP = 3 };
static _Alignas(4) uint8_t rh_pane[RH_CAP][128];
static float rh_rect[RH_CAP][4];
int func_004077E4(uint32_t p, float *pt)
{
    uint8_t *q = (uint8_t *)(uintptr_t)p;
    for (int i = 0; i < RH_CAP; ++i) {
        if (q != rh_pane[i]) continue;
        float x = pt[0] + 160, y = 120 - pt[1];   /* 00166720's point: x - 160, 120 - y */
        return x >= rh_rect[i][0] && x <= rh_rect[i][2] && y >= rh_rect[i][1] && y <= rh_rect[i][3];
    }
    return pt[0] >= F(q,84)-12 && pt[0] <= F(q,84)+12 &&
           pt[1] >= F(q,100)-10 && pt[1] <= F(q,100)+10;
}

static PlatInput input;
static int context;
static void poll(uint32_t keys, int screen, int mouse, int expect)
{
    input = (PlatInput){.held = keys, .screen = screen, .touch = mouse, .touch_x = 17, .touch_y = 19};
    if (keys & KEY_CPAD_RIGHT) input.cpad_x = 156;
    if (keys & KEY_CPAD_UP) input.cpad_y = 156;
    assert(albw_menu_input(&input, context) == expect);
    assert((input.held & (KEY_START|KEY_SELECT)) == (keys & (KEY_START|KEY_SELECT)));
    if (mouse) assert(input.touch && input.touch_x == 17 && input.touch_y == 19);
}

static void reachability(AlbwHit *h, int n)
{
    /* Include the incoming move in each search state. A remembered
     * return can override the default edge on a ragged row. */
    for (int start = 0; start < n; ++start) {
        struct State { int at; AlbwMove last; } q[1 + 10*10*4] = {{start,{0}}};
        int seen[10][10][4] = {0}, len = 1, reached = 1 << start;
        for (int i = 0; i < len; ++i) {
            int at = q[i].at;
            for (int d = 0; d < 4; ++d) {
                AlbwMove last = q[i].last;
                int j = albw_neighbor(h,n,at,(d==0)-(d==1),(d==2)-(d==3),&last);
                if (at == j || seen[at][j][d]) continue;
                seen[at][j][d] = 1;
                reached |= 1 << j;
                q[len++] = (struct State){j,last};
            }
        }
        assert(reached == (1 << n) - 1);
    }
}

/* Field map. Order is the live hit list. */
static void field_map(void)
{
    const AlbwHit map[] = {
        {26,148,52,56,1}, {145,104,184,184,2},
        {29,225,59,28,3}, {124,225,130,28,4},
        {25,26,50,52,5}, {250,184,40,40,6},
        {285,138,68,64,7}, {254,217,130,44,8}
    };
    /* Also cover the map layouts from #72 with and without the area
     * pane, Maiamai, switch and bell. A locked switch is absent. */
    for (int flags = 0; flags < 16; flags++) {
        AlbwHit h[10];
        int n = 0, bell = flags & 1;
        h[n++] = (AlbwHit){22,20,40,40,1};
        h[n++] = (AlbwHit){22,142,36,40,2};
        h[n++] = (AlbwHit){288,135,46,46,3};
        h[n++] = (AlbwHit){bell ? 124 : 80,226,124,26,4};
        h[n++] = (AlbwHit){bell ? 255 : 240,226,128,26,5};
        if (bell) h[n++] = (AlbwHit){28,226,52,26,6};
        if (flags & 2) h[n++] = (AlbwHit){22,72,40,40,7};
        if (flags & 4) h[n++] = (AlbwHit){247,178,40,40,8};
        if (flags & 8) h[n++] = (AlbwHit){145,104,184,184,9};
        reachability(h,n);
    }
    /* Up, Down, Left, Right. A blocked direction keeps focus. */
    const int next[8][4] = {
        {4,2,0,3}, {1,3,0,5}, {0,2,2,3}, {1,3,2,7},
        {4,0,4,1}, {6,7,1,5}, {6,5,1,6}, {5,7,3,7}
    };
    for (int mask = 1; mask < 256; ++mask) {
        AlbwHit h[8];
        int n = 0;
        for (int i = 0; i < 8; ++i)
            if (mask & (1 << i)) h[n++] = map[i];
        reachability(h,n);
        for (int i = 0; i < n; ++i) {
            for (int d = 0; d < 4; ++d) {
                int dx = (d == 3) - (d == 2), dy = (d == 1) - (d == 0);
                AlbwMove move = {0};
                int j = albw_neighbor(h,n,i,dx,dy,&move);
                if (n == 8) assert(j == next[i][d]);
                if (j != i) assert(albw_neighbor(h,n,j,-dx,-dy,&move) == i);
            }
        }
    }
}

/* plat_poll's order: Start / Select first, then the menu. Returns what the game gets to hold. */
static uint32_t start(uint32_t keys, int on, int ctx, int open)
{
    input = (PlatInput){.held = keys};
    albw_menu_start(&input, ctx, on);
    assert(albw_menu_input(&input, ctx) == open);
    return input.held;
}

static void start_items(void)
{
    static _Alignas(4) uint8_t items_tab[112];
    W(root,0x140) = PTR(items_tab);
    W(root,0x158) = PTR(items);
    /* Off, or where Items cannot open: both keys reach the game as they are. */
    assert(start(KEY_START,0,MENU_FIELD,0) == KEY_START && start(0,0,MENU_FIELD,0) == 0);
    assert(start(KEY_SELECT,0,MENU_FIELD,0) == KEY_SELECT && start(0,0,MENU_FIELD,0) == 0);
    assert(start(KEY_START,1,MENU_TITLE,0) == KEY_START && start(0,1,MENU_TITLE,0) == 0);
    assert(start(KEY_START,1,MENU_NO_PLAYER,0) == KEY_START && start(0,1,MENU_FIELD,0) == 0);
    assert(start(KEY_START,1,MENU_BLOCKED,0) == KEY_START && start(0,1,MENU_FIELD,0) == 0);
    freeze[34] = 2;
    assert(start(KEY_START,1,MENU_FIELD,0) == KEY_START && start(0,1,MENU_FIELD,0) == 0);
    freeze[34] = 0;
    /* Select is the Pause's Start, held across its opening. */
    assert(start(KEY_SELECT,1,MENU_FIELD,0) == KEY_START);
    assert(start(KEY_SELECT,1,MENU_BLOCKED,0) == KEY_START);
    assert(start(0,1,MENU_FIELD,0) == 0);
    /* Start taps the Items tab once the game runs the page, and never shows. */
    assert(start(KEY_START,1,MENU_FIELD,1) == 0 && !input.touch && !freezes);
    items_tapped = 0;
    assert(func_002BEEA8(PTR(root),1,2,3) == 6);
    assert(items_tapped == 1 && !items_tab[0x5f]);
    assert(start(KEY_START|KEY_A|KEY_DUP|KEY_SELECT,1,MENU_FIELD,1) == 0);
    root[120] = 4; /* the game opened it */
    root[156] = 6;
    func_002BEEA8(PTR(root),1,2,3);
    assert(items_tapped == 1);
    assert(start(KEY_START,1,MENU_FIELD,1) == 0);
    assert(start(0,1,MENU_FIELD,1) == 0);
    assert(start(KEY_DUP,1,MENU_FIELD,1) == KEY_DUP);
    assert(start(KEY_SELECT,1,MENU_FIELD,1) == 0); /* no Pause over the Items */
    /* Start again: the original close, through B. */
    start(KEY_START,1,MENU_FIELD,1);
    assert(input.held == KEY_B);
    ++albw_input_reads;
    assert(start(KEY_START,1,MENU_FIELD,1) == 0);
    root[120] = root[156] = 0;
    assert(start(KEY_START,1,MENU_FIELD,0) == 0); /* closed: the same press does nothing more */
    assert(start(0,1,MENU_FIELD,0) == 0);
    /* No Items page yet (the game ignores the tab): the map, as with SCREEN. */
    assert(start(KEY_START,1,MENU_FIELD,1) == 0 && !freezes);
    albw_input_reads += 46;
    assert(start(0,1,MENU_FIELD,1) == 0 && freezes == 1);
    assert(start(KEY_START,1,MENU_FIELD,0) == 0 && !freezes && !visible);
    assert(start(0,1,MENU_FIELD,0) == 0);
    /* B or a scene change while it opens: nothing stays behind. */
    start(KEY_START,1,MENU_FIELD,1);
    start(KEY_B,1,MENU_FIELD,0);
    start(0,1,MENU_FIELD,0);
    start(KEY_START,1,MENU_FIELD,1);
    start(KEY_START,1,MENU_BLOCKED,0);
    start(0,1,MENU_FIELD,0);
    items_tapped = 0;
    func_002BEEA8(PTR(root),1,2,3);
    assert(!items_tapped);
    W(root,0x140) = W(root,0x158) = 0;
}

/* One poll after the game has read the pad once. */
static uint32_t next_read(uint32_t keys, int open)
{
    ++albw_input_reads;
    return start(keys,1,MENU_FIELD,open);
}

/* L and R turn the pages: Items, Map, Gear. */
static void page_turning(void)
{
    static _Alignas(4) uint8_t items_tab[112], gear_tab[112];
    W(root,0x140) = PTR(items_tab);
    W(root,0x130) = PTR(gear_tab);
    W(root,0x158) = PTR(items);
    items_tapped = 0;
    next_read(KEY_START,1);
    func_002BEEA8(PTR(root),1,2,3);
    assert(items_tapped == 1);
    root[120] = 4; root[156] = 6;                   /* Items is open */
    next_read(0,1);

    assert(next_read(KEY_R,1) == KEY_B);            /* R: the game closes it */
    assert(next_read(KEY_R,1) == 0);
    root[120] = root[156] = 0;
    next_read(0,1);
    assert(!freezes);                               /* the map settles first */
    albw_input_reads += 15;
    next_read(0,1);
    assert(freezes == 1 && visible);                /* then it is paused, with the cursor */
    next_read(0,1);

    assert(next_read(KEY_L,1) == 0);                /* L: back to Items */
    assert(!freezes && !visible);
    func_002BEEA8(PTR(root),1,2,3);
    assert(items_tapped == 2 && !gear_tab[0x5f]);
    root[120] = 4; root[156] = 6;
    next_read(0,1);
    assert(next_read(KEY_START,1) == KEY_B);        /* Start still closes everything */
    root[120] = root[156] = 0;
    assert(next_read(0,0) == 0 && !freezes && !visible);

    /* Off in the field: L and R belong to the game. */
    assert(next_read(KEY_R,0) == KEY_R && next_read(0,0) == 0);
    W(root,0x140) = W(root,0x130) = W(root,0x158) = 0;
}

/* One poll with the description key handled first, as plat_poll does. Returns what the game is left with. */
static uint32_t info_keys(uint32_t keys)
{
    PlatInput p = { .held = keys };
    albw_menu_info_key(&p, 1);
    return p.held;
}

/* Y shows the description of the selected item; Y, A or B only puts it away. */
static void description_popup(void)
{
    static _Alignas(4) uint8_t items_tab[112], window[32];
    uint32_t old_window = W(ui,0x70);
    W(root,0x140) = PTR(items_tab);
    W(root,0x158) = PTR(items);
    W(ui,0x70) = PTR(window);

    assert(albw_menu_page() == ALBW_PAGE_NONE);
    assert(info_keys(KEY_Y) == KEY_Y && info_keys(0) == 0);   /* in the field Y is the item */

    next_read(KEY_START,1);
    func_002BEEA8(PTR(root),1,2,3);
    root[120] = 4; root[156] = 6;
    next_read(0,1);
    assert(albw_menu_page() == ALBW_PAGE_ITEMS);
    assert(info_keys(KEY_A) == KEY_A && info_keys(0) == 0);   /* A still sets the item */

    assert(info_keys(KEY_Y) == 0 && info_keys(0) == 0);
    window[13] = window[14] = 3;
    assert(!albw_menu_info_open());                           /* an empty slot has none, now or later */
    window[13] = window[14] = 0;
    assert(info_keys(KEY_B) == KEY_B && info_keys(0) == 0);   /* no popup: B is the menu's */

    window[13] = window[14] = 3;
    assert(info_keys(KEY_Y) == 0 && info_keys(KEY_Y) == 0);
    assert(albw_menu_info_open());
    info_keys(0);
    assert(info_keys(KEY_B) == 0 && info_keys(KEY_B) == 0);   /* B closes the popup, not the menu */
    assert(!albw_menu_info_open());
    info_keys(0);
    assert(info_keys(KEY_B) == KEY_B);
    info_keys(0);

    /* Gear: the first press selects a piece, later ones ask the game for the description. */
    static _Alignas(4) uint8_t gear_page[128], gear_body[336];
    uint32_t old_page = W(ui,0x54);
    W(ui,0x54) = PTR(gear_page);
    W(gear_page,0x78) = PTR(gear_body);
    W(gear_body,0x130) = 26;
    root[120] = 3;
    assert(info_keys(KEY_Y) == KEY_DRIGHT && info_keys(KEY_Y) == KEY_DRIGHT);   /* until the game reads it */
    ++albw_input_reads;
    assert(info_keys(KEY_Y) == 0);
    assert(albw_menu_info_open());
    info_keys(0);
    assert(info_keys(KEY_Y) == 0 && !albw_menu_info_open());
    info_keys(0);
    W(gear_body,0x130) = 2;
    assert(info_keys(KEY_Y) == KEY_A);
    ++albw_input_reads;
    assert(info_keys(KEY_Y) == 0);
    info_keys(0);
    root[120] = 4;

    /* A message needs the top screen: no still picture over it. */
    static _Alignas(4) uint8_t modal[32];
    uint32_t old_modal = W(ui,0xa0);
    W(ui,0xa0) = PTR(modal);
    modal[13] = modal[14] = 3;
    assert(albw_menu_page() == ALBW_PAGE_NONE);
    modal[13] = modal[14] = 0;
    W(ui,0x54) = old_page;

    assert(next_read(KEY_START,1) == KEY_B);
    root[120] = root[156] = 0;
    next_read(0,0);
    assert(albw_menu_page() == ALBW_PAGE_NONE);
    info_keys(0);
    assert(!albw_menu_info_open());

    /* A scene starting before Items has opened gets its controls back, and no overlay. */
    next_read(0,0);
    next_read(KEY_START,1);
    modal[13] = modal[14] = 3;
    assert(next_read(0,0) == 0 && next_read(KEY_A,0) == KEY_A);
    modal[13] = modal[14] = 0;
    next_read(0,0);
    W(ui,0xa0) = old_modal;
    W(root,0x140) = W(root,0x158) = 0;
    W(ui,0x70) = old_window;
}

/* plat_poll's order (platform.c): Start / Select, the description key, then the menu. on: single-screen mode.
 * touch: a stylus or mouse contact. Returns what the game is left with. */
static int ss_x = 17, ss_y = 19;   /* where a contact is */
static uint32_t ss_poll(uint32_t keys, int touch, int on, int open)
{
    input = (PlatInput){.held = keys | (touch ? KEY_TOUCH : 0), .touch = touch, .touch_x = ss_x, .touch_y = ss_y};
    albw_menu_start(&input, MENU_FIELD, on);
    albw_menu_info_key(&input, on);
    int got = albw_menu_input(&input, MENU_FIELD);
    assert(open < 0 || got == open);   /* open < 0: either */
    return input.held;
}
/* the same, after the game has read the pad once */
static uint32_t ss_read(uint32_t keys, int touch, int on, int open)
{
    ++albw_input_reads;
    return ss_poll(keys, touch, on, open);
}

static _Alignas(4) uint8_t rv_items_tab[112], rv_gear_tab[112], rv_window[32], rv_gear_page[128], rv_gear_body[336];
static uint32_t rv_old_window, rv_old_gear;
static void rv_setup(void)
{
    rv_old_window = W(ui,0x70);
    rv_old_gear = W(ui,0x54);
    W(root,0x140) = PTR(rv_items_tab);
    W(root,0x130) = PTR(rv_gear_tab);
    W(root,0x158) = PTR(items);
    W(ui,0x70) = PTR(rv_window);
    W(ui,0x54) = PTR(rv_gear_page);
    W(rv_gear_page,0x78) = PTR(rv_gear_body);
    rv_window[13] = rv_window[14] = 0;
    items_tapped = gear_tapped = 0;
}
static void rv_teardown(void)
{
    W(root,0x140) = W(root,0x130) = W(root,0x158) = 0;
    W(ui,0x70) = rv_old_window;
    W(ui,0x54) = rv_old_gear;
}
/* the game opens the page whose tab was tapped */
static void rv_open(int state)
{
    root[120] = state;
    root[156] = state == 4 ? 6 : 0;
    ss_read(0,0,1,1);
}
static void rv_open_items(void)
{
    ss_read(KEY_START,0,1,1);
    func_002BEEA8(PTR(root),1,2,3);
    rv_open(4);
    assert(items_tapped == 1 && albw_menu_page() == ALBW_PAGE_ITEMS);
    items_tapped = 0;
}
/* Start closes the page (B); the game shows the field again */
static void rv_close(void)
{
    ss_read(0,0,1,1);
    assert(ss_read(KEY_START,0,1,1) == KEY_B);
    root[120] = root[156] = 0;
    ss_read(0,0,1,0);
    ss_read(0,0,1,0);
    assert(albw_menu_page() == ALBW_PAGE_NONE && !albw_menu_info_open() && !freezes && !visible);
}

/* Gear: Y on a piece not found yet. The game shows no description for it (00463E98 hides the window), so no
 * popup; a later move to a piece that has one must not open the popup unasked (#173 review F5). */
static void gear_unowned_info(void)
{
    rv_setup();
    rv_open_items();
    root[120] = 3;                                      /* Gear, a piece selected */
    W(rv_gear_body,0x130) = 2;
    assert(albw_menu_page() == ALBW_PAGE_GEAR);
    assert(ss_read(KEY_Y,0,1,1) == KEY_A);              /* asks the game for the description */
    assert(ss_poll(KEY_Y,0,1,1) == KEY_A);              /* until the game has read it */
    assert(ss_read(KEY_Y,0,1,1) == 0);
    ss_read(0,0,1,1);
    ss_read(0,0,1,1);
    assert(!albw_menu_info_open());                     /* not found yet: none */
    assert(ss_read(KEY_DRIGHT,0,1,1) == KEY_DRIGHT);    /* the next piece */
    rv_window[13] = rv_window[14] = 3;                  /* the game shows its description */
    ss_read(0,0,1,1);
    assert(!albw_menu_info_open());
    assert(ss_read(KEY_B,0,1,1) == KEY_B);              /* no popup: B is the menu's */
    ss_read(0,0,1,1);
    /* Y now: the popup, for the piece shown */
    assert(ss_read(KEY_Y,0,1,1) == KEY_A);
    ss_read(KEY_Y,0,1,1);
    ss_read(0,0,1,1);
    assert(albw_menu_info_open());
    assert(ss_read(KEY_Y,0,1,1) == 0 && !albw_menu_info_open());
    ss_read(0,0,1,1);
    rv_window[13] = rv_window[14] = 0;
    root[120] = 4;
    rv_close();
    rv_teardown();
}

/* Single-screen mode off and on again (F9, or an Android phone turned) with Items open and the popup up: the
 * popup does not come back by itself, and a Y it took stays the popup's until let go (#173 review F4). */
static void info_mode_switch(void)
{
    rv_setup();
    rv_open_items();
    rv_window[13] = rv_window[14] = 3;                  /* the selected item's description */
    assert(ss_read(KEY_Y,0,1,1) == 0 && albw_menu_info_open());
    assert(ss_read(KEY_Y,0,0,1) == 0);                  /* off: Y still held, still not the game's */
    assert(!albw_menu_info_open());
    assert(ss_read(KEY_Y,0,0,1) == 0);
    ss_read(0,0,0,1);
    ss_read(0,0,1,1);                                   /* on again */
    assert(!albw_menu_info_open());
    assert(ss_read(KEY_B,0,1,1) == KEY_B);              /* no popup: B is the menu's */
    ss_read(0,0,1,1);
    /* off and on between two polls, with Y held across */
    assert(ss_read(KEY_Y,0,1,1) == 0 && albw_menu_info_open());
    ss_read(0,0,1,1);
    assert(ss_read(KEY_Y,0,1,1) == 0 && !albw_menu_info_open());   /* Y closes it, and is held */
    assert(ss_read(KEY_Y,0,0,1) == 0);
    assert(ss_read(KEY_Y,0,1,1) == 0 && !albw_menu_info_open());
    ss_read(0,0,1,1);
    /* a Gear key not yet read when it goes off is not sent */
    root[120] = 3;
    W(rv_gear_body,0x130) = 2;
    rv_window[13] = rv_window[14] = 0;
    assert(ss_read(KEY_Y,0,1,1) == KEY_A);
    assert(ss_poll(KEY_Y,0,0,1) == 0 && !albw_menu_info_open());
    ss_read(0,0,0,1);
    rv_window[13] = rv_window[14] = 3;
    ss_read(0,0,1,1);
    assert(!albw_menu_info_open());
    rv_window[13] = rv_window[14] = 0;
    root[120] = 4;
    rv_close();
    rv_teardown();
}

/* The popup up, a new touch (a mouse click, or on Android a finger on the bottom screen: the stylus) puts it away,
 * and the page under it never sees that contact: no touch and no KEY_TOUCH until it is let go. A contact already
 * held when the popup comes up is the popup's too from then on, until let go, and does not close it. Keys stay
 * the page's: a direction moves the selection (the popup follows it) and X sets the item described (#173 review
 * F2). */
static void info_touch(void)
{
    rv_setup();
    rv_open_items();
    rv_window[13] = rv_window[14] = 3;                  /* the selected item's description */
    assert(ss_read(KEY_Y,0,1,1) == 0 && albw_menu_info_open());
    ss_read(0,0,1,1);
    assert(ss_read(KEY_DDOWN,0,1,1) == KEY_DDOWN && albw_menu_info_open());   /* the next item */
    assert(ss_read(KEY_X,0,1,1) == KEY_X && albw_menu_info_open());           /* sets the item described */
    ss_read(0,0,1,1);
    /* a tap on the popup: closes it, and is swallowed */
    assert(ss_read(0,1,1,1) == 0 && !input.touch && !albw_menu_info_open());
    assert(ss_poll(0,1,1,1) == 0 && !input.touch);
    /* a finger held and slid over the page: still the popup's */
    for (int i = 0; i < 20; ++i) {
        ss_x = 20 + 14 * i, ss_y = 40 + 9 * i;
        assert(ss_read(0,1,1,1) == 0 && !input.touch);
    }
    ss_x = 17, ss_y = 19;
    assert(ss_read(0,0,1,1) == 0);                      /* let go */
    assert(ss_read(0,1,1,1) == KEY_TOUCH && input.touch && input.touch_x == 17);   /* the next is the page's */
    assert(ss_read(0,0,1,1) == 0);
    /* a tap shorter than one read: closes it, and the game never sees it */
    assert(ss_read(KEY_Y,0,1,1) == 0 && albw_menu_info_open());
    ss_read(0,0,1,1);
    assert(ss_read(0,1,1,1) == 0 && !input.touch && !albw_menu_info_open());
    assert(ss_poll(0,0,1,1) == 0);
    assert(ss_read(0,0,1,1) == 0);

    /* A contact the game has read, then Y: no popup over it (taking it away there would be a release on what it
     * touched: info_touch_read), and Y is not the game's either. The contact stays the page's. */
    assert(ss_read(0,1,1,1) == KEY_TOUCH && input.touch);   /* on the page, no popup */
    assert(ss_read(KEY_Y,1,1,1) == KEY_TOUCH && input.touch_x == 17 && !albw_menu_info_open());
    ss_x = 200, ss_y = 150;
    assert(ss_read(KEY_Y,1,1,1) == KEY_TOUCH && input.touch_x == 200 && !albw_menu_info_open());
    ss_x = 17, ss_y = 19;
    assert(ss_read(KEY_Y,0,1,1) == 0 && !albw_menu_info_open());   /* let go; Y still held: still not the game's */
    ss_read(0,0,1,1);
    assert(ss_read(KEY_Y,0,1,1) == 0 && albw_menu_info_open());    /* Y again: the popup */
    ss_read(0,0,1,1);
    assert(ss_read(KEY_B,0,1,1) == 0 && !albw_menu_info_open());
    ss_read(0,0,1,1);
    /* Y and a new contact in the same poll: Y wins, and the contact is the popup's until let go, even once Y has
     * closed it */
    assert(ss_read(KEY_Y,1,1,1) == 0 && !input.touch && albw_menu_info_open());
    ss_read(0,1,1,1);
    assert(ss_read(KEY_Y,1,1,1) == 0 && !input.touch && !albw_menu_info_open());
    assert(ss_read(0,1,1,1) == 0 && !input.touch);
    assert(ss_read(0,0,1,1) == 0);
    assert(ss_read(0,1,1,1) == KEY_TOUCH && input.touch);
    ss_read(0,0,1,1);

    /* the mode turned off while the popup holds a contact: still swallowed until let go */
    assert(ss_read(KEY_Y,0,1,1) == 0 && albw_menu_info_open());
    ss_read(0,0,1,1);
    assert(ss_read(0,1,1,1) == 0 && !albw_menu_info_open());
    assert(ss_read(0,1,0,1) == 0 && !input.touch);
    ss_read(0,0,0,1);
    assert(ss_read(0,1,0,1) == KEY_TOUCH && input.touch);
    ss_read(0,0,0,1);
    ss_read(0,0,1,1);

    /* Asked for but hidden (an empty slot): a touch is the page's, and the popup does not come back over it */
    assert(ss_read(KEY_Y,0,1,1) == 0 && albw_menu_info_open());
    ss_read(0,0,1,1);
    rv_window[13] = rv_window[14] = 0;
    assert(ss_read(0,1,1,1) == KEY_TOUCH && input.touch);
    rv_window[13] = rv_window[14] = 3;                  /* the item touched is described */
    assert(ss_read(0,1,1,1) == KEY_TOUCH && input.touch && !albw_menu_info_open());
    ss_read(0,0,1,1);
    assert(ss_read(KEY_B,0,1,1) == KEY_B);              /* no popup: B is the menu's */
    ss_read(0,0,1,1);

    /* Gear: Y with a new touch on a piece not found yet: Y wins (whether a description comes is not known yet), so the
     * contact is the popup's until let go, though none comes up */
    rv_window[13] = rv_window[14] = 0;
    root[120] = 3;
    W(rv_gear_body,0x130) = 2;
    assert(ss_read(KEY_Y,1,1,1) == KEY_A && !input.touch);
    assert(ss_read(KEY_Y,1,1,1) == 0 && !input.touch);
    for (int i = 0; i < 4; ++i) assert(ss_read(0,1,1,1) == 0 && !input.touch);
    assert(!albw_menu_info_open());
    ss_read(0,0,1,1);
    assert(ss_read(0,1,1,1) == KEY_TOUCH && input.touch);   /* the next is the page's */
    ss_read(0,0,1,1);
    /* one that has a description: the popup, and a tap puts it away */
    rv_window[13] = rv_window[14] = 3;
    assert(ss_read(KEY_Y,0,1,1) == KEY_A);
    ss_read(0,0,1,1);
    assert(albw_menu_info_open());
    assert(ss_read(0,1,1,1) == 0 && !input.touch && !albw_menu_info_open());
    assert(ss_read(0,0,1,1) == 0);
    root[120] = 4;
    rv_window[13] = rv_window[14] = 0;
    rv_close();
    rv_teardown();
}

/* Gear: B pressed with Y (or A) is the request's too, as before the contact joined the popup's keys: only the key
 * sent for the player reaches the game, never a B that would close the page under it (#173 review round 2, N4). */
static void gear_info_keys(void)
{
    rv_setup();
    rv_open_items();
    root[120] = 3;
    W(rv_gear_body,0x130) = 2;
    rv_window[13] = rv_window[14] = 3;
    assert(ss_read(KEY_Y|KEY_B,0,1,1) == KEY_A);
    assert(ss_read(KEY_Y|KEY_B,0,1,1) == 0);
    ss_read(0,0,1,1);
    assert(albw_menu_info_open());
    assert(ss_read(KEY_B,0,1,1) == 0 && !albw_menu_info_open());
    ss_read(0,0,1,1);
    rv_window[13] = rv_window[14] = 0;
    root[120] = 4;
    rv_close();
    rv_teardown();
}

/* Gear: Y on a piece not found yet, then straight on to one that has a description. That description is not the
 * one asked for: no popup, and the next tap is the page's. Also a description that comes up after the reads it was
 * waited for, and Gear with nothing selected yet, where the key sent is a direction (#173 review round 2, N2). */
static void gear_info_moved_on(void)
{
    rv_setup();
    rv_open_items();
    root[120] = 3;
    for (int late = 0; late < 4; ++late) {              /* the move read 2, then 3 reads after the key */
        W(rv_gear_body,0x130) = 2;                      /* not found yet: the game shows no description */
        rv_window[13] = rv_window[14] = 0;
        assert(ss_read(KEY_Y,0,1,1) == KEY_A);
        if (late & 1) ss_read(0,0,1,1);
        assert(ss_read(KEY_DRIGHT,0,1,1) == KEY_DRIGHT);   /* the player moves on */
        W(rv_gear_body,0x130) = 3;                      /* the game selects a piece found, and describes it */
        rv_window[13] = rv_window[14] = 3;
        /* a tap or B on the first poll that sees that description is the page's: no popup was ever up
         * (#173 review round 3, R3-3) */
        if (late & 2) assert(ss_read(KEY_B,0,1,1) == KEY_B);
        else assert(ss_read(0,1,1,1) == KEY_TOUCH && input.touch);
        assert(!albw_menu_info_open());
        ss_read(0,0,1,1);
    }
    /* the same piece, its description too late: not the popup's either */
    W(rv_gear_body,0x130) = 2;
    rv_window[13] = rv_window[14] = 0;
    assert(ss_read(KEY_Y,0,1,1) == KEY_A);
    ss_read(0,0,1,1);
    albw_input_reads += 2;                              /* reads with no poll in between */
    rv_window[13] = rv_window[14] = 3;
    ss_read(0,0,1,1);
    assert(!albw_menu_info_open());
    assert(ss_read(KEY_B,0,1,1) == KEY_B);              /* no popup: B is the menu's */
    ss_read(0,0,1,1);
    /* nothing selected: the direction sent selects the first piece, and its description is the popup */
    W(rv_gear_body,0x130) = 26;
    rv_window[13] = rv_window[14] = 0;
    assert(ss_read(KEY_Y,0,1,1) == KEY_DRIGHT);
    W(rv_gear_body,0x130) = 0;
    rv_window[13] = rv_window[14] = 3;
    ss_read(0,0,1,1);
    assert(albw_menu_info_open());
    assert(ss_read(KEY_DDOWN,0,1,1) == KEY_DDOWN && albw_menu_info_open());   /* up: it follows the selection */
    W(rv_gear_body,0x130) = 5;
    ss_read(0,0,1,1);
    assert(albw_menu_info_open());
    assert(ss_read(KEY_B,0,1,1) == 0 && !albw_menu_info_open());
    ss_read(0,0,1,1);
    rv_window[13] = rv_window[14] = 0;
    root[120] = 4;
    rv_close();
    rv_teardown();
}

/* The game's hit handler for one button (002BFF00, per read: touching, a new press, the point). 8: pressed on it;
 * 0x10: let go on it, the tap that acts (002BF98C); 0x20: moved off it, the press dropped. Its Ghidra C links on
 * i386 (menu_control_test.sh); this port of it runs on x86-64. */
unsigned func_002BFF00(int *hit, int touching, int pressed, float *pt);
#if UINTPTR_MAX != UINT32_MAX
unsigned func_002BFF00(int *hit, int touching, int pressed, float *pt)
{
    uint16_t *flags = (uint16_t *)((uint8_t *)hit + 0x16), f = *flags;
    uint8_t *owner = (uint8_t *)(uintptr_t)(uint32_t)hit[0];
    *flags = f & 0xffcf;
    if (!owner || owner[13] != 3 || owner[14] != 3) {
        hit[2] = 0;
        *flags = f & 0xffc7;
        return 0;
    }
    if (!(f & 0x40) || !hit[1]) return (f & 8) >> 3;
    if (!touching) {
        if (f & 8) *flags = (f & 0xffcf) | 0x10;
        hit[2] = 0;
        *flags &= 0xfff7;
        return (*flags & 8) >> 3;
    }
    int in = func_004077E4((uint32_t)hit[1], pt);
    f = *flags;
    if (!in) {
        if (f & 8) *flags = f | 0x20;
        hit[2] = 0;
        f = *flags & 0xfff7;
    } else {
        if (f & 8) {
            ++hit[2];
            return (*flags & 8) >> 3;
        }
        if (!pressed) return (*flags & 8) >> 3;
        f |= 8;
        hit[2] = 0;
    }
    *flags = f;
    return (*flags & 8) >> 3;
}
#endif
/* Buttons as the game has them, in the touch page's list (hits.c): a hit box is +0 owner, +4 pane, +8 count, +0x16
 * flags, +24 its list node. rh_read is the game's read of the last poll: every box through 002BFF00 in list order, as
 * 00166720 does (its point is x - 160, 120 - y; touching; a new contact), the first box that holds a press ending
 * the walk. Taps (0x10) and dropped presses (0x20) are counted. */
static _Alignas(4) uint8_t rh_box[RH_CAP][32], rh_owner[32];
static int rh_n, rh_touch, rh_taps, rh_drops;
static uint32_t rh_first, rh_offset;
/* single-screen Items / Gear: Close, the bar along the bottom; an item (the one R3-1 slides onto) */
static const float RH_CLOSE[4] = {0, 212, 320, 246}, RH_ITEM[4] = {136, 76, 184, 124};
static void rh_setup(int n, const float *const rect[])
{
    memset(rh_box, 0, sizeof rh_box);
    OPEN(rh_owner);
    rh_n = n;
    rh_touch = input.touch != 0;
    rh_taps = rh_drops = 0;
    rh_first = W(root,92), rh_offset = W(root,100);
    W(root,92) = PTR(rh_box[0]) + 24;
    W(root,100) = 24;
    for (int i = 0; i < n; ++i) {
        W(rh_box[i],0) = PTR(rh_owner);
        W(rh_box[i],4) = PTR(rh_pane[i]);
        W(rh_box[i],28) = i == n - 1 ? PTR(root) + 88 : PTR(rh_box[i + 1]) + 24;
        rh_box[i][0x16] = 0x40;
        memcpy(rh_rect[i], rect[i], sizeof rh_rect[i]);
    }
}
static void rh_teardown(void)
{
    W(root,92) = rh_first, W(root,100) = rh_offset;
    rh_n = 0;
}
static int rh_pressed(int i) { return rh_box[i][0x16] & 8; }
static uint32_t rh_read(uint32_t keys, int touch)
{
    float pt[2] = {input.touch_x - 160.0f, 120.0f - input.touch_y};
    int touching = input.touch != 0;
    for (int i = 0; i < rh_n; ++i) {
        unsigned held = func_002BFF00((int *)rh_box[i], touching, touching && !rh_touch, pt);
        rh_taps += (rh_box[i][0x16] & 0x10) != 0;
        rh_drops += (rh_box[i][0x16] & 0x20) != 0;
        if (held) break;
    }
    rh_touch = touching;
    return ss_read(keys, touch, 1, 1);
}

/* Y while a contact the game has read is held (a finger, the stylus or the mouse button on the bottom screen): the
 * game holds the button under it pressed, and the popup taking that contact away would be a release on it, a tap.
 * So no popup then, and Y is not the game's either; the contact stays the page's, under the game's own rules. A
 * contact the game has not read yet, pressed with Y or in the same frame: Y wins, and the contact is the popup's until
 * let go, never seen by the game (#173 review round 3, R3-1: Close held, then moved onto an item in the poll the popup
 * came up; any spot chosen to take it off Close for a read can be on Close, the bar along the whole bottom). */
static void info_touch_read(void)
{
    const float *rects[] = {RH_CLOSE, RH_ITEM};
    rv_setup();
    rv_open_items();
    rv_window[13] = rv_window[14] = 3;                  /* the selected item's description */
    rh_setup(2, rects);
    ss_x = 160, ss_y = 226;                             /* on Close */
    assert(rh_read(0,1) == KEY_TOUCH);
    rh_read(0,1);
    assert(rh_pressed(0));                              /* the game holds Close pressed */
    ss_x = 160, ss_y = 100;                             /* moved onto the item, in the poll Y comes */
    uint32_t got = rh_read(KEY_Y,1);
    int x = input.touch_x, y = input.touch_y, up = albw_menu_info_open();
    for (int i = 0; i < 3; ++i) rh_read(KEY_Y,1);
    rh_read(0,0);                                       /* let go there */
    rh_read(0,0);
    assert(!rh_taps);                                   /* Close never acts, nor the item */
    assert(got == KEY_TOUCH && x == 160 && y == 100 && !up);
    assert(rh_drops == 1 && !rh_pressed(0) && !rh_pressed(1) && !albw_menu_info_open());
    /* held on Close and let go there: the player's own tap on Close, as without the popup */
    ss_x = 160, ss_y = 226;
    rh_read(0,1);
    rh_read(0,1);
    assert(rh_read(KEY_Y,1) == KEY_TOUCH && !albw_menu_info_open());
    rh_read(0,0);
    rh_read(0,0);
    assert(rh_taps == 1 && !albw_menu_info_open());
    rh_taps = 0;
    /* Y and a contact in the same poll: Y wins; the game never sees the contact */
    assert(rh_read(KEY_Y,1) == 0 && !input.touch && albw_menu_info_open());
    for (int i = 0; i < 3; ++i) assert(rh_read(0,1) == 0 && !input.touch);
    assert(rh_read(0,0) == 0 && albw_menu_info_open());    /* let go: still up */
    rh_read(0,0);
    assert(rh_read(KEY_B,0) == 0 && !albw_menu_info_open());
    rh_read(0,0);
    /* pressed in the frame's first poll, Y in its second, before the game has read it: Y wins too */
    assert(ss_poll(0,1,1,1) == KEY_TOUCH);
    assert(ss_poll(KEY_Y,1,1,1) == 0 && !input.touch && albw_menu_info_open());
    for (int i = 0; i < 3; ++i) assert(rh_read(0,1) == 0 && !input.touch);
    rh_read(0,0);
    assert(rh_read(KEY_B,0) == 0 && !albw_menu_info_open());
    rh_read(0,0);
    assert(!rh_taps && !rh_pressed(0) && !rh_touch);
    /* Gear, a piece found (its description): Y (or A) over a contact the game has read asks for nothing */
    root[120] = 3;
    W(rv_gear_body,0x130) = 2;
    rh_read(0,1);
    rh_read(0,1);
    assert(rh_pressed(0));
    assert(rh_read(KEY_Y,1) == KEY_TOUCH && input.touch_x == 160 && input.touch_y == 226);   /* no A sent */
    assert(rh_read(KEY_A|KEY_Y,1) == KEY_TOUCH && !albw_menu_info_open());
    ss_x = 160, ss_y = 100;                             /* slid off Close */
    rh_read(0,1);
    rh_read(0,0);
    rh_read(0,0);
    assert(!rh_taps && !rh_pressed(0) && !albw_menu_info_open());
    /* Gear: Y and a contact in the same poll: the request, and the contact the popup's; its description comes up */
    rv_window[13] = rv_window[14] = 0;
    ss_x = 160, ss_y = 226;
    assert(rh_read(KEY_Y,1) == KEY_A && !input.touch);
    rv_window[13] = rv_window[14] = 3;                  /* the game describes it */
    assert(rh_read(0,1) == 0 && !input.touch && albw_menu_info_open());
    rh_read(0,1);
    rh_read(0,0);
    assert(!rh_taps && !rh_pressed(0) && albw_menu_info_open());
    assert(rh_read(KEY_B,0) == 0 && !albw_menu_info_open());
    rh_read(0,0);
    /* Gear: a contact pressed in the frame's first poll, A or Y in its second, before the game has read it: the
     * request's too, never seen by the game, so no tap on Close (#173 review round 4) */
    for (int k = 0; k < 2; ++k) {
        rv_window[13] = rv_window[14] = 0;              /* its description hidden */
        assert(ss_poll(0,1,1,1) == KEY_TOUCH);
        assert(ss_poll(k ? KEY_Y : KEY_A,1,1,1) == KEY_A && !input.touch);
        rv_window[13] = rv_window[14] = 3;              /* the game describes it */
        assert(rh_read(0,1) == 0 && !input.touch && albw_menu_info_open());
        rh_read(0,1);
        rh_read(0,0);
        assert(!rh_taps && !rh_pressed(0) && albw_menu_info_open());
        assert(rh_read(KEY_B,0) == 0 && !albw_menu_info_open());
        rh_read(0,0);
    }
    ss_x = 17, ss_y = 19;
    rh_teardown();
    rv_window[13] = rv_window[14] = 0;
    root[120] = 4;
    rv_close();
    rv_teardown();
}

/* A save state: menu_control.o's statics are saved and restored with the game (tools/gen_ssmap.py saves every
 * sdk object but the host-side ones). menu_control_test.sh gathers them in one section. The game's own touch state
 * goes with them: the buttons' hit boxes (pressed, 8) and whether its last read had a contact. Then plat_ss_loaded
 * tells menu_control (albw_menu_ss_loaded), as the platform does after every load. */
extern char __start_ss_menu_control[], __stop_ss_menu_control[];
void albw_menu_ss_loaded(void);
static char ss_state[4096];
static uint8_t ss_hits[RH_CAP][32];
static int ss_touch;
static void ss_save(void)
{
    size_t n = __stop_ss_menu_control - __start_ss_menu_control;
    assert(n && n <= sizeof ss_state);
    memcpy(ss_state, __start_ss_menu_control, n);
    memcpy(ss_hits, rh_box, sizeof rh_box);
    ss_touch = rh_touch;
}
static void ss_load(void)
{
    memcpy(__start_ss_menu_control, ss_state, __stop_ss_menu_control - __start_ss_menu_control);
    memcpy(rh_box, ss_hits, sizeof rh_box);
    rh_touch = ss_touch;
    albw_menu_ss_loaded();
}

/* A state saved while the game held a button pressed under a contact (Close, held), loaded while the popup holds a
 * contact (a tap that put it away, still held): the loaded game has Close pressed, and with the contact the popup's
 * it would see it let go there, a tap on Close. The game's own way out instead: the poll after the load shows the
 * contact slid off every button the game holds pressed (a point its pane test puts outside them), for the game's
 * next read even if let go before it; the game drops the press (0x20) and the button's own code sees that. Then the
 * contact is the popup's until let go. A load again before or after that read does the same. A button over every
 * such point: the press is dropped as the game drops one whose page has closed (8 cleared, no 0x10). A contact that is
 * the page's after the load is left to the game, and Y does not take it, even one pressed in the frame the state
 * was saved in (#173 review round 3, R3-2). */
static void load_held(const float *button, int how)
{
    const float *rects[] = {button, RH_ITEM};
    rh_setup(2, rects);
    ss_x = 160, ss_y = 226;                             /* on the button */
    rh_read(0,1);
    rh_read(0,1);
    assert(rh_pressed(0));
    ss_save();                                          /* saved with the button pressed */
    if (how == 4) {   /* let go and touched again before the game's next read, and loaded in that frame too */
        ss_poll(0,0,1,1);
        assert(ss_poll(0,1,1,1) == KEY_TOUCH);
        ss_load();
        assert(ss_poll(0,1,1,1) == KEY_TOUCH);
        /* the contact is the loaded game's from its next read on: Y asks for nothing, as over one it has read */
        assert(ss_poll(KEY_Y,1,1,1) == KEY_TOUCH && input.touch_x == 160 && !albw_menu_info_open());
        rh_read(KEY_Y,1);
        assert(rh_pressed(0));
        ss_x = 160, ss_y = 100;
        rh_read(0,1);
        rh_read(0,0);
        rh_read(0,0);
        assert(!rh_taps && rh_drops == 1 && !rh_pressed(0) && !albw_menu_info_open());
        rh_teardown();
        return;
    }
    rh_read(0,0);                                       /* let go on it: its own tap, before the load */
    rh_read(0,0);
    assert(rh_taps == 1 && !rh_pressed(0));
    rh_taps = rh_drops = 0;
    if (how == 3) {                                     /* a contact on the page, the game's after the load */
        assert(rh_read(0,1) == KEY_TOUCH);
        ss_load();
        assert(ss_poll(0,1,1,1) == KEY_TOUCH && input.touch_x == 160 && input.touch_y == 226);
        rh_read(0,1);
        assert(rh_pressed(0) && !rh_drops && !rh_taps);   /* still pressed: the game's rules from here */
        ss_x = 160, ss_y = 100;
        rh_read(0,1);
        rh_read(0,0);
        rh_read(0,0);
        assert(!rh_taps && rh_drops == 1 && !rh_pressed(0));
        rh_teardown();
        return;
    }
    assert(rh_read(KEY_Y,0) == 0 && albw_menu_info_open());
    rh_read(0,0);
    assert(rh_read(0,1) == 0 && !input.touch && !albw_menu_info_open());   /* a tap puts it away, held */
    ss_load();
    uint32_t got = ss_poll(0,1,1,1);                    /* the poll after the load */
    int x = input.touch_x, y = input.touch_y, shown = input.touch;
    if (how == 1) got = ss_poll(0,0,1,1), x = input.touch_x, y = input.touch_y, shown = input.touch;   /* let go */
    if (how == 2) {   /* the same state again while that is pending; then after the game has read it */
        ss_load();
        assert(ss_poll(0,1,1,1) == KEY_TOUCH && input.touch_x == x && input.touch_y == y);
        rh_read(0,1);
        ss_load();
        got = ss_poll(0,1,1,1), x = input.touch_x, y = input.touch_y, shown = input.touch;
    }
    for (int i = 0; i < 3; ++i) assert(rh_read(0,how != 1) == 0 && !input.touch);
    rh_read(0,0);
    rh_read(0,0);
    assert(!rh_taps);                                   /* the button never acts */
    assert(!rh_pressed(0) && !rh_pressed(1));
    float pt[2] = {x - 160.0f, 120.0f - y};
    if (button[0] > 0 || button[2] < 319 || button[1] > 0 || button[3] < 239) {
        assert(got == KEY_TOUCH && shown && !func_004077E4(PTR(rh_pane[0]), pt));   /* off the button */
        assert(rh_drops == 1 + (how == 2));
    } else {
        assert(got == 0 && !shown && !rh_drops);        /* nowhere off it: dropped without a word */
    }
    assert(!albw_menu_info_open());
    rh_teardown();
}
static void info_load_held(void)
{
    static const float RH_BACK[4] = {-1, 212, 321, 246}, RH_ALL[4] = {-1, -1, 321, 241};
    rv_setup();
    rv_open_items();
    rv_window[13] = rv_window[14] = 3;                  /* the selected item's description */
    for (int how = 0; how < 5; ++how) load_held(RH_CLOSE, how);
    load_held(RH_BACK, 0);                              /* Warp's Back: 322 x 34, the same height */
    load_held(RH_ALL, 0);                               /* a box over the whole screen (a map) */
    ss_x = 17, ss_y = 19;
    rv_window[13] = rv_window[14] = 0;
    rv_close();
    rv_teardown();
}

/* A load (F7) while the popup holds a key or a contact the player has not let go: still the popup's until let go,
 * whatever the loaded state had. The other way round, one the saved state's popup held does not take a fresh
 * press after the load (#173 review round 2, N3). */
static void info_load(void)
{
    rv_setup();
    rv_open_items();
    rv_window[13] = rv_window[14] = 3;                  /* the selected item's description */
    ss_read(0,0,1,1);
    ss_save();                                          /* Items, no popup, nothing held */
    assert(ss_read(KEY_Y,0,1,1) == 0 && albw_menu_info_open());
    ss_read(0,0,1,1);
    assert(ss_read(0,1,1,1) == 0 && !input.touch && !albw_menu_info_open());   /* a click puts it away */
    ss_load();                                          /* the button still held */
    assert(ss_read(0,1,1,1) == 0 && !input.touch);
    assert(ss_read(0,1,1,1) == 0 && !input.touch);
    assert(ss_read(0,0,1,1) == 0);                      /* let go */
    assert(ss_read(0,1,1,1) == KEY_TOUCH && input.touch);   /* the next is the page's */
    ss_read(0,0,1,1);
    /* Y held across the load: not a new press in the loaded state (no popup), and not the game's */
    assert(ss_read(KEY_Y,0,1,1) == 0 && albw_menu_info_open());
    ss_load();
    assert(ss_read(KEY_Y,0,1,1) == 0 && !albw_menu_info_open());
    assert(ss_read(0,0,1,1) == 0);
    /* saved while the popup held a contact, loaded while a fresh one is on the page: that one stays the page's */
    assert(ss_read(KEY_Y,0,1,1) == 0 && albw_menu_info_open());
    ss_read(0,0,1,1);
    assert(ss_read(0,1,1,1) == 0 && !input.touch && !albw_menu_info_open());
    ss_save();
    ss_read(0,0,1,1);                                   /* let go */
    assert(ss_read(0,1,1,1) == KEY_TOUCH && input.touch);   /* a new contact, the page's */
    ss_load();
    assert(ss_read(0,1,1,1) == KEY_TOUCH && input.touch);
    assert(ss_read(0,0,1,1) == 0);
    rv_window[13] = rv_window[14] = 0;
    rv_close();
    rv_teardown();
}

/* L or R on Items while a contact is held: the closing Bs wait for it to be let go, and all 8 can pass. The page
 * turn is then given up with them; a later close by the game (or a tab) must not turn the page after all
 * (#173 review F6). */
static void closing_spent(uint32_t key)
{
    rv_setup();
    rv_open_items();
    assert(!(ss_read(key,1,1,1) & (KEY_B | key)));       /* the turn is asked for; no B under the contact */
    for (int i = 0; i < 8 * 15 + 1; ++i) assert(!(ss_read(0,1,1,1) & KEY_B));
    assert(ss_read(0,0,1,1) == 0);                      /* let go: no more Bs */
    root[120] = root[156] = 0;                          /* the game closes Items by itself */
    for (int i = 0; i < 15 + 1; ++i) ss_read(0,0,1,-1);
    func_002BEEA8(PTR(root),1,2,3);
    assert(!gear_tapped && !items_tapped);              /* L: no Gear */
    assert(!freezes && !visible);                       /* R: no map */
    assert(ss_read(0,0,1,0) == 0 && albw_menu_page() == ALBW_PAGE_NONE);
    rv_teardown();
}

/* From Items or Gear, key closes the page (B) and the game shows the map. */
static void rv_turn_from_page(uint32_t key)
{
    assert(ss_read(key,0,1,1) == KEY_B);
    assert(ss_read(key,0,1,1) == 0);
    root[120] = root[156] = 0;
    assert(ss_read(0,0,1,1) == 0);
}
/* The map settles, then is paused with the cursor. */
static void rv_map_shown(void)
{
    assert(!freezes && !visible);
    albw_input_reads += 15;
    ss_read(0,0,1,1);
    assert(freezes == 1 && visible && albw_menu_page() == ALBW_PAGE_MAP);
    ss_read(0,0,1,1);
}
/* the tab of the page asked for is tapped, once */
static void rv_tapped(int items, int gear)
{
    func_002BEEA8(PTR(root),1,2,3);
    assert(items_tapped == items && gear_tapped == gear);
    items_tapped = gear_tapped = 0;
}

/* L and R through all six turns, in plat_poll's order: Items, Map, Gear and round again (#173 review F8). */
static void page_cycle(void)
{
    rv_setup();
    rv_open_items();
    rv_turn_from_page(KEY_L);                           /* Items -L-> Gear */
    rv_tapped(0,1);
    rv_open(3);
    assert(albw_menu_page() == ALBW_PAGE_GEAR);
    rv_turn_from_page(KEY_R);                           /* Gear -R-> Items */
    rv_tapped(1,0);
    rv_open(4);
    assert(albw_menu_page() == ALBW_PAGE_ITEMS);
    rv_turn_from_page(KEY_R);                           /* Items -R-> Map */
    rv_map_shown();                                     /* no tab: the game is paused */
    assert(ss_read(KEY_R,0,1,1) == 0);                  /* Map -R-> Gear */
    assert(!freezes && !visible);
    rv_tapped(0,1);
    rv_open(3);
    assert(albw_menu_page() == ALBW_PAGE_GEAR);
    rv_turn_from_page(KEY_L);                           /* Gear -L-> Map */
    rv_map_shown();
    assert(ss_read(KEY_L,0,1,1) == 0);                  /* Map -L-> Items */
    assert(!freezes && !visible);
    rv_tapped(1,0);
    rv_open(4);
    assert(albw_menu_page() == ALBW_PAGE_ITEMS);
    rv_close();
    rv_teardown();
}

static void prompts(void)
{
    static _Alignas(4) uint8_t event[80], modal[32], skip[184], choice[128];
    W(ui,0xa0) = PTR(modal);
    data_0070B728[0] = PTR(event);
    /* Each gate independently vetoes the freeze, never the live page.
     * Include Tutorial, BellGet/Open and TutorialKinsta. */
    for (int i = 0; i < 11; ++i) {
        blocked = i == 0;
        freeze[34] = i == 1 ? 1 : i == 2 ? 2 : 0;
        W(event,68) = i == 3;
        modal[13] = i == 4;
        root[156] = i >= 5 && i <= 8 ? i - 4 : 0;
        root[120] = i == 9 ? 5 : 0;
        context = i == 10 ? MENU_NO_PLAYER : MENU_FIELD;
        int kind = freeze[34];
        poll(0,1,0,1);
        assert(visible && !input.touch && !freezes);
        poll(KEY_CPAD_RIGHT,0,0,1);
        assert(cursor == PTR(pane[1]) && !input.touch);
        poll(KEY_A,0,0,1);
        assert(input.touch && input.touch_x == 133 && !(input.held & KEY_A));
        poll(KEY_A,0,0,1);
        assert(input.touch);
        poll(0,0,0,1);
        assert(!input.touch);
        poll(KEY_A,0,1,1);
        assert(!visible);
        poll(0,1,0,0);
        assert(!input.held && !freezes && freeze[34] == kind && W(root,24) == 0x180);
    }
    context = MENU_FIELD;
    /* Text-only / transition. No focus, no remapping. */
    root[14] = 4;
    poll(0,1,0,1);
    poll(KEY_A,0,0,1);
    assert(input.held == KEY_A && !input.touch && !visible);
    root[14] = 3;
    W(root,104) = 0;
    poll(0,0,0,1);
    W(root,104) = 4;
    poll(0,0,0,1);
    assert(!freezes && visible);
    poll(KEY_START|KEY_SELECT,0,0,0);
    assert(!visible);

    freeze[34] = 2;
    poll(0,1,0,1);
    freeze[34] = 0;
    poll(0,0,0,0);
    assert(!visible && !freezes);
    root[156] = 4;
    poll(0,1,0,1);
    poll(KEY_A,0,0,1);
    assert(input.touch);
    root[156] = 0;
    poll(KEY_A,0,0,0);
    assert(!input.held && !input.touch && !freezes && !visible);

    /* A touch page above Items has priority over the assignment shortcut. */
    root[120] = 4;
    root[156] = 6;
    W(root,344) = PTR(items);
    W(manager,24) = 2;
    W(pages,4) = PTR(choice);
    W(choice,24) = 128;
    W(choice,104) = 4;
    W(choice,100) = 24;
    W(choice,92) = PTR(box[7])+24;
    W(box[7],28) = PTR(choice)+88;
    /* First a pad-only talk answer, then a live touch pane on the same page. */
    box[7][22] = 2;
    W(box[7],12) = 1;
    poll(0,1,0,1);
    poll(KEY_DUP|KEY_CPAD_LEFT,0,0,1);
    assert(!visible && input.held == (KEY_DUP|KEY_CPAD_LEFT));
    poll(KEY_A,0,0,1);
    assert(!input.touch && input.held == KEY_A);
    W(box[7],12) = 0;
    box[7][22] = 64;
    poll(0,0,0,1);
    assert(cursor == PTR(pane[7]));
    poll(KEY_A,0,0,1);
    assert(input.touch && !(input.held & (KEY_A|KEY_Y)));
    W(manager,24) = 1;
    W(box[7],28) = PTR(root)+88;
    poll(KEY_A,0,0,0);
    assert(!input.touch && !input.held && !visible);
    poll(KEY_A,0,0,0);
    assert(!input.held);
    root[120] = root[156] = 0;

    /* Opening Skip is a direct pane, even without a player, root, cursor,
     * hit list or freeze manager. */
    context = MENU_NO_PLAYER;
    W(ui,128) = W(ui,216) = data_00712468[0] = 0;
    W(pages,0) = W(ui,0x8c) = PTR(skip);
    OPEN(skip);
    W(skip,0xb0) = PTR(pane[3]);
    poll(0,1,0,1);
    assert(!visible && !input.touch);
    poll(KEY_START,0,0,1);
    skip[0x90] = 1;
    poll(0,0,0,1);
    assert(!input.touch);
    skip[0x90] = 2;
    poll(0,0,0,1);
    poll(KEY_A,0,0,1);
    assert(input.touch && input.touch_x == 285 && input.touch_y == 25 && !(input.held & KEY_A));
    poll(0,0,0,1);
    assert(!input.touch);
    skip[0x90] = 3;
    poll(0,0,0,0);
    skip[0x90] = 2;
    poll(0,1,0,1);
    poll(KEY_B,0,0,0);
    assert(!input.held);
    W(ui,216) = make_cursor();
    poll(0,1,0,1);
    assert(visible && cursor == PTR(pane[3]));
    context = MENU_BLOCKED;
    poll(KEY_START,0,0,0);
    assert(!visible && !freezes);
    poll(0,1,0,0);
    W(ui,0x8c) = 0;
    W(pages,0) = W(ui,128) = PTR(root);
    data_00712468[0] = PTR(freeze);
    context = MENU_FIELD;
}

/* B with A held cancels the press: the contact stays held off the button. When something
 * else then closes the menu (the Esc menu, while A is still held), nothing of that press
 * may outlive the menu: a later A in the field stays an A, and SCREEN still opens it. */
static void blocked_cancel(void)
{
    poll(0,1,0,1);
    assert(visible == 1 && freezes == 1);
    poll(KEY_A,0,0,1);
    assert(input.touch && !(input.held & KEY_A));
    int x = input.touch_x, y = input.touch_y;
    poll(KEY_A|KEY_B,0,0,1);
    assert(input.touch && (input.touch_x != x || input.touch_y != y) && input.held == KEY_TOUCH);
    context = MENU_BLOCKED;
    poll(KEY_A,0,0,0);
    assert(!visible && !freezes && !input.touch && !input.held);
    poll(0,0,0,0);
    context = MENU_FIELD;
    poll(0,0,0,0);
    poll(KEY_A,0,0,0);
    assert(input.held == KEY_A && !input.touch);
    poll(0,0,0,0);
    poll(0,1,0,1);
    assert(visible == 1 && freezes == 1);
    poll(KEY_START,0,0,0);
    assert(!visible && !freezes);
}

/* B with A held cancels the press, and A is let go before the game reads: the contact
 * stays off the button until one read has seen it. Once that read is done, the press is
 * over: an A pressed again right after it closes the menu instead of being taken for
 * the original A and holding it open. */
extern uint32_t albw_input_reads;
static void cancel_repress(void)
{
    poll(0,1,0,1);
    assert(visible == 1 && freezes == 1);
    poll(KEY_A,0,0,1);
    poll(KEY_A|KEY_B,0,0,1);
    assert(input.touch && input.held == KEY_TOUCH);
    poll(0,0,0,1);
    assert(input.touch && input.held == KEY_TOUCH); /* not read yet */
    ++albw_input_reads;
    poll(KEY_A,0,0,0);
    assert(!visible && !freezes && !input.touch);
    poll(0,0,0,0);
    poll(KEY_A,0,0,0);
    assert(input.held == KEY_A && !input.touch);
    poll(0,0,0,0);
}

/* SCREEN closes a native child page (Gear here) by handing it B, 8 times 15 of the
 * game's reads apart in case an opening transition ignores one. The game reads input
 * once per frame and sees only the last poll before each read (plat_poll also runs while
 * it waits for vblank). Whatever the polls per read and wherever SCREEN falls among
 * them, each of those Bs must reach the game as a new press: B in one read and not in
 * the read before it. */
static int read_b, presses;
static uint32_t press_read[8];
static void frame_poll(int per, int *t, int screen)
{
    poll(0,screen,0,1);
    if (++*t % per == 0) { /* the game reads after this poll */
        int b = !!(input.held & KEY_B);
        if (b && !read_b && presses < 8) press_read[presses] = albw_input_reads;
        presses += b && !read_b;
        read_b = b;
        ++albw_input_reads;
    }
}

static void closing_run(int per, int phase)
{
    int t = 0;
    root[120] = 0;
    W(pages,0) = PTR(root);
    poll(0,1,0,1);
    assert(func_002BEEA8(PTR(root),1,2,3) == 6); /* a tab hands over to Gear */
    root[120] = 3;
    W(pages,0) = PTR(gear);
    for (int i = 0; i <= phase; ++i) frame_poll(per,&t,0);
    read_b = presses = 0;
    frame_poll(per,&t,1);
    for (int i = 0; i < 125 * per; ++i) frame_poll(per,&t,0);
    if (presses != 8)
        fprintf(stderr, "closing: %d polls per read, phase %d: %d presses of B\n", per, phase, presses);
    assert(presses == 8);
    for (int i = 1; i < 8; ++i) assert(press_read[i] - press_read[i-1] == 15);
    root[120] = 0;
    poll(0,0,0,0);
    assert(!freezes && !visible);
}

static void closing_reads(void)
{
    for (int per = 1; per <= 16; ++per)
        for (int phase = 0; phase < per; ++phase) closing_run(per, phase);
    closing_run(122, 0); /* no read until after the 121st poll from SCREEN */
}

int albw_menu_event(int);

/* x, y, w, h: where the cursor's corners are seen. The frame pane is 11 larger on each side. */
static void check_cursor(float x, float y, float w, float h)
{
    poll(0,1,0,1);
    assert(F(cursor_base,0x1c) == x - 160 && F(cursor_base,0x20) == 120 - y);
    assert(F(cursor_frame,0x3c) == w + 22 && F(cursor_frame,0x40) == h + 22);
    poll(0,1,0,0);
}
static void cursor_sizes(void)
{
    uint8_t *p = pane[0], saved[sizeof pane[0]];
    memcpy(saved, p, sizeof saved);
    for (int i = 1; i < 8; ++i) box[i][22] = 0;   /* only this button */
    F(p,60) = 100; F(p,64) = 40; F(p,72) = F(p,92) = 1;
    F(p,84) = 0; F(p,100) = 0; p[0x47] = 0;
    check_cursor(160,120,100,40);
    F(p,72) = F(p,92) = 0.5f;                     /* drawn at half size */
    F(p,64) = 80;
    check_cursor(160,120,50,40);
    F(p,72) = F(p,92) = 1;
    F(p,64) = 40;
    p[0x47] = 1 | 1 << 2;                         /* placed by its top left corner */
    check_cursor(210,140,100,40);
    p[0x47] = 0;
    F(p,84) = -160;                               /* left half off the screen */
    check_cursor(27,120,50,40);
    F(p,84) = 0;
    F(p,60) = F(p,64) = 8;                        /* tiny */
    check_cursor(160,120,32,32);
    F(p,60) = 320; F(p,64) = 240;                 /* the whole screen */
    check_cursor(160,120,316,236);
    F(p,60) = 130; F(p,64) = 66;                  /* the Items tab: cut off by the bottom edge */
    F(p,84) = 94; F(p,100) = -108;
    check_cursor(253,216,130,44);
    F(p,64) = 34; F(p,100) = -108;                /* the Gear tab: low, only 28 pixels seen */
    check_cursor(253,222,130,32);
    memcpy(p, saved, sizeof saved);
    for (int i = 1; i < 8; ++i) box[i][22] = 64;
}

/* The port's corner icons show only while the player is in control. */
static void hud_only_in_play(void)
{
    static _Alignas(4) uint8_t events[0x48], modal[16];
    uint32_t old_events = data_0070B728[0], old_modal = W(ui,0xa0);
    data_0070B728[0] = PTR(events);
    W(ui,0xa0) = PTR(modal);
    assert(!albw_menu_event(MENU_FIELD));
    assert(albw_menu_event(MENU_TITLE) && albw_menu_event(MENU_NO_PLAYER));

    W(events,0x44) = 1;                  /* cutscene */
    assert(albw_menu_event(MENU_FIELD));
    W(events,0x44) = 0;
    modal[13] = 3;                       /* a message window */
    assert(albw_menu_event(MENU_FIELD));
    modal[13] = 0;
    blocked = 1;                         /* the game locks the controls */
    assert(albw_menu_event(MENU_FIELD));
    blocked = 0;
    root[13] = 0;                        /* the opening's dream: no field screen yet */
    assert(albw_menu_event(MENU_FIELD));
    root[13] = 3;
    assert(!albw_menu_event(MENU_FIELD));

    data_0070B728[0] = old_events;
    W(ui,0xa0) = old_modal;
}

static void file_select(void)
{
    /* Parked player, UI present, root absent, live file page. */
    static uint32_t task[86];
    W(freeze,0x28) = PTR(task);
    W(ui,128) = 0;
    task[0] = DAT_0029d7d0;
    for (int state = 0; state <= 4; ++state) {
        task[0xc0/4] = state;
        context = albw_menu_context(1);
        assert(context == MENU_TITLE && albw_menu_context(0) == MENU_TITLE);
        uint32_t keys = KEY_A|KEY_B|KEY_DUP|KEY_CPAD_LEFT|KEY_START|KEY_SELECT;
        poll(keys,1,0,0);
        assert(input.held == keys && !input.touch && !visible && !freezes);
        poll(0,0,0,0);
    }
    task[0] = 99;
    assert(albw_menu_context(1) == MENU_TITLE);
    task[0] = DAT_001e3220;
    assert(albw_menu_context(1) == MENU_NO_PLAYER);
    assert(albw_menu_context(0) == MENU_FIELD);
    W(freeze,0x28) = 0;
    assert(albw_menu_context(1) == MENU_TITLE);
    W(ui,128) = PTR(root);
    context = MENU_FIELD;
}

#if UINTPTR_MAX == UINT32_MAX
/* Use the original switch gate and dungeon layout decisions. Only the
 * progress query, animation and label updates need stand-ins. */
extern void func_00467900(int), func_0046776C(int, unsigned, unsigned, unsigned);
extern void switch_gate(void *, int);
static int unlocked;
int func_00584B94(void *p, int flag) { assert(flag == 0x20a); return unlocked; }
int func_002C00A8(int p) { return 0; }
int func_00231524(int p) { return 0; }
int func_002BECAC(int p, int enable) { return 0; }
int func_002BF2BC(int p) { return 0; }
int func_004762C4(int p, unsigned b, unsigned c, unsigned d) { return 0; }
int func_0066E65C(unsigned *p, uint8_t state) { return 0; }

static void map_layouts(void)
{
    static _Alignas(4) uint8_t map[0x450], button[6][192];
    AlbwHit h[HIT_CAP];
    for (int i = 0; i < 6; i++) {
        OPEN(button[i]);
        W(button[i],0x14) = PTR(box[i]);
        W(box[i],0) = PTR(button[i]);
        W(box[i],4) = PTR(pane[i]);
        W(box[i],28) = PTR(box[i+1])+24;
        F(pane[i],60) = 24;
        F(pane[i],64) = 20;
        F(pane[i],72) = F(pane[i],92) = 1;
        F(pane[i],84) = 35-160;
    }
    W(box[0],28) = PTR(root)+88;
    F(pane[0],84) = 247-160;
    F(pane[0],100) = 120-178;
    for (unlocked = 0; unlocked <= 1; unlocked++) {
        switch_gate(button[0],1);
        assert(albw_hits(PTR(root),h) == unlocked);
        switch_gate(button[0],0);
        assert(!albw_hits(PTR(root),h));
    }
    W(box[0],28) = PTR(box[1])+24;
    W(box[5],28) = PTR(root)+88;
    F(pane[0],84) = 35-160;
    for (int i = 0; i < 4; i++) {
        W(button[i],0) = DAT_00476898;
        W(map,0x108+i*4) = PTR(button[i]);
    }
    W(map,0x11c) = PTR(button[4]);
    W(map,0x120) = PTR(button[5]);
    F(pane[4],100) = 120-20;
    F(pane[5],100) = 120-180;
    map[0x125] = map[0x127] = 1;
    for (int count = 1; count <= 8; count++) {
        int rows = count > 4 ? 3 : count;
        map[0x124] = map[0x128] = count;
        map[0x126] = rows;
        for (int i = 0; i < 4; i++)
            F(pane[i],100) = 23 + (i - (rows-1)*0.5f)*43;
        for (int selected = 1; selected <= rows; selected++) {
            map[299] = selected;
            func_00467900(PTR(map));
            func_0046776C(PTR(map),0,0,0);
            int n = albw_hits(PTR(root),h);
            assert(n == rows-1 + 2*(count > 4));
            for (int i = 0; i < n; i++) {
                int x,y;
                assert(albw_aim(h,i,&x,&y) && x == 35);
                if (count == 2) assert(y == (selected == 1 ? 75 : 118));
            }
            for (int bell = 0; bell <= 1; bell++) {
                int m = n;
                h[m++] = (AlbwHit){288,138,46,46,1};
                h[m++] = (AlbwHit){bell ? 124 : 80,226,120,26,2};
                h[m++] = (AlbwHit){bell ? 255 : 240,226,120,26,3};
                if (bell) h[m++] = (AlbwHit){28,226,52,26,4};
                reachability(h,m);
            }
        }
    }
}
#endif

int main(void)
{
    data_007142C8[0] = PTR(ui);
    data_00712468[0] = PTR(freeze);
    data_0070B850[0] = PTR(manager);
    data_00712450[0] = 1;
    W(ui,128) = PTR(root);
    W(ui,216) = make_cursor();
    W(root,24) = 0x180;
    W(root,104) = 4;
    OPEN(root);
    manager[164] = 1;
    W(manager,24) = 1;
    W(manager,28) = 2;
    W(manager,32) = PTR(pages);
    W(pages,0) = PTR(root);
    W(root,92) = PTR(box[0])+24;
    W(root,100) = 24;
#if UINTPTR_MAX == UINT32_MAX
    map_layouts();
#endif
    /* tabs, world switch, scope, dungeon up/down and a floor */
    int xy[][2] = {{35,220},{133,220},{250,220},{285,25},{22,38},{275,61},{275,166},{275,113}};
    for (int i = 0; i < 8; ++i) {
        W(box[i],0) = PTR(root);
        W(box[i],4) = PTR(pane[i]);
        W(box[i],28) = i == 7 ? PTR(root)+88 : PTR(box[i+1])+24;
        F(pane[i],60) = 24;
        F(pane[i],64) = 20;
        F(pane[i],72) = F(pane[i],92) = 1;
        F(pane[i],84) = xy[i][0]-160;
        F(pane[i],100) = 120-xy[i][1];
    }
    AlbwHit hits[HIT_CAP];
    for (int mask = 0; mask < 256; ++mask) {
        for (int i = 0; i < 8; ++i) box[i][22] = (mask >> i & 1) * 64;
        int n = albw_hits(PTR(root), hits);
        assert(n == __builtin_popcount(mask));
        reachability(hits,n);
        for (int i = 0; i < n; ++i) {
            int x,y;
            assert(albw_aim(hits,i,&x,&y) && x == hits[i].x && y == hits[i].y);
        }
    }
    field_map();
    hud_only_in_play();
    file_select();
    int x,y;
    hits[1] = hits[0];
    assert(!albw_aim(hits,1,&x,&y));
    poll(KEY_START|KEY_SELECT,0,0,0);
    poll(0,0,0,0);
    cursor_sizes();
    poll(0,1,0,1);
    assert(visible == 1 && freezes == 1 && cursor == PTR(pane[0]) && !input.touch);
    int initial = sounds;
    poll(KEY_DLEFT,0,0,1);
    assert(cursor == PTR(pane[0]) && sounds == initial);
    poll(KEY_DRIGHT,0,0,1);
    poll(0,0,0,1);
    assert(cursor == PTR(pane[1]) && !input.touch);
    poll(KEY_CPAD_RIGHT,0,0,1);
    assert(!input.touch);
    poll(0,0,0,1);
    int before = sounds;
    for (int frame = 0; frame < 100; ++frame) {
        poll(KEY_CPAD_UP,0,0,1);
        assert(cursor == PTR(pane[6]) && !input.touch && sounds == before + 1);
    }
    /* Still held at 0.25, released below it. A new edge needs 0.5. */
    int axes[] = {39, 38, 77, 78};
    for (int i = 0; i < 4; ++i) {
        input = (PlatInput){.cpad_y=axes[i], .held=KEY_CPAD_UP};
        assert(albw_menu_input(&input,context) && !input.cpad_y);
        assert(cursor == PTR(pane[i == 3 ? 7 : 6]));
    }
    for (int i = 0; i < 100; ++i) poll(KEY_DDOWN,0,0,1);
    assert(sounds == before + 3);
    assert(cursor == PTR(pane[6]) && !input.touch);
    poll(KEY_A|KEY_DLEFT,0,0,1);
    assert(sounds == before + 3);
    assert(input.touch && input.touch_x == 275 && input.touch_y == 166 && !(input.held & KEY_A));
    W(root,104) = 0; /* temporary lockout during map switch */
    poll(KEY_A|KEY_DUP,0,0,1);
    W(root,104) = 4;
    assert(input.touch && input.touch_y == 166);
    poll(0,0,0,1);
    assert(!input.touch);
    poll(KEY_A,0,1,1);
    assert(!visible);
    poll(0,0,0,1);
    poll(KEY_DRIGHT,0,0,1);
    assert(visible && !input.touch);
    /* From 1, Up then Right visits 4 then 5. Right then Up would end at 6. */
    assert(cursor == PTR(pane[1]));
    before = sounds;
    poll(KEY_CPAD_UP|KEY_CPAD_RIGHT,0,0,1);
    assert(cursor == PTR(pane[5]) && sounds == before + 2);
    poll(KEY_START,0,0,0);
    assert(!visible && !freezes && W(root,24) == 0x180);
    assert(!root[0x70]);
    poll(0,1,0,1);
    assert(root[0x70] == 3);
    root[0x70] = 1; /* tutorial takes over */
    root[0x9c] = 4;
    poll(0,0,0,0);
    assert(root[0x70] == 1 && !freezes);
    root[0x70] = root[0x9c] = 0;
    W(root,24) |= 64;
    poll(0,1,0,1);
    poll(0,1,0,0);
    assert(W(root,24) & 64);
    W(root,24) &= ~64u;
    poll(0,1,0,1);
    input = (PlatInput){.held = KEY_START | KEY_SELECT};
    assert(!albw_menu_input(&input,1) && !visible && !freezes);
    assert(input.held == (KEY_START | KEY_SELECT));
    blocked_cancel();
    cancel_repress();
    prompts();
    start_items();
    page_turning();
    description_popup();
    gear_unowned_info();
    info_mode_switch();
    info_touch();
    info_touch_read();
    info_load();
    info_load_held();
    gear_info_keys();
    gear_info_moved_on();
    closing_spent(KEY_L);
    closing_spent(KEY_R);
    page_cycle();
    poll(0,1,0,1);
    W(manager,24) = 2;
    poll(0,0,0,0);
    assert(!freezes);
    W(manager,24) = 1;
    poll(0,1,0,1);
    poll(KEY_B,0,0,0);
    poll(0,1,0,1);
    poll(0,1,0,0);
    poll(0,1,0,1);
    W(root,0x130) = PTR(tab);
    tab[0x5f] = 1;
    assert(func_002BEEA8(PTR(root),1,2,3) == 6);
    root[120] = 3;
    W(pages,0) = W(ui,84) = PTR(gear);
    ui[88] = 3;
    W(gear,120) = PTR(body);
    OPEN(body);
    W(body,200) = 123;
    poll(KEY_DUP|KEY_CPAD_LEFT,0,0,1);
    assert(input.held == (KEY_DUP|KEY_CPAD_LEFT) && !input.touch);
    poll(KEY_A,0,0,1);
    assert(inspect == 1 && !input.touch);
    poll(0,1,0,1);
    assert(input.held == KEY_B);
    root[120] = 0;
    poll(0,0,0,0);
    closing_reads();
    W(pages,0) = PTR(root);
    root[120] = 4;
    root[156] = 6;
    W(root,344) = PTR(items);
    poll(KEY_A,1,0,1);
    assert(input.held == KEY_Y && !input.touch);
    /* The game samples input once per frame and plat_poll can run more than once
     * in between (pump while waiting for vblank): Y stays held with A, never A. */
    poll(KEY_A,0,0,1);
    assert(input.held == KEY_Y);
    poll(KEY_A,0,0,1);
    assert(input.held == KEY_Y);
    poll(0,0,0,1);
    assert(!input.held);
    poll(KEY_X|KEY_CPAD_DOWN,0,0,1);
    assert(input.held == (KEY_X|KEY_CPAD_DOWN));
    root[120] = 0;
    poll(0,0,0,0);
    root[120] = 1;
    W(pages,0) = func_00438C78(PTR(warp));
    poll(KEY_DLEFT,1,0,1);
    assert(input.held == KEY_DLEFT);
    /* Warp and the other map pages have no L / R: not the map's help (#173 review F7) */
    assert(albw_menu_page() == ALBW_PAGE_OTHER);
    root[120] = 2;                                  /* adding a pin */
    assert(albw_menu_page() == ALBW_PAGE_OTHER);
    root[120] = 1;
    poll(KEY_A,0,0,1);
    assert(input.held == KEY_A && !input.touch);
    warp[0x1b2] = 1;
    poll(0,0,0,0);
    assert(!freezes && !visible);
    puts("menu_control: live hits, reachability, native pages and freeze handoff passed");
}
