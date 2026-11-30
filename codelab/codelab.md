# Build a Crash-Proof Patient Monitor on QNX 8.0

**Resource managers, native message passing, priority scheduling, and a
watchdog that restarts your UI — while the alarms never miss.**

This is a hands-on tutorial. You will build, step by step, a simulated
bedside patient monitor made of four cooperating processes on the
QNX 8.0 microkernel, running in QEMU:

| Process | Role |
|---|---|
| `vitalsd` | Sensor daemon. Publishes synthetic vital signs (HR, SpO2, respiration, BP) as a QNX **resource manager** at `/dev/vitals`, and sends every sample to the alarm engine. |
| `alarmd` | Alarm engine. Receives samples over **native message passing**, evaluates thresholds at the **highest priority** in the system, and measures its own detection latency with the CPU cycle counter. |
| `displayd` | Terminal UI. The most complex, most expendable process — the one you will kill at the end. |
| `supervisord` | Hand-rolled watchdog. Starts the other three, watches them with **heartbeat pulses**, detects death, and restarts whatever died. |

The payoff is in Step 6: you inject a fake cardiac event, then
`kill -9` the display *while a second event fires* — and watch the
alarm engine catch it on deadline anyway, because on a microkernel a
crashed process takes nothing with it.

**Who this is for:** a competent C developer with no QNX experience.
Everything is built with the free non-commercial QNX SDP 8.0 license
on a Linux host; no hardware is needed.

**A note on the numbers in this tutorial.** Every latency figure
quoted below was measured on the reference build inside QEMU running
under **TCG software emulation** (the host had no `/dev/kvm`). Treat
them as *emulated-QEMU figures*: the absolute values will differ on
your machine, and they are not bare-metal QNX numbers. The comparison
that matters — worst-case alarm latency before, during, and after a
process crash — is the result to reproduce.

**Conventions.** Host commands run on Linux. Guest commands run on
the QNX serial console. Code excerpts are taken from the project's
real sources (`project/src/`, `project/tools/`, `project/common/`);
where an excerpt is trimmed or a step uses a simplified stand-alone
variant, the text says so.

---

## Step 0 — Get the free license and install SDP 8.0

**Goal:** a working headless SDP 8.0 toolchain, without falling into
the three traps that cost us real time.

QNX is not a public download. The free "QNX Everywhere"
non-commercial license is real and sufficient for everything here,
but the path has gates. In order:

1. **Register a myQNX account** at <https://www.qnx.com> (the
   "myQNX Account Center"). You will get an activation email; click
   the link or enter the activation key. Note: the registration
   password accepts letters and digits only.
2. **Request the free license** at <https://www.qnx.com/getqnx>.
   Tick the Development License Agreement and submit. The license is
   *deposited into your account* asynchronously — QNX says up to
   30 minutes; you get an email when it lands.
3. **Accept *and* Deploy the license** in the License Manager at
   <https://www.qnx.com/account/dashboard/>: select the
   "QNX Software Development Platform 8.0 … Non-Commercial" product,
   click **Accept License**, then open its **Users** field, click
   **Deploy**, enter your own account email, and **Save**.
   > **Trap 1.** A license that is merely *in* your account is not
   > usable. Until it shows Status **Deployed** with your email as a
   > user, the installer tooling below cannot see it.
4. **Download the QNX Software Center** (the package manager) from
   the download center while signed in: *QNX Software Center 2.0.4 —
   Linux Hosts*, a ~100 MB self-extracting `.run` file
   (`qnx-setup-2.0.4-…-linux.run`).
5. **Install the Software Center headless:**
   ```sh
   chmod +x qnx-setup-2.0.4-*-linux.run
   ./qnx-setup-2.0.4-*-linux.run force-override disable-auto-start \
       agree-to-license-terms ~/qnxsoftwarecenter
   ```
   The command-line tool is
   `~/qnxsoftwarecenter/qnxsoftwarecenter_clt` (version 2.0.4 in our
   install). Add the license key from your Registered Products page:
   ```sh
   CLT=~/qnxsoftwarecenter/qnxsoftwarecenter_clt
   $CLT -addLicenseKey <your-license-key>
   $CLT -listLicenseKeys     # expect: your SDP 8.0 license, "Activated"
   ```
