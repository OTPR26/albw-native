/* Isolated i386 HID -> controller -> render input gate -> hit -> tab.
 * Only prepared objects. No scheduler, renderer, game startup or assets. */
#include "../../platform/platform.h"
#include "../item_strip.h"
int albw_strip_active(void) { return 0; }
int albw_strip_input(PlatInput *p, uint32_t edge, int ready)
{ (void)p; (void)edge; (void)ready; return 0; }
#include <assert.h>
#include <stdio.h>
#include <string.h>

#define P(x) ((uint32_t)(uintptr_t)(x))
#define W(x,o) (*(uint32_t *)((uint8_t *)(x)+(o)))
#define F(x,o) (*(float *)((uint8_t *)(x)+(o)))
#define BUF(x,n) static _Alignas(4) uint8_t x[n]
BUF(ui,512); BUF(root,512); BUF(seq,64); BUF(mgr,180); BUF(hit,32);
BUF(pane,128); BUF(tab,128); BUF(pad,1700); BUF(device,0x1640);
BUF(reader,64); BUF(controller,400); BUF(controllers,256);
BUF(layout,0x1438);
static uint32_t page, source, vt[26], cvt[7], dvt[5], zero[2], dummy, one = 1;
static uint32_t layout_ptr, root_vt[4];
uint32_t data_007142C8[1], data_00712468[1], data_0070B850[1], data_007124F0[1];
uint32_t data_00712450[1], data_0070B728[1];
uint32_t *DAT_0019af30=data_00712450, *DAT_0019af34=data_0070B728, *DAT_0019af38=data_00712468;
uint32_t *DAT_0019af3c=&dummy, *DAT_0019af40=zero, DAT_0019af44, *DAT_0019af48=data_0070B850;
uint32_t *DAT_00166ad8=data_007124F0, *DAT_00166adc=zero;
float DAT_00166ae0=160, DAT_00166ae4=120;
uint32_t *DAT_0048f470=zero, *DAT_0048f474=zero, DAT_0048f478, *DAT_0048f7a8=zero;
uint32_t *DAT_0048d740=&one, *DAT_0048d744=zero, DAT_0048d748, DAT_0048d74c=0x15bc, DAT_0048d750;
uint32_t *DAT_004ab5bc=data_007124F0, *DAT_004ab5c0=data_0070B850, *DAT_004ab5c4=&layout_ptr;
uint32_t *DAT_0012ea30=data_00712468, DAT_0012ea34=0x1434;
long g_plat_frames;
const uint32_t DAT_00476898 = 900;
static PlatInput input;
static _Alignas(4) uint8_t cursor_obj[256];   /* stands for the cursor, its layout and its panes */
uint32_t *DAT_004501dc;
uint32_t func_005229AC(uint32_t layout, uint32_t *name) { return P(cursor_obj) + 160; }
extern int albw_menu_input(PlatInput *, int);
extern void func_0048BDDC(void *), func_0048D4B4(uint32_t), func_004946A4(void *,int,int);
extern void func_0048D210(void *), func_00489B3C(void *), func_0048F3D8(void *);
extern int func_004AB57C(int);
extern uint32_t func_002BEEA8(uint32_t,int,int,int);
extern void func_002BFB44(void *), func_002BFB90(void *), func_002BF98C(void *);

