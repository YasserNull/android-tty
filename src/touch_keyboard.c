/* On-screen US keyboard with two layers, sticky modifiers, key repeat and drag scrolling. */
#include "touch_keyboard.h"
#include <assert.h>
#include <linux/input.h>
#include <stdio.h>
#include <string.h>
#define ROWS 6
#define UNITS 20
#define REPEAT_DELAY 400
#define REPEAT_PERIOD 60
struct key {const char *label,*upper;unsigned short code;unsigned char shift,units;};
#define L(low,up,code) {low,up,code,0,2}
#define S(label,code) {label,NULL,code,1,2}
#define P(label,code) {label,NULL,code,0,2}
#define GAP {NULL,NULL,0,0,1}
#define END {NULL,NULL,0,0,0}
#define TOP {{"Esc",NULL,KEY_ESC,0,3},{"Tab",NULL,KEY_TAB,0,3},{"Ctrl",NULL,KEY_LEFTCTRL,0,3},{"Alt",NULL,KEY_LEFTALT,0,3},\
    P("\342\206\220",KEY_LEFT),P("\342\206\223",KEY_DOWN),P("\342\206\221",KEY_UP),P("\342\206\222",KEY_RIGHT),END}
#define DIGITS {P("1",KEY_1),P("2",KEY_2),P("3",KEY_3),P("4",KEY_4),P("5",KEY_5),P("6",KEY_6),P("7",KEY_7),P("8",KEY_8),P("9",KEY_9),P("0",KEY_0),END}
#define BOTTOM(label) {{label,NULL,KEY_FN,0,3},P("/",KEY_SLASH),P("-",KEY_MINUS),{"Space",NULL,KEY_SPACE,0,4},\
    P(",",KEY_COMMA),P(".",KEY_DOT),S("|",KEY_BACKSLASH),{"Enter",NULL,KEY_ENTER,0,3},END}
