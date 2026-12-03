/* calibtest: test tool for /dev/calibswitch (the user-facing CLI calibctl is separate).
 * Includes the writer used by the ctrlloop experiments: it walks the deterministic
 * generation sequence calib_gen_pair(g) either through two plain files (baseline)
 * through any source in altsrc.h and can SIGKILL itself mid-update.
 * killbench: seeded random external SIGKILL of a writer while a reader checks every pair. */
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>
#include "calibswitch.h"
#include "altsrc.h"


static void die(const char *m) { perror(m); exit(1); }

/* read whole text through two separate read() messages, yielding in between */
static int read_split(int fd, struct calib_profile *p) {
    char b[128]; ssize_t n = read(fd, b, 6); if (n < 0) return -1;
    sched_yield();
    ssize_t m = read(fd, b + n, sizeof b - 1 - n); if (m < 0) return -1;
    b[n + m] = 0;
    return sscanf(b, "gen=%u yaw_mdeg=%d toff_us=%d", &p->gen, &p->yaw_mdeg, &p->toff_us) == 3 ? 0 : -1;
}
static void show(const char *tag, int fd) {
    struct calib_profile p; lseek(fd, 0, SEEK_SET);
    if (read_split(fd, &p)) die("read");
    printf("[%s] gen=%u yaw_mdeg=%d toff_us=%d\n", tag, p.gen, p.yaw_mdeg, p.toff_us);
}
static int stage(int fd, int yaw, int toff, uint32_t *base) {
    struct calib_profile p; int e = devctl(fd, DCMD_CALIB_GET, &p, sizeof p, NULL);
    if (e) return e;
    struct calib_stage s = { p.gen, yaw, toff };
    if (base) *base = p.gen;
    return devctl(fd, DCMD_CALIB_STAGE, &s, sizeof s, NULL);
}
static int commit(int fd, uint32_t *g) { return devctl(fd, DCMD_CALIB_COMMIT, g, sizeof *g, NULL); }

/* storm: tight writer vs tight reader. Values follow calib_gen_pair(gen), so they
 * stay inside the accepted range for any n (the old 7*i sequence hit ERANGE at i>1428). */
static int pair_ok(uint32_t gy, int32_t y, uint32_t gt, int32_t t) {
    int32_t ey, et; calib_gen_pair(gy, &ey, &et);
    return gy == gt && y == ey && t == et;
}
static void writer_resmgr(int n) {
    struct srcctx c; src_open(&c, SRC_CALIBSWITCH);
    for (int i = 0; i < n; i++) if (src_write(&c, NULL, 0, 0) <= 0) { fprintf(stderr, "writer: commit refused at %d\n", i); _exit(2); }
    _exit(0);
}
static void writer_baseline(int n) {
    struct srcctx c; if (src_open(&c, SRC_BASELINE)) _exit(2);
    for (int i = 0; i < n; i++) src_write(&c, NULL, 0, 0);
    _exit(0);
}
static void storm(int n) {
    long reads, mixed, back; uint32_t last; int st;
    /* --- baseline: two plain files --- */
    if (src_init(SRC_BASELINE)) die("baseline files");
    struct srcctx c; struct srcstat ss = {0}; src_open(&c, SRC_BASELINE);
    pid_t w = fork(); if (w == 0) writer_baseline(n);
    reads = mixed = 0;
    while (waitpid(w, &st, WNOHANG) == 0) {
        struct pairsrc p; if (src_read(&c, &p, 0, &ss)) continue;
        reads++; if (!pair_ok(p.gen_yaw, p.yaw, p.gen_toff, p.toff)) mixed++;
    }
    src_close(&c);
    printf("[storm] baseline(two files, sequential update): updates=%d reads=%ld MIXED_PAIRS=%ld\n", n, reads, mixed);
    /* --- calibswitch: per-open snapshot, read in two messages --- */
    w = fork(); if (w == 0) writer_resmgr(n);
    reads = mixed = back = 0; last = 0;
    while (waitpid(w, &st, WNOHANG) == 0) {
        int fd = open(CALIB_PATH, O_RDONLY); if (fd < 0) die("open");
        struct calib_profile p; if (read_split(fd, &p)) die("read");
        close(fd);
        reads++;
        if (!pair_ok(p.gen, p.yaw_mdeg, p.gen, p.toff_us)) mixed++;
        if (p.gen < last) back++;
        last = p.gen;
    }
    printf("[storm] calibswitch(per-open snapshot, split read): commits=%d writer_exit=%d reads=%ld MIXED_PAIRS=%ld gen_went_backwards=%ld last_gen=%u\n",
           n, WEXITSTATUS(st), reads, mixed, back, last);
}

