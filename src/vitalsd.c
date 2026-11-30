/*
 * vitalsd - sensor acquisition daemon.
 *
 * Three threads:
 *   main     - the /dev/vitals resource-manager dispatch loop
 *   control  - receives MSG_INJECT (spike on/off) and heartbeat pings
 *              on the channel registered as "vitalsd"
 *   producer - every SAMPLE_PERIOD_MS builds a synthetic sample,
 *              publishes it for /dev/vitals readers, and MsgSend()s it
 *              to alarmd (which replies immediately)
 *
 * The waveform is deliberately integer-only (no libm): a slow triangle
 * drift around a healthy baseline.  In spike mode HR ramps to ~155 and
 * SpO2 falls to ~85, i.e. across both alarm thresholds.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <pthread.h>
#include <sched.h>

#include <sys/neutrino.h>
#include <sys/dispatch.h>
#include <sys/iofunc.h>
#include <sys/resmgr.h>

#include "monitor.h"

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static struct vitals_sample g_current;   /* latest sample, for readers */
static volatile int g_spike = 0;         /* fault-injection switch     */
static uint32_t g_seq = 0;

/* ------------------------------------------------------------------ */
/* resource manager: read() returns the latest sample struct          */
/* ------------------------------------------------------------------ */

static struct vitals_sample g_readbuf;   /* dispatch loop is 1 thread  */

static int io_read(resmgr_context_t *ctp, io_read_t *msg, void *ocb_v)
{
    iofunc_ocb_t *ocb = (iofunc_ocb_t *)ocb_v;
    int status;
    int nonblock = 0;

    if ((status = iofunc_read_verify(ctp, msg, ocb, &nonblock)) != EOK)
        return status;
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE)
        return ENOSYS;

    /* one struct per read, starting at offset 0 */
    if (ocb->offset > 0) {
        _IO_SET_READ_NBYTES(ctp, 0);
        return _RESMGR_NPARTS(0);
    }

    pthread_mutex_lock(&g_lock);
    g_readbuf = g_current;
    pthread_mutex_unlock(&g_lock);

    int nbytes = msg->i.nbytes;
    if (nbytes > (int)sizeof(g_readbuf))
        nbytes = sizeof(g_readbuf);

    SETIOV(ctp->iov, &g_readbuf, nbytes);
    _IO_SET_READ_NBYTES(ctp, nbytes);
    ocb->offset += nbytes;
    return _RESMGR_NPARTS(1);
}

/* ------------------------------------------------------------------ */
/* producer thread                                                    */
/* ------------------------------------------------------------------ */

/* triangle wave: period steps, returns -amp..+amp */
static int tri(unsigned step, unsigned period, int amp)
{
    unsigned ph = step % period;
    unsigned half = period / 2;
    if (ph < half)
        return (int)((ph * (unsigned)(2 * amp)) / half) - amp;
    return amp - (int)(((ph - half) * (unsigned)(2 * amp)) / half);
}

static void *producer(void *arg)
{
    (void)arg;
    int coid_alarm = -1;
    int hr = 72, spo2 = 98;

    for (;;) {
        struct vitals_sample s;
        memset(&s, 0, sizeof(s));

        pthread_mutex_lock(&g_lock);
        int spike = g_spike;
        pthread_mutex_unlock(&g_lock);

        /* waveform state */
        if (spike) {
            if (hr < 155)   hr += 9;
            if (spo2 > 85)  spo2 -= 2;
        } else {
            int base_hr = 72 + tri(g_seq, 120, 6);
            if (hr > base_hr)      hr -= 7;
            else if (hr < base_hr) hr += 3;
            if (spo2 < 98) spo2 += 1;
        }

        s.seq      = ++g_seq;
        s.hr       = hr + tri(g_seq, 7, 1);
        s.spo2     = spo2;
        s.resp     = 14 + tri(g_seq, 50, 3);
        s.sys      = 118 + tri(g_seq, 90, 7);
        s.dia      = 76 + tri(g_seq, 90, 5);
        s.t_cycles = ClockCycles();

        pthread_mutex_lock(&g_lock);
        g_current = s;
        pthread_mutex_unlock(&g_lock);

        /* hand the sample to the alarm engine; it replies at once */
        if (coid_alarm == -1)
            coid_alarm = name_open(NAME_ALARM, 0);
        if (coid_alarm != -1) {
            struct sample_msg m;
            long reply = 0;
            m.type = MSG_SAMPLE;
            m.reserved = 0;
            m.sample = s;
            if (MsgSend(coid_alarm, &m, sizeof(m), &reply, sizeof(reply)) == -1) {
                ConnectDetach(coid_alarm);
                coid_alarm = -1;   /* alarmd restarted? re-open next time */
            }
        }

        delay(SAMPLE_PERIOD_MS);
    }
    return NULL;
}

