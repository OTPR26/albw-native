/* No game startup. Prepared field, state tables and slot records. */
#include "../item_strip.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

#define P(p) ((uint32_t)(uintptr_t)(p))
#define W(p,o) (*(uint32_t *)((uint8_t *)(p)+(o)))
#define BUF(name,n) static _Alignas(4) uint8_t name[n]
#define SLOT(n) (actor + 0x694 + 12*(n))
#define REQUEST(n) ((int8_t)SLOT(n)[6])
#define CENTER ((int8_t)icons[5][0x88])
BUF(ui,512); BUF(root,512); BUF(items,832); BUF(slider,128); BUF(buttons[2],256);
BUF(strip,0x128); BUF(icons[11],0x8c); BUF(grid[20],256); BUF(layout,128);
BUF(player,32); BUF(actor,0x800); BUF(action,128); BUF(seq,64); BUF(manager,180);
BUF(layout_mgr,0x1438); BUF(inactive,32);
BUF(badge[2],0x48);
BUF(tracks[7],0x38); BUF(order,29);
static uint32_t registered;
static uint32_t top, vt[16], enter[8], tick[8], leave[8];
static int refusals, starts, moves, decisions, disappears, dim, busy;
const uint32_t DAT_00476898 = 900;
uint32_t data_007142C8[1], data_00712468[1], data_0070B850[1], data_00712450[1];
uint32_t data_0070B728[1], data_0070FB60[1], data_006F5988;
uint32_t *DAT_0012ea30=data_00712468, DAT_0012ea34=0x1434;
uint32_t *DAT_0047a650=data_007142C8, *DAT_0047a6d8=data_007142C8, *DAT_0047b850=data_007142C8;
uint32_t *DAT_00460528=data_007142C8, *DAT_0045fc58=data_007142C8, *DAT_0047a110=data_007142C8;
uint32_t *DAT_00460520=data_0070FB60, *DAT_0045fc50=data_0070FB60;
uint32_t *DAT_0045f5e4=data_007142C8, *DAT_0045f5e8=data_0070FB60;
int DAT_00460150, DAT_00460514, DAT_00460518=2, DAT_0046051c=1, DAT_0045f888;
int DAT_0047a670, DAT_0047a6f8, DAT_0047a134, DAT_0045fc78, DAT_0045fdb8;
int DAT_0045fdb4=77, DAT_0045fdc0, DAT_0045fdc4, DAT_004578f0;
float DAT_00460524, DAT_0045fa0c, DAT_0045fa10, DAT_0045fb90, DAT_0045fb94;
float DAT_0045fc54, DAT_0045fdbc, DAT_0045ffa4, DAT_0045ffa8, DAT_004606e0, DAT_004606e4;
char s_SE_S_ITEM_SHORT_CUT_START_0047a654[1], s_SE_S_ITEM_SHORT_CUT_START_0047a6dc[1];
char s_SE_S_ITEM_SHORT_CUT_DECIDE_0045fc5c[1], s_SE_S_ITEM_SHORT_CUT_DISAPPEAR_0047a114[1];
char s_SE_S_SELECT_004578f8[1];
/* Original count selector, with its digit animation stubbed. */
BUF(counter,0x90);
extern void func_004A59F8(void *);
float func_0034C0E4(int p,int old,int next,int duration)
{
    assert(!old && !next && duration==5);
    return 0;
}
uint32_t _DAT_004a5bd0;
char s_SE_S_LIVER_BTN_DOWN_FIN_004a5c14[1], s_SE_S_LIVER_BTN_DOWN_START_004a5bb4[1];
char s_SE_S_LIVER_BTN_UP_START_004a5bfc[1], s__SE_S_LIVER_BTN_UP_FIN_004a5bd3[2];
const uint32_t DAT_004a5bb0=123;
const char s_SE_S_COUNT_NG_004a5bec[]="SE_S_COUNT_NG";
int func_00533078(uint32_t owner, uint32_t *name, uint32_t handle)
{
    if (name[1] == 77) { assert(handle && owner == P(strip)); ++moves; }
    else if (name[1] == P(s_SE_S_COUNT_NG_004a5bec)) {
        assert(name[0]==DAT_004a5bb0 && !handle);
        assert(owner==(albw_strip_active()?P(strip):P(counter)));
        ++refusals;
    }
    else if (name[1] == P(s_SE_S_ITEM_SHORT_CUT_START_0047a654) ||
             name[1] == P(s_SE_S_ITEM_SHORT_CUT_START_0047a6dc)) ++starts;
    else if (name[1] == P(s_SE_S_ITEM_SHORT_CUT_DECIDE_0045fc5c)) ++decisions;
    else { assert(name[1] == P(s_SE_S_ITEM_SHORT_CUT_DISAPPEAR_0047a114)); ++disappears; }
    return 0;
}

