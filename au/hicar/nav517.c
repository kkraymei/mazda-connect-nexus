/* SPDX-License-Identifier: AGPL-3.0-or-later
 * HiCar 14.2.0.400, SocketDataChannel. Control 17 negotiates a second TCP
 * stream. Only authenticated 517 payloads can update the Mazda HUD. */
#include "nav517.h"
#include "petal.h"
#include "hc_crypto.h"
#ifdef HICAR_CMU
#include "../common/hud_out.h"
#endif
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define MAX_PAYLOAD 65536u
static int fd = -1, connecting, announced, active;
static long long deadline, expires, announce_at;
static size_t used;
static uint8_t input[MAX_PAYLOAD+8], plain[MAX_PAYLOAD];
static dm_session *session;
static const char *last_reason;
static uint16_t last_rows[16];
static void log_line(const char *s);

static void note_skip(dm_session *d, const petal_turn *turn, unsigned size)
{
    char msg[180];
    const char *why = turn->reason;
    if (last_reason && !strcmp(last_reason,why) && !memcmp(last_rows,turn->rows,sizeof last_rows)
        && d->nav_records%30) return;
    last_reason = why;
    memcpy(last_rows,turn->rows,sizeof last_rows);
    int off = snprintf(msg,sizeof msg,"NAV 517 skip=%s record=%d bytes=%u icon=%zu",
                       why,d->nav_records,size,turn->image_bytes);
    if (!strcmp(why,"unknown-icon") && off>0 && off<100) {
        off += snprintf(msg+off,sizeof msg-off," rows=");
        for (int i=0;i<16;i++) off += snprintf(msg+off,sizeof msg-off,"%04x",(unsigned)turn->rows[i]);
    }
    log_line(msg);
}

static void log_line(const char *s)
{
    if (session && session->io.note) session->io.note(session->io.ctx,s);
}

static void clear_turn(void)
{
    if (!active) return;
#ifdef HICAR_CMU
    hud_out_clear();
#endif
    active = 0;
    log_line("NAV HUD clear");
}

static void disconnect_nav(void)
{
    last_reason = NULL;
    clear_turn();
    if (fd >= 0) close(fd);
    fd = -1;
    connecting = 0;
    used = 0;
}

void nav517_close(void)
{
    disconnect_nav();
#ifdef HICAR_CMU
    hud_out_close();
#endif
    announced = 0;
    announce_at = 0;
    session = NULL;
}

static int send17(dm_session *d, const char *s)
{
    return dm_send_record(d,1,17,(const uint8_t *)s,strlen(s));
}

static int announce(dm_session *d)
{
    char s[160];
    snprintf(s,sizeof s,"{\"cmdId\":\"2\",\"info\":{\"carIp\":\"%s\",\"phoneIp\":\"%s\"}}",
             d->c.local_ip,d->c.phone_ip);
    if (send17(d,s) || send17(d,"{\"cmdId\":\"6\"}")) return -1;
    snprintf(s,sizeof s,"{\"RequestAAData\":%d}",d->c.nav_mask);
    if (dm_send_record(d,1,514,(const uint8_t *)s,strlen(s))) return -1;
    d->nav_requests++;
    log_line("NAV socket support announced, metadata subscription refreshed");
    return 0;
}

static int begin(dm_session *d, int port, long long now)
{
    struct sockaddr_in a;
    memset(&a,0,sizeof a);
    a.sin_family = AF_INET;
    fd = socket(AF_INET,SOCK_STREAM|SOCK_CLOEXEC|SOCK_NONBLOCK,0);
    if (fd < 0 || inet_pton(AF_INET,d->c.local_ip,&a.sin_addr)!=1 ||
        bind(fd,(struct sockaddr *)&a,sizeof a)) return -1;
    a.sin_port = htons(port);
    if (inet_pton(AF_INET,d->c.phone_ip,&a.sin_addr)!=1 ||
        (connect(fd,(struct sockaddr *)&a,sizeof a) && errno!=EINPROGRESS)) return -1;
    connecting = 1;
    deadline = now+3000;
    return 0;
}

static int connected(dm_session *d, long long now)
{
    struct pollfd p = { fd, POLLOUT, 0 };
    struct sockaddr_in a;
    int error = 0;
    socklen_t size = sizeof error;
    char s[64];
    if (now >= deadline) return -1;
    if (poll(&p,1,0) <= 0) return 0;
    if (getsockopt(fd,SOL_SOCKET,SO_ERROR,&error,&size) || error) return -1;
    size = sizeof a;
    if (getsockname(fd,(struct sockaddr *)&a,&size)) return -1;
    snprintf(s,sizeof s,"{\"cmdId\":\"5\",\"port\":%u}",(unsigned)ntohs(a.sin_port));
    if (send17(d,s)) return -1;
    connecting = 0;
    log_line("NAV socket connected");
    return 0;
}

static unsigned le32(const uint8_t *p)
{
    return p[0] | p[1]<<8 | p[2]<<16 | (unsigned)p[3]<<24;
}

static int receive_nav(dm_session *d, long long now)
{
    ssize_t got = recv(fd,input+used,sizeof input-used,MSG_DONTWAIT);
    if (got<0 && (errno==EAGAIN || errno==EINTR)) return 0;
    if (got<=0) return -1;
    used += got;
    while (used>=8) {
        unsigned type = le32(input), len = le32(input+4);
        if (len<28 || len>MAX_PAYLOAD) return -1;
        if (used<8+len) break;
        if (type==517) {
            petal_turn turn;
            if (len-28>sizeof plain || hc_gcm_decrypt(d->key,16,input+8,12,NULL,0,input+20,len-12,plain)) {
                log_line("NAV 517 rejected: size or authentication");
                return -1;
            }
            d->nav_records++;
            if (d->io.nav) d->io.nav(d->io.ctx,plain,len-28);
            if (d->nav_stopped || petal_parse(plain,len-28,&turn)!=1) {
                if (d->nav_stopped) turn = (petal_turn){.reason="focus-stop"};
                clear_turn();
                note_skip(d,&turn,len-28);
            }
            else {
                last_reason = NULL;
                char msg[100];
                if (!active || d->nav_records%30==0) {
                    snprintf(msg,sizeof msg,"NAV 517 recognized glyph=%d meters=%d",turn.glyph,turn.meters);
                    log_line(msg);
                }
#ifdef HICAR_CMU
                if (!active) hud_out_open(NULL,log_line);
                hud_out_hicar(turn.glyph,turn.road,turn.meters);
#endif
                active = 1;
                expires = now+5000;
            }
        }
        used -= 8+len;
        memmove(input,input+8+len,used);
    }
    return 0;
}

void nav517_tick(dm_session *d, long long now)
{
    session = d;
    if (d->failed || d->keepalive_timeout || d->nav_granted!=1 || !(d->c.nav_mask&4)) {
        d->nav_port = 0;
        nav517_close();
        return;
    }
    if (active && (d->nav_stopped || now>=expires)) clear_turn();
    if (!announced) {
        /* HardwareDataMgr registers just after the first 514 reply. */
        if (!announce_at) announce_at = now+2000;
        if (now<announce_at || announce(d)) return;
        announced = 1;
    }
    if (d->nav_port) {
        int port = d->nav_port;
        d->nav_port = 0;
        disconnect_nav();
        if (begin(d,port,now)) goto failed;
    }
    if (fd<0) return;
    if (connecting && connected(d,now)) goto failed;
    if (!connecting && receive_nav(d,now)) goto failed;
    return;
failed:
    log_line("NAV socket ended, clearing guidance");
    disconnect_nav();
    announced = 0;
    announce_at = now+3000;
}
