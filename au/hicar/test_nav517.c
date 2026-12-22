/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Local loopback test. No USB or phone. Optional input is the probe's
 * --nav-out file (seconds, space, JSON). Use a private test bus on ARM. */
#include "nav517.h"
#include "petal.h"
#include "hc_crypto.h"
#include <arpa/inet.h>
#include <netinet/tcp.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static dm_session d;
static int cmds, seen, clears, errors;
static unsigned serial;
static uint8_t packet[65544];

int dm_send_record(dm_session *s, uint32_t module, int32_t type, const uint8_t *data, size_t n)
{
    assert(s==&d && module==1 && n==strlen((const char *)data));
    assert(type==(cmds==2 ? 514 : 17));
    assert(strstr((const char *)data,cmds==0 ? "carIp" : cmds==1 ? "\"6\"" :
                  cmds==2 ? "RequestAAData" : "\"port\""));
    cmds++;
    return 0;
}

static void note(void *ctx, const char *s)
{
    (void)ctx;
    if (strstr(s,"HUD clear")) clears++;
    if (strstr(s,"rejected")) errors++;
    puts(s);
}

static void nav(void *ctx, const uint8_t *data, size_t n)
{
    (void)ctx;
    assert(n && data[0]=='{');
    seen++;
}

static size_t encode(const char *line)
{
    size_t n = strlen(line);
    assert(n<=65536-28);
    memset(packet,0,20);
    packet[0]=5; packet[1]=2;
    packet[4]=(n+28)&255; packet[5]=(n+28)>>8;
    serial++;
    memcpy(packet+8,&serial,4);
    assert(!hc_gcm_encrypt(d.key,16,packet+8,12,NULL,0,(const uint8_t *)line,n,packet+20));
    return n+36;
}

int main(int argc, char **argv)
{
    struct sockaddr_in addr = { .sin_family=AF_INET, .sin_addr.s_addr=htonl(INADDR_LOOPBACK) };
    socklen_t alen = sizeof addr;
    static char line[65537];
    int server = socket(AF_INET,SOCK_STREAM,0), peer, count=0;
    long long now = 10;
    clock_t elapsed=0;
    FILE *f = argc>1 ? fopen(argv[1],"r") : stdin;
    assert(f && server>=0);
    assert(bind(server,(struct sockaddr *)&addr,sizeof addr)==0);
    assert(!listen(server,1) && !getsockname(server,(struct sockaddr *)&addr,&alen));
    strcpy(d.c.phone_ip,"127.0.0.1");
    strcpy(d.c.local_ip,"127.0.0.1");
    d.io.note=note; d.io.nav=nav; d.c.nav_mask=4;
    nav517_tick(&d,now);
    assert(cmds==0);
    d.nav_granted=1;
    nav517_tick(&d,now);
    now+=2100;
    nav517_tick(&d,now);
    assert(cmds==3);
    d.nav_port=ntohs(addr.sin_port);
    nav517_tick(&d,++now);
    peer=accept(server,NULL,NULL);
    assert(peer>=0);
    int one=1;
    assert(!setsockopt(peer,IPPROTO_TCP,TCP_NODELAY,&one,sizeof one));
    nav517_tick(&d,++now);
    assert(cmds==4);
    while (fgets(line,sizeof line,f)) {
        char *json=strchr(line,'{');
        assert(json);
        size_t n=encode(json);
        size_t split=count ? 0 : 5;
        if (split) {
            assert(send(peer,packet,split,0)==(ssize_t)split);
            nav517_tick(&d,now);
            assert(!seen);
        }
        assert(send(peer,packet+split,n-split,0)==(ssize_t)(n-split));
        clock_t start=clock();
        for (int i=0;i<1000 && seen==count;i++) {
            nav517_tick(&d,now);
            if (seen==count) usleep(1000);
        }
        elapsed+=clock()-start;
        count++;
        assert(seen==count);
        now+=1000;
    }
    assert(count>0);
    packet[encode("{\"type\":\"remove\"}")-1]^=1;
    assert(send(peer,packet,strlen("{\"type\":\"remove\"}")+36,0)>0);
    for (int i=0;i<1000 && !errors;i++) {
        nav517_tick(&d,now);
        if (!errors) usleep(1000);
    }
    assert(errors==1 && seen==count);
    nav517_close();
    close(peer); close(server);
    fclose(f);
    printf("verified=%d clears=%d CPU us/record=%.1f\n",seen,clears,1e6*elapsed/CLOCKS_PER_SEC/count);
    return 0;
}
