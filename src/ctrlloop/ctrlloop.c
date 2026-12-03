/* ctrlloop: periodic control-loop consumer of a camera-IMU calibration pair.
 *
 * A QNX timer (timer_create + SIGEV_PULSE) wakes a SCHED_FIFO thread every
 * period. Each tick the loop takes the current calibration pair from one of
 * three sources and applies it to a synthetic heading estimate:
 *
 *   baseline     two plain files (yaw file, time-offset file), pread one after
 *                the other: the naive "two values, two writes" setup
 *   calibswitch  open/read/close /dev/calibswitch every tick (per-open snapshot)
 *   notify       keep one /dev/calibswitch fd; re-open only when ionotify
 *                delivers a "newer generation" pulse (no message per tick)
 *   tmprename, shmmutex, shmrobust, seqlock
 *                the usual alternatives (see include/altsrc.h). A tick that
 *                gets no fresh pair (lock timed out, seqlock gave up) reuses
 *                the previous pair and is counted as a stale tick.
 *
 * Output error model (synthetic input, stated as such in every report):
 *   heading from camera  h = c + yaw + w(t) * toff
 *   where w(t) is the IMU yaw rate used for latency compensation.
 *   For a robot turning as theta(t) = A sin(2 pi f t) (A = 30 deg, f = 0.5 Hz,
 *   peak rate 94 deg/s) the output with a pair (yaw_r, toff_r) differs from the
 *   output with a self-consistent pair (yaw_g, toff_g) by
 *        dh = (yaw_r - yaw_g) + w(t) * (toff_r - toff_g).
 *   For a mixed pair we report the smaller deviation from either of the two
 *   consistent generations it was assembled from. A consistent pair scores 0.
 *   We also report the lateral miss of a landmark 5 m away (5000 mm * tan dh).
 *   Synthetic time t = tick * period, so the error comes only from the
 *   calibration pair, never from timer jitter (which is reported separately and
 *   is emulated QEMU/TCG time, not a real-time claim).
 *
 *   profile      accept any valid daemon profile, using its explicit
 *                generation without the synthetic writer's hash check
 *
 * usage: ctrlloop <mode> <ticks> [period_us] [prio]
 */
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/neutrino.h>
#include <sys/siginfo.h>
#include <sys/syspage.h>
#include <sys/iomsg.h>
#include "calibswitch.h"
#include "altsrc.h"

#define PULSE_TICK   (_PULSE_CODE_MINAVAIL + 0)
#define PULSE_NOTIFY (_PULSE_CODE_MINAVAIL + 1)

static void die(const char *m) { perror(m); exit(1); }


static int parse_text(int fd, struct pairsrc *p) {
    char b[128]; ssize_t n = read(fd, b, sizeof b - 1);
    if (n <= 0) return -1;
    b[n] = 0;
    uint32_t g; int y, t;
    if (sscanf(b, "gen=%u yaw_mdeg=%d toff_us=%d", &g, &y, &t) != 3) return -1;
    /* the text carries one gen; check both values really belong to it */
    int32_t ey, et; calib_gen_pair(g, &ey, &et);
    p->gen_yaw = (y == ey) ? g : 0; p->gen_toff = (t == et) ? g : 0;
    p->yaw = y; p->toff = t;
    return 0;
}
/* notify mode: one fd kept open, re-opened on generation-change pulse */
static int nfd = -1, ncoid = -1;
static struct sigevent nev;
static unsigned long n_notify, n_notify_immediate;
static int notify_arm(void) {
    for (;;) {
        int r = ionotify(nfd, _NOTIFY_ACTION_POLLARM, _NOTIFY_COND_INPUT, &nev);
        if (r == -1) return -1;
        if (!(r & _NOTIFY_COND_INPUT)) return 0;     /* armed */
        n_notify_immediate++;                         /* already newer: caller re-opens */
        return 1;
    }
}
static int notify_open(struct pairsrc *p) {
    if (nfd >= 0) { MsgUnregisterEvent(&nev); close(nfd); }
    nfd = open(CALIB_PATH, O_RDONLY);
    if (nfd < 0) return -1;
    SIGEV_PULSE_INIT(&nev, ncoid, SIGEV_PULSE_PRIO_INHERIT, PULSE_NOTIFY, 0);
    if (MsgRegisterEvent(&nev, nfd) == -1) return -1;
    if (parse_text(nfd, p)) return -1;
    return notify_arm();
}

