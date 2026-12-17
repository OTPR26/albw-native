/* OpenGL 3.3 Core / GLES 3.2 UI renderer: 6-mode SDF/MTSDF uber-shader,
 * Obsidian + Triforce widget kit, Sol live preview, OSD toast queue, FPS pill, and prewarm card.
 * Included directly by platform.c after ui_layout.c and before menu.c.
 */

#ifndef UI_DRAW_NOINLINE
#if defined(__GNUC__) || defined(__clang__)
#define UI_DRAW_NOINLINE __attribute__((noinline))
#else
#define UI_DRAW_NOINLINE
#endif
#endif

typedef struct { float r, g, b, a; } UiCol;

static const UiCol UI_COL_BACKDROP     = { 0.031f, 0.043f, 0.067f, 0.72f };
static const UiCol UI_COL_PANEL        = { 0.067f, 0.086f, 0.122f, 0.96f };
static const UiCol UI_COL_SURFACE      = { 0.090f, 0.118f, 0.169f, 0.98f };
static const UiCol UI_COL_SURFACE_ALT  = { 0.122f, 0.157f, 0.224f, 0.98f };
static const UiCol UI_COL_BEZEL        = { 0.043f, 0.059f, 0.086f, 1.00f };
static const UiCol UI_COL_BORDER       = { 0.220f, 0.278f, 0.380f, 0.80f };
static const UiCol UI_COL_BORDER_HI    = { 0.350f, 0.435f, 0.580f, 0.95f };
static const UiCol UI_COL_INK          = { 0.949f, 0.937f, 0.902f, 1.00f };
static const UiCol UI_COL_INK_MUTED    = { 0.604f, 0.651f, 0.729f, 1.00f };
static const UiCol UI_COL_INK_DIM      = { 0.420f, 0.470f, 0.560f, 1.00f };
static const UiCol UI_COL_GOLD         = { 0.898f, 0.722f, 0.294f, 1.00f };
static const UiCol UI_COL_GOLD_SOFT    = { 0.898f, 0.722f, 0.294f, 0.16f };
static const UiCol UI_COL_EMERALD      = { 0.290f, 0.788f, 0.518f, 1.00f };
static const UiCol UI_COL_EMERALD_SOFT = { 0.290f, 0.788f, 0.518f, 0.18f };
static const UiCol UI_COL_VIOLET       = { 0.557f, 0.420f, 0.851f, 1.00f };
static const UiCol UI_COL_VIOLET_SOFT  = { 0.557f, 0.420f, 0.851f, 0.20f };
static const UiCol UI_COL_CRIMSON      = { 0.878f, 0.353f, 0.353f, 1.00f };
static const UiCol UI_COL_CRIMSON_SOFT = { 0.878f, 0.353f, 0.353f, 0.20f };

typedef struct {
    float x, y;
    float u, v;
    float r, g, b, a;
    float hx, hy, rad, mode;
} UiVtx;

#define UI_MAX_VTX (6 * 3072)
#define UI_SCISSOR_STACK_MAX 8

static UiVtx  g_ui_vtx[UI_MAX_VTX];
static int    g_ui_nv;
static GLuint g_ui_prog, g_ui_vao, g_ui_vbo, g_ui_font_tex;
static GLint  g_ui_res_loc = -1, g_ui_font_loc = -1, g_ui_unit_loc = -1;
static int    g_ui_gl_ready, g_ui_in_pass;
static GLint  g_ui_saved_eq_rgb = 0x8006, g_ui_saved_eq_a = 0x8006;
static int    g_ui_fb_w = 1280, g_ui_fb_h = 720;
static int    g_ui_touch_seen;
static UiRect g_ui_scissor[UI_SCISSOR_STACK_MAX];
static int    g_ui_scissor_sp;

static inline float uid_minf(float a, float b) { return a < b ? a : b; }
static inline float uid_maxf(float a, float b) { return a > b ? a : b; }
static inline float uid_clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
static inline int   uid_roundi(float v) { return (int)(v >= 0.0f ? v + 0.5f : v - 0.5f); }
static inline UiCol ui_col_alpha(UiCol c, float a_mul) { c.a *= a_mul; return c; }

static const char *UI_VS =
    "#version 330 core\n"
    "layout(location=0) in vec2 a_pos;\n"
    "layout(location=1) in vec2 a_uv;\n"
    "layout(location=2) in vec4 a_col;\n"
    "layout(location=3) in vec4 a_prm;\n"
    "uniform vec2 u_res;\n"
    "out vec2 v_uv;\n"
    "out vec4 v_col;\n"
    "out vec4 v_prm;\n"
    "void main(){\n"
    "  v_uv = a_uv; v_col = a_col; v_prm = a_prm;\n"
    "  gl_Position = vec4(a_pos.x / u_res.x * 2.0 - 1.0, 1.0 - a_pos.y / u_res.y * 2.0, 0.0, 1.0);\n"
    "}\n";

