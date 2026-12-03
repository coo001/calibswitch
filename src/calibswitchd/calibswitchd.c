/* calibswitchd: QNX 8.0 resource manager for /dev/calibswitch.
 *
 * - Every open() gets a private snapshot of the current generation in its OCB;
 *   read() and DCMD_CALIB_GET on that descriptor always return that generation.
 * - Writers stage on their own open (devctl) and commit; commit swaps both
 *   values and the generation number in one step of the single dispatch thread.
 * - Staged-but-uncommitted data is dropped when the OCB is freed, which the OS
 *   also does when the writer exits or is killed.
 * - Out-of-range values are refused at stage time with ERANGE.
 * - Generation-change notification: clients arm ionotify(_NOTIFY_COND_INPUT)
 *   on their fd; the condition means "a newer generation than the one this fd
 *   holds exists". Every commit triggers the armed events.
 * - Privilege drop (default user qnxuser): after the path is registered the daemon switches
 *   to a non-root uid/gid and denies + locks all process-manager abilities, so
 *   it can no longer register paths or regain root.
 *
 * usage: calibswitchd [-q] [-u user] [-g writer_group]   (-q: do not log every commit)
 */
struct calib_ocb;
#define IOFUNC_OCB_T struct calib_ocb
#include <errno.h>
#include <grp.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/iofunc.h>
#include <sys/dispatch.h>
#include <sys/resmgr.h>
#include <sys/neutrino.h>
#include <sys/procmgr.h>
#include "calibswitch.h"

struct calib_ocb {
    iofunc_ocb_t         hdr;
    struct calib_profile snap;
    char                 text[96];
    int                  text_len;
    int                  has_staged;
    struct calib_stage   staged;
};

static struct calib_profile cur = { 1, 0, 0 };
static iofunc_notify_t notify[3];
static int quiet;
static unsigned long n_open, n_commit, n_discard, n_stale, n_range, n_notified;

static IOFUNC_OCB_T *ocb_calloc(resmgr_context_t *ctp, IOFUNC_ATTR_T *attr) {
    (void)ctp; (void)attr;
    struct calib_ocb *o = calloc(1, sizeof *o);
    if (!o) return NULL;
    o->snap = cur;                                   /* per-open generation snapshot */
    o->text_len = snprintf(o->text, sizeof o->text, CALIB_TEXT_FMT,
                           o->snap.gen, o->snap.yaw_mdeg, o->snap.toff_us);
    n_open++;
    return o;
}
static void ocb_free(IOFUNC_OCB_T *o) {
    if (o->has_staged) {
        n_discard++;
        printf("[calibswitchd] close: discarded uncommitted stage (base_gen=%u yaw=%d toff=%d); current stays gen=%u\n",
                           o->staged.base_gen, o->staged.yaw_mdeg, o->staged.toff_us, cur.gen);
    }
    free(o);
}

static int io_read(resmgr_context_t *ctp, io_read_t *msg, RESMGR_OCB_T *ocb) {
    int st = iofunc_read_verify(ctp, msg, &ocb->hdr, NULL);
    if (st != EOK) return st;
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) return ENOSYS;
    size_t left = ocb->hdr.offset < ocb->text_len ? (size_t)(ocb->text_len - ocb->hdr.offset) : 0;
    size_t n = _IO_READ_GET_NBYTES(msg);
    if (n > left) n = left;
    MsgReply(ctp->rcvid, (long)n, ocb->text + ocb->hdr.offset, n);
    ocb->hdr.offset += n;
    return _RESMGR_NOREPLY;
}

/* ionotify/select/poll: input is "ready" when a newer generation exists. */
static int io_notify(resmgr_context_t *ctp, io_notify_t *msg, RESMGR_OCB_T *ocb) {
    int trig = _NOTIFY_COND_OUTPUT;                  /* writes (stage) never block */
    if (ocb->snap.gen < cur.gen) trig |= _NOTIFY_COND_INPUT;
    return iofunc_notify(ctp, msg, notify, trig, NULL, NULL);
}
static int io_close_ocb(resmgr_context_t *ctp, void *reserved, RESMGR_OCB_T *ocb) {
    iofunc_notify_remove(ctp, notify);               /* drop events armed by this client */
    return iofunc_close_ocb_default(ctp, reserved, &ocb->hdr);
}