6. **Sync the package repository, then install the SDP.** This is
   where the remaining two traps live:
   > **Trap 2.** The CLT refuses to sync the remote repository
   > without your myQNX credentials, passed on the command line.
   > Without them you get `Server synchronization failed: Request
   > requires authorization` and `Credentials for myQNX are required
   > … use -myqnx.user, -myqnx.password`. There is no credential-free
   > path. (Security note: a password on a command line can leak into
   > tool logs — in our install, the Software Center's Eclipse
   > workspace log recorded one invocation verbatim and we deleted
   > that file afterwards. Prefer a temporary password for the
   > install session, and check `~/.qnx/swupdate/.metadata/.log`
   > when you are done.)
   > **Trap 3.** `com.qnx.sdp/8.0` is a *mirror selector*, not an
   > installable package, and a baseline-only mirror lacks the
   > metadata the installer needs. Do a full mirror first, then
   > install the root package `com.qnx.qnx800`.

   ```sh
   CREDS="-myqnx.user you@example.com -myqnx.password <password>"
   $CLT $CREDS -mirror
   $CLT $CREDS -installBaseline com.qnx.qnx800 -destination ~/qnx800
   $CLT -verifyInstallation    # expect: "Errors: 0"
   ```
   Our install took ~9 minutes and 3.6 GB: the core SDP (host tools
   plus x86_64 and aarch64le targets). You do **not** need the
   Momentics IDE group for this tutorial (everything is command-line),
   and you should skip the package `com.qnx.qnx800.quickstart.qemu`
   (~20 GB) — Step 1 builds a QEMU image with `mkqnximage` instead.
7. **Load the environment** in every shell that builds QNX code:
   ```sh
   source ~/qnx800/qnxsdp-env.sh
   ```

**You should see:** `qcc` and `mkqnximage` on your PATH after step 7,
and `-verifyInstallation` reporting 0 errors after step 6.

**Host used for the reference build:** Ubuntu 24.04 x86_64,
`qemu-system-x86` 8.2.2, no `/dev/kvm` (TCG emulation), guest capped
at 2 vCPU / 2 GB RAM.

---

## Step 1 — Hello, microkernel: a process in a QEMU image

**Goal:** boot a stock QNX 8.0 QEMU image and run your own compiled
process inside it.

QNX targets are not "installed" onto a running system the way Linux
packages are; for QEMU you build a bootable image with `mkqnximage`
and bake your binaries into it. Every code iteration in this tutorial
is therefore: **compile on the host → rebuild the image → reboot the
guest.** Under emulation a boot takes under a minute, so the loop is
tolerable — and it is exactly how the final project ships.

1. Generate the stock image and build tree (once):
   ```sh
   mkdir -p ~/qnxwork/qemu-build && cd ~/qnxwork/qemu-build
   source ~/qnx800/qnxsdp-env.sh
   mkqnximage --type=qemu --arch=x86_64 \
     --ssh-ident=/home/$USER/.ssh/id_ed25519.pub --build
   ```
   > `--ssh-ident` must be an **absolute path** — the tool does not
   > expand `~`. Outputs land in `output/` (`ifs.bin`, `disk-qemu`,
   > `disk-qemu.vmdk`), and the tree gains a `local/snippets/`
   > directory you will edit in a moment. `mkqnximage` also generates
   > a `runimage` script for booting what it built.
2. Write the world's smallest QNX program (it is just C — the
   microkernel part comes later):
   ```c
   /* hello.c */
   #include <stdio.h>
   int main(void)
   {
       printf("hello from QNX\n");
       return 0;
   }
   ```
   Compile it with the SDP cross-compiler, the same invocation the
   project Makefile uses for every binary:
   ```sh
   qcc -Vgcc_ntox86_64 -Wall -Wextra -O2 -o hello hello.c
   ```
3. Bake it into the image. Files listed in
   `local/snippets/system_files.custom` are copied into the guest's
   system partition. Add one line (format copied from the real
   project file):
   ```
   [perms=555] bin/hello=/home/you/qnxwork/hello
   ```
   (`bin/<name>` lands as `/system/bin/<name>` in the guest.)