static const char *UI_FS =
    "#version 330 core\n"
    "in vec2 v_uv;\n"
    "in vec4 v_col;\n"
    "in vec4 v_prm;\n"
    "out vec4 o;\n"
    "uniform sampler2D u_font;\n"
    "uniform vec2 u_unit_range;\n"
    "float median3(vec3 v){ return max(min(v.r, v.g), min(max(v.r, v.g), v.b)); }\n"
    "void main(){\n"
    "  vec2 uv_fw = max(fwidth(v_uv), vec2(1e-5));\n"
    "  float m = v_prm.w;\n"
    "  if (m < 0.5) {\n"
    "    o = v_col;\n"
    "  } else if (m < 1.5) {\n"
    "    vec2 q = abs(v_uv) - (v_prm.xy - vec2(v_prm.z));\n"
    "    float d = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - v_prm.z;\n"
    "    float cov = clamp(0.5 - d, 0.0, 1.0);\n"
    "    o = vec4(v_col.rgb, v_col.a * cov);\n"
    "  } else if (m < 2.5) {\n"
    "    float pk = floor(v_prm.z / 1024.0);\n"
    "    float bw = max(pk * 0.1, 0.5);\n"
    "    float r = v_prm.z - pk * 1024.0;\n"
    "    vec2 q = abs(v_uv) - (v_prm.xy - vec2(r));\n"
    "    float d = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r;\n"
    "    float sd = abs(d + bw * 0.5) - bw * 0.5;\n"
    "    float cov = clamp(0.5 - sd, 0.0, 1.0);\n"
    "    o = vec4(v_col.rgb, v_col.a * cov);\n"
    "  } else if (m < 4.5) {\n"
    "    vec4 s = texture(u_font, v_uv);\n"
    "    float sd = median3(s.rgb);\n"
    "    vec2 unitRange = u_unit_range;\n"
    "    float pxRange = max(0.5 * dot(unitRange, 1.0 / uv_fw), 1.0);\n"
    "    float bias = clamp(0.05 - pxRange * 0.008, 0.0, 0.035);\n"
    "    float cf = clamp((sd - 0.5 + bias) * pxRange + 0.5, 0.0, 1.0);\n"
    "    if (m < 3.5) {\n"
    "      o = vec4(v_col.rgb, v_col.a * cf);\n"
    "    } else {\n"
    "      float has_stroke = step(0.001, v_prm.x + v_prm.y + v_prm.z);\n"
    "      float soft_h = smoothstep(0.08, 0.44, s.a) * 0.88;\n"
    "      float sharp_h = clamp((s.a - 0.18) * min(pxRange, 5.0) + 0.5, 0.0, 1.0);\n"
    "      float ch = mix(soft_h, sharp_h, has_stroke);\n"
    "      vec3 hcol = mix(vec3(0.03, 0.04, 0.06), v_prm.xyz, has_stroke);\n"
    "      float out_c = max(cf, ch);\n"
    "      vec3 out_rgb = mix(hcol, v_col.rgb, cf / max(out_c, 1e-4));\n"
    "      o = vec4(out_rgb, v_col.a * out_c);\n"
    "    }\n"
    "  } else {\n"
    "    float dist = length(v_uv);\n"
    "    float outer_cov = clamp(0.5 - (dist - v_prm.x), 0.0, 1.0);\n"
    "    float inner_cov = v_prm.y > 0.0 ? clamp(0.5 - (v_prm.y - dist), 0.0, 1.0) : 1.0;\n"
    "    o = vec4(v_col.rgb, v_col.a * outer_cov * inner_cov);\n"
    "  }\n"
    "}\n";

static UI_DRAW_NOINLINE int ui_gl_init(void) {
    if (g_ui_gl_ready) return 1;

    uint8_t *rgba = (uint8_t *)malloc((size_t)MENU_FONT_RAW_BYTES);
    if (!rgba || !ui_font_decompress_rgba(rgba, MENU_FONT_RAW_BYTES)) {
        free(rgba);
        return 0;
    }

    g_ui_prog = gl_program(UI_VS, UI_FS);
    if (!g_ui_prog) {
        free(rgba);
        return 0;
    }
    g_ui_res_loc = glGetUniformLocation(g_ui_prog, "u_res");
    g_ui_font_loc = glGetUniformLocation(g_ui_prog, "u_font");
    g_ui_unit_loc = glGetUniformLocation(g_ui_prog, "u_unit_range");

    glGenVertexArrays(1, &g_ui_vao);
    glBindVertexArray(g_ui_vao);
    glGenBuffers(1, &g_ui_vbo);
    glBindBuffer(GL_ARRAY_BUFFER, g_ui_vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof g_ui_vtx, NULL, GL_STREAM_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(UiVtx), (void *)0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(UiVtx), (void *)(2 * sizeof(float)));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, sizeof(UiVtx), (void *)(4 * sizeof(float)));
    glEnableVertexAttribArray(3);
    glVertexAttribPointer(3, 4, GL_FLOAT, GL_FALSE, sizeof(UiVtx), (void *)(8 * sizeof(float)));

    glActiveTexture(GL_TEXTURE0);
    glGenTextures(1, &g_ui_font_tex);
    glBindTexture(GL_TEXTURE_2D, g_ui_font_tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, MENU_FONT_ATLAS_W, MENU_FONT_ATLAS_H,
                 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    free(rgba);
    glBindVertexArray(blit_vao);
    g_ui_gl_ready = 1;
    return 1;
}