static int in_range(const struct calib_stage *s) {
    return s->yaw_mdeg >= CALIB_YAW_MIN_MDEG && s->yaw_mdeg <= CALIB_YAW_MAX_MDEG &&
           s->toff_us  >= CALIB_TOFF_MIN_US  && s->toff_us  <= CALIB_TOFF_MAX_US;
}

static int io_devctl(resmgr_context_t *ctp, io_devctl_t *msg, RESMGR_OCB_T *ocb) {
    int st = iofunc_devctl_default(ctp, msg, &ocb->hdr);
    if (st != _RESMGR_DEFAULT) return st;
    void *data = _DEVCTL_DATA(msg->i);
    size_t out = 0;
    switch (msg->i.dcmd) {
    case DCMD_CALIB_GET:
        memcpy(data, &ocb->snap, sizeof ocb->snap); out = sizeof ocb->snap;
        break;
    case DCMD_CALIB_STATS: {
        struct calib_stats st = { cur, (uint32_t)n_open, (uint32_t)n_commit, (uint32_t)n_discard,
                                  (uint32_t)n_stale, (uint32_t)n_range, (uint32_t)n_notified, (int32_t)getuid() };
        memcpy(data, &st, sizeof st); out = sizeof st;
        break;
    }
    case DCMD_CALIB_STAGE: {
        if (!(ocb->hdr.ioflag & _IO_FLAG_WR)) return EBADF;
        struct calib_stage s; memcpy(&s, data, sizeof s);
        if (!in_range(&s)) {
            n_range++;
            printf("[calibswitchd] stage refused (ERANGE): yaw_mdeg=%d toff_us=%d outside [%d,%d] / [%d,%d]; current stays gen=%u\n",
                               s.yaw_mdeg, s.toff_us, CALIB_YAW_MIN_MDEG, CALIB_YAW_MAX_MDEG,
                               CALIB_TOFF_MIN_US, CALIB_TOFF_MAX_US, cur.gen);
            return ERANGE;
        }
        ocb->staged = s; ocb->has_staged = 1;
        break;
    }
    case DCMD_CALIB_COMMIT: {
        if (!(ocb->hdr.ioflag & _IO_FLAG_WR)) return EBADF;
        if (!ocb->has_staged) return EINVAL;
        if (ocb->staged.base_gen != cur.gen) {       /* someone else committed first */
            n_stale++; ocb->has_staged = 0;
            printf("[calibswitchd] commit refused: staged on gen=%u but current is gen=%u\n", ocb->staged.base_gen, cur.gen);
            return EAGAIN;
        }
        cur.gen++; cur.yaw_mdeg = ocb->staged.yaw_mdeg; cur.toff_us = ocb->staged.toff_us;
        ocb->has_staged = 0; n_commit++;
        if (!quiet) {
            unsigned long long published_ns = calib_monotonic_ns();
            printf("[calibswitchd] commit: now gen=%u yaw_mdeg=%d toff_us=%d published_ns=%llu\n",
                   cur.gen, cur.yaw_mdeg, cur.toff_us, published_ns);
        }
        if (notify[IOFUNC_NOTIFY_INPUT].list) {      /* wake every client armed for "newer generation" */
            n_notified++;
            if (!quiet) printf("[calibswitchd] commit: notifying armed clients (gen=%u)\n", cur.gen);
            iofunc_notify_trigger(notify, 1, IOFUNC_NOTIFY_INPUT);
        }
        uint32_t g = cur.gen; memcpy(data, &g, sizeof g); out = sizeof g;
        break;
    }
    default:
        return ENOSYS;
    }
    memset(&msg->o, 0, sizeof msg->o);
    msg->o.nbytes = (uint32_t)out;
    return _RESMGR_PTR(ctp, &msg->o, sizeof msg->o + out);
}

