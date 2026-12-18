/* Host unit tests for native/platform/input.c: default L3 pause menu binding, legacy input.cfg
 * migration, conflict preservation, and live L3/R3 menu/screen/suppression edge behavior (SDL mocked).
 *
 *   clang -m32|-m64 -std=gnu11 -O1 -Wall -Wextra -Werror -Inative/include -Inative/platform \
 *         -I<SDL3 include> native/platform/qol.c native/platform/test/input_test.c -lm -lpthread \
 *         -o input_test && ./input_test
 * (tools/run_host_tests.sh runs it on both 32-bit and 64-bit.) */
#define _GNU_SOURCE
#include "../input.c"
#include <math.h>
#include <stdio.h>
#include <unistd.h>

/* ------------------------------------------------------------------ SDL3 mocks */
static bool g_keys[SDL_SCANCODE_COUNT];
static bool g_pad_btn[SDL_GAMEPAD_BUTTON_COUNT];
static int16_t g_pad_axis[SDL_GAMEPAD_AXIS_COUNT];
static int g_pad_open_ok = 1;
static char g_pad_obj;
#define MOCK_PAD ((SDL_Gamepad *)(void *)&g_pad_obj)
#define MOCK_PAD_ID ((SDL_JoystickID)1)

static const struct { const char *name; SDL_Scancode sc; } g_key_map[] = {
    {"A", SDL_SCANCODE_A}, {"B", SDL_SCANCODE_B}, {"I", SDL_SCANCODE_I}, {"J", SDL_SCANCODE_J},
    {"K", SDL_SCANCODE_K}, {"L", SDL_SCANCODE_L}, {"Q", SDL_SCANCODE_Q}, {"S", SDL_SCANCODE_S},
    {"E", SDL_SCANCODE_E}, {"R", SDL_SCANCODE_R},
    {"W", SDL_SCANCODE_W}, {"X", SDL_SCANCODE_X}, {"Z", SDL_SCANCODE_Z},
    {"Return", SDL_SCANCODE_RETURN}, {"Escape", SDL_SCANCODE_ESCAPE}, {"Tab", SDL_SCANCODE_TAB},
    {"Backspace", SDL_SCANCODE_BACKSPACE}, {"Right Shift", SDL_SCANCODE_RSHIFT},
    {"Left Shift", SDL_SCANCODE_LSHIFT}, {"Up", SDL_SCANCODE_UP}, {"Down", SDL_SCANCODE_DOWN},
    {"Left", SDL_SCANCODE_LEFT}, {"Right", SDL_SCANCODE_RIGHT}, {"F1", SDL_SCANCODE_F1},
    {"Space", SDL_SCANCODE_SPACE},
};

SDL_Scancode SDL_GetScancodeFromName(const char *name) {
    if (!name) return SDL_SCANCODE_UNKNOWN;
    for (size_t i = 0; i < sizeof g_key_map / sizeof g_key_map[0]; i++)
        if (!strcasecmp(name, g_key_map[i].name)) return g_key_map[i].sc;
    return SDL_SCANCODE_UNKNOWN;
}
const char *SDL_GetScancodeName(SDL_Scancode sc) {
    for (size_t i = 0; i < sizeof g_key_map / sizeof g_key_map[0]; i++)
        if (g_key_map[i].sc == sc) return g_key_map[i].name;
    return "";
}
const bool *SDL_GetKeyboardState(int *numkeys) {
    if (numkeys) *numkeys = SDL_SCANCODE_COUNT;
    return g_keys;
}
int SDL_isxdigit(int x) {
    return (x >= '0' && x <= '9') || (x >= 'a' && x <= 'f') || (x >= 'A' && x <= 'F');
}
float SDL_sqrtf(float x) { return sqrtf(x); }
long SDL_lroundf(float x) { return lroundf(x); }
const char *SDL_GetError(void) { return "mock error"; }
void SDL_free(void *mem) { free(mem); }
/* a second controller (GUID 02...), only for the two-controller cases (test_pad_reset) */
static char g_pad2_obj;
#define MOCK_PAD2 ((SDL_Gamepad *)(void *)&g_pad2_obj)
#define MOCK_PAD2_ID ((SDL_JoystickID)2)
bool SDL_IsGamepad(SDL_JoystickID id) { return id == MOCK_PAD_ID || id == MOCK_PAD2_ID; }
SDL_Gamepad *SDL_OpenGamepad(SDL_JoystickID id) {
    if (!g_pad_open_ok) return NULL;
    return id == MOCK_PAD_ID ? MOCK_PAD : id == MOCK_PAD2_ID ? MOCK_PAD2 : NULL;
}
void SDL_CloseGamepad(SDL_Gamepad *g) { (void)g; }
const char *SDL_GetGamepadName(SDL_Gamepad *g) { (void)g; return "Mock Pad"; }
SDL_GUID SDL_GetGamepadGUIDForID(SDL_JoystickID id) {
    SDL_GUID g;
    memset(&g, 0, sizeof g);
    g.data[0] = (Uint8)id;
    return g;
}
void SDL_GUIDToString(SDL_GUID guid, char *pszGUID, int cbGUID) {
    static const char hx[] = "0123456789abcdef";
    int o = 0;
    for (int i = 0; i < 16 && o + 2 < cbGUID; i++) {
        pszGUID[o++] = hx[(guid.data[i] >> 4) & 0xf];
        pszGUID[o++] = hx[guid.data[i] & 0xf];
    }
    if (cbGUID > 0) pszGUID[o] = 0;
}
bool SDL_GamepadHasSensor(SDL_Gamepad *g, SDL_SensorType t) { (void)g; (void)t; return false; }
bool SDL_SetGamepadSensorEnabled(SDL_Gamepad *g, SDL_SensorType t, bool en) { (void)g; (void)t; (void)en; return true; }
bool SDL_GetGamepadSensorData(SDL_Gamepad *g, SDL_SensorType t, float *d, int n) { (void)g; (void)t; (void)d; (void)n; return false; }
SDL_GamepadType SDL_GetGamepadType(SDL_Gamepad *g) { (void)g; return SDL_GAMEPAD_TYPE_XBOXONE; }
const char *SDL_GetGamepadStringForType(SDL_GamepadType t) { (void)t; return "xboxone"; }
Uint16 SDL_GetGamepadVendor(SDL_Gamepad *g) { (void)g; return 0x045e; }
Uint16 SDL_GetGamepadProduct(SDL_Gamepad *g) { (void)g; return 0x02ea; }
static int g_label_style;   /* 0: Xbox labels (south A), 1: Nintendo labels (east A), 2: none known */
SDL_GamepadButtonLabel SDL_GetGamepadButtonLabel(SDL_Gamepad *g, SDL_GamepadButton b) {
    (void)g;
    if (g_label_style == 2) return SDL_GAMEPAD_BUTTON_LABEL_UNKNOWN;
    if (g_label_style == 1) switch (b) {
    case SDL_GAMEPAD_BUTTON_EAST: return SDL_GAMEPAD_BUTTON_LABEL_A;
    case SDL_GAMEPAD_BUTTON_SOUTH: return SDL_GAMEPAD_BUTTON_LABEL_B;
    case SDL_GAMEPAD_BUTTON_NORTH: return SDL_GAMEPAD_BUTTON_LABEL_X;
    case SDL_GAMEPAD_BUTTON_WEST: return SDL_GAMEPAD_BUTTON_LABEL_Y;
    default: return SDL_GAMEPAD_BUTTON_LABEL_UNKNOWN;
    }
    switch (b) {
    case SDL_GAMEPAD_BUTTON_SOUTH: return SDL_GAMEPAD_BUTTON_LABEL_A;
    case SDL_GAMEPAD_BUTTON_EAST: return SDL_GAMEPAD_BUTTON_LABEL_B;
    case SDL_GAMEPAD_BUTTON_WEST: return SDL_GAMEPAD_BUTTON_LABEL_X;
    case SDL_GAMEPAD_BUTTON_NORTH: return SDL_GAMEPAD_BUTTON_LABEL_Y;
    default: return SDL_GAMEPAD_BUTTON_LABEL_UNKNOWN;
    }
}
bool SDL_GetGamepadButton(SDL_Gamepad *g, SDL_GamepadButton b) {
    return g == MOCK_PAD && (unsigned)b < SDL_GAMEPAD_BUTTON_COUNT ? g_pad_btn[b] : false;
}
Sint16 SDL_GetGamepadAxis(SDL_Gamepad *g, SDL_GamepadAxis a) {
    return g == MOCK_PAD && (unsigned)a < SDL_GAMEPAD_AXIS_COUNT ? g_pad_axis[a] : 0;
}
SDL_PropertiesID SDL_GetGamepadProperties(SDL_Gamepad *g) { (void)g; return 0; }
bool SDL_GetBooleanProperty(SDL_PropertiesID p, const char *n, bool d) { (void)p; (void)n; return d; }
bool SDL_SetGamepadLED(SDL_Gamepad *g, Uint8 r, Uint8 gr, Uint8 b) { (void)g; (void)r; (void)gr; (void)b; return false; }
SDL_JoystickID *SDL_GetJoysticks(int *count) {
    if (count) *count = 0;
    return NULL;
}
SDL_JoystickType SDL_GetJoystickTypeForID(SDL_JoystickID id) { (void)id; return SDL_JOYSTICK_TYPE_GAMEPAD; }
SDL_Joystick *SDL_OpenJoystick(SDL_JoystickID id) { (void)id; return NULL; }
void SDL_CloseJoystick(SDL_Joystick *j) { (void)j; }
int SDL_GetNumJoystickButtons(SDL_Joystick *j) { (void)j; return 0; }
int SDL_GetNumJoystickAxes(SDL_Joystick *j) { (void)j; return 0; }
int SDL_GetNumJoystickHats(SDL_Joystick *j) { (void)j; return 0; }
SDL_GUID SDL_GetJoystickGUID(SDL_Joystick *j) { (void)j; SDL_GUID g; memset(&g, 0, sizeof g); return g; }
const char *SDL_GetJoystickName(SDL_Joystick *j) { (void)j; return ""; }
int SDL_AddGamepadMapping(const char *m) { (void)m; return -1; }
int SDL_AddGamepadMappingsFromFile(const char *f) { (void)f; return 0; }

