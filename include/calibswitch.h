/* CalibSwitch: shared definitions for the /dev/calibswitch resource manager,
 * its clients, and the test tools.
 *
 * A calibration profile is a camera-IMU yaw extrinsic plus a camera-IMU time
 * offset. Both come out of one calibration run, so they are only meaningful
 * as a pair. CalibSwitch hands every open() one whole generation of the pair.
 */
#ifndef CALIBSWITCH_H
#define CALIBSWITCH_H
#include <stdint.h>
#include <time.h>
#include <devctl.h>

#define CALIB_PATH "/dev/calibswitch"

struct calib_profile {      /* one calibration generation: both values travel together */
    uint32_t gen;
    int32_t  yaw_mdeg;      /* camera-IMU yaw extrinsic, milli-degrees */
    int32_t  toff_us;       /* camera-IMU time offset, microseconds */
};
struct calib_stage {        /* writer proposal, tied to the generation it was based on */
    uint32_t base_gen;
    int32_t  yaw_mdeg;
    int32_t  toff_us;
};

/* Accepted ranges. Anything outside is refused with ERANGE at stage time. */
#define CALIB_YAW_MIN_MDEG  (-10000)    /* +-10 degrees */
#define CALIB_YAW_MAX_MDEG    10000
#define CALIB_TOFF_MIN_US  (-100000)    /* +-100 ms */
#define CALIB_TOFF_MAX_US    100000

#define DCMD_CALIB_GET    __DIOF(_DCMD_MISC, 1, struct calib_profile) /* this open's snapshot */
#define DCMD_CALIB_STAGE  __DIOT(_DCMD_MISC, 2, struct calib_stage)   /* stage on this open */
#define DCMD_CALIB_COMMIT __DIOF(_DCMD_MISC, 3, uint32_t)             /* swap; returns new gen */

struct calib_stats {        /* daemon counters since start, for `calibctl status` */
    struct calib_profile cur;   /* current generation (not this open's snapshot) */
    uint32_t opens, commits, discarded, stale, out_of_range, notified;
    int32_t  uid;               /* daemon uid: 0 = root, else privileges were dropped */
};
#define DCMD_CALIB_STATS  __DIOF(_DCMD_MISC, 4, struct calib_stats)

#define CALIB_TEXT_FMT "gen=%u yaw_mdeg=%d toff_us=%d\n"

/* CLOCK_MONOTONIC is shared by the publisher and consumer on the guest. */
static inline uint64_t calib_monotonic_ns(void) {
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) == -1) return 0;
    return (uint64_t)now.tv_sec * 1000000000 + now.tv_nsec;
}

/* Deterministic synthetic calibration sequence used by benchmark writers:
 * generation g always maps to the same (yaw, toff) pair, so any reader can
 * tell which generation each value came from. Values stay inside the ranges
 * a re-mounted camera would plausibly produce (+-2.5 deg, +-15 ms). */
static inline uint32_t calib_hash(uint32_t x) {
    x ^= x >> 16; x *= 0x7feb352dU; x ^= x >> 15; x *= 0x846ca68bU; x ^= x >> 16;
    return x;
}
static inline void calib_gen_pair(uint32_t gen, int32_t *yaw_mdeg, int32_t *toff_us) {
    *yaw_mdeg = (int32_t)(calib_hash(gen * 2u + 1u) % 5001u) - 2500;
    *toff_us  = (int32_t)(calib_hash(gen * 2u + 2u) % 30001u) - 15000;
}
#endif
