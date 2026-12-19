/* R3 freezes the field map only. Scripted pages run live and native
 * children keep their own input and freeze lifetimes. State travels in .ssmap, but for the keys and contact the
 * player holds on the description popup (menu_gesture.h). */
#include "hits.h"
#include "item_strip.h"
#include "menu_gesture.h"
#include "../platform/platform.h"
#include <stdio.h>
#include <stdlib.h>

#define BYTE(p,o) (*(uint8_t *)(uintptr_t)((p) + (o)))
#define WORD(p,o) (*(uint32_t *)(uintptr_t)((p) + (o)))
#define FLOAT(p,o) (*(float *)(uintptr_t)((p) + (o)))
#define TRACE(...) do { if (getenv("ALBW_SEL_TRACE")) fprintf(stderr, "control: " __VA_ARGS__); } while (0)

extern uint32_t data_007142C8[], data_00712468[], data_0070B728[], data_00712450[];
extern void func_0014AE1C(uint32_t, int);
extern int func_00520B48(uint32_t);
extern void func_0051A960(uint32_t, uint32_t);
extern uint32_t func_005229AC(uint32_t, uint32_t *);   /* a layout's pane by name */
extern uint32_t *DAT_004501dc;                         /* the cursor's frame pane */
extern void func_00519098(uint32_t);
extern void func_00518F7C(uint32_t);
extern void func_00463E98(uint32_t, int, int, int);
extern uint32_t func_002BEEA8__decomp(uint32_t, uint32_t, uint32_t, uint32_t);
extern uint32_t func_00438C78__decomp(uint32_t);

enum { MAP, WARP, ADD_POINT, GEAR, ITEMS, VIEWER };
enum { DIRS = KEY_DUP | KEY_DDOWN | KEY_DLEFT | KEY_DRIGHT |
              KEY_CPAD_UP | KEY_CPAD_DOWN | KEY_CPAD_LEFT | KEY_CPAD_RIGHT };

static struct {
    uint32_t prompt_ui, page, root, freeze, pane, press, warp, previous, suppress, alias;
    int channel, scripted, added_flag, mouse, shown, child, closing, x, y, idle;
    int drag, drag_x, drag_y; /* a cancelled press: contact held off its button (2: A let go) */
    uint32_t drag_read;       /* albw_input_reads when it moved off */
    uint32_t closing_read;    /* albw_input_reads when closing B number `closing` began */
    uint32_t stick;
    AlbwMove last;
    int calibrated;
    _Alignas(4) int16_t clamp[18];
    /* Start, L and R: the page to open next (ask_page) */
    int want;                 /* page + 1, 0 = none */
    uint32_t want_read;       /* albw_input_reads when it was asked for */
    uint32_t keys, eaten;     /* Start / Select as last held; presses the game must not see */
} menu;

/* The game's input reads (services.c 003D48F4, right after the pad in 0048BDDC), once
 * per frame. plat_poll can run more than once in between (pump while waiting for vblank),
 * and the game sees only the last poll before each read. */
uint32_t albw_input_reads;

/* 0014A9B4 installs the current task, 0014AA1C clears it on transition.
 * Compare the relocated TaskMainGame vtable, never a host address or
 * the existence of a UI (TaskFileSelect also constructs one). */
extern const uint32_t DAT_001e3220;

int albw_menu_context(int no_player)
{
    uint32_t seq = data_00712468[0];
    uint32_t task = seq ? WORD(seq, 0x28) : 0;
    uint32_t vt = task ? WORD(task, 0) : 0;
    if (!task || vt != DAT_001e3220) return MENU_TITLE;
    return no_player ? MENU_NO_PLAYER : MENU_FIELD;
}

static int open_layout(uint32_t p)
{
    return p && BYTE(p, 13) == 3 && BYTE(p, 14) == 3;
}

static void hide(uint32_t ui)
{
    if (menu.shown && ui && (!menu.prompt_ui || menu.prompt_ui == ui) &&
        WORD(ui, 0x80) == menu.root) func_00518F7C(ui);
    menu.shown = menu.press = menu.pane = 0;
    menu.idle = 0;
    menu.calibrated = menu.stick = 0;
    menu.last = (AlbwMove){0};
}

static void release_map(uint32_t ui)
{
    hide(ui);
    if (!menu.freeze) return;
    uint32_t freeze = menu.freeze;
    menu.freeze = 0;
    if (ui && WORD(ui, 0x80) == menu.root) {
        if (menu.added_flag) WORD(menu.root, 0x18) &= ~0x40u;
        /* A tutorial can take the page back on channel 1. */
        if (BYTE(menu.root, 0x70) == 3) BYTE(menu.root, 0x70) = menu.channel;
    }
    if (data_00712468[0] == freeze && BYTE(freeze, 0x22) == 1)
        func_0014AE1C(freeze, 0);
    TRACE("release map %x\n", menu.root);
}

static const int tabs[] = {0x120, 0x130, 0x140, 0x144};

