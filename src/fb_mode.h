/* Select the framebuffer mode and submit frames the way the SM-N770F display driver requires. */
#ifndef FB_MODE_H
#define FB_MODE_H
#include <linux/fb.h>
#include <sys/ioctl.h>
static int fb_mode_select(int fd,struct fb_var_screeninfo *var,struct fb_fix_screeninfo *fix) {
    if(ioctl(fd,FBIOGET_VSCREENINFO,var)<0)return -1;
    var->xoffset=0;var->yoffset=0;var->activate=FB_ACTIVATE_NOW|FB_ACTIVATE_FORCE;
    if(ioctl(fd,FBIOPUT_VSCREENINFO,var)<0)perror("display mode set");
    if(ioctl(fd,FBIOGET_VSCREENINFO,var)<0 || ioctl(fd,FBIOGET_FSCREENINFO,fix)<0)return -1;
    return 0;
}
static int fb_mode_push(int fd,const struct fb_var_screeninfo *var) {
    struct fb_var_screeninfo request=*var;request.activate=FB_ACTIVATE_NOW|FB_ACTIVATE_FORCE;
    if(ioctl(fd,FBIOPUT_VSCREENINFO,&request)==0)return 0;
    request=*var;request.activate=FB_ACTIVATE_NOW;
    return ioctl(fd,FBIOPAN_DISPLAY,&request)<0?-1:0;
}
#endif
