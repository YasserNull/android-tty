#ifndef RECOVERY_TERMINAL_H
#define RECOVERY_TERMINAL_H
#include <stddef.h>
#include <stdint.h>
#include <vterm.h>
#ifndef CELL_W
#define CELL_W 12
#endif
#ifndef CELL_H
#define CELL_H 24
#endif
#define SCROLLBACK_LINES 2000
struct terminal;
typedef void (*terminal_output)(const char *,size_t,void *);
struct terminal *terminal_new(int rows,int cols,terminal_output output,void *user);
void terminal_free(struct terminal *t);
void terminal_feed(struct terminal *t,const char *data,size_t len);
void terminal_key(struct terminal *t,VTermKey key,VTermModifier mod);
void terminal_char(struct terminal *t,uint32_t code,VTermModifier mod);
void terminal_scroll(struct terminal *t,int lines);
void terminal_live(struct terminal *t);
int terminal_load_fonts(struct terminal *t,const char *directory);
/* framebuffer must cover cols*CELL_W by rows*CELL_H. */
int terminal_draw(struct terminal *t,unsigned char *fb,size_t stride,unsigned bytes,
                   uint32_t (*pack)(unsigned,unsigned,unsigned),int blink_on);
void terminal_label(struct terminal *t,unsigned char *fb,size_t stride,unsigned bytes,
                    uint32_t (*pack)(unsigned,unsigned,unsigned),const char *text,
                    const unsigned char fg[3],const unsigned char bg[3]);
int terminal_test(void);
#endif
