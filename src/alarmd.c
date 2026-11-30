/*
 * alarmd - the alarm engine.  This is the safety path.
 *
 * Runs at the highest application priority with a single receive loop:
 *   MSG_SAMPLE       from vitalsd  -> evaluate thresholds, reply at once
 *   MSG_QUERY_STATS  from displayd -> reply with the running statistics
 *   heartbeat pulses from supervisord -> answered with a pong pulse
 *
 * Latency accounting: every sample carries the ClockCycles() stamp of
 * its generation in vitalsd.  The detection latency of an alarming
 * sample is (ClockCycles() here after evaluation) - (sample stamp),
 * converted with the syspage qtime cycles_per_sec.  Both processes
 * read the same hardware cycle counter, so the delta is a real
 * end-to-end measurement of the alarm path, not a simulation.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sched.h>
#include <sys/neutrino.h>
#include <sys/dispatch.h>
#include <sys/syspage.h>

#include "monitor.h"

int main(int argc, char **argv)
{
    (void)argc; (void)argv;

    struct sched_param sp;
    memset(&sp, 0, sizeof(sp));
    sp.sched_priority = PRIO_ALARM;
    sched_setscheduler(0, SCHED_FIFO, &sp);

    const uint64_t cps = SYSPAGE_ENTRY(qtime)->cycles_per_sec;

    name_attach_t *att = name_attach(NULL, NAME_ALARM, 0);
    if (att == NULL) {
        perror("alarmd: name_attach");
        return 1;
    }
    printf("alarmd: up (prio %d, cycles/sec %llu)\n",
           PRIO_ALARM, (unsigned long long)cps);
    fflush(stdout);

    struct alarm_stats stats;
    memset(&stats, 0, sizeof(stats));
    int coid_super = -1;

    union {
        struct sample_msg sample;
        struct query_msg  query;
        struct _pulse     pulse;
    } buf;

    for (;;) {
        rcvid_t rcvid = MsgReceive(att->chid, &buf, sizeof(buf), NULL);
        if (rcvid == -1)
            continue;

        if (rcvid == 0) {                       /* a pulse */
            if (buf.pulse.code == PULSE_HB_PING) {
                if (coid_super == -1)
                    coid_super = name_open(NAME_SUPER, 0);
                if (coid_super != -1 &&
                    MsgSendPulse(coid_super, 10, PULSE_HB_PONG, CHILD_ALARM) == -1) {
                    ConnectDetach(coid_super);
                    coid_super = -1;
                }
            }
            continue;
        }

        uint16_t type = *(uint16_t *)&buf;
        if (type == MSG_SAMPLE) {
            const struct vitals_sample *s = &buf.sample.sample;
            int bad = (s->hr > HR_HIGH || s->hr < HR_LOW || s->spo2 < SPO2_LOW);
            uint64_t latency_us = cycles_to_us(ClockCycles() - s->t_cycles, cps);

            stats.cur_hr = s->hr;
            stats.cur_spo2 = s->spo2;
            if (bad) {
                if (!stats.alarm_active)
                    stats.alarms_raised++;
                stats.alarm_active = 1;
                stats.last_latency_us = latency_us;
                if (latency_us > stats.worst_latency_us)
                    stats.worst_latency_us = latency_us;
                if (latency_us > ALARM_DEADLINE_US)
                    stats.alarms_missed++;
            } else {
                stats.alarm_active = 0;
            }
            long ok = 0;
            MsgReply(rcvid, ok, NULL, 0);
        } else if (type == MSG_QUERY_STATS) {
            MsgReply(rcvid, 0, &stats, sizeof(stats));
        } else if (type == MSG_RESET_STATS) {
            /* Test/demo harness aid: zero the counters so a single
             * phase (baseline / display-dead / after-restart) can be
             * measured on its own.  alarm_active and the current
             * vitals are live state, not counters - they survive. */
            stats.alarms_raised = 0;
            stats.alarms_missed = 0;
            stats.last_latency_us = 0;
            stats.worst_latency_us = 0;
            MsgReply(rcvid, 0, &stats, sizeof(stats));
        } else {
            MsgReply(rcvid, -1, NULL, 0);
        }
    }
    return 0;
}