/* The tab of the page asked for, once the map is the current page. Else 0. */
static uint32_t wanted_tab(uint32_t root)
{
    if (menu.root != root || menu.child || BYTE(root, 0x78) != MAP) return 0;
    if (menu.want == ITEMS + 1) return WORD(root, 0x140);
    if (menu.want == GEAR + 1) return WORD(root, 0x130);
    return 0;
}

enum {
    MAP_SETTLE = 15,   /* reads before the map is paused again: its tabs and markers appear first */
    PAGE_WAIT = 45     /* reads to wait for a page */
};

static void ask_page(uint32_t root, int page)
{
    menu.root = root;
    menu.want = page + 1;
    menu.want_read = albw_input_reads;
    TRACE("ask for page %d\n", page);
}

/* L and R turn the pages: Items, Map, Gear and round again. */
static int next_page(int page, uint32_t pressed)
{
    static const int order[] = {ITEMS, MAP, GEAR};
    int step = (pressed & KEY_R) ? 1 : (pressed & KEY_L) ? 2 : 0;
    if (!step) return -1;
    for (int i = 0; i < 3; ++i)
        if (order[i] == page) return order[(i + step) % 3];
    return -1;
}

/* Gear's 005190C8 rejects even our freeze. Drop it before the original
 * tab decision, including decisions made with a mouse. The original entry
 * functions 0043D78C / 0043CFFC then own their own freeze and flag. */
uint32_t func_002BEEA8(uint32_t root, uint32_t b, uint32_t c, uint32_t d)
{
    if (menu.freeze && menu.root == root) {
        for (int i = 0; i < 4; ++i) {
            uint32_t tab = WORD(root, tabs[i]);
            if (tab && BYTE(tab, 0x5f)) {
                TRACE("handoff tab +%x\n", tabs[i]);
                release_map(data_007142C8[0]);
                break;
            }
        }
    }
    /* A page asked for: act as if its tab was tapped, so the game's own checks,
     * pause and opening animation apply. */
    uint32_t tab = wanted_tab(root);
    if (!tab || BYTE(tab, 0x5f)) return func_002BEEA8__decomp(root, b, c, d);
    BYTE(tab, 0x5f) = 1;
    uint32_t result = func_002BEEA8__decomp(root, b, c, d);
    BYTE(tab, 0x5f) = 0;
    return result;
}

/* Only inspect the warp result while that exact page is on the stack. */
uint32_t func_00438C78(uint32_t page)
{
    menu.warp = page;
    return func_00438C78__decomp(page);
}

/* HID would see zero axes after focus takes ownership. Run the same
 * clamp and direction conversion on separate state, leaving the player
 * controller untouched. 00489C30 selects bits 20..23, 0048F99C sets
 * press/release to 0.5/0.25. Raw KEY_CPAD_* uses a much lower threshold. */
extern uint32_t func_003D4CD4(int16_t *);
extern void func_003D4978(int16_t *);
extern int16_t *func_003D4C40(int16_t *, int16_t *, int16_t *, int, int);
extern int16_t *func_003D49C4(int16_t *, float *, float *, int, int,
                             float, float, float, float, float, float, float, float);
extern uint32_t func_0048F4E4(void *, uint32_t, const float *, unsigned, float, float);
extern const uint32_t DAT_004578f0;
extern const char s_SE_S_SELECT_004578f8[];
extern void func_00533078(uint32_t, const uint32_t *, unsigned);

uint32_t albw_menu_stick_edges(const PlatInput *p)
{
    if (!p->cpad_x && !p->cpad_y && !menu.calibrated) return 0;
    if (!menu.calibrated) {
        func_003D4CD4(menu.clamp);
        menu.calibrated = 1;
    }
    int16_t x = p->cpad_x, y = p->cpad_y;
    float stick[2];
    func_003D4978(menu.clamp);
    func_003D4C40(menu.clamp, &x, &y, x, y);
    func_003D49C4(menu.clamp, stick, stick + 1, x, y, 0,0,0,0,0,0,0,0);
    uint32_t old = menu.stick;
    menu.stick = func_0048F4E4(menu.clamp, old, stick, 20, 0.5f, 0.25f);
    return menu.stick & ~old;
}

/* File buttons (00458694) read trigger +20 only, in this order.
 * 004576CC plays one select sound per successful transition. */
static int move_focus(const AlbwHit *h, int n, int at, uint32_t page, uint32_t triggers)
{
    static const struct { uint32_t mask; int dx, dy; } moves[] = {
        {KEY_DDOWN | 0x200000, 0, 1}, {KEY_DUP | 0x100000, 0, -1},
        {KEY_DRIGHT | 0x800000, 1, 0}, {KEY_DLEFT | 0x400000, -1, 0}
    };
    for (int i = 0; i < 4; ++i) {
        if (!(triggers & moves[i].mask)) continue;
        int dx = moves[i].dx, dy = moves[i].dy;
        int dest = albw_neighbor(h, n, at, dx, dy, &menu.last);
        if (dest == at) continue;
        uint32_t name[] = {DAT_004578f0, (uint32_t)(uintptr_t)s_SE_S_SELECT_004578f8};
        func_00533078(page, name, 0);
        TRACE("move %x -> %x dir=%d,%d stick=%x\n",
              h[at].pane, h[dest].pane, dx, dy, menu.stick);
        at = dest;
    }
    return at;
}