/* ------------------------------------------------------------------ harness */
static int g_fail, g_checks;
#define CHECK(c) do { g_checks++; if (!(c)) { fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c); g_fail++; } } while (0)

static void write_cfg(const char *path, const char *text) {
    FILE *f = fopen(path, "w");
    CHECK(f != NULL);
    if (f) {
        fputs(text, f);
        fclose(f);
    }
}

static void test_defaults_and_migration(void) {
    char dir[] = "/tmp/input_testXXXXXX";
    CHECK(mkdtemp(dir) != NULL);
    char cfg_path[300];
    snprintf(cfg_path, sizeof cfg_path, "%s/input.cfg", dir);

    /* 1. Fresh defaults use "guide, leftstick" for IN_MENU and "rightstick" for IN_SCREEN */
    InputConfig c;
    input_defaults(&c);
    CHECK(!strcmp(c.pad.bind[IN_MENU], "guide, leftstick"));
    CHECK(!strcmp(c.pad.bind[IN_SCREEN], "rightstick"));

    /* 2. Missing file loads defaults */
    CHECK(input_load(cfg_path) == 1);
    input_get_config(&c);
    CHECK(!strcmp(c.pad.bind[IN_MENU], "guide, leftstick"));

    /* 3. Legacy MENU = guide, leftstick&rightstick upgrades when leftstick is unused elsewhere */
    write_cfg(cfg_path,
              "[gamepad]\n"
              "MENU = guide, leftstick&rightstick\n"
              "SCREEN = rightstick\n");
    CHECK(input_load(cfg_path) == 0);
    input_get_config(&c);
    CHECK(!strcmp(c.pad.bind[IN_MENU], "guide, leftstick"));
    CHECK(!strcmp(c.pad.bind[IN_SCREEN], "rightstick"));

    /* 4. Case/whitespace variant of legacy default also upgrades cleanly */
    write_cfg(cfg_path,
              "[gamepad]\n"
              "menu = GUIDE, leftstick & rightstick\n");
    CHECK(input_load(cfg_path) == 0);
    input_get_config(&c);
    CHECK(!strcmp(c.pad.bind[IN_MENU], "guide, leftstick"));

    /* 5. Custom MENU bindings are preserved untouched */
    write_cfg(cfg_path,
              "[gamepad]\n"
              "MENU = guide\n");
    CHECK(input_load(cfg_path) == 0);
    input_get_config(&c);
    CHECK(!strcmp(c.pad.bind[IN_MENU], "guide"));

    write_cfg(cfg_path,
              "[gamepad]\n"
              "MENU = back&start\n");
    CHECK(input_load(cfg_path) == 0);
    input_get_config(&c);
    CHECK(!strcmp(c.pad.bind[IN_MENU], "back&start"));

    write_cfg(cfg_path,
              "[gamepad]\n"
              "MENU = leftstick&rightstick\n");
    CHECK(input_load(cfg_path) == 0);
    input_get_config(&c);
    CHECK(!strcmp(c.pad.bind[IN_MENU], "leftstick&rightstick"));

    write_cfg(cfg_path,
              "[gamepad]\n"
              "MENU = none\n");
    CHECK(input_load(cfg_path) == 0);
    input_get_config(&c);
    CHECK(!strcmp(c.pad.bind[IN_MENU], "none"));

    /* 6. Legacy MENU + leftstick bound to another action keeps legacy MENU untouched */
    write_cfg(cfg_path,
              "[gamepad]\n"
              "MENU = guide, leftstick&rightstick\n"
              "WALK = leftstick\n");
    CHECK(input_load(cfg_path) == 0);
    input_get_config(&c);
    CHECK(!strcmp(c.pad.bind[IN_MENU], "guide, leftstick&rightstick"));
    CHECK(!strcmp(c.pad.bind[IN_WALK], "leftstick"));

    /* 7. Legacy MENU + leftstick used inside a combo on another action keeps legacy MENU untouched */
    write_cfg(cfg_path,
              "[gamepad]\n"
              "MENU = guide, leftstick&rightstick\n"
              "SELECT = back, leftstick&back\n");
    CHECK(input_load(cfg_path) == 0);
    input_get_config(&c);
    CHECK(!strcmp(c.pad.bind[IN_MENU], "guide, leftstick&rightstick"));

    /* 8. Per-controller override migration: upgrades when free, preserves when leftstick is bound */
    write_cfg(cfg_path,
              "[gamepad]\n"
              "MENU = guide, leftstick&rightstick\n"
              "[gamepad 01000000000000000000000000000000]\n"
              "MENU = guide, leftstick&rightstick\n"
              "[gamepad 02000000000000000000000000000000]\n"
              "MENU = guide, leftstick&rightstick\n"
              "WALK = leftstick\n");
    CHECK(input_load(cfg_path) == 0);
    input_get_config(&c);
    CHECK(!strcmp(c.pad.bind[IN_MENU], "guide, leftstick"));
    CHECK(c.n_overrides == 2);
    CHECK(!strcmp(c.overrides[0].bind[IN_MENU], "guide, leftstick"));
    CHECK(!strcmp(c.overrides[1].bind[IN_MENU], "guide, leftstick&rightstick"));

    /* 9. A GUID section that inherits the legacy MENU but binds leftstick itself keeps the old chord
     *    (written explicitly) while the [gamepad] profile moves to L3: L3-to-walk never pauses */
    write_cfg(cfg_path,
              "[gamepad]\n"
              "MENU = guide, leftstick&rightstick\n"
              "[gamepad 03000000000000000000000000000000]\n"
              "WALK = leftstick\n");
    CHECK(input_load(cfg_path) == 0);
    input_get_config(&c);
    CHECK(!strcmp(c.pad.bind[IN_MENU], "guide, leftstick"));
    CHECK(c.n_overrides == 1);
    CHECK(!strcmp(c.overrides[0].bind[IN_MENU], "guide, leftstick&rightstick"));
    CHECK(!strcmp(c.overrides[0].bind[IN_WALK], "leftstick"));

    /* 10. A [gamepad] section without a MENU line had the old default: same rule */
    write_cfg(cfg_path,
              "[gamepad]\n"
              "WALK = leftstick\n");
    CHECK(input_load(cfg_path) == 0);
    input_get_config(&c);
    CHECK(!strcmp(c.pad.bind[IN_MENU], "guide, leftstick&rightstick"));

    write_cfg(cfg_path,
              "[gamepad]\n"
              "A = south\n");
    CHECK(input_load(cfg_path) == 0);
    input_get_config(&c);
    CHECK(!strcmp(c.pad.bind[IN_MENU], "guide, leftstick"));

    /* 11. [gamepad] keeps the old chord (leftstick taken); a GUID section that rebinds WALK away
     *     from leftstick and inherits MENU keeps inheriting (no new explicit MENU is invented) */
    write_cfg(cfg_path,
              "[gamepad]\n"
              "WALK = leftstick\n"
              "[gamepad 04000000000000000000000000000000]\n"
              "WALK = back\n");
    CHECK(input_load(cfg_path) == 0);
    input_get_config(&c);
    CHECK(!strcmp(c.pad.bind[IN_MENU], "guide, leftstick&rightstick"));
    CHECK(c.n_overrides == 1);
    CHECK(c.overrides[0].bind[IN_MENU][0] == 0);

    /* 12. An explicit new-style [gamepad] MENU is the player's: a GUID section is not rewritten */
    write_cfg(cfg_path,
              "[gamepad]\n"
              "MENU = guide, leftstick\n"
              "[gamepad 05000000000000000000000000000000]\n"
              "WALK = leftstick\n");
    CHECK(input_load(cfg_path) == 0);
    input_get_config(&c);
    CHECK(!strcmp(c.pad.bind[IN_MENU], "guide, leftstick"));
    CHECK(c.overrides[0].bind[IN_MENU][0] == 0);

    /* 13. Built-in ZL = E / ZR = R are dropped, like WALK, when an existing input.cfg already uses the key */
    write_cfg(cfg_path, "[keyboard]\nDUP = E\n");
    CHECK(input_load(cfg_path) == 0);
    input_get_config(&c);
    CHECK(!strcmp(c.key[IN_DUP], "E"));
    CHECK(c.key[IN_ZL][0] == 0);
    CHECK(!strcmp(c.key[IN_ZR], "R"));
    write_cfg(cfg_path, "[keyboard]\nY = Space & R\n");
    CHECK(input_load(cfg_path) == 0);
    input_get_config(&c);
    CHECK(!strcmp(c.key[IN_ZL], "E"));
    CHECK(c.key[IN_ZR][0] == 0);
    /* an explicit ZL binding is the player's, even on a shared key */
    write_cfg(cfg_path, "[keyboard]\nDUP = E\nZL = E\n");
    CHECK(input_load(cfg_path) == 0);
    input_get_config(&c);
    CHECK(!strcmp(c.key[IN_DUP], "E") && !strcmp(c.key[IN_ZL], "E"));
    write_cfg(cfg_path, "[keyboard]\nA = X\n");
    CHECK(input_load(cfg_path) == 0);
    input_get_config(&c);
    CHECK(!strcmp(c.key[IN_ZL], "E") && !strcmp(c.key[IN_ZR], "R"));

    c.pad.layout = IN_LAYOUT_XBOX;
    CHECK(input_set_config(&c) == 0);
    CHECK(input_save(cfg_path) == 0 && input_load(cfg_path) == 0);
    input_get_config(&c);
    CHECK(c.pad.layout == IN_LAYOUT_XBOX);
    remove(cfg_path);
    rmdir(dir);
}

