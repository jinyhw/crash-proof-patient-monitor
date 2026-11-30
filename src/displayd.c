/*
 * displayd - terminal display.  Lowest priority, deliberately the
 * most expendable process in the system: supervisord restarts it when
 * it dies, and nothing in the alarm path ever waits on it.
 *
 * Every 500 ms it:
 *   - read()s the latest sample from /dev/vitals (resource manager)
 *   - queries alarmd for the alarm statistics (message passing)
 *   - redraws one ANSI frame on stdout
 *
 * Modes:
 *   displayd        background mode (what supervisord spawns): frames
 *                   go to wherever stdout points - /tmp/display.log
 *                   under the supervisor.
 *   displayd -f     foreground / camera mode: run it on the guest
 *                   serial console (directly, or via `supervisord fg`
 *                   which spawns it inheriting the console) and the
 *                   frames paint the screen directly.  The frame also
 *                   gains a Supervisor section - the newest event
 *                   lines from SUPER_LOG_PATH - so a fault/restart
 *                   stays visible on camera instead of scrolling away.
 *
 * A side thread owns the "displayd" name channel purely to answer
 * supervisor heartbeat pings.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <sys/neutrino.h>
#include <sys/dispatch.h>

#include "monitor.h"

static void *heartbeat(void *arg)
{
    (void)arg;
    name_attach_t *att = name_attach(NULL, NAME_DISPLAY, 0);
    if (att == NULL)
        return NULL;
    int coid_super = -1;
    struct _pulse pulse;

    for (;;) {
        rcvid_t rcvid = MsgReceive(att->chid, &pulse, sizeof(pulse), NULL);
        if (rcvid == 0 && pulse.code == PULSE_HB_PING) {
            if (coid_super == -1)
                coid_super = name_open(NAME_SUPER, 0);
            if (coid_super != -1 &&
                MsgSendPulse(coid_super, 10, PULSE_HB_PONG, CHILD_DISPLAY) == -1) {
                ConnectDetach(coid_super);
                coid_super = -1;
            }
        } else if (rcvid > 0) {
            MsgReply(rcvid, -1, NULL, 0);
        }
    }
    return NULL;
}

/* Print the newest `want` lines of the supervisor event log, each
 * truncated so the frame stays camera-legible.  Foreground mode only. */
static void print_super_tail(int want)
{
    FILE *f = fopen(SUPER_LOG_PATH, "r");
    if (f == NULL)
        return;
    char lines[8][96];
    int n = 0;   /* lines stored, oldest first, capped at 8 */
    char buf[256];
    while (fgets(buf, sizeof(buf), f) != NULL) {
        buf[strcspn(buf, "\r\n")] = '\0';
        if (buf[0] == '\0')
            continue;
        if (n == 8) {
            memmove(&lines[0], &lines[1], 7 * sizeof(lines[0]));
            n = 7;
        }
        snprintf(lines[n], sizeof(lines[0]), "%.95s", buf);
        n++;
    }
    fclose(f);
    int show = n < want ? n : want;
    printf(" Supervisor (latest events):\n");
    for (int i = n - show; i < n; i++)
        printf("  %.70s\n", lines[i]);
}

int main(int argc, char **argv)
{
    int fg = (argc > 1 && strcmp(argv[1], "-f") == 0);

    struct sched_param sp;
    memset(&sp, 0, sizeof(sp));
    sp.sched_priority = PRIO_DISPLAY;
    sched_setscheduler(0, SCHED_FIFO, &sp);

    pthread_t th;
    pthread_create(&th, NULL, heartbeat, NULL);

    if (fg) {
        printf("displayd: foreground mode - frames paint this console\n");
        fflush(stdout);
    }

    int fd = -1;
    int coid_alarm = -1;

    for (;;) {
        if (fd == -1)
            fd = open("/dev/vitals", O_RDONLY);
        struct vitals_sample s;
        memset(&s, 0, sizeof(s));
        int have_sample = 0;
        if (fd != -1) {
            lseek(fd, 0, SEEK_SET);
            if (read(fd, &s, sizeof(s)) == (ssize_t)sizeof(s))
                have_sample = 1;
            else { close(fd); fd = -1; }
        }

        struct alarm_stats st;
        memset(&st, 0, sizeof(st));
        int have_stats = 0;
        if (coid_alarm == -1)
            coid_alarm = name_open(NAME_ALARM, 0);
        if (coid_alarm != -1) {
            struct query_msg q;
            q.type = MSG_QUERY_STATS;
            q.reserved = 0;
            if (MsgSend(coid_alarm, &q, sizeof(q), &st, sizeof(st)) == -1) {
                ConnectDetach(coid_alarm);
                coid_alarm = -1;
            } else {
                have_stats = 1;
            }
        }

        printf("\033[H\033[2J");
        printf("===== Crash-Proof Patient Monitor - QNX 8.0 =====\n");
        if (have_sample) {
            printf(" HR    : %4d bpm\n", s.hr);
            printf(" SpO2  : %4d %%\n", s.spo2);
            printf(" Resp  : %4d /min\n", s.resp);
            printf(" BP    : %4d/%d mmHg\n", s.sys, s.dia);
            printf(" Sample: #%u\n", s.seq);
        } else {
            printf(" (waiting for /dev/vitals ...)\n");
        }
        printf("------------------------------------------------\n");
        if (have_stats) {
            printf(" ALARM : %s\n", st.alarm_active ? "*** ACTIVE ***" : "none");
            printf(" Alarms raised        : %u\n", st.alarms_raised);
            printf(" Alarms missed (>50ms): %u\n", st.alarms_missed);
            if (st.alarms_raised > 0 || st.worst_latency_us > 0) {
                printf(" Last alarm latency   : %llu us (%.3f ms)\n",
                       (unsigned long long)st.last_latency_us,
                       st.last_latency_us / 1000.0);
                printf(" Worst alarm latency  : %llu us (%.3f ms)\n",
                       (unsigned long long)st.worst_latency_us,
                       st.worst_latency_us / 1000.0);
            } else {
                printf(" Alarm latency        : no alarm yet\n");
            }
        } else {
            printf(" (waiting for alarmd ...)\n");
        }
        if (fg)
            print_super_tail(3);
        printf("================================================\n");
        fflush(stdout);

        delay(500);
    }
    return 0;
}