static UI_DRAW_NOINLINE void ui_gl_reset(void) {
    if (g_ui_font_tex) { glDeleteTextures(1, &g_ui_font_tex); g_ui_font_tex = 0; }
    if (g_ui_vbo) { glDeleteBuffers(1, &g_ui_vbo); g_ui_vbo = 0; }
    g_ui_vao = 0; /* VAO owned by context destroyed in plat_shutdown */
    if (g_ui_prog) { gl_delete_program(g_ui_prog); g_ui_prog = 0; }
    g_ui_res_loc = g_ui_font_loc = g_ui_unit_loc = -1;
    g_ui_gl_ready = 0;
    g_ui_in_pass = 0;
    g_ui_nv = 0;
    g_ui_scissor_sp = 0;
    g_zoom_preview_active = 0;
    plat_qol_gl_reset();   /* the save-state preview's textures (qol_plat.c) */
}

static UI_DRAW_NOINLINE void ui_flush(void) {
    if (g_ui_nv <= 0 || !g_ui_gl_ready || !g_ui_prog) { g_ui_nv = 0; return; }
    glUseProgram(g_ui_prog);
    glUniform2f(g_ui_res_loc, (float)g_ui_fb_w, (float)g_ui_fb_h);
    glUniform1i(g_ui_font_loc, 0);
    if (g_ui_unit_loc >= 0) {
        glUniform2f(g_ui_unit_loc,
                    (float)MENU_FONT_PX_RANGE / (float)MENU_FONT_ATLAS_W,
                    (float)MENU_FONT_PX_RANGE / (float)MENU_FONT_ATLAS_H);
    }
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, g_ui_font_tex);
    glBindVertexArray(g_ui_vao);
    glBindBuffer(GL_ARRAY_BUFFER, g_ui_vbo);
    glBufferSubData(GL_ARRAY_BUFFER, 0, (GLsizeiptr)((size_t)g_ui_nv * sizeof(UiVtx)), g_ui_vtx);
    glDrawArrays(GL_TRIANGLES, 0, g_ui_nv);
    g_ui_nv = 0;
}

static void ui_push_quad(float x0, float y0, float x1, float y1,
                         float u0, float v0, float u1, float v1,
                         UiCol c, float hx, float hy, float rad, float mode) {
    if (c.a <= 0.002f) return;
    if (g_ui_nv + 6 > UI_MAX_VTX) ui_flush();
    UiVtx a = { x0, y0, u0, v0, c.r, c.g, c.b, c.a, hx, hy, rad, mode };
    UiVtx b = { x1, y0, u1, v0, c.r, c.g, c.b, c.a, hx, hy, rad, mode };
    UiVtx d = { x1, y1, u1, v1, c.r, c.g, c.b, c.a, hx, hy, rad, mode };
    UiVtx e = { x0, y1, u0, v1, c.r, c.g, c.b, c.a, hx, hy, rad, mode };
    UiVtx *v = &g_ui_vtx[g_ui_nv];
    v[0] = a; v[1] = b; v[2] = d;
    v[3] = a; v[4] = d; v[5] = e;
    g_ui_nv += 6;
}

static UI_DRAW_NOINLINE int ui_begin(int fb_w, int fb_h) {
    if (!ui_gl_init()) return 0;
    g_ui_in_pass = 1;
    g_ui_fb_w = fb_w > 0 ? fb_w : 1;
    g_ui_fb_h = fb_h > 0 ? fb_h : 1;
    g_ui_nv = 0;
    g_ui_scissor_sp = 0;
    g_ui_saved_eq_rgb = 0x8006;
    g_ui_saved_eq_a = 0x8006;
    glGetIntegerv(0x8009 /* GL_BLEND_EQUATION_RGB */, &g_ui_saved_eq_rgb);
    glGetIntegerv(0x883D /* GL_BLEND_EQUATION_ALPHA */, &g_ui_saved_eq_a);
    if (p_glBlendEquationSeparate)
        p_glBlendEquationSeparate(0x8006 /* GL_FUNC_ADD */, 0x8006);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_SCISSOR_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    return 1;
}

static UI_DRAW_NOINLINE void ui_end(void) {
    if (!g_ui_in_pass) return;
    ui_flush();
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);
    if (p_glBlendEquationSeparate)
        p_glBlendEquationSeparate((GLenum)g_ui_saved_eq_rgb, (GLenum)g_ui_saved_eq_a);
    glBindVertexArray(blit_vao);
    glUseProgram(blit_prog);
    g_ui_in_pass = 0;
}

static UI_DRAW_NOINLINE void ui_apply_top_scissor(void) {
    if (g_ui_scissor_sp <= 0) {
        glDisable(GL_SCISSOR_TEST);
        return;
    }
    UiRect r = g_ui_scissor[g_ui_scissor_sp - 1];
    int x = uid_roundi(r.x);
    int w = uid_roundi(r.x + r.w) - x;
    int top_y = uid_roundi(r.y);
    int bot_y = uid_roundi(r.y + r.h);
    int h = bot_y - top_y;
    int gl_y = g_ui_fb_h - bot_y;
    if (w < 0) w = 0;
    if (h < 0) h = 0;
    glEnable(GL_SCISSOR_TEST);
    glScissor(x, gl_y, w, h);
}

static UI_DRAW_NOINLINE void ui_push_scissor(UiRect r) {
    ui_flush();
    if (g_ui_scissor_sp < UI_SCISSOR_STACK_MAX) {
        if (g_ui_scissor_sp > 0) {
            UiRect p = g_ui_scissor[g_ui_scissor_sp - 1];
            float x0 = uid_maxf(r.x, p.x);
            float y0 = uid_maxf(r.y, p.y);
            float x1 = uid_minf(r.x + r.w, p.x + p.w);
            float y1 = uid_minf(r.y + r.h, p.y + p.h);
            r = (UiRect){ x0, y0, uid_maxf(0.0f, x1 - x0), uid_maxf(0.0f, y1 - y0) };
        }
        g_ui_scissor[g_ui_scissor_sp++] = r;
    }
    ui_apply_top_scissor();
}