static void step_frame(PlatInput *pi) {
    uint32_t kb = 0, gp = 0, cp = 0;
    memset(pi, 0, sizeof *pi);
    CHECK(input_update(pi, &kb, &gp, &cp) == 1);
}

static void test_l3_r3_and_suppression(void) {
    memset(g_keys, 0, sizeof g_keys);
    memset(g_pad_btn, 0, sizeof g_pad_btn);
    memset(g_pad_axis, 0, sizeof g_pad_axis);
    input_shutdown();

    InputConfig def;
    input_defaults(&def);
    CHECK(input_set_config(&def) == 0);

    /* Attach mock gamepad */
    SDL_Event ev;
    memset(&ev, 0, sizeof ev);
    ev.type = SDL_EVENT_GAMEPAD_ADDED;
    ev.gdevice.which = MOCK_PAD_ID;
    input_handle_event(&ev);
    CHECK(input_pad_count() == 1);

    PlatInput pi;
    step_frame(&pi);
    CHECK(!pi.menu && !pi.screen);

    /* Both shortcut keys and both analog triggers reach the same HID bits. */
    for (int i = 0; i < 2; ++i) {
        uint32_t kb, gp, cp, mask = i ? KEY_ZR : KEY_ZL;
        int sc = i ? SDL_SCANCODE_R : SDL_SCANCODE_E;
        int axis = i ? SDL_GAMEPAD_AXIS_RIGHT_TRIGGER : SDL_GAMEPAD_AXIS_LEFT_TRIGGER;
        g_keys[sc] = true;
        CHECK(input_update(&pi, &kb, &gp, &cp) && kb == mask && !gp);
        g_keys[sc] = false;
        g_pad_axis[axis] = 8192;
        CHECK(input_update(&pi, &kb, &gp, &cp) && !kb && !gp);
        g_pad_axis[axis] = 24576;
        CHECK(input_update(&pi, &kb, &gp, &cp) && !kb && gp == mask);
        g_pad_axis[axis] = 0;
        CHECK(input_update(&pi, &kb, &gp, &cp) && !kb && !gp);
    }

    /* L3 alone opens pause menu on press edge without triggering R3 screen flip */
    g_pad_btn[SDL_GAMEPAD_BUTTON_LEFT_STICK] = true;
    step_frame(&pi);
    CHECK(pi.menu == 1 && pi.screen == 0);
    step_frame(&pi);
    CHECK(pi.menu == 0 && pi.screen == 0);   /* holding does not re-trigger */
    g_pad_btn[SDL_GAMEPAD_BUTTON_LEFT_STICK] = false;
    step_frame(&pi);
    CHECK(pi.menu == 0 && pi.screen == 0);

    /* R3 alone flips screen on release without opening menu */
    g_pad_btn[SDL_GAMEPAD_BUTTON_RIGHT_STICK] = true;
    step_frame(&pi);
    CHECK(pi.menu == 0 && pi.screen == 0);
    g_pad_btn[SDL_GAMEPAD_BUTTON_RIGHT_STICK] = false;
    step_frame(&pi);
    CHECK(pi.menu == 0 && pi.screen == 1);

    /* Simultaneous L3+R3 opens menu and spoils R3 so release does NOT flip screen */
    g_pad_btn[SDL_GAMEPAD_BUTTON_LEFT_STICK] = true;
    g_pad_btn[SDL_GAMEPAD_BUTTON_RIGHT_STICK] = true;
    step_frame(&pi);
    CHECK(pi.menu == 1 && pi.screen == 0);
    g_pad_btn[SDL_GAMEPAD_BUTTON_LEFT_STICK] = false;
    g_pad_btn[SDL_GAMEPAD_BUTTON_RIGHT_STICK] = false;
    step_frame(&pi);
    CHECK(pi.menu == 0 && pi.screen == 0);

    /* Staggered R3 then L3 opens menu and spoils R3 release */
    g_pad_btn[SDL_GAMEPAD_BUTTON_RIGHT_STICK] = true;
    step_frame(&pi);
    CHECK(pi.menu == 0 && pi.screen == 0);
    g_pad_btn[SDL_GAMEPAD_BUTTON_LEFT_STICK] = true;
    step_frame(&pi);
    CHECK(pi.menu == 1 && pi.screen == 0);
    g_pad_btn[SDL_GAMEPAD_BUTTON_LEFT_STICK] = false;
    g_pad_btn[SDL_GAMEPAD_BUTTON_RIGHT_STICK] = false;
    step_frame(&pi);
    CHECK(pi.menu == 0 && pi.screen == 0);

    /* Closing pause menu with L3 suppresses L3 until release so holding L3 across close cannot
     * immediately re-open the menu (even when in_menu_prev == 0, e.g. opened via keyboard Esc). */
    g_pad_btn[SDL_GAMEPAD_BUTTON_LEFT_STICK] = true;
    input_suppress_pad_button_until_release(SDL_GAMEPAD_BUTTON_LEFT_STICK);
    step_frame(&pi);
    CHECK(pi.menu == 0);
    step_frame(&pi);
    CHECK(pi.menu == 0);
    /* Releasing L3 clears suppression; the next press opens the menu cleanly */
    g_pad_btn[SDL_GAMEPAD_BUTTON_LEFT_STICK] = false;
    step_frame(&pi);
    CHECK(pi.menu == 0);
    g_pad_btn[SDL_GAMEPAD_BUTTON_LEFT_STICK] = true;
    step_frame(&pi);
    CHECK(pi.menu == 1);
    g_pad_btn[SDL_GAMEPAD_BUTTON_LEFT_STICK] = false;
    step_frame(&pi);

    /* A second controller releasing L3 does not lift the suppression while this one still holds it
     * (the bit is shared: the held controller would re-open the menu on the next poll) */
    g_pad_btn[SDL_GAMEPAD_BUTTON_LEFT_STICK] = true;
    input_suppress_pad_button_until_release(SDL_GAMEPAD_BUTTON_LEFT_STICK);
    memset(&ev, 0, sizeof ev);
    ev.type = SDL_EVENT_GAMEPAD_BUTTON_UP;
    ev.gbutton.which = (SDL_JoystickID)2;
    ev.gbutton.button = SDL_GAMEPAD_BUTTON_LEFT_STICK;
    input_handle_event(&ev);
    step_frame(&pi);
    CHECK(pi.menu == 0);
    /* ... and this controller's own release does */
    g_pad_btn[SDL_GAMEPAD_BUTTON_LEFT_STICK] = false;
    ev.gbutton.which = MOCK_PAD_ID;
    input_handle_event(&ev);
    CHECK((in_suppressed.btn & (1ull << SDL_GAMEPAD_BUTTON_LEFT_STICK)) == 0);
    step_frame(&pi);
    CHECK(pi.menu == 0);

    /* A modal closed (Name Entry OK, Esc out of the pause menu) with L3 still held: no re-open
     * until L3 is released and pressed again */
    g_pad_btn[SDL_GAMEPAD_BUTTON_LEFT_STICK] = true;
    input_require_fresh_press();
    step_frame(&pi);
    CHECK(pi.menu == 0);
    g_pad_btn[SDL_GAMEPAD_BUTTON_LEFT_STICK] = false;
    step_frame(&pi);
    CHECK(pi.menu == 0);
    g_pad_btn[SDL_GAMEPAD_BUTTON_LEFT_STICK] = true;
    step_frame(&pi);
    CHECK(pi.menu == 1);
    g_pad_btn[SDL_GAMEPAD_BUTTON_LEFT_STICK] = false;
    step_frame(&pi);

    /* R3 held across a modal close does not flip the screen on its release */
    g_pad_btn[SDL_GAMEPAD_BUTTON_RIGHT_STICK] = true;
    input_require_fresh_press();
    step_frame(&pi);
    CHECK(pi.screen == 0);
    g_pad_btn[SDL_GAMEPAD_BUTTON_RIGHT_STICK] = false;
    step_frame(&pi);
    CHECK(pi.screen == 0);
    /* ... the next clean R3 click does */
    g_pad_btn[SDL_GAMEPAD_BUTTON_RIGHT_STICK] = true;
    step_frame(&pi);
    g_pad_btn[SDL_GAMEPAD_BUTTON_RIGHT_STICK] = false;
    step_frame(&pi);
    CHECK(pi.screen == 1);

    input_shutdown();
}

