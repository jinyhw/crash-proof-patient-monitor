# Crash-Proof Patient Monitor — QNX Global Hackathon

A simulated bedside patient monitor built as four cooperating processes
on the QNX 8.0 microkernel, running in QEMU. The design point is fault
containment: the alarm path shares no address space with the display,
so killing the display process does not delay, drop, or corrupt a
single alarm — the supervisor restarts it and the worst-case alarm
latency stays bounded. Full design: `../design.md`.

## Architecture

| Process | Priority (FIFO) | Role |
|---|---|---|
| `vitalsd` | 30 | Sensor acquisition. Resource manager at `/dev/vitals` serving the latest synthetic sample (HR, SpO2, respiration, BP) at 5 Hz; also `MsgSend`s every sample to `alarmd`. Spike injection is a control message to this process. |
| `alarmd` | 40 (highest) | Alarm engine. Receives samples over native message passing, evaluates thresholds (HR > 120 or < 40, SpO2 < 90), replies immediately, and keeps latency statistics. Detection latency is measured end-to-end with `ClockCycles()`: sample-generation stamp (in `vitalsd`) to evaluation completion (in `alarmd`). Deadline: 50 ms per sample; later = missed. |
| `displayd` | 10 (lowest) | Terminal UI. `read()`s `/dev/vitals`, queries `alarmd` for stats, redraws an ANSI frame every 500 ms: vitals, alarm banner, alarms raised/missed, last and worst-case alarm latency. Deliberately expendable — this is the process the demo kills. With `-f` it runs in foreground/camera mode (see below): same frames to the console, plus a Supervisor section showing the newest supervisor event lines inside the frame. |
| `supervisord` | 20 | Hand-rolled watchdog. Spawns the other three (stdout/stderr to `/tmp/<name>.log`), pings each with a heartbeat pulse every 500 ms, detects death via `waitpid`, logs the fault with a monotonic timestamp, and restarts the dead process. Event lines are short and timestamped: `[t=  32.253] FAULT   displayd died (signal 9)` / `[t=  32.465] RESTART displayd pid=716802`. Started as `supervisord fg` it runs in camera mode: `displayd` is spawned with `-f`, inheriting the console, and the event lines additionally tee to `/tmp/supervisord.log` for the display's Supervisor section. |

Supporting tools: `inject spike|clear` (console fault injection),
`inject stats|reset` (print / zero `alarmd`'s counters — the phase
measurement aid used by the M2 harness), and `vitalscat` (read and
print one sample from `/dev/vitals`).

Names are registered with `name_attach()` / resolved with `name_open()`;
heartbeats are pulses (`MsgSendPulse`); there is no shared memory
between any of the processes.

## Build (host)

```sh
source ~/qnx800/qnxsdp-env.sh
cd ~/workspace/crypto/qnx/project
make            # -> build/{vitalsd,alarmd,displayd,supervisord,inject,vitalscat}
```

Clean compile with `qcc -Vgcc_ntox86_64 -Wall -Wextra`, no warnings.

## Getting the binaries into the guest image

The project is integrated into the existing mkqnximage tree at
`~/workspace/crypto/qnx/qemu-build`:

- `local/snippets/system_files.custom` adds the six binaries to the
  system partition as `/system/bin/<name>`.
- `local/snippets/post_start.custom` starts `supervisord` at the end of
  `post_startup.sh` (the supervisor is the boot-time composition point;
  it spawns the other three daemons).

Rebuild the image after `make`:

```sh
cd ~/workspace/crypto/qnx/qemu-build
source ~/qnx800/qnxsdp-env.sh
mkqnximage --type=qemu --arch=x86_64 \
  --ssh-ident=/home/hatch/.ssh/id_ed25519.pub --build --clean --noprompt
```

Outputs land in `qemu-build/output/` (`ifs.bin`, `disk-qemu`,
`disk-qemu.vmdk`). Note: `--ssh-ident` needs an absolute path; the tool
does not expand `~`.

