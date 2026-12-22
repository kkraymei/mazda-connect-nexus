/* SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Stand-in for /svp/lib/libremote.so's SVPRmtAdapter, LD_PRELOADed under
 * qemu-arm: instead of handing the command to devicemgr, it writes the frame
 * libremote would build (SendCommand: [hi&7, hi, lo, len+1, 0, payload...]) as
 * one hex line to $G5_FAKE_LOG (default stderr). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

struct RmtParameter { void *vtable; uint8_t len; uint8_t data[256]; };

static FILE *out(void)
{
    static FILE *f;
    if (!f) {
        const char *p = getenv("G5_FAKE_LOG");
        f = p && *p ? fopen(p, "a") : NULL;
        if (!f) f = stderr;
    }
    return f;
}

void _ZN13SVPRmtAdapterC1Ev(void *self) { (void)self; }

int _ZN13SVPRmtAdapter4InitEj(void *self, unsigned id)
{
    (void)self;
    fprintf(out(), "init id=0x%x\n", id);
    fflush(out());
    return 0;
}

int _ZN13SVPRmtAdapter11SendCommandEtP15SVPRmtParameter(void *self, unsigned short cmd, struct RmtParameter *p)
{
    (void)self;
    uint8_t len = p ? p->len : 0;
    FILE *f = out();
    fprintf(f, "frame %02x %02x %02x %02x %02x", (cmd >> 8) & 7, (cmd >> 8) & 0xff, cmd & 0xff, (len + 1) & 0xff, 0);
    for (unsigned i = 0; i < len; i++) fprintf(f, " %02x", p->data[i]);
    fprintf(f, "\n");
    fflush(f);
    return 0;
}

int _ZN13SVPRmtAdapter4ExitEv(void *self)
{
    (void)self;
    fprintf(out(), "exit\n");
    fflush(out());
    return 0;
}