static int step_frame_ret(PlatInput *pi) {
    uint32_t kb = 0, gp = 0, cp = 0;
    memset(pi, 0, sizeof *pi);
    return input_update(pi, &kb, &gp, &cp);
}

/* SCREEN sharing a button with a QUIT chord: neither the chord press nor its release flips */
static void test_screen_in_quit_chord(void) {
    memset(g_pad_btn, 0, sizeof g_pad_btn);
    input_shutdown();
    InputConfig cfg;
    input_defaults(&cfg);
    snprintf(cfg.pad.bind[IN_SCREEN], IN_BIND_LEN, "back");
    snprintf(cfg.pad.bind[IN_QUIT], IN_BIND_LEN, "back&start");
    snprintf(cfg.pad.bind[IN_SELECT], IN_BIND_LEN, "none");
    CHECK(input_set_config(&cfg) == 0);
    SDL_Event ev;
    memset(&ev, 0, sizeof ev);
    ev.type = SDL_EVENT_GAMEPAD_ADDED;
    ev.gdevice.which = MOCK_PAD_ID;
    input_handle_event(&ev);
    PlatInput pi;
    CHECK(step_frame_ret(&pi) == 1);

    g_pad_btn[SDL_GAMEPAD_BUTTON_BACK] = true;
    CHECK(step_frame_ret(&pi) == 1);
    CHECK(pi.screen == 0);
    g_pad_btn[SDL_GAMEPAD_BUTTON_START] = true;
    CHECK(step_frame_ret(&pi) == 0);   /* QUIT fires on the chord press */
    CHECK(pi.screen == 0);             /* ... and SCREEN does not read as released */
    g_pad_btn[SDL_GAMEPAD_BUTTON_START] = false;
    step_frame_ret(&pi);
    CHECK(pi.screen == 0);
    g_pad_btn[SDL_GAMEPAD_BUTTON_BACK] = false;
    step_frame_ret(&pi);
    CHECK(pi.screen == 0);             /* spoiled by the chord */

    g_pad_btn[SDL_GAMEPAD_BUTTON_BACK] = true;   /* a clean Back click still flips */
    step_frame_ret(&pi);
    g_pad_btn[SDL_GAMEPAD_BUTTON_BACK] = false;
    CHECK(step_frame_ret(&pi) == 1);
    CHECK(pi.screen == 1);
    input_shutdown();
}