## Running the demo sequence manually

Boot the guest the way `scripts/run_m1_test.py` does (QEMU, serial
console on a unix socket, scratch copy of the disk). On the guest
console, after boot the monitor is already running (started by
`supervisord` from `post_startup.sh`):

```sh
pidin arg | grep -E 'vitalsd|alarmd|displayd|supervisord'
/system/bin/vitalscat          # one live sample from /dev/vitals
cat /tmp/supervisord.log       # supervisor event timeline
tail -n 20 /tmp/display.log    # latest display frame
/system/bin/inject spike       # HR ramps to ~155, SpO2 falls to ~85
tail -n 20 /tmp/display.log    # ALARM ACTIVE + measured latency
/system/bin/inject clear       # back to healthy baseline
kill -9 <displayd pid>         # supervisor logs the death, restarts it
```

For an interactive (on-camera) run there are two foreground options,
both verified in the M2 rehearsals:

- `/system/bin/displayd -f` — a standalone foreground display on the
  console (the supervised one keeps running; this is the quick way to
  get frames on screen).
- Full camera mode: stop the running stack and restart the supervisor
  as `/system/bin/supervisord fg`. It spawns `displayd -f` inheriting
  the console — frames paint the screen directly, the supervisor's
  FAULT/RESTART lines print on the same console, and the frame's
  Supervisor section keeps the newest events visible between repaints.
  Note: in this image `/dev/console` is *not* the serial port, which
  is why camera mode inherits the supervisor's stdout instead of
  opening a device (found in M2 rehearsal 2, see Deviations).

## Milestone 1 boot test

```sh
python3 scripts/run_m1_test.py
```

Boots the image on a scratch disk copy, drives the checklist above
through the serial console, and saves the full console log to
`m1-boot-log.txt`. Exit code 0 = all checks passed.

### M1 results (2026-11-30, measured in the QEMU guest, TCG emulation)

`scripts/run_m1_test.py`: **9/9 checks passed** — full console log in
`m1-boot-log.txt`.

- All four processes up (`pidin`): supervisord, vitalsd, alarmd,
  displayd; `/dev/vitals` present; `vitalscat` read live sample #59
  (HR 79, SpO2 98 %).
- Supervisor timeline from its own log: vitalsd started t=6.771 s,
  alarmd t=7.095 s, displayd t=7.404 s after kernel start.
- `inject spike` (HR 161, SpO2 84 in the frame): **ALARM ACTIVE**,
  alarms raised 1, missed 0.
- **Worst-case alarm latency: 205 µs (0.205 ms)**, last-alarm latency
  131–181 µs across the run — against a 50 ms deadline, measured
  end-to-end with `ClockCycles()` under software emulation.
- `kill -9 displayd`: supervisor logged the death (wait status 9) at
  t=32.253 s and had displayd restarted (new pid) at t=32.465 s.

### Deviations / API facts verified against the installed SDP headers

- `iofunc_read_verify()` in SDP 8.0 takes four arguments
  `(ctp, msg, ocb, &nonblock)` — adjusted from the classic 2-arg form.
- `SchedSet()` in 8.0 has a POSIX-style signature; the daemons use
  `sched_setscheduler()` instead. Priorities 10–40 are far inside the
  valid range, SCHED_FIFO as planned.
- A timer pulse event needs a connection id, not a channel id:
  `supervisord` attaches a `_NTO_SIDE_CHANNEL` connection to its own
  channel for the 500 ms tick (`SIGEV_PULSE_INIT` fills `sigev_coid`).
- Supervisor death detection is `waitpid(WNOHANG)` polled on the
  500 ms tick (design.md allowed waitpid/SIGCHLD or process-manager
  notification; polling needs no signal handler and bounds detection
  latency at one tick). Heartbeat pulses run on the same tick.