static UI_DRAW_NOINLINE void ui_pop_scissor(void) {
    ui_flush();
    if (g_ui_scissor_sp > 0) g_ui_scissor_sp--;
    ui_apply_top_scissor();
}

static void ui_rect(UiRect r, UiCol c) {
    if (r.w <= 0.0f || r.h <= 0.0f) return;
    ui_push_quad(r.x, r.y, r.x + r.w, r.y + r.h, 0.0f, 0.0f, 0.0f, 0.0f,
                 c, 0.0f, 0.0f, 0.0f, 0.0f);
}

static UI_DRAW_NOINLINE void ui_round_rect(UiRect r, float rad, UiCol c) {
    if (r.w <= 0.0f || r.h <= 0.0f) return;
    float hx = r.w * 0.5f, hy = r.h * 0.5f;
    rad = uid_clampf(rad, 0.0f, uid_minf(hx, hy));
    float cx = r.x + hx, cy = r.y + hy;
    float pad = 1.0f;
    ui_push_quad(cx - hx - pad, cy - hy - pad, cx + hx + pad, cy + hy + pad,
                 -hx - pad, -hy - pad, hx + pad, hy + pad,
                 c, hx, hy, rad, 1.0f);
}

static UI_DRAW_NOINLINE void ui_round_rect_outline(UiRect r, float rad, float bw, UiCol c) {
    if (r.w <= 0.0f || r.h <= 0.0f) return;
    float hx = r.w * 0.5f, hy = r.h * 0.5f;
    rad = uid_clampf(rad, 0.0f, uid_minf(hx, hy));
    if (rad > 999.0f) rad = 999.0f;
    bw = uid_clampf(bw, 0.5f, 16.0f);
    float pk = (float)uid_roundi(bw * 10.0f) * 1024.0f + rad;
    float cx = r.x + hx, cy = r.y + hy;
    float pad = 1.0f;
    ui_push_quad(cx - hx - pad, cy - hy - pad, cx + hx + pad, cy + hy + pad,
                 -hx - pad, -hy - pad, hx + pad, hy + pad,
                 c, hx, hy, pk, 2.0f);
}

static void ui_circle(float cx, float cy, float radius, UiCol c) {
    if (radius <= 0.0f) return;
    float pad = 1.0f;
    ui_push_quad(cx - radius - pad, cy - radius - pad, cx + radius + pad, cy + radius + pad,
                 -radius - pad, -radius - pad, radius + pad, radius + pad,
                 c, radius, 0.0f, 0.0f, 5.0f);
}

#if defined(__GNUC__) || defined(__clang__)
#define UI_DRAW_UNUSED __attribute__((unused))
#else
#define UI_DRAW_UNUSED
#endif

static UI_DRAW_UNUSED void ui_circle_ring(float cx, float cy, float radius, float stroke_w, UiCol c) {
    if (radius <= 0.0f) return;
    float inner = uid_maxf(0.5f, radius - stroke_w);
    float pad = 1.0f;
    ui_push_quad(cx - radius - pad, cy - radius - pad, cx + radius + pad, cy + radius + pad,
                 -radius - pad, -radius - pad, radius + pad, radius + pad,
                 c, radius, inner, 0.0f, 5.0f);
}

static UI_DRAW_NOINLINE void ui_text_mode_n(float x, float baseline_y, float px, UiCol c,
                                            const char *s, int max_bytes, float mode,
                                            float hr, float hg, float hb) {
    if (!s || max_bytes == 0 || px <= 0.0f) return;
    const char *end = max_bytes > 0 ? s + max_bytes : NULL;
    const char *p = s;
    float pen_x = x;
    uint32_t prev = 0u;
    while ((!end || p < end) && *p) {
        uint32_t cp = ui_utf8_next_n(&p, end);
        if (cp == '\n' || cp == '\r') break;
        pen_x += ui_font_kern(prev, cp) * px;
        const UiGlyph *g = ui_font_glyph(cp);
        if (g->ar > g->al && g->ab > g->at) {
            ui_push_quad(pen_x + g->pl * px, baseline_y + g->pt * px,
                         pen_x + g->pr * px, baseline_y + g->pb * px,
                         g->al, g->at, g->ar, g->ab,
                         c, hr, hg, hb, mode);
        }
        pen_x += g->adv * px;
        prev = cp;
    }
}

static void ui_text_n(float x, float baseline_y, float px, UiCol c, const char *s, int max_bytes) {
    ui_text_mode_n(x, baseline_y, px, c, s, max_bytes, 3.0f, 0.0f, 0.0f, 0.0f);
}

static void ui_text(float x, float baseline_y, float px, UiCol c, const char *s) {
    ui_text_mode_n(x, baseline_y, px, c, s, -1, 3.0f, 0.0f, 0.0f, 0.0f);
}

static UI_DRAW_UNUSED void ui_text_halo(float x, float baseline_y, float px, UiCol c, const char *s) {
    ui_text_mode_n(x, baseline_y, px, c, s, -1, 4.0f, 0.0f, 0.0f, 0.0f);
}

