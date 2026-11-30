/*
 * supervisord - hand-rolled watchdog (design.md section 2.2).
 *
 *   - spawns vitalsd, alarmd, displayd (in that order) with each
 *     child's stdout/stderr redirected to /tmp/<name>.log
 *   - every 500 ms (timer pulse on its own channel):
 *       * waitpid(WNOHANG) each child: a reaped child is dead ->
 *         log it and restart it
 *       * MsgSendPulse a heartbeat PING to each living child
 *       * a child that has not PONGed for > 3 s is logged as suspect
 *   - children answer PINGs with a PONG pulse on this channel
 *
 * Modes:
 *   supervisord       background mode (boot default, from
 *                     post_startup.sh): as above; our own stdout is
 *                     /tmp/supervisord.log there.
 *   supervisord fg    camera mode: displayd is spawned with "-f" and
 *                     inherits our stdout - when supervisord fg is
 *                     run from the guest console, its frames paint
 *                     that console directly, still supervised.
 *                     (Inheriting beats opening /dev/console: in this
 *                     image /dev/console is not the serial port, so
 *                     frames opened on it never reach the camera -
 *                     found in M2 rehearsal 2, first attempt.)
 *                     Our event lines additionally tee to
 *                     SUPER_LOG_PATH so the foreground display can
 *                     show them inside its frame.
 *
 * Event log lines are short, monotonic-timestamped and camera-sized:
 *   [t=   6.771] START   vitalsd pid=290836
 *   [t=  32.253] FAULT   displayd died (signal 9)
 *   [t=  32.465] RESTART displayd pid=716802
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <unistd.h>
#include <fcntl.h>
#include <spawn.h>
#include <errno.h>
#include <sched.h>
#include <sys/neutrino.h>
#include <sys/dispatch.h>
#include <sys/wait.h>
#include <sys/syspage.h>

#include "monitor.h"

extern char **environ;

struct child {
    const char *name;      /* global name for name_open()   */
    const char *path;      /* executable                    */
    const char *logfile;
    int         display;   /* 1 for displayd (fg handling)  */
    pid_t       pid;
    int         coid;      /* connection for PING pulses    */
    uint64_t    last_pong; /* ClockCycles() of last PONG    */
    int         suspect;   /* already logged as suspect     */
    int         starts;    /* successful spawns so far      */
};

static struct child g_children[NCHILDREN] = {
    { NAME_VITALS,  "/system/bin/vitalsd",  "/tmp/vitalsd.log",  0, -1, -1, 0, 0, 0 },
    { NAME_ALARM,   "/system/bin/alarmd",   "/tmp/alarmd.log",   0, -1, -1, 0, 0, 0 },
    { NAME_DISPLAY, "/system/bin/displayd", "/tmp/display.log", 1, -1, -1, 0, 0, 0 },
};

static uint64_t g_cps;
static int      g_fg = 0;        /* camera mode (`supervisord fg`)  */
static FILE    *g_tee = NULL;    /* fg mode: event log file copy    */

static void log_event(const char *verb, const char *fmt, ...)
{
    double t = g_cps ? (double)ClockCycles() / (double)g_cps : 0.0;
    char detail[128];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(detail, sizeof(detail), fmt, ap);
    va_end(ap);

    printf("[t=%8.3f] %-7s %s\n", t, verb, detail);
    fflush(stdout);
    if (g_tee != NULL) {
        fprintf(g_tee, "[t=%8.3f] %-7s %s\n", t, verb, detail);
        fflush(g_tee);
    }
}

