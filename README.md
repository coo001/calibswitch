# CalibSwitch

CalibSwitch stages and publishes a camera–IMU yaw correction and time offset as one
generation on QNX 8.0. In the [console capture](logs/live_console_v5_qemu_20261203.log)
shown in the video, a profile converted from a published Kalibr result (the OpenVINS
RealSense D455 chain) is previewed with `calibctl diff` and published with
`calibctl commit` as generation 2: yaw **−421 mdeg**, offset **2524 µs**. A periodic
QNX consumer applies that exact pair on one tick (tick 947 in that run). Everything
runs in a QNX x86-64 guest under QEMU TCG; the control loop's sensor signals are
synthetic. To follow the same path yourself, start at
[Reproduce the video's D455 path](#reproduce-the-videos-d455-path).

| Inspect first | Evidence |
|---|---|
| Convert the published D455 Kalibr chain and apply it on QNX | [Reproduce the video's D455 path](#reproduce-the-videos-d455-path) · [Console capture](logs/live_console_v5_qemu_20261203.log) · [Converter input checks](logs/converter_checks_v5_host_20261203.log) |
| Same inputs through plain rename and through the device | [Comparison table](#what-the-device-adds-over-rename) · [QNX guest capture](logs/compare_kalibr_v4_qemu_20261203.log) |
| Replay the serial recordings used in the video | [Recordings](#serial-recordings) |
| Run the self-contained synthetic example on QNX (−1240 mdeg / 5600 µs) | [Guest instructions](#build-and-run-on-qnx) · [Operator capture](logs/operator_v2_qemu_20261203.log) |
| Verify that QNX executed the host-built binaries | [QNX SDP 8.0 build transcript](logs/build_v2_qcc_20261203.log) · [Guest identity and checksums](logs/checksums_v2_guest_20261203.log) |
| Check the filmed two-file result | [December 2 comparison capture](logs/video_take2_kill_comparison_qemu_20261202.log) · [Host and guest checksums for that recording](logs/video_take2_checksums_20261202.log) |
| Rebuild the evidence pages with Python | [Step 0](#step-0--reproduce-the-reports-without-qnx) |
| Check the device contract and access control | [Guest checks](logs/cli_checks_v2_qemu_20261203.log) · [Resource manager](src/calibswitchd/calibswitchd.c) |
| Inspect the exact-generation restart comparison | [Two-seed captures](logs/killbench_v2_qemu_20261203.log) · [Reader and restart check](tests/calibtest.c) |

## What the device adds over rename

Writing one temporary file and renaming it keeps the pair intact, and CalibSwitch
does not improve on that. The difference is where the other rules live. The
December 3 guest run sends the same three inputs through a plain rename publisher
and through `/dev/calibswitch`. [Guest capture](logs/compare_kalibr_v4_qemu_20261203.log) · [Script](scripts/guest_compare.sh)

| Test (QNX 8.0 guest) | Two files | Plain temp file + rename | Generation-checked rename | CalibSwitch device |
|---|---|---|---|---|
| Mixed-pair ticks, writer killed between two writes (Dec 2, 3,000 ticks each) | 556 / 3,000 | 0 / 3,000 | not tested | 0 / 3,000 |
| Exact-generation restart after a kill (two paced seeds) | 60 / 60 | 60 / 60 | 60 / 60 | 60 / 60 |
| 15° yaw sent to the publisher (Dec 3) | not tested | accepted; this writer has no range check | not tested in this comparison | refused, `ERANGE` |
| Approval prepared before a newer run (Dec 3) | not tested | overwrote the newer run | not tested in this comparison | refused, `EAGAIN` |
| Writer killed before publishing (Dec 3) | not tested | published value kept; temporary file left | not tested in this comparison | published value kept; stage dropped when QNX closes the descriptor |
| Change notification in this implementation | none | none | none | `ionotify` pulse |

The table reports what these implementations did in these tests, not what each
design can do. Rows 3–5 come from the guest capture above, row 1 from the
[December 2 take](logs/video_take2_kill_comparison_qemu_20261202.log) and row 2 from the
[restart log](logs/killbench_v2_qemu_20261203.log). The two rows measure different
things: mixed ticks seen by a running loop, and whether a restarted writer's exact
generation is read back. "Not tested" means no run exists; it is not a failure.

A file-based design can enforce the same policy. A central publisher process that
owns the directory, takes a lock and applies the same range and generation checks
would refuse the 15° value and the stale approval too, and file-change notification
can be added to it. That design was not tested in this comparison. In the
"writer killed before publishing" row both methods kept the published value; they
differ only in cleanup. CalibSwitch's choice is to put the checks, the pending
update's lifetime and the notification in one QNX resource manager. Separately from
the comparison, the daemon registers its path, then drops to UID 1000 and locks its
abilities ([startup probes](logs/cli_checks_v2_qemu_20261203.log)).

## Where it fits

A robotics integration engineer may need to re-estimate camera–IMU calibration after
replacing or remounting a camera, then apply an approved result during commissioning.
ModalAI documents this maintenance case and a workflow for reviewing and committing
calibration output in its own visual-inertial system. CalibSwitch addresses the
publication step for a QNX process that consumes a yaw-only correction and a time
offset. Range checks catch errors such as the 15° value in the demo, while an explicit
base generation catches conflicting approvals. [ModalAI VINS calibration guide](https://docs.modalai.com/vins-calibration/)

The [converter](scripts/kalibr_to_profile.py) reads a Kalibr-format camera chain,
writes millidegrees and microseconds, and binds the profile to the observed base
generation. The QNX guest accepted the generated profile and the periodic loop
applied the exact pair on tick 11 (synthetic example; the published D455 chain
is covered [below](#reproduce-the-videos-d455-path)). This is a planar integration: a consumer takes
one snapshot at its processing boundary. A full visual-inertial estimator would
need a versioned payload for rotation and translation, plus an explicit
reconfiguration policy. Sensor integration and field outcomes remain unverified.
[QNX capture](logs/kalibr_operator_v3_qemu_20261203.log) · [OpenVINS camera–IMU state](https://docs.openvins.com/classov__msckf_1_1State.html)

## Convert a Kalibr export

Set `REPO` to the absolute path of the checkout. On the host, use Python 3.8+
with the bundled synthetic fixture and a fresh daemon whose current generation is
1. For another workflow, take the base generation from `calibctl status` before
preparing the proposal.

```sh
python3 "$REPO/scripts/kalibr_to_profile.py" "$REPO/examples/camchain-imucam.synthetic.yaml" \
    --camera cam0 --base-gen 1 > "$REPO/kalibr.prof"
```

The file contains `yaw_mdeg = -1240`, `toff_us = 5600`, and `base_gen = 1`.
The adapter supports a `camN` block with four inline rows in `T_cam_imu` and a
scalar `timeshift_cam_imu`. It uses Kalibr’s IMU-to-camera rotation and computes
yaw as `atan2(R[1,0], R[0,0])`, rounded to millidegrees. The signed time offset
uses `t_imu = t_cam + shift` and is rounded to microseconds. Translation, roll
and pitch do not enter the payload. Use calibrated frames whose yaw axis and
sign match the consumer’s convention. The device checks its deployment limits
and the base generation. [Kalibr YAML format](https://github.com/ethz-asl/kalibr/wiki/yaml-formats)

After staging the guest files using the [build instructions](#build-and-run-on-qnx),
copy the generated profile and run the operator workflow with it.

```sh
scp -O -P "$QNX_SSH_PORT" "$REPO/kalibr.prof" "$GUEST_SSH:$GUEST_DIR/"
```

In the guest root shell, from `/data/home/qnxuser/calibswitch`:

```sh
sh "$PWD/scripts/guest_demo.sh" qnxuser "$PWD/kalibr.prof"
```

The script previews and commits the generated profile, checks that the loop
applied it, and demonstrates rejection, writer exit and change notifications.
It expects the bundled example’s values and a fresh device. [Guest transcript](logs/kalibr_operator_v3_qemu_20261203.log)


### A published Kalibr result

The synthetic fixture above keeps the demo self-contained. To run the adapter on
a real calibration, `scripts/fetch_public_kalibr.sh` downloads the Kalibr
camera–IMU chain that the OpenVINS project publishes for an Intel RealSense D455
(`config/rs_d455/kalibr_imucam_chain.yaml`) at a pinned commit and verifies its
SHA-256. OpenVINS is GPL-3.0, so the file is fetched and is not redistributed here.
[OpenVINS](https://github.com/rpng/open_vins)

```sh
sh "$REPO/scripts/fetch_public_kalibr.sh" "$REPO/examples/third_party/d455.yaml"
python3 "$REPO/scripts/kalibr_to_profile.py" "$REPO/examples/third_party/d455.yaml" --base-gen 1 > "$REPO/d455.prof"
```

The profile is `yaw_mdeg = -421`, `toff_us = 2524`, `base_gen = 1`. The adapter
also prints what the planar payload drops: roll +0.043°, pitch −0.223° and a
36.4 mm translation. On the guest, `sh scripts/guest_compare.sh qnxuser d455.prof -421 2524`
previews and commits that profile, and the timer loop applied both values on
tick 124 in the recorded run. [Guest capture](logs/compare_kalibr_v4_qemu_20261203.log)
The values come from someone else's sensor rig. This shows that the adapter and
device accept a real Kalibr chain, not that the result suits any robot.

## Device and operator contract

| Operation | Behavior |
|---|---|
| Read | A QNX open control block keeps one immutable snapshot, including across partial reads. Reopen to see newer data. |
| Stage and commit | `devctl` stores a proposal on the writer's descriptor. A single dispatch thread checks the base generation and publishes both values. Closing the last reference to the descriptor frees an uncommitted stage, including after the writer dies. |
| Reject | Yaw outside ±10° or offset outside ±100 ms yields `ERANGE`. A changed base generation at commit yields `EAGAIN`. A refused request does not publish a new pair. |
| Watch | Readers register a pulse with `MsgRegisterEvent` and arm `ionotify`. A signal prompts the reader to reopen and read the latest generation. Rapid commits can coalesce before the client reopens. |
| Access | The device is mode `0664`, owned by root and writable by the configured group. `-g` selects the writer group, defaulting to the service account's primary group. Stage and commit also require a descriptor opened for writing. |
| Startup | Start with the ability to register the device. The daemon drops to the `-u` account (default `qnxuser`), clears supplementary groups, denies and locks process-manager abilities, and exits before dispatching if either privilege probe fails. The captured run served as UID 1000. |

| CLI | Operation |
|---|---|
| `calibctl status` | Current pair, counters and service UID |
| `calibctl get` | Read one complete snapshot |
| `calibctl diff FILE` | Preview changes against the observed generation |
| `calibctl commit FILE` | Stage and publish on one open descriptor |
| `calibctl stage FILE [SECONDS]` | Stage and hold the write descriptor, then close it without committing |
| `calibctl watch [COUNT]` | Show the latest observed changes. COUNT excludes the initial read. `(+N gens)` is the generation difference when intermediate generations were skipped. |

Example profile fields are `yaw_mdeg = -1240` and `toff_us = 5600`. A line such as
`base_gen = 3` binds the proposal to the generation used to prepare it. When omitted,
stage and commit use the snapshot from their own write-open. A prior `diff` cannot
reserve that generation. The parser requires both integer values, accepts comments
and ignores `note`. Exit codes are 0 for success, 1 for usage or I/O, 3 for range
failure, 4 for stale generation and 5 for an invalid profile.

## Step 0 — Reproduce the reports without QNX

With Python 3.8+ on the host, point `REPO` at the absolute checkout path.

```sh
"$REPO/reproduce.sh"
```

Open `$REPO/reports/timeline.html` or use the SVG and Markdown alongside it. The
generator reads bundled logs using the standard library. The earlier timeline marks
recorded mixed-tick positions and labels aggregate counts. Tables also cover the
current operator workflow and the exact-generation restart test. Supply
`--output-dir /absolute/path/to/reports` to choose an output location. The optional
`--host-logs /absolute/path/to/host` prefers `calib_min.log`, the legacy `demo.log`
and `checks.log` from that directory when present.

## Measurements

### Operator profile application

The daemon records its guest monotonic clock immediately after publishing the pair.
The consumer records the same clock when it applies that pair and logs the actual
tick index. Dividing the elapsed time by the nominal 10 ms period gives the elapsed
time in tick-period units. Each row is one observed application, through the per-open
path. [Guest capture](logs/operator_v2_qemu_20261203.log)

| Generation | Yaw (mdeg) | Offset (µs) | Apply tick | Publish to apply (ms) | Nominal tick periods |
|---:|---:|---:|---:|---:|---:|
| 2 | −1240 | 5600 | 16 | 4.899 | 0.490 |
| 3 | −1100 | 5200 | 159 | 6.104 | 0.610 |
| 4 | −1180 | 5450 | 438 | 1.739 | 0.174 |

### Two-file failure and the rename comparison

The December 2 video take recorded **556/3,000** mixed ticks for the killed two-file
writer. The earlier README run recorded **521/3,000**. CalibSwitch and plain temporary
file plus rename each recorded **0/3,000** in both runs. In the filmed two-file kill
run the maximum 1.604° discrepancy corresponds to about 140 mm at 5 m in the
synthetic model. The plain rename example omitted a generation check. A cooperating
writer can use a lock and a generation check before rename, as in the benchmark's
`rename_checked` mode. [Video take](logs/video_take2_kill_comparison_qemu_20261202.log) · [Earlier run](logs/g4_alt_qemu_x86_64_20261202_run1.log)

### Restart checks

The v2 check requires the restarted writer to send back the generation it published.
The reader verifies that exact generation and both values. The report lists writer
timeouts, restart reads without a fresh pair, errors, previous-pair reads and invalid
or unexpected pairs separately. All modes use 30 kills and 3,000 attempted reads per
seed, with seeds 20261202 and 20261203 and separate unpaced and 2 ms writer-sleep
conditions. The report includes completed writes and kill phase, sampled after the
writer exits. Equal attempts and sleep settings still yield different throughput
and phase exposure. In the paced tests the three shared-memory sources recorded zero
mid-update or in-lock kills. [V2 restart log](logs/killbench_v2_qemu_20261203.log)

| Source | Paced mixed reads / attempts | Paced exact restart | Unpaced exact restart |
|---|---:|---:|---:|
| Temp file + rename | 0 / 6,000 | 60 / 60 | 60 / 60 |
| Generation-checked rename | 0 / 6,000 | 60 / 60 | 60 / 60 |
| CalibSwitch | 0 / 6,000 | 60 / 60 | 60 / 60 |

For the unpaced runs, the outcomes below sum to 60 restart checks per source.

| Source | Exact restart | Writer timeout | No fresh pair after restart | Restart error | Previous pair | Invalid or unexpected pair |
|---|---:|---:|---:|---:|---:|---:|
| Two sequential files | 60 | 0 | 0 | 0 | 0 | 0 |
| Temp file + rename | 60 | 0 | 0 | 0 | 0 | 0 |
| Default mutex | 3 | 0 | 0 | 57 | 0 | 0 |
| Robust mutex | 60 | 0 | 0 | 0 | 0 | 0 |
| seqlock | 0 | 0 | 60 | 0 | 0 | 0 |
| CalibSwitch | 60 | 0 | 0 | 0 | 0 | 0 |
| Generation-checked rename | 60 | 0 | 0 | 0 | 0 | 0 |

The historical 1,000-kill run per source used successful writer exit and one
subsequent consistent read as its recovery check. For the default mutex it recorded
46,053 read errors plus 269 lock timeouts and 851 failures of that recovery check.
`EINVAL` appeared in the instrumentation. The relationship to the sampled lock
phase remains unresolved. The robust-mutex implementation acknowledges owner death
without restoring a previous pair. [Historical seeded capture](logs/g4_killbench_1000x100_seed20261202.log)

### Timer intervals

In the separate `-icount` run, busy-condition timer interval p99 was 2,035 µs for
two sequential files, 2,396 µs for CalibSwitch per-open and 3,228 µs for CalibSwitch
with notification. The nominal period was 2 ms. Each writer attempted 200 updates
and slept 20 ms after each attempt. The p99 covers the whole 3,000-tick busy run.
That notification run recorded 199 pulses for 200 commits.
These are emulated instruction-time measurements. [Timer capture](logs/g4_period_icount_20261202.log)

## Build and run on QNX

Use an x86-64 Linux host with QNX SDP 8.0 and the QNX 8.0 x86-64 QEMU Quick Start
Target Image (QSTI). Start the guest and identify its SSH address and port before
copying. QNX documents its supported SDP hosts and target image setup. [SDP 8.0 host requirements](https://www.qnx.com/developers/docs/8.0/com.qnx.doc.qnxsdp.quickstart/topic/install_host.html) · [QNX QEMU target setup](https://www.qnx.com/developers/docs/qnxeverywhere/com.qnx.doc.target_images/topic/qsti_qemu/getting_started.html)

Set `REPO` and `SDP` to the absolute paths of the checkout and SDP 8.0 installation.
Set `QNX_HOST_ADDR` and `QNX_SSH_PORT` for your running guest.

```sh
. "$SDP/qnxsdp-env.sh"
make -C "$REPO" VARIANT=gcc_ntox86_64
GUEST_DIR=/data/home/qnxuser/calibswitch
GUEST_SSH="qnxuser@$QNX_HOST_ADDR"
ssh -p "$QNX_SSH_PORT" "$GUEST_SSH" mkdir -p "$GUEST_DIR"
scp -O -P "$QNX_SSH_PORT" "$REPO"/build/gcc_ntox86_64/* "$GUEST_SSH:$GUEST_DIR/"
scp -O -r -P "$QNX_SSH_PORT" "$REPO/examples" "$REPO/scripts" "$GUEST_SSH:$GUEST_DIR/"
```

In a root shell on the disposable QNX guest, run these in order. The scripts expect
the binaries in the working directory. The comparison scripts reset the demo daemon
and use temporary files and shared-memory names in the guest.

```sh
cd /data/home/qnxuser/calibswitch
uname -sr
getconf _CS_ARCHITECTURE
cksum calibswitchd calibctl ctrlloop calibtest

sh "$PWD/scripts/guest_demo.sh"
"$PWD/calibswitchd" -q &
sleep 1
sh "$PWD/scripts/guest_calibctl_checks.sh"
sh "$PWD/scripts/guest_g4_alt.sh" 3000 2000

for pace in 2000 0; do
    for seed in 20261202 20261203; do
        for source in baseline tmprename shmmutex shmrobust seqlock calibswitch rename_checked; do
            "$PWD/calibtest" killbench "$source" 30 100 "$seed" "$pace"
        done
    done
done
```

For the timing run, reboot the same QSTI in QEMU with `-accel tcg,thread=single`
and `-icount shift=3,sleep=off` (the historical guest used two vCPUs and 2 GiB).
In the root guest shell, run
`sh /data/home/qnxuser/calibswitch/scripts/guest_g4_period.sh 3000 2000`
from the guest checkout directory.

## Reproduce the video's D455 path

These are the steps behind the video's conversion, console and side-by-side scenes.
`REPO`, `GUEST_SSH`, `GUEST_DIR` and `QNX_SSH_PORT` are set as in
[Build and run on QNX](#build-and-run-on-qnx); build and copy the binaries first.

```sh
# host: fetch the published chain (GPL-3.0, not redistributed here), convert, copy
sh "$REPO/scripts/fetch_public_kalibr.sh" "$REPO/examples/third_party/d455.yaml"
python3 "$REPO/scripts/kalibr_to_profile.py" "$REPO/examples/third_party/d455.yaml" --base-gen 1 > "$REPO/d455.prof"
python3 "$REPO/scripts/check_converter.py"
scp -O -P "$QNX_SSH_PORT" "$REPO/d455.prof" "$REPO/scripts/guest_compare.sh" "$GUEST_SSH:$GUEST_DIR/"
```

```sh
# guest, root shell, no calibswitchd running: the console session shown in the video
cd /data/home/qnxuser/calibswitch
./calibswitchd -u qnxuser > /tmp/live_d.log 2>&1 &
./ctrlloop profile 6000 10000 > /tmp/live_loop.log 2>&1 &
sleep 3; ./calibctl get
./calibctl diff d455.prof
./calibctl commit d455.prof
grep 'gen=2 ' /tmp/live_loop.log
./calibctl status
kill %2 %1; wait

# guest: the same-input comparison (starts its own fresh daemon and loop)
sh guest_compare.sh qnxuser d455.prof -421 2524
```

Expected: `commit   ok: d455.prof -> gen=2 yaw_mdeg=-421 toff_us=2524` and a
`[profile] applied tick=N gen=2 yaw_mdeg=-421 toff_us=2524` line (N was 947 in the
[console capture](logs/live_console_v5_qemu_20261203.log) and 124 in the
[comparison capture](logs/compare_kalibr_v4_qemu_20261203.log); the tick depends on
when you type). `check_converter.py` runs 17 host input checks on the adapter
(5 accepted, 12 refused) and printed 17 / 17 in
[this log](logs/converter_checks_v5_host_20261203.log). The synthetic
`examples/cam0_imu_run1.prof` (−1240 mdeg / 5600 µs) used elsewhere in this README
is a self-contained example that needs no download.

## Serial recordings

Each asciicast v2 file stores the bytes the QEMU serial console (or the host
command) printed, with arrival times. The video uses them in two ways. The console
scene (0:24–0:37) replays `recordings/live_v5.cast` at its recorded speed; the
commands were typed over the serial line and the bytes appear when they arrived
(ANSI control codes removed, long lines wrapped). Every other terminal scene redraws
complete, unmodified lines with timing and selection edited for reading. The three
side-by-side scenes show sequential commands from one guest run, redrawn in two
panes; they were not concurrent terminals. Play a file with
`asciinema play recordings/live_v5.cast`, or read it as JSON lines.

| File | Content |
|---|---|
| `recordings/live_v5.cast` | December 3 guest: typed console session, daemon start, `diff`, `commit`, applied tick, `status` |
| `recordings/operator_v4.cast` | December 3 guest: published Kalibr profile applied, then the three same-input comparisons |
| `recordings/kalibr_host_v4.cast` | December 3 host: fetch and convert the published Kalibr chain |
| `recordings/identity.cast`, `demo.cast`, `checks.cast`, `killcompare.cast` | December 2 guest: identity and privilege probes, watcher pulses, CLI checks, writer-kill comparison |
| `recordings/build.cast` | December 2 host build with `qcc` |

## How AI was used

AI coding agents (OpenAI Codex and Anthropic Claude) wrote most of the code,
scripts and reports under the author's direction. Checks differ by where the code
runs. QNX runtime claims are kept only when the output of a run on the QNX guest is
saved under `logs/`. Host-side pieces are checked on the host: the Kalibr adapter by
`scripts/check_converter.py`, the report generator by `reproduce.sh`, and the video
renderer by comparing encoded frames with the caption timings. One example of the
guest rule: an early kill-benchmark log,
[`g4_killbench_small_20261202_v0_flawed.log`](logs/g4_killbench_small_20261202_v0_flawed.log),
reports `mode=seqlock ... writer_updates=0`, meaning the reads finished before the
writer started. The later run in
[`g4_killbench_small_20261202.log`](logs/g4_killbench_small_20261202.log) reports
`writer_updates=14842` for the same mode. Each build was reviewed by a model from a
different vendor than the one that wrote it. CalibSwitch itself has no AI component.

## Scope

The device serves one in-memory profile and starts from a built-in generation.
Experiments use synthetic sensor input on QNX 8.0 x86-64 in QEMU TCG. A physical
target, field improvement, hardware deadlines, notification-to-apply latency and
restart persistence remain outside the measurements.

## License

[Apache License 2.0](LICENSE).