/* Switch to a non-root user and deny + lock every ability. Then prove it. */
static int drop_privileges(dispatch_t *dpp, uid_t uid, gid_t gid) {
    if (setgroups(0, NULL) == -1 || setgid(gid) == -1 || setuid(uid) == -1) {
        perror("setgroups/setgid/setuid");
        return -1;
    }
    int r = procmgr_ability(0, PROCMGR_ADN_ROOT | PROCMGR_ADN_NONROOT | PROCMGR_AOP_DENY |
                               PROCMGR_AOP_LOCK | PROCMGR_AID_EOL);
    if (r != EOK) { fprintf(stderr, "[calibswitchd] procmgr_ability: %s\n", strerror(r)); return -1; }
    printf("[calibswitchd] privileges dropped: uid=%d euid=%d gid=%d, all abilities denied+locked\n",
           (int)getuid(), (int)geteuid(), (int)getgid());
    /* self-check: these must fail now */
    static resmgr_connect_funcs_t cf; static resmgr_io_funcs_t iof; static iofunc_attr_t pa;
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &cf, _RESMGR_IO_NFUNCS, &iof);
    iofunc_attr_init(&pa, S_IFNAM | 0666, NULL, NULL);
    int id = resmgr_attach(dpp, NULL, "/dev/calibswitch_probe", _FTYPE_ANY, 0, &cf, &iof, &pa);
    int e1 = errno;
    printf("[calibswitchd] self-check: register another path -> %s\n", id == -1 ? strerror(e1) : "SUCCEEDED (unexpected)");
    if (id != -1) resmgr_detach(dpp, id, 0);
    int su = setuid(0); int e2 = errno;
    printf("[calibswitchd] self-check: setuid(0) -> %s\n", su == -1 ? strerror(e2) : "SUCCEEDED (unexpected)");
    return id == -1 && e1 == EPERM && su == -1 && e2 == EPERM ? 0 : -1;
}

int main(int argc, char **argv) {
    static resmgr_connect_funcs_t connect_funcs;
    static resmgr_io_funcs_t io_funcs;
    static iofunc_attr_t attr;
    static iofunc_funcs_t ocb_funcs = { .nfuncs = _IOFUNC_NFUNCS, .ocb_calloc = ocb_calloc, .ocb_free = ocb_free };
    static iofunc_mount_t mount;
    resmgr_attr_t rattr;
    const char *user = "qnxuser";
    const char *writer_group = NULL;
    int c;
    setvbuf(stdout, NULL, _IOLBF, 0);
    while ((c = getopt(argc, argv, "qu:g:")) != -1) {
        if (c == 'q') quiet = 1;
        else if (c == 'u') user = optarg;
        else if (c == 'g') writer_group = optarg;
        else { fprintf(stderr, "usage: calibswitchd [-q] [-u user] [-g writer_group]\n"); return 2; }
    }
    struct passwd *pw = getpwnam(user);
    if (!pw || !pw->pw_uid) {
        fprintf(stderr, "[calibswitchd] a non-root service account is required: %s\n", user);
        return 1;
    }
    uid_t uid = pw->pw_uid;
    gid_t gid = pw->pw_gid, write_gid = gid;
    if (writer_group) {
        struct group *group = getgrnam(writer_group);
        if (!group) { fprintf(stderr, "[calibswitchd] unknown writer group: %s\n", writer_group); return 1; }
        write_gid = group->gr_gid;
    }
    calib_gen_pair(1, &cur.yaw_mdeg, &cur.toff_us);
    IOFUNC_NOTIFY_INIT(notify);

    dispatch_t *dpp = dispatch_create();
    if (!dpp) { perror("dispatch_create"); return 1; }
    memset(&rattr, 0, sizeof rattr);
    rattr.nparts_max = 1; rattr.msg_max_size = 2048;
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &connect_funcs, _RESMGR_IO_NFUNCS, &io_funcs);
    io_funcs.read = io_read;
    io_funcs.devctl = io_devctl;
    io_funcs.notify = io_notify;
    io_funcs.close_ocb = io_close_ocb;
    iofunc_attr_init(&attr, S_IFNAM | 0664, NULL, NULL);
    attr.uid = 0;
    attr.gid = write_gid;
    attr.nbytes = 96;
    mount.funcs = &ocb_funcs;
    attr.mount = &mount;
    if (resmgr_attach(dpp, &rattr, CALIB_PATH, _FTYPE_ANY, 0, &connect_funcs, &io_funcs, &attr) == -1) {
        perror("resmgr_attach " CALIB_PATH); return 1;
    }
    printf("[calibswitchd] attached %s, gen=%u yaw_mdeg=%d toff_us=%d (pid %d)\n", CALIB_PATH, cur.gen, cur.yaw_mdeg, cur.toff_us, getpid());
    if (drop_privileges(dpp, uid, gid) != 0) {
        fprintf(stderr, "[calibswitchd] privilege self-check failed; exiting\n");
        return 1;
    }
    dispatch_context_t *ctp = dispatch_context_alloc(dpp);
    if (!ctp) { perror("dispatch_context_alloc"); return 1; }
    for (;;) {
        if (!(ctp = dispatch_block(ctp))) { perror("dispatch_block"); return 1; }
        dispatch_handler(ctp);
    }
}