static UI_DRAW_UNUSED void ui_text_outlined(float x, float baseline_y, float px,
                                            UiCol c, UiCol stroke, const char *s) {
    ui_text_mode_n(x, baseline_y, px, c, s, -1, 4.0f, stroke.r, stroke.g, stroke.b);
}

static float ui_baseline_center_y(UiRect r, float px) {
    return r.y + r.h * 0.5f + ui_font_cap_height_em() * 0.5f * px;
}

static UI_DRAW_NOINLINE void ui_text_centered_y(UiRect r, int align_x, float pad_x,
                                                float px, UiCol c, const char *s) {
    if (!s || !*s) return;
    float w = ui_text_width(s, px);
    float x = r.x + pad_x;
    if (align_x == 0) x = r.x + (r.w - w) * 0.5f;
    else if (align_x > 0) x = r.x + r.w - pad_x - w;
    ui_text(x, ui_baseline_center_y(r, px), px, c, s);
}

static UI_DRAW_NOINLINE void ui_text_clipped_left(UiRect r, float pad_x, float px, UiCol c, const char *s) {
    if (!s || !*s || r.w <= pad_x * 2.0f) return;
    float avail = r.w - pad_x * 2.0f;
    if (ui_text_width(s, px) <= avail) {
        ui_text(r.x + pad_x, ui_baseline_center_y(r, px), px, c, s);
        return;
    }
    const char *ell = "...";
    float ew = ui_text_width(ell, px);
    float target = uid_maxf(0.0f, avail - ew);
    const char *p = s;
    const char *fit_end = s;
    float x = 0.0f;
    uint32_t prev = 0u;
    while (*p) {
        const char *next = p;
        uint32_t cp = ui_utf8_next(&next);
        float adv = ui_font_kern(prev, cp) * px + ui_font_glyph(cp)->adv * px;
        if (x + adv > target) break;
        x += adv;
        fit_end = next;
        prev = cp;
        p = next;
    }
    int n = (int)(fit_end - s);
    float by = ui_baseline_center_y(r, px);
    if (n > 0) ui_text_n(r.x + pad_x, by, px, c, s, n);
    ui_text(r.x + pad_x + x, by, px, c, ell);
}

static UI_DRAW_NOINLINE void ui_draw_wrapped_text(UiRect box, float px, UiCol c,
                                                  const char *s, float line_gap) {
    if (!s || !*s || box.w <= 8.0f || box.h <= px) return;
    UiWrapLines wl;
    ui_text_wrap(s, px, box.w, &wl);
    float step = px * ui_font_line_height_em() + line_gap;
    float y = box.y + ui_font_cap_height_em() * px + 2.0f;
    for (int i = 0; i < wl.line_count; i++) {
        if (y > box.y + box.h) break;
        ui_text_n(box.x, y, px, c, s + wl.start[i], wl.len[i]);
        y += step;
    }
}

static UI_DRAW_NOINLINE void ui_get_window_metrics(SDL_Window *w, int fb_w, int fb_h, UiMetrics *out) {
    float pd = w ? SDL_GetWindowPixelDensity(w) : 1.0f;
    float ds = 1.0f;
    int sl = 0, st = 0, sr = 0, sb = 0;
#if defined(SDL_MAJOR_VERSION) && SDL_VERSION_ATLEAST(3, 2, 0)
    if (w) {
        ds = SDL_GetWindowDisplayScale(w);
        SDL_Rect safe;
        if (SDL_GetWindowSafeArea(w, &safe)) {
            int ww = 0, wh = 0;
            SDL_GetWindowSize(w, &ww, &wh);
            if (ww > 0 && wh > 0) {
                sl = uid_roundi((float)safe.x * pd);
                st = uid_roundi((float)safe.y * pd);
                sr = uid_roundi((float)(ww - (safe.x + safe.w)) * pd);
                sb = uid_roundi((float)(wh - (safe.y + safe.h)) * pd);
            }
        }
    }
#endif
    int has_touch = g_ui_touch_seen;
#ifdef ALBW_ANDROID
    has_touch = 1;
#endif
    ui_compute_metrics(out, fb_w, fb_h, pd, ds,
                       g_layout_cfg.ui_scale ? g_layout_cfg.ui_scale : 100,
                       has_touch, g_gamescope, sl, st, sr, sb);
}