4. Rebuild the image — this exact command is the project's rebuild
   step for the rest of the tutorial:
   ```sh
   cd ~/qnxwork/qemu-build
   source ~/qnx800/qnxsdp-env.sh
   mkqnximage --type=qemu --arch=x86_64 \
     --ssh-ident=/home/$USER/.ssh/id_ed25519.pub \
     --build --clean --noprompt
   ```
5. Boot the guest with the generated `runimage` script, capping the
   guest at 2 vCPU / 2 GB. Work on the **serial console**.

**You should see:** startup completing (our reference boot printed
`Startup complete`, then a root shell) and:

```text
# uname -a
QNX noname 8.0.0 2026/10/30-09:10:05EDT x86pc x86_64
# /system/bin/hello
hello from QNX
```

(The `uname` timestamp is the image build stamp; yours will differ.)

> **Emulation caveat we hit:** in this image under TCG, `sshd`
> crashed at startup (`Memory fault (core dumped)` right after
> `Starting sshd`), so SSH into the guest was unusable. The serial
> console is the reliable access path for everything in this
> tutorial — do not burn time debugging SSH.

**Try this:** run `pidin` in the guest. Everything you see —
`procnto` (the microkernel plus process manager), the disk and
console drivers, your shell — is a separate process. There is no
monolithic kernel image hiding underneath; that is the whole point
of the architecture the next steps exploit.

---

## Step 2 — Turn the sensor into a resource manager: `/dev/vitals`

**Goal:** publish data the QNX way — as a device that any process can
`open()` and `read()`, with no shared memory and no custom protocol.

On QNX, user processes provide most "drivers". A **resource manager**
registers a path in the namespace (here `/dev/vitals`) and answers
the standard POSIX I/O messages behind it. Clients need no library
and no knowledge of the server: they just read a struct.

All four processes share one header, `common/monitor.h`. The part
that matters here is the sample layout (excerpt, trimmed):

```c
struct vitals_sample {
    uint32_t seq;        /* monotonically increasing sample number   */
    int32_t  hr;         /* heart rate, bpm                          */
    int32_t  spo2;       /* blood oxygen saturation, %               */
    int32_t  resp;       /* respiration rate, breaths/min            */
    int32_t  sys;        /* systolic BP, mmHg                        */
    int32_t  dia;        /* diastolic BP, mmHg                       */
    uint64_t t_cycles;   /* ClockCycles() when the sample was made   */
};
```

The read handler is the heart of `vitalsd` (real code from
`src/vitalsd.c`; it serves the latest sample, one struct per read,
starting at offset 0):

```c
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
    g_readbuf = g_current;          /* latest sample, kept by a
                                       producer thread (Step 3) */
    pthread_mutex_unlock(&g_lock);

    int nbytes = msg->i.nbytes;
    if (nbytes > (int)sizeof(g_readbuf))
        nbytes = sizeof(g_readbuf);

    SETIOV(ctp->iov, &g_readbuf, nbytes);
    _IO_SET_READ_NBYTES(ctp, nbytes);
    ocb->offset += nbytes;
    return _RESMGR_NPARTS(1);
}
```

> **SDP 8.0 detail:** `iofunc_read_verify()` takes **four** arguments
> in 8.0 — `(ctp, msg, ocb, &nonblock)`. Older examples showing the
> classic two-argument form will not compile.