const PlatInput *plat_input(void) { return &input; }
int func_00102AA8(void) { return 0; }
int func_0010939C(void) { return 1; }
int func_003D5638(void) { return 0; }
void func_003D4DFC(void) { assert(0); }
void func_003D4978(void *p) {}
void func_003D4C40(void *p,short *x,short *y,int a,int b) {}
void func_003D566C(int r,float *x,float *y) { *x = *y = 0; }
int func_00100174(void *p) { return 0; }
int func_0057E178(int p,int id) { return P(device); }
int func_0051E300(int p) { return 0; }
int func_00520B48(int p) { return 0; }
int func_0053FF30(int p) { return 0; }
void func_0049816C(void *p) { W(p,0x140) = 0; }
void func_004981A4(void *p,int src,int mode) { W(p,0x140) = src; }
void func_00166488(int m,int channel) { if (root[0x70] == channel) mgr[0xa5] = 1; }
void func_002C00A8(void *p) { hit[22] &= 64; }
int func_002C020C(void *p,void *keys) { return 0; }
int func_004077E4(int p,float *pt) { return p == P(pane) && pt[0] == F(pane,84) && pt[1] == F(pane,100); }
void func_0014AE1C(int f,int kind) { seq[34] = kind; }
void func_0051A960(int u,int p) {}
void func_00519098(int u) {}
void func_00518F7C(int u) {}
void func_00463E98(void) { assert(0); }
void func_001684B8(void) { assert(0); }
void func_005438EC(void) { assert(0); }
void func_00110710(void) { assert(0); }
void func_0048F4E4(void) { assert(0); }
void func_003D4CD4(void) { assert(0); }
void func_003D49C4(void) { assert(0); }
const uint32_t DAT_004578f0;
const char s_SE_S_SELECT_004578f8[] = "SE_S_SELECT";
void func_00533078(void) { assert(0); }
static int ready(void *p) { return 1; }
static int idle(void *p) { return 0; }
void func_00662C9C(void *state,int next)
{
    assert(P(state) == P(tab)+0x38);
    tab[0x3c] = next;
    if (next == 2) func_002BF98C(tab);
}
uint32_t func_002BEEA8__decomp(uint32_t r,int b,int c,int d)
{
    assert(!seq[34] && !root[0x70]);
    return tab[0x5f];
}

/* Stand in for layout traversal under the real 0012E878 freeze check. */
static void update_root(void *p)
{
    assert(p == root && pad[0x670]);
    if (!tab[0x3c]) func_002BFB44(tab);
    else func_002BFB90(tab);
}

static void frame(int down,int mouse,int overlay)
{
    input = (PlatInput){.held = down ? (mouse ? KEY_TOUCH : KEY_A) : 0,
                       .touch = mouse && down, .touch_x = 160 + F(pane,84), .touch_y = 120 - F(pane,100)};
    assert(albw_menu_input(&input,MENU_FIELD) == overlay);
    func_0048D210(controllers);
    assert(device[0x15d8] == down && !W(device,0x15c0));
    func_004AB57C(0);
    if (overlay) assert(!W(pad,0x2c));
}

static void tap(int mouse,int overlay,int hold)
{
    memset(pad,0,sizeof pad);
    for (int i=0; i<4; ++i) {
        uint8_t *ch = pad + 16 + i*400;
        /* List nodes in unused tail space. Disconnected channels stay
         * on this test list and 004946A4 sees their null source. */
        W(ch,0x164) = i == 3 ? P(controller)+0x14c : P(ch)+400+0x160;
        W(ch,0) = P(cvt);
        W(ch,0x140) = source;
        ch[0x144] = 1;
        W(ch,0x10c) = W(ch,0x110) = W(ch,0x114) = -1;
        F(ch,0x30) = -1;
    }
    hit[22] = 64;
    tab[0x3c] = tab[0x5e] = tab[0x5f] = 0;
    if (overlay) {
        input = (PlatInput){.screen=1};
        assert(albw_menu_input(&input,MENU_FIELD) && seq[34]);
    }
    frame(1,mouse,overlay);
    assert((hit[22]&8) && tab[0x3c] == 1 && !tab[0x5f]);
    if (hold) {
        frame(1,mouse,overlay);
        assert(W(hit,8) == 1 && !tab[0x5e]);
    }
    frame(0,mouse,overlay);
    assert((hit[22]&16) && tab[0x5e] && tab[0x5f]);
    assert(func_002BEEA8(P(root),0,0,0) == 1);
    if (overlay) {
        input = (PlatInput){.screen=1};
        assert(!albw_menu_input(&input,MENU_FIELD));
    }
}

/* B while A still holds the synthetic touch on a tab: the overlay closes, and the
 * press must be cancelled rather than released on the tab (which activates it).
 * one_read: plat_poll can run more than once per game read (pump while waiting for
 * vblank), so B and the release of A can both come before the next read. */