/* ---- ctrlloop experiment writer ---- */
/* writer <mode> <commits> <interval_us> <kill_at>  (kill_at 0 = never) */
static void writer(const char *mode, int n, int interval_us, int kill_at) {
    int m = src_parse(mode); struct srcctx c;
    if (m < 0 || m == SRC_NOTIFY || src_open(&c, m)) die("writer: bad mode or source not initialised");
    long g = 0; int refused = 0;
    for (int i = 1; i <= n; i++) {
        if (i == kill_at) printf("[writer] %s: update %d, will SIGKILL itself %s\n", mode, i,
                                 m == SRC_CALIBSWITCH ? "after stage, before commit" : "after the first value, before the second");
        long r = src_write(&c, NULL, i == kill_at, 2000000000L);
        if (r == -2) { printf("[writer] %s: update %d blocked >2 s on the mutex (owner died holding it); giving up\n", mode, i); exit(3); }
        if (r <= 0) refused++; else g = r;
        usleep(interval_us);
    }
    printf("[writer] %s: %d updates attempted, refused=%d, last gen %ld%s%s\n", mode, n, refused, g,
           src_last_write_err ? ", last lock error: " : "", src_last_write_err ? strerror(src_last_write_err) : "");
}

/* ---- killbench: seeded random external SIGKILL ----
 * Per trial: (re)initialise the source (calibswitch keeps its daemon state), fork a
 * writer that updates in a tight loop, read `reads` pairs, and SIGKILL the writer
 * before read number k (k drawn from the seeded PRNG). Every read is checked for a
 * mixed pair. After the reads a restarted writer tries one update (2 s lock budget)
 * and the reader must see that generation as a whole pair: "recovered". */