/* L3 already held at boot is not a fresh MENU press */
static void test_boot_held_l3(void) {
    memset(g_pad_btn, 0, sizeof g_pad_btn);
    InputConfig def;
    input_defaults(&def);
    CHECK(input_set_config(&def) == 0);
    SDL_Event ev;
    memset(&ev, 0, sizeof ev);
    ev.type = SDL_EVENT_GAMEPAD_ADDED;
    ev.gdevice.which = MOCK_PAD_ID;
    input_handle_event(&ev);
    g_pad_btn[SDL_GAMEPAD_BUTTON_LEFT_STICK] = true;
    PlatInput pi;
    step_frame(&pi);
    CHECK(pi.menu == 0);
    g_pad_btn[SDL_GAMEPAD_BUTTON_LEFT_STICK] = false;
    step_frame(&pi);
    g_pad_btn[SDL_GAMEPAD_BUTTON_LEFT_STICK] = true;
    step_frame(&pi);
    CHECK(pi.menu == 1);
    g_pad_btn[SDL_GAMEPAD_BUTTON_LEFT_STICK] = false;
    step_frame(&pi);
    input_shutdown();
}

static void test_face_layouts(void) {
    InputConfig cfg;
    input_defaults(&cfg);
    CHECK(input_set_config(&cfg) == 0);
    SDL_Event ev = {0};
    ev.type = SDL_EVENT_GAMEPAD_ADDED;
    ev.gdevice.which = MOCK_PAD_ID;
    input_handle_event(&ev);
    char name[64];
    CHECK(input_active_pad(name, sizeof name) == MOCK_PAD_ID && !strcmp(name, "Mock Pad"));
    const int face[] = {SDL_GAMEPAD_BUTTON_EAST, SDL_GAMEPAD_BUTTON_SOUTH,
                        SDL_GAMEPAD_BUTTON_NORTH, SDL_GAMEPAD_BUTTON_WEST};
    const unsigned keys[] = {KEY_A, KEY_B, KEY_X, KEY_Y};
    for (int layout = 0; layout <= IN_LAYOUT_XBOX; ++layout) {
        cfg.pad.layout = layout;
        CHECK(input_set_config(&cfg) == 0);
        for (int a = 0; a < 4; ++a) {
            int button = face[layout == IN_LAYOUT_POSITIONAL ? a : (a ^ 1)];
            CHECK(in_menu_face(MOCK_PAD_ID, button) == face[a ^ 1]);
#ifdef ALBW_ANDROID
            CHECK(input_menu_button(MOCK_PAD_ID, button) == face[a ^ 1]);
#else
            /* Desktop menus keep SDL's physical meaning (south accepts, east cancels), as the
             * on-screen legends say: the layout setting only changes the game's A/B/X/Y. */
            CHECK(input_menu_button(MOCK_PAD_ID, button) == button);
#endif
            ev.type = SDL_EVENT_GAMEPAD_BUTTON_DOWN;
            ev.gbutton.which = MOCK_PAD_ID;
            ev.gbutton.button = button;
            input_handle_event(&ev);
            uint32_t id = 0, kb, gp, cp;
            CHECK(input_capture(name, sizeof name, &id) && id == MOCK_PAD_ID);
            CHECK(!strcmp(name, in_button_name(button)));
            PlatInput pi = {0};
            g_pad_btn[button] = true;
            input_update(&pi, &kb, &gp, &cp);
            CHECK(gp == keys[a]);
            g_pad_btn[button] = false;
            step_frame(&pi);
        }
    }
    ev.type = SDL_EVENT_GAMEPAD_REMOVED;
    ev.gdevice.which = MOCK_PAD_ID;
    input_handle_event(&ev);
    CHECK(input_active_pad(NULL, 0) == 0);
    input_shutdown();
}

