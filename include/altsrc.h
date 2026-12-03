/* altsrc.h: the calibration-pair sources compared in the G4 experiments.
 *
 * Every source carries the same camera-IMU pair (yaw extrinsic + time offset)
 * and the same deterministic generation sequence calib_gen_pair(g). For the
 * test harness each value is tagged with the generation it came from, so a
 * reader can tell a consistent pair from a mixed one.
 *
 *   baseline     two plain files, one per value, rewritten one after the other
 *   tmprename    one file; writer writes a temp file then rename()s it over
 *   shmmutex     shared memory + process-shared pthread mutex (default type)
 *   shmrobust    same, with PTHREAD_MUTEX_ROBUST (EOWNERDEAD after owner death)
 *   seqlock      shared memory + sequence counter, lock-free readers retry
 *   calibswitch  /dev/calibswitch, per-open snapshot, stage + commit
 *
 * Writers can be told to die (SIGKILL) between the first and second value
 * (for calibswitch: after stage, before commit).
 */
#ifndef ALTSRC_H
#define ALTSRC_H
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/mman.h>
#include <devctl.h>
#include "calibswitch.h"

#define BASE_YAW  "/dev/shmem/calib_base_yaw"
#define BASE_TOFF "/dev/shmem/calib_base_toff"
#ifndef ALT_DIR
#define ALT_DIR "/tmp"
#endif
#define ALT_FILE ALT_DIR "/calib_alt.txt"
#define ALT_TMP  ALT_DIR "/calib_alt.txt.tmp"
#define ALT_LOCK ALT_DIR "/calib_alt.txt.lock"

enum { SRC_BASELINE, SRC_TMPRENAME, SRC_SHMMUTEX, SRC_SHMROBUST, SRC_SEQLOCK, SRC_CALIBSWITCH, SRC_NOTIFY, SRC_RENAME_CHECKED, SRC_N };
static const char *const src_names[SRC_N] = { "baseline", "tmprename", "shmmutex", "shmrobust", "seqlock", "calibswitch", "notify", "rename_checked" };
static inline int src_parse(const char *s) {
    for (int i = 0; i < SRC_N; i++) if (!strcmp(s, src_names[i])) return i;
    return -1;
}

struct pairsrc { uint32_t gen_yaw, gen_toff; int32_t yaw, toff; };

struct alt_shm {
    pthread_mutex_t mtx;
    volatile uint32_t seq;          /* seqlock: odd while a write is in progress */
    volatile uint32_t gen_yaw; volatile int32_t yaw;
    volatile uint32_t gen_toff; volatile int32_t toff;
};
static inline const char *src_shm_name(int m) {
    return m == SRC_SHMMUTEX ? "/calib_alt_mtx" : m == SRC_SHMROBUST ? "/calib_alt_rob" : "/calib_alt_seq";
}
static inline int src_is_shm(int m) { return m == SRC_SHMMUTEX || m == SRC_SHMROBUST || m == SRC_SEQLOCK; }

struct srcctx {
    int m;
    int fa, fb;                     /* baseline files */
    struct alt_shm *sh;
};

static inline void put_tagged(int fd, uint32_t g, int32_t v) {
    char t[32]; int n = snprintf(t, sizeof t, "%10u %11d\n", g, v); (void)pwrite(fd, t, n, 0);
}

