#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <linux/fb.h>
#include <linux/input.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include "fb_mode.h"
#include "terminal.h"
#include "touch_keyboard.h"
#define MAX_KEYS 32
#ifndef TOP_INSET
#define TOP_INSET 0
#endif
#ifndef BOTTOM_INSET
#define BOTTOM_INSET 0
#endif
#define TTY_ROOT "/dualboot/tty"
#define note(...) fprintf(stderr,"<12>dualboot: tty: " __VA_ARGS__)
static unsigned cols,rows;
static struct terminal *terminal;
static struct fb_var_screeninfo vi;
static struct fb_fix_screeninfo fi;
static unsigned char *fb;
static int fbfd;
static unsigned bytes;
static char pending[65536];
static size_t pending_len;
static int supervised;
static uint64_t heartbeat_sequence;
static unsigned char *screen;
static uint64_t now_ms(void) {struct timespec ts;clock_gettime(CLOCK_MONOTONIC,&ts);return (uint64_t)ts.tv_sec*1000+ts.tv_nsec/1000000;}
static int heartbeat(int ready) {
    unsigned char packet[9];packet[0]=ready?'R':'H';heartbeat_sequence++;
    for(unsigned i=0;i<8;i++)packet[i+1]=(unsigned char)(heartbeat_sequence>>(i*8));
    if(send(3,packet,sizeof(packet),MSG_DONTWAIT|MSG_NOSIGNAL)==sizeof(packet))return 0;
    return errno==EAGAIN && !ready?0:-1;
}
static uint32_t component(unsigned c,struct fb_bitfield f) {
    return f.length ? ((c*((1u<<f.length)-1)+127)/255)<<f.offset : 0;
}
static uint32_t pack(unsigned r,unsigned g,unsigned b) {
    return component(r,vi.red)|component(g,vi.green)|component(b,vi.blue)|component(255,vi.transp);
}
static void pty_output(const char *data,size_t len,void *user) {
    (void)user;
    if(len>sizeof(pending)-pending_len){fputs("terminal input queue full\n",stderr);return;}
    memcpy(pending+pending_len,data,len);pending_len+=len;
}
static void message(const char *s) {terminal_feed(terminal,s,strlen(s));}
static void draw(void) {
    struct timespec ts;clock_gettime(CLOCK_MONOTONIC,&ts);
    int phase=ts.tv_nsec<500000000;
    int changed=terminal_draw(terminal,screen+(size_t)(supervised?TOP_INSET:0)*fi.line_length,fi.line_length,bytes,pack,phase);
    if(supervised)changed|=touch_keyboard_draw(terminal,screen,fi.line_length,bytes,pack);
    if(changed)fb_mode_push(fbfd,&vi);
}
static int field_ok(struct fb_bitfield f) {return f.length<=8 && f.offset<=vi.bits_per_pixel && f.length<=vi.bits_per_pixel-f.offset && !f.msb_right;}
static int node_from_sys(const char *path,const char *node) {
    unsigned a,b;FILE *f=fopen(path,"r");if(!f)return -1;
    int n=fscanf(f,"%u:%u",&a,&b);fclose(f);if(n!=2)return -1;
    struct stat st;
    if(!stat(node,&st))return S_ISCHR(st.st_mode) && st.st_rdev==makedev(a,b)?0:-1;
    if(supervised)return -1;
    if(mknod(node,S_IFCHR|0600,makedev(a,b))<0 && errno!=EEXIST)return -1;
    return 0;
}
static void touch_key(unsigned code,int shift,int ctrl,int alt);
static void touch_history(int lines);
static int setup_display(void) {
    if(supervised) {
        if(node_from_sys("/sys/class/graphics/fb0/dev","/dev/graphics/fb0")){note("fb0 node mismatch\n");return -1;}
        fbfd=open("/dev/graphics/fb0",O_RDWR|O_CLOEXEC);
    } else {
    for(int i=0;i<10;i++) {
        if(!node_from_sys("/sys/class/graphics/fb0/dev","/dev/fb0"))break;
        sleep(1);
    }
    fbfd=open("/dev/fb0",O_RDWR|O_CLOEXEC);
    }
    if(fbfd<0 || fb_mode_select(fbfd,&vi,&fi)){note("framebuffer open or mode: %s\n",strerror(errno));return -1;}
    bytes=vi.bits_per_pixel/8;
    if(bytes<2 || bytes>4 || vi.bits_per_pixel!=bytes*8 || fi.type!=FB_TYPE_PACKED_PIXELS ||
       vi.nonstd || vi.grayscale || !vi.red.length || !vi.green.length || !vi.blue.length ||
       !field_ok(vi.red)||!field_ok(vi.green)||!field_ok(vi.blue)||!field_ok(vi.transp)||
       vi.xres<CELL_W*10 || vi.yres<CELL_H*3 || vi.xres>8192 || vi.yres>8192 ||
       ((uint64_t)vi.xoffset+vi.xres)*bytes>fi.line_length || ((uint64_t)vi.yoffset+vi.yres)*fi.line_length>fi.smem_len){note("unsupported framebuffer layout\n");return -1;}
    fb=mmap(NULL,fi.smem_len,PROT_READ|PROT_WRITE,MAP_SHARED,fbfd,0);if(fb==MAP_FAILED){note("framebuffer map: %s\n",strerror(errno));return -1;}
    screen=fb+(size_t)vi.yoffset*fi.line_length+(size_t)vi.xoffset*bytes;
    cols=vi.xres/CELL_W;rows=vi.yres/CELL_H;
    if(supervised) {
        unsigned keys=touch_keyboard_height(vi.xres,vi.yres),used=TOP_INSET+keys+BOTTOM_INSET;
        if(used+CELL_H*3>vi.yres){note("screen too small\n");return -1;}
        rows=(vi.yres-used)/CELL_H;touch_keyboard_init(0,vi.yres-BOTTOM_INSET-keys,vi.xres,keys,touch_key,touch_history);
    }
    terminal=terminal_new(rows,cols,pty_output,NULL);if(!terminal)return -1;
    if(terminal_load_fonts(terminal,supervised?TTY_ROOT "/usr/share/console-fonts":"/usr/share/console-fonts")<0){note("fonts unavailable\n");return -1;}
    /* Clear the visible margins as well as the character grid. */
    for(unsigned y=0;y<vi.yres;y++) memset(fb+((size_t)vi.yoffset+y)*fi.line_length+(size_t)vi.xoffset*bytes,0,vi.xres*bytes);
    ioctl(fbfd,FBIOBLANK,FB_BLANK_UNBLANK);
    if(!supervised){FILE *f=fopen("/sys/class/leds/lcd-backlight/brightness","w");if(f){fputs("128\n",f);fclose(f);}}
    return 0;
}
static const char lower[128]={
 [KEY_A]='a',[KEY_B]='b',[KEY_C]='c',[KEY_D]='d',[KEY_E]='e',[KEY_F]='f',[KEY_G]='g',
 [KEY_H]='h',[KEY_I]='i',[KEY_J]='j',[KEY_K]='k',[KEY_L]='l',[KEY_M]='m',[KEY_N]='n',
 [KEY_O]='o',[KEY_P]='p',[KEY_Q]='q',[KEY_R]='r',[KEY_S]='s',[KEY_T]='t',[KEY_U]='u',
 [KEY_V]='v',[KEY_W]='w',[KEY_X]='x',[KEY_Y]='y',[KEY_Z]='z',
 [KEY_1]='1',[KEY_2]='2',[KEY_3]='3',[KEY_4]='4',[KEY_5]='5',[KEY_6]='6',[KEY_7]='7',
 [KEY_8]='8',[KEY_9]='9',[KEY_0]='0',[KEY_MINUS]='-',[KEY_EQUAL]='=',[KEY_LEFTBRACE]='[',
 [KEY_RIGHTBRACE]=']',[KEY_BACKSLASH]='\\',[KEY_SEMICOLON]=';',[KEY_APOSTROPHE]='\'',
 [KEY_GRAVE]='`',[KEY_COMMA]=',',[KEY_DOT]='.',[KEY_SLASH]='/',[KEY_SPACE]=' ',
 [KEY_ENTER]='\r',[KEY_BACKSPACE]=127,[KEY_TAB]='\t',[KEY_ESC]=27
};
static void send_key(unsigned code,int shift,int ctrl,int alt,int caps) {
    VTermModifier mod=(ctrl?VTERM_MOD_CTRL:0)|(alt?VTERM_MOD_ALT:0);
    VTermKey key=VTERM_KEY_NONE;
    switch(code) {
    case KEY_ENTER:key=VTERM_KEY_ENTER;break;case KEY_TAB:key=VTERM_KEY_TAB;break;
    case KEY_BACKSPACE:key=VTERM_KEY_BACKSPACE;break;case KEY_ESC:key=VTERM_KEY_ESCAPE;break;
    case KEY_UP:key=VTERM_KEY_UP;break;case KEY_DOWN:key=VTERM_KEY_DOWN;break;
    case KEY_LEFT:key=VTERM_KEY_LEFT;break;case KEY_RIGHT:key=VTERM_KEY_RIGHT;break;
    case KEY_HOME:key=VTERM_KEY_HOME;break;case KEY_END:key=VTERM_KEY_END;break;
    case KEY_INSERT:key=VTERM_KEY_INS;break;case KEY_DELETE:key=VTERM_KEY_DEL;break;
    case KEY_PAGEUP:key=VTERM_KEY_PAGEUP;break;case KEY_PAGEDOWN:key=VTERM_KEY_PAGEDOWN;break;
    case KEY_F1:case KEY_F2:case KEY_F3:case KEY_F4:case KEY_F5:case KEY_F6:
    case KEY_F7:case KEY_F8:case KEY_F9:case KEY_F10:key=VTERM_KEY_FUNCTION(code-KEY_F1+1);break;
    case KEY_KP0:key=VTERM_KEY_KP_0;break;case KEY_KP1:key=VTERM_KEY_KP_1;break;
    case KEY_KP2:key=VTERM_KEY_KP_2;break;case KEY_KP3:key=VTERM_KEY_KP_3;break;
    case KEY_KP4:key=VTERM_KEY_KP_4;break;case KEY_KP5:key=VTERM_KEY_KP_5;break;
    case KEY_KP6:key=VTERM_KEY_KP_6;break;case KEY_KP7:key=VTERM_KEY_KP_7;break;
    case KEY_KP8:key=VTERM_KEY_KP_8;break;case KEY_KP9:key=VTERM_KEY_KP_9;break;
    case KEY_KPPLUS:key=VTERM_KEY_KP_PLUS;break;case KEY_KPMINUS:key=VTERM_KEY_KP_MINUS;break;
    case KEY_KPASTERISK:key=VTERM_KEY_KP_MULT;break;case KEY_KPSLASH:key=VTERM_KEY_KP_DIVIDE;break;
    case KEY_KPDOT:key=VTERM_KEY_KP_PERIOD;break;case KEY_KPENTER:key=VTERM_KEY_KP_ENTER;break;
    case KEY_F11:key=VTERM_KEY_FUNCTION(11);break;case KEY_F12:key=VTERM_KEY_FUNCTION(12);break;
    }
    if(shift && (code==KEY_PAGEUP || code==KEY_PAGEDOWN)) {
        terminal_scroll(terminal,code==KEY_PAGEUP?(int)rows-1:1-(int)rows);draw();return;
    }
    if(key!=VTERM_KEY_NONE){terminal_key(terminal,key,mod|(shift?VTERM_MOD_SHIFT:0));return;}
    char c=code<128?lower[code]:0;if(!c)return;
    if(c>='a' && c<='z'){if(!!shift!=!!caps)c-=32;}
    else if(shift) {
        const char *plain="1234567890-=[]\\;'`,./";
        const char *upper="!@#$%^&*()_+{}|:\"~<>?";
        const char *p=strchr(plain,c);if(p)c=upper[p-plain];
    }
    terminal_char(terminal,(unsigned char)c,mod);
}
static void touch_key(unsigned code,int shift,int ctrl,int alt) {send_key(code,shift,ctrl,alt,0);}
static void touch_history(int lines) {terminal_scroll(terminal,lines);}
struct contact {int active,fresh,moved,x,y;};
struct keyboard {
    int fd,touch,slot,dropped;char path[128];unsigned char down[KEY_MAX+1];int caps;
    struct input_absinfo axes[2];struct contact contacts[TOUCH_SLOTS];
};
static struct keyboard keyboards[MAX_KEYS];
static int key_count;
static char ignored[64][128];
static int ignored_count;
#define HAS(bits,n) ((bits)[(n)/8]&(1<<((n)%8)))
static int touch_device(int fd,struct keyboard *k) {
    unsigned char abs[(ABS_MAX+8)/8]={0},props[(INPUT_PROP_MAX+8)/8]={0};
    if(ioctl(fd,EVIOCGBIT(EV_ABS,sizeof(abs)),abs)<0 || ioctl(fd,EVIOCGPROP(sizeof(props)),props)<0)return 0;
    if(!HAS(props,INPUT_PROP_DIRECT) || !HAS(abs,ABS_MT_SLOT) || !HAS(abs,ABS_MT_TRACKING_ID) || !HAS(abs,ABS_MT_POSITION_X) || !HAS(abs,ABS_MT_POSITION_Y))return 0;
    if(ioctl(fd,EVIOCGABS(ABS_MT_POSITION_X),&k->axes[0])<0 || ioctl(fd,EVIOCGABS(ABS_MT_POSITION_Y),&k->axes[1])<0)return 0;
    if(k->axes[0].maximum<=k->axes[0].minimum || k->axes[1].maximum<=k->axes[1].minimum)return 0;
    struct input_absinfo slot;if(ioctl(fd,EVIOCGABS(ABS_MT_SLOT),&slot)==0)k->slot=slot.value;
    return 1;
}
static void scan_keys(void) {
    glob_t paths={0};
    if(glob("/sys/class/input/event*/dev",0,NULL,&paths))return;
    for(int n=ignored_count-1;n>=0;n--)if(access(ignored[n],F_OK)<0)memmove(ignored[n],ignored[--ignored_count],sizeof(ignored[n]));
    for(size_t i=0;i<paths.gl_pathc && key_count<MAX_KEYS;i++) {
        char name[128];const char *start=strstr(paths.gl_pathv[i],"/event");if(!start)continue;
        snprintf(name,sizeof(name),"/dev/input/%.*s",(int)(strrchr(start,'/')-start-1),start+1);
        int known=0;for(int k=0;k<key_count;k++)if(!strcmp(keyboards[k].path,name))known=1;
        for(int n=0;n<ignored_count;n++)if(!strcmp(ignored[n],name))known=1;
        if(known || node_from_sys(paths.gl_pathv[i],name))continue;
        int fd=open(name,O_RDONLY|O_NONBLOCK|O_CLOEXEC);if(fd<0)continue;
        struct keyboard *k=&keyboards[key_count];memset(k,0,sizeof(*k));
        unsigned char bits[(KEY_MAX+8)/8]={0};
        int keys=ioctl(fd,EVIOCGBIT(EV_KEY,sizeof(bits)),bits)>=0 && HAS(bits,KEY_A) && HAS(bits,KEY_ENTER);
        if(!keys && !(supervised && touch_device(fd,k))) {
            close(fd);if(ignored_count<64)strcpy(ignored[ignored_count++],name);
            continue;
        }
        key_count++;k->fd=fd;k->touch=!keys;snprintf(k->path,sizeof(k->path),"%s",name);
        note("%s: %s\n",keys?"keyboard":"touchscreen",name);
    }
    globfree(&paths);
}
static int scaled(int value,const struct input_absinfo *axis,unsigned pixels) {
    if(value<axis->minimum)value=axis->minimum;
    if(value>axis->maximum)value=axis->maximum;
    return (int)((int64_t)(value-axis->minimum)*(pixels-1)/(axis->maximum-axis->minimum));
}
static void send_touch(struct keyboard *k,const struct input_event *ev) {
    if(ev->type==EV_SYN && ev->code==SYN_REPORT) {
        for(int i=0;i<TOUCH_SLOTS;i++) {
            struct contact *c=&k->contacts[i];if(!c->active || !(c->fresh || c->moved))continue;
            touch_keyboard_event(i,c->fresh?TOUCH_DOWN:TOUCH_MOVE,scaled(c->x,&k->axes[0],vi.xres),scaled(c->y,&k->axes[1],vi.yres),now_ms());
            c->fresh=c->moved=0;
        }
        return;
    }
    if(ev->type!=EV_ABS)return;
    if(ev->code==ABS_MT_SLOT){k->slot=ev->value;return;}
    if(k->slot<0 || k->slot>=TOUCH_SLOTS)return;
    struct contact *c=&k->contacts[k->slot];
    if(ev->code==ABS_MT_TRACKING_ID) {
        if(c->active && !c->fresh)touch_keyboard_event(k->slot,TOUCH_UP,0,0,now_ms());
        c->active=c->fresh=ev->value>=0;c->moved=0;
    } else if(ev->code==ABS_MT_POSITION_X){c->x=ev->value;c->moved=1;}
    else if(ev->code==ABS_MT_POSITION_Y){c->y=ev->value;c->moved=1;}
}
static void send_input(struct keyboard *k) {
    struct input_event ev;
    while(read(k->fd,&ev,sizeof(ev))==sizeof(ev)) {
        if(ev.type==EV_SYN && ev.code==SYN_DROPPED) {
            memset(k->down,0,sizeof(k->down));memset(k->contacts,0,sizeof(k->contacts));
            if(k->touch)touch_keyboard_release();
            k->dropped=1;continue;
        }
        if(k->dropped) {
            if(ev.type==EV_SYN && ev.code==SYN_REPORT) {
                struct input_absinfo slot;if(k->touch && ioctl(k->fd,EVIOCGABS(ABS_MT_SLOT),&slot)==0)k->slot=slot.value;
                k->dropped=0;
            }
            continue;
        }
        if(k->touch){send_touch(k,&ev);continue;}
        if(ev.type!=EV_KEY || ev.code>KEY_MAX)continue;
        if(ev.value==0){k->down[ev.code]=0;continue;}
        k->down[ev.code]=1;
        if(ev.code==KEY_CAPSLOCK && ev.value==1){k->caps=!k->caps;continue;}
        send_key(ev.code,k->down[KEY_LEFTSHIFT]||k->down[KEY_RIGHTSHIFT],
                 k->down[KEY_LEFTCTRL]||k->down[KEY_RIGHTCTRL],
                 k->down[KEY_LEFTALT]||k->down[KEY_RIGHTALT],k->caps);
    }
}
static int shell(int *master) {
    *master=posix_openpt(O_RDWR|O_NOCTTY|O_CLOEXEC);if(*master<0 || grantpt(*master)<0 || unlockpt(*master)<0)return -1;
    char *name=ptsname(*master);if(!name)return -1;
    pid_t pid=fork();
    if(pid==0) {
        if(supervised)close(3);
        setsid();int slave=open(name,O_RDWR);if(slave<0)_exit(126);
        ioctl(slave,TIOCSCTTY,0);struct winsize ws={.ws_row=rows,.ws_col=cols};ioctl(slave,TIOCSWINSZ,&ws);
        dup2(slave,0);dup2(slave,1);dup2(slave,2);if(slave>2)close(slave);
        close(*master);if(chdir("/root")<0)chdir("/");
        setenv("PATH","/bin:/sbin:/usr/bin",1);setenv("HOME","/root",1);setenv("TERM","xterm-256color",1);
        setenv("HISTFILE","/root/.ash_history",1);setenv("HISTSIZE","1000",1);setenv("HISTFILESIZE","1000",1);
        setenv("PS1","root@recovery:\\w # ",1);setenv("ENV","/etc/profile",1);
        if(supervised) {
            unsetenv("DUALBOOT_HEARTBEAT_FD");
            setenv("PATH",TTY_ROOT "/bin:/system/bin",1);setenv("ENV",TTY_ROOT "/etc/profile",1);
            setenv("TERMINFO",TTY_ROOT "/usr/share/terminfo",1);setenv("SHELL",TTY_ROOT "/bin/ash",1);
            execl(TTY_ROOT "/bin/busybox","busybox","ash","-i",NULL);_exit(127);
        }
        execl("/bin/busybox","busybox","ash","-i",NULL);_exit(127);
    }
    return pid;
}
static int selftest(void) {
    int result=terminal_test();if(result)return result;
    result=touch_keyboard_test();if(result)return result;
    terminal=terminal_new(4,40,pty_output,NULL);if(!terminal)return 1;
    pending_len=0;send_key(KEY_UP,0,0,0,0);
    if(pending_len!=3 || memcmp(pending,"\033[A",3))return 2;
    pending_len=0;send_key(KEY_C,0,1,0,0);
    if(pending_len!=1 || pending[0]!=3)return 3;
    pending_len=0;send_key(KEY_BACKSLASH,1,0,0,0);send_key(KEY_APOSTROPHE,1,0,0,0);
    if(pending_len!=2 || pending[0]!='|' || pending[1]!='"')return 4;
    pending_len=0;send_key(KEY_A,0,0,0,1);send_key(KEY_A,1,0,0,1);
    if(pending_len!=2 || memcmp(pending,"Aa",2))return 5;
    terminal_free(terminal);terminal=NULL;pending_len=0;
    puts("evdev-to-terminal keyboard encoding passed");return 0;
}
int main(int argc,char **argv) {
    if(argc==2 && !strcmp(argv[1],"--self-test"))return selftest();
    supervised=argc==2 && !strcmp(argv[1],"--supervised");
    if(supervised?access("/dualboot/tty.manifest",F_OK)<0:getpid()!=1){fputs("Refusing normal execution outside recovery\n",stderr);return 2;}
    if(supervised) {
        const char *fd=getenv("DUALBOOT_HEARTBEAT_FD");
        if(!fd || strcmp(fd,"3") || fcntl(3,F_SETFD,FD_CLOEXEC)<0)return 2;
    } else {
    mount("proc","/proc","proc",MS_NOSUID|MS_NODEV|MS_NOEXEC,NULL);
    mount("sysfs","/sys","sysfs",MS_NOSUID|MS_NODEV|MS_NOEXEC,NULL);
    mount("tmpfs","/dev","tmpfs",MS_NOSUID,"mode=0755");
    mkdir("/dev/pts",0755);mkdir("/dev/input",0755);
    mknod("/dev/null",S_IFCHR|0666,makedev(1,3));mknod("/dev/zero",S_IFCHR|0666,makedev(1,5));
    mknod("/dev/random",S_IFCHR|0666,makedev(1,8));mknod("/dev/urandom",S_IFCHR|0666,makedev(1,9));
    mknod("/dev/tty",S_IFCHR|0666,makedev(5,0));mknod("/dev/kmsg",S_IFCHR|0600,makedev(1,11));
    mount("devpts","/dev/pts","devpts",MS_NOSUID|MS_NOEXEC,"mode=0620,ptmxmode=0666");symlink("pts/ptmx","/dev/ptmx");
    symlink("/proc/self/fd","/dev/fd");symlink("/proc/self/fd/0","/dev/stdin");symlink("/proc/self/fd/1","/dev/stdout");symlink("/proc/self/fd/2","/dev/stderr");
    int log=open("/dev/kmsg",O_WRONLY|O_CLOEXEC);if(log>=0){dup2(log,2);close(log);}
    }
    if(setup_display()<0){perror("terminal display unavailable");if(supervised)return 1;for(;;)pause();}
    if(supervised)message("Root shell with full device access.\r\nDrag above the keyboard to scroll. USB keyboards also work.\r\nLeave with exit or both volume keys. Also: reboot, poweroff.\r\n\r\n");
    else message("Independent recovery / BusyBox\r\nUSB keyboard: US layout; Ctrl-C supported.\r\nRAM only. poweroff -f / reboot -f to leave.\r\n\r\n");
    draw();
    int master;pid_t child=shell(&master);
    if(child<0){note("pseudo-terminal: %s\n",strerror(errno));message("PTY/shell setup failed\r\n");draw();if(supervised)return 1;for(;;)pause();}
    fcntl(master,F_SETFL,fcntl(master,F_GETFL)|O_NONBLOCK);
    if(supervised && heartbeat(1)<0){note("supervisor unreachable\n");return 1;}
    if(supervised)note("terminal %ux%u ready\n",cols,rows);
    time_t last=0;uint64_t beat=now_ms();int held=0;
    for(;;) {
        if(time(NULL)!=last){scan_keys();last=time(NULL);}
        struct pollfd fds[MAX_KEYS+1];fds[0]=(struct pollfd){master,POLLIN|(pending_len?POLLOUT:0),0};
        for(int i=0;i<key_count;i++)fds[i+1]=(struct pollfd){keyboards[i].fd,POLLIN,0};
        int count=key_count;int ready=poll(fds,count+1,held?20:100);
        if(ready>0) {
            for(int i=count-1;i>=0;i--) {
                if(fds[i+1].revents&(POLLHUP|POLLERR|POLLNVAL)){if(keyboards[i].touch)touch_keyboard_release();close(keyboards[i].fd);keyboards[i]=keyboards[--key_count];}
                else if(fds[i+1].revents&POLLIN)send_input(&keyboards[i]);
            }
            if(supervised)held=touch_keyboard_tick(now_ms());
            if(fds[0].revents&POLLOUT) {
                ssize_t n=write(master,pending,pending_len);
                if(n>0){pending_len-=n;memmove(pending,pending+n,pending_len);}
            }
            if(fds[0].revents&POLLIN) {
                unsigned char buf[4096];ssize_t n;
                for(int i=0;i<16 && (n=read(master,buf,sizeof(buf)))>0;i++)terminal_feed(terminal,(char *)buf,n);
            }
        }
        if(ready<=0 && supervised)held=touch_keyboard_tick(now_ms());
        draw();
        if(supervised && now_ms()-beat>=250){beat=now_ms();if(heartbeat(0)<0){note("heartbeat: %s\n",strerror(errno));return 1;}}
        int status;pid_t reaped;
        while((reaped=waitpid(-1,&status,WNOHANG))>0) {
            if(reaped==child){close(master);if(supervised){note("shell ended with status %d\n",status);terminal_free(terminal);munmap(fb,fi.smem_len);close(fbfd);return 0;}message("\r\nShell ended; restarting.\r\n");child=shell(&master);pending_len=0;fcntl(master,F_SETFL,fcntl(master,F_GETFL)|O_NONBLOCK);if(child<0){draw();for(;;)pause();}}
        }
    }
}