/* D1 (PR #152): the menu legends name the button that really does each menu action: the physical button that
 * input_menu_button turns into south (confirm), east (cancel / close), west (reset) or north, as the active
 * controller prints it. Android follows the A/B/X/Y layout; desktop keeps the physical meaning. */
static void test_menu_legend_labels(void) {
    InputConfig cfg;
    input_defaults(&cfg);
    CHECK(input_set_config(&cfg) == 0);
    InputMenuLabels L;
    input_menu_labels(0, &L);   /* no controller: the Xbox names the legends always used */
    CHECK(!strcmp(L.confirm, "A") && !strcmp(L.cancel, "B") && !strcmp(L.reset, "X") && !strcmp(L.alt, "Y"));
    SDL_Event ev = {0};
    ev.type = SDL_EVENT_GAMEPAD_ADDED;
    ev.gdevice.which = MOCK_PAD_ID;
    static const int menu[4] = {SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_EAST, SDL_GAMEPAD_BUTTON_WEST,
                                SDL_GAMEPAD_BUTTON_NORTH};
    for (int style = 0; style < 3; ++style) {
        g_label_style = style;
        input_handle_event(&ev);   /* (re)read the labels */
        for (int layout = 0; layout <= IN_LAYOUT_XBOX; ++layout) {
            cfg.pad.layout = layout;
            CHECK(input_set_config(&cfg) == 0);
            for (int android = 0; android < 2; ++android) {
                in_menu_labels_for(MOCK_PAD_ID, android, &L);
                const char *got[4] = {L.confirm, L.cancel, L.reset, L.alt};
                for (int m = 0; m < 4; ++m) {
                    int phys = android ? in_menu_physical_face(MOCK_PAD_ID, menu[m]) : menu[m];
                    /* the inverse of the menu mapping, and that button's printed label */
                    CHECK((android ? in_menu_face(MOCK_PAD_ID, phys) : phys) == menu[m]);
                    CHECK(!strcmp(got[m], input_button_label(MOCK_PAD_ID, phys)));
                }
            }
        }
        /* the PR #152 D1 case: an Xbox pad on the default (Nintendo positions) layout on Android: east
         * confirms (it is the 3DS A), and the Xbox pad prints B on it */
        cfg.pad.layout = IN_LAYOUT_POSITIONAL;
        CHECK(input_set_config(&cfg) == 0);
        in_menu_labels_for(MOCK_PAD_ID, 1, &L);
        if (style == 0) CHECK(!strcmp(L.confirm, "B") && !strcmp(L.cancel, "A") && !strcmp(L.reset, "Y") && !strcmp(L.alt, "X"));
        if (style == 1) CHECK(!strcmp(L.confirm, "A") && !strcmp(L.cancel, "B") && !strcmp(L.reset, "X") && !strcmp(L.alt, "Y"));
        /* desktop: south confirms; a Nintendo pad prints B there */
        in_menu_labels_for(MOCK_PAD_ID, 0, &L);
        if (style == 0) CHECK(!strcmp(L.confirm, "A") && !strcmp(L.cancel, "B"));
        if (style == 1) CHECK(!strcmp(L.confirm, "B") && !strcmp(L.cancel, "A"));
        if (style == 2) CHECK(!strcmp(L.confirm, "A") && !strcmp(L.cancel, "B"));   /* unknown: positions */
        InputMenuLabels P;
        input_menu_labels(MOCK_PAD_ID, &P);
#ifdef ALBW_ANDROID
        in_menu_labels_for(MOCK_PAD_ID, 1, &L);
#endif
        CHECK(!strcmp(P.confirm, L.confirm) && !strcmp(P.cancel, L.cancel));
    }
    g_label_style = 0;
    ev.type = SDL_EVENT_GAMEPAD_REMOVED;
    input_handle_event(&ev);
    input_shutdown();
}

/* D4 (PR #152): the pause menu edits the field that is in effect for the active controller: its
 * [gamepad <GUID>] override when that sets the field, else the [gamepad] defaults (inherited fields). */
static void test_edit_profile(void) {
    InputConfig cfg;
    input_defaults(&cfg);
    int ov = -1;
    CHECK(input_edit_profile(&cfg, "", IN_A, &ov) == &cfg.pad && ov == 0);
    CHECK(input_edit_profile(&cfg, "0100", IN_EDIT_LAYOUT, &ov) == &cfg.pad && ov == 0);
    cfg.n_overrides = 1;
    InputPadProfile *o = &cfg.overrides[0];
    memset(o, 0, sizeof *o);
    snprintf(o->guid, sizeof o->guid, "01000000000000000000000000000000");
    o->layout = o->circle_pad = o->c_stick = IN_UNSET;
    o->stick_deadzone = o->cstick_deadzone = o->stick_outer = o->trigger_threshold = IN_UNSET;
    snprintf(o->bind[IN_A], IN_BIND_LEN, "south");
    const char *g = "01000000000000000000000000000000";
    CHECK(input_edit_profile(&cfg, g, IN_A, &ov) == o && ov == 1);             /* set in the override */
    CHECK(input_edit_profile(&cfg, g, IN_B, &ov) == &cfg.pad && ov == 0);      /* inherited */
    CHECK(input_edit_profile(&cfg, g, IN_EDIT_LAYOUT, &ov) == &cfg.pad && ov == 0);
    o->layout = IN_LAYOUT_XBOX;
    CHECK(input_edit_profile(&cfg, g, IN_EDIT_LAYOUT, &ov) == o && ov == 1);
    CHECK(input_edit_profile(&cfg, "02000000000000000000000000000000", IN_A, &ov) == &cfg.pad && ov == 0);
    CHECK(input_edit_profile(&cfg, NULL, IN_A, &ov) == &cfg.pad && ov == 0);
    /* GUIDs compare case-insensitively, as the [gamepad <GUID>] lookup does */
    CHECK(input_edit_profile(&cfg, "01000000000000000000000000000000", IN_A, NULL) == o);
    /* the active controller's GUID (the key of its override section) */
    CHECK(input_set_config(&cfg) == 0);
    char guid[33] = "x";
    CHECK(input_active_pad_guid(guid, sizeof guid) == -1 && guid[0] == 0);
    SDL_Event ev = {0};
    ev.type = SDL_EVENT_GAMEPAD_ADDED;
    ev.gdevice.which = MOCK_PAD_ID;
    input_handle_event(&ev);
    CHECK(input_active_pad_guid(guid, sizeof guid) == 0 && !strcmp(guid, g));
    CHECK(input_edit_profile(&cfg, guid, IN_A, &ov) == o && ov == 1);
    ev.type = SDL_EVENT_GAMEPAD_REMOVED;
    input_handle_event(&ev);
    input_shutdown();
}

