#define _GNU_SOURCE
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/input.h>
#include <stddef.h>
#include <stdio.h>
int main(void) {
    printf("%d %d %d %d %zu %zu %zu %zu %zu %zu\n",O_NOFOLLOW,O_CLOEXEC,O_NONBLOCK,F_DUPFD_CLOEXEC,
        sizeof(struct fb_fix_screeninfo),sizeof(struct fb_var_screeninfo),sizeof(struct input_event),
        sizeof(struct input_absinfo),offsetof(struct fb_fix_screeninfo,line_length),offsetof(struct fb_fix_screeninfo,smem_len));
    return 0;
}