/* ------------------------------------------------------------------ */
/* control thread: inject messages + heartbeat pings                  */
/* ------------------------------------------------------------------ */

static void *control(void *arg)
{
    (void)arg;
    name_attach_t *att = name_attach(NULL, NAME_VITALS, 0);
    if (att == NULL) {
        perror("vitalsd: name_attach");
        return NULL;
    }
    int coid_super = -1;

    union {
        struct inject_msg inject;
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
                    MsgSendPulse(coid_super, 10, PULSE_HB_PONG, CHILD_VITALS) == -1) {
                    ConnectDetach(coid_super);
                    coid_super = -1;
                }
            }
            continue;
        }
        if (buf.inject.type == MSG_INJECT) {
            pthread_mutex_lock(&g_lock);
            g_spike = buf.inject.mode ? 1 : 0;
            pthread_mutex_unlock(&g_lock);
            fprintf(stderr, "vitalsd: spike %s\n", buf.inject.mode ? "ON" : "OFF");
        }
        MsgReply(rcvid, 0, NULL, 0);
    }
    return NULL;
}

/* ------------------------------------------------------------------ */

int main(int argc, char **argv)
{
    (void)argc; (void)argv;

    struct sched_param sp;
    memset(&sp, 0, sizeof(sp));
    sp.sched_priority = PRIO_VITALS;
    sched_setscheduler(0, SCHED_FIFO, &sp);

    /* sane baseline before the first tick */
    memset(&g_current, 0, sizeof(g_current));
    g_current.hr = 72; g_current.spo2 = 98; g_current.resp = 14;
    g_current.sys = 118; g_current.dia = 76;

    pthread_t th;
    pthread_create(&th, NULL, control, NULL);
    pthread_create(&th, NULL, producer, NULL);

    /* resource manager at /dev/vitals */
    dispatch_t *dpp = dispatch_create();
    if (dpp == NULL) { perror("vitalsd: dispatch_create"); return 1; }

    resmgr_attr_t rattr;
    memset(&rattr, 0, sizeof(rattr));
    rattr.nparts_max = 1;
    rattr.msg_max_size = 2048;

    static resmgr_connect_funcs_t connect_funcs;
    static resmgr_io_funcs_t io_funcs;
    static iofunc_attr_t attr;

    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &connect_funcs,
                     _RESMGR_IO_NFUNCS, &io_funcs);
    io_funcs.read = io_read;
    iofunc_attr_init(&attr, S_IFCHR | 0666, NULL, NULL);

    if (resmgr_attach(dpp, &rattr, "/dev/vitals", _FTYPE_ANY, 0,
                      &connect_funcs, &io_funcs, &attr) == -1) {
        perror("vitalsd: resmgr_attach /dev/vitals");
        return 1;
    }
    printf("vitalsd: /dev/vitals up (prio %d)\n", PRIO_VITALS);
    fflush(stdout);

    dispatch_context_t *ctp = dispatch_context_alloc(dpp);
    for (;;) {
        if ((ctp = dispatch_block(ctp)) == NULL)
            continue;
        dispatch_handler(ctp);
    }
    return 0;
}