/* F8 (PR #152): "Reset controls to default" for controllers has one scope per reset, fixed when armed: the
 * armed controller's own [gamepad <GUID>] bindings only, or else the shared [gamepad] bindings only. A
 * controller switch between arming and confirming does not move it; a disconnect cancels it. */
static void pad_event(Uint32 type, SDL_JoystickID id) {
    SDL_Event ev;
    memset(&ev, 0, sizeof ev);
    ev.type = type;
    if (type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) ev.gbutton.which = id, ev.gbutton.button = SDL_GAMEPAD_BUTTON_SOUTH;
    else ev.gdevice.which = id;
    input_handle_event(&ev);
}
static void test_pad_reset(void) {
    const char *g1 = "01000000000000000000000000000000";   /* MOCK_PAD_ID's GUID; MOCK_PAD2_ID has no section */
    static InputConfig cfg, def, c, before;
    input_defaults(&def);
    cfg = def;
    snprintf(cfg.pad.bind[IN_B], IN_BIND_LEN, "north");   /* a shared binding changed for all controllers */
    CHECK(strcmp(def.pad.bind[IN_B], "north") != 0);
    cfg.n_overrides = 1;
    InputPadProfile *o = &cfg.overrides[0];
    memset(o, 0, sizeof *o);
    snprintf(o->guid, sizeof o->guid, "%s", g1);
    o->layout = o->circle_pad = o->c_stick = IN_UNSET;
    o->stick_deadzone = o->cstick_deadzone = o->stick_outer = o->trigger_threshold = IN_UNSET;
    snprintf(o->bind[IN_A], IN_BIND_LEN, "west");          /* controller 1's own binding */
    CHECK(input_set_config(&cfg) == 0);
    InputPadReset r;

    /* 1. controller 1 has its own binding: only that is cleared; the shared B stays */
    pad_event(SDL_EVENT_GAMEPAD_ADDED, MOCK_PAD_ID);
    input_pad_reset_arm(&r);
    CHECK(r.id == MOCK_PAD_ID && !strcmp(r.guid, g1) && r.own == 1);
    input_get_config(&c);
    CHECK(input_pad_reset_apply(&r, &c) == 1);
    CHECK(c.n_overrides == 1 && c.overrides[0].bind[IN_A][0] == 0);
    CHECK(!strcmp(c.pad.bind[IN_B], "north"));

    /* 2. armed on controller 1, then controller 2 (no section) presses: still controller 1's reset */
    pad_event(SDL_EVENT_GAMEPAD_ADDED, MOCK_PAD2_ID);
    CHECK(input_active_pad(NULL, 0) == MOCK_PAD_ID);
    input_pad_reset_arm(&r);
    pad_event(SDL_EVENT_GAMEPAD_BUTTON_DOWN, MOCK_PAD2_ID);
    CHECK(input_active_pad(NULL, 0) == MOCK_PAD2_ID);
    input_get_config(&c);
    CHECK(input_pad_reset_apply(&r, &c) == 1);
    CHECK(c.overrides[0].bind[IN_A][0] == 0);
    CHECK(!strcmp(c.pad.bind[IN_B], "north"));

    /* 3. controller 2 has no section: the shared bindings go back to the defaults, controller 1's stay */
    input_pad_reset_arm(&r);
    CHECK(r.id == MOCK_PAD2_ID && r.own == 0);
    input_get_config(&c);
    CHECK(input_pad_reset_apply(&r, &c) == 0);
    CHECK(!strcmp(c.pad.bind[IN_B], def.pad.bind[IN_B]));
    CHECK(!strcmp(c.overrides[0].bind[IN_A], "west"));

    /* 4. armed on controller 1, which then disconnects: nothing is reset (not controller 2's scope) */
    pad_event(SDL_EVENT_GAMEPAD_BUTTON_DOWN, MOCK_PAD_ID);
    input_pad_reset_arm(&r);
    CHECK(r.own == 1);
    pad_event(SDL_EVENT_GAMEPAD_REMOVED, MOCK_PAD_ID);
    CHECK(input_active_pad(NULL, 0) == MOCK_PAD2_ID);
    input_get_config(&c);
    before = c;
    CHECK(input_pad_reset_apply(&r, &c) == -1);
    CHECK(!memcmp(&c, &before, sizeof c));

    /* 5. armed for controller 1's section, which is gone by the confirm: nothing is reset */
    pad_event(SDL_EVENT_GAMEPAD_ADDED, MOCK_PAD_ID);
    pad_event(SDL_EVENT_GAMEPAD_BUTTON_DOWN, MOCK_PAD_ID);
    input_pad_reset_arm(&r);
    CHECK(r.own == 1);
    input_get_config(&c);
    c.n_overrides = 0;
    before = c;
    CHECK(input_pad_reset_apply(&r, &c) == -1);
    CHECK(!memcmp(&c, &before, sizeof c));

    /* 6. a section that sets no binding (only a layout) is not "this controller's bindings" */
    InputConfig lay = cfg;
    lay.overrides[0].bind[IN_A][0] = 0;
    lay.overrides[0].layout = IN_LAYOUT_XBOX;
    CHECK(input_set_config(&lay) == 0);
    input_pad_reset_arm(&r);
    CHECK(r.id == MOCK_PAD_ID && r.own == 0);
    input_get_config(&c);
    CHECK(input_pad_reset_apply(&r, &c) == 0);
    CHECK(!strcmp(c.pad.bind[IN_B], def.pad.bind[IN_B]) && c.overrides[0].layout == IN_LAYOUT_XBOX);

    /* 7. no controller connected: the shared bindings */
    pad_event(SDL_EVENT_GAMEPAD_REMOVED, MOCK_PAD_ID);
    pad_event(SDL_EVENT_GAMEPAD_REMOVED, MOCK_PAD2_ID);
    CHECK(input_set_config(&cfg) == 0);
    input_pad_reset_arm(&r);
    CHECK(r.id == 0 && r.guid[0] == 0 && r.own == 0);
    input_get_config(&c);
    CHECK(input_pad_reset_apply(&r, &c) == 0);
    CHECK(!strcmp(c.pad.bind[IN_B], def.pad.bind[IN_B]) && !strcmp(c.overrides[0].bind[IN_A], "west"));
    input_shutdown();
}