static void usage(void);
static uint64_t rng_s;
static uint32_t rng(void) { rng_s ^= rng_s << 13; rng_s ^= rng_s >> 7; rng_s ^= rng_s << 17; return (uint32_t)(rng_s >> 11); }
static void killbench(const char *mode, int trials, int reads, unsigned seed, unsigned pace_us) {
    int m = src_parse(mode);
    if (m < 0 || m == SRC_NOTIFY || trials <= 0 || reads <= 0) usage();
    rng_s = 0x9E3779B97F4A7C15ULL ^ seed; for (int i = 0; i < 8; i++) rng();
    volatile int *phase = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANON, -1, 0);
    long n_reads = 0, n_mixed = 0, n_stale = 0, n_fail = 0, n_mid = 0, n_rec = 0, n_wedged = 0, n_mixed_after = 0, n_trial_mixed = 0;
    if (phase == MAP_FAILED) die("mmap");
    long n_rec_error = 0, n_rec_previous = 0, n_rec_invalid = 0, n_rec_no_fresh = 0;
    long writer_updates = 0, n_nostart = 0, n_held = 0;
    struct srcstat ss = {0};
    struct timespec t0, t1; clock_gettime(CLOCK_MONOTONIC, &t0);
    for (int tr = 0; tr < trials; tr++) {
        if (m != SRC_CALIBSWITCH && src_init(m)) die("init");
        struct srcctx c; if (src_open(&c, m)) die("open source");
        int k = (int)(rng() % (uint32_t)reads);
        *phase = 0;
        volatile long *cnt = (volatile long *)(phase + 16); *cnt = 0;
        pid_t w = fork();
        if (w < 0) die("fork writer");
        if (w == 0) {
            struct srcctx wc;
            if (src_open(&wc, m)) _exit(2);
            for (;;) {
                if (src_write(&wc, phase, 0, 2000000000L) > 0) (*cnt)++;
                if (pace_us) usleep(pace_us);
            }
        }
        /* do not start the clock until the writer has finished one update */
        struct timespec ws; clock_gettime(CLOCK_MONOTONIC, &ws);
        while (*cnt < 1) { struct timespec wn; clock_gettime(CLOCK_MONOTONIC, &wn); if (wn.tv_sec - ws.tv_sec > 2) break; sched_yield(); }
        if (*cnt < 1) n_nostart++;
        int tmixed = 0, killed = 0; struct pairsrc p = {0};
        for (int i = 0; i < reads; i++) {
            if (i == k) { kill(w, SIGKILL); int st; waitpid(w, &st, 0); killed = 1; if (*phase == 1) n_mid++; if (*phase) n_held++; }
            int r = src_read(&c, &p, 1000000L, &ss);
            if (r < 0) { n_fail++; continue; }
            if (r == 1) { n_stale++; continue; }
            n_reads++;
            if (!pair_ok(p.gen_yaw, p.yaw, p.gen_toff, p.toff)) { n_mixed++; tmixed = 1; if (killed) n_mixed_after++; }
        }
        if (!killed) { kill(w, SIGKILL); waitpid(w, NULL, 0); }
        writer_updates += *cnt;
        if (tmixed) n_trial_mixed++;
        /* Send the exact generation across the fork and verify both values. */
        int result[2];
        if (pipe(result) == -1) die("pipe");
        pid_t w2 = fork();
        if (w2 < 0) die("fork restart");
        if (w2 == 0) {
            close(result[0]);
            struct srcctx wc;
            if (src_open(&wc, m)) _exit(2);
            long written = src_write(&wc, NULL, 0, 2000000000L);
            if (written <= 0) _exit(written == -2 ? 3 : 2);
            uint32_t gen = (uint32_t)written;
            _exit(write(result[1], &gen, sizeof gen) == sizeof gen ? 0 : 2);
        }
        close(result[1]);
        uint32_t expected;
        ssize_t received = read(result[0], &expected, sizeof expected);
        close(result[0]);
        int st2;
        if (waitpid(w2, &st2, 0) == -1) die("waitpid restart");
        if (WIFEXITED(st2) && WEXITSTATUS(st2) == 3) n_wedged++;
        else if (!WIFEXITED(st2) || WEXITSTATUS(st2) || received != sizeof expected) n_rec_error++;
        else {
            int rc = src_read(&c, &p, 1000000L, &ss);
            if (rc < 0) n_rec_error++;
            else if (rc == 1) n_rec_no_fresh++;
            else if (!p.gen_yaw || !pair_ok(p.gen_yaw, p.yaw, p.gen_toff, p.toff)) n_rec_invalid++;
            else if (p.gen_yaw < expected) n_rec_previous++;
            else if (p.gen_yaw != expected) n_rec_invalid++;
            else n_rec++;
        }
        src_close(&c);
        if (tr < 3 || (tr + 1) % 100 == 0)
            printf("[killbench] %s trial %d/%d kill_before_read=%d mixed_so_far=%ld stale_so_far=%ld recovered_so_far=%ld\n", mode, tr + 1, trials, k, n_mixed, n_stale, n_rec);
    }
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double secs = (t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) / 1e9;
    printf("[killbench] RESULT mode=%s seed=%u trials(kills)=%d reads_attempted=%ld fresh_reads=%ld MIXED_READS=%ld (after_kill=%ld) trials_with_mixed=%ld stale_reads=%ld read_fail=%ld "
           "kills_mid_update=%ld kills_in_write_or_lock=%ld writer_not_started=%ld recovered_after_restart=%ld NOT_recovered=%ld wedged(restart_writer_blocked)=%ld restart_error=%ld restart_not_fresh=%ld restart_previous=%ld restart_invalid=%ld pace_us=%u writer_updates=%ld owner_dead=%lu seqlock_giveup=%lu lock_errors=%lu last_lock_error=%s elapsed_s=%.1f (guest clock, QEMU TCG)\n",
           mode, seed, trials, (long)trials * reads, n_reads, n_mixed, n_mixed_after, n_trial_mixed, n_stale, n_fail, n_mid, n_held, n_nostart, n_rec, trials - n_rec, n_wedged, n_rec_error, n_rec_no_fresh, n_rec_previous, n_rec_invalid, pace_us, writer_updates, ss.owner_dead, ss.seq_giveup, ss.lock_err, ss.last_err ? strerror(ss.last_err) : "none", secs);
}