static int spawn_child(struct child *c)
{
    int fg_display = (g_fg && c->display);

    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    if (fg_display) {
        /* camera mode: no file actions - displayd inherits our
         * stdout/stderr, i.e. the console supervisord fg runs on */
    } else {
        posix_spawn_file_actions_addopen(&fa, STDOUT_FILENO, c->logfile,
                                         O_WRONLY | O_CREAT | O_APPEND, 0644);
        posix_spawn_file_actions_addopen(&fa, STDERR_FILENO, c->logfile,
                                         O_WRONLY | O_CREAT | O_APPEND, 0644);
    }
    char *const argv_bg[] = { (char *)c->path, NULL };
    char *const argv_fg[] = { (char *)c->path, (char *)"-f", NULL };
    char *const *argv = fg_display ? argv_fg : argv_bg;

    pid_t pid = -1;
    int rc = posix_spawn(&pid, c->path, &fa, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    if (rc != 0) {
        log_event("ERROR", "spawn %s rc=%d", c->name, rc);
        return -1;
    }
    c->pid = pid;
    c->coid = -1;
    c->suspect = 0;
    c->last_pong = ClockCycles();
    log_event(c->starts ? "RESTART" : "START", "%s pid=%ld",
              c->name, (long)pid);
    c->starts++;
    return 0;
}

int main(int argc, char **argv)
{
    g_fg = (argc > 1 && strcmp(argv[1], "fg") == 0);

    struct sched_param sp;
    memset(&sp, 0, sizeof(sp));
    sp.sched_priority = PRIO_SUPER;
    sched_setscheduler(0, SCHED_FIFO, &sp);

    g_cps = SYSPAGE_ENTRY(qtime)->cycles_per_sec;

    if (g_fg) {
        /* keep a file copy of the event timeline for displayd -f */
        g_tee = fopen(SUPER_LOG_PATH, "a");
    }

    name_attach_t *att = name_attach(NULL, NAME_SUPER, 0);
    if (att == NULL) {
        perror("supervisord: name_attach");
        return 1;
    }

    /* 500 ms tick pulse on our own channel (via a side-channel coid) */
    int tick_coid = ConnectAttach(ND_LOCAL_NODE, 0, att->chid,
                                  _NTO_SIDE_CHANNEL, 0);
    if (tick_coid == -1) {
        perror("supervisord: ConnectAttach");
        return 1;
    }
    struct sigevent ev;
    SIGEV_PULSE_INIT(&ev, tick_coid, 10, PULSE_TICK, 0);
    timer_t timerid;
    if (timer_create(CLOCK_MONOTONIC, &ev, &timerid) == -1) {
        perror("supervisord: timer_create");
        return 1;
    }
    struct itimerspec its;
    memset(&its, 0, sizeof(its));
    its.it_value.tv_nsec = 500 * 1000 * 1000L;
    its.it_interval = its.it_value;
    timer_settime(timerid, 0, &its, NULL);

    printf("supervisord: up (prio %d%s)\n", PRIO_SUPER,
           g_fg ? ", fg/camera mode" : "");
    fflush(stdout);
    if (g_tee != NULL) {
        fprintf(g_tee, "supervisord: up (prio %d, fg/camera mode)\n",
                PRIO_SUPER);
        fflush(g_tee);
    }

    for (int i = 0; i < NCHILDREN; i++) {
        spawn_child(&g_children[i]);
        delay(300);   /* let each child register its name first */
    }

    struct _pulse pulse;
    for (;;) {
        rcvid_t rcvid = MsgReceive(att->chid, &pulse, sizeof(pulse), NULL);
        if (rcvid == -1)
            continue;
        if (rcvid > 0) {           /* nobody sends us messages; be polite */
            MsgReply(rcvid, -1, NULL, 0);
            continue;
        }

        if (pulse.code == PULSE_HB_PONG) {
            int id = pulse.value.sival_int;
            if (id >= 0 && id < NCHILDREN) {
                g_children[id].last_pong = ClockCycles();
                g_children[id].suspect = 0;
            }
            continue;
        }
        if (pulse.code != PULSE_TICK)
            continue;

        /* --- 500 ms housekeeping tick --- */
        uint64_t now = ClockCycles();
        for (int i = 0; i < NCHILDREN; i++) {
            struct child *c = &g_children[i];
            if (c->pid <= 0)
                continue;

            int status = 0;
            pid_t w = waitpid(c->pid, &status, WNOHANG);
            if (w == c->pid) {
                char how[32];
                if (WIFSIGNALED(status))
                    snprintf(how, sizeof(how), "signal %d", WTERMSIG(status));
                else if (WIFEXITED(status))
                    snprintf(how, sizeof(how), "exit %d", WEXITSTATUS(status));
                else
                    snprintf(how, sizeof(how), "status %d", status);
                log_event("FAULT", "%s died (%s)", c->name, how);
                if (c->coid != -1) { ConnectDetach(c->coid); c->coid = -1; }
                c->pid = -1;
                delay(200);
                spawn_child(c);
                continue;
            }

            if (c->coid == -1)
                c->coid = name_open(c->name, 0);
            if (c->coid != -1 &&
                MsgSendPulse(c->coid, 10, PULSE_HB_PING, i) == -1) {
                ConnectDetach(c->coid);
                c->coid = -1;
            }

            double silent_s = g_cps ?
                (double)(now - c->last_pong) / (double)g_cps : 0.0;
            if (silent_s > 3.0 && !c->suspect) {
                c->suspect = 1;
                log_event("SUSPECT", "%s silent %ds (no heartbeat)",
                          c->name, (int)silent_s);
            }
        }
    }
    return 0;
}
