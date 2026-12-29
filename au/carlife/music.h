/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef CARLIFE_MUSIC_H
#define CARLIFE_MUSIC_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

struct music {
    const char *player;
    const char *label, *device, *stream;
    int rate, channels, fd, paused, failed;
    int pending_read, pending_rate, pending_channels;
    pid_t pid;
    double last_data, closed_at, idle_seconds;
    uint64_t submitted, dropped;
};

void music_format(struct music *music, const uint64_t format[3], double now);
void music_pause(struct music *music, int forget_format, double now);
void music_resume(struct music *music);
void music_data(struct music *music, const unsigned char *data, size_t len, double now);
void music_tick(struct music *music, double now);
void music_finish(struct music *music, double now);

#endif