static int cancelled(int one_read)
{
    memset(pad,0,sizeof pad);
    for (int i=0; i<4; ++i) {
        uint8_t *ch = pad + 16 + i*400;
        W(ch,0x164) = i == 3 ? P(controller)+0x14c : P(ch)+400+0x160;
        W(ch,0) = P(cvt);
        W(ch,0x140) = source;
        ch[0x144] = 1;
        W(ch,0x10c) = W(ch,0x110) = W(ch,0x114) = -1;
        F(ch,0x30) = -1;
    }
    hit[22] = 64;
    tab[0x3c] = tab[0x5e] = tab[0x5f] = 0;
    input = (PlatInput){.screen=1};
    assert(albw_menu_input(&input,MENU_FIELD) && seq[34]);
    frame(1,0,1);
    frame(1,0,1);
    if (one_read) {
        input = (PlatInput){.held = KEY_A | KEY_B};
        albw_menu_input(&input,MENU_FIELD);
        input = (PlatInput){0};
        albw_menu_input(&input,MENU_FIELD);
        func_0048D210(controllers);
        func_004AB57C(0);
        if (tab[0x5f] || tab[0x5e]) return 0; /* released on the tab */
    } else for (int i=0; i<4; ++i) {
        input = (PlatInput){.held = KEY_A | (i == 0 ? KEY_B : 0)};
        albw_menu_input(&input,MENU_FIELD);
        func_0048D210(controllers);
        func_004AB57C(0);
        if (i == 0 && !(hit[22] & 32)) return 0; /* left the pane, not released on it */
    }
    /* letting go of A closes the menu and gives the field back */
    input = (PlatInput){0};
    if (albw_menu_input(&input,MENU_FIELD) || input.touch || seq[34]) return 0;
    func_0048D210(controllers);
    func_004AB57C(0);
    return !tab[0x5f] && !tab[0x5e];
}

int main(void)
{
    data_007142C8[0]=P(ui); data_00712468[0]=P(seq); data_0070B850[0]=P(mgr);
    data_007124F0[0]=P(pad); data_00712450[0]=1;
    dummy=P(controllers); source=P(controller);
    W(controllers,0xd0)=1; W(controllers,0xd8)=P(&source);
    layout_ptr=P(layout); root_vt[2]=P(update_root); W(root,0)=P(root_vt);
    W(layout,0xe10)=1; W(layout,0xe18)=P(&page);
    W(controllers,0xc4)=P(device)+4; W(device,8)=P(controllers)+0xc0;
    W(controllers,0xcc)=4;
    W(controller,0x140)=P(controller)+0x13c;
    W(controller,0x150)=P(pad)+16+0x160; W(controller,0x158)=0x160;
    W(controller,0x100)=W(controller,0x104)=-1;
    vt[4]=P(func_00489B3C); vt[6]=P(func_0048D4B4); vt[7]=P(idle);
    cvt[4]=P(func_004946A4); dvt[4]=P(func_0048BDDC);
    vt[5]=vt[19]=dvt[0]=P(ready); vt[25]=P(idle);
    vt[18]=P(idle); /* 002BF98C's cancelled-press branch (no 0x10, so no 0x5f) */
    cvt[5]=P(func_0048F3D8); cvt[6]=P(idle);
    W(device,0)=P(dvt); W(device,0x15bc)=P(reader);
    W(controller,0)=P(vt); F(controller,0x24)=-1; W(controller,0x108)=-1;
    W(ui,0x80)=page=P(root); W(ui,0xd8)=P(cursor_obj); W(cursor_obj,0x1c)=P(cursor_obj); W(cursor_obj,0)=P(cursor_obj); W(cursor_obj,0x10)=P(cursor_obj)+64;
    mgr[0xa4]=1; W(mgr,24)=W(mgr,28)=1; W(mgr,32)=P(&page);
    root[13]=root[14]=3; W(root,24)=0x180; W(root,104)=4;
    W(root,92)=P(hit)+24; W(root,100)=24; W(root,0x140)=P(tab);
    W(tab,0)=P(vt); W(tab,0x14)=P(hit);
    W(hit,0)=page; W(hit,4)=P(pane); W(hit,28)=page+88;
    F(pane,60)=130; F(pane,64)=44; F(pane,72)=F(pane,92)=1;
    F(pane,84)=94; F(pane,100)=-97;
    tap(1,0,1);
    if (!cancelled(0)) { fprintf(stderr, "menu_frame: B with A held released the touch on the tab\n"); return 1; }
    if (!cancelled(1)) { fprintf(stderr, "menu_frame: B, then A let go before one read, released the touch on the tab\n"); return 1; }
    tap(0,1,1);
    tap(1,1,1);
    /* Second reported tab centre, one sampled frame per tap. */
    W(root,0x140)=0; W(root,0x130)=P(tab);
    F(pane,64)=28; F(pane,84)=-36; F(pane,100)=-105;
    tap(0,1,0);
    tap(1,1,0);
    puts("menu_frame: mouse, frozen A and frozen mouse reached tab release");
}