int func_00520B48(void *p) { return busy; }
void func_0014AE1C(void *p,int v) { assert(p==seq && seq[34]!=v); seq[34]=v; }
void func_0065CD54(void *p,int v) { dim=v; }
void func_005194D8(void) { assert(dim==2); }
void func_005190AC(void) { assert(dim==1); }
void func_0051C22C(void) {}
void func_0051C2F0(void) {}
void func_001B6DE0(void) {}
void func_00231340(void) {}
void func_00231448(void) {}
void func_002313DC(void) {}
float func_002317C0(void) { return 1; }
void func_0031B6A0(void) {}
void func_0010A464(void) {}
void func_0025B760(void) {}
void func_0025B874(void) {}
void func_00352210(void) {}
void func_0010BEB4(void) {}
void func_0066BFFC(void) { assert(0); }
uint32_t *DAT_004501dc;   /* the map cursor, not used here */
int func_005229AC(void *p,int *name)
{
    assert(p==layout && name[0]==DAT_00460514 && (name[1]==1 || name[1]==2));
    return P(badge[name[1]-1]);
}
int func_00537C00(void *p,int n) { return n; }
extern int func_00540048(void *);
extern void func_002D4460(void *);
extern int8_t func_00556AA8(void *,int);
int func_004077E4(void) { return 0; }
void func_0051A960(void) { assert(0); }
void func_00519098(void) { assert(0); }
void func_00518F7C(void) { assert(0); }
void func_00463E98(void) { assert(0); }
void func_003D4CD4(void) {}
void func_003D4978(void) {}
void func_003D4C40(void) {}
void func_003D49C4(void *p,float *x,float *y,int a,int b) { *x=a/156.f; *y=b/156.f; }
int func_004905E0(float ratio) { assert(!ratio); return 0; }
static int done(void) { return 1; }

extern void func_0045F614(void), func_0046017C(void), func_0045FBC0(void), func_00460710(void);
extern void func_0045F8B8(void), func_0045FA3C(void), func_0045FE0C(void), func_00460554(void);
extern void func_0045FBD0(void), func_0012E878(void *), func_004B99AC(void), func_0047A69C(void *), func_0047A614(void *), func_0045F574(void *);
int albw_menu_input(PlatInput *,int);
int albw_strip_has_pouch(void);

