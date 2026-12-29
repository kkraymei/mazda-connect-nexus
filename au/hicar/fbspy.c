/* SPDX-License-Identifier: AGPL-3.0-or-later
 * fbspy: test-only LD_PRELOAD for hicar-view under qemu (view.test.sh). There is no /dev/fb0
 * there, so open("/dev/fb0") gets /dev/null instead and every ioctl on that descriptor is
 * written to $FBSPY_LOG, one line each:
 *     gbl_alpha enable=E alpha=A        MXCFB_SET_GBL_ALPHA (_IOW('F', 0x21, {int, int}))
 *     ioctl 0xNNNNNNNN                  anything else (answered ENOTTY)
 * so that the tests can check the GUI is made transparent while playing and put back after,
 * also when the viewer is killed. Never shipped to the car.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define SPY_GBL_ALPHA _IOW('F', 0x21, struct { int enable; int alpha; })

static unsigned char fake[1024];   /* descriptors that stand for /dev/fb0 */

static void note(const char *s)
{
    static int (*ro)(const char *, int, ...);
    const char *p = getenv("FBSPY_LOG"); int fd;
    if (!p) return;
    if (!ro) ro = (int (*)(const char *, int, ...))dlsym(RTLD_NEXT, "open");
    if ((fd = ro(p, O_WRONLY | O_CREAT | O_APPEND, 0644)) < 0) return;
    if (write(fd, s, strlen(s)) < 0) { /* nothing to do in a test shim */ }
    close(fd);
}

static int spy_open(const char *name, const char *real, int flags, int mode)
{
    int (*ro)(const char *, int, ...) = (int (*)(const char *, int, ...))dlsym(RTLD_NEXT, real);
    int fd;
    if (name && !strcmp(name, "/dev/fb0")) {
        fd = ro("/dev/null", O_RDWR, 0);
        if (fd >= 0 && fd < (int)sizeof fake) { fake[fd] = 1; note("open fb0\n"); }
        return fd;
    }
    return ro(name, flags, mode);
}

int open(const char *name, int flags, ...)
{
    int mode = 0;
    if (flags & O_CREAT) { va_list ap; va_start(ap, flags); mode = va_arg(ap, int); va_end(ap); }
    return spy_open(name, "open", flags, mode);
}

int open64(const char *name, int flags, ...)
{
    int mode = 0;
    if (flags & O_CREAT) { va_list ap; va_start(ap, flags); mode = va_arg(ap, int); va_end(ap); }
    return spy_open(name, "open64", flags, mode);
}

int close(int fd)
{
    static int (*rc)(int);
    if (!rc) rc = (int (*)(int))dlsym(RTLD_NEXT, "close");
    if (fd >= 0 && fd < (int)sizeof fake) fake[fd] = 0;
    return rc(fd);
}

int ioctl(int fd, unsigned long req, ...)
{
    static int (*ri)(int, unsigned long, ...);
    va_list ap; void *arg; char line[80];
    va_start(ap, req); arg = va_arg(ap, void *); va_end(ap);
    if (fd >= 0 && fd < (int)sizeof fake && fake[fd]) {
        if (req == (unsigned long)SPY_GBL_ALPHA) {
            const int *a = (const int *)arg;
            snprintf(line, sizeof line, "gbl_alpha enable=%d alpha=%d\n", a[0], a[1]);
            note(line);
            return 0;
        }
        snprintf(line, sizeof line, "ioctl 0x%08lx\n", req);
        note(line);
        errno = ENOTTY;
        return -1;
    }
    if (!ri) ri = (int (*)(int, unsigned long, ...))dlsym(RTLD_NEXT, "ioctl");
    return ri(fd, req, arg);
}
