/*
 * monitor.h - shared protocol for the Crash-Proof Patient Monitor.
 *
 * Four processes, no shared memory between them; the only coupling is
 * QNX native message passing, pulses, and the /dev/vitals resource
 * manager:
 *
 *   vitalsd      resource manager at /dev/vitals + sample producer
 *   alarmd       alarm engine (highest priority), latency accounting
 *   displayd     terminal display (lowest priority, expendable)
 *   supervisord  spawns the other three, heartbeat watchdog, restarts
 */
#ifndef MONITOR_H
#define MONITOR_H

#include <stdint.h>

/* ---- message types (first field of every message) ---- */
#define MSG_SAMPLE       0x0100  /* vitalsd  -> alarmd   : one sample    */
#define MSG_QUERY_STATS  0x0101  /* displayd -> alarmd   : stats request */
#define MSG_INJECT       0x0102  /* inject   -> vitalsd  : spike control */
#define MSG_RESET_STATS  0x0103  /* inject   -> alarmd   : zero counters */

/* ---- pulse codes (valid range 0..127, sys/neutrino.h) ---- */
#define PULSE_HB_PING    0x41    /* supervisord -> child : "are you up?" */
#define PULSE_HB_PONG    0x42    /* child -> supervisord : "I am"        */
#define PULSE_TICK       0x43    /* supervisord's own 500 ms timer       */

/* ---- child ids (pulse values / supervisor table indexes) ---- */
#define CHILD_VITALS     0
#define CHILD_ALARM      1
#define CHILD_DISPLAY    2
#define NCHILDREN        3

/* supervisor event log (post_startup.sh also redirects supervisord's
 * stdout here; in fg/camera mode supervisord tees its events to this
 * file so displayd -f can show them inside its frame) */
#define SUPER_LOG_PATH   "/tmp/supervisord.log"

/* ---- global names registered with name_attach() ---- */
#define NAME_VITALS      "vitalsd"
#define NAME_ALARM       "alarmd"
#define NAME_DISPLAY     "displayd"
#define NAME_SUPER       "supervisord"

/* ---- one vital-signs sample ---- */
struct vitals_sample {
    uint32_t seq;        /* monotonically increasing sample number   */
    int32_t  hr;         /* heart rate, bpm                          */
    int32_t  spo2;       /* blood oxygen saturation, %               */
    int32_t  resp;       /* respiration rate, breaths/min            */
    int32_t  sys;        /* systolic BP, mmHg                        */
    int32_t  dia;        /* diastolic BP, mmHg                       */
    uint64_t t_cycles;   /* ClockCycles() when the sample was made   */
};

struct sample_msg {
    uint16_t type;                 /* MSG_SAMPLE */
    uint16_t reserved;
    struct vitals_sample sample;
};

struct query_msg {
    uint16_t type;                 /* MSG_QUERY_STATS */
    uint16_t reserved;
};

/* reply to MSG_QUERY_STATS */
struct alarm_stats {
    uint32_t alarms_raised;        /* rising edges into alarm state    */
    uint32_t alarms_missed;        /* alarms that beat the deadline    */
    uint32_t alarm_active;         /* 1 while a threshold is violated  */
    uint64_t last_latency_us;      /* detection latency, last alarm    */
    uint64_t worst_latency_us;     /* detection latency, worst so far  */
    int32_t  cur_hr;
    int32_t  cur_spo2;
};

struct inject_msg {
    uint16_t type;                 /* MSG_INJECT */
    uint16_t reserved;
    int32_t  mode;                 /* 1 = spike on, 0 = spike off      */
};

/* ---- alarm thresholds (design.md section 2.1) ---- */
#define HR_HIGH            120
#define HR_LOW             40
#define SPO2_LOW           90

/* Per-sample deadline for the alarm path, in microseconds.  A sample
 * whose evaluation finishes later than this after generation counts
 * as a missed alarm. */
#define ALARM_DEADLINE_US  50000u

/* ---- scheduling plan (design.md section 2.3) ---- */
#define PRIO_ALARM         40
#define PRIO_VITALS        30
#define PRIO_SUPER         20
#define PRIO_DISPLAY       10

/* sample cadence of vitalsd, milliseconds */
#define SAMPLE_PERIOD_MS   200

static inline uint64_t cycles_to_us(uint64_t delta_cycles, uint64_t cycles_per_sec)
{
    if (cycles_per_sec == 0)
        return 0;
    return (uint64_t)((delta_cycles * 1000000ull) / cycles_per_sec);
}

#endif /* MONITOR_H */