/* ------------------------------------------------------------------ Sol double-framed Live Preview */
static UI_DRAW_NOINLINE void ui_blit_preview_target(int screen_idx, UiRect frame, int ww, int wh,
                                                    float dp, int zoom_pct) {
    if (frame.w <= 8.0f || frame.h <= 8.0f) return;
    float bezel = 4.0f * dp;
    UiRect inner = { frame.x + bezel, frame.y + bezel, frame.w - bezel * 2.0f, frame.h - bezel * 2.0f };
    if (inner.w <= 2.0f || inner.h <= 2.0f) return;

    ui_round_rect(frame, 8.0f * dp, UI_COL_BEZEL);
    ui_round_rect_outline(frame, 8.0f * dp, 1.5f * dp, UI_COL_BORDER_HI);
    ui_flush();

    Target *t = &screens[screen_idx];
    if (t->color && ww > 0 && wh > 0) {
        glDisable(GL_BLEND);
        glUseProgram(blit_prog);
        pic_uniform(blit_pic_loc);
        glBindVertexArray(blit_vao);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, t->color);
        target_filter(t, g_layout_cfg.linear_filter ? GL_LINEAR : GL_NEAREST);
        float rect[4] = {
            inner.x / (float)ww * 2.0f - 1.0f,
            1.0f - (inner.y + inner.h) / (float)wh * 2.0f,
            inner.w / (float)ww * 2.0f,
            inner.h / (float)wh * 2.0f
        };
        glUniform4fv(blit_rect_loc, 1, rect);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

        /* Restore UI batch GL state cleanly */
        glEnable(GL_BLEND);
        glUseProgram(g_ui_prog);
        glBindVertexArray(g_ui_vao);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, g_ui_font_tex);
    } else {
        ui_rect(inner, UI_COL_SURFACE);
        ui_text_centered_y(inner, 0, 4.0f * dp, 12.0f * dp, UI_COL_INK_DIM, "No frame");
    }

    ui_round_rect_outline(inner, 3.0f * dp, 1.0f * dp, UI_COL_BORDER);
    if (screen_idx == SCREEN_TOP && zoom_pct > 100) {
        /* Draw subtle scaled crop/FOV inset guide showing native 100% frame inside zoom-out */
        float inv = 100.0f / (float)zoom_pct;
        float gw = inner.w * inv, gh = inner.h * inv;
        UiRect guide = {
            inner.x + (inner.w - gw) * 0.5f,
            inner.y + (inner.h - gh) * 0.5f,
            gw, gh
        };
        ui_round_rect_outline(guide, 2.0f * dp, 1.0f * dp, ui_col_alpha(UI_COL_GOLD, 0.72f));
    }
}

static UI_DRAW_NOINLINE void ui_draw_live_preview(const UiWorkspaceLayout *wl, int zoom_pct,
                                                  const char *note_text, int is_paused_msg) {
    if (wl->preview_card.w <= 0.0f || wl->preview_card.h <= 0.0f) return;
    float dp = wl->m.scale;
    ui_round_rect(wl->preview_card, 10.0f * dp, UI_COL_SURFACE);
    ui_round_rect_outline(wl->preview_card, 10.0f * dp, 1.0f * dp, UI_COL_BORDER);

    float ip = 10.0f * dp;
    UiRect badge = { wl->preview_card.x + ip, wl->preview_card.y + ip, 104.0f * dp, 18.0f * dp };
    ui_round_rect(badge, 5.0f * dp, UI_COL_EMERALD_SOFT);
    ui_circle(badge.x + 10.0f * dp, badge.y + badge.h * 0.5f, 3.5f * dp, UI_COL_EMERALD);
    ui_text(badge.x + 18.0f * dp, ui_baseline_center_y(badge, 10.5f * dp), 10.5f * dp,
            UI_COL_EMERALD, "LIVE PREVIEW");

    if (g_separate) {
        UiRect dual = { wl->preview_card.x + wl->preview_card.w - ip - 90.0f * dp, badge.y, 90.0f * dp, badge.h };
        ui_text_centered_y(dual, 1, 0.0f, 10.5f * dp, UI_COL_INK_DIM, "Dual Windows");
    } else if (is_paused_msg) {
        UiRect ptag = { wl->preview_card.x + wl->preview_card.w - ip - 70.0f * dp, badge.y, 70.0f * dp, badge.h };
        ui_text_centered_y(ptag, 1, 0.0f, 10.5f * dp, UI_COL_INK_DIM, "Paused");
    }

    if (wl->top_shown)
        ui_blit_preview_target(SCREEN_TOP, wl->preview_top_frame, wl->m.fb_w, wl->m.fb_h, dp, zoom_pct);
    if (wl->bot_shown)
        ui_blit_preview_target(SCREEN_BOTTOM, wl->preview_bot_frame, wl->m.fb_w, wl->m.fb_h, dp, zoom_pct);

    if (note_text && *note_text && wl->preview_note.w > 20.0f) {
        ui_text_clipped_left(wl->preview_note, 0.0f, 11.5f * dp, UI_COL_INK_MUTED, note_text);
    }
}

/* ------------------------------------------------------------------ Unified OSD Toast Queue & FPS Pill */
#define UI_OSD_MAX 4
typedef struct {
    char label[48];
    char value[64];
    uint64_t expire_ns;
    int kind; /* 0=info(gold), 1=ok(emerald), 2=warn(crimson) */
} UiOsdToast;

static UiOsdToast g_osd_toasts[UI_OSD_MAX];
static int g_osd_count;
static PaceRate g_osd_rate;   /* the FPS pill: game frames and pictures presented a second (pacing.h) */