- `mkqnximage --ssh-ident` must be an absolute path.
- Environment note: the shell cell used for the M1 test had lost its
  QEMU binary; `qemu-system-x86` 8.2.2 (same version as the original
  install) was reinstalled via apt to run the test.

## Milestone 2 — demo polish, measured latency comparison, freeze

```sh
python3 scripts/run_m2.py measure      # -> m2-latency-log.txt
python3 scripts/run_m2.py rehearsal1   # -> m2-rehearsal-1.txt
python3 scripts/run_m2.py rehearsal2   # -> m2-rehearsal-2.txt
```

What M2 added:

- **Foreground/camera modes.** `displayd -f` paints its frames on the
  guest serial console and embeds the newest supervisor event lines
  in the frame; `supervisord fg` spawns that display inheriting the
  console and tees its event log to `/tmp/supervisord.log`, so the
  whole demo — frames, FAULT line, RESTART line — is visible on one
  screen. The supervised background mode (boot default) is unchanged.
- **Short supervisor log lines** (`START` / `FAULT` / `RESTART` /
  `SUSPECT`, monotonic `t=` timestamps), sized to be read on camera.
- **Phase measurement support.** `alarmd` answers `MSG_RESET_STATS`;
  `inject stats` prints the counters on one line and `inject reset`
  zeroes them, so each latency phase below was measured from zeroed
  counters on a single boot of the frozen build.

### Frozen build (2026-11-30 20:03 UTC)

All M2 numbers below were measured on exactly this build. Source is
the `src/`, `tools/`, `common/` tree as of the freeze; binaries were
built with the host command in the Build section (clean, no warnings)
and baked into the image with the mkqnximage command above.

| Artifact | Bytes | SHA-256 (first 16) |
|---|---|---|
| `build/vitalsd` | 14664 | `db8b76f32925a18f` |
| `build/alarmd` | 13744 | `271f7d5ce91a3b49` |
| `build/displayd` | 14160 | `1d28c51c93fd6493` |
| `build/supervisord` | 14688 | `ad5a794791b5a0bb` |
| `build/inject` | 13640 | `a56ed0bdeedd9316` |
| `build/vitalscat` | 9352 | `219711958602a404` |
| `qemu-build/output/ifs.bin` | 10931468 | `3f6907ef125d3182` |
| `qemu-build/output/disk-qemu` | 157237760 | (raw disk extent) |

### Three-way latency comparison (measured, frozen build)

Conditions for every figure: QEMU under TCG software emulation (no
KVM on this host), guest 2 vCPU / 2 GB RAM, latency measured
end-to-end with `ClockCycles()` from sample generation in `vitalsd`
to evaluation completion in `alarmd`, alarm deadline 50 ms.
Protocol (`scripts/run_m2.py measure`, full console evidence in
`m2-latency-log.txt`): counters zeroed before each phase; phase A =
5 spike/clear cycles with the display up; phase B = 3 repetitions of
`kill -9 displayd` followed immediately by a spike injected during
the dead window, stats read after the supervisor restart; phase C =
5 spike/clear cycles after the restart.

| Phase | Worst-case alarm latency | Alarms raised | Alarms missed (>50 ms) |
|---|---|---|---|
| A — baseline (normal operation) | **572 µs (0.572 ms)** | 5 | 0 |
| B — display killed, spike during outage | **213 µs (0.213 ms)** | 3 (1 per kill) | 0 |
| C — after supervisor restart | **283 µs (0.283 ms)** | 5 | 0 |

Phase B per-repetition worst latencies: 213 µs, 161 µs, 133 µs.
Supervisor detection + restart (FAULT → RESTART in its log) took
212 ms, 281 ms and 212 ms across the three kills. Per-cycle
last-alarm latencies in phases A and C ranged 66–171 µs; the phase
worst cases are single scheduling outliers under emulation, reported
as measured — under TCG the run-to-run spread is wide (the two
rehearsals' quick three-way runs, 3 spikes per phase, gave
184/336/605 µs and 195/273/411 µs for A/B/C), and every measured
value in every run stayed at least 80× inside the 50 ms deadline
with zero missed alarms.