/* ---- error model ---- */
#define AMP_DEG 30.0
#define FREQ_HZ 0.5
static double rate_dps(double t_s) { return AMP_DEG * 2.0 * M_PI * FREQ_HZ * cos(2.0 * M_PI * FREQ_HZ * t_s); }
/* deviation (deg) of the heading output using pair p from the nearest consistent generation */
static double pair_error_deg(const struct pairsrc *p, double t_s, int *mixed) {
    double w = rate_dps(t_s);
    if (p->gen_yaw && p->gen_yaw == p->gen_toff) { *mixed = 0; return 0.0; }
    *mixed = 1;
    double best = 1e9;
    uint32_t cand[2] = { p->gen_yaw, p->gen_toff };
    for (int i = 0; i < 2; i++) {
        if (!cand[i]) continue;
        int32_t yg, tg; calib_gen_pair(cand[i], &yg, &tg);
        double d = fabs((p->yaw - yg) / 1000.0 + w * (p->toff - tg) / 1e6);
        if (d < best) best = d;
    }
    return best;
}

/* Production clients can use the same open/GET/close sequence and keep
 * one immutable pair for the entire tick. Here the input signal is synthetic. */
static void apply_profile(long tick, long period_us, uint32_t *last_gen) {
    struct calib_profile p;
    int fd = open(CALIB_PATH, O_RDONLY);
    if (fd < 0) die("open calibration");
    int error = devctl(fd, DCMD_CALIB_GET, &p, sizeof p, NULL);
    close(fd);
    if (error) { errno = error; die("DCMD_CALIB_GET"); }
    double angle = p.yaw_mdeg / 1000.0 +
                   rate_dps((double)tick * period_us / 1e6) * p.toff_us / 1e6;
    if (p.gen != *last_gen) {
        unsigned long long applied_ns = calib_monotonic_ns();
        printf("[profile] applied tick=%ld gen=%u yaw_mdeg=%d toff_us=%d heading_correction_deg=%+.4f applied_ns=%llu\n",
               tick, p.gen, p.yaw_mdeg, p.toff_us, angle, applied_ns);
        *last_gen = p.gen;
    }
}