static UI_DRAW_NOINLINE void ui_osd_toast(const char *label, const char *value, int kind, int duration_ms) {
    if (!label) label = "";
    if (!value) value = "";
    uint64_t exp = plat_ticks_ns() + (uint64_t)(duration_ms > 0 ? duration_ms : 1800) * 1000000ull;

    /* Update existing matching label in place to avoid clutter on repeated key presses */
    for (int i = 0; i < g_osd_count; i++) {
        if (!strcmp(g_osd_toasts[i].label, label)) {
            snprintf(g_osd_toasts[i].value, sizeof g_osd_toasts[i].value, "%s", value);
            g_osd_toasts[i].expire_ns = exp;
            g_osd_toasts[i].kind = kind;
            return;
        }
    }
    if (g_osd_count < UI_OSD_MAX) {
        UiOsdToast *t = &g_osd_toasts[g_osd_count++];
        snprintf(t->label, sizeof t->label, "%s", label);
        snprintf(t->value, sizeof t->value, "%s", value);
        t->expire_ns = exp;
        t->kind = kind;
    } else {
        memmove(&g_osd_toasts[0], &g_osd_toasts[1], (UI_OSD_MAX - 1) * sizeof(UiOsdToast));
        UiOsdToast *t = &g_osd_toasts[UI_OSD_MAX - 1];
        snprintf(t->label, sizeof t->label, "%s", label);
        snprintf(t->value, sizeof t->value, "%s", value);
        t->expire_ns = exp;
        t->kind = kind;
    }
}

static int ui_strcasestr(const char *hay, const char *needle) {
    if (!hay || !needle || !*needle) return 0;
    size_t nl = strlen(needle);
    for (const char *p = hay; *p; p++) {
        size_t i = 0;
        while (i < nl && p[i]) {
            unsigned char ca = (unsigned char)p[i], cb = (unsigned char)needle[i];
            if (ca >= 'A' && ca <= 'Z') ca += 'a' - 'A';
            if (cb >= 'A' && cb <= 'Z') cb += 'a' - 'A';
            if (ca != cb) break;
            i++;
        }
        if (i == nl) return 1;
    }
    return 0;
}

static UI_DRAW_NOINLINE void ui_osd_draw(const Layout *l) {
    if (!l || l->ww <= 0 || l->wh <= 0) return;

    /* Check rolling 500ms frame rate sample cleanly across every main-window present */
    int is_primary = !g_separate || l->visible[SCREEN_TOP] ||
                     !layout_separate_visible(&g_layout_cfg, SCREEN_TOP);
    if (!is_primary) return;

    /* every picture presented counts once (frame_rate 120: the in-between one and the canonical one); game frames only
       in the first composite of a tick (g_comp_repeat: the second one), so the pill reads "60.0 FPS | 120 Hz" */
    uint64_t now = plat_ticks_ns();
    pace_rate_note(&g_osd_rate, now, g_comp_repeat);
    /* once per tick: frame_rate 120's second composite (g_comp_repeat) draws what the first one read and kept */
    if (!g_comp_repeat) {

        /* Check save-state notification from savestate.c */
        static uint32_t last_ss_seq;
        static char last_ss_note[240];
        if (albw_ss_note) {
            uint32_t seq = albw_ss_note_seq();
            const char *note = albw_ss_note();
            if (note && ((seq != 0 && seq != last_ss_seq) || (seq == 0 && strcmp(note, last_ss_note) != 0))) {
                last_ss_seq = seq;
                snprintf(last_ss_note, sizeof last_ss_note, "%s", note);
                if (note[0]) {
                    int is_err = ui_strcasestr(note, "cannot") || ui_strcasestr(note, "fail") ||
                                 ui_strcasestr(note, "error") || ui_strcasestr(note, "unavailable") ||
                                 ui_strcasestr(note, "no ");
                    ui_osd_toast("Save State", note, is_err ? 2 : 1, 2200);
                }
            }
        }

        /* Prune expired toasts */
        int live = 0;
        for (int i = 0; i < g_osd_count; i++) {
            if (now < g_osd_toasts[i].expire_ns) {
                if (live != i) g_osd_toasts[live] = g_osd_toasts[i];
                live++;
            }
        }
        g_osd_count = live;
    }

    int show_fps = (g_layout_cfg.fps_mode == LAYOUT_FPS_OVERLAY);
    int show_zoom = (g_zoom_preview_active != 0);
    if (!show_fps && !show_zoom && g_osd_count == 0) return;

    SDL_Window *cur_win = g_separate && !l->visible[SCREEN_TOP] ? win_bottom : win;
    UiMetrics m;
    ui_get_window_metrics(cur_win, l->ww, l->wh, &m);
    float dp = m.scale;
    float px = uid_maxf(13.0f * dp, 13.0f);

    if (!ui_begin(l->ww, l->wh)) return;

    /* Corner FPS pill (top-right, tabular digits, color-coded) */
    if (show_fps) {
        char fbuf[40];
        float fps = g_osd_rate.tick_hz;
        pace_rate_label(fbuf, sizeof fbuf, &g_osd_rate, g_sub.active);   /* frame_rate 120: "| 120 Hz" (60 while lost) */
        UiCol fcol = fps >= 57.0f ? UI_COL_EMERALD : (fps >= 45.0f ? UI_COL_GOLD : UI_COL_CRIMSON);
        float tw = ui_text_width(fbuf, px);
        float pw = tw + 22.0f * dp;
        float ph = 26.0f * dp;
        UiRect pr = { (float)l->ww - m.safe_r - 14.0f * dp - pw, m.safe_t + 12.0f * dp, pw, ph };
        ui_round_rect(pr, ph * 0.5f, ui_col_alpha(UI_COL_PANEL, 0.88f));
        ui_round_rect_outline(pr, ph * 0.5f, 1.0f * dp, ui_col_alpha(fcol, 0.55f));
        ui_text_centered_y(pr, 0, 10.0f * dp, px, fcol, fbuf);
    }

    /* Interactive Zoom "Preview in game" live HUD pill */
    if (show_zoom) {
        char zbuf[128];
        InputMenuLabels L;   /* the button that really cancels on the active controller (plat_event) */
        input_menu_labels(input_active_pad(NULL, 0), &L);
        snprintf(zbuf, sizeof zbuf, "Zoom Preview: %d %%   |   Left/Right Adjust   |   Esc / %s Return to Menu",
                 g_layout_cfg.zoom, L.cancel);
        float tw = ui_text_width(zbuf, px);
        float pw = uid_minf(tw + 28.0f * dp, (float)l->ww - m.safe_l - m.safe_r - 24.0f * dp);
        float ph = 32.0f * dp;
        UiRect zr = { ((float)l->ww - pw) * 0.5f, (float)l->wh - m.safe_b - 18.0f * dp - ph, pw, ph };
        ui_round_rect(zr, ph * 0.5f, ui_col_alpha(UI_COL_PANEL, 0.92f));
        ui_round_rect_outline(zr, ph * 0.5f, 1.2f * dp, UI_COL_GOLD);
        ui_text_clipped_left(zr, 12.0f * dp, px, UI_COL_INK, zbuf);
    }

    /* Unified OSD toasts: stacked cleanly at top-center */
    float ty = m.safe_t + 12.0f * dp;
    for (int i = 0; i < g_osd_count; i++) {
        const UiOsdToast *t = &g_osd_toasts[i];
        UiCol acol = t->kind == 1 ? UI_COL_EMERALD : (t->kind == 2 ? UI_COL_CRIMSON : UI_COL_GOLD);
        float lw = ui_text_width(t->label, px);
        float vw = t->value[0] ? ui_text_width(t->value, px) + 12.0f * dp : 0.0f;
        float pw = uid_minf(lw + vw + 34.0f * dp, (float)l->ww - m.safe_l - m.safe_r - 28.0f * dp);
        float ph = 28.0f * dp;
        UiRect tr = { ((float)l->ww - pw) * 0.5f, ty, pw, ph };
        ui_round_rect(tr, ph * 0.5f, ui_col_alpha(UI_COL_PANEL, 0.92f));
        ui_round_rect_outline(tr, ph * 0.5f, 1.0f * dp, UI_COL_BORDER_HI);
        ui_circle(tr.x + 12.0f * dp, tr.y + ph * 0.5f, 4.0f * dp, acol);
        ui_text(tr.x + 22.0f * dp, ui_baseline_center_y(tr, px), px, UI_COL_INK, t->label);
        if (t->value[0]) {
            UiRect vr = { tr.x + 22.0f * dp + lw + 8.0f * dp, tr.y, tr.w - (28.0f * dp + lw), ph };
            ui_text_clipped_left(vr, 2.0f * dp, px, acol, t->value);
        }
        ty += ph + 6.0f * dp;
    }

    ui_end();
}