static void usage(void) {
    fprintf(stderr, "usage: calibtest get | hold <sec> | stage-die <yaw> <toff> | commit <yaw> <toff> | stale | storm <n>\n"
                    "       calibtest init <mode> | init-baseline | writer <mode> <commits> <interval_us> <kill_at>\n"
                    "       calibtest killbench <mode> <trials> <reads_per_trial> <seed> [pace_us]\n"
                    "       mode: baseline|tmprename|shmmutex|shmrobust|seqlock|calibswitch|rename_checked\n"); exit(2);
}
int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 2) usage();
    if (!strcmp(argv[1], "get")) {
        int fd = open(CALIB_PATH, O_RDONLY); if (fd < 0) die("open"); show("get", fd);
    } else if (!strcmp(argv[1], "hold") && argc == 3) {
        int fd = open(CALIB_PATH, O_RDONLY); if (fd < 0) die("open");
        show("hold: fd opened earlier, first read", fd);
        sleep(atoi(argv[2]));
        show("hold: same fd after others committed", fd);
        int f2 = open(CALIB_PATH, O_RDONLY); show("hold: fresh open", f2);
    } else if (!strcmp(argv[1], "stage-die") && argc == 4) {
        int fd = open(CALIB_PATH, O_RDWR); if (fd < 0) die("open");
        uint32_t base; int e = stage(fd, atoi(argv[2]), atoi(argv[3]), &base);
        printf("[stage-die] staged yaw=%s toff=%s on gen=%u (%s); writer now dies by SIGKILL before commit\n", argv[2], argv[3], base, e ? strerror(e) : "ok");
        raise(SIGKILL);
    } else if (!strcmp(argv[1], "commit") && argc == 4) {
        int fd = open(CALIB_PATH, O_RDWR); if (fd < 0) die("open");
        uint32_t g = 0; int e = stage(fd, atoi(argv[2]), atoi(argv[3]), NULL); if (!e) e = commit(fd, &g);
        if (e) { printf("[commit] failed: %s\n", strerror(e)); return 1; } else printf("[commit] ok, new gen=%u\n", g);
    } else if (!strcmp(argv[1], "stale")) {
        int a = open(CALIB_PATH, O_RDWR), b = open(CALIB_PATH, O_RDWR); uint32_t g = 0, ba, bb;
        stage(a, 100, 103, &ba); stage(b, 200, 203, &bb);
        int ea = commit(a, &g); printf("[stale] writer A (based on gen=%u): %s, gen=%u\n", ba, ea ? strerror(ea) : "committed", g);
        int eb = commit(b, &g); printf("[stale] writer B (based on gen=%u): %s\n", bb, eb ? strerror(eb) : "committed");
    } else if (!strcmp(argv[1], "storm") && argc == 3) {
        storm(atoi(argv[2]));
    } else if (!strcmp(argv[1], "init-baseline")) {
        if (src_init(SRC_BASELINE)) die("init");
        printf("[init] baseline gen=1\n");
    } else if (!strcmp(argv[1], "init") && argc == 3) {
        int m = src_parse(argv[2]);
        if (m < 0 || m == SRC_CALIBSWITCH || m == SRC_NOTIFY) usage();
        if (src_init(m)) die("init");
        printf("[init] %s gen=1\n", argv[2]);
    } else if (!strcmp(argv[1], "killbench") && (argc == 6 || argc == 7)) {
        killbench(argv[2], atoi(argv[3]), atoi(argv[4]), (unsigned)strtoul(argv[5], NULL, 10),
                  argc == 7 ? (unsigned)strtoul(argv[6], NULL, 10) : 0);
    } else if (!strcmp(argv[1], "writer") && argc == 6) {
        writer(argv[2], atoi(argv[3]), atoi(argv[4]), atoi(argv[5]));
    } else usage();
    return 0;
}
