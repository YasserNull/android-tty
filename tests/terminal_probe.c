/* Host-only introspection of the same terminal implementation used by PID 1. */
#include "../src/terminal.c"
struct probe {struct terminal *term;struct capture replies;};
struct probe *probe_new(int rows,int cols,const char *fonts) {
    struct probe *p=calloc(1,sizeof(*p));if(!p)return NULL;
    p->term=terminal_new(rows,cols,capture,&p->replies);
    if(!p->term || terminal_load_fonts(p->term,fonts)<0){terminal_free(p->term);free(p);return NULL;}
    return p;
}
void probe_free(struct probe *p){terminal_free(p->term);free(p);}
void probe_feed(struct probe *p,const char *s,size_t n){terminal_feed(p->term,s,n);}
size_t probe_reply(struct probe *p,char *out) {
    size_t n=p->replies.len;memcpy(out,p->replies.data,n);p->replies=(struct capture){0};return n;
}
size_t probe_text(struct probe *p,char *out,size_t len) {
    struct terminal *t=p->term;return vterm_screen_get_text(t->screen,out,len,(VTermRect){0,t->rows,0,t->cols});
}
void probe_key(struct probe *p,int key,int mods){terminal_key(p->term,key,mods);}
void probe_char(struct probe *p,unsigned code,int mods){terminal_char(p->term,code,mods);}
void probe_render(struct probe *p,unsigned char *out) {
    all_dirty(p->term);terminal_draw(p->term,out,p->term->cols*CELL_W*4,4,test_pack,1);
}
int probe_history(struct probe *p){return p->term->history_count;}