/* ------------------------------------------------------------------ Startup Shader Prewarm Card */
static UI_DRAW_NOINLINE void ui_draw_prewarm_card(SDL_Window *target, int ww, int wh, int done, int total) {
    UiMetrics m;
    ui_get_window_metrics(target, ww, wh, &m);
    float dp = m.scale;

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, ww, wh);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_SCISSOR_TEST);
    glClearColor(UI_COL_BEZEL.r, UI_COL_BEZEL.g, UI_COL_BEZEL.b, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    if (!ui_begin(ww, wh)) return;
    float cw = uid_clampf(420.0f * dp, 240.0f, (float)ww - 32.0f * dp);
    float ch = 128.0f * dp;
    UiRect card = { ((float)ww - cw) * 0.5f, ((float)wh - ch) * 0.5f, cw, ch };
    ui_round_rect(card, 12.0f * dp, UI_COL_PANEL);
    ui_round_rect_outline(card, 12.0f * dp, 1.2f * dp, UI_COL_BORDER_HI);

    float pad = 18.0f * dp;
    UiRect title_r = { card.x + pad, card.y + 14.0f * dp, cw - pad * 2.0f, 24.0f * dp };
    ui_text_clipped_left(title_r, 0.0f, uid_maxf(15.0f * dp, 15.0f), UI_COL_INK, "Warming Graphics Shaders");

    int pct = total > 0 ? (done * 100) / total : 100;
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    char cbuf[48];
    snprintf(cbuf, sizeof cbuf, "%d / %d  (%d%%)", done, total, pct);
    ui_text_centered_y(title_r, 1, 0.0f, uid_maxf(13.0f * dp, 13.0f), UI_COL_GOLD, cbuf);

    UiRect track = { card.x + pad, card.y + 52.0f * dp, cw - pad * 2.0f, 16.0f * dp };
    ui_round_rect(track, track.h * 0.5f, UI_COL_SURFACE_ALT);
    float frac = total > 0 ? uid_clampf((float)done / (float)total, 0.0f, 1.0f) : 1.0f;
    if (frac > 0.0f) {
        UiRect fill = { track.x, track.y, uid_maxf(track.h, track.w * frac), track.h };
        ui_round_rect(fill, track.h * 0.5f, UI_COL_GOLD);
    }

    UiRect sub = { card.x + pad, card.y + 82.0f * dp, cw - pad * 2.0f, 26.0f * dp };
    ui_text_clipped_left(sub, 0.0f, uid_maxf(12.0f * dp, 12.0f), UI_COL_INK_MUTED,
                         "First run compiles shaders once for stutter-free play");

    ui_end();
}