/* Put the game's cursor around a button of any size.
 * The game (00450180) uses the pane's own width, height and origin. That is wrong for a scaled pane, one
 * placed by its corner, or one partly off the screen. So use the rectangle seen on the screen (AlbwHit). */
enum {
    CURSOR_INSET = 11,   /* the corners are drawn this far inside the frame pane */
    CURSOR_MIN = 32,     /* four corners side by side */
    CURSOR_EDGE = 2      /* kept clear at the screen's edge: the cursor pulses */
};

/* Fit one direction: the middle and size of a button on a screen this long. */
static void fit_cursor(int middle, int size, int screen, float *frame_middle, float *frame_size)
{
    int longest = screen - 2 * CURSOR_EDGE;
    if (size < CURSOR_MIN) size = CURSOR_MIN;
    if (size > longest) size = longest;
    float half = size * 0.5f, m = middle;
    if (m < CURSOR_EDGE + half) m = CURSOR_EDGE + half;
    if (m > screen - CURSOR_EDGE - half) m = screen - CURSOR_EDGE - half;
    *frame_middle = m;
    *frame_size = size + 2 * CURSOR_INSET;
}

static void show_cursor(uint32_t ui, const AlbwHit *h)
{
    uint32_t cursor = WORD(ui, 0xd8);
    if (!cursor) return;
    func_0051A960(ui, h->pane);

    uint32_t layout = WORD(cursor, 0x1c);
    uint32_t frame = func_005229AC(layout, DAT_004501dc);
    if (!frame) return;
    uint32_t base = WORD(WORD(layout, 0), 0x10);
    float x, y;
    fit_cursor(h->x, h->w, 320, &x, &FLOAT(frame, 0x3c));
    fit_cursor(h->y, h->h, 240, &y, &FLOAT(frame, 0x40));
    FLOAT(base, 0x1c) = x - 160;
    FLOAT(base, 0x20) = 120 - y;

    if (!menu.shown) func_00519098(ui);
    menu.shown = 1;
}

static int focus(PlatInput *p, uint32_t ui, uint32_t edge, uint32_t page)
{
    AlbwHit h[HIT_CAP];
    /* Skip uses the touch manager coordinates directly (00485648).
     * Its pane is outside the usual hit list. Demos 8/38 can omit +D8. */
    int skip = page && page == WORD(ui, 0x8c);
    int n;
    if (skip) {
        /* Wait and BtnIn still belong to the demo (004858B8, 0048554C). */
        uint32_t pane = open_layout(page) && BYTE(page, 0x90) == 2 ? WORD(page, 0xb0) : 0;
        n = pane && albw_pane_rect(pane, h);
    } else {
        n = albw_hits(page, h);
    }
    if (menu.prompt_ui && !n && !menu.press) {
        hide(ui);
        return 0; /* Native keys still work on a text-only page. */
    }
    /* A pressed switch can temporarily disable the other buttons. Keep
     * the contact stationary for as long as A is held (0044A798). */
    if (!n && !menu.press && (!menu.shown || ++menu.idle > 60)) return 0;
    if (n) menu.idle = 0;
    if (p->touch) {
        menu.mouse = 1;
        hide(ui);
        return 1;
    }
    uint32_t keys = p->held;
    uint32_t dirs = albw_menu_stick_edges(p) | (edge & (KEY_DUP | KEY_DDOWN | KEY_DLEFT | KEY_DRIGHT));
    p->held &= ~(DIRS | KEY_A | KEY_B);
    if (!menu.prompt_ui) p->held &= ~(KEY_X | KEY_Y | KEY_L | KEY_R);
    p->cpad_x = p->cpad_y = 0;
    if (menu.press && (keys & KEY_A)) goto touch;
    menu.press = 0;
    if (!n) return 1;
    if (menu.mouse && !dirs && !(edge & KEY_A)) return 1;
    menu.mouse = 0;

    int at = 0;
    for (int i = 0; i < n; ++i) {
        if (h[i].pane == menu.pane) { at = i; break; }
        /* Start on the first tab rather than a full-screen map. */
        if (h[i].y > h[at].y + 12 ||
            (abs(h[i].y - h[at].y) <= 12 && h[i].x < h[at].x)) at = i;
    }
    if (menu.pane != h[at].pane) menu.last = (AlbwMove){0};
    /* 00458694 handles A before directions. */
    if (!(edge & KEY_A)) at = move_focus(h, n, at, page, dirs);

    if (menu.pane != h[at].pane && getenv("ALBW_SEL_TRACE")) {
        for (int i = 0; i < n; ++i)
            fprintf(stderr, "control: target %x centre %d,%d size %dx%d (pane %.0fx%.0f scale %.2f base %d)\n",
                    h[i].pane, h[i].x, h[i].y, h[i].w, h[i].h, FLOAT(h[i].pane, 0x3c), FLOAT(h[i].pane, 0x40),
                    FLOAT(h[i].pane, 0x48), BYTE(h[i].pane, 0x47));
    }
    if (menu.pane != h[at].pane || edge)
        TRACE("page %x targets %d pane %x at %d,%d triggers %x keys %x\n",
              page, n, h[at].pane, h[at].x, h[at].y, dirs, edge);
    int same = menu.pane == h[at].pane;
    menu.pane = h[at].pane;
    show_cursor(ui, &h[at]);
    if (!(edge & KEY_A) || !same) return 1;
    if (!albw_aim(h, at, &menu.x, &menu.y)) {
        TRACE("occluded pane %x\n", menu.pane);
        return 1;
    }
    menu.press = menu.pane;
    TRACE("confirm %x at %d,%d\n", menu.press, menu.x, menu.y);
touch:
    p->touch = 1;
    p->touch_x = menu.x;
    p->touch_y = menu.y;
    p->held |= KEY_TOUCH;
    return 1;
}