static void prepare(int count, int y, int x)
{
    assert(!albw_strip_active());
    memset(actor,0,sizeof actor);
    memset(strip,0,sizeof strip);
    memset(items,0,sizeof items);
    memset(buttons,0,sizeof buttons);
    refusals=starts=moves=decisions=disappears=dim=0;
    data_007142C8[0]=P(ui); data_00712468[0]=P(seq); data_0070FB60[0]=P(player);
    data_0070B850[0]=P(manager); data_00712450[0]=1;
    W(manager,0x18)=W(manager,0x1c)=1; W(manager,0x20)=P(&top); manager[0xa4]=1;
    top=W(ui,0x80)=P(root); root[13]=root[14]=3; root[0x188]=2;
    W(root,0x144)=P(layout); W(root,0x158)=P(items); W(ui,0xe8)=P(strip);
    W(ui,0x130)=P(layout); W(player,16)=P(actor); W(player,20)=W(actor,0x614)=P(action);
    actor[0x598]=12; W(actor,0x5b0)=0x3f800000;
    for (int n=1;n<=2;++n) {
        W(SLOT(n),0)=P(actor); SLOT(n)[4]=n; SLOT(n)[5]=n==1?y:x;
        SLOT(n)[6]=0x55;
        W(items,0x1fc-4*n)=P(buttons[n-1]); buttons[n-1][0xe4]=SLOT(n)[5];
        buttons[n-1][13]=buttons[n-1][14]=3;
    }
    slider[0x78]=0; W(items,0x208)=P(slider); items[0x30f]=1;
    for (int i=0;i<20;++i) {
        int id=i+2+(i>=13);
        W(items,0x168+4*i)=P(grid[i]);
        grid[i][0xe0]=id;
        grid[i][0xe1]=W(actor,0x434+4*id)=i<count;
    }
    for (int i=0;i<11;++i) W(strip,0x98+4*i)=P(icons[i]);
    W(strip,0xc4)=P(strip+0xd4); W(strip,0xc8)=21;
    for (int i=0;i<2;++i) {
        *(float *)(badge[i]+0x1c)=-17;
        *(float *)(badge[i]+0x20)=18;
    }
    badge[0][0x44]=5; badge[1][0x44]=4; layout[0x70]=0;
    strip[0x11a]=1; strip[0x11b]=2;
    W(strip,0x1c)=P(layout); W(layout,8)=7; W(layout,12)=P(tracks);
    for (int i=0;i<16;++i) vt[i]=P(done);
    static uint32_t button_vt[16]; memcpy(button_vt,vt,sizeof vt);
    W(buttons[0],0)=W(buttons[1],0)=P(button_vt);
    /* 0012C9C4 starts flags at 3. No child traversal in this fixture. */
    W(strip,0x18)=3; W(strip,0x68)=2; W(strip,0x4c)=P(strip+0x48);
    W(layout_mgr,0x1434)=P(inactive); W(layout_mgr,0xe10)=1;
    registered=P(strip); W(layout_mgr,0xe18)=P(&registered);
    vt[3]=P(func_004B99AC);
    vt[10]=P(func_0045F614); vt[13]=P(func_0046017C); W(strip,0)=P(vt);
    W(strip,0x88)=P(strip); W(strip,0x8c)=P(enter); W(strip,0x90)=P(tick); W(strip,0x94)=P(leave);
    enter[0]=P(func_0045FBC0); enter[2]=P(func_0045F8B8);
    enter[4]=P(func_0045FA3C); enter[6]=P(func_0045FBD0);
    tick[0]=P(func_00460710); tick[2]=P(func_0045FE0C); tick[4]=P(func_00460554); tick[6]=P(done);
    PlatInput neutral={0};
    albw_menu_input(&neutral,MENU_FIELD);
}

/* Touch keeps both native translations. Ignore only the matrix dirty
 * bit, which the layout traversal would consume after a local move. */
static void check_badges(int dual)
{
    assert((badge[0][0x44]&~0x10)==5 && (badge[1][0x44]&~0x10)==4+dual);
    assert(*(float *)(badge[0]+0x20)==(dual?-22:18));
    assert(*(float *)(badge[1]+0x20)==18);
    for (int i=0;i<2;++i) assert(*(float *)(badge[i]+0x1c)==(dual?-22:-17));
}
static uint32_t poll_input(int context, uint32_t keys, int y)
{
    PlatInput p={.held=keys,.cpad_y=y};
    assert(!albw_menu_input(&p,context));
    if (albw_strip_active()) {
        assert(!p.held && !p.cpad_y && seq[34]==1 && (strip[0x18]&0x40));
        func_0012E878(layout_mgr);
        check_badges(!!W(actor,0x434+4*0x27));
    }
    return p.held;
}
static void press(uint32_t keys) { poll_input(MENU_FIELD,keys,0); }
static void open_strip(int key)
{
    press(key); press(0);
    assert(strip[0x11a]==1 && strip[0x11b]==2 && (layout[0x70]&2));
    assert(starts==1 && strip[13]==3 && strip[14]==3 && dim==1);
    assert(REQUEST(1)==0x55 && REQUEST(2)==0x55);
}
static void closed(void)
{
    assert(!albw_strip_active() && !seq[34] && !strip[13] && !strip[14]);
    assert(!strip[0x78] && !W(strip,0xd0) && !items[0x310]);
    assert(dim==2 && disappears==1);
    assert(strip[0x11a]==1 && strip[0x11b]==2);
    check_badges(0);
}

/* Slot portion of 001DE420 after returning control to the field. */
static void commit_slots(int y, int x)
{
    assert(!seq[34] && func_00540048(action));
    for (int n=1;n<=2;++n) {
        func_002D4460(SLOT(n));
        assert(REQUEST(n)==-2 && !SLOT(n)[8] && !SLOT(n)[9]);
    }
    assert(func_00556AA8(player,1)==y && func_00556AA8(player,2)==x);
}

