#include "terminal.h"
#include <assert.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CACHE_SIZE 512
struct glyph {
    uint32_t code;
    unsigned style;
    int valid;
    unsigned char alpha[CELL_H][CELL_W*2];
};
struct terminal {
    VTerm *vt;
    VTermScreen *screen;
    VTermState *state;
    int rows,cols,dirty,visible,cursor_blink,cursor_shape,reverse,alt;
    int history_start,history_count,view,blink_phase;
    VTermScreenCell *history;
    unsigned char *dirty_rows;
    FT_Library ft;
    FT_Face faces[4];
    struct glyph *cache;
    terminal_output output;
    void *user;
};
static void all_dirty(struct terminal *t) {
    memset(t->dirty_rows,1,t->rows);t->dirty=1;
}
static void dirty_row(struct terminal *t,int row) {
    if(row>=0 && row<t->rows){t->dirty_rows[row]=1;t->dirty=1;}
}
static int damage(VTermRect rect,void *user) {
    struct terminal *t=user;
    if(t->view){all_dirty(t);return 1;}
    for(int r=rect.start_row;r<rect.end_row;r++)dirty_row(t,r);
    return 1;
}
static int move_cursor(VTermPos pos,VTermPos old,int visible,void *user) {
    struct terminal *t=user;t->visible=visible;dirty_row(t,pos.row);dirty_row(t,old.row);return 1;
}
static int property(VTermProp prop,VTermValue *val,void *user) {
    struct terminal *t=user;
    switch(prop) {
    case VTERM_PROP_CURSORVISIBLE:t->visible=val->boolean;break;
    case VTERM_PROP_CURSORBLINK:t->cursor_blink=val->boolean;break;
    case VTERM_PROP_CURSORSHAPE:t->cursor_shape=val->number;break;
    case VTERM_PROP_REVERSE:t->reverse=val->boolean;break;
    case VTERM_PROP_ALTSCREEN:t->alt=val->boolean;t->view=0;break;
    default:return 1;
    }
    all_dirty(t);return 1;
}
static int push_line(int cols,const VTermScreenCell *cells,void *user) {
    struct terminal *t=user;if(cols!=t->cols)return 0;
    int slot=(t->history_start+t->history_count)%SCROLLBACK_LINES;
    if(t->history_count==SCROLLBACK_LINES)t->history_start=(t->history_start+1)%SCROLLBACK_LINES;
    else t->history_count++;
    memcpy(t->history+(size_t)slot*cols,cells,cols*sizeof(*cells));
    if(t->view && t->view<t->history_count)t->view++;
    return 1;
}
static int clear_history(void *user) {
    struct terminal *t=user;t->history_start=t->history_count=t->view=0;all_dirty(t);return 1;
}
static void output(const char *data,size_t len,void *user) {
    struct terminal *t=user;if(t->output)t->output(data,len,t->user);
}
static const VTermScreenCallbacks callbacks={
    .damage=damage,.movecursor=move_cursor,.settermprop=property,
    .sb_pushline=push_line,.sb_clear=clear_history,
};
struct terminal *terminal_new(int rows,int cols,terminal_output emit,void *user) {
    if(rows<1 || cols<1 || rows>1024 || cols>1024)return NULL;
    struct terminal *t=calloc(1,sizeof(*t));if(!t)return NULL;
    t->rows=rows;t->cols=cols;t->visible=1;t->cursor_shape=VTERM_PROP_CURSORSHAPE_BLOCK;
    t->output=emit;t->user=user;
    t->history=calloc((size_t)SCROLLBACK_LINES*cols,sizeof(*t->history));
    t->dirty_rows=calloc(rows,1);t->cache=calloc(CACHE_SIZE,sizeof(*t->cache));
    t->vt=vterm_new(rows,cols);
    if(!t->history || !t->dirty_rows || !t->cache || !t->vt){terminal_free(t);return NULL;}
    vterm_set_utf8(t->vt,1);t->state=vterm_obtain_state(t->vt);t->screen=vterm_obtain_screen(t->vt);
    vterm_screen_set_callbacks(t->screen,&callbacks,t);
    vterm_screen_enable_altscreen(t->screen,1);
    vterm_screen_set_damage_merge(t->screen,VTERM_DAMAGE_ROW);
    vterm_output_set_callback(t->vt,output,t);
    VTermColor fg,bg;vterm_color_rgb(&fg,230,230,230);vterm_color_rgb(&bg,0,0,0);
    vterm_state_set_default_colors(t->state,&fg,&bg);
    vterm_state_set_bold_highbright(t->state,1);
    vterm_screen_reset(t->screen,1);vterm_screen_flush_damage(t->screen);all_dirty(t);
    return t;
}
void terminal_free(struct terminal *t) {
    if(!t)return;
    for(int i=0;i<4;i++)if(t->faces[i])FT_Done_Face(t->faces[i]);
    if(t->ft)FT_Done_FreeType(t->ft);
    if(t->vt)vterm_free(t->vt);
    free(t->cache);free(t->history);free(t->dirty_rows);free(t);
}
void terminal_feed(struct terminal *t,const char *data,size_t len) {
    vterm_input_write(t->vt,data,len);vterm_screen_flush_damage(t->screen);
}
void terminal_live(struct terminal *t) {if(t->view){t->view=0;all_dirty(t);}}
void terminal_key(struct terminal *t,VTermKey key,VTermModifier mod) {
    terminal_live(t);vterm_keyboard_key(t->vt,key,mod);
}
void terminal_char(struct terminal *t,uint32_t code,VTermModifier mod) {
    terminal_live(t);vterm_keyboard_unichar(t->vt,code,mod);
}
void terminal_scroll(struct terminal *t,int lines) {
    if(t->alt)return;
    t->view+=lines;
    if(t->view<0)t->view=0;
    if(t->view>t->history_count)t->view=t->history_count;
    all_dirty(t);
}
int terminal_load_fonts(struct terminal *t,const char *directory) {
    static const char *names[]={"DejaVuSansMono.ttf","DejaVuSansMono-Bold.ttf","DejaVuSansMono-Oblique.ttf","DejaVuSansMono-BoldOblique.ttf"};
    if(FT_Init_FreeType(&t->ft))return -1;
    for(int i=0;i<4;i++) {
        char path[1024];snprintf(path,sizeof(path),"%s/%s",directory,names[i]);
        if(FT_New_Face(t->ft,path,0,&t->faces[i]) || FT_Set_Pixel_Sizes(t->faces[i],0,CELL_H*20/24))return -1;
    }
    return 0;
}
static struct glyph *glyph(struct terminal *t,uint32_t code,unsigned style) {
    struct glyph *g=&t->cache[(code*7+style)%CACHE_SIZE];
    if(g->valid && g->code==code && g->style==style)return g;
    memset(g,0,sizeof(*g));g->valid=1;g->code=code;g->style=style;
    FT_Face face=t->faces[style];if(!face)return g;
    if(FT_Load_Char(face,code,FT_LOAD_RENDER|FT_LOAD_TARGET_NORMAL))return g;
    FT_GlyphSlot slot=face->glyph;
    FT_Bitmap *bitmap=&slot->bitmap;
    if(bitmap->pixel_mode!=FT_PIXEL_MODE_GRAY)return g;
    int base=CELL_H*19/24;
    for(unsigned y=0;y<bitmap->rows;y++)for(unsigned x=0;x<bitmap->width;x++) {
        int origin=slot->advance.x==0?CELL_W:0;
        int dx=origin+slot->bitmap_left+(int)x,dy=base-slot->bitmap_top+(int)y;
        int offset=bitmap->pitch>=0?(int)y*bitmap->pitch:((int)bitmap->rows-1-(int)y)*-bitmap->pitch;
        if(dx>=0 && dx<CELL_W*2 && dy>=0 && dy<CELL_H)g->alpha[dy][dx]=bitmap->buffer[offset+x];
    }
    return g;
}
static void get_cell(struct terminal *t,int row,int col,VTermScreenCell *c) {
    int combined=t->history_count-t->view+row;
    if(t->view && combined<t->history_count) {
        int slot=(t->history_start+combined)%SCROLLBACK_LINES;*c=t->history[(size_t)slot*t->cols+col];
    } else {
        int screenrow=t->view?combined-t->history_count:row;
        memset(c,0,sizeof(*c));vterm_screen_get_cell(t->screen,(VTermPos){screenrow,col},c);
    }
}
int terminal_draw(struct terminal *t,unsigned char *fb,size_t stride,unsigned bytes,
                   uint32_t (*pack)(unsigned,unsigned,unsigned),int blink_on) {
    VTermPos cursor;vterm_state_get_cursorpos(t->state,&cursor);
    if(blink_on!=t->blink_phase) {
        t->blink_phase=blink_on;
        /* Blink affects attributes in any row, not only the cursor. */
        all_dirty(t);
    }
    if(!t->dirty)return 0;
    for(int y=0;y<t->rows;y++) {
        if(!t->dirty_rows[y])continue;
        for(int x=0;x<t->cols;x++) {
            VTermScreenCell c;get_cell(t,y,x,&c);
            if(c.chars[0]==UINT32_MAX)continue; /* wide-character continuation */
            int width=c.width==2 && x+1<t->cols?CELL_W*2:CELL_W;
            VTermColor fg=c.fg,bg=c.bg;
            vterm_screen_convert_color_to_rgb(t->screen,&fg);vterm_screen_convert_color_to_rgb(t->screen,&bg);
            int reverse=c.attrs.reverse ^ t->reverse;
            int iscursor=!t->view && t->visible && (!t->cursor_blink || blink_on) && y==cursor.row && x==cursor.col;
            if(iscursor && t->cursor_shape==VTERM_PROP_CURSORSHAPE_BLOCK)reverse=!reverse;
            if(reverse){VTermColor tmp=fg;fg=bg;bg=tmp;}
            unsigned char alpha[CELL_H][CELL_W*2]={{0}};
            if(!c.attrs.conceal && (!c.attrs.blink || blink_on)) {
                unsigned style=(c.attrs.bold?1:0)|(c.attrs.italic?2:0);
                for(int n=0;n<VTERM_MAX_CHARS_PER_CELL && c.chars[n];n++) {
                    struct glyph *g=glyph(t,c.chars[n],style);
                    for(int gy=0;gy<CELL_H;gy++)for(int gx=0;gx<width;gx++)
                        if(g->alpha[gy][gx]>alpha[gy][gx])alpha[gy][gx]=g->alpha[gy][gx];
                }
                if(c.attrs.underline)memset(alpha[CELL_H-3],255,width);
                if(c.attrs.underline==VTERM_UNDERLINE_DOUBLE)memset(alpha[CELL_H-5],255,width);
                if(c.attrs.strike)memset(alpha[CELL_H/2],255,width);
            }
            if(iscursor && t->cursor_shape==VTERM_PROP_CURSORSHAPE_UNDERLINE)memset(alpha[CELL_H-2],255,width);
            if(iscursor && t->cursor_shape==VTERM_PROP_CURSORSHAPE_BAR_LEFT)
                for(int gy=0;gy<CELL_H;gy++)alpha[gy][0]=255;
            for(int gy=0;gy<CELL_H;gy++)for(int gx=0;gx<width;gx++) {
                unsigned a=alpha[gy][gx];
                unsigned r=(fg.rgb.red*a+bg.rgb.red*(255-a))/255;
                unsigned g=(fg.rgb.green*a+bg.rgb.green*(255-a))/255;
                unsigned b=(fg.rgb.blue*a+bg.rgb.blue*(255-a))/255;
                uint32_t p=pack(r,g,b);
                memcpy(fb+((size_t)y*CELL_H+gy)*stride+((size_t)x*CELL_W+gx)*bytes,&p,bytes);
            }
        }
        t->dirty_rows[y]=0;
    }
    t->dirty=0;return 1;
}
void terminal_label(struct terminal *t,unsigned char *fb,size_t stride,unsigned bytes,
                    uint32_t (*pack)(unsigned,unsigned,unsigned),const char *text,
                    const unsigned char fg[3],const unsigned char bg[3]) {
    const unsigned char *s=(const unsigned char *)text;
    for(size_t col=0;*s;col++) {
        uint32_t code=*s++;
        if((code&0xf0)==0xe0 && s[0] && s[1]){code=(code&15)<<12|(s[0]&63)<<6|(s[1]&63);s+=2;}
        struct glyph *g=glyph(t,code,0);
        for(int y=0;y<CELL_H;y++)for(int x=0;x<CELL_W;x++) {
            unsigned a=g->alpha[y][x],c[3];
            for(int i=0;i<3;i++)c[i]=(fg[i]*a+bg[i]*(255-a))/255;
            uint32_t p=pack(c[0],c[1],c[2]);memcpy(fb+(size_t)y*stride+(col*CELL_W+x)*bytes,&p,bytes);
        }
    }
}
struct capture {char data[256];size_t len;};
static void capture(const char *data,size_t len,void *user) {
    struct capture *c=user;
    if(c->len+len<sizeof(c->data)){memcpy(c->data+c->len,data,len);c->len+=len;c->data[c->len]=0;}
}
static void text(struct terminal *t,const char *s){terminal_feed(t,s,strlen(s));}
static VTermScreenCell cell(struct terminal *t,int y,int x){VTermScreenCell c;get_cell(t,y,x,&c);return c;}
static uint32_t test_pack(unsigned r,unsigned g,unsigned b){return r<<16|g<<8|b;}
int terminal_test(void) {
    struct capture out={0};struct terminal *t=terminal_new(5,20,capture,&out);assert(t);
    text(t,"abc\rZ\033[2;3H!");assert(cell(t,0,0).chars[0]=='Z' && cell(t,1,2).chars[0]=='!');
    text(t,"\033[2J\033[H\033[38;5;196;48;2;1;2;3;1;3;4mA");
    VTermScreenCell c=cell(t,0,0);assert(c.attrs.bold && c.attrs.italic && c.attrs.underline && c.fg.indexed.idx==196);
    assert(c.bg.rgb.red==1 && c.bg.rgb.green==2 && c.bg.rgb.blue==3);
    text(t,"\033[0m\033[?1049hALT\033[?1049l");assert(cell(t,0,0).chars[0]=='A');
    text(t,"\033[3;7H\033[6n");assert(strstr(out.data,"\033[3;7R"));out=(struct capture){0};
    text(t,"\033[?1h");terminal_key(t,VTERM_KEY_UP,VTERM_MOD_NONE);assert(!strcmp(out.data,"\033OA"));
    out=(struct capture){0};terminal_char(t,'c',VTERM_MOD_CTRL);assert(out.len==1 && out.data[0]==3);
    text(t,"\033c");text(t,"12345678901234567890\r\nZ");assert(cell(t,1,0).chars[0]=='Z');
    text(t,"\033[2J\033[Habc\033[2G\033[P");assert(cell(t,0,1).chars[0]=='c');
    text(t,"\033[2G\033[@Z");assert(cell(t,0,1).chars[0]=='Z' && cell(t,0,2).chars[0]=='c');
    text(t,"\033c");text(t,"one\r\ntwo\r\nthree\r\nfour\r\nfive\r\nsix");assert(t->history_count==1);
    terminal_scroll(t,1);assert(cell(t,0,0).chars[0]=='o');terminal_live(t);assert(cell(t,0,0).chars[0]=='t');
    text(t,"\033[2;4r\033[4;1H\n");assert(t->history_count==1); /* region scroll is not scrollback */
    text(t,"\033c\033[H\342\224\200\303\251");assert(cell(t,0,0).chars[0]==0x2500 && cell(t,0,1).chars[0]==0xe9);
    text(t,"\033c\033[?25l\033[48;2;10;20;30m \033[0m");
    size_t stride=20*CELL_W*4+16,sz=5*CELL_H*stride;
    unsigned char *pixels=malloc(sz+16);assert(pixels);memset(pixels,0xa5,sz+16);
    terminal_draw(t,pixels,stride,4,test_pack,1);
    uint32_t p;memcpy(&p,pixels,4);assert(p==0x0a141e);
    for(size_t i=sz;i<sz+16;i++)assert(pixels[i]==0xa5);
    for(int y=0;y<5*CELL_H;y++)for(size_t x=20*CELL_W*4;x<stride;x++)assert(pixels[y*stride+x]==0xa5);
    free(pixels);
    text(t,"\033[?25l");assert(!t->visible);
    text(t,"\033[?25h");assert(t->visible);
    text(t,"\033[2J\033[He\314\201");c=cell(t,0,0);assert(c.chars[0]=='e' && c.chars[1]==0x301);
    text(t,"\033[r");
    for(int i=0;i<SCROLLBACK_LINES+10;i++)text(t,"bounded\r\n");
    assert(t->history_count==SCROLLBACK_LINES);
    terminal_scroll(t,INT_MAX/2);assert(t->view==SCROLLBACK_LINES);
    terminal_char(t,'x',VTERM_MOD_NONE);assert(t->view==0);
    terminal_free(t);
    puts("libvterm: ANSI, color/styles, alternate screen, replies, application keys, wrap, editing, scrollback, UTF-8, framebuffer bounds passed");return 0;
}