static void native_page(PlatInput *p, uint32_t ui, uint32_t root, uint32_t page, int state, uint32_t edge)
{
    if (edge) TRACE("native state %d step %d page %x keys %x\n", state, BYTE(root, 0x9c), page, edge);
    if (p->touch || !(edge & KEY_A)) return;
    if (state == ITEMS && page == root && BYTE(root, 0x9c) == 6) {
        uint32_t items = WORD(root, 0x158);
        if (items && BYTE(items, 0xf4) == 0 && BYTE(items, 0x308) < 20 &&
            !(p->held & (KEY_X | KEY_Y))) {
            p->held = (p->held & ~KEY_A) | KEY_Y;
            menu.suppress |= KEY_A;
            menu.alias = KEY_Y;
            TRACE("assign Y slot %d\n", BYTE(items, 0x308));
        }
    } else if (state == GEAR && page && page == WORD(ui, 0x54) && BYTE(ui, 0x58) == 3) {
        uint32_t body = WORD(page, 0x78);
        if (!open_layout(body)) return;
        uint32_t slot = WORD(body, 0x130);
        if (slot < 26 && WORD(body, 0xc8 + 4 * slot)) {
            /* The native action is to display the equipment description. */
            func_00463E98(WORD(body, 0xc8 + 4 * slot), 1, 0, 0);
            TRACE("inspect gear %u\n", slot);
        }
    }
}

static int native_owner(uint32_t ui, uint32_t root, uint32_t page, int state)
{
    if (!page) return 0;
    return (state == ITEMS && page == root) ||
           (state == GEAR && page == WORD(ui, 0x54) && BYTE(ui, 0x58) == 3) ||
           (state == WARP && page == menu.warp);
}

/* A live tutorial/viewer can finish on the same root page. Recognize
 * the return to field controls so focus cannot spill over into gameplay. */
static int event_owns(uint32_t ui)
{
    uint32_t modal = WORD(ui, 0xa0);
    return (data_0070B728[0] && WORD(data_0070B728[0], 0x44)) ||
           (modal && (BYTE(modal,13) || BYTE(modal,14))) ||
           !data_00712450[0] || func_00520B48(data_00712450[0]);
}

static int scripted_ui(uint32_t ui, int state, int step, int context)
{
    return context == MENU_NO_PLAYER || state != MAP || step != 0 || event_owns(ui);
}

/* A cutscene, dialogue or other event is running, or there is no player yet: not a moment for
 * HUD of the port's own (platform.c items_composite). The opening's dream runs no event, but the
 * field's bottom screen is not open during it. Unlike scripted_ui, the player's own Items / Gear
 * page is not one. */
int albw_menu_event(int context)
{
    uint32_t ui = data_007142C8[0];
    return context != MENU_FIELD || !ui || !open_layout(WORD(ui, 0x80)) || event_owns(ui);
}

/* The field is running and the game would let the player open Items now. Returns the page, or 0. */
static uint32_t items_page_ready(const PlatInput *p, int context)
{
    uint32_t ui = data_007142C8[0], freeze = data_00712468[0];
    uint32_t root = ui ? WORD(ui, 0x80) : 0;
    if (context != MENU_FIELD || p->touch) return 0;
    if (!freeze || BYTE(freeze, 0x22)) return 0;                  /* already paused */
    if (!open_layout(root) || albw_touch_page() != root) return 0;
    if (!WORD(ui, 0xd8)) return 0;                                /* no cursor */
    if (scripted_ui(ui, BYTE(root, 0x78), BYTE(root, 0x9c), context)) return 0;
    return root;
}

/* Single-screen mode, "Open Items with: Start". Runs before albw_menu_input.
 *   Start   opens Items, and closes whatever menu is open.
 *   Select  opens the game's pause menu (it gets the game's Start).
 * Where Items cannot open, as in a cutscene, Start goes to the game. */