int main(int argc,char **argv)
{
    /* Zero maximum. Both directions must request the same refusal. */
    for (int i=0;i<2;++i) {
        counter[0x87]=i;
        func_004A59F8(counter);
        assert(refusals==i+1 && !counter[0x84]);
    }
    for (int i=0;i<29;++i) order[i]=i+3;
    if (argc>1) {
        FILE *f=fopen(argv[1],"rb");
        assert(f && !fseek(f,0x131e4,SEEK_SET) && fread(order,1,29,f)==29);
        fclose(f);
    }
    DAT_00460150=P(order);
    /* Real order on this dump is 4,3,2. The synthetic fallback sorts
     * by icon ID and has 2,3,4. Test both with the same release path. */
    int toward3=argc>1?KEY_DUP:KEY_DDOWN;
    prepare(3,2,3);
    open_strip(KEY_ZR);
    assert(CENTER==2 && strip[0x11a]==1);
    press(toward3);
    assert(CENTER==3 && moves==1);
    for (int i=0;i<100;++i) press(toward3);
    assert(moves==1 && REQUEST(1)==0x55 && REQUEST(2)==0x55);
    for (int i=0;i<100;++i) press(KEY_A);
    assert(refusals==1 && moves==1);
    press(0); press(KEY_A); press(0);
    assert(refusals==2 && REQUEST(1)==0x55 && REQUEST(2)==0x55);
    assert(albw_strip_active() && !decisions && CENTER==3);
    press(KEY_Y); press(0);
    closed();
    assert(REQUEST(1)==3 && REQUEST(2)==2 && decisions==1);
    assert(SLOT(1)[8]==0 && SLOT(1)[9]==1);
    commit_slots(3,2);

    for (int side=0;side<2;++side) {
        int trigger=side?KEY_ZL:KEY_ZR;
        const int cancel[]={KEY_ZL,KEY_ZR,KEY_B};
        for (int i=0;i<3;++i) {
            prepare(3,2,3);
            open_strip(trigger);
            assert(CENTER==2);
            press(toward3); press(cancel[i]); closed();
            assert(!decisions && REQUEST(1)==0x55 && REQUEST(2)==0x55);
        }
        /* Without the Pouch even Gear 0x21 cannot enable X. */
        prepare(3,2,-1);
        W(actor,0x434+4*0x21)=1;
        open_strip(trigger);
        press(toward3);
        for (int j=0;j<100;++j) press(KEY_X);
        assert(refusals==1 && CENTER==3 && moves==1);
        press(0); press(KEY_X); press(0);
        assert(refusals==2 && REQUEST(1)==0x55);
        assert(albw_strip_active() && !decisions && REQUEST(2)==0x55);
        press(KEY_Y); press(0); closed();
        commit_slots(3,-1);

        for (int dest=1;dest<=2;++dest) {
            int key=dest==1?KEY_Y:KEY_X;
            /* A third item replaces only the requested slot. */
            prepare(3,2,3);
            W(actor,0x434+4*0x27)=1;
            open_strip(trigger);
            press(toward3); press(0); press(toward3);
            assert(CENTER==4);
            press(key); press(0); closed();
            commit_slots(dest==1?4:2,dest==2?4:3);

            for (int swap=0;swap<=1;++swap) {
                prepare(3,2,3);
                W(actor,0x434+4*0x27)=1;
                open_strip(trigger);
                int selected=swap ? (dest==1?3:2) : (dest==1?2:3);
                if (selected==3) press(toward3);
                assert(CENTER==selected);
                assert(!poll_input(MENU_FIELD,key,0));
                if (swap) assert(!poll_input(MENU_FIELD,key,0));
                closed();
                assert(decisions==swap && !refusals);
                if (swap) commit_slots(3,2);
                else assert(REQUEST(1)==0x55 && REQUEST(2)==0x55);
                for (int i=0;i<10;++i) assert(!poll_input(MENU_FIELD,key,0));
                press(0);
                assert(poll_input(MENU_FIELD,key,0)==key);
            }
        }
    }
    prepare(3,2,-1);
    W(actor,0x434+4*0x27)=1;
    open_strip(KEY_ZL);
    press(KEY_X); press(0); closed();
    commit_slots(-1,2);

    /* Traverse every slider window and inventory size from an empty
     * slot, checking the real panel ID and a single sound at each step. */
    for (int rows=1;rows<=5;++rows) for (int n=0;n<=20;++n) {
        prepare(n,-1,-1);
        slider[0x78]=5-rows;
        if (!n) {
            press(KEY_ZR); press(0);
            assert(!starts && !seq[34] && !albw_strip_active());
            continue;
        }
        open_strip(KEY_ZR);
        assert(CENTER==strip[0xd4+2*(W(strip,0xd0)-1)]);
        int count=n<4*rows?n:4*rows;
        unsigned seen=0;
        for (int i=0;i<count;++i) {
            assert(CENTER>=2 && CENTER<=22 && !(seen & (1u<<CENTER)));
            seen|=1u<<CENTER;
            assert(moves==i && REQUEST(1)==0x55 && REQUEST(2)==0x55);
            press(KEY_DUP); press(0);
        }
        unsigned expected=0;
        for (int i=0;i<count;++i) expected|=1u<<grid[i][0xe0];
        assert(seen==expected);
        if (count<7) assert(moves==count-1);
        press(KEY_B);
        closed();
        assert(!decisions && REQUEST(1)==0x55 && REQUEST(2)==0x55);
    }

    /* Slider exceptions, stale grid ownership, single-item confirmation. */
    prepare(20,22,21); slider[0x78]=4;
    open_strip(KEY_ZR);
    assert(CENTER==22 && W(strip,0xd0)==10);
    unsigned mask=0;
    for (int i=0;i<10;++i) {
        int id=strip[0xd4+2*i];
        if (id!=255) mask|=1u<<id;
    }
    assert(mask==((1u<<22)|(1u<<21)|60u));
    press(KEY_ZR); closed();
    prepare(2,-1,-1); W(actor,0x434+4*2)=0;
    open_strip(KEY_ZR); assert(CENTER==3);
    press(KEY_DUP); press(KEY_DDOWN); assert(!moves);
    press(KEY_Y); press(0); closed();
    assert(REQUEST(1)==3 && REQUEST(2)==-1);
    commit_slots(3,-1);

    /* Delayed animation completion with two presses and X in flight. */
    prepare(20,2,3);
    W(actor,0x434+4*0x27)=1;
    open_strip(KEY_ZL);
    assert(CENTER==2);
    tracks[2][0x28]=1;
    press(KEY_DDOWN); press(KEY_A); press(KEY_A);
    assert(refusals==1 && !moves && CENTER==2);
    press(KEY_DDOWN); press(KEY_X);
    assert(!moves && !decisions && REQUEST(2)==0x55);
    tracks[2][0x28]=0;
    press(0); press(0);
    int chosen=CENTER;
    assert(moves==2 && !decisions && chosen!=3 && chosen!=2);
    press(0); press(0); closed();
    assert(decisions==1 && REQUEST(2)==chosen);
    commit_slots(2,chosen);
    prepare(20,2,3);
    open_strip(KEY_ZR);
    for (int i=0;i<100;++i) poll_input(MENU_FIELD,0,156);
    assert(moves==1);
    press(0); poll_input(MENU_FIELD,0,-156);
    assert(moves==2 && CENTER==2);
    press(KEY_ZR); closed();
    assert(!decisions && REQUEST(1)==0x55);
    prepare(3,2,3); W(actor,0x434+4*0x27)=1;
    press(KEY_ZL); press(0); press(KEY_ZL);
    closed(); assert(REQUEST(2)==0x55);

    /* Same gate for input and badges, including changes while open.
     * Simulate the renderer consuming matrix dirtiness between moves. */
    prepare(3,2,-1);
    open_strip(KEY_ZL);
    assert(!(badge[0][0x44]&0x10));
    W(actor,0x434+4*0x27)=2;
    press(KEY_A);
    assert(refusals==1 && (badge[0][0x44]&0x10));
    badge[0][0x44]&=~0x10; badge[1][0x44]&=~0x10;
    W(actor,0x434+4*0x27)=0;
    press(KEY_X);
    assert(refusals==2 && (badge[0][0x44]&0x10));
    press(KEY_B); closed();

    /* Touch must still have the original cache and both temporary writes. */
    prepare(3,2,3);
    W(actor,0x434+4*0x27)=1;
    items[0x310]=1; W(strip,0xd0)=10; W(strip,0xd4)=0x1030102;
    open_strip(KEY_ZR);
    badge[0][0x44]&=~0x10; badge[1][0x44]&=~0x10;
    press(KEY_B);
    assert(badge[0][0x44]&badge[1][0x44]&0x10);
    badge[0][0x44]&=~0x10; badge[1][0x44]&=~0x10;
    assert(items[0x310] && W(strip,0xd4)==0x1030102 && W(strip,0xd0)==10);
    func_0047A69C(items);
    check_badges(0);
    assert(REQUEST(1)==-1 && REQUEST(2)==-1 && starts==2);
    func_0045F574(strip);
    assert(REQUEST(1)==2 && REQUEST(2)==3 && !strip[14]);

    func_0047A614(items);
    assert(badge[0][0x44]==4 && badge[1][0x44]==5 && strip[0x11a]==2);
    assert(*(float *)(badge[1]+0x1c)==-17 && *(float *)(badge[1]+0x20)==18);
    func_0045F574(strip);
    assert(REQUEST(1)==2 && REQUEST(2)==3);
    starts=0;
    SLOT(1)[6]=SLOT(2)[6]=0x55;
    open_strip(KEY_ZL);
    press(KEY_B);
    check_badges(0);

    prepare(10,2,3);
    for (int context=MENU_BLOCKED;context<=MENU_TITLE;++context) {
        poll_input(context,KEY_ZR,0); press(0);
        assert(!starts);
    }
#define REJECT(field,value) do { typeof(field) old=(field); (field)=(value); \
    press(KEY_ZR); press(0); assert(!starts && !albw_strip_active()); (field)=old; } while (0)
    REJECT(action[0x42],0x67);
    REJECT(action[0x42],0x35);
    REJECT(action[0x42],0x0b);
    REJECT(W(actor,0x5b0),0);
    REJECT(actor[0x598],0);
    REJECT(root[0x78],4);
    REJECT(root[0x9c],1);
    REJECT(root[0x70],1);
    REJECT(items[0xd0],2);
    REJECT(buttons[0][0x3c],3);
    REJECT(strip[14],1);
    REJECT(seq[34],1);
    REJECT(top,0);
    REJECT(busy,1);
    REJECT(W(ui,0xa0),P(root));
    REJECT(data_0070FB60[0],0);
    REJECT(W(ui,0x130),0);
    REJECT(slider[0x78],5);
    PlatInput p={.held=KEY_TOUCH|KEY_ZR,.touch=1};
    albw_menu_input(&p,MENU_FIELD);
    assert(p.touch && !starts);
    press(0);
    W(strip,0x18)=0x43;
    open_strip(KEY_ZR);
    p=(PlatInput){.held=KEY_START};
    albw_menu_input(&p,MENU_FIELD);
    closed(); assert(p.held==KEY_START && W(strip,0x18)==0x43);
    prepare(4,2,3);
    open_strip(KEY_ZR);
    action[0x42]=11; press(KEY_Y); action[0x42]=0;
    closed(); assert(!decisions && REQUEST(1)==0x55);
    prepare(4,2,3);
    open_strip(KEY_ZR); seq[34]=2;
    press(KEY_B); assert(!albw_strip_active() && seq[34]==2); seq[34]=0;
    prepare(4,2,3);
    open_strip(KEY_ZR);
    top=0; press(0); closed();
    prepare(4,2,3);
    open_strip(KEY_ZR);
    p=(PlatInput){.screen=1};
    assert(!albw_menu_input(&p,MENU_FIELD)); closed();
    prepare(4,2,3);
    press(KEY_ZR); press(KEY_B); closed();
    prepare(4,2,3);
    open_strip(KEY_ZR);
    tracks[1][0x28]=tracks[2][0x28]=1;
    press(toward3);
    for (int i=0;i<123;++i) press(0);
    closed(); assert(!decisions && !moves);
    /* The pouch (X) is read every poll, also before a player is bound to PlayerData (+0x10). */
    prepare(4,2,3);
    W(actor,0x40c+0x28+4*0x27)=1;   /* 0055696C(PlayerData, 0x27) */
    assert(albw_strip_has_pouch());
    W(player,16)=0;
    assert(!albw_strip_has_pouch());
    W(player,16)=P(actor);
    data_0070FB60[0]=0;
    assert(!albw_strip_has_pouch());
    data_0070FB60[0]=P(player);
    W(actor,0x40c+0x28+4*0x27)=0;
    assert(!albw_strip_has_pouch());
    printf("item_strip OK (105 slider cases, %s order, native decisions and cancels)\n",
           argc>1?"local":"synthetic");
}
