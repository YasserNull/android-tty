#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static uint32_t channel(unsigned c, struct fb_bitfield f) {
    return f.length ? ((c * ((1u << f.length)-1) + 127) / 255) << f.offset : 0;
}
static uint32_t pixel(unsigned r,unsigned g,unsigned b,struct fb_var_screeninfo *v) {
    return channel(r,v->red)|channel(g,v->green)|channel(b,v->blue)|channel(255,v->transp);
}
static int field_ok(struct fb_bitfield f,unsigned bits) {
    return f.length<=8 && f.offset<=bits && f.length<=bits-f.offset && !f.msb_right;
}
static void pause_second(void) {
    struct timespec t={1,0}; while(nanosleep(&t,&t)<0 && errno==EINTR) {}
}
static int display(void) {
    unsigned maj,min; FILE *f=NULL;
    for(int i=0;i<8;i++) {
        f=fopen("/sys/class/graphics/fb0/dev","r");
        if(f) break;
        pause_second();
    }
    if(!f) { perror("fb0 sysfs unavailable"); return 1; }
    int n=fscanf(f,"%u:%u",&maj,&min); fclose(f);
    if(n!=2) return 2;
    if(mknod("/dev/test-fb",S_IFCHR|0600,makedev(maj,min))<0) return 3;
    int fd=open("/dev/test-fb",O_RDWR);
    struct fb_var_screeninfo v; struct fb_fix_screeninfo s;
    if(fd<0 || ioctl(fd,FBIOGET_VSCREENINFO,&v)<0 || ioctl(fd,FBIOGET_FSCREENINFO,&s)<0) {
        perror("framebuffer probe"); return 4;
    }
    unsigned bytes=v.bits_per_pixel/8;
    if((bytes!=2 && bytes!=3 && bytes!=4) || v.bits_per_pixel!=bytes*8 ||
       s.type!=FB_TYPE_PACKED_PIXELS || s.visual!=FB_VISUAL_TRUECOLOR || v.nonstd || v.grayscale ||
       !v.xres || !v.yres || !v.red.length || !v.green.length || !v.blue.length ||
       !field_ok(v.red,v.bits_per_pixel)||!field_ok(v.green,v.bits_per_pixel)||
       !field_ok(v.blue,v.bits_per_pixel)||!field_ok(v.transp,v.bits_per_pixel)||
       ((uint64_t)v.xoffset+v.xres)*bytes>s.line_length ||
       ((uint64_t)v.yoffset+v.yres)*s.line_length>s.smem_len) {
        fprintf(stderr,"unsupported framebuffer geometry/format\n"); return 5;
    }
    unsigned char *mem=mmap(NULL,s.smem_len,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);
    if(mem==MAP_FAILED) return 6;
    fprintf(stderr,"fb: %ux%u %u bpp stride %u offset %u,%u\n",v.xres,v.yres,v.bits_per_pixel,s.line_length,v.xoffset,v.yoffset);
    if(ioctl(fd,FBIOBLANK,FB_BLANK_UNBLANK)<0) perror("unblank");
    f=fopen("/sys/class/leds/lcd-backlight/brightness","w");
    if(f) { fputs("128\n",f); fclose(f); }
    unsigned colors[5][3]={{255,0,0},{0,255,0},{0,0,255},{255,255,255},{0,0,0}};
    for(unsigned c=0;c<5;c++) {
        uint32_t p=pixel(colors[c][0],colors[c][1],colors[c][2],&v);
        for(unsigned y=0;y<v.yres;y++) for(unsigned x=0;x<v.xres;x++)
            memcpy(mem+((size_t)y+v.yoffset)*s.line_length+((size_t)x+v.xoffset)*bytes,&p,bytes);
        v.activate=FB_ACTIVATE_VBL;
        if(ioctl(fd,FBIOPAN_DISPLAY,&v)<0) perror("pan display (visibility unconfirmed)");
        pause_second();
    }
    munmap(mem,s.smem_len); close(fd); return 0;
}
int main(int argc,char **argv) {
    if(argc==2 && !strcmp(argv[1],"--self-test")) {
        struct fb_var_screeninfo v={.red={11,5,0},.green={5,6,0},.blue={0,5,0}};
        if(pixel(255,0,0,&v)!=0xf800 || pixel(0,255,0,&v)!=0x7e0 || pixel(0,0,255,&v)!=31) return 1;
        v.red=(struct fb_bitfield){0,8,0}; v.green=(struct fb_bitfield){8,8,0};
        v.blue=(struct fb_bitfield){16,8,0}; v.transp=(struct fb_bitfield){24,8,0};
        if(pixel(255,0,0,&v)!=0xff0000ff || field_ok((struct fb_bitfield){31,8,0},32)) return 1;
        puts("RGB565 / RGBA8888 pixel tests passed"); return 0;
    }
    if(getpid()!=1) { fputs("Refusing normal execution outside PID 1\n",stderr); return 2; }
    mount("proc","/proc","proc",0,NULL); mount("sysfs","/sys","sysfs",0,NULL);
    mount("tmpfs","/dev","tmpfs",MS_NOSUID,"mode=0755");
    mknod("/dev/kmsg",S_IFCHR|0600,makedev(1,11));
    int log=open("/dev/kmsg",O_WRONLY); if(log>=0) { dup2(log,2); close(log); }
    pid_t child=fork();
    if(child==0) _exit(display());
    if(child>0) {
        int status=0, finished=0;
        for(int i=0;i<20;i++) {
            if(waitpid(child,&status,WNOHANG)==child) { fprintf(stderr,"screen-test status=%d\n",status); finished=1; break; }
            pause_second();
        }
        if(!finished) kill(child,SIGKILL);
    }
    fprintf(stderr,"screen-test: requesting power-off\n");
    sync(); reboot(RB_POWER_OFF);
    perror("power-off failed");
    for(;;) pause();
}