Registering the device is the standard resmgr/iofunc boilerplate
(real code from `vitalsd`'s `main()`, trimmed):

```c
dispatch_t *dpp = dispatch_create();

resmgr_attr_t rattr;
memset(&rattr, 0, sizeof(rattr));
rattr.nparts_max = 1;
rattr.msg_max_size = 2048;

static resmgr_connect_funcs_t connect_funcs;
static resmgr_io_funcs_t      io_funcs;
static iofunc_attr_t          attr;

iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &connect_funcs,
                 _RESMGR_IO_NFUNCS, &io_funcs);
io_funcs.read = io_read;                    /* only read is ours */
iofunc_attr_init(&attr, S_IFCHR | 0666, NULL, NULL);

resmgr_attach(dpp, &rattr, "/dev/vitals", _FTYPE_ANY, 0,
              &connect_funcs, &io_funcs, &attr);

dispatch_context_t *ctp = dispatch_context_alloc(dpp);
for (;;) {
    if ((ctp = dispatch_block(ctp)) == NULL)
        continue;
    dispatch_handler(ctp);
}
```

*Simplification for this step:* in the full `vitalsd`, a separate
producer thread refreshes `g_current` five times a second (you will
meet it in Step 3) and a mutex guards it, as the comment in `io_read`
says. To run this step standalone, fill `g_current` with fixed values
before the dispatch loop — the read path you are learning is
identical either way.

The client is the point of the exercise: it is 25 lines of plain
POSIX, and it is the project's real `tools/vitalscat.c` verbatim
(minus its header comment):

```c
#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>
#include "monitor.h"

int main(void)
{
    int fd = open("/dev/vitals", O_RDONLY);
    if (fd == -1) { perror("vitalscat: open /dev/vitals"); return 1; }

    struct vitals_sample s;
    ssize_t n = read(fd, &s, sizeof(s));
    if (n != (ssize_t)sizeof(s)) { perror("vitalscat: read"); return 1; }

    printf("sample #%u: HR %d bpm, SpO2 %d %%, Resp %d /min, BP %d/%d mmHg\n",
           s.seq, s.hr, s.spo2, s.resp, s.sys, s.dia);
    return 0;
}
```

**Run it:** add `vitalsd` and `vitalscat` to `system_files.custom`
(Step 1's mechanism), rebuild the image, boot, then in the guest:

```sh
/system/bin/vitalsd &        # or start it from a shell script
/system/bin/vitalscat
```

**You should see** one live sample per invocation — in the reference
run (with the Step 3 producer active, so values move):

```text
sample #59: HR 79 bpm, SpO2 98 %, Resp 14 /min, BP 118/76 mmHg
```

**Try this:** `cat /dev/vitals` — you get raw binary, because the
device serves a struct, not text. That is normal for this design and
exactly why a typed client like `vitalscat` exists.

---

## Step 3 — Native message passing between two processes

**Goal:** connect the sensor to the alarm engine with QNX's native,
synchronous message passing — processes found **by name**, not by
pid, with no sockets and no shared memory.

Message passing is the microkernel's one fundamental IPC mechanism:
`MsgSend()` blocks the sender until the receiver `MsgReceive()`s and
`MsgReply()`s. Everything else in this tutorial — resource managers,
pulses — is built on or beside it.

First, a shared protocol. Every message starts with a type field
(real excerpt from `common/monitor.h`):

```c
#define MSG_SAMPLE       0x0100  /* vitalsd  -> alarmd : one sample    */
#define MSG_QUERY_STATS  0x0101  /* displayd -> alarmd : stats request */
#define MSG_INJECT       0x0102  /* inject   -> vitalsd : spike control */
#define MSG_RESET_STATS  0x0103  /* inject   -> alarmd : zero counters */

struct sample_msg {
    uint16_t type;                 /* MSG_SAMPLE */
    uint16_t reserved;
    struct vitals_sample sample;
};
```

The receiver, `alarmd`, registers a global name and runs one receive
loop (real code from `src/alarmd.c`, trimmed to the sample path —
the full loop also answers stats queries and heartbeat pulses):

```c
name_attach_t *att = name_attach(NULL, NAME_ALARM, 0);   /* "alarmd" */

union {
    struct sample_msg sample;
    struct query_msg  query;
    struct _pulse     pulse;
} buf;

for (;;) {
    rcvid_t rcvid = MsgReceive(att->chid, &buf, sizeof(buf), NULL);
    if (rcvid == -1)
        continue;
    if (rcvid == 0) { /* a pulse arrived — Step 5 */ continue; }

    uint16_t type = *(uint16_t *)&buf;
    if (type == MSG_SAMPLE) {
        const struct vitals_sample *s = &buf.sample.sample;
        /* ... evaluate thresholds (Step 4) ... */
        long ok = 0;
        MsgReply(rcvid, ok, NULL, 0);      /* reply immediately */
    } else {
        MsgReply(rcvid, -1, NULL, 0);
    }
}
```

The sender is `vitalsd`'s producer thread. It stamps each sample,
stores it for `/dev/vitals` readers, and hands it to the alarm
engine (real code from `src/vitalsd.c`, trimmed):

```c
s.seq      = ++g_seq;
s.hr       = hr + tri(g_seq, 7, 1);
s.spo2     = spo2;
s.resp     = 14 + tri(g_seq, 50, 3);
s.sys      = 118 + tri(g_seq, 90, 7);
s.dia      = 76 + tri(g_seq, 90, 5);
s.t_cycles = ClockCycles();          /* generation stamp — Step 4 */

pthread_mutex_lock(&g_lock);
g_current = s;                       /* for /dev/vitals readers */
pthread_mutex_unlock(&g_lock);

if (coid_alarm == -1)
    coid_alarm = name_open(NAME_ALARM, 0);        /* find "alarmd" */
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

delay(SAMPLE_PERIOD_MS);             /* 200 ms — samples at 5 Hz */
```

Three design points worth stealing:

- **Reply immediately.** `alarmd` does its (tiny) evaluation and
  replies at once, so `vitalsd`'s producer never stalls behind alarm
  logic. A blocked sender is a design smell on a real-time path.
- **Names, not pids.** `name_open("alarmd")` finds whoever currently
  owns the name. When `alarmd` is restarted by the supervisor in
  Step 5 it has a new pid — and `vitalsd` reconnects by name without
  being told. Notice the failure path above: a failed `MsgSend`
  drops the connection and the next sample re-opens it. That is what
  makes restart-by-name work.
- **One channel, many message types.** Samples, queries, and pulses
  all arrive on the same `MsgReceive()`; `rcvid == 0` means "pulse",
  anything else is a message whose first field says what it is.

**Run it:** bake `vitalsd`, `alarmd`, and the `inject` tool (below)
into the image, boot, and start the daemons in the guest:

```sh
/system/bin/alarmd &     # prints: alarmd: up (prio 40, cycles/sec ...)
/system/bin/vitalsd &    # prints: vitalsd: /dev/vitals up (prio 30)
/system/bin/inject stats
```

**You should see** the stats reply come back over the same message
mechanism (real output format from `tools/inject.c`, which sends
`MSG_QUERY_STATS` to `alarmd` by name):

```text
stats: raised=0 missed=0 active=0 last_us=0 worst_us=0
```

All zeros — no sample has crossed a threshold yet. Fixing that is
Step 4.

**Try this:** `inject spike`. It sends `MSG_INJECT` to `vitalsd` by
name; the producer ramps HR toward ~155 and SpO2 down to ~85.
`inject clear` returns to the healthy baseline. (The waveform itself
is integer-only triangle drift — no libm, no floating point — in the
real `vitalsd.c`.)

---

## Step 4 — Priorities and proof: measuring alarm latency with `ClockCycles()`

**Goal:** make the alarm path the highest-priority work in the
system, and *measure* — end to end, in microseconds — how long a
dangerous sample takes to be detected.

QNX scheduling is priority-based and preemptive: a ready
higher-priority thread runs, now. The project fixes a priority plan
in `monitor.h` and every daemon sets it at startup:

```c
#define PRIO_ALARM         40    /* highest: the safety path        */
#define PRIO_VITALS        30
#define PRIO_SUPER         20
#define PRIO_DISPLAY       10    /* lowest: expendable              */
```

Setting it is POSIX (real code from `src/alarmd.c`; `vitalsd`,
`supervisord`, and `displayd` do the same with their own constants):

```c
struct sched_param sp;
memset(&sp, 0, sizeof(sp));
sp.sched_priority = PRIO_ALARM;
sched_setscheduler(0, SCHED_FIFO, &sp);
```

> **SDP 8.0 detail:** QNX's native `SchedSet()` has a different
> signature in 8.0 than in older documentation. The project uses
> `sched_setscheduler()` throughout — priorities 10–40 sit far
> inside the valid range, and `SCHED_FIFO` gives the alarm loop
> run-to-completion behaviour.

The measurement is the elegant part. Both processes read the **same
hardware cycle counter**, so a timestamp taken in `vitalsd` at
sample generation (`s.t_cycles = ClockCycles()`, Step 3) can be
subtracted from `ClockCycles()` in `alarmd` after evaluation —
a genuine end-to-end latency of the whole alarm path: message
delivery, scheduling, and threshold logic. Here is the complete
evaluation block (real code from `src/alarmd.c`):

```c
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
}
```

with the thresholds and deadline from `monitor.h`:

```c
#define HR_HIGH            120
#define HR_LOW             40
#define SPO2_LOW           90
#define ALARM_DEADLINE_US  50000u   /* 50 ms per sample, else "missed" */
```

and `cps` read once from the syspage at startup
(`SYSPAGE_ENTRY(qtime)->cycles_per_sec`), feeding the shared
converter `cycles_to_us()` in `monitor.h`. A "missed" alarm is not a
vibe — it is a sample whose measured latency beat 50 ms.

**Run it:** with `vitalsd` and `alarmd` running (Step 3):

```sh
/system/bin/inject spike     # HR ramps to ~155, SpO2 falls to ~85
/system/bin/inject stats
/system/bin/inject clear
```

**You should see** `raised=1`, `active=1` during the spike, and real
microsecond figures. From the reference build's frozen measurement
run (emulated QEMU, TCG): per-alarm detection latencies of
**66–171 µs**, with a worst case of **572 µs** across five
spike/clear cycles — against the 50,000 µs deadline. In an earlier
milestone run the worst case was 205 µs. Expect your numbers to
differ; expect them to be nowhere near the deadline.

**Try this:** rebuild `alarmd` with `PRIO_ALARM` set *below*
`displayd`'s priority and add a busy display. The worst-case number
moves. That is the scheduling plan doing measurable work, not
decoration.

---

## Step 5 — Pulses and a supervisor that restarts the dead

**Goal:** a watchdog that starts the other processes, notices within
a fraction of a second when one dies, and restarts it — using
pulses, `waitpid`, and `posix_spawn`, with no shared state.

A **pulse** is a tiny, non-blocking kernel notification: a code plus
a 32-bit value, delivered to a channel and received by the same
`MsgReceive()` loop as messages (where it shows up as `rcvid == 0`).
Pulses are the right tool for "are you alive?" — the sender never
blocks, and a dead peer cannot wedge the watchdog.

The protocol (real excerpt from `common/monitor.h`; pulse codes must
fit in 0–127):

```c
#define PULSE_HB_PING    0x41    /* supervisord -> child : "are you up?" */
#define PULSE_HB_PONG    0x42    /* child -> supervisord : "I am"        */
#define PULSE_TICK       0x43    /* supervisord's own 500 ms timer       */

#define CHILD_VITALS     0
#define CHILD_ALARM      1
#define CHILD_DISPLAY    2
```

Each child answers a PING with a PONG carrying its child id. This is
`vitalsd`'s control thread (real code, trimmed); `alarmd` and
`displayd` contain the same pattern:

```c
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
```

The supervisor drives everything from a 500 ms timer pulse on its
own channel. One non-obvious detail (real code from
`src/supervisord.c`): a timer cannot fire a pulse at a *channel* —
it needs a **connection**, so the supervisor attaches a side-channel
connection to its own channel first:

```c
int tick_coid = ConnectAttach(ND_LOCAL_NODE, 0, att->chid,
                              _NTO_SIDE_CHANNEL, 0);
struct sigevent ev;
SIGEV_PULSE_INIT(&ev, tick_coid, 10, PULSE_TICK, 0);
timer_t timerid;
timer_create(CLOCK_MONOTONIC, &ev, &timerid);
struct itimerspec its;
memset(&its, 0, sizeof(its));
its.it_value.tv_nsec = 500 * 1000 * 1000L;
its.it_interval = its.it_value;
timer_settime(timerid, 0, &its, NULL);
```

On every tick the supervisor does three things per child: reap it if
it died, PING it, and check how long it has been silent. Death
detection is deliberately boring — `waitpid(WNOHANG)` polled on the
tick, no signal handler, detection latency bounded by one 500 ms
tick (real code, trimmed):

```c
pid_t w = waitpid(c->pid, &status, WNOHANG);
if (w == c->pid) {
    char how[32];
    if (WIFSIGNALED(status))
        snprintf(how, sizeof(how), "signal %d", WTERMSIG(status));
    /* ... exit-status cases ... */
    log_event("FAULT", "%s died (%s)", c->name, how);
    if (c->coid != -1) { ConnectDetach(c->coid); c->coid = -1; }
    c->pid = -1;
    delay(200);
    spawn_child(c);            /* posix_spawn; logs RESTART + new pid */
    continue;
}
```

A child that stays alive but stops answering for more than 3 s is
logged as `SUSPECT` — heartbeats catch hangs, `waitpid` catches
deaths. Children are started with `posix_spawn()`, each with its
stdout/stderr redirected to `/tmp/<name>.log` (in camera mode the
display instead inherits the console — Step 6). Every event is one
short, monotonic-timestamped line:

```text
[t=   6.771] START   vitalsd pid=290836
[t=  32.253] FAULT   displayd died (signal 9)
[t=  32.465] RESTART displayd pid=716802
```

**Run it:** bake all four daemons into the image, boot, and let the
supervisor bring the system up:

```sh
/system/bin/supervisord &
pidin arg | grep -E 'vitalsd|alarmd|displayd|supervisord'
kill -9 <displayd pid from pidin>
cat /tmp/supervisord.log
```

**You should see** all four processes under `pidin`, and — after the
kill — a `FAULT` line followed by a `RESTART` line with a *new* pid.
In the reference runs the FAULT → RESTART gap measured **212 ms,
281 ms, and 212 ms** across three kills (emulated QEMU): one tick to
notice, one `posix_spawn` to recover. And because `vitalsd` finds
`alarmd` — and the display finds everyone — *by name* (Step 3), the
restarted process rejoins the system with no rewiring.

**Try this:** `kill -9` `alarmd` instead. Watch `vitalsd`'s next
`MsgSend` fail, drop its connection, and re-open `alarmd` by name
once the supervisor has restarted it. The system heals around the
safety path, too — it just matters less, because nothing else can
take the safety path down in the first place.

---

## Step 6 — The full monitor, and the kill-the-display demo

**Goal:** assemble all four processes into a system that starts
itself at boot, then run the demo the whole design exists for.

The display process closes the loop. Every 500 ms `displayd`:

- `read()`s the latest sample from `/dev/vitals` (Step 2),
- queries `alarmd` with `MSG_QUERY_STATS` (Step 3),
- redraws one ANSI frame: current vitals, an `ALARM ACTIVE` banner
  when a threshold is violated, and the latency panel — alarms
  raised, alarms missed, last and worst-case detection latency
  (Step 4).

It runs at the lowest priority and is deliberately expendable.
Nothing in the alarm path ever waits on it.

**Assemble it.** Build everything on the host (the project's real
Makefile; `qcc -Vgcc_ntox86_64 -Wall -Wextra`, no warnings):

```sh
source ~/qnx800/qnxsdp-env.sh
cd project
make        # -> build/{vitalsd,alarmd,displayd,supervisord,inject,vitalscat}
```

Bake all six binaries into the image via
`local/snippets/system_files.custom` (real lines from the project):

```
[perms=555] bin/vitalsd=/path/to/project/build/vitalsd
[perms=555] bin/alarmd=/path/to/project/build/alarmd
[perms=555] bin/displayd=/path/to/project/build/displayd
[perms=555] bin/supervisord=/path/to/project/build/supervisord
[perms=555] bin/inject=/path/to/project/build/inject
[perms=555] bin/vitalscat=/path/to/project/build/vitalscat
```

Make the supervisor the boot-time composition point by appending to
`local/snippets/post_start.custom` (real lines):

```sh
echo "=== Starting Crash-Proof Patient Monitor (supervisord) ==="
/system/bin/supervisord >/tmp/supervisord.log 2>&1 &
```

Rebuild the image (Step 1's command) and boot. The monitor is
already running when the shell appears.

**Run the demo sequence** on the guest console:

```sh
pidin arg | grep -E 'vitalsd|alarmd|displayd|supervisord'
/system/bin/vitalscat            # one live sample from /dev/vitals
/system/bin/inject spike         # HR ramps to ~155, SpO2 falls to ~85
tail -n 20 /tmp/display.log      # ALARM ACTIVE + measured latency
/system/bin/inject clear         # back to healthy baseline
kill -9 <displayd pid>           # the moment of truth
cat /tmp/supervisord.log         # FAULT ... RESTART, new pid
```

For a live screen instead of log files, use camera mode:
`supervisord fg` spawns the display with `-f`, inheriting the
console, so frames paint the screen directly and the frame gains a
Supervisor section showing the newest `FAULT`/`RESTART` lines
between repaints. (Implementation note from the real build: camera
mode inherits the supervisor's stdout rather than opening
`/dev/console`, because in this QEMU image `/dev/console` is not
the serial port — frames opened on it never reach the console.)

**You should see** — and should reproduce with your own measurement —
the three-way comparison. Protocol: zero the counters with
`inject reset` before each phase; phase A is five spike/clear cycles
with the display up; phase B is three repetitions of *kill the
display, then immediately inject a spike during the outage*; phase C
is five more spike/clear cycles after the restart. Reference results
(frozen build, emulated QEMU under TCG, guest 2 vCPU / 2 GB,
50 ms deadline):

| Phase | Worst-case alarm latency | Alarms raised | Missed |
|---|---|---|---|
| A — baseline | 572 µs (0.572 ms) | 5 | 0 |
| B — display killed, spike during outage | 213 µs (0.213 ms) | 3 | 0 |
| C — after supervisor restart | 283 µs (0.283 ms) | 5 | 0 |

Read that table carefully: the phase where the display was *dead*
has the **lowest** worst-case latency of the three. That is not a
typo — it is the microkernel argument in one row. The display's
crash freed CPU and removed a client from the system, and the alarm
path, which shares no memory, no locks, and no fate with the
display, simply kept its deadlines. Across every run of the
reference build, every measured latency stayed at least 80× inside
the 50 ms deadline, with zero missed alarms — including the spikes
fired into the outage, which `alarmd` detected and logged while
there was no display alive to show them.

**Try this:** run phase B with the spike injected *before* the kill
instead of after, then read the restarted display's first frame: the
alarm state it queries from `alarmd` already includes the event it
"missed" visually. The display is a view. The truth lives in the
alarm engine.

---

## What to try next

- **A second, independent recovery layer.** Register the display
  with QNX's High Availability Manager (HAM) alongside the
  hand-rolled supervisor, and compare detection latency and code
  size. The project deliberately shipped the hand-rolled version
  first — it is ~one file, fully observable, and its log *is* the
  demo — but HAM is the production answer.
- **A `devctl` control interface** on `/dev/vitals`, so spike
  injection (and threshold changes) go through the resource manager
  instead of a side channel message.
- **Configurable thresholds** at runtime — today they are constants
  in `monitor.h`, which is honest for a demo and insufficient for a
  product.
- **A second target.** The same sources cross-compile for
  `aarch64le`; running on real ARM hardware replaces every emulated
  number in this tutorial with a bare-metal one and is the single
  most valuable experiment you can do next.
- **Alarm annunciation** — sound, a GPIO-driven LED, or a network
  alert — driven *from* `alarmd`'s state, never from the display.

## Honest limitations

- **The numbers are emulated.** All latencies here were measured in
  QEMU under TCG software emulation on a shared host with no KVM.
  They demonstrate *boundedness and comparison* (baseline vs.
  during-crash vs. after-restart), not the absolute performance of
  QNX on hardware, which is typically far better and far less
  variable. The run-to-run spread under TCG is wide; the reference
  build's rehearsal runs produced different absolute worst cases
  (e.g. 184/336/605 µs) with the same conclusion.
- **The patient is synthetic.** All vitals are generated by an
  integer triangle-wave model in `vitalsd`. There are no real
  sensors, no real patient data, and nothing here is a medical
  device or a basis for one.
- **The supervisor restarts; it does not replicate.** State inside a
  crashed process is lost. That is acceptable for a stateless
  display and would be a design problem for the alarm engine —
  which is precisely why the architecture keeps the safety path in
  the simplest, highest-priority, most isolated process.
- **Names are local.** `name_attach()`/`name_open()` as used here
  resolve on the local node. A multi-node version needs QNX's
  networking (Qnet) and a fresh look at failure modes.
- **Guest SSH did not survive** in the reference QEMU image under
  TCG (Step 1). The serial console carried the whole project; plan
  your own workflow accordingly.

---

*Built on QNX SDP 8.0 (non-commercial license) in QEMU. Companion to
the "Crash-Proof Patient Monitor" hackathon entry: the same sources,
the same image build, the same measured runs — nothing in this
tutorial was written from memory after the fact.*