static int cmp_d(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return (x > y) - (x < y); }

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 3) { fprintf(stderr, "usage: ctrlloop <baseline|tmprename|shmmutex|shmrobust|seqlock|calibswitch|notify|profile> <ticks> [period_us] [prio]\n"); return 2; }
    const char *mode = argv[1];
    long ticks = atol(argv[2]);
    long period_us = argc > 3 ? atol(argv[3]) : 2000;
    int prio = argc > 4 ? atoi(argv[4]) : 30;
    int profile_mode = strcmp(mode, "profile") == 0;
    int m = src_parse(mode);
    if ((m < 0 && !profile_mode) || ticks <= 0 || period_us <= 0 || period_us >= 1000000) { fprintf(stderr, "bad args\n"); return 2; }

    struct sched_param sp = { .sched_priority = prio };
    int se = sched_setscheduler(0, SCHED_FIFO, &sp);

    int chid = ChannelCreate(0);
    if (chid == -1) die("ChannelCreate");
    ncoid = ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);
    if (ncoid == -1) die("ConnectAttach");

    struct pairsrc p = {0};
    struct srcctx sc; struct srcstat sst = {0};
    long lock_to_ns = period_us * 1000 / 2;          /* never wait more than half a period */
    long n_stale = 0;
    if (!profile_mode && m != SRC_NOTIFY) {
        if (src_open(&sc, m)) die("open source (run calibtest init <mode> first)");
        if (src_read(&sc, &p, lock_to_ns, &sst)) die("initial read");
    } else if (m == SRC_NOTIFY) {
        int r = notify_open(&p);
        while (r == 1) r = notify_open(&p);
        if (r < 0) die("notify_open");
    }

    struct sigevent tev;
    SIGEV_PULSE_INIT(&tev, ncoid, prio, PULSE_TICK, 0);
    timer_t tid;
    if (timer_create(CLOCK_MONOTONIC, &tev, &tid) == -1) die("timer_create");
    struct itimerspec its = { { 0, period_us * 1000 }, { 0, period_us * 1000 } };
    if (timer_settime(tid, 0, &its, NULL) == -1) die("timer_settime");

    if (profile_mode) {
        uint32_t last_gen = 0;
        for (long tick = 0; tick < ticks;) {
            struct _pulse pulse;
            if (MsgReceivePulse(chid, &pulse, sizeof pulse, NULL) == -1) die("MsgReceivePulse");
            if (pulse.code == PULSE_TICK) apply_profile(++tick, period_us, &last_gen);
        }
        timer_delete(tid);
        return 0;
    }

    uint64_t cps = SYSPAGE_ENTRY(qtime)->cycles_per_sec;
    double *errs = malloc(sizeof(double) * ticks), *pers = malloc(sizeof(double) * ticks); long n_per = 0;
    long n_err = 0, n_mixed = 0, n_readfail = 0, first_mixed = -1, last_mixed = -1, n_runs = 0, n_switch = 0;
    int prev_mixed = 0;
    uint32_t last_gen_seen = 0; long gen_back = 0;
    double max_err = 0, sum_err = 0, max_lat_mm = 0;
    uint64_t t_prev = 0; double max_period_us = 0, min_period_us = 1e18; long late = 0;

    printf("[ctrlloop] mode=%s ticks=%ld period_us=%ld prio=%d sched_fifo=%s\n", mode, ticks, period_us, prio, se == -1 ? strerror(errno) : "ok");
    for (long k = 0; k < ticks; ) {
        struct _pulse pl;
        if (MsgReceivePulse(chid, &pl, sizeof pl, NULL) == -1) die("MsgReceivePulse");
        if (pl.code == PULSE_NOTIFY) {             /* generation changed: take the new one */
            n_notify++;
            int r = notify_open(&p);
            while (r == 1) r = notify_open(&p);
            if (r < 0) n_readfail++;
            continue;
        }
        if (pl.code != PULSE_TICK) continue;
        uint64_t now = ClockCycles();
        if (t_prev) {
            double d = (double)(now - t_prev) * 1e6 / (double)cps;
            if (d > max_period_us) max_period_us = d;
            if (d < min_period_us) min_period_us = d;
            if (d > 1.5 * period_us) late++;
            pers[n_per++] = d;
        }
        t_prev = now;

        int r = 0;
        if (m != SRC_NOTIFY) r = src_read(&sc, &p, lock_to_ns, &sst);
        /* notify: p already holds the current fd's generation */
        if (r < 0) { n_readfail++; k++; continue; }
        if (r == 1) n_stale++;                       /* previous pair reused */

        double t_s = (double)k * period_us / 1e6;
        int mixed;
        double e = pair_error_deg(&p, t_s, &mixed);
        uint32_t g = p.gen_yaw > p.gen_toff ? p.gen_yaw : p.gen_toff;
        if (g < last_gen_seen) gen_back++;
        if (g != last_gen_seen) n_switch++;
        last_gen_seen = g;
        if (mixed) {
            n_mixed++; errs[n_err++] = e; sum_err += e;
            if (e > max_err) max_err = e;
            double lat = 5000.0 * tan(e * M_PI / 180.0);
            if (lat > max_lat_mm) max_lat_mm = lat;
            if (first_mixed < 0) first_mixed = k;
            last_mixed = k;
            if (!prev_mixed) {
                n_runs++;
                if (n_runs <= 3)
                    printf("[ctrlloop] tick %ld: MIXED pair yaw from gen %u (%d mdeg) + toff from gen %u (%d us) -> heading off by %.3f deg (%.0f mm at 5 m)\n",
                           k, p.gen_yaw, p.yaw, p.gen_toff, p.toff, e, lat);
            }
        }
        prev_mixed = mixed;
        k++;
    }
    timer_delete(tid);

    double p50 = 0, p99 = 0, mean = 0;
    if (n_err) {
        qsort(errs, n_err, sizeof *errs, cmp_d);
        p50 = errs[n_err / 2]; p99 = errs[(long)((n_err - 1) * 0.99)]; mean = sum_err / n_err;
    }
    printf("[ctrlloop] RESULT mode=%s ticks=%ld mixed_ticks=%ld (%.2f%%) mixed_runs=%ld first_mixed_tick=%ld last_mixed_tick=%ld read_fail=%ld gen_changes_seen=%ld gen_went_backwards=%ld last_gen=%u\n",
           mode, ticks, n_mixed, 100.0 * n_mixed / ticks, n_runs, first_mixed, last_mixed, n_readfail, n_switch, gen_back, last_gen_seen);
    printf("[ctrlloop] RESULT heading_error_on_mixed_ticks_deg mean=%.3f p50=%.3f p99=%.3f max=%.3f; lateral_miss_at_5m_max_mm=%.0f (synthetic input)\n",
           mean, p50, p99, max_err, max_lat_mm);
    double pp50 = 0, pp99 = 0, pp999 = 0;
    if (n_per) { qsort(pers, n_per, sizeof *pers, cmp_d); pp50 = pers[n_per / 2]; pp99 = pers[(long)((n_per - 1) * 0.99)]; pp999 = pers[(long)((n_per - 1) * 0.999)]; }
    printf("[ctrlloop] RESULT timer period_us min=%.0f p50=%.0f p99=%.0f p99.9=%.0f max=%.0f late(>1.5x)=%ld (QEMU emulated time, not a real-time bound)\n",
           min_period_us, pp50, pp99, pp999, max_period_us, late);
    printf("[ctrlloop] RESULT stale_ticks=%ld (no fresh pair: lock_timeout=%lu seqlock_giveup=%lu) owner_dead=%lu seqlock_retries=%lu lock_errors=%lu last_lock_error=%s\n",
           n_stale, sst.lock_timeout, sst.seq_giveup, sst.owner_dead, sst.seq_retry, sst.lock_err, sst.last_err ? strerror(sst.last_err) : "none");
    if (m == SRC_NOTIFY) printf("[ctrlloop] RESULT notify_pulses=%lu already_newer_at_arm=%lu\n", n_notify, n_notify_immediate);
    return 0;
}
