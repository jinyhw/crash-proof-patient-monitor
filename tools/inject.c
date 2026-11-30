/*
 * inject - console fault-injection and stats tool.
 *   inject spike   -> vitalsd ramps HR to ~155, SpO2 down to ~85
 *   inject clear   -> vitalsd returns to the healthy baseline
 *   inject stats   -> print alarmd's counters on one parseable line
 *   inject reset   -> zero alarmd's counters (phase measurement aid)
 */
#include <stdio.h>
#include <string.h>
#include <sys/neutrino.h>
#include <sys/dispatch.h>

#include "monitor.h"

static int do_spike(int mode)
{
    int coid = name_open(NAME_VITALS, 0);
    if (coid == -1) {
        perror("inject: cannot find vitalsd");
        return 1;
    }
    struct inject_msg m;
    m.type = MSG_INJECT;
    m.reserved = 0;
    m.mode = mode;
    long reply = -1;
    if (MsgSend(coid, &m, sizeof(m), &reply, sizeof(reply)) == -1) {
        perror("inject: MsgSend");
        return 1;
    }
    printf("inject: spike %s\n", mode ? "ON" : "OFF");
    return 0;
}

static int do_stats(int reset)
{
    int coid = name_open(NAME_ALARM, 0);
    if (coid == -1) {
        perror("inject: cannot find alarmd");
        return 1;
    }
    struct query_msg q;
    struct alarm_stats st;
    memset(&st, 0, sizeof(st));
    q.type = reset ? MSG_RESET_STATS : MSG_QUERY_STATS;
    q.reserved = 0;
    if (MsgSend(coid, &q, sizeof(q), &st, sizeof(st)) == -1) {
        perror("inject: MsgSend");
        return 1;
    }
    if (reset)
        printf("inject: stats reset\n");
    printf("stats: raised=%u missed=%u active=%u last_us=%llu worst_us=%llu\n",
           st.alarms_raised, st.alarms_missed, st.alarm_active,
           (unsigned long long)st.last_latency_us,
           (unsigned long long)st.worst_latency_us);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: %s spike|clear|stats|reset\n", argv[0]);
        return 2;
    }
    if (strcmp(argv[1], "spike") == 0) return do_spike(1);
    if (strcmp(argv[1], "clear") == 0) return do_spike(0);
    if (strcmp(argv[1], "stats") == 0) return do_stats(0);
    if (strcmp(argv[1], "reset") == 0) return do_stats(1);
    fprintf(stderr, "usage: %s spike|clear|stats|reset\n", argv[0]);
    return 2;
}