void albw_menu_start(PlatInput *p, int context, int on)
{
    uint32_t held = p->held & (KEY_START | KEY_SELECT);
    uint32_t pressed = held & ~menu.keys;
    menu.keys = held;
    menu.eaten &= held;   /* eaten until let go */

    if (on && context != MENU_TITLE && !albw_strip_active()) {
        if (menu.prompt_ui) {
            menu.eaten |= held & KEY_SELECT;   /* Start closes it and also reaches the cutscene */
        } else if (menu.root) {
            if (pressed & KEY_START) p->screen = 1;   /* closes the menu */
            menu.eaten |= held;
        } else if (pressed & KEY_START) {
            uint32_t root = items_page_ready(p, context);
            if (root) {
                ask_page(root, ITEMS);
                menu.eaten |= KEY_START;
            }
        }
        int select = p->held & ~menu.eaten & KEY_SELECT;
        if (select) p->held = (p->held & ~KEY_SELECT) | KEY_START;
    }
    p->held &= ~menu.eaten;
}

/* The paused menu's page, for the port's own drawing. None in the live overlay of a tutorial or while the
 * game shows a message: the top screen must be seen then. Other: Warp and the map's other states (no L / R). */
int albw_menu_page(void)
{
    uint32_t ui = data_007142C8[0];
    uint32_t root = ui ? WORD(ui, 0x80) : 0;
    if (!menu.root || menu.root != root || menu.prompt_ui || event_owns(ui)) return ALBW_PAGE_NONE;
    int state = BYTE(root, 0x78);
    return state == ITEMS ? ALBW_PAGE_ITEMS : state == GEAR ? ALBW_PAGE_GEAR :
           state == MAP ? ALBW_PAGE_MAP : ALBW_PAGE_OTHER;
}

/* Single-screen mode: Y shows the selected item's description; Y, A, B or a new touch puts it away. The keys and
 * contact held are albw_menu_hands (menu_gesture.h), outside save states. */
static struct {
    int open;
    uint32_t send;          /* a key pressed for the player, until the game has read it */
    uint32_t send_read;     /* albw_input_reads when it was pressed */
    int check;              /* Gear: open only if the game shows a description for that key */
    uint32_t slot;          /* Gear: the piece asked about (26 and up: none selected yet) */
} info;

enum { INFO_SETTLE = 2 };   /* reads after the key for the description to come up */

/* The game has a description up (0051ABE4 shows the window at +0x70, 0051AD10 hides it). */
static int description_up(void)
{
    uint32_t ui = data_007142C8[0];
    uint32_t window = ui ? WORD(ui, 0x70) : 0;
    return window && (BYTE(window, 13) || BYTE(window, 14));
}

int albw_menu_info_open(void)
{
    return info.open && description_up();
}

/* The piece of equipment selected; 26 and up: none yet (Gear opens with none selected). */
static uint32_t gear_slot(void)
{
    uint32_t page = WORD(data_007142C8[0], 0x54);
    uint32_t body = page ? WORD(page, 0x78) : 0;
    return body ? WORD(body, 0x130) : 26;
}

/* In Gear, A makes the game show the description (native_page), and a direction selects the first piece. The keys
 * pressed with it, and a contact, are the request's until let go. */
static void show_gear_info(uint32_t pressed)
{
    info.open = info.check = 1;
    albw_menu_hands.eaten |= pressed;
    info.slot = gear_slot();
    info.send = info.slot < 26 ? KEY_A : KEY_DRIGHT;
    info.send_read = albw_input_reads;
}

/* on: single-screen mode. Runs on every poll (not in a replay), so that off closes the popup, and a key the popup
 * took stays its own until let go. A contact (mouse, or the stylus finger on Android) is a key here: the popup
 * covers most of the page, so a touch while it is up must not reach the page under it. A new one puts it away, and
 * is the popup's until let go. Y does not bring it up over a contact the game has read: that one is on whatever it
 * touched (002BFF00 holds the button pressed, 8), and taken away there it would be a release on it, a tap (0x10).
 * One the game has not read yet, pressed with Y or in the same frame, is the popup's: Y wins. */
