/* Check the terminal framebuffer sequence against a model of the SM-N770F display driver. */
#include <assert.h>
#include <errno.h>
#include <linux/fb.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
static struct fb_var_screeninfo current;
static unsigned visual,frames;
static int powered,refuse;
static int model(int fd,unsigned long request,void *argument) {
    (void)fd;struct fb_var_screeninfo *var=argument;struct fb_fix_screeninfo *fix=argument;
    switch(request) {
    case FBIOGET_VSCREENINFO:*var=current;return 0;
    case FBIOGET_FSCREENINFO:
        memset(fix,0,sizeof(*fix));fix->smem_len=20738048;fix->line_length=4320;fix->visual=visual;return 0;
    case FBIOPUT_VSCREENINFO:
        if(refuse){errno=EINVAL;return -1;}
        if(!(var->activate&FB_ACTIVATE_FORCE) && !memcmp(var,&current,sizeof(current)))return 0;
        current=*var;visual=FB_VISUAL_TRUECOLOR;
        frames+=powered;return 0;
    case FBIOPAN_DISPLAY:frames+=powered;return 0;
    }
    return -1;
}
#define ioctl model
#include "../src/fb_mode.h"
int main(void) {
    struct fb_var_screeninfo var;struct fb_fix_screeninfo fix;
    current.xres=current.xres_virtual=1080;current.yres=2400;current.yres_virtual=4800;current.bits_per_pixel=32;
    var=current;assert(!ioctl(0,FBIOPUT_VSCREENINFO,&var) && visual==0);
    assert(!fb_mode_select(0,&var,&fix) && fix.visual==FB_VISUAL_TRUECOLOR && fix.line_length==4320);
    assert(!fb_mode_push(0,&var) && frames==0);
    powered=1;
    for(unsigned shown=1;shown<4;shown++)assert(!fb_mode_push(0,&var) && frames==shown);
    refuse=1;visual=0;
    assert(!fb_mode_select(0,&var,&fix) && !fb_mode_push(0,&var) && frames==4);
    puts("framebuffer mode sequence passed");
    return 0;
}
