/* Host test for native/platform/pause_view.c (single-screen Items / Gear / map): what is shown behind the menu,
 * the X help, and a save-state load. Mock GL; pause_view.c is #included the way platform.c includes it.
 *   clang -m32|-m64 -std=gnu11 -Wall -Wextra -Werror native/platform/test/pause_view_test.c -o pause_view_test
 * (tools/run_host_tests.sh runs it.) */
#include "../platform.h"
#include "../layout.h"
#include <stdio.h>
#include <string.h>

static int g_fail, g_checks;
#define CHECK(c) do { g_checks++; if (!(c)) { fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c); g_fail++; } } while (0)

/* ---- what platform.c gives pause_view.c */
#define GL_DEFINE(ret, name, args) ret (GLPCS *name) args;
GL_FUNCS(GL_DEFINE)
#undef GL_DEFINE
int g_gl_es, g_gl_err_window;
unsigned g_gl_err_seen;
typedef struct { GLuint fbo, color, depth; int w, h; GLint filt; } Target;
static Target screens[2];
static GLuint blit_prog, blit_vao;
static GLint blit_rect_loc = -1, blit_pic_loc = -1;
static const char *BLIT_VS = "";
#define PIC_GLSL ""
static int takes;   /* draws into the backdrop: a still taken from the top screen */
static void target_init(Target *t, int w, int h) { t->fbo = 7; t->w = w; t->h = h; }
static void target_filter(Target *t, GLint f) { t->filt = f; }
static void pic_uniform(GLint loc) { (void)loc; }
GLuint gl_program(const char *vs, const char *fs) { (void)vs; (void)fs; return 1; }
static void menu_gl_init(void) {}
typedef struct { float r, g, b, a; } UiCol;
static float uid_clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
static float ui_text_width(const char *s, float px) { return (float)strlen(s) * px / 2; }
static float ui_font_cap_height_em(void) { return 0.7f; }
static int ui_begin(int w, int h) { (void)w; (void)h; return 0; }
static void ui_text_outlined(float x, float y, float px, UiCol f, UiCol o, const char *s)
{ (void)x; (void)y; (void)px; (void)f; (void)o; (void)s; }
static void ui_end(void) {}

/* ---- the game side (sdk/menu_control.c, sdk/item_strip.c, sdk/gfx.c) */
static int page, info, pouch_reads, shown = 1;
int albw_menu_page(void) { return page; }
int albw_menu_info_open(void) { return info; }
int albw_strip_has_pouch(void) { ++pouch_reads; return 1; }
int albw_gfx_screens_shown(void) { return shown; }

static void mock_draw(GLenum mode, GLint first, GLsizei n) { (void)mode; (void)first; (void)n; ++takes; }
static void mock_bind_fb(GLenum t, GLuint fb) { (void)t; (void)fb; }
static void mock_viewport(GLint x, GLint y, GLsizei w, GLsizei h) { (void)x; (void)y; (void)w; (void)h; }
static void mock_bind_tex(GLenum t, GLuint tex) { (void)t; (void)tex; }
static void mock_u3f(GLint l, GLfloat a, GLfloat b, GLfloat c) { (void)l; (void)a; (void)b; (void)c; }
static void mock_u4fv(GLint l, GLsizei n, const GLfloat *v) { (void)l; (void)n; (void)v; }

#include "../pause_view.c"

/* plat_poll, then plat_composite */
static Target *frame(int menu_open)
{
    pause_view_update(menu_open);
    return pause_backdrop();
}

static void test_backdrop(void)
{
    takes = 0;
    page = ALBW_PAGE_NONE;
    CHECK(!frame(0) && !takes);
    page = ALBW_PAGE_ITEMS;
    CHECK(frame(1) == &g_backdrop && takes == 1);   /* taken once, when the menu opens */
    CHECK(frame(1) == &g_backdrop && takes == 1);
    page = ALBW_PAGE_NONE;
    CHECK(!frame(0) && takes == 1);
    page = ALBW_PAGE_MAP;
    CHECK(frame(1) == &g_backdrop && takes == 2);   /* a new still for the next menu */
    page = ALBW_PAGE_NONE;
    frame(0);
}

/* The pouch is the Items page's (X): not read on other pages or with no menu. */
static void test_pouch(void)
{
    pouch_reads = 0;
    page = ALBW_PAGE_NONE;
    frame(0);
    page = ALBW_PAGE_MAP;
    frame(1);
    page = ALBW_PAGE_GEAR;
    frame(1);
    CHECK(!pouch_reads && !g_pause.pouch);
    page = ALBW_PAGE_ITEMS;
    frame(1);
    CHECK(pouch_reads == 1 && g_pause.pouch);
    page = ALBW_PAGE_NONE;
    frame(0);
}

/* The help line names only what works on that page: Warp has no L / R (#173 review F7). */
static void test_help(void)
{
    page = ALBW_PAGE_MAP;
    frame(1);
    CHECK(!strcmp(pause_help_text(), "A: Select    L / R: Page    B: Close"));
    page = ALBW_PAGE_OTHER;
    CHECK(frame(1) == &g_backdrop);
    CHECK(!strcmp(pause_help_text(), "A: Select    B: Close"));
    page = ALBW_PAGE_NONE;
    frame(0);
}

/* A save state is loaded while a menu is open (F7 / ALBW_SS_AT). The load returns inside plat_end_frame and the
 * next composite runs before the next poll; the top screen holds the old scene or present_now's fill colour until
 * the loaded game shows a frame. No still is taken of that. */
static void test_load(void)
{
    page = ALBW_PAGE_ITEMS;
    shown = 1;
    takes = 0;
    frame(1);
    CHECK(takes == 1);

    /* the loaded state has no menu open */
    pause_view_reset();
    shown = 0;
    CHECK(!pause_backdrop() && takes == 1);
    page = ALBW_PAGE_NONE;
    CHECK(!frame(0) && takes == 1);
    shown = 1;
    CHECK(!frame(0) && takes == 1);

    /* the loaded state has a menu open too */
    page = ALBW_PAGE_ITEMS;
    frame(1);
    takes = 0;
    pause_view_reset();
    shown = 0;
    CHECK(!pause_backdrop() && !takes);
    CHECK(!frame(1) && !takes);              /* nothing of the game's own to show yet */
    shown = 1;
    CHECK(frame(1) == &g_backdrop && takes == 1);   /* the loaded scene, once it is on the screen */
    CHECK(frame(1) == &g_backdrop && takes == 1);
    page = ALBW_PAGE_NONE;
    frame(0);
}

int main(void)
{
    glDrawArrays = mock_draw;
    glBindFramebuffer = mock_bind_fb;
    glViewport = mock_viewport;
    glBindTexture = mock_bind_tex;
    glUniform3f = mock_u3f;
    glUniform4fv = mock_u4fv;
    screens[SCREEN_TOP] = (Target){.fbo = 1, .color = 2, .w = 400, .h = 240};
    (void)pause_view_draw;   /* drawn by platform.c only */
    test_backdrop();
    test_pouch();
    test_help();
    test_load();
    if (g_fail) {
        fprintf(stderr, "pause_view_test: %d of %d checks failed\n", g_fail, g_checks);
        return 1;
    }
    printf("pause_view_test: %d checks passed\n", g_checks);
    return 0;
}