void albw_menu_info_key(PlatInput *p, int on)
{
    uint32_t held = p->held & (KEY_A | KEY_B | KEY_Y | KEY_TOUCH);
    uint32_t pressed = held & ~albw_menu_hands.keys;
    int page = on ? albw_menu_page() : ALBW_PAGE_NONE;
    albw_menu_hands.keys = held;
    albw_menu_hands.eaten &= held;
    if (pressed & KEY_TOUCH) albw_menu_hands.touch_read = albw_input_reads;
    int read = (held & ~albw_menu_hands.eaten & KEY_TOUCH) && albw_menu_hands.touch_read != albw_input_reads;
    if (info.send_read != albw_input_reads) info.send = 0;
    /* Gear: the popup is for the piece asked about, once the game has read the key. One not found yet has no
     * description (00463E98 hides it): no popup then. Nor for a description that comes up later, or for a piece the
     * player has moved on to meanwhile. Settled before a key or contact counts as putting the popup away. */
    if (info.check && !info.send) {
        uint32_t slot = page == ALBW_PAGE_GEAR ? gear_slot() : 26;
        if (info.slot >= 26) info.slot = slot;   /* none was selected: the piece the direction sent selects */
        if (!info.open) info.check = 0;
        else if (page != ALBW_PAGE_GEAR || slot != info.slot || albw_input_reads - info.send_read > INFO_SETTLE)
            info.open = info.check = 0;
        else if (description_up()) info.check = 0;
    }
    if (page != ALBW_PAGE_ITEMS && page != ALBW_PAGE_GEAR) {
        info.open = info.send = 0;
    } else if (pressed && albw_menu_info_open()) {
        info.open = 0;
        albw_menu_hands.eaten |= pressed;
    } else if (page == ALBW_PAGE_GEAR && (pressed & (KEY_A | KEY_Y))) {
        if (read) albw_menu_hands.eaten |= pressed;   /* nothing asked for; the keys are still not the game's */
        else show_gear_info(pressed | (held & KEY_TOUCH));   /* a contact not read yet is the request's too */
    } else if (pressed & KEY_Y) {
        info.open = !read && description_up();   /* an empty slot has none */
        albw_menu_hands.eaten |= KEY_Y;
    } else if (pressed) {
        info.open = 0;
    }
    if (albw_menu_info_open()) albw_menu_hands.eaten |= held & KEY_TOUCH;
    /* After a load the game can hold a button pressed under a contact of the saved state (002BFF00, 8). If the
     * contact held now is the popup's, the game would see it let go there, a tap (0x10). Show it slid off those buttons
     * for the game's next read first, even if let go meanwhile: the game drops the presses itself (0x20). */
    if (albw_menu_hands.loaded) {
        int x, y;
        albw_menu_hands.loaded = 0;
        if ((held & albw_menu_hands.eaten & KEY_TOUCH) && albw_hits_slide_off(&x, &y)) {
            albw_menu_hands.slide = 1;
            albw_menu_hands.slide_x = x, albw_menu_hands.slide_y = y;
            albw_menu_hands.slide_read = albw_input_reads;
        }
    }
    p->held &= ~albw_menu_hands.eaten;
    if (albw_menu_hands.eaten & KEY_TOUCH) p->touch = 0;
    if (albw_menu_hands.slide && albw_menu_hands.slide_read == albw_input_reads) {
        p->touch = 1;
        p->touch_x = albw_menu_hands.slide_x;
        p->touch_y = albw_menu_hands.slide_y;
        p->held |= KEY_TOUCH;
    } else {
        albw_menu_hands.slide = 0;
    }
    p->held |= info.send;
}

/* A save state was loaded (plat_ss_loaded): the game's touch state is the saved one, the player's hands are not. A
 * contact held across the load is the loaded game's from its next read on, unless it is the popup's (then
 * albw_menu_info_key shows it off what the game holds pressed). */
void albw_menu_ss_loaded(void)
{
    albw_menu_hands.loaded = 1;
    albw_menu_hands.slide = 0;
    albw_menu_hands.touch_read = albw_input_reads - 1;
}

static void swallow_keys(PlatInput *p)
{
    p->held &= ~(DIRS | KEY_A | KEY_B | KEY_X | KEY_Y | KEY_L | KEY_R);
    p->cpad_x = p->cpad_y = 0;
}

/* The field map is back and can be paused again. */
static int map_ready(uint32_t ui, uint32_t root, uint32_t page, int step, int context)
{
    uint32_t freeze = data_00712468[0];
    return freeze && !BYTE(freeze, 0x22) && open_layout(root) && page == root &&
           !scripted_ui(ui, MAP, step, context);
}

