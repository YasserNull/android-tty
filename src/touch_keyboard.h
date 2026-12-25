/* On-screen keyboard: layout, touch handling and drawing for the framebuffer terminal. */
#ifndef TOUCH_KEYBOARD_H
#define TOUCH_KEYBOARD_H
#include <stddef.h>
#include <stdint.h>
#include "terminal.h"
#define TOUCH_SLOTS 10
enum touch_phase {TOUCH_UP,TOUCH_DOWN,TOUCH_MOVE};
typedef void (*touch_emit)(unsigned code,int shift,int ctrl,int alt);
typedef void (*touch_scroll)(int lines);
unsigned touch_keyboard_height(unsigned width,unsigned height);
void touch_keyboard_init(unsigned x,unsigned y,unsigned width,unsigned height,touch_emit emit,touch_scroll scroll);
void touch_keyboard_event(int slot,enum touch_phase phase,int x,int y,uint64_t now);
void touch_keyboard_release(void);
int touch_keyboard_tick(uint64_t now);
int touch_keyboard_draw(struct terminal *t,unsigned char *fb,size_t stride,unsigned bytes,
                        uint32_t (*pack)(unsigned,unsigned,unsigned));
int touch_keyboard_test(void);
#endif