static const struct key layers[2][ROWS][12]={
    {TOP,DIGITS,
     {L("q","Q",KEY_Q),L("w","W",KEY_W),L("e","E",KEY_E),L("r","R",KEY_R),L("t","T",KEY_T),L("y","Y",KEY_Y),L("u","U",KEY_U),L("i","I",KEY_I),L("o","O",KEY_O),L("p","P",KEY_P),END},
     {GAP,L("a","A",KEY_A),L("s","S",KEY_S),L("d","D",KEY_D),L("f","F",KEY_F),L("g","G",KEY_G),L("h","H",KEY_H),L("j","J",KEY_J),L("k","K",KEY_K),L("l","L",KEY_L),GAP,END},
     {{"Shift",NULL,KEY_LEFTSHIFT,0,3},L("z","Z",KEY_Z),L("x","X",KEY_X),L("c","C",KEY_C),L("v","V",KEY_V),L("b","B",KEY_B),L("n","N",KEY_N),L("m","M",KEY_M),{"Bksp",NULL,KEY_BACKSPACE,0,3},END},
     BOTTOM("#+=")},
    {TOP,DIGITS,
     {S("!",KEY_1),S("@",KEY_2),S("#",KEY_3),S("$",KEY_4),S("%",KEY_5),S("^",KEY_6),S("&",KEY_7),S("*",KEY_8),S("(",KEY_9),S(")",KEY_0),END},
     {P("`",KEY_GRAVE),S("~",KEY_GRAVE),S("_",KEY_MINUS),P("=",KEY_EQUAL),S("+",KEY_EQUAL),P("[",KEY_LEFTBRACE),P("]",KEY_RIGHTBRACE),S("{",KEY_LEFTBRACE),S("}",KEY_RIGHTBRACE),P("\\",KEY_BACKSLASH),END},
     {{"Del",NULL,KEY_DELETE,0,3},P(";",KEY_SEMICOLON),S(":",KEY_SEMICOLON),P("'",KEY_APOSTROPHE),S("\"",KEY_APOSTROPHE),S("<",KEY_COMMA),S(">",KEY_DOT),S("?",KEY_SLASH),{"Bksp",NULL,KEY_BACKSPACE,0,3},END},
     BOTTOM("abc")},
};
struct finger {int active,scrolling,anchor;const struct key *key;uint64_t next;};
static struct finger fingers[TOUCH_SLOTS];
static unsigned left,top,wide,high;
static int layer,shift,ctrl,alt,dirty,drawn_layer;
static struct {const char *label;int on;} drawn[ROWS][12];
static touch_emit emit;
static touch_scroll scroll;
unsigned touch_keyboard_height(unsigned width,unsigned height) {
    unsigned wanted=width/9*ROWS;return wanted<height/2?wanted:height/2;
}
void touch_keyboard_init(unsigned x,unsigned y,unsigned width,unsigned height,touch_emit on_key,touch_scroll on_scroll) {
    left=x;top=y;wide=width;high=height;emit=on_key;scroll=on_scroll;
    layer=shift=ctrl=alt=0;memset(fingers,0,sizeof(fingers));dirty=1;drawn_layer=-1;
}
static const struct key *locate(int x,int y) {
    if(x<(int)left || y<(int)top || x>=(int)(left+wide) || y>=(int)(top+high))return NULL;
    unsigned row=(unsigned)(y-top)*ROWS/high,unit=(unsigned)(x-left)*UNITS/wide,at=0;
    for(const struct key *k=layers[layer][row];k->units;k++) {
        at+=k->units;if(unit<at)return k->label?k:NULL;
    }
    return NULL;
}
static int modifier(const struct key *k) {
    return k->code==KEY_LEFTSHIFT || k->code==KEY_LEFTCTRL || k->code==KEY_LEFTALT || k->code==KEY_FN;
}
static void press(const struct key *k) {
    dirty=1;
    switch(k->code) {
    case KEY_LEFTSHIFT:shift=(shift+1)%3;return;
    case KEY_LEFTCTRL:ctrl=!ctrl;return;
    case KEY_LEFTALT:alt=!alt;return;
    case KEY_FN:layer=!layer;shift=0;return;
    }
    emit(k->code,k->shift||shift,ctrl,alt);
    ctrl=alt=0;if(shift==1)shift=0;
}
void touch_keyboard_event(int slot,enum touch_phase phase,int x,int y,uint64_t now) {
    if(slot<0 || slot>=TOUCH_SLOTS)return;
    struct finger *f=&fingers[slot];
    if(phase==TOUCH_UP) {
        if(f->key)dirty=1;
        memset(f,0,sizeof(*f));return;
    }
    if(phase==TOUCH_DOWN) {
        memset(f,0,sizeof(*f));f->active=1;
        if(y<(int)top){f->scrolling=1;f->anchor=y;return;}
        f->key=locate(x,y);if(!f->key)return;
        f->next=now+REPEAT_DELAY;press(f->key);return;
    }
    if(f->active && f->scrolling) {
        int lines=(y-f->anchor)/CELL_H;
        if(lines){f->anchor+=lines*CELL_H;scroll(lines);}
    }
}
void touch_keyboard_release(void) {memset(fingers,0,sizeof(fingers));dirty=1;}
int touch_keyboard_tick(uint64_t now) {
    int held=0;
    for(int i=0;i<TOUCH_SLOTS;i++) {
        struct finger *f=&fingers[i];if(!f->key || modifier(f->key))continue;
        held=1;if(now>=f->next){press(f->key);f->next=now+REPEAT_PERIOD;}
    }
    return held;
}
static void fill(unsigned char *fb,size_t stride,unsigned bytes,unsigned x,unsigned y,unsigned w,unsigned h,uint32_t pixel) {
    for(unsigned yy=y;yy<y+h;yy++)for(unsigned xx=x;xx<x+w;xx++)memcpy(fb+yy*stride+xx*bytes,&pixel,bytes);
}
static int label_cells(const char *s) {int n=0;for(;*s;s++)n+=(*s&0xc0)!=0x80;return n;}
int touch_keyboard_draw(struct terminal *t,unsigned char *fb,size_t stride,unsigned bytes,
                        uint32_t (*pack)(unsigned,unsigned,unsigned)) {
    static const unsigned char normal[3]={38,43,50},special[3]={24,28,34},held[3]={83,181,235},text[3]={235,238,242},ink[3]={0,0,0};
    if(!dirty)return 0;
    dirty=0;
    if(drawn_layer!=layer) {
        fill(fb,stride,bytes,left,top,wide,high,pack(0,0,0));
        memset(drawn,0,sizeof(drawn));drawn_layer=layer;
    }
    for(unsigned row=0;row<ROWS;row++) {
        unsigned y0=top+row*high/ROWS,y1=top+(row+1)*high/ROWS,at=0;
        for(const struct key *k=layers[layer][row];k->units;k++) {
            unsigned x0=left+at*wide/UNITS;at+=k->units;unsigned x1=left+at*wide/UNITS;
            if(!k->label)continue;
            int on=(k->code==KEY_LEFTSHIFT && shift) || (k->code==KEY_LEFTCTRL && ctrl) || (k->code==KEY_LEFTALT && alt);
            for(int i=0;i<TOUCH_SLOTS;i++)on|=fingers[i].key==k;
            const unsigned char *bg=on?held:k->units==2?normal:special,*fg=on?ink:text;
            const char *label=shift && k->upper?k->upper:k->label;
            if(k->code==KEY_LEFTSHIFT && shift==2)label="SHIFT";
            size_t column=(size_t)(k-layers[layer][row]);
            if(drawn[row][column].label==label && drawn[row][column].on==on)continue;
            drawn[row][column].label=label;drawn[row][column].on=on;
            unsigned w=x1-x0-6,h=y1-y0-6,cells=label_cells(label);
            fill(fb,stride,bytes,x0+3,y0+3,w,h,pack(bg[0],bg[1],bg[2]));
            if(cells*CELL_W<=w && CELL_H<=h)
                terminal_label(t,fb+(size_t)(y0+3+(h-CELL_H)/2)*stride+(size_t)(x0+3+(w-cells*CELL_W)/2)*bytes,stride,bytes,pack,label,fg,bg);
        }
    }
    return 1;
}
static struct {unsigned code;int shift,ctrl,alt,count,lines;} seen;
static void test_emit(unsigned code,int s,int c,int a) {seen.code=code;seen.shift=s;seen.ctrl=c;seen.alt=a;seen.count++;}
static void test_scroll(int lines) {seen.lines+=lines;}
static void tap(int unit,int row,uint64_t now) {
    int x=unit*1080/UNITS+4,y=1500+row*120+60;
    touch_keyboard_event(0,TOUCH_DOWN,x,y,now);touch_keyboard_event(0,TOUCH_UP,x,y,now+50);
}
static uint32_t test_pack(unsigned r,unsigned g,unsigned b) {return r<<16|g<<8|b;}
int touch_keyboard_test(void) {
    for(int l=0;l<2;l++)for(int r=0;r<ROWS;r++) {
        int units=0;for(const struct key *k=layers[l][r];k->units;k++)units+=k->units;
        assert(units==UNITS);
    }
    assert(touch_keyboard_height(1080,2400)==720 && touch_keyboard_height(1080,1000)==500);
    touch_keyboard_init(0,1500,1080,720,test_emit,test_scroll);
    tap(0,2,0);assert(seen.code==KEY_Q && !seen.shift && seen.count==1);
    tap(0,4,0);tap(3,4,0);assert(seen.code==KEY_Z && seen.shift && shift==0);
    tap(0,4,0);tap(0,4,0);tap(3,4,0);assert(seen.shift && shift==2);tap(0,4,0);assert(!shift);
    tap(6,0,0);tap(7,4,0);assert(seen.code==KEY_C && seen.ctrl && !ctrl);
    tap(0,5,0);assert(layer==1);tap(17,3,0);assert(seen.code==KEY_RIGHTBRACE && seen.shift);tap(0,5,0);assert(!layer);
    int before=seen.count;tap(0,3,0);assert(seen.count==before);
    touch_keyboard_event(1,TOUCH_DOWN,17*54+4,1500+4*120+60,1000);assert(seen.code==KEY_BACKSPACE);before=seen.count;
    assert(touch_keyboard_tick(1399) && seen.count==before);
    touch_keyboard_tick(1400);touch_keyboard_tick(1430);touch_keyboard_tick(1460);assert(seen.count==before+2);
    touch_keyboard_event(0,TOUCH_DOWN,4,1500+2*120+60,1470);assert(seen.code==KEY_Q);
    touch_keyboard_event(0,TOUCH_UP,0,0,1480);touch_keyboard_event(1,TOUCH_UP,0,0,1480);assert(!touch_keyboard_tick(9000));
    before=seen.count;touch_keyboard_event(0,TOUCH_DOWN,500,400,0);touch_keyboard_event(0,TOUCH_MOVE,500,400+3*CELL_H+1,0);
    touch_keyboard_event(0,TOUCH_MOVE,500,400+2*CELL_H,0);assert(seen.lines==2 && seen.count==before);
    touch_keyboard_event(TOUCH_SLOTS,TOUCH_DOWN,4,1700,0);touch_keyboard_event(-1,TOUCH_DOWN,4,1700,0);assert(seen.count==before);
    static unsigned char pixels[1080*720*4+64];memset(pixels,0xa5,sizeof(pixels));
    touch_keyboard_init(0,0,1080,720,test_emit,test_scroll);
    struct terminal *t=terminal_new(1,1,NULL,NULL);assert(t);
    assert(touch_keyboard_draw(t,pixels,1080*4,4,test_pack) && !touch_keyboard_draw(t,pixels,1080*4,4,test_pack));
    for(size_t i=1080*720*4;i<sizeof(pixels);i++)assert(pixels[i]==0xa5);
    static unsigned char again[sizeof(pixels)];memcpy(again,pixels,sizeof(pixels));
    touch_keyboard_event(0,TOUCH_DOWN,4,2*120+60,0);assert(touch_keyboard_draw(t,pixels,1080*4,4,test_pack));
    size_t first=sizeof(pixels),last=0;
    for(size_t i=0;i<sizeof(pixels);i++)if(pixels[i]!=again[i]){size_t x=i/4%1080;if(x<first)first=x;if(x>last)last=x;}
    assert(first>=3 && last<108);
    touch_keyboard_event(0,TOUCH_UP,0,0,1);assert(touch_keyboard_draw(t,pixels,1080*4,4,test_pack));
    assert(!memcmp(pixels,again,sizeof(pixels)));
    terminal_free(t);
    puts("touch keyboard: layout, layers, sticky modifiers, repeat, two thumbs, scrolling and draw bounds passed");return 0;
}