/* F8 review F1 (PR #152): an armed menu prompt names the buttons of the controller it was armed with; the menu
 * disarms it when the active controller changes away from that one (menu_event). A trigger or stick crossing on
 * another controller makes that one active, as a button does; axis noise below the press threshold does not, so
 * an idle second controller never disarms a prompt. */
static void axis_event(SDL_JoystickID id, Uint8 axis, Sint16 v) {
    SDL_Event ev;
    memset(&ev, 0, sizeof ev);
    ev.type = SDL_EVENT_GAMEPAD_AXIS_MOTION;
    ev.gaxis.which = id, ev.gaxis.axis = axis, ev.gaxis.value = v;
    input_handle_event(&ev);
}
static void test_axis_active_switch(void) {
    static InputConfig cfg;
    input_defaults(&cfg);
    CHECK(input_set_config(&cfg) == 0);
    pad_event(SDL_EVENT_GAMEPAD_ADDED, MOCK_PAD_ID);
    pad_event(SDL_EVENT_GAMEPAD_ADDED, MOCK_PAD2_ID);
    pad_event(SDL_EVENT_GAMEPAD_BUTTON_DOWN, MOCK_PAD_ID);
    CHECK(input_active_pad(NULL, 0) == MOCK_PAD_ID);
    axis_event(MOCK_PAD2_ID, SDL_GAMEPAD_AXIS_LEFTX, 1200);           /* drift */
    axis_event(MOCK_PAD2_ID, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 900);    /* a resting trigger */
    CHECK(input_active_pad(NULL, 0) == MOCK_PAD_ID);
    axis_event(MOCK_PAD2_ID, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 32767);  /* pulled */
    CHECK(input_active_pad(NULL, 0) == MOCK_PAD2_ID);
    axis_event(MOCK_PAD2_ID, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 0);
    pad_event(SDL_EVENT_GAMEPAD_BUTTON_DOWN, MOCK_PAD_ID);
    axis_event(MOCK_PAD2_ID, SDL_GAMEPAD_AXIS_LEFTY, -32768);         /* a stick push */
    CHECK(input_active_pad(NULL, 0) == MOCK_PAD2_ID);
    pad_event(SDL_EVENT_GAMEPAD_REMOVED, MOCK_PAD_ID);
    pad_event(SDL_EVENT_GAMEPAD_REMOVED, MOCK_PAD2_ID);
    input_shutdown();
}

/* F8 round-2 review R2-F2 (PR #152): menu_event disarms an armed prompt when an axis event moves the active
 * controller off the one it was armed with (input_active_pad_left, given the active id before and after the
 * event). Armed with no controller (0), then the first controller connects and becomes active (in_pad_open):
 * its drift switches nothing, so it must not disarm; a crossing on a second controller does. */
static uint32_t axis_left(uint32_t armed, SDL_JoystickID id, Uint8 axis, Sint16 v) {
    uint32_t before = input_active_pad(NULL, 0);
    axis_event(id, axis, v);
    return (uint32_t)input_active_pad_left(armed, before, input_active_pad(NULL, 0));
}
static void test_armed_pad_hotplug(void) {
    static InputConfig cfg;
    input_defaults(&cfg);
    CHECK(input_set_config(&cfg) == 0);
    uint32_t armed = input_active_pad(NULL, 0);                        /* armed with no controller */
    CHECK(armed == 0);
    pad_event(SDL_EVENT_GAMEPAD_ADDED, MOCK_PAD_ID);
    CHECK(input_active_pad(NULL, 0) == MOCK_PAD_ID);                   /* the first one becomes active */
    CHECK(!axis_left(armed, MOCK_PAD_ID, SDL_GAMEPAD_AXIS_LEFTX, 1200));        /* its drift */
    CHECK(!axis_left(armed, MOCK_PAD_ID, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 900)); /* a resting trigger */
    CHECK(!axis_left(armed, MOCK_PAD_ID, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 32767)); /* it is already active */
    axis_event(MOCK_PAD_ID, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 0);
    pad_event(SDL_EVENT_GAMEPAD_ADDED, MOCK_PAD2_ID);
    CHECK(input_active_pad(NULL, 0) == MOCK_PAD_ID);                   /* a second one does not */
    CHECK(!axis_left(armed, MOCK_PAD2_ID, SDL_GAMEPAD_AXIS_LEFTX, 1200));
    CHECK(axis_left(armed, MOCK_PAD2_ID, SDL_GAMEPAD_AXIS_LEFTY, -32768));      /* switched to pad 2 */
    axis_event(MOCK_PAD2_ID, SDL_GAMEPAD_AXIS_LEFTY, 0);
    /* armed with pad 1 active: pad 2 taking over disarms, pad 1 taking it back does not count as leaving */
    pad_event(SDL_EVENT_GAMEPAD_BUTTON_DOWN, MOCK_PAD_ID);
    armed = input_active_pad(NULL, 0);
    CHECK(armed == MOCK_PAD_ID);
    CHECK(!axis_left(armed, MOCK_PAD2_ID, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 900));
    CHECK(axis_left(armed, MOCK_PAD2_ID, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 32767));
    axis_event(MOCK_PAD2_ID, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 0);
    CHECK(!axis_left(armed, MOCK_PAD_ID, SDL_GAMEPAD_AXIS_LEFTY, -32768));
    pad_event(SDL_EVENT_GAMEPAD_REMOVED, MOCK_PAD_ID);
    pad_event(SDL_EVENT_GAMEPAD_REMOVED, MOCK_PAD2_ID);
    input_shutdown();
}

int main(void) {
    test_boot_held_l3();   /* first: needs the process-start edge state */
    test_defaults_and_migration();
    test_l3_r3_and_suppression();
    test_screen_in_quit_chord();
    test_face_layouts();
    test_menu_legend_labels();
    test_edit_profile();
    test_pad_reset();
    test_axis_active_switch();
    test_armed_pad_hotplug();
    printf("input: %d checks, %d failed (%d-bit)\n", g_checks, g_fail, (int)(sizeof(void *) * 8));
    return g_fail != 0;
}