### Rehearsals (design.md section 3 sequence, frozen build)

- Rehearsal 1 (`m2-rehearsal-1.txt`): **8/8 checks passed** — full
  sequence plus standalone `displayd -f` foreground check.
- Rehearsal 2 (`m2-rehearsal-2.txt`): **10/10 checks passed** — full
  sequence plus `supervisord fg` camera-mode check (frames on
  console, FAULT/RESTART on console, restarted display's frames
  embedding the supervisor events).

### M2 deviations / failed attempts (recorded, then fixed)

- Rehearsal 2, attempt 1: aborted before the guest booted — the host
  `/tmp` is a 512 MB tmpfs and scratch disk copies (150 MB each) from
  earlier runs had filled it (`Errno 28` copying the disk). Cleaned
  up; `run_m2.py` now deletes its scratch copy after each run.
- Rehearsal 2, attempt 2 (pre-fix build): 9/10 — the camera-mode
  frames never reached the serial console because `supervisord fg`
  attached `displayd` to `/dev/console`, which in this image is not
  the serial port (check output preserved in
  `m2-rehearsal-2-attempt2-checks.txt`). Fix: camera mode now spawns
  `displayd -f` inheriting the supervisor's stdout. Because the fix
  changed a binary, the build was re-frozen and **all three M2 runs
  were re-executed on the final build**; the logs in this directory
  are the final-build runs. (The superseded pre-fix runs measured
  A/B/C worst latencies of 1839/205/382 µs — same conclusion, wider
  outlier in phase A.)
- The supervisor log format changed in M2, so `run_m1_test.py`'s
  patterns were updated to match; `m1-boot-log.txt` is the untouched
  historical record of the M1 run in the old format.
- `MSG_RESET_STATS` is a measurement aid for the harness only; the
  on-camera demo flow does not use it (the display panel there is
  cumulative, as filmed).

## Demo video (produced 2026-11-30)

`demo.mp4` — 2:43 (163.2 s, under the 3:00 limit), 1280x720, H.264 +
AAC. Filmed from the frozen build above in camera mode
(`supervisord fg`) by `scripts/film_take.py`; the same guest session
then ran the M2 measurement phases, so every figure in the video
comes from this one take (`demo-take-log.txt`, numbers extracted in
`demo-take-events.json`). Assembled by `scripts/build_video.py`;
final narration text in `narration.txt`.

Take numbers spoken in the narration and shown on the closing card:

- First spike (on camera): HR 161, SpO2 84; alarm detected in
  0.115 ms, worst case so far 0.191 ms.
- Display restart after `kill -9`: 211 ms (FAULT t=46.801 ->
  RESTART t=47.012 in the take log).
- Three-way worst-case alarm latency (measurement phases, same
  session): baseline 0.205 ms / display killed 0.396 ms / after
  restart 0.280 ms; alarms missed 0 in all phases.

Narration: English TTS, voice Helio (`avocado_v2:MAI_03`), speed 76
(speed 100 rendered 2:03 — too fast for the script's pacing; 76 lands
on the 2:45 target). QA: Whisper transcription of the final audio
diffed against `narration.txt` — all numbers match exactly; frames
extracted at the title, normal-operation, spike, kill, outage and
closing scenes all legible at 720p. An early assembly mistakenly
picked a measurement-phase frame for the spike scene (raised=4);
caught by the frame QA and fixed by selecting frames by sample
number.

Deviation from `video-script.md`: the closing card omits the repo
URL — no public repository link exists yet (open item in
`devpost-draft.md`); the card carries the comparison table and
"Built on QNX SDP 8.0 in QEMU (TCG emulation)" instead.
