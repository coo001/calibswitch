/* calibctl: operator CLI for /dev/calibswitch.
 *
 *   calibctl status                   current generation + daemon counters
 *   calibctl get                      one consistent snapshot of the pair
 *   calibctl diff   <profile>         preview against the observed generation
 *   calibctl commit <profile>         stage + commit in one open; refused on out-of-range values (ERANGE)
 *                                     or when base_gen is no longer current (EAGAIN)
 *   calibctl stage  <profile> [sec]   stage only, keep the open for <sec>, exit WITHOUT commit
 *                                     (the daemon drops the stage when the open goes away, even on SIGKILL)
 *   calibctl watch  [count]           print the latest observed generation after a change signal;
 *                                     count limits the number of observed changes
 *
 * Profile file (text, '#' starts a comment):
 *   yaw_mdeg = -1234      camera-IMU yaw extrinsic, milli-degrees   (required)
 *   toff_us  = 5600       camera-IMU time offset, microseconds      (required)
 *   base_gen = 3          generation the calibration was computed against (optional;
 *                         default: generation of the write descriptor at open)
 *   note     = free text  ignored
 *
 * Exit codes: 0 ok, 1 usage/I-O error, 3 out of range, 4 stale base generation, 5 bad profile file.
 */
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/iomsg.h>
#include <sys/neutrino.h>
#include "calibswitch.h"

#define EX_IO     1
#define EX_RANGE  3
#define EX_STALE  4
#define EX_FILE   5

struct profile { int32_t yaw_mdeg, toff_us; uint32_t base_gen; int has_yaw, has_toff, has_base; };

static void usage(void) {
    fprintf(stderr,
        "usage: calibctl status | get | diff <profile> | commit <profile> |\n"
        "                stage <profile> [hold_sec] | watch [count]\n");
    exit(EX_IO);
}
static int open_dev(int flags) {
    int fd = open(CALIB_PATH, flags);
    if (fd < 0) { fprintf(stderr, "calibctl: open %s: %s (is calibswitchd running?)\n", CALIB_PATH, strerror(errno)); exit(EX_IO); }
    return fd;
}
static void get(int fd, struct calib_profile *p) {
    int e = devctl(fd, DCMD_CALIB_GET, p, sizeof *p, NULL);
    if (e) { fprintf(stderr, "calibctl: DCMD_CALIB_GET: %s\n", strerror(e)); exit(EX_IO); }
}
static int in_range(int32_t yaw, int32_t toff) {
    return yaw >= CALIB_YAW_MIN_MDEG && yaw <= CALIB_YAW_MAX_MDEG && toff >= CALIB_TOFF_MIN_US && toff <= CALIB_TOFF_MAX_US;
}

/* strict parser: every non-comment line must be "key = integer" for a known key */
static int parse_int(const char *v, long lo, long hi, long *out) {
    char *end; errno = 0; long x = strtol(v, &end, 10);
    while (isspace((unsigned char)*end)) end++;
    if (errno || end == v || *end || x < lo || x > hi) return -1;
    *out = x; return 0;
}
static void load_profile(const char *path, struct profile *pr) {
    FILE *f = fopen(path, "r");
    if (!f) { fprintf(stderr, "calibctl: %s: %s\n", path, strerror(errno)); exit(EX_FILE); }
    memset(pr, 0, sizeof *pr);
    char line[256]; int ln = 0;
    while (fgets(line, sizeof line, f)) {
        ln++;
        char *h = strchr(line, '#'); if (h) *h = 0;
        char *k = line; while (isspace((unsigned char)*k)) k++;
        if (!*k) continue;
        char *eq = strchr(k, '=');
        if (!eq) { fprintf(stderr, "calibctl: %s:%d: expected 'key = value'\n", path, ln); exit(EX_FILE); }
        char *ke = eq; while (ke > k && isspace((unsigned char)ke[-1])) ke--; *ke = 0;
        char *v = eq + 1; while (isspace((unsigned char)*v)) v++;
        char *ve = v + strlen(v); while (ve > v && isspace((unsigned char)ve[-1])) ve--; *ve = 0;
        long x;
        if (!strcmp(k, "note")) continue;
        if (!strcmp(k, "yaw_mdeg") && !parse_int(v, INT32_MIN, INT32_MAX, &x)) { pr->yaw_mdeg = (int32_t)x; pr->has_yaw = 1; }
        else if (!strcmp(k, "toff_us") && !parse_int(v, INT32_MIN, INT32_MAX, &x)) { pr->toff_us = (int32_t)x; pr->has_toff = 1; }
        else if (!strcmp(k, "base_gen") && !parse_int(v, 1, UINT32_MAX, &x)) { pr->base_gen = (uint32_t)x; pr->has_base = 1; }
        else { fprintf(stderr, "calibctl: %s:%d: bad or unknown entry '%s = %s'\n", path, ln, k, v); exit(EX_FILE); }
    }
    fclose(f);
    if (!pr->has_yaw || !pr->has_toff) { fprintf(stderr, "calibctl: %s: needs both yaw_mdeg and toff_us\n", path); exit(EX_FILE); }
}
static void print_profile(const char *tag, const struct calib_profile *p) {
    printf("%-8s gen=%u yaw_mdeg=%d (%+.3f deg) toff_us=%d (%+.3f ms)\n", tag, p->gen,
           p->yaw_mdeg, p->yaw_mdeg / 1000.0, p->toff_us, p->toff_us / 1000.0);
}

