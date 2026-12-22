/* SPDX-License-Identifier: AGPL-3.0-or-later */
#define _GNU_SOURCE
#include "music.h"
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>

/* Writes up to PIPE_BUF bytes are atomic on a nonblocking Linux pipe. */
#define CHUNK 4092
#define PLAYER_CLEANUP_SECONDS 8
#ifndef F_SETPIPE_SZ
#define F_SETPIPE_SZ 1031
#endif

static int launch_player(struct music *music);

static void close_input(struct music *music, double now)
{
    if (music->fd < 0) return;
    close(music->fd);
    music->fd = -1;
    if (music->pending_read < 0) music->closed_at = now;
}

void music_tick(struct music *music, double now)
{
    if (music->fd >= 0 && now - music->last_data >= music->idle_seconds) {
        fprintf(stderr, "%s idle, releasing focus\n", music->label);
        close_input(music, now);
    }
    if (music->pid > 0) {
        if ((music->fd < 0 || music->pending_read >= 0) && now - music->closed_at > PLAYER_CLEANUP_SECONDS)
            kill(music->pid, SIGKILL);
        int status;
        if (waitpid(music->pid, &status, WNOHANG) != music->pid) return;
        int code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
        fprintf(stderr, "%s player exit=%d\n", music->label, code);
        if (music->pending_read < 0) {
            if (code != 0) music->failed = 1;
            close_input(music, now);
        }
        music->pid = -1;
    }
    if (music->pending_read >= 0) {
        if (launch_player(music) < 0) {
            close_input(music, now);
            music->failed = 1;
        }
        if (music->fd < 0) music->closed_at = now;
    }
}

void music_format(struct music *music, const uint64_t format[3], double now)
{
    int rate_ok = format[0] == 8000 || format[0] == 16000 || format[0] == 22050 ||
                  format[0] == 24000 || format[0] == 32000 || format[0] == 44100 || format[0] == 48000;
    int valid = format[2] == 16 && rate_ok &&
                (format[1] == 1 || format[1] == 2);
    if (!valid || music->rate != (int)format[0] || music->channels != (int)format[1])
        close_input(music, now);
    music->rate = valid ? (int)format[0] : 0;
    music->channels = valid ? (int)format[1] : 0;
    music_resume(music);
    if (music->player && !valid) fprintf(stderr, "%s unsupported PCM format\n", music->label);
}

void music_pause(struct music *music, int forget_format, double now)
{
    music->paused = 1;
    if (forget_format) music->rate = music->channels = 0;
    close_input(music, now);
}

void music_resume(struct music *music)
{
    music->paused = music->failed = 0;
}

/* Keep one pipe ready for the next utterance while the previous player releases focus. */
static int prepare_pipe(struct music *music)
{
    int ends[2];
    if (pipe2(ends, O_CLOEXEC) < 0) return -1;
    if (fcntl(ends[1], F_SETFL, O_NONBLOCK) < 0) {
        close(ends[0]);
        close(ends[1]);
        return -1;
    }
    if (fcntl(ends[1], F_SETPIPE_SZ, 1 << 18) < 0)
        fprintf(stderr, "%s using default pipe capacity\n", music->label);
    music->pending_read = ends[0];
    music->fd = ends[1];
    music->pending_rate = music->rate;
    music->pending_channels = music->channels;
    return 0;
}

static int launch_player(struct music *music)
{
    char rate[16], channels[16];
    snprintf(rate, sizeof rate, "%u", (unsigned)music->pending_rate);
    snprintf(channels, sizeof channels, "%u", (unsigned)music->pending_channels);
    pid_t child = fork();
    if (child == 0) {
        if (dup2(music->pending_read, STDIN_FILENO) < 0 || dup2(STDERR_FILENO, STDOUT_FILENO) < 0)
            _exit(127);
        execl(music->player, music->player, "--audio", music->device, "--am-stream", music->stream,
              "--pcm", "--pcm-rate", rate, "--pcm-channels", channels, "--require-focus",
              "--seconds", "360", (char *)NULL);
        _exit(127);
    }
    close(music->pending_read);
    music->pending_read = -1;
    if (child < 0) return -1;
    music->pid = child;
    fprintf(stderr, "%s player started for %s Hz, %s channel(s)\n", music->label, rate, channels);
    return 0;
}

void music_data(struct music *music, const unsigned char *data, size_t len, double now)
{
    if (!music->player || !music->rate || music->paused || !len) return;
    music_tick(music, now);
    if (music->failed || len % (2u * music->channels)) {
        music->dropped += len;
        return;
    }
    if (music->fd < 0 && (music->pending_read >= 0 || prepare_pipe(music) < 0)) {
        music->dropped += len;
        return;
    }
    music->last_data = now;
    if (music->pid <= 0) {
        music_tick(music, now);
        if (music->fd < 0) { music->dropped += len; return; }
    }
    while (len) {
        size_t n = len < CHUNK ? len : CHUNK;
        unsigned char header[] = {0, 0, n >> 8, n};
        struct iovec parts[] = {{header, sizeof header}, {(void *)data, n}};
        ssize_t written = writev(music->fd, parts, 2);
        if (written != (ssize_t)(sizeof header + n)) {
            music->dropped += len;
            if (written >= 0 || (errno != EAGAIN && errno != EINTR)) close_input(music, now);
            return;
        }
        music->submitted += n;
        data += n;
        len -= n;
    }
}

void music_finish(struct music *music, double now)
{
    close_input(music, now);
    for (int i = 0; (music->pid > 0 || music->pending_read >= 0) && i <= PLAYER_CLEANUP_SECONDS * 20; i++) {
        music_tick(music, now + i / 10.0);
        if (music->pid > 0) usleep(100000);
    }
    if (music->pid > 0) {
        fprintf(stderr, "%s player cleanup timed out\n", music->label);
        kill(music->pid, SIGKILL);
        while (waitpid(music->pid, NULL, 0) < 0 && errno == EINTR) {}
        music->pid = -1;
    }
}