/* (re)create the source holding generation 1. Not used for calibswitch. */
static inline int src_init(int m) {
    int32_t y, t; calib_gen_pair(1, &y, &t);
    if (m == SRC_BASELINE) {
        int a = open(BASE_YAW, O_RDWR | O_CREAT | O_TRUNC, 0666), b = open(BASE_TOFF, O_RDWR | O_CREAT | O_TRUNC, 0666);
        if (a < 0 || b < 0) return -1;
        put_tagged(a, 1, y); put_tagged(b, 1, t); close(a); close(b);
    } else if (m == SRC_TMPRENAME || m == SRC_RENAME_CHECKED) {
        unlink(ALT_TMP);
        int a = open(ALT_FILE, O_RDWR | O_CREAT | O_TRUNC, 0666); if (a < 0) return -1;
        char s[64]; int n = snprintf(s, sizeof s, "%u %d %u %d\n", 1u, y, 1u, t);
        if (write(a, s, n) != n) return -1;
        close(a);
    } else if (src_is_shm(m)) {
        shm_unlink(src_shm_name(m));
        int fd = shm_open(src_shm_name(m), O_RDWR | O_CREAT, 0666); if (fd < 0) return -1;
        if (ftruncate(fd, sizeof(struct alt_shm))) return -1;
        struct alt_shm *sh = mmap(NULL, sizeof *sh, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        close(fd);
        if (sh == MAP_FAILED) return -1;
        memset(sh, 0, sizeof *sh);
        pthread_mutexattr_t at; pthread_mutexattr_init(&at);
        pthread_mutexattr_setpshared(&at, PTHREAD_PROCESS_SHARED);
        if (m == SRC_SHMROBUST && pthread_mutexattr_setrobust(&at, PTHREAD_MUTEX_ROBUST)) return -1;
        if (pthread_mutex_init(&sh->mtx, &at)) return -1;
        sh->gen_yaw = 1; sh->yaw = y; sh->gen_toff = 1; sh->toff = t; sh->seq = 0;
        munmap(sh, sizeof *sh);
    }
    return 0;
}

static inline int src_open(struct srcctx *c, int m) {
    memset(c, 0, sizeof *c); c->m = m; c->fa = c->fb = -1;
    if (m == SRC_BASELINE) {
        c->fa = open(BASE_YAW, O_RDWR); c->fb = open(BASE_TOFF, O_RDWR);
        return (c->fa < 0 || c->fb < 0) ? -1 : 0;
    }
    if (src_is_shm(m)) {
        int fd = shm_open(src_shm_name(m), O_RDWR, 0); if (fd < 0) return -1;
        c->sh = mmap(NULL, sizeof *c->sh, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        close(fd);
        return c->sh == MAP_FAILED ? -1 : 0;
    }
    return 0;
}
static inline void src_close(struct srcctx *c) {
    if (c->fa >= 0) close(c->fa);
    if (c->fb >= 0) close(c->fb);
    if (c->sh && c->sh != MAP_FAILED) munmap(c->sh, sizeof *c->sh);
    c->fa = c->fb = -1; c->sh = NULL;
}

static inline void abs_after_ns(struct timespec *ts, long ns) {
    clock_gettime(CLOCK_REALTIME, ts);
    ts->tv_nsec += ns; while (ts->tv_nsec >= 1000000000L) { ts->tv_nsec -= 1000000000L; ts->tv_sec++; }
}

/* counters reported by the readers */
struct srcstat { unsigned long lock_timeout, owner_dead, seq_giveup, seq_retry, lock_err; int last_err; };

/* read the current pair.
 * returns 0 fresh pair in *p, 1 no fresh pair this time (lock timed out or
 * seqlock gave up; *p keeps the previous value), -1 error. */
static inline int src_read(struct srcctx *c, struct pairsrc *p, long timeout_ns, struct srcstat *st) {
    int m = c->m;
    if (m == SRC_BASELINE) {
        char x[32] = {0}, y[32] = {0};
        if (pread(c->fa, x, sizeof x - 1, 0) <= 0) return -1;
        if (pread(c->fb, y, sizeof y - 1, 0) <= 0) return -1;
        if (sscanf(x, "%u %d", &p->gen_yaw, &p->yaw) != 2) return -1;
        if (sscanf(y, "%u %d", &p->gen_toff, &p->toff) != 2) return -1;
        return 0;
    }
    if (m == SRC_TMPRENAME || m == SRC_RENAME_CHECKED) {
        int fd = open(ALT_FILE, O_RDONLY); if (fd < 0) return -1;
        char b[96]; ssize_t n = read(fd, b, sizeof b - 1); close(fd);
        if (n <= 0) return -1;
        b[n] = 0;
        return sscanf(b, "%u %d %u %d", &p->gen_yaw, &p->yaw, &p->gen_toff, &p->toff) == 4 ? 0 : -1;
    }
    if (m == SRC_SHMMUTEX || m == SRC_SHMROBUST) {
        struct timespec ts; abs_after_ns(&ts, timeout_ns);
        int e = pthread_mutex_timedlock(&c->sh->mtx, &ts);
        if (e == ETIMEDOUT) { st->lock_timeout++; return 1; }
        if (e == EOWNERDEAD) { st->owner_dead++; int ce = pthread_mutex_consistent(&c->sh->mtx); if (ce) { st->lock_err++; st->last_err = ce; } }
        else if (e) { st->lock_err++; st->last_err = e; return -1; }
        p->gen_yaw = c->sh->gen_yaw; p->yaw = c->sh->yaw; p->gen_toff = c->sh->gen_toff; p->toff = c->sh->toff;
        pthread_mutex_unlock(&c->sh->mtx);
        return 0;
    }
    if (m == SRC_SEQLOCK) {
        struct alt_shm *s = c->sh;
        for (int tries = 0; tries < 1000; tries++) {
            uint32_t s1 = __atomic_load_n(&s->seq, __ATOMIC_ACQUIRE);
            if (s1 & 1) { st->seq_retry++; sched_yield(); continue; }
            struct pairsrc q = { s->gen_yaw, s->gen_toff, s->yaw, s->toff };
            __atomic_thread_fence(__ATOMIC_ACQUIRE);
            if (__atomic_load_n(&s->seq, __ATOMIC_RELAXED) == s1) { *p = q; return 0; }
            st->seq_retry++;
        }
        st->seq_giveup++; return 1;
    }
    if (m == SRC_CALIBSWITCH) {
        int fd = open(CALIB_PATH, O_RDONLY); if (fd < 0) return -1;
        char b[128]; ssize_t n = read(fd, b, sizeof b - 1); close(fd);
        if (n <= 0) return -1;
        b[n] = 0;
        uint32_t g; int y, t;
        if (sscanf(b, "gen=%u yaw_mdeg=%d toff_us=%d", &g, &y, &t) != 3) return -1;
        int32_t ey, et; calib_gen_pair(g, &ey, &et);
        p->gen_yaw = (y == ey) ? g : 0; p->gen_toff = (t == et) ? g : 0;
        p->yaw = y; p->toff = t;
        return 0;
    }
    return -1;
}

static inline uint32_t src_cur_gen(struct srcctx *c) {
    if (c->m == SRC_BASELINE) { char x[32] = {0}; (void)pread(c->fa, x, sizeof x - 1, 0); return (uint32_t)strtoul(x, NULL, 10); }
    if (c->m == SRC_TMPRENAME || c->m == SRC_RENAME_CHECKED) { struct pairsrc p = {0}; struct srcstat s = {0}; src_read(c, &p, 0, &s); return p.gen_yaw; }
    if (src_is_shm(c->m)) return c->sh->gen_yaw;
    return 0;
}

static int src_last_write_err;
/* write the next generation. *phase (may be NULL) is set to 1 while the
 * source is between its first and its last write, 2 while only holding the
 * mutex (mutex modes), 0 otherwise.
 * die_mid: SIGKILL self between the two values (calibswitch: before commit).
 * returns new gen (>0), 0 refused/failed, -2 writer blocked (lock timeout). */
static inline long src_write(struct srcctx *c, volatile int *phase, int die_mid, long lock_timeout_ns) {
    int32_t y, t; uint32_t g;
    int m = c->m;
#define PH(v) do { if (phase) *phase = (v); } while (0)
    if (m == SRC_CALIBSWITCH) {
        int fd = open(CALIB_PATH, O_RDWR); if (fd < 0) return 0;
        struct calib_profile p; if (devctl(fd, DCMD_CALIB_GET, &p, sizeof p, NULL)) { close(fd); return 0; }
        calib_gen_pair(p.gen + 1, &y, &t);
        struct calib_stage s = { p.gen, y, t };
        PH(1);
        int e = devctl(fd, DCMD_CALIB_STAGE, &s, sizeof s, NULL);
        if (die_mid) raise(SIGKILL);
        if (!e) e = devctl(fd, DCMD_CALIB_COMMIT, &g, sizeof g, NULL);
        close(fd); PH(0);
        return e ? 0 : (long)g;
    }
    g = src_cur_gen(c) + 1; calib_gen_pair(g, &y, &t);
    if (m == SRC_BASELINE) {
        PH(1); put_tagged(c->fa, g, y);
        if (die_mid) raise(SIGKILL);
        sched_yield();
        put_tagged(c->fb, g, t); PH(0);
        return g;
    }
    if (m == SRC_TMPRENAME || m == SRC_RENAME_CHECKED) {
        /* For the checked variant all cooperating writers serialize on a stable
         * lock file. Compare the generation observed before taking the lock. */
        int lock = -1;
        if (m == SRC_RENAME_CHECKED) {
            lock = open(ALT_LOCK, O_WRONLY | O_CREAT, 0666);
            if (lock < 0) return 0;
            struct flock exclusive = { .l_type = F_WRLCK, .l_whence = SEEK_SET };
            uint32_t current;
            if (fcntl(lock, F_SETLKW, &exclusive) == -1 ||
                !(current = src_cur_gen(c)) || current != g - 1) {
                close(lock);
                return 0;
            }
        }
        PH(1);
        int fd = open(ALT_TMP, O_WRONLY | O_CREAT | O_TRUNC, 0666);
        int ok = 0;
        if (fd >= 0) {
            char text[64];
            int n = snprintf(text, sizeof text, "%u %d ", g, y);
            ok = write(fd, text, n) == n;
            if (die_mid) raise(SIGKILL);
            sched_yield();
            n = snprintf(text, sizeof text, "%u %d\n", g, t);
            if (ok) ok = write(fd, text, n) == n;
            if (close(fd) == -1) ok = 0;
            if (ok) ok = rename(ALT_TMP, ALT_FILE) == 0;
        }
        if (lock >= 0) close(lock);
        PH(0);
        return ok ? g : 0;
    }
    if (m == SRC_SHMMUTEX || m == SRC_SHMROBUST) {
        struct timespec ts; abs_after_ns(&ts, lock_timeout_ns);
        int e = pthread_mutex_timedlock(&c->sh->mtx, &ts);
        if (e == ETIMEDOUT) return -2;
        if (e == EOWNERDEAD) pthread_mutex_consistent(&c->sh->mtx);
        else if (e) { src_last_write_err = e; return 0; }
        PH(2);                                       /* 2 = holding the lock */
        g = c->sh->gen_yaw + 1; calib_gen_pair(g, &y, &t);
        PH(1); c->sh->gen_yaw = g; c->sh->yaw = y;
        if (die_mid) raise(SIGKILL);
        sched_yield();
        c->sh->gen_toff = g; c->sh->toff = t; PH(2);
        pthread_mutex_unlock(&c->sh->mtx); PH(0);
        return g;
    }
    if (m == SRC_SEQLOCK) {     /* single-writer seqlock, as usually written */
        struct alt_shm *s = c->sh;
        PH(1);
        __atomic_fetch_add(&s->seq, 1, __ATOMIC_ACQ_REL);   /* odd: write in progress */
        __atomic_thread_fence(__ATOMIC_RELEASE);
        s->gen_yaw = g; s->yaw = y;
        if (die_mid) raise(SIGKILL);
        sched_yield();
        s->gen_toff = g; s->toff = t;
        __atomic_fetch_add(&s->seq, 1, __ATOMIC_RELEASE);   /* even: done */
        PH(0);
        return g;
    }
#undef PH
    return 0;
}
#endif