static int cmd_status(void) {
    int fd = open_dev(O_RDONLY);
    struct calib_stats st;
    int e = devctl(fd, DCMD_CALIB_STATS, &st, sizeof st, NULL);
    if (e) { fprintf(stderr, "calibctl: DCMD_CALIB_STATS: %s\n", strerror(e)); return EX_IO; }
    print_profile("current", &st.cur);
    printf("daemon   uid=%d (%s)\n", st.uid, st.uid == 0 ? "root" : "privileges dropped");
    printf("counters opens=%u commits=%u discarded_stages=%u stale_refused=%u out_of_range_refused=%u notify_rounds=%u\n",
           st.opens, st.commits, st.discarded, st.stale, st.out_of_range, st.notified);
    printf("limits   yaw_mdeg [%d, %d]  toff_us [%d, %d]\n", CALIB_YAW_MIN_MDEG, CALIB_YAW_MAX_MDEG, CALIB_TOFF_MIN_US, CALIB_TOFF_MAX_US);
    return 0;
}
static int cmd_get(void) {
    int fd = open_dev(O_RDONLY); struct calib_profile p; get(fd, &p);
    print_profile("current", &p); return 0;
}
static int cmd_diff(const char *path) {
    struct profile pr; load_profile(path, &pr);
    int fd = open_dev(O_RDONLY); struct calib_profile c; get(fd, &c); close(fd);
    print_profile("current", &c);
    char bg[16]; if (pr.has_base) snprintf(bg, sizeof bg, "%u", pr.base_gen); else strcpy(bg, "(current)");
    printf("profile  %s: yaw_mdeg=%d toff_us=%d base_gen=%s\n", path, pr.yaw_mdeg, pr.toff_us, bg);
    printf("change   yaw_mdeg %d -> %d (%+.3f deg)  toff_us %d -> %d (%+.3f ms)\n",
           c.yaw_mdeg, pr.yaw_mdeg, ((int64_t)pr.yaw_mdeg - c.yaw_mdeg) / 1000.0,
           c.toff_us, pr.toff_us, ((int64_t)pr.toff_us - c.toff_us) / 1000.0);
    int rc = 0;
    if (!in_range(pr.yaw_mdeg, pr.toff_us)) {
        printf("verdict  REFUSE: outside limits yaw_mdeg [%d, %d] toff_us [%d, %d] (commit would get ERANGE)\n",
               CALIB_YAW_MIN_MDEG, CALIB_YAW_MAX_MDEG, CALIB_TOFF_MIN_US, CALIB_TOFF_MAX_US);
        rc = EX_RANGE;
    } else if (pr.has_base && pr.base_gen != c.gen) {
        printf("verdict  REFUSE: profile was computed against gen=%u but current is gen=%u (commit would get EAGAIN)\n", pr.base_gen, c.gen);
        rc = EX_STALE;
    } else {
        printf("verdict  OK against observed gen=%u\n", c.gen);
    }
    return rc;
}
/* stage on fd; returns 0 or exit code. *base gets the generation the stage is tied to. */
static int do_stage(int fd, const struct profile *pr, uint32_t *base) {
    struct calib_profile c; get(fd, &c);
    struct calib_stage s = { pr->has_base ? pr->base_gen : c.gen, pr->yaw_mdeg, pr->toff_us };
    *base = s.base_gen;
    int e = devctl(fd, DCMD_CALIB_STAGE, &s, sizeof s, NULL);
    if (e == ERANGE) { printf("stage    refused: ERANGE (yaw_mdeg=%d toff_us=%d outside limits); observed gen=%u\n", pr->yaw_mdeg, pr->toff_us, c.gen); return EX_RANGE; }
    if (e) { fprintf(stderr, "calibctl: DCMD_CALIB_STAGE: %s\n", strerror(e)); return EX_IO; }
    return 0;
}
static int cmd_commit(const char *path) {
    struct profile pr; load_profile(path, &pr);
    int fd = open_dev(O_RDWR); uint32_t base, g = 0;
    int rc = do_stage(fd, &pr, &base);
    if (rc) return rc;
    int e = devctl(fd, DCMD_CALIB_COMMIT, &g, sizeof g, NULL);
    if (e == EAGAIN) {
        struct calib_profile now; int f2 = open_dev(O_RDONLY); get(f2, &now); close(f2);
        printf("commit   refused: EAGAIN, %s was based on gen=%u but latest observed gen=%u\n", path, base, now.gen);
        return EX_STALE;
    }
    if (e) { fprintf(stderr, "calibctl: DCMD_CALIB_COMMIT: %s\n", strerror(e)); return EX_IO; }
    printf("commit   ok: %s -> gen=%u yaw_mdeg=%d toff_us=%d (based on gen=%u)\n", path, g, pr.yaw_mdeg, pr.toff_us, base);
    close(fd); return 0;
}
static int cmd_stage(const char *path, int hold) {
    struct profile pr; load_profile(path, &pr);
    int fd = open_dev(O_RDWR); uint32_t base;
    int rc = do_stage(fd, &pr, &base);
    if (rc) return rc;
    printf("stage    ok: %s staged on gen=%u (pid %d); holding %d s, then exiting WITHOUT commit\n", path, base, getpid(), hold);
    fflush(stdout);
    sleep((unsigned)hold);
    printf("stage    pid %d exiting without commit; the daemon drops the stage\n", getpid());
    return 0;
}

