/* Single-screen mode: how Items, Gear and the paused map look. Included by platform.c.
 *
 * The bottom screen is laid over the top one. The game also draws the selected item's description on the top
 * screen, where the menu would cover it. So a dimmed still of the game is shown behind the menu, and the
 * description is a popup (Y). A line at the bottom names the buttons. */

typedef struct {
    int page;    /* ALBW_PAGE_* */
    int info;    /* the description is wanted and there is one */
    int pouch;   /* items can go on X */
} PauseView;
static PauseView g_pause;   /* set by plat_poll */

static Target g_backdrop;
static int g_backdrop_ready;

/* The description panel on the top screen, 3DS pixels from its middle (x) and top (y).
 * Its corners are cut off. */
enum { INFO_HALF_W = 161, INFO_Y = 4, INFO_H = 168, INFO_CORNER = 13 };

static void pause_view_update(int menu_open) {
    g_pause.page = menu_open ? albw_menu_page() : ALBW_PAGE_NONE;
    g_pause.info = g_pause.page && albw_menu_info_open();
    g_pause.pouch = g_pause.page == ALBW_PAGE_ITEMS && albw_strip_has_pouch();
    if (!menu_open) g_backdrop_ready = 0;   /* kept while a message hides it */
}

/* A save state was loaded (plat_ss_reset_ui): the next composite runs before the next poll, so the page polled
 * before the load must not be drawn over the loaded game. */
static void pause_view_reset(void) {
    memset(&g_pause, 0, sizeof g_pause);
    g_backdrop_ready = 0;
}

static void backdrop_resize(int w, int h) {
    if (g_backdrop.w == w && g_backdrop.h == h) return;
    if (g_backdrop.fbo) {
        glDeleteFramebuffers(1, &g_backdrop.fbo);
        glDeleteTextures(1, &g_backdrop.color);
        glDeleteRenderbuffers(1, &g_backdrop.depth);
    }
    target_init(&g_backdrop, w, h);
}

/* Keep a dimmed copy of the top screen, taken before the game draws the description on it. */
static void backdrop_take(void) {
    static const float whole[4] = {-1, -1, 2, 2};
    const Target *top = &screens[SCREEN_TOP];
    backdrop_resize(top->w, top->h);
    glBindFramebuffer(GL_FRAMEBUFFER, g_backdrop.fbo);
    glViewport(0, 0, g_backdrop.w, g_backdrop.h);
    glBindTexture(GL_TEXTURE_2D, top->color);
    glUniform3f(blit_pic_loc, -0.65f, 0, 0);   /* 35 % brightness */
    glUniform4fv(blit_rect_loc, 1, whole);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    g_backdrop_ready = 1;
}

/* The picture to show instead of the top screen, or NULL. Called with blit_prog in use; may change the
 * framebuffer, viewport and uniforms. */
static __attribute__((noinline)) Target *pause_backdrop(void) {
    if (!g_pause.page) return NULL;
    /* After a load the top screen holds the old scene or present_now's fill colour until the loaded game shows a
     * frame: no still of that (qol_plat.c: no slot picture either). */
    if (!g_backdrop_ready && !albw_gfx_screens_shown()) return NULL;
    if (!g_backdrop_ready) backdrop_take();
    return &g_backdrop;
}

static GLuint info_prog;
static GLint info_src_loc, info_rect_loc, info_pic_loc, info_size_loc;
static const char *INFO_FS =
    "#version 330 core\n"
    "in vec2 uv; out vec4 o; uniform sampler2D tex; uniform vec4 src; uniform vec3 size;\n" PIC_GLSL
    "void main(){\n"
    "  vec2 edge = min(uv, 1.0 - uv) * size.xy;\n"
    "  if (edge.x + edge.y < size.z) discard;\n"
    "  o = vec4(pic_adjust(texture(tex, src.xy + uv * src.zw).rgb), 1.0); }\n";

static int info_prepare_program(void) {
    if (info_prog) return 1;
    info_prog = gl_program(BLIT_VS, INFO_FS);
    if (!info_prog) return 0;
    info_src_loc = glGetUniformLocation(info_prog, "src");
    info_rect_loc = glGetUniformLocation(info_prog, "rect");
    info_pic_loc = glGetUniformLocation(info_prog, "pic");
    info_size_loc = glGetUniformLocation(info_prog, "size");
    return 1;
}

/* The description, cut out of the top screen, in the middle of the menu. */
static void info_popup(const Layout *l) {
    Target *top = &screens[SCREEN_TOP];
    const LayoutRect *menu = &l->r[SCREEN_BOTTOM];
    if (!info_prepare_program()) return;

    float unit = top->h / 240.0f;
    float src_w = 2 * INFO_HALF_W * unit / top->w, src_h = INFO_H / 240.0f;
    float src[4] = {0.5f - src_w / 2, 1 - INFO_Y / 240.0f - src_h, src_w, src_h};

    float w = menu->w * 0.92f, h = w * INFO_H / (2 * INFO_HALF_W);
    float x = menu->x + (menu->w - w) / 2, y = menu->y + (menu->h - h) / 2;
    float rect[4] = {x / l->ww * 2 - 1, 1 - (y + h) / l->wh * 2, w / l->ww * 2, h / l->wh * 2};

    glUseProgram(info_prog);
    pic_uniform(info_pic_loc);
    glBindVertexArray(blit_vao);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, top->color);
    target_filter(top, GL_LINEAR);
    glUniform4fv(info_src_loc, 1, src);
    glUniform4fv(info_rect_loc, 1, rect);
    glUniform3f(info_size_loc, 2 * INFO_HALF_W, INFO_H, INFO_CORNER);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glUseProgram(blit_prog);
}

static const char *pause_help_text(void) {
    if (g_pause.info) return "Y / B: Close";
    switch (g_pause.page) {
    case ALBW_PAGE_ITEMS:
        return g_pause.pouch ? "A: Set to Y    X: Set to X    Y: Info    L / R: Page    B: Close"
                             : "A: Set to Y    Y: Info    L / R: Page    B: Close";
    case ALBW_PAGE_GEAR: return "Y: Info    L / R: Page    B: Close";
    case ALBW_PAGE_MAP: return "A: Select    L / R: Page    B: Close";
    default: return "A: Select    B: Close";   /* Warp: no page turn */
    }
}

/* One line in the strip below the menu. */
static void pause_help(const Layout *l) {
    const LayoutRect *top = &l->r[SCREEN_TOP], *menu = &l->r[SCREEN_BOTTOM];
    const char *text = pause_help_text();
    float strip_y = menu->y + menu->h, strip_h = top->y + top->h - strip_y;
    float px = uid_clampf(strip_h * 0.62f, 11.0f, 64.0f);
    float width = ui_text_width(text, px), room = top->w * 0.96f;
    if (width > room) {
        px *= room / width;
        width = room;
    }
    float x = top->x + (top->w - width) / 2;
    float baseline = strip_y + strip_h / 2 + ui_font_cap_height_em() * px / 2;
    UiCol fill = {1.0f, 0.93f, 0.78f, 1.0f}, outline = {0.08f, 0.05f, 0.03f, 1.0f};
    if (!ui_begin(l->ww, l->wh)) return;
    ui_text_outlined(x, baseline, px, fill, outline, text);
    ui_end();
}

static __attribute__((noinline)) void pause_view_draw(GLuint fbo, const Layout *l) {
    if (!g_pause.page || !l->visible[SCREEN_BOTTOM]) return;
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    if (g_pause.info) info_popup(l);
    menu_gl_init();
    pause_help(l);
}