int albw_menu_input(PlatInput *p, int context)
{
    uint32_t raw = p->held, edge = raw & ~menu.previous;
    menu.previous = raw;
    /* The field shortcut owns the top screen. Never request the R3 overlay
     * or translate its A into a touch while it owns the controls. */
    if (albw_strip_active() || (!menu.root && !menu.prompt_ui && (edge & (KEY_ZL | KEY_ZR)))) {
        uint32_t ui = data_007142C8[0];
        uint32_t root = ui && context == MENU_FIELD ? WORD(ui, 0x80) : 0;
        int ready = open_layout(root) && albw_touch_page() == root &&
                    !scripted_ui(ui, BYTE(root,0x78), BYTE(root,0x9c), context);
        if (albw_strip_input(p, edge, ready)) {
            menu.suppress = raw & (KEY_A | KEY_B | KEY_X | KEY_Y | KEY_L | KEY_R | DIRS);
            if (!albw_strip_active()) menu.calibrated = menu.stick = 0;
            return 0;
        }
    }
    if (context == MENU_TITLE) {
        /* No suppression, aliases or overlay input across the task boundary. */
        if (menu.root || menu.prompt_ui) release_map(data_007142C8[0]);
        menu = (typeof(menu)){.previous = raw, .keys = menu.keys, .eaten = menu.eaten};
        return 0;
    }
    menu.suppress &= raw;
    p->held &= ~menu.suppress;
    if (menu.alias) {
        /* An A turned into Y on Items stays Y while A is held: the game samples
         * input once per frame, and plat_poll can run more than once in between
         * (pump while waiting for vblank), so a one-poll Y could be missed. */
        uint32_t aui = data_007142C8[0], aroot = aui ? WORD(aui, 0x80) : 0;
        if ((menu.suppress & KEY_A) && !p->touch && context != MENU_BLOCKED && aroot &&
            BYTE(aroot, 0x78) == ITEMS && albw_touch_page() == aroot)
            p->held |= menu.alias;
        else
            menu.alias = 0;
    }
    uint32_t ui = data_007142C8[0], freeze = data_00712468[0];
    int active = menu.root || menu.prompt_ui;
    if (!active && !p->screen && !(edge & KEY_A)) return 0;
    uint32_t root = ui ? WORD(ui, 0x80) : 0;
    uint32_t page = albw_touch_page();
    int state = root ? BYTE(root, 0x78) : -1;
    int step = root ? BYTE(root, 0x9c) : -1;
    if (p->screen)
        TRACE("R3 ui %x root %x state %d step %d top %x freeze %d context %d\n",
              ui, root, state, step, page, freeze ? BYTE(freeze,34) : -1, context);
    if (context == MENU_BLOCKED || !ui || (active && menu.root != root) ||
        (menu.prompt_ui && menu.prompt_ui != ui)) goto close;
    if (menu.want) {
        int want = menu.want - 1;
        int cancel = p->screen || (edge & KEY_B);
        if (menu.child && state == MAP) {   /* the last page has closed */
            menu.child = menu.closing = 0;
            menu.want_read = albw_input_reads;
        }
        if (menu.child) {
            if (cancel) menu.want = 0;      /* it goes on closing, to the game */
        } else if (want != MAP && state == want) {
            menu.want = 0;                  /* open */
        } else if (cancel || state != MAP || event_owns(ui)) {   /* a scene started: the controls are its own */
            goto close;
        } else if (want == MAP && albw_input_reads - menu.want_read >= MAP_SETTLE &&
                   map_ready(ui, root, page, step, context)) {
            menu.want = 0;
        } else if (albw_input_reads - menu.want_read <= PAGE_WAIT) {
            swallow_keys(p);
            return 1;
        } else {                            /* the game did not open it: show the map */
            TRACE("page %d did not open\n", want);
            menu.want = menu.root = active = 0;
            p->screen = 1;
        }
    }
    /* B or SCREEN while A holds a synthetic touch on a button: releasing it there
     * would activate the button (002BFF00 sets 0x10, 002BF98C then acts). Cancel
     * it instead, the way a stylus does: keep the contact held but off the button
     * (the game sets 0x20 and drops the press) until A is let go, then close. The
     * page keeps its freeze and channel meanwhile, so the hit dispatch sees it.
     * The game must read that position at least once: A let go on the next poll
     * before a read would otherwise still be a release on the button. Once A has
     * been let go the press is over, and only that read is waited for. */
    if (menu.press && (raw & KEY_A) && !p->touch && ((edge & KEY_B) || p->screen)) {
        if (!menu.drag) {
            menu.drag_read = albw_input_reads;
            menu.drag = 1;
        }
        menu.drag_x = menu.x < 160 ? 319 : 0;
        menu.drag_y = menu.y < 120 ? 239 : 0;
        menu.suppress |= raw & (KEY_A | KEY_B);
    }
    if (menu.drag) {
        if (!(raw & KEY_A)) menu.drag = 2;
        if ((menu.drag == 1 || albw_input_reads == menu.drag_read) && !p->touch) {
            swallow_keys(p);
            p->screen = 0;
            p->touch = 1;
            p->touch_x = menu.drag_x;
            p->touch_y = menu.drag_y;
            p->held |= KEY_TOUCH;
            return 1;
        }
        goto close;
    }

    int native = native_owner(ui, root, page, state);
    if (menu.prompt_ui) {
        int skip = page && page == WORD(ui, 0x8c);
        if (p->screen || (edge & KEY_B) || (!skip && (edge & KEY_START))) goto close;
        if (skip && BYTE(page, 0x90) == 3) goto close;
        /* A held through a handoff must never become a new press. */
        if (menu.page && page != menu.page) goto close;
        if (!native) {
            if (menu.scripted && page == root && freeze && !BYTE(freeze, 0x22) &&
                !scripted_ui(ui, state, step, context)) goto close;
            goto prompt;
        }
        if (menu.press) {
            menu.suppress |= raw & KEY_A;
            p->held &= ~menu.suppress;
        }
        hide(ui);
        menu.prompt_ui = menu.page = 0;
    }
    if (native || (root && (state == ITEMS || state == GEAR || state == WARP) &&
                   (!page || page == root) && menu.root)) {
        if (menu.freeze) {
            /* A game transition outside the tab handler may take ownership. */
            if (state == ITEMS || state == GEAR) menu.freeze = 0;
            release_map(ui);
        }
        if (page && page == menu.warp && state == WARP && BYTE(page, 0x1b2)) goto close;
        int turn = menu.root && !menu.closing && page ? next_page(state, edge) : -1;
        if (turn >= 0) {
            ask_page(root, turn);   /* opens once this one has closed */
            menu.suppress |= raw & (KEY_L | KEY_R);
            p->held &= ~menu.suppress;
        }
        if ((p->screen || turn >= 0) && menu.root) {
            menu.closing = 1;
            menu.closing_read = albw_input_reads;
        }
        if (p->screen) menu.root = root;
        if (menu.root) menu.child = 1;
        /* B goes through the original close animations, 8 times 15 of the game's
         * reads apart: opening transitions would have ignored the first edge. Each
         * B is held until one of the game's reads has seen it, and the reads in
         * between see it let go, so each one is a new press. After the last, a page asked for (L / R) is given
         * up: a later close by the game or a tab must not open it. */
        if (menu.closing && albw_input_reads - menu.closing_read >= 15) {
            menu.closing_read = albw_input_reads;
            if (++menu.closing > 8) menu.closing = menu.want = 0;
        }
        if (menu.closing) {
            int owns_page = page && (page == root || (state == GEAR && page == WORD(ui,0x54)) ||
                                      (state == WARP && page == menu.warp));
            if (albw_input_reads == menu.closing_read && owns_page && !p->touch) p->held |= KEY_B;
        } else native_page(p, ui, root, page, state, edge);
        return menu.root != 0;
    }
    if (!active && !p->screen) return 0;
    if (menu.child || (active && (p->screen || (edge & KEY_B))) || (raw & KEY_START)) goto close;
    int scripted = scripted_ui(ui, state, step, context);
    if (scripted || !freeze || !open_layout(root) || page != root || !WORD(ui, 0xd8))
        goto fallback;
    if (!menu.freeze) {
        if (BYTE(freeze, 0x22) || p->touch) goto fallback;
        AlbwHit initial[HIT_CAP];
        if (!albw_hits(root, initial)) goto fallback;
        menu.root = root;
        menu.freeze = freeze;
        menu.added_flag = !(WORD(root, 0x18) & 0x40);
        /* 004AB57C runs 0019ADE8 for channels 0 and 1 BEFORE hit
         * dispatch. Freeze disconnects and clears both. Borrow the same
         * always-connected channel as native Items (0043CFFC). */
        menu.channel = BYTE(root, 0x70);
        func_0014AE1C(freeze, 1);
        BYTE(root, 0x70) = 3;
        WORD(root, 0x18) |= 0x40;
        TRACE("freeze map %x channel %d -> 3\n", root, menu.channel);
    }
    if (menu.freeze != freeze || BYTE(freeze, 0x22) != 1 || !(WORD(root, 0x18) & 0x40)) goto close;
    int turn = menu.press ? -1 : next_page(MAP, edge);
    if (turn >= 0) {
        release_map(ui);   /* the game pauses for the next page itself */
        ask_page(root, turn);
        menu.suppress |= raw & (KEY_L | KEY_R);
        swallow_keys(p);
        return 1;
    }
    if (focus(p, ui, edge, page)) return 1;
    goto close;

fallback:
    /* Only an explicit SCREEN can enter this mode. Never promote it to
     * a freeze when a script finishes or a temporarily missing page opens. */
    if (active) goto close;
    menu.root = root;
    menu.prompt_ui = ui;
    menu.scripted = scripted || (freeze && BYTE(freeze, 0x22));
    TRACE("live overlay step %d page %x skip %d\n", step, page, page && page == WORD(ui, 0x8c));
prompt:
    menu.page = page;
    if (focus(p, ui, edge, page) && !menu.press && !p->touch)
        menu.suppress |= raw & KEY_A;
    return 1;
close:
    menu.drag = 0; /* a cancelled press ends with the menu, however it closes */
    menu.want = 0;
    if (active) {
        if (menu.prompt_ui) menu.suppress |= raw & (KEY_A | KEY_B);
        else if (!menu.child) menu.suppress |= raw & (KEY_A | KEY_B | KEY_X | KEY_Y | KEY_L | KEY_R);
        release_map(ui);
        menu.prompt_ui = menu.page = menu.root = menu.child = menu.closing = menu.mouse = 0;
        p->held &= ~menu.suppress;
        TRACE("close context %d root %x freeze %d keys %x\n",
              context, root, freeze ? BYTE(freeze,34) : -1, raw);
    } else if (p->screen) TRACE("open rejected ui %x root %x context %d\n", ui, root, context);
    return 0;
}