#define PULSE_GEN (_PULSE_CODE_MINAVAIL + 1)
static int cmd_watch(long count) {
    int chid = ChannelCreate(0);
    int coid = chid == -1 ? -1 : ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);
    if (coid == -1) { perror("calibctl: channel"); return EX_IO; }
    struct sigevent ev;
    struct timespec t0, t; clock_gettime(CLOCK_MONOTONIC, &t0);
    uint32_t last = 0; long seen = 0;
    for (;;) {
        int fd = open_dev(O_RDONLY); struct calib_profile p; get(fd, &p);
        /* QNX 8 delivers server-sent events only if the client registered them for that connection */
        SIGEV_PULSE_INIT(&ev, coid, SIGEV_PULSE_PRIO_INHERIT, PULSE_GEN, 0);
        if (MsgRegisterEvent(&ev, fd) == -1) { perror("calibctl: MsgRegisterEvent"); return EX_IO; }
        clock_gettime(CLOCK_MONOTONIC, &t);
        double ms = (t.tv_sec - t0.tv_sec) * 1e3 + (t.tv_nsec - t0.tv_nsec) / 1e6;
        if (p.gen != last) {
            char tag[48];
            if (last && p.gen > last + 1) snprintf(tag, sizeof tag, "(+%u gens)", p.gen - last);
            else snprintf(tag, sizeof tag, "%s", last ? "" : "(initial)");
            printf("watch    t=%9.1f ms gen=%u yaw_mdeg=%d toff_us=%d %s\n", ms, p.gen, p.yaw_mdeg, p.toff_us, tag);
            fflush(stdout);
            if (last) seen++;
            last = p.gen;
            if (count > 0 && seen >= count) { MsgUnregisterEvent(&ev); close(fd); return 0; }
        }
        /* arm: pulse when a newer generation than this fd's exists; if one already does, re-open now */
        int r = ionotify(fd, _NOTIFY_ACTION_POLLARM, _NOTIFY_COND_INPUT, &ev);
        if (r == -1) { perror("calibctl: ionotify"); return EX_IO; }
        if (!(r & _NOTIFY_COND_INPUT)) {
            struct _pulse pl;
            if (MsgReceivePulse(chid, &pl, sizeof pl, NULL) == -1) { perror("calibctl: MsgReceivePulse"); return EX_IO; }
        }
        MsgUnregisterEvent(&ev);
        close(fd);
    }
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 2) usage();
    const char *c = argv[1];
    if (!strcmp(c, "status") && argc == 2) return cmd_status();
    if (!strcmp(c, "get") && argc == 2) return cmd_get();
    if (!strcmp(c, "diff") && argc == 3) return cmd_diff(argv[2]);
    if (!strcmp(c, "commit") && argc == 3) return cmd_commit(argv[2]);
    if (!strcmp(c, "stage") && (argc == 3 || argc == 4)) return cmd_stage(argv[2], argc == 4 ? atoi(argv[3]) : 0);
    if (!strcmp(c, "watch") && (argc == 2 || argc == 3)) return cmd_watch(argc == 3 ? atol(argv[2]) : 0);
    usage();
    return EX_IO;
}
