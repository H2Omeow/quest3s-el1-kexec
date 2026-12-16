/* R72: R71 one-shot kernel recorder handoff with arm ABI v2 and the U1 final stamp:
 * after the single arm write, at most one Q3K3 stage 0xd3/0xd4 record, only for a
 * certified pre-ownership rejection or a write that was never invoked. Not a gate. */
/* R71: one-shot kernel recorder handoff; frozen R70 payload, gates and 500s observer. */
/* R61: Android init is PID1; its controlled rc is held on private tmpfs.
 * QTEE activation and each slot of the bounded SMCI chain need durable intent.
 * REGISTERLEGACY -> ClientEnv.open(UID 151) -> AppClient.getAppObject(keymaster64).
 * Then appobject.open(UID 150) -> Keymaster GET_VERSION(0x200), each after its own ACK.
 * GET_VERSION is the only returned-interface request; no other command or callback.
 * getAppObject may load or restart the TA; no such absence is inferred.
 * androidboot.init_rc=/proc/self/fd/123/stage.rc uses the inherited directory fd.
 * Minimal prefix8 modules load before Android; no storage mounts, reboot or SELinux writes.
 * SDAM writes are limited to the 16-byte provenance window at 0x6d.
 * Metadata I/O may block: only the writer performs it. Time limits are checked
 * between syscalls, not asserted as cancellation of a blocked kernel syscall.
 * Pre-opened fds remain subject to SELinux checks after policy load.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <limits.h>
#include <linux/magic.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <strings.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/statvfs.h>
#include <sys/sysmacros.h>
#include <sys/types.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <sys/syscall.h>
#include <sys/xattr.h>
#include <sys/prctl.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#define RAM_CAP (2U * 1024U * 1024U)
#define LOG_CAP (4U * 1024U * 1024U)
#define FREE_RESERVE (2U * 1024U * 1024U)
#define FOOTER_RESERVE 2048U
#define MOUNTINFO_CAP (128U * 1024U)
#define LIFESPAN_MS 500000LL
#define SETUP_MS 80000LL
#define STAGE_RC_CAP (1024U * 1024U)
#define STAGE_PAYLOAD_TOTAL_CAP (4U * 1024U * 1024U)
#include "payload_names.h"
_Static_assert(STAGE_PAYLOAD_COUNT <= 128U, "R70 payload entry cap");
#define STAGE_RC_FD 123
#define QTEE_MIN_UPTIME_MS 10000LL
#define QTEE_WORKER_MS 10000LL
#define QTEE_PARAM_ROOT "/sys/module/qcom_scm/parameters/"
#define QTEE_DEVICE "firmware:qtee_shmbridge"
#define QTEE_DRIVER_LINK "/sys/bus/platform/devices/" QTEE_DEVICE "/driver"
#define QTEE_DRIVER_TARGET "/sys/bus/platform/drivers/shared_memory_bridge"
#define SMCI_WORKER_MS 10000LL
#define SMCI_MIN_UPTIME_MS 45000LL
#define SMCI_PAYLOAD_CAP 17U
#define SMCI_VERSION_CAP 40956U
#define SMCI_SLOT_COUNT 5U
#define SMCI_PARAM_ROOT "/sys/module/smcinvoke_mod/parameters/"
#define SMCI_DRIVER_LINK "/sys/bus/platform/devices/firmware:qcom_smcinvoke/driver"
#define SMCI_DRIVER_TARGET "/sys/bus/platform/drivers/smcinvoke"
#define SMCI_DEVICE_PATH "/proc/1/root/dev/smcinvoke"
#define SMCI_DEVICE_NUMBER "/sys/class/smcinvoke/smcinvoke/dev"
#define SMCI_DEVICE_UID 1000U
#define SMCI_DEVICE_GID 1026U
#define CREDENTIAL_GROUP_CAP 64
#define CREDENTIAL_STATUS_CAP 4096U
#define BOOTSTRAP_MS 10000LL
#define BOOTSTRAP_ACTION_MS 2000LL
/* Optional arm uses only the published PID1 gate window, reserving ACK time. */
#define CHECKPOINT_ARM_MS 500LL
#define CHECKPOINT_GATE_MARGIN_MS 100LL
#define CHECKPOINT_MIN_ARM_MS 50LL
/* R72 U1: the one final stamp shares that gate window and the same reserve. */
#define CHECKPOINT_STAMP_MS 200LL
#define CHECKPOINT_STAGE_KERNEL_REJECTED 0xd3
#define CHECKPOINT_STAGE_WRITE_NOT_INVOKED 0xd4
#include "r71_checkpoint_abi.h"
#define CHECKPOINT_REQUEST_LENGTH R71_ARM_LENGTH
#define CHECKPOINT_PROC R71_PROC_PATH
_Static_assert(R71_ARM_LENGTH == 72 && R71_ARM_VERSION == 2, "R72 arm ABI layout");
_Static_assert(EOWNERDEAD == R71_ARM_ERRNO_OWNED, "R72 owned-failure errno");
#include "r71_checkpoint_dictionary.h"
#define SYNC_MS 1000LL
#define FINISH_GRACE_MS 500LL
#define SAMPLE_MS 250LL
#define BATCH_MS 20LL
#define BATCH_BYTES (64U * 1024U)
#define BATCH_READS 64U
#define ID_CAP 96U
#define SDAM_OFFSET 0x6d
#define SDAM_LENGTH 16U
#define MILESTONE_OBSERVER 1U
#define MILESTONE_METADATA 2U
#define MILESTONE_SYNCED 4U
#define MILESTONE_SECOND_STAGE 8U
#define MILESTONE_EXEC_FAILED 16U
_Static_assert(ATOMIC_CHAR_LOCK_FREE == 2 && ATOMIC_LONG_LOCK_FREE == 2 &&
               ATOMIC_LLONG_LOCK_FREE == 2 && ATOMIC_INT_LOCK_FREE == 2, "shared state requires lock-free atomics");

struct ram_ring {
    atomic_uint_fast64_t sequence, head;
    _Atomic unsigned char data[RAM_CAP];
    atomic_flag lock; /* R73: serializes the PID1 kmsg producer and the ACM child */
};
enum { QTEE_PHASE, QTEE_RC, QTEE_PARAMS_RC, QTEE_STAGE, QTEE_KERNEL_RC,
       QTEE_READY, QTEE_ACTIVATE, QTEE_ATTEMPTED, QTEE_MODE, QTEE_DRIVER_RC,
       QTEE_PROBE_RC, QTEE_FIELDS };
enum { QTEE_IDLE, QTEE_VALIDATE, QTEE_ACTIVATE_WRITE, QTEE_PROBE_WRITE,
       QTEE_POLL, QTEE_DONE, QTEE_FAILED };
struct qtee_report { int value[QTEE_FIELDS]; };
struct qtee_shared { atomic_uint sequence; atomic_int value[QTEE_FIELDS]; };
enum { SMCI_PHASE, SMCI_RC, SMCI_PARAMS_RC, SMCI_ONCE, SMCI_STAGE,
       SMCI_HOST_RC, SMCI_OBJECT_RESULT, SMCI_DATA, SMCI_ATTEMPTED,
       SMCI_QUARANTINED, SMCI_KERNEL_IOCTL_RC, SMCI_RETAINED_SHM,
       SMCI_RETAINED_OBJECTS, SMCI_RELEASE_SKIPPED, SMCI_DRIVER_RC,
       SMCI_IOCTL_CALLED, SMCI_IOCTL_RC, SMCI_IOCTL_ERRNO, SMCI_REQUEST_RESULT,
       SMCI_OUTPUT_FD, SMCI_OUTPUT_VALID, SMCI_OUTPUT_CHECK_RC,
       SMCI_OBJECT_CLOSE_RC, SMCI_DEVICE_CLOSE_RC, SMCI_RESPONSE_COMPLETE,
       SMCI_OBJECT_OBTAINED, SMCI_ADMISSION_STEP, SMCI_ADMISSION_RC,
       SMCI_GROUPS_RC, SMCI_GROUP_COUNT, SMCI_DEVICE_NUMBER_RC, SMCI_DEVICE_PARSE_RC,
       SMCI_OPEN_RC, SMCI_FSTAT_RC, SMCI_NODE_RC, SMCI_NODE_UID, SMCI_NODE_GID,
       SMCI_NODE_MODE, SMCI_NODE_MAJOR, SMCI_NODE_MINOR,
       SMCI_REQUEST_RC, SMCI_REAL_UID, SMCI_EFFECTIVE_UID, SMCI_TIME_MS,
       SMCI_PAYLOAD_LENGTH, SMCI_OUTPUT_OWNED, SMCI_STATUS_STABLE,
       SMCI_STATUS_PENDING, SMCI_CONSISTENCY_RC, SMCI_NEEDS_OPEN_INTENT,
       SMCI_NEEDS_APP_INTENT, SMCI_NEEDS_KEYMASTER_INTENT, SMCI_NEEDS_VERSION_INTENT,
       SMCI_KVERSION_SIZE, SMCI_KVERSION_STATUS, SMCI_KVERSION_WORD0, SMCI_KVERSION_WORD1,
       SMCI_KVERSION_WORD2, SMCI_KVERSION_WORD3, SMCI_KVERSION_VALID,
       SMCI_USER_RESPONSE_SIZE, SMCI_USER_COMMAND_STATUS, SMCI_USER_WORD0, SMCI_USER_WORD1,
       SMCI_USER_WORD2, SMCI_USER_WORD3, SMCI_VERSION_PARSED, SMCI_VERSION_PARSE_RC,
       SMCI_VERSION_VALID, SMCI_OBJECT_SUCCESS, SMCI_COPYOUTS_COMPLETE, SMCI_FIELDS };
enum { SMCI_IDLE, SMCI_VALIDATE, SMCI_OPEN, SMCI_INVOKE, SMCI_CLOSE_OBJECT,
       SMCI_CLOSE_DEVICE, SMCI_STATUS, SMCI_DONE, SMCI_FAILED, SMCI_WAIT_OPEN_INTENT,
       SMCI_WAIT_APP_INTENT, SMCI_WAIT_KEYMASTER_INTENT, SMCI_WAIT_VERSION_INTENT };
enum { SMCI_ADMIT_NONE, SMCI_ADMIT_CONTRACT, SMCI_ADMIT_DRIVER,
       SMCI_ADMIT_DEVICE_NUMBER_READ, SMCI_ADMIT_DEVICE_NUMBER_PARSE,
       SMCI_ADMIT_GROUPS, SMCI_ADMIT_OPEN, SMCI_ADMIT_FSTAT, SMCI_ADMIT_NODE,
       SMCI_ADMIT_RECHECK, SMCI_ADMIT_DEADLINE, SMCI_ADMIT_OK, SMCI_ADMIT_REQUEST };
struct smci_report {
    int64_t value[SMCI_FIELDS];
    uint64_t raw_response;
    unsigned char payload[SMCI_PAYLOAD_CAP];
};
struct smci_shared {
    atomic_uint sequence;
    atomic_int_fast64_t value[SMCI_FIELDS];
    atomic_uint_fast64_t raw_response;
    _Atomic unsigned char payload[SMCI_PAYLOAD_CAP];
};
/* One-use transaction: collector sets epoch before fork; worker publishes request_epoch
 * only after its registration report. Collector alone sets intent/ack fields. No
 * field is reset or reused while the worker exists. Tickets are ring end offsets. */
struct smci_handoff {
    atomic_uint_fast64_t epoch, request_epoch, intent_epoch, intent_ticket;
    atomic_uint_fast64_t ack_epoch, ack_ticket;
    atomic_int rc;
};
/* Separate one-use transaction. Collector seeds epoch with the OPEN ticket
 * before its ACK; the app intent/ACK must have a strictly later ticket. */
struct smci_app_handoff {
    atomic_uint_fast64_t epoch, request_epoch, intent_epoch, intent_ticket;
    atomic_uint_fast64_t ack_epoch, ack_ticket;
    atomic_int rc;
};
/* R72 U1: the arm child reports its single write() here (MAP_SHARED), so the
 * collector classifies the raw kernel result and never a converted rc. */
enum { CHECKPOINT_WRITE_NOT_INVOKED = 0, CHECKPOINT_WRITE_INVOKED = 1, CHECKPOINT_WRITE_RETURNED = 2 };
struct checkpoint_report { atomic_int started, write_phase, write_raw, done, action_rc; };
struct shared_state {
    struct ram_ring ring;
    atomic_int writer_phase, writer_rc, mount_rc, dir_sync_rc, sdam_rc;
    atomic_uint milestones;
    atomic_uint writer_step, mount_step, writer_access;
    uint32_t run_token;
    atomic_uint_fast64_t main_loop_ms; /* R65: main-loop liveness beacon for SDAM diagnostic */
    atomic_uint_fast64_t file_bytes, disk_drops, last_sync_ms, durable_cursor;
    struct qtee_shared qtee;
    struct smci_shared smci, smci_open;
    struct smci_handoff smci_handoff;
    struct smci_shared smci_app;
    struct smci_app_handoff smci_app_handoff;
    struct smci_shared smci_keymaster, smci_version;
    struct smci_handoff smci_keymaster_handoff, smci_version_handoff;
    long long deadline;
    char run_id[ID_CAP], boot_id[40];
    struct checkpoint_report checkpoint;
    /* R73x22: liveness of the kmsg sinks, shown in SDAM 120..127 by stall_child */
    atomic_int live_acm_s, live_per_s, st_acm, st_per, err_acm, err_per;
    atomic_int need_sepol;  /* R73x23: a sink got EACCES, ask sepol_child to re-apply */
};
static struct shared_state *r73_live_s;
static int r73_up_s(void)
{
    struct timespec ts; if (clock_gettime(CLOCK_BOOTTIME, &ts)) return 0; return (int)ts.tv_sec;
}
#define R73_LIVE(who, st) do { if (r73_live_s) { atomic_store(&r73_live_s->live_##who##_s, r73_up_s()); atomic_store(&r73_live_s->st_##who, (st)); } } while (0)
#define R73_LIVE_END(who, st, e) do { if (r73_live_s) { atomic_store(&r73_live_s->err_##who, (e)); R73_LIVE(who, st); } } while (0)
struct mount_record { unsigned id, major, minor; int rw; char root[128]; };
struct control_message { int kind, rc; };
enum { CONTROL_READY = 1, CONTROL_EXEC = 2, CONTROL_EXEC_FAILED = 3, CONTROL_ARMED = 4, CONTROL_ARM_WINDOW = 5 };
struct control_arm_window { struct control_message control; long long deadline; };
enum { WRITER_WAITING = 1, WRITER_OPEN = 2, WRITER_DONE = 3, WRITER_FAILED = 4 };

static long long now_ms(void)
{
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC, &t)) return 0;
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}
static void nap_ms(unsigned ms)
{
    struct timespec t = { ms / 1000, (long)(ms % 1000) * 1000000L };
    (void)nanosleep(&t, NULL);
}
static int read_text(const char *path, char *buf, size_t cap)
{
    int fd, rc = 0;
    size_t used = 0;
    unsigned interruptions = 0;
    if (cap < 2) return -EINVAL;
    fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return -errno;
    while (used < cap - 1) {
        ssize_t n = read(fd, buf + used, cap - 1 - used);
        if (n < 0 && errno == EINTR && ++interruptions < 64) continue;
        if (n < 0) { rc = -errno; break; }
        if (!n) break;
        used += (size_t)n;
    }
    if (!rc && used == cap - 1) rc = -EOVERFLOW;
    buf[used] = 0;
    close(fd);
    return rc ? rc : (int)used;
}
static int valid_id(const char *s)
{
    size_t n = strlen(s);
    if (!n || n >= ID_CAP) return 0;
    for (; *s; ++s)
        if (!((*s >= 'a' && *s <= 'z') || (*s >= '0' && *s <= '9') ||
              *s == '-' || *s == '_')) return 0;
    return 1;
}
static int load_run_id_path(const char *path, char *s)
{
    /* Room for the full 95-byte token plus CRLF and the read helper sentinel. */
    char text[ID_CAP + 3];
    int n = read_text(path, text, sizeof(text));
    s[0] = 0;
    if (n < 0) return n;
    while (n && (text[n - 1] == '\n' || text[n - 1] == '\r')) text[--n] = 0;
    if ((size_t)n != strlen(text) || !valid_id(text)) return -EINVAL;
    memcpy(s, text, (size_t)n + 1);
    return 0;
}
static int load_run_id(char *s)
{
    return load_run_id_path("/r49-run-id", s);
}
static int load_boot_id(char *s)
{
    int n = read_text("/proc/sys/kernel/random/boot_id", s, 40);
    if (n < 0) { strcpy(s, "unknown"); return n; }
    while (n && (s[n - 1] == '\n' || s[n - 1] == '\r')) s[--n] = 0;
    if (n != 36) { strcpy(s, "unknown"); return -EINVAL; }
    for (int i = 0; i < n; ++i) {
        int dash = i == 8 || i == 13 || i == 18 || i == 23;
        if (dash ? s[i] != '-' : !((s[i] >= '0' && s[i] <= '9') ||
                                  (s[i] >= 'a' && s[i] <= 'f'))) {
            strcpy(s, "unknown"); return -EINVAL;
        }
    }
    return 0;
}

/* One producer only. Atomic bytes + sequence validation avoid data races while
 * the writer copies a range that the producer may wrap and overwrite. */
static void ring_append(struct ram_ring *r, const void *data, size_t len)
{
    const unsigned char *p = data;
    while (atomic_flag_test_and_set_explicit(&r->lock, memory_order_acquire))
        sched_yield();
    uint64_t head = atomic_load_explicit(&r->head, memory_order_relaxed);
    size_t skip = len > RAM_CAP ? len - RAM_CAP : 0;
    atomic_fetch_add_explicit(&r->sequence, 1, memory_order_seq_cst);
    for (size_t i = skip; i < len; ++i)
        atomic_store_explicit(&r->data[(head + i) % RAM_CAP], p[i], memory_order_relaxed);
    atomic_store_explicit(&r->head, head + len, memory_order_release);
    atomic_fetch_add_explicit(&r->sequence, 1, memory_order_seq_cst);
    atomic_flag_clear_explicit(&r->lock, memory_order_release);
}
static int ring_copy(struct ram_ring *r, uint64_t cursor, void *data,
                     size_t cap, size_t *count, uint64_t *dropped)
{
    unsigned char *p = data;
    for (unsigned attempt = 0; attempt < 8; ++attempt) {
        uint64_t seq = atomic_load_explicit(&r->sequence, memory_order_seq_cst);
        uint64_t head, oldest, start, available;
        size_t n;
        if (seq & 1) continue;
        head = atomic_load_explicit(&r->head, memory_order_acquire);
        if (cursor > head) return -EINVAL;
        oldest = head > RAM_CAP ? head - RAM_CAP : 0;
        start = cursor < oldest ? oldest : cursor;
        available = head - start;
        n = available < cap ? (size_t)available : cap;
        for (size_t i = 0; i < n; ++i)
            p[i] = atomic_load_explicit(&r->data[(start + i) % RAM_CAP], memory_order_relaxed);
        atomic_thread_fence(memory_order_seq_cst);
        if (atomic_load_explicit(&r->sequence, memory_order_seq_cst) != seq) continue;
        *count = n;
        *dropped = start - cursor;
        return 0;
    }
    return -EAGAIN;
}
#ifndef SDAM_OF_FULLNAME
#define SDAM_OF_FULLNAME "/soc/qcom,spmi@c42d000/qcom,pmk8550@0/sdam@8500"
#endif
#ifndef SYSFS_NVMEM_BASE
#define SYSFS_NVMEM_BASE "/sys/bus/nvmem/devices"
#endif
/* Find <base>/spmi_sdamN/nvmem whose uevent OF_FULLNAME is SDAM_OF_FULLNAME. */
static int find_sdam_nvmem_in(const char *base, char *out, size_t outlen)
{
    DIR *d = opendir(base);
    if (!d) return 0;
    const char *want = "OF_FULLNAME=" SDAM_OF_FULLNAME;
    size_t wl = strlen(want);
    struct dirent *e;
    int found = 0;
    while (!found && (e = readdir(d)) != NULL) {
        if (strncmp(e->d_name, "spmi_sdam", 9) != 0) continue;
        char ue[320];
        snprintf(ue, sizeof(ue), "%s/%s/uevent", base, e->d_name);
        int fd = open(ue, O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        static char buf[4096];
        ssize_t n = read(fd, buf, sizeof(buf) - 1);
        close(fd);
        if (n <= 0) continue;
        buf[n] = 0;
        for (char *p = buf; (p = strstr(p, want)) != NULL; p += wl) {
            int line_start = (p == buf) || (p[-1] == '\n');
            char c = p[wl];
            if (line_start && (c == '\n' || c == '\0')) {
                snprintf(out, outlen, "%s/%s/nvmem", base, e->d_name);
                found = 1;
                break;
            }
        }
    }
    closedir(d);
    return found;
}

/* Write len bytes at byte offset off of a sysfs nvmem file. 0 on success, -errno otherwise. */
static int sdam_write(const char *path, unsigned off, const unsigned char *buf, size_t len)
{
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return -errno;
    if (lseek(fd, (off_t)off, SEEK_SET) < 0) { int e = errno; close(fd); return -e; }
    ssize_t w = write(fd, buf, len);
    int saved = errno;
    close(fd);
    if (w < 0) return -saved;
    return (size_t)w == len ? 0 : -EIO;
}


static void r73_crumb(unsigned off, const char *t)
{
    static char path[320]; static int ok = -1;
    if (ok != 1) { ok = find_sdam_nvmem_in(SYSFS_NVMEM_BASE, path, sizeof path) ? 1 : 0; if (ok != 1) return; }
    unsigned char b[24]; memset(b, 0, sizeof b);
    size_t L = strlen(t); if (L > 23) L = 23; memcpy(b, t, L);
    for (int i = 0; i < 3; ++i) (void)sdam_write(path, off + 8u * (unsigned)i, b + 8 * i, 8);
}
static void r73_crumb8(unsigned off, const char *t)
{
    static char path[320]; static int ok = -1;
    if (off == 0x60) return;  /* R73z29: 96..119 belongs to the kernel heartbeat (qcom-reboot-reason hb_ms) */
    if (ok != 1) { ok = find_sdam_nvmem_in(SYSFS_NVMEM_BASE, path, sizeof path) ? 1 : 0; if (ok != 1) return; }
    unsigned char b[8]; memset(b, 0, sizeof b);
    size_t L = strlen(t); if (L > 8) L = 8; memcpy(b, t, L);
    (void)sdam_write(path, off, b, 8);
}
static void record_line(struct shared_state *s, const char *fmt, ...)
{
    char text[2048];
    va_list ap;
    int prefix = snprintf(text, sizeof(text), "\nR49 t_ms=%lld ", now_ms()), n;
    if (prefix < 0 || (size_t)prefix >= sizeof(text) - 2) return;
    va_start(ap, fmt);
    n = vsnprintf(text + prefix, sizeof(text) - (size_t)prefix - 1, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    size_t used = (size_t)prefix + (size_t)n;
    if (used >= sizeof(text) - 1) used = sizeof(text) - 2;
    text[used++] = '\n';
    ring_append(&s->ring, text, used);
    {   int kw = open("/dev/kmsg", O_WRONLY | O_CLOEXEC | O_NONBLOCK);
        if (kw >= 0) { size_t o = (text[0] == '\n') ? 1 : 0; (void)!write(kw, text + o, used - o - 1); close(kw); } }
    {   text[used - 1] = 0;
        char *body = text + prefix;
        if (!strncmp(body, "R73_", 4)) r73_crumb(0x48, body + 4);
        (void)0;
    }
}

static int has_option(const char *list, const char *option)
{
    size_t n = strlen(option);
    for (const char *p = list; p && *p;) {
        const char *end = strchr(p, ',');
        size_t len = end ? (size_t)(end - p) : strlen(p);
        if (len == n && !memcmp(p, option, n)) return 1;
        p = end ? end + 1 : NULL;
    }
    return 0;
}
static int parse_device(const char *s, unsigned *maj, unsigned *min)
{
    char end;
    if (sscanf(s, "%u:%u%c", maj, min, &end) != 2) return -EINVAL;
    return 0;
}
/* R73: USB CDC-ACM log transport, created from the earliest userspace. It
 * mounts configfs privately, binds acm.gs0 to the first UDC and replays the
 * bounded RAM ring from cursor zero, so no /metadata or logd is involved.
 * The reader never advances past bytes it has not written completely. */
/* Not "g1": configfs is global, and Android's init.usb.configfs.rc writes
 * "none" to g1/UDC at boot (sys.usb.config=none), which unbound this gadget
 * (r73z19). Android's own g1 now just fails to claim the busy UDC. */
#define ACM_GADGET "/config/usb_gadget/r73acm"
#define ACM_STREAM_MS 420000LL
#define R73_SHELL_PORTS 2
static int acm_write(const char *path, const char *text)
{
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return -errno;
    size_t len = strlen(text), off = 0;
    while (off < len) {
        ssize_t n = write(fd, text + off, len - off);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { int rc = n < 0 ? -errno : -EIO; close(fd); return rc; }
        off += (size_t)n;
    }
    if (close(fd)) return -errno;
    return 0;
}
static int acm_mkdir(const char *path)
{
    if (!mkdir(path, 0755) || errno == EEXIST) return 0;
    return -errno;
}
static int acm_first_udc(char *name, size_t cap)
{
    DIR *d = opendir("/sys/class/udc");
    if (!d) return -errno;
    struct dirent *e;
    int rc = -ENOENT;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (strlen(e->d_name) >= cap) { rc = -ENAMETOOLONG; break; }
        strcpy(name, e->d_name);
        rc = 0;
        break;
    }
    closedir(d);
    return rc;
}
/* R73b: dwc3 core child only appears after a peripheral role is selected. */
static int obs_role_write_all(struct shared_state *s, const char *val)
{
    DIR *d = opendir("/sys/class/usb_role");
    if (!d) return -errno;
    struct dirent *e;
    int best = -ENOENT;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char p[320];
        snprintf(p, sizeof(p), "/sys/class/usb_role/%s/role", e->d_name);
        int rc = acm_write(p, val);
        record_line(s, "R73_ROLE %s rc=%d", e->d_name, rc);
        if (rc == 0) best = 0;
    }
    closedir(d);
    return best;
}
static void obs_usb_role_trigger(struct shared_state *s)
{
    const char *SS = "/sys/bus/platform/devices/a600000.ssusb";
    char p[320];
    snprintf(p, sizeof(p), "%s/mode", SS);
    long long glue_end = now_ms() + 40000;
    while (now_ms() < glue_end && (access(p, F_OK) || access("/sys/class/usb_role", F_OK))) nap_ms(50);
    nap_ms(500);
    record_line(s, "R73_USB_GLUE_READY mode_exists=%d waited_ms=%lld", access(p, F_OK) == 0, 40000 - (glue_end - now_ms()));
    int rm = acm_write(p, "peripheral");
    if (rm) rm = acm_write(p, "peripheral\n");
    snprintf(p, sizeof(p), "%s/usb_data_enabled", SS);
    (void)acm_write(p, "1");
    snprintf(p, sizeof(p), "%s/usb_role", SS);
    int ru = acm_write(p, "device");
    int rr = obs_role_write_all(s, "device");
    long long end = now_ms() + 8000;
    while (now_ms() < end && access("/sys/bus/platform/devices/a600000.dwc3", F_OK)) nap_ms(50);
    record_line(s, "R73_USB_ROLE mode=%d knob=%d all=%d core=%d", rm, ru, rr,
                access("/sys/bus/platform/devices/a600000.dwc3", F_OK) == 0);
}
static int acm_gadget_ready(struct shared_state *s)
{
    int rc;
    if ((rc = acm_mkdir("/config"))) return rc;
    if (mount("configfs", "/config", "configfs", 0, NULL) && errno != EBUSY)
        return -errno;
    if ((rc = acm_mkdir(ACM_GADGET)) ||
        (rc = acm_mkdir(ACM_GADGET "/strings")) ||
        (rc = acm_mkdir(ACM_GADGET "/strings/0x409")) ||
        (rc = acm_mkdir(ACM_GADGET "/configs")) ||
        (rc = acm_mkdir(ACM_GADGET "/configs/b.1")) ||
        (rc = acm_mkdir(ACM_GADGET "/configs/b.1/strings")) ||
        (rc = acm_mkdir(ACM_GADGET "/configs/b.1/strings/0x409")) ||
        (rc = acm_mkdir(ACM_GADGET "/functions")) ||
        (rc = acm_mkdir(ACM_GADGET "/functions/acm.gs0"))) return rc;
    if ((rc = acm_write(ACM_GADGET "/idVendor", "0x2833\n"))) return rc;
    if ((rc = acm_write(ACM_GADGET "/idProduct", "0x5013\n"))) return rc;
    if ((rc = acm_write(ACM_GADGET "/bcdDevice", "0x0100\n"))) return rc;
    if ((rc = acm_write(ACM_GADGET "/strings/0x409/serialnumber", "Q3S-R73-ACM\n"))) return rc;
    if ((rc = acm_write(ACM_GADGET "/strings/0x409/manufacturer", "Meta\n"))) return rc;
    if ((rc = acm_write(ACM_GADGET "/strings/0x409/product", "Quest 3S R73 ACM\n"))) return rc;
    if ((rc = acm_write(ACM_GADGET "/configs/b.1/strings/0x409/configuration", "R73 ACM kmsg\n"))) return rc;
    if ((rc = acm_write(ACM_GADGET "/configs/b.1/MaxPower", "250\n"))) return rc;
    if (symlink(ACM_GADGET "/functions/acm.gs0", ACM_GADGET "/configs/b.1/acm.gs0") && errno != EEXIST)
        return -errno;
    int nsh = 0, xrc = 0; /* R73z55: optional shell ports gs1 (user) and gs2 (tools) */
    for (int k = 1; k <= R73_SHELL_PORTS && !xrc; ++k) {
        char fn[96], ln[96];
        snprintf(fn, sizeof fn, ACM_GADGET "/functions/acm.gs%d", k);
        snprintf(ln, sizeof ln, ACM_GADGET "/configs/b.1/acm.gs%d", k);
        xrc = acm_mkdir(fn);
        if (!xrc && symlink(fn, ln) && errno != EEXIST) xrc = -errno;
        if (!xrc) nsh = k;
    }
    obs_usb_role_trigger(s);
    char udc[128] = {0};
    long long end = now_ms() + 20000;
    while (now_ms() < end && acm_first_udc(udc, sizeof(udc))) nap_ms(50);
    if (!udc[0]) return -ENODEV;
    record_line(s, "R73_ACM_UDC name=%s", udc);
    r73_crumb8(0x60, "C1 udc");
    rc = acm_write(ACM_GADGET "/UDC", udc);
    while (rc && nsh) { /* not enough endpoints or FIFO: the log port matters most */
        char ln[96]; xrc = rc;
        snprintf(ln, sizeof ln, ACM_GADGET "/configs/b.1/acm.gs%d", nsh--);
        (void)unlink(ln);
        rc = acm_write(ACM_GADGET "/UDC", udc);
    }
    record_line(s, "R73_SHELL ports=%d last_rc=%d", nsh, xrc);
    if (rc) { char t[16]; snprintf(t, sizeof t, "C2 %d", rc); r73_crumb8(0x60, t); return rc; }
    r73_crumb8(0x60, "C2 ok");
    char dev[64] = {0};
    end = now_ms() + 10000;
    while (now_ms() < end) {
        int n = read_text("/sys/class/tty/ttyGS0/dev", dev, sizeof(dev));
        if (n > 0) break;
        nap_ms(50);
    }
    if (!dev[0]) { r73_crumb8(0x60, "C3 nodev"); return -ENODEV; }
    r73_crumb8(0x60, "C3 dev");
    unsigned maj, min;
    char extra;
    { char *nl = strchr(dev, '\n'); if (nl) *nl = 0; }
    if (sscanf(dev, "%u:%u%c", &maj, &min, &extra) != 2) { r73_crumb8(0x60, "C3 parse"); return -EINVAL; }
    unlink("/dev/ttyGS0");
    if (mknod("/dev/ttyGS0", S_IFCHR | 0666, makedev(maj, min))) { char t[16]; snprintf(t, sizeof t, "C4 %d", errno); r73_crumb8(0x60, t); return -errno; }
    r73_crumb8(0x60, "C4 ok");
    for (int k = 1; k <= nsh; ++k) {
        char d1[64] = "", sp[64], dp[32]; unsigned a = 0, b = 0;
        snprintf(sp, sizeof sp, "/sys/class/tty/ttyGS%d/dev", k); snprintf(dp, sizeof dp, "/dev/ttyGS%d", k);
        for (int i = 0; i < 40 && read_text(sp, d1, sizeof d1) <= 0; ++i) nap_ms(50);
        if (sscanf(d1, "%u:%u", &a, &b) == 2) { (void)unlink(dp); (void)mknod(dp, S_IFCHR | 0600, makedev(a, b)); }
    }
    return 0;
}
static int acm_open_tty(void)
{
    int fd = open("/dev/ttyGS0", O_RDWR | O_NONBLOCK | O_NOCTTY | O_CLOEXEC);
    if (fd < 0) return -errno;
    struct termios t;
    if (!tcgetattr(fd, &t)) {
        cfmakeraw(&t);
        t.c_cflag |= CLOCAL;
        (void)tcsetattr(fd, TCSANOW, &t);
    }
    return fd;
}

/* R73u: list a directory as seen by Android init (/proc/1/root/...) into the tty. */
static void r73_tty_lsdir(int fd, const char *tag, const char *path)
{
    char line[1024]; int used = snprintf(line, sizeof line, "<4>[R73_DIAG] %s:", tag);
    DIR *d = opendir(path);
    if (!d) used += snprintf(line + used, sizeof line - used, " opendir_rc=%d", -errno);
    else {
        struct dirent *e;
        while ((e = readdir(d)) != NULL && used < (int)sizeof line - 80) {
            if (e->d_name[0] == '.') continue;
            used += snprintf(line + used, sizeof line - used, " %s", e->d_name);
        }
        closedir(d);
    }
    used += snprintf(line + used, sizeof line - used, "\r\n");
    if (used > (int)sizeof line) used = sizeof line;
    (void)!write(fd, line, (size_t)used);
}

/* R73x: "same kind of line" counter. Digits are ignored (runs collapse to '#'),
 * so a crash/restart loop maps to a few keys. Used by the stall watchdog (only
 * novel lines count as progress) and by the ACM stream (fold repeats). */
struct r73_seen { uint64_t h; uint32_t n; };
static uint64_t r73_line_key(const char *m)
{
    uint64_t h = 1469598103934665603ULL; int in_num = 0;
    for (; *m; ++m) {
        unsigned char c = (unsigned char)*m;
        if (c >= '0' && c <= '9') { if (in_num) continue; in_num = 1; c = '#'; }
        else in_num = 0;
        h ^= c; h *= 1099511628211ULL;
    }
    return h | 1;
}
static uint32_t r73_seen_bump(struct r73_seen *t, size_t cap, uint64_t h)
{
    size_t i = (size_t)h & (cap - 1);
    for (size_t k = 0; k < cap; ++k) {
        if (t[i].h == h) return ++t[i].n;
        if (!t[i].h) { t[i].h = h; t[i].n = 1; return 1; }
        i = (i + 1) & (cap - 1);
    }
    return UINT32_MAX;
}
static int r73_is_marker(const char *m)
{
    return strstr(m, "R73_") || strstr(m, "R70_") || strstr(m, "R61_") || strstr(m, "R49 ");
}
/* R73z11: what guard's vold_metadata_mount_namespace check sees: every /proc
 * entry whose comm is "vold", its mount ns, statvfs flags of
 * /proc/<pid>/root/metadata/vold and its /metadata mountinfo lines. */
static void r73_tty(int fd, const char *fmt, ...)
{
    char b[600]; va_list ap; va_start(ap, fmt);
    int n = vsnprintf(b, sizeof b - 3, fmt, ap); va_end(ap);
    if (n < 0) return; if (n > (int)sizeof b - 3) n = (int)sizeof b - 3;
    b[n++] = '\r'; b[n++] = '\n';
    size_t off = 0; long long wend = now_ms() + 1000;
    while (off < (size_t)n && now_ms() < wend) {
        ssize_t w = write(fd, b + off, (size_t)n - off);
        if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) { nap_ms(1); continue; }
        if (w <= 0) break; off += (size_t)w; }
}
static int r73_slurp(const char *path, char *buf, size_t cap);
static void r73_vold_mi(int fd, const char *tag, const char *pid)
{
    static char mi[65536]; char path[64];
    snprintf(path, sizeof path, "/proc/%s/mountinfo", pid);
    int n = r73_slurp(path, mi, sizeof mi);
    if (n <= 0) { r73_tty(fd, "<4>[R73_VOLD] %s pid=%s mountinfo rc=%d", tag, pid, n); return; }
    int shown = 0;
    for (char *line = mi, *nl; line && *line && shown < 8; line = nl) {
        nl = strchr(line, '\n'); if (nl) *nl++ = 0;
        if (strstr(line, " /metadata")) { r73_tty(fd, "<4>[R73_VOLD] %s pid=%s mi %.400s", tag, pid, line); ++shown; }
    }
}
static int r73_vold_pid;
static void r73_pid_probe(int fd, const char *why, const char *root, int pid)
{
    char path[128], buf[2048]; struct stat st;
    snprintf(path, sizeof path, "%s/proc/%d", root, pid);
    int sr = stat(path, &st); int se = sr ? errno : 0;
    snprintf(path, sizeof path, "%s/proc/%d/comm", root, pid);
    int cn = r73_slurp(path, buf, 64); if (cn > 0 && buf[cn - 1] == '\n') buf[cn - 1] = 0;
    r73_tty(fd, "<4>[R73_VOLD] %s probe root=%s pid=%d stat=%d errno=%d comm_rc=%d comm=%s", why, *root ? root : "self", pid, sr, se, cn, cn > 0 ? buf : "-");
    snprintf(path, sizeof path, "%s/proc/%d/status", root, pid);
    int n = r73_slurp(path, buf, sizeof buf);
    if (n > 0) { for (char *line = buf, *nl; line && *line; line = nl) { nl = strchr(line, '\n'); if (nl) *nl++ = 0;
        if (!strncmp(line, "Uid:", 4) || !strncmp(line, "Gid:", 4) || !strncmp(line, "CapEff:", 7) || !strncmp(line, "State:", 6) || !strncmp(line, "NSpid:", 6))
            r73_tty(fd, "<4>[R73_VOLD] %s probe root=%s pid=%d %s", why, *root ? root : "self", pid, line); } }
    else r73_tty(fd, "<4>[R73_VOLD] %s probe root=%s pid=%d status_rc=%d", why, *root ? root : "self", pid, n);
    char ns[64]; snprintf(path, sizeof path, "%s/proc/%d/ns/mnt", root, pid);
    ssize_t k = readlink(path, ns, sizeof ns - 1); int ke = k < 0 ? errno : 0; if (k > 0) ns[k] = 0; else ns[0] = 0;
    struct statvfs sv; memset(&sv, 0, sizeof sv);
    snprintf(path, sizeof path, "%s/proc/%d/root/metadata/vold", root, pid);
    int vr = statvfs(path, &sv); int ve = vr ? errno : 0;
    r73_tty(fd, "<4>[R73_VOLD] %s probe root=%s pid=%d ns=%s ns_errno=%d statvfs=%d errno=%d f_flag=%#lx", why, *root ? root : "self", pid, ns, ke, vr, ve, (unsigned long)sv.f_flag);
}
static void r73_guard_replica(int fd, const char *why, const char *procroot)
{
    DIR *d = opendir(procroot); int match = 0, total = 0, oerr = 0, lastoe = 0, withvold = 0;
    struct dirent *e; char path[160], buf[64], st[1024];
    while (d && (e = readdir(d))) {
        if (!e->d_name[0] || strspn(e->d_name, "0123456789") != strlen(e->d_name)) continue;
        ++total;
        snprintf(path, sizeof path, "%s/%s/cmdline", procroot, e->d_name);
        int f = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
        if (f < 0) { ++oerr; lastoe = errno; continue; }
        ssize_t r = read(f, buf, sizeof buf - 1); close(f);
        if (r < 0) { ++oerr; lastoe = errno; continue; }
        buf[r] = 0;
        int m = r >= 17 && !memcmp(buf + 12, "vold", 4) && buf[16] == 0;
        if (!memmem(buf, (size_t)r, "vold", 4)) continue;
        ++withvold; if (m) ++match;
        char esc[80]; size_t k = 0; for (ssize_t i = 0; i < r && k < sizeof esc - 1; ++i) esc[k++] = buf[i] ? buf[i] : ' '; esc[k] = 0;
        char ppid[40] = "-", state[40] = "-", nm[40] = "-";
        snprintf(path, sizeof path, "%s/%s/status", procroot, e->d_name);
        if (r73_slurp(path, st, sizeof st) > 0) for (char *line = st, *nl; line && *line; line = nl) { nl = strchr(line, '\n'); if (nl) *nl++ = 0;
            if (!strncmp(line, "PPid:", 5)) snprintf(ppid, sizeof ppid, "%s", line + 5);
            else if (!strncmp(line, "State:", 6)) snprintf(state, sizeof state, "%s", line + 6);
            else if (!strncmp(line, "Name:", 5)) snprintf(nm, sizeof nm, "%s", line + 5); }
        r73_tty(fd, "<4>[R73_VOLD] %s replica root=%s pid=%s guard_match=%d len=%zd ppid=%s state=%s name=%s cmd=%s", why, procroot, e->d_name, m, r, ppid, state, nm, esc);
    }
    if (d) closedir(d);
    r73_tty(fd, "<4>[R73_VOLD] %s replica root=%s total=%d open_err=%d last_errno=%d with_vold=%d guard_match=%d", why, procroot, total, oerr, lastoe, withvold, match);
}
static void r73_vold_diag(int fd, const char *why)
{
    r73_guard_replica(fd, why, "/proc");
    r73_guard_replica(fd, why, "/proc/1/root/proc");
    if (r73_vold_pid > 0) {
        r73_pid_probe(fd, why, "", r73_vold_pid);
        r73_pid_probe(fd, why, "/proc/1/root", r73_vold_pid);
        char path[64], buf[64];
        for (int q = r73_vold_pid - 4; q <= r73_vold_pid + 4; ++q) {
            snprintf(path, sizeof path, "/proc/%d/comm", q);
            int cn = r73_slurp(path, buf, sizeof buf); if (cn > 0 && buf[cn - 1] == '\n') buf[cn - 1] = 0;
            r73_tty(fd, "<4>[R73_VOLD] %s near pid=%d comm_rc=%d comm=%s", why, q, cn, cn > 0 ? buf : "-");
        }
    }
    char ns[64], path[96], buf[128];
    ssize_t k = readlink("/proc/1/ns/mnt", ns, sizeof ns - 1); if (k > 0) ns[k] = 0; else snprintf(ns, sizeof ns, "err%d", errno);
    r73_tty(fd, "<4>[R73_VOLD] %s pid1_ns=%s", why, ns);
    r73_vold_mi(fd, why, "1");
    DIR *d = opendir("/proc"); int vold = 0, total = 0, cerr = 0, lerr = 0;
    struct dirent *e;
    while (d && (e = readdir(d))) {
        if (e->d_name[0] < '0' || e->d_name[0] > '9') continue;
        ++total;
        snprintf(path, sizeof path, "/proc/%s/comm", e->d_name);
        int n = r73_slurp(path, buf, sizeof buf);
        if (n < 0) { ++cerr; lerr = -n; continue; }
        while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r')) buf[--n] = 0;
        if (strcmp(buf, "vold")) continue;
        ++vold;
        snprintf(path, sizeof path, "/proc/%s/ns/mnt", e->d_name);
        k = readlink(path, ns, sizeof ns - 1); if (k > 0) ns[k] = 0; else snprintf(ns, sizeof ns, "err%d", errno);
        struct statvfs sv; memset(&sv, 0, sizeof sv);
        snprintf(path, sizeof path, "/proc/%s/root/metadata/vold", e->d_name);
        int sr = statvfs(path, &sv); int se = sr ? errno : 0;
        r73_tty(fd, "<4>[R73_VOLD] %s vold pid=%s ns=%s statvfs=%d errno=%d f_flag=%#lx", why, e->d_name, ns, sr, se, (unsigned long)sv.f_flag);
        r73_vold_mi(fd, why, e->d_name);
    }
    if (d) closedir(d);
    r73_tty(fd, "<4>[R73_VOLD] %s done vold=%d procs=%d comm_err=%d last_errno=%d", why, vold, total, cerr, lerr);
}
static void acm_stream(struct shared_state *s, int fd)
{
    static const char hello[] = "=== R73_OBS_KMSG_BEGIN ===\r\n";
    ssize_t hw = write(fd, hello, sizeof(hello) - 1);
    { char t[24]; snprintf(t, sizeof t, "H%d e%d", (int)hw, hw < 0 ? errno : 0); r73_crumb8(0x60, t); }
    long long last_crumb = now_ms();
    int kfd = open("/dev/kmsg", O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    /* R73z49c: replay the whole ring (early SMMU handoff lines precede the ACM). */
    if (kfd >= 0) (void)lseek(kfd, 0, SEEK_SET);
    char rec[8192], out[8300];
    uint64_t sent = 0;
    long long end = now_ms() + ACM_STREAM_MS;
    int filtered = 0; unsigned long long gaps = 0, folded = 0, folded_said = 0; long long fold_ms = 0;
    r73_live_s = s;
    while (kfd >= 0 && now_ms() < end) {
        R73_LIVE(acm, 'R');
        ssize_t r = read(kfd, rec, sizeof(rec) - 1);
        if (r < 0 && errno == EAGAIN) { nap_ms(20); continue; }
        if (r < 0 && errno == EPIPE) {
            char g[96]; int gn = snprintf(g, sizeof g, "<4>[R73_ACM] kmsg overrun gap=%llu (lines lost)\r\n", ++gaps);
            (void)!write(fd, g, (size_t)gn); continue; }
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) { R73_LIVE_END(acm, 'E', r < 0 ? errno : 0); break; }
        rec[r] = 0;
        unsigned lvl = 0; unsigned long long seq = 0, us = 0;
        char *semi = strchr(rec, ';'), *msg = semi ? semi + 1 : rec;
        (void)sscanf(rec, "%u,%llu,%llu", &lvl, &seq, &us);
        char *nl = strchr(msg, '\n'); if (nl) *nl = 0;
        {   struct timespec bt; clock_gettime(CLOCK_BOOTTIME, &bt);
            long long up_us = (long long)bt.tv_sec * 1000000LL + bt.tv_nsec / 1000;
            long long lag_ms = (up_us - (long long)us) / 1000;
            int nf = filtered ? (lag_ms > 1000) : (lag_ms > 3000);
            if (nf != filtered) {
                char m[96]; int mn = snprintf(m, sizeof m, "<4>[R73_ACM] %s lag_ms=%lld\r\n", nf ? "lagging: keyword filter ON" : "caught up: full log", lag_ms);
                (void)!write(fd, m, (size_t)mn); filtered = nf; }
        }
        if (!filtered) {
            if (strstr(msg, "HEARTBEAT")) continue;
        } else
        {   static const char *const keys[] = { "init", "R49", "R61", "R70", "R71", "R73", "selinux", "SELinux", "avc", "fs_mgr",
                "apexd", "reboot", "panic", "Kernel", "Unable", "fail", "FAIL", "error", "Error", "denied", "mount", "dm-", "verity",
                "watchdog", "Oops", "BUG", "heap", "cma", "CMA", "qseecom", "ueventd", "oldboot", "Call trace", "pc :", "lr :", "ufs", "binder", "servicemanager", "logd", "linker", "abort", "smmu", "handoff", NULL };
            int keep = (lvl & 7) <= 4;
            static const char *const drop[] = { "Loading module", "Loaded kernel module", "staging directory", "deferred probe timeout",
                "geni_se_resources_init", "Could not get usb psy", "HEARTBEAT", "IPC Logging", "invalid resource", NULL };
            for (int di = 0; drop[di]; ++di) if (strstr(msg, drop[di])) { keep = -1; break; }
            if (keep < 0) continue;
            for (int ki = 0; !keep && keys[ki]; ++ki) if (strstr(msg, keys[ki])) keep = 1;
            if (!keep) continue;
        }
        {   const char *vp = strstr(msg, "started service 'vold' has pid ");
            if (vp) r73_vold_pid = atoi(vp + strlen("started service 'vold' has pid ")); }
        {   static int vd_pre, vd_fail;
            if (!vd_pre && strstr(msg, "/dev/r70/guard metadata)' has pid")) { vd_pre = 1; r73_vold_diag(fd, "pre"); }
            if (vd_fail < 2 && strstr(msg, "R70_GUARD FAIL step=vold")) { ++vd_fail; r73_vold_diag(fd, "fail"); } }
        if (!r73_is_marker(msg) && !strstr(msg, "handoff: stale") && !strstr(msg, "handoff: adopted idx")) {
            static struct r73_seen seen[16384];
            if (r73_seen_bump(seen, 16384, r73_line_key(msg)) > 20) { ++folded; continue; }
        }
        if (folded != folded_said && now_ms() - fold_ms > 5000) {
            char m[96]; int mn = snprintf(m, sizeof m, "<4>[R73_ACM] folded repeated lines total=%llu\r\n", folded);
            (void)!write(fd, m, (size_t)mn); folded_said = folded; fold_ms = now_ms(); }
        int n = snprintf(out, sizeof(out), "<%u>[%5llu.%06llu] %s\r\n", lvl & 7, us / 1000000ULL, us % 1000000ULL, msg);
        if (n <= 0) continue;
        if ((size_t)n > sizeof(out)) n = (int)sizeof(out);
        size_t off = 0; long long wend = now_ms() + 3000;
        R73_LIVE(acm, 'W');
        while (off < (size_t)n && now_ms() < wend) {
            ssize_t w = write(fd, out + off, (size_t)n - off);
            if (w < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                atomic_store(&s->err_acm, errno);
                if (errno == EACCES) atomic_store(&s->need_sepol, 1);
            }
            if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) { nap_ms(1); continue; }
            if (w <= 0) break;
            off += (size_t)w;
        }
        sent += off;
        if (now_ms() - last_crumb > 1000) { char t[24]; snprintf(t, sizeof t, "S%llu", (unsigned long long)sent); r73_crumb8(0x60, t); last_crumb = now_ms(); }
    }
    if (kfd >= 0) close(kfd);
    if (atomic_load(&s->st_acm) != 'E') R73_LIVE(acm, 'X');
    (void)s; (void)sent;
}


/* R73w: runtime grants via the KernelSU driver fd (SET_SEPOLICY, root only).
 * The fd is taken before Android loads its policy; the anon inode is S_PRIVATE and
 * the fd's creator sid equals ours, so the later ioctl needs no extra SELinux grant.
 * Grants are applied once PID1 runs as u:r:init:s0 (policy published), before the
 * stage.rc "on init" guard gate. Read-only grants for init; kmsg open/write for us. */
#define R73_KSU_MAGIC1 0xDEADBEEFu
#define R73_KSU_MAGIC2 0xCAFEBABEu
#define R73_KSU_IOCTL_SET_SEPOLICY 0xC0004B04u
struct r73_ksu_sepol_cmd { uint64_t data_len; uint64_t data; };
static size_t r73_sepol_str(uint8_t *b, size_t o, size_t cap, const char *v)
{
    uint32_t n = (uint32_t)strlen(v);
    if (o > cap || cap - o < 4u + n + 1u) return cap + 1;
    memcpy(b + o, &n, 4); memcpy(b + o + 4, v, n + 1);
    return o + 4 + n + 1;
}
/* R73z12: logcat relay. Streams main/system/crash from logd's reader socket
 * (reached through PID1's root, the collector lives in its own mount ns) and
 * writes W/E/F lines, plus I/D lines of TEE/keymint/vold-ish tags, to kmsg as
 * "LC ..." so the ACM stream carries them. Repeated lines are capped. */
struct r73_logger_entry { uint16_t len, hdr_size; int32_t pid; uint32_t tid, sec, nsec, lid, uid; };
static int r73_lc_tag_hot(const char *tag)
{
    static const char *const hot[] = { "qsee", "keymint", "km", "vold", "tee", "mink", "smci", "crypt", "keystore",
        "gatekeeper", "fs_mgr", "apexd", "secure", "tz", "spu", "spss", "secureprocessor", "init", "SystemServer", "SystemServiceManager", "strata", "SurfaceFlinger", "HWComposer", NULL };
    for (int i = 0; hot[i]; ++i) if (strcasestr(tag, hot[i])) return 1;
    return 0;
}
/* R73: make the misc partition read-only before Android init runs. A vdc
 * failure under the handoff would otherwise make init write a bootloader
 * message (reboot_into_recovery --prompt_and_wipe_data) and the next cold
 * boot would stop in recovery. If read-only cannot be confirmed in time, the
 * deadman restarts at once: nothing in Android has touched misc by then. */
#define R73_MISC_DEADLINE_S 9
static long long r73_uptime_s(void);
static int r73_deadman_write(unsigned secs);
static int r73_find_part(const char *want, dev_t *dev, char *name, size_t cap)
{
    DIR *d = opendir("/sys/class/block");
    struct dirent *e; int found = 0;
    if (!d) return -errno;
    while ((e = readdir(d))) {
        char p[PATH_MAX], t[4096], *save = NULL; unsigned maj = 0, mnr = 0; int hm = 0, hn = 0, hit = 0;
        if (e->d_name[0] == '.') continue;
        snprintf(p, sizeof p, "/sys/class/block/%s/uevent", e->d_name);
        if (read_text(p, t, sizeof t) < 0) continue;
        for (char *l = strtok_r(t, "\n", &save); l; l = strtok_r(NULL, "\n", &save)) {
            if (!strncmp(l, "PARTNAME=", 9) && !strcmp(l + 9, want)) hit = 1;
            else if (!strncmp(l, "MAJOR=", 6)) hm = sscanf(l + 6, "%u", &maj) == 1;
            else if (!strncmp(l, "MINOR=", 6)) hn = sscanf(l + 6, "%u", &mnr) == 1;
        }
        if (!hit) continue;
        if (!hm || !hn || !maj) { closedir(d); return -EINVAL; }
        if (found++) { closedir(d); return -EEXIST; }
        *dev = makedev(maj, mnr); snprintf(name, cap, "%s", e->d_name);
    }
    closedir(d);
    return found ? 0 : -ENOENT;
}
static void miscro_child(struct shared_state *s, int control, int kfd_in, int rcdir)
{
    (void)s;
    if (control >= 0) close(control);
    if (kfd_in >= 0) close(kfd_in);
    if (rcdir >= 0) close(rcdir);
    int kw = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
    dev_t dev = 0; char name[64] = "?"; int rc, ro = -1, polls = 0;
    for (;;) {
        rc = r73_find_part("misc", &dev, name, sizeof name);
        if (rc != -ENOENT || r73_uptime_s() >= R73_MISC_DEADLINE_S) break;
        ++polls; nap_ms(50);
    }
    if (!rc) {
        unlink("/dev/r73-misc");
        if (mknod("/dev/r73-misc", S_IFBLK | 0600, dev)) rc = -errno;
        else {
            int fd = open("/dev/r73-misc", O_RDONLY | O_CLOEXEC);
            if (fd < 0) rc = -errno;
            else {
                int one = 1;
                if (ioctl(fd, BLKROSET, &one)) rc = -errno;
                else if (ioctl(fd, BLKROGET, &ro)) rc = -errno;
                else if (ro != 1) rc = -EPERM;
                close(fd);
            }
            unlink("/dev/r73-misc");
        }
    }
    if (kw >= 0) dprintf(kw, "<4>R73_MISC_RO %s rc=%d ro=%d part=%s dev=%u:%u polls=%d uptime_s=%lld\n",
                         rc ? "FAIL" : "ok", rc, ro, name, major(dev), minor(dev), polls, r73_uptime_s());
    if (rc) {
        int d = r73_deadman_write(1);
        if (kw >= 0) dprintf(kw, "<0>R73_MISC_RO not confirmed: deadman set to 1s rc=%d\n", d);
    }
    if (kw >= 0) close(kw);
    _exit(0);
}
static void logcat_child(struct shared_state *s, int control, int kfd_in, int rcdir)
{
    if (control >= 0) close(control);
    if (kfd_in >= 0) close(kfd_in);
    if (rcdir >= 0) close(rcdir);
    int kw = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
    if (kw < 0) _exit(0);
    long long end = now_ms() + LIFESPAN_MS, next_note = 0; int sk = -1, tries = 0, last_err = 0;
    while (now_ms() < end && sk < 0) {
        int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
        if (fd >= 0) {
            struct sockaddr_un a; memset(&a, 0, sizeof a); a.sun_family = AF_UNIX;
            snprintf(a.sun_path, sizeof a.sun_path, "/proc/1/root/dev/socket/logdr");
            if (!connect(fd, (struct sockaddr *)&a, sizeof a)) sk = fd;
            else { last_err = errno; close(fd); }
        } else last_err = errno;
        ++tries;
        if (sk < 0) {
            if (now_ms() > next_note && tries > 1) { char m[96]; int n = snprintf(m, sizeof m, "<4>R73_LC waiting tries=%d errno=%d\n", tries, last_err);
                (void)!write(kw, m, (size_t)n); next_note = now_ms() + 15000; }
            nap_ms(300);
        }
    }
    if (sk < 0) _exit(0);
    static const char cmd[] = "stream lids=0,3,4";
    if (write(sk, cmd, sizeof cmd - 1) < 0) { char m[64]; int n = snprintf(m, sizeof m, "<4>R73_LC cmd errno=%d\n", errno); (void)!write(kw, m, (size_t)n); _exit(0); }
    { char m[64]; int n = snprintf(m, sizeof m, "<4>R73_LC connected tries=%d\n", tries); (void)!write(kw, m, (size_t)n); }
    static uint8_t buf[5 * 1024 + 64];
    static struct r73_seen seen[8192];
    unsigned long long relayed = 0, capped = 0;
    while (now_ms() < end) {
        ssize_t r = recv(sk, buf, sizeof buf - 1, 0);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        if ((size_t)r < sizeof(struct r73_logger_entry)) continue;
        struct r73_logger_entry h; memcpy(&h, buf, sizeof h);
        size_t hs = h.hdr_size >= 20 && h.hdr_size <= 64 ? h.hdr_size : sizeof h;
        if (hs + h.len > (size_t)r || h.len < 3) continue;
        uint8_t *p = buf + hs; p[h.len] = 0;
        unsigned prio = p[0]; const char *tag = (const char *)p + 1;
        size_t tl = strnlen(tag, h.len - 1); if (tl + 2 > h.len) continue;
        char *msg = (char *)tag + tl + 1;
        if (!(prio >= 5 || (prio >= 3 && r73_lc_tag_hot(tag)))) continue;
        for (char *q = msg; *q; ++q) if (*q == '\n' || *q == '\r') *q = '|';
        size_t ml = strlen(msg); while (ml && msg[ml - 1] == '|') msg[--ml] = 0;
        char key[160]; snprintf(key, sizeof key, "%s:%.120s", tag, msg);
        if (r73_seen_bump(seen, 8192, r73_line_key(key)) > 6) { ++capped; continue; }
        static const char pc[] = "??VDIWEF";
        char out[720]; int n = snprintf(out, sizeof out, "<4>LC %c/%.48s(%d:%u): %.600s\n", prio < 8 ? pc[prio] : '?', tag, h.pid, h.uid, msg);
        if (n > 0) { if (n > (int)sizeof out - 1) n = (int)sizeof out - 1; (void)!write(kw, out, (size_t)n); ++relayed; }
        if ((relayed & 255) == 0 && capped) { char m[96]; int mn = snprintf(m, sizeof m, "<4>R73_LC relayed=%llu capped=%llu\n", relayed, capped); (void)!write(kw, m, (size_t)mn); }
    }
    (void)s; _exit(0);
}
static void sepol_child(struct shared_state *s, int control, int kfd_in, int rcdir)
{
    if (control >= 0) close(control);
    if (kfd_in >= 0) close(kfd_in);
    if (rcdir >= 0) close(rcdir);
    int kw = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
    int ksu = -1;
    long rr = syscall(__NR_reboot, (long)R73_KSU_MAGIC1, (long)R73_KSU_MAGIC2, 0L, &ksu);
    int re = errno;
    record_line(s, "R73_SEPOL fd=%d reboot_rc=%ld errno=%d kmsg_w=%d", ksu, rr, rr < 0 ? re : 0, kw);
    if (ksu < 0) { r73_crumb8(0x78, "SPnofd"); _exit(0); }
    long long t0 = now_ms(), deadline = t0 + 180000;
    char ctx[64]; int ok = 0;
    while (now_ms() < deadline) {
        int fd = open("/proc/1/attr/current", O_RDONLY | O_CLOEXEC);
        if (fd >= 0) { ssize_t n = read(fd, ctx, sizeof ctx - 1); close(fd);
            if (n > 0) { ctx[n] = 0; if (!strncmp(ctx, "u:r:init:s0", 11)) { ok = 1; break; } } }
        nap_ms(2);
    }
    if (!ok) { record_line(s, "R73_SEPOL timeout waiting for init domain"); r73_crumb8(0x78, "SPtmo"); _exit(0); }
    static const char *const rules[][4] = {
        { "init", "vendor_dmabuf_qseecom_heap_device", "chr_file", "getattr" },
        { "init", "sysfs", "file", "open" },
        { "init", "vendor_sysfs_boot_adsp", "file", "getattr" },
        { "init", "vendor_sysfs_boot_cdsp", "file", "getattr" },
        { "init", "vendor_sysfs_boot_cvp", "file", "getattr" },
        { "kernel", "tmpfs", "chr_file", "open" },
        { "kernel", "tmpfs", "chr_file", "write" },
        /* R73z42: rc064.rc waits for /dev/dri/card0 before starting the composer;
         * stat() on it was denied, so the wait always timed out after 15 s. */
        { "init", "graphics_device", "chr_file", "getattr" },
        { "vendor_init", "graphics_device", "chr_file", "getattr" },
        /* R73z45: stall dump of the composer / surfaceflinger threads */
        { "kernel", "hal_graphics_composer_default", "dir", "search" },
        { "kernel", "hal_graphics_composer_default", "dir", "read" },
        { "kernel", "hal_graphics_composer_default", "dir", "open" },
        { "kernel", "hal_graphics_composer_default", "file", "read" },
        { "kernel", "hal_graphics_composer_default", "file", "open" },
        { "kernel", "hal_graphics_composer_default", "lnk_file", "read" },
        { "kernel", "surfaceflinger", "dir", "search" },
        { "kernel", "surfaceflinger", "dir", "read" },
        { "kernel", "surfaceflinger", "dir", "open" },
        { "kernel", "surfaceflinger", "file", "read" },
        { "kernel", "surfaceflinger", "file", "open" },
        { "kernel", "surfaceflinger", "lnk_file", "read" },
        /* R73z49c: /proc/<pid>/task getattr, hidepid ptrace check, /proc/<tid>/stack */
        { "kernel", "hal_graphics_composer_default", "dir", "getattr" },
        { "kernel", "hal_graphics_composer_default", "file", "getattr" },
        { "kernel", "hal_graphics_composer_default", "process", "ptrace" },
        { "kernel", "surfaceflinger", "dir", "getattr" },
        { "kernel", "surfaceflinger", "file", "getattr" },
        { "kernel", "surfaceflinger", "process", "ptrace" },
        { "kernel", "kernel", "capability", "sys_ptrace" },
        { "kernel", "kernel", "capability", "sys_module" },  /* R73z52: sensorlock.ko after policy load */
        { "kernel", "kernel", "system", "module_load" },
        /* R73z55: the USB shell moves itself into KernelSU's domain */
        { "kernel", "kernel", "process", "setcurrent" },
        { "kernel", "ksu", "process", "dyntransition" },
        /* R73z55: display_child reads the connector, backlight and fps nodes */
        { "kernel", "sysfs_graphics", "dir", "search" },
        { "kernel", "sysfs_graphics", "file", "read" },
        { "kernel", "sysfs_graphics", "file", "open" },
        { "kernel", "sysfs_graphics", "file", "getattr" },
        /* R73z50: vendor.oculus.hardware.composer-service runs as strata */
        { "kernel", "strata", "dir", "search" },
        { "kernel", "strata", "dir", "read" },
        { "kernel", "strata", "dir", "open" },
        { "kernel", "strata", "dir", "getattr" },
        { "kernel", "strata", "file", "read" },
        { "kernel", "strata", "file", "open" },
        { "kernel", "strata", "file", "getattr" },
        { "kernel", "strata", "process", "ptrace" },
        { "kernel", "system_server", "dir", "search" },
        { "kernel", "system_server", "dir", "read" },
        { "kernel", "system_server", "dir", "open" },
        { "kernel", "system_server", "dir", "getattr" },
        { "kernel", "system_server", "file", "read" },
        { "kernel", "system_server", "file", "open" },
        { "kernel", "system_server", "file", "getattr" },
        { "kernel", "system_server", "process", "ptrace" },
        /* R73z11: guard metadata walks /proc (hidepid) for vold and statvfs's
         * /proc/<vold>/root/metadata/vold: read-only proc access to vold. */
        /* patched guard identifies vold by /proc/<pid>/attr/current ("u:r:vold:s0") */
        { "init", "vold", "process", "getattr" },
        /* observer-side diagnosis of the same check */
        { "kernel", "vold", "dir", "search" },
        { "kernel", "vold", "file", "read" },
        { "kernel", "vold", "file", "open" },
        { "kernel", "vold", "lnk_file", "read" },
        { "kernel", "metadata_file", "dir", "search" },
        { "kernel", "labeledfs", "filesystem", "getattr" },
        { "kernel", "rootfs", "dir", "search" },
        /* logcat relay: connect to PID1's /dev/socket/logdr */
        { "kernel", "init", "lnk_file", "read" },
        { "kernel", "init", "file", "read" },
        { "kernel", "init", "dir", "search" },
        { "kernel", "socket_device", "dir", "search" },
        { "kernel", "logdr_socket", "sock_file", "write" },
        { "kernel", "logd", "unix_stream_socket", "connectto" },  /* SEQPACKET is unix_stream_socket */
        { "kernel", "kernel", "unix_stream_socket", "create" },
        { "kernel", "kernel", "unix_stream_socket", "connect" },
        { "kernel", "kernel", "unix_stream_socket", "read" },
        { "kernel", "kernel", "unix_stream_socket", "write" },
        /* init_cloexec module parameter below (and deadman re-arming) */
        { "kernel", "sysfs", "file", "open" },
        { "kernel", "sysfs", "file", "write" },
        /* R73z27: persistent kmsg copy in /data/local/tmp (persist_child) */
        { "kernel", "system_data_root_file", "dir", "search" },
        { "kernel", "system_data_file", "dir", "search" },
        { "kernel", "shell_data_file", "dir", "search" },
        { "kernel", "shell_data_file", "dir", "write" },
        { "kernel", "shell_data_file", "dir", "add_name" },
        { "kernel", "shell_data_file", "file", "create" },
        { "kernel", "shell_data_file", "file", "open" },
        { "kernel", "shell_data_file", "file", "write" },
        { "kernel", "shell_data_file", "file", "getattr" },
        { "kernel", "kernel", "capability", "dac_override" },  /* /data/local/tmp is shell:shell 0771 */
    };
    static uint8_t buf[16384]; size_t o = 0; unsigned nr = 0; /* 74 rules need 4295 bytes */
    for (size_t i = 0; i < sizeof rules / sizeof rules[0]; ++i) {
        uint32_t hdr[2] = { 1u /* NORMAL_PERM */, 1u /* ALLOW */ };
        if (o + 8 > sizeof buf) break;
        memcpy(buf + o, hdr, 8); o += 8;
        for (int a = 0; a < 4; ++a) o = r73_sepol_str(buf, o, sizeof buf, rules[i][a]);
        if (o > sizeof buf) break;
        ++nr;
    }
    struct r73_ksu_sepol_cmd cmd = { (uint64_t)o, (uint64_t)(uintptr_t)buf };
    long long t1 = now_ms();
    int r = ioctl(ksu, R73_KSU_IOCTL_SET_SEPOLICY, &cmd); int e = errno;
    long long t2 = now_ms();
    char line[200];
    int ln = snprintf(line, sizeof line, "<4>R73_SEPOL applied rc=%d errno=%d rules=%u wait_ms=%lld ioctl_ms=%lld\n", r, r < 0 ? e : 0, nr, t1 - t0, t2 - t1);
    if (kw >= 0) (void)!write(kw, line, (size_t)ln);
    record_line(s, "R73_SEPOL applied rc=%d errno=%d rules=%u", r, r < 0 ? e : 0, nr);
    { char t[16]; snprintf(t, sizeof t, "SP%d/%d", r, r < 0 ? e : 0); r73_crumb8(0x78, t); }
    /* R73: once PID 1 runs second-stage init (its last exec), mark its stage
     * fd close-on-exec: init keeps /proc/1/fd/123, services stop inheriting it
     * (zygote aborts forking system_server on the SELinux "/null" stand-in). */
    {
        char cl[160], fi[256]; int stage2 = 0, wr = -ENOENT, flags_ok = -1; long long dl = now_ms() + 60000;
        while (now_ms() < dl) {
            int fd = open("/proc/1/cmdline", O_RDONLY | O_CLOEXEC);
            if (fd >= 0) {
                ssize_t n = read(fd, cl, sizeof cl - 1); close(fd);
                if (n > 0) { cl[n] = 0; size_t a = strlen(cl); if ((size_t)n > a + 1 && !strcmp(cl + a + 1, "second_stage")) { stage2 = 1; break; } }
            }
            nap_ms(5);
        }
        if (stage2) {
            int fd = open("/sys/module/qcom_reboot_reason/parameters/init_cloexec", O_WRONLY | O_CLOEXEC);
            if (fd < 0) wr = -errno;
            else { wr = write(fd, "123", 3) == 3 ? 0 : -errno; close(fd); }
            int n = read_text("/proc/1/fdinfo/123", fi, sizeof fi);
            if (n > 0) { char *f = strstr(fi, "flags:"); unsigned long fl = 0;
                if (f && sscanf(f + 6, "%lo", &fl) == 1) flags_ok = (fl & O_CLOEXEC) ? 1 : 0; }
        }
        char l2[200];
        int m = snprintf(l2, sizeof l2, "<4>R73_CLOEXEC stage2=%d write=%d fd123_cloexec=%d\n", stage2, wr, flags_ok);
        if (kw >= 0) (void)!write(kw, l2, (size_t)m);
    }
    /* R73x23: r73z32/r73z37 lose both the ACM relay and the /data copy ~70 ms after
     * init starts usbd/adbd (28.8 s). Theory: the runtime grants get lost. Re-apply
     * them when a sink reports EACCES and every 15 s otherwise. (x21 re-applied every
     * second: each KernelSU policy swap also resets the AVC and notifies userspace,
     * too much churn.) */
    {
        long long dl = now_ms() + LIFESPAN_MS, next = now_ms() + 15000; int last = r, n = 0;
        while (now_ms() < dl) {
            nap_ms(250);
            int want = atomic_exchange(&s->need_sepol, 0);
            if (!want && now_ms() < next) continue;
            int rr2 = ioctl(ksu, R73_KSU_IOCTL_SET_SEPOLICY, &cmd); int e2 = errno; ++n;
            next = now_ms() + 15000;
            if (want || rr2 != last || n <= 2) {
                char l3[120]; int m3 = snprintf(l3, sizeof l3, "<4>R73_SEPOL reapply n=%d why=%s rc=%d errno=%d\n", n, want ? "eacces" : "timer", rr2, rr2 < 0 ? e2 : 0);
                if (kw >= 0) (void)!write(kw, l3, (size_t)m3);
                last = rr2;
            }
        }
    }
    if (kw >= 0) close(kw);
    close(ksu);
    _exit(0);
}
/* R73r: stall watchdog. The kernel deadman (quest_handoff.deadman, the same
 * emergency_restart() path as the 540 s recovery) is re-armed to R73_STALL_S on
 * every Android progress line. No progress for R73_STALL_S -> restart to stock.
 * Armed by the first R73_SEQ line (PID1 module preload). Observer heartbeat lines
 * never count as progress. No kick after R73_STALL_CAP_S of uptime, so the worst
 * case stays at the original 540 s. sys.boot_completed=1 sets 600 s once (time to
 * inspect over adb; the deadman is never cancelled here) and ends the child. */
#define R73_STALL_S 30u
#define R73_STALL_LATE_S 90u /* R73z50: after "R73_RC composer start" init is mostly silent */
#define R73_STALL_CAP_S 510LL
#define R73_DEADMAN_PARAM "/sys/module/quest_handoff/parameters/deadman"
static int r73_deadman_write(unsigned secs)
{
    int fd = open(R73_DEADMAN_PARAM, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return -errno;
    char b[16]; int n = snprintf(b, sizeof b, "%u", secs);
    ssize_t w = write(fd, b, (size_t)n); int e = errno; close(fd);
    return w == n ? 0 : (w < 0 ? -e : -EIO);
}
static long long r73_uptime_s(void)
{
    struct timespec ts; if (clock_gettime(CLOCK_BOOTTIME, &ts)) return 0; return (long long)ts.tv_sec;
}
/* R73: when nothing new has happened for a while, show where PID1 (module
 * preload / init) and any D-state task are, plus all-CPU backtraces once. */
static int r73_slurp(const char *path, char *buf, size_t cap)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC); if (fd < 0) return -errno;
    size_t n = 0; for (;;) { ssize_t r = read(fd, buf + n, cap - 1 - n); if (r <= 0) break; n += (size_t)r; if (n >= cap - 1) break; }
    close(fd); buf[n] = 0; return (int)n;
}
static void r73_stall_task(struct shared_state *s, int round, const char *pid, const char *tag)
{
    static const char *const files[] = { "wchan", "stack", NULL };
    char path[64], buf[4096];
    for (int i = 0; files[i]; ++i) {
        snprintf(path, sizeof path, "/proc/%s/%s", pid, files[i]);
        int n = r73_slurp(path, buf, sizeof buf);
        if (n <= 0) { record_line(s, "R73_STALL r%d %s pid=%s %s rc=%d", round, tag, pid, files[i], n); continue; }
        int ln = 0;
        for (char *line = buf, *nl; line && *line && ln < 32; line = nl, ++ln) {
            nl = strchr(line, '\n'); if (nl) *nl++ = 0;
            record_line(s, "R73_STALL r%d %s pid=%s %s %s", round, tag, pid, files[i], line);
        }
    }
}
/* R73z45: wchan + kernel stack of every thread of the display processes, so a
 * hang inside the composer's init (no D state, nothing in sysrq-w) is visible. */
static void r73_stall_procs(struct shared_state *s, int round)
{
    static const char *const names[] = { "composer-service", "surfaceflinger", "system_server", NULL };
    DIR *d = opendir("/proc"); if (!d) return;
    struct dirent *e; char path[96], buf[4096];
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] < '1' || e->d_name[0] > '9') continue;
        snprintf(path, sizeof path, "/proc/%s/cmdline", e->d_name);
        int n = r73_slurp(path, buf, 256); if (n <= 0) continue;
        int hit = 0; for (int i = 0; names[i]; ++i) if (strstr(buf, names[i])) hit = 1;
        if (!hit) continue;
        record_line(s, "R73_STALL r%d proc pid=%s cmd=%s", round, e->d_name, buf);
        char tdir[64]; snprintf(tdir, sizeof tdir, "/proc/%s/task", e->d_name);
        DIR *t = opendir(tdir); if (!t) { record_line(s, "R73_STALL r%d proc pid=%s task_dir errno=%d", round, e->d_name, errno); continue; }
        struct dirent *te; int nt = 0;
        while ((te = readdir(t)) != NULL && nt < 48) {
            if (te->d_name[0] < '1' || te->d_name[0] > '9') continue;
            ++nt;
            char comm[32] = "?", wchan[96] = "?", st[8] = "?";
            snprintf(path, sizeof path, "%s/%s/comm", tdir, te->d_name);
            if (r73_slurp(path, comm, sizeof comm) > 0) { char *nl = strchr(comm, '\n'); if (nl) *nl = 0; }
            snprintf(path, sizeof path, "%s/%s/wchan", tdir, te->d_name);
            r73_slurp(path, wchan, sizeof wchan);
            snprintf(path, sizeof path, "%s/%s/stat", tdir, te->d_name);
            if (r73_slurp(path, buf, sizeof buf) > 0) { char *r = strrchr(buf, ')'); if (r && r[1] == ' ') { st[0] = r[2]; st[1] = 0; } }
            record_line(s, "R73_STALL r%d thr pid=%s tid=%s comm=%s st=%s wchan=%s", round, e->d_name, te->d_name, comm, st, wchan);
            snprintf(path, sizeof path, "%s/%s/stack", tdir, te->d_name);
            n = r73_slurp(path, buf, sizeof buf);
            int ln = 0;
            for (char *line = n > 0 ? buf : NULL, *nl; line && *line && ln < 12; line = nl, ++ln) {
                nl = strchr(line, '\n'); if (nl) *nl++ = 0;
                record_line(s, "R73_STALL r%d thr tid=%s %s", round, te->d_name, line);
            }
        }
        closedir(t);
    }
    closedir(d);
}
static void r73_stall_dump(struct shared_state *s, int round, long long idle_ms)
{
    char buf[1024];
    int n = r73_slurp("/proc/1/stat", buf, sizeof buf);
    char *rp = n > 0 ? strrchr(buf, ')') : NULL;
    record_line(s, "R73_STALL r%d idle_ms=%lld pid1_state=%c", round, idle_ms, rp && rp[1] ? rp[2] : '?');
    r73_stall_task(s, round, "1", "pid1");
    DIR *d = opendir("/proc"); int shown = 0, dstate = 0;
    if (d) {
        struct dirent *e;
        while ((e = readdir(d)) != NULL) {
            if (e->d_name[0] < '1' || e->d_name[0] > '9' || !strcmp(e->d_name, "1")) continue;
            char path[64]; snprintf(path, sizeof path, "/proc/%s/stat", e->d_name);
            if (r73_slurp(path, buf, sizeof buf) <= 0) continue;
            char *r = strrchr(buf, ')'); if (!r || r[1] != ' ' || r[2] != 'D') continue;
            ++dstate;
            if (shown >= 6) continue;
            char *l = strchr(buf, '('); char comm[32] = "?";
            if (l && r > l) { size_t cn = (size_t)(r - l - 1); if (cn >= sizeof comm) cn = sizeof comm - 1; memcpy(comm, l + 1, cn); comm[cn] = 0; }
            record_line(s, "R73_STALL r%d dtask pid=%s comm=%s", round, e->d_name, comm);
            r73_stall_task(s, round, e->d_name, "dtask");
            ++shown;
        }
        closedir(d);
    }
    record_line(s, "R73_STALL r%d dstate_total=%d", round, dstate);
    if (round <= 2) r73_stall_procs(s, round);
    if (round == 1) {
        int fd = open("/proc/sysrq-trigger", O_WRONLY | O_CLOEXEC);
        int rl = -1, rw = -1;
        if (fd >= 0) { rl = (int)write(fd, "l", 1); rw = (int)write(fd, "w", 1); close(fd); }
        record_line(s, "R73_STALL r%d sysrq fd=%d l=%d w=%d", round, fd < 0 ? -errno : 0, rl, rw);
    }
}
/* R73z70: once Android is up, keep pushing the deadman back while system_server
 * exists. A wedged kernel/userspace stops the renewals and the device restarts to
 * stock within 600 s. Values below 600 (a requested reset) and 0 (disabled) are
 * never touched; larger values set by hand are renewed as they are. */
static int r73_system_server_up(void)
{
    static char pid[24]; char path[64], cl[64];
    if (pid[0]) { snprintf(path, sizeof path, "/proc/%s/cmdline", pid);
        if (r73_slurp(path, cl, sizeof cl) > 0 && !strncmp(cl, "system_server", 13)) return 1;
        pid[0] = 0; }
    DIR *d = opendir("/proc"); struct dirent *e; int up = 0;
    while (d && !up && (e = readdir(d)) != NULL) {
        if (e->d_name[0] < '1' || e->d_name[0] > '9') continue;
        snprintf(path, sizeof path, "/proc/%.20s/cmdline", e->d_name);
        if (r73_slurp(path, cl, sizeof cl) > 0 && !strncmp(cl, "system_server", 13)) { snprintf(pid, sizeof pid, "%.20s", e->d_name); up = 1; }
    }
    if (d) closedir(d);
    return up;
}
static void r73_deadman_renew_loop(struct shared_state *s)
{
    int last = -2; unsigned n = 0;
    for (;;) {
        nap_ms(60000);
        char b[32]; long v = -1;
        if (r73_slurp(R73_DEADMAN_PARAM, b, sizeof b) > 0) v = strtol(b, NULL, 10);
        int up = r73_system_server_up(), st = v < 0 ? -1 : v < 600 ? 2 : up;
        int rc = st == 1 ? r73_deadman_write((unsigned)v) : 0;
        if (st == 1 && !rc) ++n;
        if (st != last || rc) record_line(s, "R73_RENEW state=%d deadman=%ld system_server=%d rc=%d n=%u", st, v, up, rc, n);
        last = st;
    }
}
static void stall_child(struct shared_state *s, int control, int kfd_in, int rcdir)
{
    if (control >= 0) close(control);
    if (kfd_in >= 0) close(kfd_in);
    if (rcdir >= 0) close(rcdir);
    int kfd = open("/dev/kmsg", O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    record_line(s, "R73_WDOG start kmsg_rc=%d stall_s=%u cap_s=%lld", kfd < 0 ? -errno : 0, R73_STALL_S, R73_STALL_CAP_S);
    if (kfd < 0) _exit(0);
    (void)lseek(kfd, 0, SEEK_END);
    static const char *const prog[] = { "init:", "R73_SEQ", "R73_RELOC", "R70_", "R61_", "apexd", "ueventd", "SystemServer", "SystemServiceManager", NULL };
    char rec[8192];
    unsigned stall_s = R73_STALL_S;
    int armed = 0, fails = 0, kicks = 0, dumps = 0;
    long long last_kick = 0;
    for (;;) {
        {   static long long next_pub;
            if (now_ms() >= next_pub && r73_uptime_s() >= 20) {
                char t[12]; int as = atomic_load(&s->live_acm_s), ps = atomic_load(&s->live_per_s);
                int sa = atomic_load(&s->st_acm), sp2 = atomic_load(&s->st_per);
                int ea = atomic_load(&s->err_acm), ep = atomic_load(&s->err_per);
                /* "A<sec hex2><state>P<sec hex2><state>"; on an error exit the hex field is errno */
                snprintf(t, sizeof t, "A%02x%cP%02x%c", (sa == 'E' ? ea : as) & 0xff, sa ? sa : '-',
                         (sp2 == 'E' ? ep : ps) & 0xff, sp2 ? sp2 : '-');
                r73_crumb8(0x78, t);
                next_pub = now_ms() + 2000;
            }
        }
        ssize_t r = read(kfd, rec, sizeof(rec) - 1);
        if (r < 0 && errno == EAGAIN) {
            if (armed && dumps < 2) {
                long long idle = now_ms() - last_kick;
                if (idle > (dumps == 0 ? 12000 : 24000)) r73_stall_dump(s, ++dumps, idle);
            }
            nap_ms(100); continue; }
        if (r < 0 && (errno == EPIPE || errno == EINTR)) continue;
        if (r <= 0) break;
        rec[r] = 0;
        char *semi = strchr(rec, ';'), *msg = semi ? semi + 1 : rec;
        char *nl = strchr(msg, '\n'); if (nl) *nl = 0;
        if (strstr(msg, "R73_WDOG") || strstr(msg, "HEARTBEAT")) continue;
        if (strstr(msg, "sys.boot_completed=1")) {
            int rc = r73_deadman_write(600);
            record_line(s, "R73_WDOG boot_completed deadman=600 rc=%d kicks=%d", rc, kicks);
            close(kfd);
            r73_deadman_renew_loop(s); /* does not return */
        }
        if (stall_s != R73_STALL_LATE_S && strstr(msg, "R73_RC composer start")) {
            stall_s = R73_STALL_LATE_S;
            record_line(s, "R73_WDOG late stall_s=%u rc=%d", stall_s, r73_deadman_write(stall_s));
        }
        int hit = 0;
        for (int i = 0; prog[i] && !hit; ++i) if (strstr(msg, prog[i])) hit = 1;
        if (!hit) continue;
        {   static struct r73_seen wseen[16384];
            if (r73_seen_bump(wseen, 16384, r73_line_key(msg)) > 1) continue; }
        if (!armed && !strstr(msg, "R73_SEQ")) continue;
        long long now = now_ms();
        if (r73_uptime_s() >= R73_STALL_CAP_S) { record_line(s, "R73_WDOG cap_reached kicks=%d", kicks); break; }
        if (armed && now - last_kick < 2000) continue;
        int rc = r73_deadman_write(stall_s);
        if (!armed) { armed = 1; record_line(s, "R73_WDOG armed rc=%d", rc); }
        if (rc) { if (fails++ < 3) record_line(s, "R73_WDOG kick_fail rc=%d kicks=%d", rc, kicks); }
        else ++kicks;
        last_kick = now; dumps = 0;
    }
    close(kfd);
    _exit(0);
}
/* R73z27: the ACM relay stalls ~0.1 s after init's "boot" action in every run
 * since r73z19 while the kernel keeps going for ~10 s. Keep a full kmsg copy on
 * /data (read back on stock: /data/local/tmp/r73-kmsg.txt). The file can only
 * be created once /data is mounted and its DE key is installed (ENOENT/ENOKEY
 * before that); the ring is replayed from its oldest record, then followed and
 * fdatasync'ed every 200 ms so a hard reset loses at most that much. */
#define R73_PERSIST_PATH "/proc/1/root/data/local/tmp/r73-kmsg.txt"
#define R73_PERSIST_CAP (48u << 20)
/* R73z52: sensorlock.ko loads a TrustZone app from its probe, so it cannot go in
 * the first-stage list (it blocked there). Stock loads it from /odm after the
 * partitions are up. Keep the module in memory (SwitchRoot frees the ramdisk) and
 * load it once zygote starts, i.e. after /data and the TEE services are done. */
/* R73z55: report whether the panel is really on (connector state, backlight, frame
 * rate). One line whenever the state changes, and at least once a minute. */
static void display_child(struct shared_state *s, int control, int kfd_in, int rcdir)
{
    if (control >= 0) close(control);
    if (kfd_in >= 0) close(kfd_in);
    if (rcdir >= 0) close(rcdir);
    static const struct { const char *key, *path; } f[] = {
        { "conn", "/sys/class/drm/card0-DSI-1/status" }, { "en", "/sys/class/drm/card0-DSI-1/enabled" },
        { "dpms", "/sys/class/drm/card0-DSI-1/dpms" }, { "bl", "/sys/class/backlight/panel0-backlight/brightness" },
        { "blpwr", "/sys/class/backlight/panel0-backlight/bl_power" }, { "fps", "/sys/class/drm/card0-sde-crtc-0/measured_fps" },
    };
    char prev[256] = ""; long long last = 0, end = now_ms() + 640000;
    nap_ms(15000);
    while (now_ms() < end) {
        char st[256] = "", full[400]; size_t o = 0, p = 0;
        for (unsigned i = 0; i < sizeof f / sizeof f[0]; ++i) {
            char b[128]; int n = r73_slurp(f[i].path, b, sizeof b);
            if (n > 0) b[strcspn(b, "\n")] = 0; else snprintf(b, sizeof b, "e%d", n < 0 ? -n : 0);
            p += (size_t)snprintf(full + p, sizeof full - p, " %s=%.40s", f[i].key, b);
            if (p >= sizeof full) p = sizeof full - 1;
            /* the frame rate changes all the time: only its zero/non-zero state counts */
            if (!strcmp(f[i].key, "fps")) { char *v = strstr(b, "fps: "); snprintf(b, sizeof b, "%d", v ? atof(v + 5) > 0.5 : -1); }
            o += (size_t)snprintf(st + o, sizeof st - o, " %.40s", b);
            if (o >= sizeof st) o = sizeof st - 1;
        }
        if (strcmp(st, prev) || now_ms() - last > 60000) {
            record_line(s, "R73_DISP%s", full);
            memcpy(prev, st, sizeof prev); last = now_ms();
        }
        nap_ms(2000);
    }
    _exit(0);
}
/* R73z55: interactive root shell on the extra ACM ports (ttyGS1.., USB interface 2, 4).
 * Host protocol: 0x1d <op> <args> '\n'. N rows;cols = new session, C cmd = run one
 * command without a terminal echo, W rows;cols = window size, Q = end session.
 * Everything else is passed to the session. Nothing runs before a request, so a
 * modem prober on the host cannot type into a shell. A finished session is
 * reported as 0x1d 'E' <status> '\n'. */
static int r73_sh_send(int fd, const char *b, size_t n)
{
    long long end = now_ms() + 10000;
    while (n) {
        ssize_t w = write(fd, b, n);
        if (w > 0) { b += w; n -= (size_t)w; end = now_ms() + 10000; continue; }
        if (w < 0 && errno != EAGAIN && errno != EINTR) return -errno;
        if (now_ms() > end) return -ETIMEDOUT;
        struct pollfd p = { .fd = fd, .events = POLLOUT }; (void)poll(&p, 1, 200);
    }
    return 0;
}
/* kernel:s0 cannot exec Android binaries; KernelSU's own domain can. The two
 * process rules are injected by sepol_child. */
static int r73_sh_enter_ksu(void)
{
    char cur[64] = ""; int fd = open("/proc/self/attr/current", O_RDWR | O_CLOEXEC);
    if (fd < 0) return -errno;
    ssize_t n = read(fd, cur, sizeof cur - 1); if (n > 0) cur[n] = 0;
    int rc = 0;
    if (strncmp(cur, "u:r:ksu:s0", 10)) {
        static const char want[] = "u:r:ksu:s0";
        if (pwrite(fd, want, sizeof want, 0) < 0) rc = -errno; /* attr files reject a non-zero offset */
    }
    close(fd);
    return rc;
}
static void r73_sh_exec(int slave, const char *cmd)
{
    static const char rcfile[] =
        ". /system/etc/mkshrc\n"
        "PS1='R73:${PWD:-?} # '\n"
        "r73keep() { echo ${1:-3600} > /sys/module/quest_handoff/parameters/deadman && echo \"auto restart in ${1:-3600}s\"; }\n"
        "r73reset() { sync; echo 1 > /sys/module/quest_handoff/parameters/deadman; }\n";
    static char env[16384]; char *envp[96]; int ne = 0;
    (void)setsid();
    (void)ioctl(slave, TIOCSCTTY, 0);
    (void)dup2(slave, 0); (void)dup2(slave, 1); (void)dup2(slave, 2);
    int m = (int)syscall(__NR_memfd_create, "r73rc", 0);
    if (m >= 0) { (void)!write(m, rcfile, sizeof rcfile - 1); if (m != 9) { (void)dup2(m, 9); close(m); } }
    for (int i = 3; i < 1024; ++i) if (i != 9) close(i);
    /* borrow zygote's environment (BOOTCLASSPATH etc.) so that am/pm/cmd work */
    DIR *d = opendir("/proc"); struct dirent *e; char path[64], cl[64]; ssize_t en = 0;
    while (d && !en && (e = readdir(d)) != NULL) {
        if (e->d_name[0] < '1' || e->d_name[0] > '9') continue;
        snprintf(path, sizeof path, "/proc/%.20s/cmdline", e->d_name);
        int n = r73_slurp(path, cl, sizeof cl);
        if (n <= 0 || strncmp(cl, "zygote64", 8)) continue;
        snprintf(path, sizeof path, "/proc/%.20s/environ", e->d_name);
        int fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd >= 0) { ssize_t r; while (en < (ssize_t)sizeof env - 1 && (r = read(fd, env + en, sizeof env - 1 - (size_t)en)) > 0) en += r; close(fd); }
    }
    if (d) closedir(d);
    env[en > 0 ? en : 0] = 0;
    for (char *p = env; p < env + en && ne < 80; p += strlen(p) + 1)
        if (strchr(p, '=') && strncmp(p, "PATH=", 5) && strncmp(p, "ANDROID_SOCKET_", 15) && strncmp(p, "HOME=", 5) && strncmp(p, "TERM=", 5)) envp[ne++] = p;
    envp[ne++] = "PATH=/product/bin:/apex/com.android.runtime/bin:/apex/com.android.art/bin:/system_ext/bin:/system/bin:/system/xbin:/odm/bin:/vendor/bin:/vendor/xbin";
    envp[ne++] = "HOME=/data/local/tmp"; envp[ne++] = "TERM=xterm-256color"; envp[ne++] = "TMPDIR=/data/local/tmp";
    if (en <= 0) { envp[ne++] = "ANDROID_ROOT=/system"; envp[ne++] = "ANDROID_DATA=/data"; }
    if (m >= 0) envp[ne++] = "ENV=/proc/self/fd/9";
    envp[ne] = NULL;
    for (int i = 1; i < 32; ++i) (void)signal(i, SIG_DFL);
    sigset_t none; sigemptyset(&none); (void)sigprocmask(SIG_SETMASK, &none, NULL);
    (void)!chdir("/");
    char *const ai[] = { "sh", "-i", NULL }, *const ac[] = { "sh", "-c", (char *)cmd, NULL };
    execve("/system/bin/sh", cmd ? ac : ai, envp);
    dprintf(2, "exec /system/bin/sh: errno=%d\r\n", errno);
    _exit(127);
}
static int r73_sh_android_up(void)
{
    static int up;
    if (up || r73_uptime_s() > 60) return 1; /* late: let the user look even without zygote */
    DIR *d = opendir("/proc"); struct dirent *e; char path[64], cl[64];
    while (d && !up && (e = readdir(d)) != NULL) {
        if (e->d_name[0] < '1' || e->d_name[0] > '9') continue;
        snprintf(path, sizeof path, "/proc/%.20s/cmdline", e->d_name);
        if (r73_slurp(path, cl, sizeof cl) > 0 && !strncmp(cl, "zygote64", 8)) up = 1;
    }
    if (d) closedir(d);
    return up;
}
/* returns the pty master, or -errno; *pid is the shell */
static int r73_sh_start(const char *cmd, int rows, int cols, pid_t *pid, const char **step)
{
    int rc;
    /* before zygote runs, init may still switch root or mount namespace under us */
    *step = "android not up yet"; if (!r73_sh_android_up()) return -EAGAIN;
    *step = "setcon"; if ((rc = r73_sh_enter_ksu())) return rc;
    *step = "mntns";
    int ns = open("/proc/1/ns/mnt", O_RDONLY | O_CLOEXEC); if (ns < 0) return -errno;
    rc = setns(ns, CLONE_NEWNS) ? -errno : 0; close(ns); if (rc) return rc;
    *step = "ptmx";
    int m = open("/dev/ptmx", O_RDWR | O_NOCTTY | O_CLOEXEC | O_NONBLOCK); if (m < 0) return -errno;
    int zero = 0, sl = -1;
    if (ioctl(m, TIOCSPTLCK, &zero) || (sl = ioctl(m, TIOCGPTPEER, O_RDWR | O_NOCTTY | O_CLOEXEC)) < 0) { rc = -errno; close(m); return rc; }
    struct winsize w = { .ws_row = (unsigned short)(rows > 0 ? rows : 24), .ws_col = (unsigned short)(cols > 0 ? cols : 80) };
    (void)ioctl(m, TIOCSWINSZ, &w);
    if (cmd) { struct termios t; if (!tcgetattr(sl, &t)) { cfmakeraw(&t); t.c_lflag |= ISIG; (void)tcsetattr(sl, TCSANOW, &t); } }
    *step = "fork";
    *pid = fork();
    if (*pid < 0) { rc = -errno; close(m); close(sl); return rc; }
    if (!*pid) r73_sh_exec(sl, cmd);
    close(sl);
    return m;
}
static void shell_child(struct shared_state *s, int control, int kfd_in, int rcdir, int port)
{
    char name[16]; snprintf(name, sizeof name, "ttyGS%d", port);
    if (control >= 0) close(control);
    if (kfd_in >= 0) close(kfd_in);
    if (rcdir >= 0) close(rcdir);
    (void)signal(SIGPIPE, SIG_IGN); (void)signal(SIGHUP, SIG_IGN);
    /* the private /dev stays reachable through this fd after setns() */
    int dev = open("/dev", O_RDONLY | O_DIRECTORY | O_CLOEXEC), tty = -1, master = -1, inesc = 0, sessions = 0, worker = 0;
    pid_t pid = -1; static char in[4096], out[4096], esc[4096]; size_t el = 0;
    for (;;) {
        if (tty < 0) {
            tty = openat(dev, name, O_RDWR | O_NONBLOCK | O_NOCTTY | O_CLOEXEC);
            if (tty < 0) { nap_ms(1000); continue; }
            struct termios t;
            if (!tcgetattr(tty, &t)) { cfmakeraw(&t); t.c_cflag |= CLOCAL; (void)tcsetattr(tty, TCSANOW, &t); }
            record_line(s, "R73_SHELL %s ready", name);
        }
        struct pollfd p[2] = { { .fd = tty, .events = POLLIN }, { .fd = master, .events = POLLIN } };
        (void)poll(p, master >= 0 ? 2 : 1, 1000);
        int lost = 0, stop = 0;
        ssize_t n = read(tty, in, sizeof in);
        if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) lost = 1;
        size_t run = 0;
        for (ssize_t i = 0; i < n; ++i) {
            char c = in[i];
            if (!inesc) {
                if (c == 0x1d) { inesc = 1; el = 0; continue; }
                if (master >= 0) in[run++] = c; /* compacts in place, run <= i */
                continue;
            }
            if (c != '\n') { if (el < sizeof esc - 1) esc[el++] = c; continue; }
            inesc = 0; esc[el] = 0;
            int rows = 0, cols = 0;
            if (esc[0] == 'W' || esc[0] == 'N') (void)sscanf(esc + 1, "%d;%d", &rows, &cols);
            if (esc[0] == 'W' && master >= 0) {
                struct winsize w = { .ws_row = (unsigned short)rows, .ws_col = (unsigned short)cols };
                if (rows > 0 && cols > 0) (void)ioctl(master, TIOCSWINSZ, &w);
            } else if (esc[0] == 'Q') stop = 1;
            else if (esc[0] == 'N' || esc[0] == 'C') {
                if (master >= 0) { close(master); master = -1; (void)kill(-pid, SIGKILL); (void)waitpid(pid, NULL, 0); pid = -1; }
                run = 0;
                if (!worker) { /* domain and namespace changes stay in a per-session process */
                    pid_t w = fork();
                    if (w < 0) continue;
                    ++sessions;
                    if (w) { while (waitpid(w, NULL, 0) < 0 && errno == EINTR) {} el = 0; break; }
                    worker = 1;
                }
                const char *step = "";
                int m = r73_sh_start(esc[0] == 'C' ? esc + 1 : NULL, rows, cols, &pid, &step);
                if (sessions < 20) record_line(s, "R73_SHELL %s %s rc=%d step=%s", name, esc[0] == 'C' ? "cmd" : "session", m < 0 ? m : 0, step);
                if (m < 0) { char t[96]; int k = snprintf(t, sizeof t, "R73 shell not available: %s errno=%d\r\n\x1d" "E126\n", step, -m); (void)r73_sh_send(tty, t, (size_t)k); }
                else master = m;
            }
        }
        if (run && master >= 0) (void)r73_sh_send(master, in, run);
        if (master >= 0 && !lost && !stop) {
            ssize_t r = read(master, out, sizeof out);
            if (r > 0) { if (r73_sh_send(tty, out, (size_t)r)) lost = 1; }
            else if (r == 0 || (errno != EAGAIN && errno != EINTR)) stop = 2; /* shell gone: EIO */
            else { siginfo_t si = { 0 }; /* exited while a background job still holds the pty */
                if (!waitid(P_PID, (id_t)pid, &si, WEXITED | WNOHANG | WNOWAIT) && si.si_pid == pid) stop = 2; }
        }
        if (master >= 0 && (lost || stop)) {
            int st = 0; close(master); master = -1;
            if (stop != 2) (void)kill(-pid, SIGKILL);
            (void)waitpid(pid, &st, 0); pid = -1;
            if (!lost) { char t[32]; int k = snprintf(t, sizeof t, "\x1d" "E%d\n", WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st)); (void)r73_sh_send(tty, t, (size_t)k); }
        }
        if (worker && master < 0) _exit(0);
        if (lost) { close(tty); tty = -1; inesc = 0; nap_ms(1000); }
    }
}
static int r73_vidc_fd = -1; /* R73z65: msm_video.ko, same late loading (its probe needs ueventd for firmware) */
static int r73_slock_fd = -1; /* opened by collector() before its private chroot */
static int r73_btf_fd = -1;   /* R73z71: r73_btf.ko, /sys/kernel/btf/vmlinux for orchestrator */
static int r73_ccfg_fd = -1;  /* R73z70: r73_compat_config.ko, must be in before system_server's VINTF check */
static void sensorlock_child(struct shared_state *s, int control, int kfd_in, int rcdir)
{
    if (control >= 0) close(control);
    if (kfd_in >= 0) close(kfd_in);
    if (rcdir >= 0) close(rcdir);
    static char ko[256 * 1024], rec[8192], vko[2 * 1024 * 1024];
    size_t vlen = 0; int vfd = r73_vidc_fd;
    if (vfd >= 0) { ssize_t n; while (vlen < sizeof vko && (n = read(vfd, vko + vlen, sizeof vko - vlen)) > 0) vlen += (size_t)n; close(vfd); }
    static char cko[256 * 1024]; size_t clen = 0; int cfd = r73_ccfg_fd;
    if (cfd >= 0) { ssize_t n; while (clen < sizeof cko && (n = read(cfd, cko + clen, sizeof cko - clen)) > 0) clen += (size_t)n; close(cfd); }
    static char bko[256 * 1024]; size_t blen = 0; int bfd = r73_btf_fd;
    if (bfd >= 0) { ssize_t n; while (blen < sizeof bko && (n = read(bfd, bko + blen, sizeof bko - blen)) > 0) blen += (size_t)n; close(bfd); }
    size_t len = 0; int fd = r73_slock_fd;
    if (fd >= 0) { ssize_t n; while (len < sizeof ko && (n = read(fd, ko + len, sizeof ko - len)) > 0) len += (size_t)n; close(fd); }
    int kfd = open("/dev/kmsg", O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    record_line(s, "R73_SLOCK ko_bytes=%zu kmsg=%d", len, kfd);
    if (!len || len == sizeof ko || kfd < 0) _exit(0);
    long long end = now_ms() + 180000; int go = 0;
    while (!go && now_ms() < end) {
        ssize_t n = read(kfd, rec, sizeof rec - 1);
        if (n < 0) { if (errno != EAGAIN && errno != EPIPE && errno != EINTR) break; if (errno == EAGAIN) nap_ms(50); continue; }
        rec[n] = 0;
        if (strstr(rec, "starting service 'zygote'")) go = 1;
    }
    if (!go) { record_line(s, "R73_SLOCK no trigger"); _exit(0); }
    long long t0 = now_ms();
    if (clen && clen < sizeof cko) {
        int crc = syscall(__NR_init_module, cko, (unsigned long)clen, "") ? -errno : 0;
        record_line(s, "R73_CCFG load rc=%d bytes=%zu", crc, clen);
    }
    if (blen && blen < sizeof bko) {
        int brc = syscall(__NR_init_module, bko, (unsigned long)blen, "") ? -errno : 0;
        record_line(s, "R73_BTFKO load rc=%d bytes=%zu", brc, blen);
    }
    t0 = now_ms();
    record_line(s, "R73_SLOCK load begin");
    int rc = syscall(__NR_init_module, ko, (unsigned long)len, "") ? -errno : 0;
    record_line(s, "R73_SLOCK load rc=%d ms=%lld", rc, now_ms() - t0);
    if (vlen && vlen < sizeof vko) {
        t0 = now_ms();
        record_line(s, "R73_VIDC load begin bytes=%zu", vlen);
        rc = syscall(__NR_init_module, vko, (unsigned long)vlen, "") ? -errno : 0;
        record_line(s, "R73_VIDC load rc=%d ms=%lld", rc, now_ms() - t0);
    }
    _exit(0);
}
/* R73z69: wlan.ko needs /vendor firmware and cnss-daemon, so it is loaded once Android
 * has finished booting. The image is read early, before SELinux restricts rootfs. */
static int r73_wlan_fd = -1;
static char r73_nosusp_ko[256 * 1024]; static ssize_t r73_nosusp_len; static int r73_nosusp_fd = -1;
#define R73_WLAN_CAP (24u * 1024 * 1024)
/* R73z73: during the handoff every rail, boot clock and bus vote the stock kernel left is
 * kept. Once Android is up each driver votes for itself, so give the display, camera and
 * video ones back; otherwise the headset draws about 0.5 W more than needed while asleep.
 * GCC (UFS, USB) stays held. Needs the parameters added by kbuild/patch_handoff_release.py. */
static void r73_release_votes(struct shared_state *s)
{
    static const char *const step[][2] = {
        { "rpmh_regulator/parameters/handoff_lower", "mmcx.lvl,mxc.lvl" },
        { "clk_qcom/parameters/handoff_release", "aaf0000,ade0000,af00000,15700000" },
        { "proxy_consumer/parameters/handoff_release", "af09000,15709000" },
        { "proxy_consumer/parameters/handoff_release", "rpmh-regulator-mmcxlvl,rpmh-regulator-mxclvl" },
        { "icc_bcm_voter/parameters/handoff_hold", "N" },
        { "qcom_rpmh/parameters/handoff_skip_votes", "N" },
        { "icc_bcm_voter/parameters/handoff_novote", "N" },
    };
    for (unsigned i = 0; i < sizeof step / sizeof step[0]; ++i) {
        char path[160]; snprintf(path, sizeof path, "/sys/module/%s", step[i][0]);
        record_line(s, "R73_RELEASE %u begin %s", i, step[i][0]);
        int fd = open(path, O_WRONLY | O_CLOEXEC), rc = 0;
        if (fd < 0) rc = -errno;
        else { if (write(fd, step[i][1], strlen(step[i][1])) < 0) rc = -errno; close(fd); }
        record_line(s, "R73_RELEASE %u rc=%d", i, rc);
        if (rc == -ENOENT && i < 2) break;   /* older modules: leave everything held */
        nap_ms(500);
    }
}
static void wlan_child(struct shared_state *s, int control, int kfd_in, int rcdir)
{
    if (control >= 0) close(control);
    if (kfd_in >= 0) close(kfd_in);
    if (rcdir >= 0) close(rcdir);
    static char rec[8192];
    size_t len = 0; ssize_t n = 0;
    if (r73_wlan_fd < 0) _exit(0);
    char *ko = mmap(NULL, R73_WLAN_CAP, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (ko == MAP_FAILED) { record_line(s, "R73_WLAN mmap rc=%d", -errno); _exit(0); }
    while (len < R73_WLAN_CAP && (n = read(r73_wlan_fd, ko + len, R73_WLAN_CAP - len)) > 0) len += (size_t)n;
    close(r73_wlan_fd);
    {   int nfd = r73_nosusp_fd;
        if (nfd >= 0) { ssize_t k; while (r73_nosusp_len < (ssize_t)sizeof r73_nosusp_ko &&
            (k = read(nfd, r73_nosusp_ko + r73_nosusp_len, sizeof r73_nosusp_ko - (size_t)r73_nosusp_len)) > 0) r73_nosusp_len += k; close(nfd); } }
    int kfd = open("/dev/kmsg", O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    record_line(s, "R73_WLAN ko_bytes=%zu kmsg=%d", len, kfd);
    if (n < 0 || !len || len == R73_WLAN_CAP || kfd < 0) _exit(0);
    long long end = now_ms() + 300000; int go = 0;
    while (!go && now_ms() < end) {
        n = read(kfd, rec, sizeof rec - 1);
        if (n < 0) { if (errno != EAGAIN && errno != EPIPE && errno != EINTR) break; if (errno == EAGAIN) nap_ms(100); continue; }
        rec[n] = 0;
        if (strstr(rec, "R70_ANDROID_BOOT_COMPLETED")) go = 1;
    }
    close(kfd);
    if (!go) { record_line(s, "R73_WLAN no trigger"); _exit(0); }
    nap_ms(3000);
    /* R73z76: system suspend has never been tested on this kernel; the module holds a wakeup
     * source so that Android does not enter it once the cable is out. */
    if (r73_nosusp_len <= 0) record_line(s, "R73_NOSUSPEND module missing fd=%d", r73_nosusp_fd);
    else {
        int nrc = syscall(__NR_init_module, r73_nosusp_ko, (unsigned long)r73_nosusp_len, "") ? -errno : 0;
        record_line(s, "R73_NOSUSPEND load rc=%d", nrc);
    }
    long long t0 = now_ms();
    record_line(s, "R73_WLAN load begin");
    int rc = syscall(__NR_init_module, ko, (unsigned long)len, "country_code=0") ? -errno : 0;
    record_line(s, "R73_WLAN load rc=%d ms=%lld", rc, now_ms() - t0);
    nap_ms(25000);
    r73_release_votes(s);
    _exit(0);
}
static void persist_child(struct shared_state *s, int control, int kfd_in, int rcdir)
{
    if (control >= 0) close(control);
    if (kfd_in >= 0) close(kfd_in);
    if (rcdir >= 0) close(rcdir);
    int kw = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
    /* R73z33: open the reader now. Once Android's policy is loaded, kernel:s0 may no
     * longer open /dev/kmsg (tmpfs chr_file) and the child used to exit silently. */
    int kfd = open("/dev/kmsg", O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    int kfd_err = kfd < 0 ? errno : 0;
    long long t0 = now_ms(), end = t0 + LIFESPAN_MS;
    int fd = -1, last_err = 0, tries = 0;
    while (now_ms() < end) {
        fd = open(R73_PERSIST_PATH, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0644);
        if (fd >= 0) break;
        last_err = errno; ++tries;
        nap_ms(200);
    }
    if (kw >= 0) { char m[128]; int n = snprintf(m, sizeof m, "<4>R73_PERSIST open rc=%d tries=%d waited_ms=%lld kmsg_rc=%d\n",
                                                  fd >= 0 ? 0 : -last_err, tries, now_ms() - t0, -kfd_err);
                   (void)!write(kw, m, (size_t)n); }
    if (fd < 0) _exit(0);
    if (kfd < 0) _exit(0);
    static char rec[8192], out[8400];
    unsigned long long total = 0; int dirty = 0; long long last_sync = now_ms();
    r73_live_s = s;
    while (now_ms() < end && total < R73_PERSIST_CAP) {
        R73_LIVE(per, 'R');
        ssize_t r = read(kfd, rec, sizeof rec - 1);
        if (r < 0 && errno == EAGAIN) {
            if (dirty) { R73_LIVE(per, 'S'); (void)fdatasync(fd); dirty = 0; last_sync = now_ms(); R73_LIVE(per, 'R'); }
            struct pollfd pf = { kfd, POLLIN, 0 }; (void)poll(&pf, 1, 200); continue;
        }
        if (r < 0 && (errno == EPIPE || errno == EINTR)) continue;  /* EPIPE: overwritten records */
        if (r <= 0) { R73_LIVE_END(per, 'E', r < 0 ? errno : 0); break; }
        rec[r] = 0;
        unsigned pri = 0; unsigned long long seq = 0, us = 0;
        char *semi = strchr(rec, ';');
        if (!semi || sscanf(rec, "%u,%llu,%llu", &pri, &seq, &us) != 3) continue;
        char *msg = semi + 1, *nl = strchr(msg, '\n'); if (nl) *nl = 0;
        int n = snprintf(out, sizeof out, "<%u>[%5llu.%06llu] %s\n", pri & 7, us / 1000000ULL, us % 1000000ULL, msg);
        if (n <= 0) continue;
        if (n > (int)sizeof out - 1) n = (int)sizeof out - 1;
        R73_LIVE(per, 'W');
        ssize_t wr = write(fd, out, (size_t)n);
        if (wr != n) {
            atomic_store(&s->err_per, wr < 0 ? errno : 0);
            if (wr < 0 && errno == EACCES) atomic_store(&s->need_sepol, 1);
            /* R73x21: keep the record and retry until the file takes it again */
            int we = wr < 0 ? errno : 0, wtries = 0; long long w0 = now_ms();
            if (kw >= 0) { char m[96]; int mn = snprintf(m, sizeof m, "<4>R73_PERSIST write rc=%zd errno=%d total=%llu\n", wr, we, total);
                           (void)!write(kw, m, (size_t)mn); }
            size_t done = wr > 0 ? (size_t)wr : 0;
            while (done < (size_t)n && now_ms() < end) {
                nap_ms(100); ++wtries;
                ssize_t w2 = write(fd, out + done, (size_t)n - done);
                if (w2 > 0) done += (size_t)w2;
            }
            if (kw >= 0) { char m[120]; int mn = snprintf(m, sizeof m, "<4>R73_PERSIST write recovered tries=%d stalled_ms=%lld first_errno=%d\n", wtries, now_ms() - w0, we);
                           (void)!write(kw, m, (size_t)mn); }
            if (done < (size_t)n) break;
        }
        total += (unsigned)n; dirty = 1;
        if (now_ms() - last_sync >= 200) {
            R73_LIVE(per, 'S');
            int sr = fdatasync(fd); int se = sr ? errno : 0; dirty = 0; last_sync = now_ms();
            static long long last_note; static int notes;
            if (kw >= 0 && (notes < 2 || sr || now_ms() - last_note > 5000)) {
                char m[96]; int mn = snprintf(m, sizeof m, "<4>R73_PERSIST total=%llu sync_rc=%d errno=%d\n", total, sr, se);
                (void)!write(kw, m, (size_t)mn); ++notes; last_note = now_ms(); }
        }
    }
    (void)fdatasync(fd); close(fd);
    if (atomic_load(&s->st_per) != 'E') R73_LIVE(per, total >= R73_PERSIST_CAP ? 'C' : 'X');
    (void)s; _exit(0);
}
static void acm_child(struct shared_state *s, pid_t parent, int control, int kfd, int rcdir)
{
    if (control >= 0) close(control);
    if (kfd >= 0) close(kfd);
    if (rcdir >= 0) close(rcdir);
    (void)parent;
    record_line(s, "R73_ACM_START pid=%ld", (long)getpid());
    r73_crumb8(0x60, "C0 start");
    int rc = acm_gadget_ready(s);
    record_line(s, "R73_ACM_GADGET rc=%d", rc);
    if (rc) _exit(0);
    int fd = acm_open_tty();
    { char t[16]; snprintf(t, sizeof t, "C5 %d", fd < 0 ? fd : 0); r73_crumb8(0x60, t); }
    record_line(s, "R73_ACM_OPEN rc=%d", fd < 0 ? fd : 0);
    if (fd < 0) _exit(0);
    acm_stream(s, fd);
    close(fd);
    _exit(0);
}
/* Destructive parser; exact mountpoint and filesystem, no substring matches.
 * Refuse duplicate/stacked candidates because choosing one is ambiguous. */
static int parse_mountinfo(char *text, const char *target, const char *fstype,
                           struct mount_record *out)
{
    char *line_save = NULL;
    int found = 0;
    for (char *line = strtok_r(text, "\n", &line_save); line;
         line = strtok_r(NULL, "\n", &line_save)) {
        char *sep = strstr(line, " - "), *save = NULL, *fields[6];
        char *fs, *source, *superopts;
        struct mount_record candidate = {0};
        char extra;
        if (!sep) continue;
        *sep = 0;
        char *after = sep + 3;
        for (size_t i = 0; i < 6; ++i)
            fields[i] = strtok_r(i ? NULL : line, " ", &save);
        if (!fields[5] || strcmp(fields[4], target)) continue;
        save = NULL;
        fs = strtok_r(after, " ", &save);
        source = strtok_r(NULL, " ", &save);
        superopts = strtok_r(NULL, " ", &save);
        if (!fs || !source || !superopts) return -EINVAL;
        if (fstype && strcmp(fs, fstype)) return -ENODEV;
        if (sscanf(fields[0], "%u%c", &candidate.id, &extra) != 1 || !candidate.id ||
            parse_device(fields[2], &candidate.major, &candidate.minor)) return -EINVAL;
        if (strlen(fields[3]) >= sizeof(candidate.root)) return -ENAMETOOLONG;
        strcpy(candidate.root, fields[3]);
        candidate.rw = has_option(fields[5], "rw") && has_option(superopts, "rw");
        if (found++) return -EEXIST;
        *out = candidate;
    }
    return found ? 0 : -ENOENT;
}
static int read_mount(const char *path, const char *target, const char *fstype,
                      struct mount_record *out)
{
    char *text = malloc(MOUNTINFO_CAP);
    int rc;
    if (!text) return -ENOMEM;
    rc = read_text(path, text, MOUNTINFO_CAP);
    if (rc >= 0) rc = parse_mountinfo(text, target, fstype, out);
    free(text);
    return rc;
}
static int parse_metadata_uevent(char *text, dev_t *device)
{
    char *save = NULL;
    unsigned maj = 0, min = 0;
    int have_major = 0, have_minor = 0, metadata = 0;
    for (char *line = strtok_r(text, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        char extra;
        if (!strcmp(line, "PARTNAME=metadata")) metadata = 1;
        else if (!strncmp(line, "MAJOR=", 6)) {
            if (sscanf(line + 6, "%u%c", &maj, &extra) != 1) return -EINVAL;
            have_major++;
        } else if (!strncmp(line, "MINOR=", 6)) {
            if (sscanf(line + 6, "%u%c", &min, &extra) != 1) return -EINVAL;
            have_minor++;
        }
    }
    if (!metadata) return -ENOENT;
    if (have_major != 1 || have_minor != 1 || !maj) return -EINVAL;
    *device = makedev(maj, min);
    if (major(*device) != maj || minor(*device) != min) return -ERANGE;
    return 0;
}
static int metadata_device(const char *sysblock, dev_t *device)
{
    DIR *dir = opendir(sysblock);
    struct dirent *entry;
    unsigned count = 0, found = 0;
    int rc = -ENOENT;
    if (!dir) return -errno;
    while ((entry = readdir(dir))) {
        char path[PATH_MAX], text[4096];
        dev_t candidate;
        int n;
        if (entry->d_name[0] == '.') continue;
        if (++count > 1024) { rc = -EOVERFLOW; break; }
        n = snprintf(path, sizeof(path), "%s/%s/uevent", sysblock, entry->d_name);
        if (n < 0 || (size_t)n >= sizeof(path)) { rc = -ENAMETOOLONG; break; }
        n = read_text(path, text, sizeof(text));
        if (n < 0) {
            if (n == -EACCES || n == -EPERM) { rc = n; break; }
            continue;
        }
        n = parse_metadata_uevent(text, &candidate);
        if (n == -ENOENT) continue;
        if (n) { rc = n; break; }
        if (found++) { rc = -EEXIST; break; }
        *device = candidate;
        rc = 0;
    }
    closedir(dir);
    return rc;
}
static int validate_identity(const struct mount_record *m, dev_t expected,
                             dev_t actual, long magic, unsigned fd_mount_id)
{
    if (!m->rw || strcmp(m->root, "/")) return -EROFS;
    if (makedev(m->major, m->minor) != expected || actual != expected) return -EXDEV;
    if (magic != EXT4_SUPER_MAGIC) return -ENODEV;
    if (fd_mount_id != m->id) return -ESTALE;
    return 0;
}
static int fd_mount_id(int fd, unsigned *id)
{
    char path[64], text[4096], *line, *save = NULL;
    snprintf(path, sizeof(path), "/proc/self/fdinfo/%d", fd);
    int rc = read_text(path, text, sizeof(text));
    if (rc < 0) return rc;
    for (line = strtok_r(text, "\n", &save); line; line = strtok_r(NULL, "\n", &save))
        if (!strncmp(line, "mnt_id:", 7) && sscanf(line + 7, "%u", id) == 1) return 0;
    return -ENODATA;
}
static int same_mount(const struct mount_record *a, const struct mount_record *b)
{
    return a->id == b->id && a->major == b->major && a->minor == b->minor &&
           a->rw == b->rw && !strcmp(a->root, b->root);
}
struct metadata_paths { const char *mountinfo, *directory, *sysblock; };
static const struct metadata_paths android_paths = {
    "/proc/1/mountinfo", "/proc/1/root/metadata", "/sys/class/block"
};
/* Stable Q3K3 byte14 codes; never renumber. 0 means no failure. */
enum diagnostic_step {
    DIAG_NONE = 0, DIAG_MOUNT_FIRST = 1, DIAG_METADATA_DEVICE = 2,
    DIAG_DEVICE_MISMATCH = 3, DIAG_DIRECTORY_OPEN = 4, DIAG_FSTAT = 5,
    DIAG_FSTATFS = 6, DIAG_FD_MOUNT_ID = 7, DIAG_VALIDATE_IDENTITY = 8,
    DIAG_MOUNT_SECOND = 9, DIAG_SAME_MOUNT = 10,
    DIAG_FILE_OPEN = 16, DIAG_WRITE = 17, DIAG_FSYNC = 18,
    DIAG_DIRSYNC = 19, DIAG_STATVFS = 20, DIAG_SPACE = 21,
    DIAG_RING = 22, DIAG_FILE_CLOSE = 23, DIAG_DIRECTORY_CLOSE = 24,
    DIAG_METADATA_TIMEOUT = 25, DIAG_FINISH_DEADLINE = 26
};
struct metadata_io {
    int (*mount_fn)(const char *, const char *, const char *, struct mount_record *);
    int (*device_fn)(const char *, dev_t *);
    int (*open_fn)(const char *, int, ...);
    int (*fstat_fn)(int, struct stat *);
    int (*fstatfs_fn)(int, struct statfs *);
    int (*mount_id_fn)(int, unsigned *);
    int (*close_fn)(int);
};
static const struct metadata_io metadata_syscalls = {
    read_mount, metadata_device, open, fstat, fstatfs, fd_mount_id, close
};
static int open_android_metadata_io(const struct metadata_paths *paths, unsigned *step,
                                    const struct metadata_io *io)
{
    struct mount_record before, after;
    struct stat st;
    struct statfs fs;
    dev_t expected = 0;
    unsigned id = 0;
    int fd, rc, saved_errno;
    *step = DIAG_MOUNT_FIRST;
    rc = io->mount_fn(paths->mountinfo, "/metadata", "ext4", &before);
    if (rc) return rc;
    *step = DIAG_METADATA_DEVICE;
    rc = io->device_fn(paths->sysblock, &expected);
    if (rc) return rc;
    *step = DIAG_DEVICE_MISMATCH;
    if (makedev(before.major, before.minor) != expected) return -EXDEV;
    *step = DIAG_DIRECTORY_OPEN;
    fd = io->open_fn(paths->directory, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return -errno;
    *step = DIAG_FSTAT;
    if (io->fstat_fn(fd, &st)) { rc = -errno; goto fail; }
    *step = DIAG_FSTATFS;
    if (io->fstatfs_fn(fd, &fs)) { rc = -errno; goto fail; }
    *step = DIAG_FD_MOUNT_ID;
    rc = io->mount_id_fn(fd, &id);
    if (rc) goto fail;
    *step = DIAG_VALIDATE_IDENTITY;
    rc = validate_identity(&before, expected, st.st_dev, fs.f_type, id);
    if (rc) goto fail;
    *step = DIAG_MOUNT_SECOND;
    rc = io->mount_fn(paths->mountinfo, "/metadata", "ext4", &after);
    if (rc) goto fail;
    *step = DIAG_SAME_MOUNT;
    if (!same_mount(&before, &after)) { rc = -ESTALE; goto fail; }
    *step = DIAG_NONE;
    return fd;
fail:
    saved_errno = errno;
    io->close_fn(fd);
    errno = saved_errno;
    return rc;
}
static int open_android_metadata_report(const struct metadata_paths *paths, unsigned *step)
{
    return open_android_metadata_io(paths, step, &metadata_syscalls);
}
static int __attribute__((unused)) open_android_metadata(const struct metadata_paths *paths)
{
    unsigned step;
    return open_android_metadata_report(paths, &step);
}
/* These sources are read once, without retries or permission changes. */
enum { ACCESS_ENFORCING = 1, ACCESS_CONTEXT_READ = 2, ACCESS_KERNEL = 4,
       ACCESS_ROOT = 8, ACCESS_COMPLETE = 16, ACCESS_ENFORCING_KNOWN = 32 };
struct access_io {
    int (*open_fn)(const char *, int, ...);
    ssize_t (*read_fn)(int, void *, size_t);
    int (*close_fn)(int);
    uid_t (*geteuid_fn)(void);
};
static const struct access_io access_syscalls = { open, read, close, geteuid };
static unsigned writer_access_snapshot(const struct access_io *io)
{
    char text[128];
    unsigned flags = io->geteuid_fn() == 0 ? ACCESS_ROOT : 0;
    int fd = io->open_fn("/proc/1/root/sys/fs/selinux/enforce", O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd >= 0) {
        ssize_t n = io->read_fn(fd, text, sizeof(text));
        if ((n == 1 || (n == 2 && text[1] == '\n')) && (text[0] == '0' || text[0] == '1')) {
            flags |= ACCESS_ENFORCING_KNOWN;
            if (text[0] == '1') flags |= ACCESS_ENFORCING;
        }
        io->close_fn(fd);
    }
    fd = io->open_fn("/proc/self/attr/current", O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd >= 0) {
        ssize_t n = io->read_fn(fd, text, sizeof(text));
        if (n > 0 && n < (ssize_t)sizeof(text)) {
            flags |= ACCESS_CONTEXT_READ;
            if ((n == 14 && !memcmp(text, "u:r:kernel:s0", 13) && (text[13] == '\n' || text[13] == 0)) ||
                (n == 13 && !memcmp(text, "u:r:kernel:s0", 13))) flags |= ACCESS_KERNEL;
        }
        io->close_fn(fd);
    }
    return flags | ACCESS_COMPLETE;
}
static void writer_failure_io(struct shared_state *s, int rc, unsigned step,
                              const struct access_io *io)
{
    unsigned expected = DIAG_NONE;
    int saved_errno = errno;
    if (rc && atomic_compare_exchange_strong(&s->writer_step, &expected, step)) {
        /* Publish first error before possibly blocking diagnostic reads. The final
         * release store publishes snapshot_complete and every access flag together. */
        atomic_store(&s->writer_rc, rc);
        atomic_store_explicit(&s->writer_access, writer_access_snapshot(io), memory_order_release);
    }
    errno = saved_errno;
}
static void writer_failure(struct shared_state *s, int rc, unsigned step)
{
    writer_failure_io(s, rc, step, &access_syscalls);
}
static int enough_space(const struct statvfs *v)
{
    uint64_t unit = v->f_frsize ? v->f_frsize : v->f_bsize;
    uint64_t need = (uint64_t)LOG_CAP + FREE_RESERVE;
    if (!unit) return 0;
    return v->f_bavail >= (need + unit - 1) / unit;
}

struct output_io {
    ssize_t (*write_fn)(int, const void *, size_t);
    int (*fsync_fn)(int);
    long long (*clock_fn)(void);
};
static const struct output_io output_syscalls = { write, fsync, now_ms };
struct output { int fd; size_t bytes; long long deadline; };
static int output_append(struct output *o, const void *data, size_t len, size_t limit,
                         const struct output_io *io)
{
    const char *p = data;
    unsigned calls = 0;
    if (o->bytes > limit || len > limit - o->bytes) return -EFBIG;
    while (len) {
        ssize_t n;
        if (io->clock_fn() >= o->deadline) return -ETIMEDOUT;
        if (++calls > 64) return -EINTR;
        n = io->write_fn(o->fd, p, len);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return n < 0 ? -errno : -EIO;
        if ((size_t)n > len) return -EIO;
        o->bytes += (size_t)n;
        p += n;
        len -= (size_t)n;
    }
    return 0;
}
static int output_line(struct output *o, size_t limit, const struct output_io *io,
                       const char *fmt, ...)
{
    char text[1024];
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= sizeof(text)) return -EOVERFLOW;
    return output_append(o, text, (size_t)n, limit, io);
}
static int output_sync(struct output *o, const struct output_io *io,
                       struct shared_state *s)
{
    if (io->fsync_fn(o->fd)) return -errno;
    atomic_store(&s->last_sync_ms, (uint64_t)io->clock_fn());
    atomic_fetch_or(&s->milestones, MILESTONE_SYNCED);
    return 0;
}
/* Only the writer publishes coverage, after a successful fsync of its cursor.
 * This is used only in the main spool loop, after initial file + directory sync. */
static int output_sync_cursor(struct output *o, const struct output_io *io,
                              struct shared_state *s, uint64_t cursor)
{
    int rc = output_sync(o, io, s);
    if (!rc) atomic_store_explicit(&s->durable_cursor, cursor, memory_order_release);
    return rc;
}
static int output_finish(struct output *o, const struct output_io *io,
                         struct shared_state *s, int rc, int capped,
                         uint64_t cursor, uint64_t drops)
{
    /* A normal deadline is not an I/O error. A prior syscall error, including
     * ETIMEDOUT/EFBIG, must survive a successful footer and final fsync. */
    o->deadline += FINISH_GRACE_MS;
    int footer_rc = output_line(o, LOG_CAP, io,
        "\nR49_END t_ms=%lld reason=%s rc=%d bytes_before_footer=%zu cursor=%llu ram_drops=%llu last_fsync_ms=%llu final_fsync=pending\n",
        io->clock_fn(), rc ? "error" : capped ? "cap" : "deadline", rc, o->bytes,
        (unsigned long long)cursor, (unsigned long long)drops,
        (unsigned long long)atomic_load(&s->last_sync_ms));
    if (!rc && footer_rc) { rc = footer_rc; writer_failure(s, rc, DIAG_WRITE); }
    if (io->clock_fn() < o->deadline) {
        int sync_rc = output_sync(o, io, s);
        if (!rc && sync_rc) { rc = sync_rc; writer_failure(s, rc, DIAG_FSYNC); }
    } else if (!rc) { rc = -ETIMEDOUT; writer_failure(s, rc, DIAG_FINISH_DEADLINE); }
    return rc;
}
static void writer_finish(struct shared_state *s, int rc)
{
    atomic_store(&s->writer_rc, rc);
    atomic_store(&s->writer_phase, rc ? WRITER_FAILED : WRITER_DONE);
}
static void storage_writer(struct shared_state *s)
{
    struct output o = { .fd = -1, .bytes = 0, .deadline = s->deadline };
    int dirfd = -1, rc = 0, dir_rc = 0, capped = 0;
    unsigned step = DIAG_METADATA_TIMEOUT;
    uint64_t cursor = 0, drops = 0;
    long long next_sync;
    const size_t body_limit = LOG_CAP - FOOTER_RESERVE;
    char data[8192], name[192];
    struct statvfs space;
    atomic_store(&s->writer_phase, WRITER_WAITING);
    while (now_ms() < s->deadline) {
        dirfd = open_android_metadata_report(&android_paths, &step);
        atomic_store(&s->mount_step, step);
        atomic_store(&s->mount_rc, dirfd < 0 ? dirfd : 0);
        if (dirfd >= 0) break;
        if (dirfd == -EACCES || dirfd == -EPERM) { rc = dirfd; goto done; }
        nap_ms(250);
    }
    if (dirfd < 0) { rc = -ETIMEDOUT; goto done; }
    atomic_fetch_or(&s->milestones, MILESTONE_METADATA);
    step = DIAG_STATVFS;
    if (fstatvfs(dirfd, &space)) { rc = -errno; goto done; }
    step = DIAG_SPACE;
    if (!enough_space(&space)) { rc = -ENOSPC; goto done; }
    snprintf(name, sizeof(name), "quest-android-%s-%s.log", s->run_id, s->boot_id);
    step = DIAG_FILE_OPEN;
    o.fd = openat(dirfd, name, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (o.fd < 0) { rc = -errno; goto done; }
    atomic_store(&s->writer_phase, WRITER_OPEN);
    step = DIAG_WRITE;
    rc = output_line(&o, body_limit, &output_syscalls,
        "R49_BEGIN run_id=%s target_boot_id=%s cap=%u ram_cap=%u deadline_ms=%lld scope=firststage observer=private_namespace\n",
        s->run_id, s->boot_id, LOG_CAP, RAM_CAP, s->deadline);
    if (rc) goto footer;
    /* Persist the new inode/name early. A failed sync is not claimed durable. */
    step = DIAG_FSYNC;
    rc = output_sync(&o, &output_syscalls, s);
    writer_failure(s, rc, step);
    if (fsync(dirfd)) dir_rc = -errno;
    atomic_store(&s->dir_sync_rc, dir_rc);
    if (!rc) { rc = dir_rc; step = DIAG_DIRSYNC; }
    if (rc) goto footer;
    next_sync = now_ms(); /* First available spool gets an immediate flush. */
    while (now_ms() < s->deadline) {
        size_t n = 0;
        uint64_t lost = 0;
        int copy_rc = ring_copy(&s->ring, cursor, data, sizeof(data), &n, &lost);
        if (copy_rc && copy_rc != -EAGAIN) { rc = copy_rc; step = DIAG_RING; break; }
        if (!copy_rc) {
            if (lost) {
                if (body_limit - o.bytes < 256) { capped = 1; break; }
                step = DIAG_WRITE;
                rc = output_line(&o, body_limit, &output_syscalls,
                    "\nR49_RAM_DROPPED bytes=%llu cursor=%llu\n",
                    (unsigned long long)lost, (unsigned long long)cursor);
                if (rc) break;
                cursor += lost; drops += lost;
                atomic_store(&s->disk_drops, drops);
            }
            size_t available = body_limit - o.bytes;
            if (n > available) { n = available; capped = 1; }
            if (n) {
                size_t previous = o.bytes;
                step = DIAG_WRITE;
                rc = output_append(&o, data, n, body_limit, &output_syscalls);
                cursor += o.bytes - previous;
                atomic_store(&s->file_bytes, o.bytes);
                if (rc) break;
            }
            if (o.bytes == body_limit) capped = 1;
        }
        if (now_ms() >= next_sync) {
            if (body_limit - o.bytes > 512) {
                step = DIAG_WRITE;
                rc = output_line(&o, body_limit, &output_syscalls,
                    "\nR49_DISK_HEARTBEAT t_ms=%lld cursor=%llu drops=%llu last_fsync_ms=%llu\n",
                    now_ms(), (unsigned long long)cursor, (unsigned long long)drops,
                    (unsigned long long)atomic_load(&s->last_sync_ms));
                if (rc) break;
            }
            step = DIAG_FSYNC;
            rc = output_sync_cursor(&o, &output_syscalls, s, cursor);
            next_sync = now_ms() + SYNC_MS;
            if (rc) break;
        }
        if (capped) break;
        /* Drain an already available backlog without sleeping every 8KiB. */
        if (!n || copy_rc) nap_ms(20);
    }
footer:
    writer_failure(s, rc, step);
    if (o.fd >= 0) rc = output_finish(&o, &output_syscalls, s, rc, capped, cursor, drops);
done:
    writer_failure(s, rc, step);
    atomic_store(&s->file_bytes, o.bytes);
    if (o.fd >= 0 && close(o.fd) && !rc) { rc = -errno; writer_failure(s, rc, DIAG_FILE_CLOSE); }
    if (dirfd >= 0 && close(dirfd) && !rc) { rc = -errno; writer_failure(s, rc, DIAG_DIRECTORY_CLOSE); }
    writer_finish(s, rc);
}

struct input_io { ssize_t (*read_fn)(int, void *, size_t); long long (*clock_fn)(void); };
static const struct input_io input_syscalls = { read, now_ms };
/* Match the whole MESSAGE in one complete /dev/kmsg record, not a substring,
 * a continuation fragment, or a quoted marker in a diagnostic. */
static int qtee_marker_record(const char *data, size_t len)
{
    static const char marker[] = "R61_STAGE_core_start_commands_completed";
    size_t pos = 0;
    for (unsigned field = 0; field < 3; ++field) {
        size_t start = pos;
        while (pos < len && data[pos] >= '0' && data[pos] <= '9') ++pos;
        if (pos == start || pos >= len || data[pos++] != ',') return 0;
    }
    if (len - pos < 2 || data[pos] != '-' || data[pos + 1] != ';') return 0;
    pos += 2;
    size_t end = pos;
    while (end < len && data[end] != '\n') ++end;
    if (end - pos != sizeof(marker) - 1 || memcmp(data + pos, marker, sizeof(marker) - 1)) return 0;
    /* Remaining kmsg dictionary lines, if any, start with a space. */
    if (end == len) return 0;
    for (pos = end + 1; pos < len;) {
        if (data[pos++] != ' ') return 0;
        while (pos < len && data[pos] != '\n') ++pos;
        if (pos == len) return 0;
        ++pos;
    }
    return 1;
}
struct input_result { unsigned calls, gaps, core_marker; size_t bytes; int rc, empty; };
static struct input_result drain_kmsg(int fd, struct ram_ring *ring, const struct input_io *io)
{
    struct input_result r = {0};
    char text[8192];
    long long end = io->clock_fn() + BATCH_MS;
    while (r.calls < BATCH_READS && r.bytes <= BATCH_BYTES - sizeof(text) && io->clock_fn() < end) {
        ssize_t n;
        ++r.calls;
        n = io->read_fn(fd, text, sizeof(text));
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && errno == EPIPE) { ++r.gaps; continue; }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) { r.empty = 1; break; }
        if (n < 0) { r.rc = -errno; break; }
        if (!n) { r.empty = 1; break; }
        if ((size_t)n > sizeof(text)) { r.rc = -EIO; break; }
        ring_append(ring, text, (size_t)n);
        r.core_marker |= qtee_marker_record(text, (size_t)n);
        r.bytes += (size_t)n;
    }
    return r;
}
static unsigned char sdam_clamp_rc(int rc)
{
    if (rc < -127) rc = -127;
    if (rc > 127) rc = 127;
    return (unsigned char)rc;
}
static uint32_t run_id_fingerprint(const char *run_id)
{
    uint32_t hash = UINT32_C(2166136261);
    for (const unsigned char *p = (const unsigned char *)run_id; *p; ++p)
        hash = (hash ^ *p) * UINT32_C(16777619);
    return hash;
}
static void sdam_record(unsigned char record[SDAM_LENGTH], uint32_t token,
                        unsigned flags, uint64_t seconds, int writer_phase, int writer_rc,
                        uint64_t main_loop_seconds, int mount_rc, unsigned step, unsigned access)
{
    memcpy(record, "Q3K3", 4);
    for (unsigned i = 0; i < 4; ++i) record[4 + i] = (unsigned char)(token >> (8 * i));
    record[8] = (unsigned char)seconds;
    record[9] = (unsigned char)(seconds >> 8);
    record[10] = (unsigned char)((flags & 31U) | (((unsigned)writer_phase & 7U) << 5));
    record[11] = sdam_clamp_rc(writer_rc);
    uint64_t lag = main_loop_seconds > seconds ? UINT64_MAX : seconds - main_loop_seconds;
    record[12] = lag >= 255 ? 255 : (unsigned char)lag;
    record[13] = sdam_clamp_rc(mount_rc);
    record[14] = (unsigned char)step;
    record[15] = (unsigned char)(access & 63U);
}
/* Collector-only, one-way latch; children inherit it before the arm syscall.
 * All earlier bootstrap children must have completed before ownership transfers. */
static int userspace_sdam_relinquished;
typedef ssize_t (*pwrite_operation)(int, const void *, size_t, off_t);
static int sdam_write_window(int fd, off_t offset, const void *data, size_t len,
                             pwrite_operation operation)
{
    if (userspace_sdam_relinquished) return -ESHUTDOWN;
    if (offset != SDAM_OFFSET || len != SDAM_LENGTH) return -EPERM;
    /* Exactly one syscall, even for EINTR or a short write; never extend window. */
    ssize_t n = operation(fd, data, len, offset);
    return n == (ssize_t)len ? 0 : n < 0 ? -errno : -EIO;
}
static int sdam_path_component(const char *target)
{
    const char *p = target;
    while ((p = strstr(p, "sdam@7100"))) {
        if ((p == target || p[-1] == '/') && (!p[9] || p[9] == '/')) return 1;
        ++p;
    }
    return 0;
}
static int open_sdam_mode(const char *devices, int access)
{
    DIR *dir = opendir(devices);
    struct dirent *e;
    unsigned count = 0;
    int result = -ENOENT;
    char selected[PATH_MAX] = {0};
    if (!dir) return -errno;
    while ((e = readdir(dir))) {
        char path[PATH_MAX], target[PATH_MAX];
        int n;
        ssize_t len;
        if (strncmp(e->d_name, "spmi_sdam", 9)) continue;
        if (++count > 128) { result = -EOVERFLOW; goto out; }
        n = snprintf(path, sizeof(path), "%s/%s/of_node", devices, e->d_name);
        if (n < 0 || (size_t)n >= sizeof(path)) { result = -ENAMETOOLONG; goto out; }
        len = readlink(path, target, sizeof(target) - 1);
        if (len < 0 && errno == ENOENT) {
            /* Older NVMEM sysfs exposes the same OF component in the device
             * symlink itself; this is the already-used R48 discovery path. */
            n = snprintf(path, sizeof(path), "%s/%s", devices, e->d_name);
            if (n < 0 || (size_t)n >= sizeof(path)) { result = -ENAMETOOLONG; goto out; }
            len = readlink(path, target, sizeof(target) - 1);
        }
        if (len < 0) {
            if (errno == EACCES || errno == EPERM) { result = -errno; goto out; }
            continue;
        }
        if (!len || len == sizeof(target) - 1) continue;
        target[len] = 0;
        if (!sdam_path_component(target)) continue;
        if (selected[0]) { result = -EEXIST; goto out; }
        n = snprintf(selected, sizeof(selected), "%s/%s/nvmem", devices, e->d_name);
        if (n < 0 || (size_t)n >= sizeof(selected)) { result = -ENAMETOOLONG; goto out; }
    }
    if (selected[0]) {
        result = open(selected, access | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
        if (result < 0) result = -errno;
    }
out:
    closedir(dir);
    return result;
}
static int open_sdam(const char *devices)
{
    return open_sdam_mode(devices, O_WRONLY);
}

static void sdam_worker(struct shared_state *s)
{
    if (userspace_sdam_relinquished) return;
    int fd = -1;
    unsigned sticky = MILESTONE_OBSERVER;
    long long next = now_ms();
    while (now_ms() < s->deadline) {
        long long remaining = next - now_ms();
        if (remaining > 0) { nap_ms(remaining > 250 ? 250 : (unsigned)remaining); continue; }
        if (fd < 0) {
            fd = open_sdam("/sys/bus/nvmem/devices");
            atomic_store(&s->sdam_rc, fd < 0 ? fd : 0);
            if (fd < 0 && fd != -ENOENT && fd != -ENODEV) return;
        }
        if (fd >= 0) {
            unsigned char record[SDAM_LENGTH];
            sticky |= atomic_load(&s->milestones);
            sdam_record(record, s->run_token, sticky, (uint64_t)(now_ms() / 1000),
                        atomic_load(&s->writer_phase), atomic_load(&s->writer_rc),
                        atomic_load(&s->main_loop_ms) / 1000, atomic_load(&s->mount_rc),
                        atomic_load(&s->writer_step) ? atomic_load(&s->writer_step) : atomic_load(&s->mount_step),
                        atomic_load_explicit(&s->writer_access, memory_order_acquire));
            int rc = sdam_write_window(fd, SDAM_OFFSET, record, sizeof(record), pwrite);
            atomic_store(&s->sdam_rc, rc);
            if (rc) { close(fd); return; } /* Includes post-policy EACCES/EPERM. */
        }
        next = now_ms() + 1000; /* At most one hardware write per second. */
    }
    if (fd >= 0) close(fd);
}

static int observer_setup(void)
{
    const char *root = "/r49-observer";
    if (unshare(CLONE_NEWNS)) return -errno;
    if (mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL)) return -errno;
    /* No MS_NODEV here: this private tmpfs contains our character device. */
    if (mount("tmpfs", root, "tmpfs", MS_NOSUID | MS_NOEXEC, "mode=0700,size=8388608")) return -errno;
    if (mkdir("/r49-observer/proc", 0555) || mkdir("/r49-observer/sys", 0555) ||
        mkdir("/r49-observer/dev", 0700)) return -errno;
    if (mount("proc", "/r49-observer/proc", "proc", MS_NOSUID | MS_NOEXEC | MS_NODEV, NULL)) return -errno;
    /* Writable for bounded SDAM writes and the one-shot QTEE activation child. */
    if (mount("sysfs", "/r49-observer/sys", "sysfs", MS_NOSUID | MS_NOEXEC | MS_NODEV, NULL)) return -errno;
    if (mknod("/r49-observer/dev/kmsg", S_IFCHR | 0600, makedev(1, 11))) return -errno;
    if (chdir(root) || chroot(".") || chdir("/")) return -errno;
    return 0;
}
static void control_send(int fd, int kind, int rc)
{
    struct control_message m = { kind, rc };
    (void)send(fd, &m, sizeof(m), MSG_DONTWAIT | MSG_NOSIGNAL);
}
/* Optional second packet: original EXEC/ARMED layouts and return codes stay intact.
 * Missing/late/malformed window only disables the diagnostic; never wait for it. */
static void control_arm_window_send(int fd, long long deadline)
{
    struct control_arm_window m = { { CONTROL_ARM_WINDOW, 0 }, deadline };
    (void)send(fd, &m, sizeof(m), MSG_DONTWAIT | MSG_NOSIGNAL);
}
static long long control_arm_window_read(int fd)
{
    struct control_arm_window m;
    ssize_t n = recv(fd, &m, sizeof(m), MSG_DONTWAIT | MSG_TRUNC);
    return n == sizeof(m) && m.control.kind == CONTROL_ARM_WINDOW && !m.control.rc ? m.deadline : 0;
}
static void control_drain(int *fd, struct shared_state *s)
{
    if (*fd < 0) return;
    for (unsigned i = 0; i < 8; ++i) {
        struct control_message m;
        ssize_t n = recv(*fd, &m, sizeof(m), MSG_DONTWAIT);
        if (n == sizeof(m)) {
            record_line(s, "PARENT_CONTROL kind=%d rc=%d", m.kind, m.rc);
            if (m.kind == CONTROL_EXEC_FAILED) atomic_fetch_or(&s->milestones, MILESTONE_EXEC_FAILED);
        }
        else if (!n || (n < 0 && errno != EAGAIN && errno != EINTR)) {
            record_line(s, "PARENT_CONTROL_CLOSED rc=%d exec_success=not_inferred", n < 0 ? -errno : 0);
            close(*fd); *fd = -1; return;
        } else break;
    }
}
static void observe_pid1(struct shared_state *s, char *last, size_t cap)
{
    char cmdline[512], selfctx[128], initctx[128], summary[2048];
    struct mount_record root = {0}, system = {0}, vendor = {0}, metadata = {0}, data = {0};
    int cmd_rc = read_text("/proc/1/cmdline", cmdline, sizeof(cmdline));
    int self_rc = read_text("/proc/self/attr/current", selfctx, sizeof(selfctx));
    int init_rc = read_text("/proc/1/attr/current", initctx, sizeof(initctx));
    int root_rc = read_mount("/proc/1/mountinfo", "/", NULL, &root);
    int system_rc = read_mount("/proc/1/mountinfo", "/system", NULL, &system);
    int vendor_rc = read_mount("/proc/1/mountinfo", "/vendor", NULL, &vendor);
    int meta_rc = read_mount("/proc/1/mountinfo", "/metadata", "ext4", &metadata);
    int data_rc = read_mount("/proc/1/mountinfo", "/data", "ext4", &data);
    if (cmd_rc < 0) cmdline[0] = 0;
    else for (int i = 0; i < cmd_rc; ++i) if ((unsigned char)cmdline[i] < 32) cmdline[i] = ' ';
    if (cmd_rc >= 0 && strstr(cmdline, "second_stage"))
        atomic_fetch_or(&s->milestones, MILESTONE_SECOND_STAGE);
    if (self_rc < 0) selfctx[0] = 0;
    else for (int i = 0; i < self_rc; ++i) if ((unsigned char)selfctx[i] < 32) selfctx[i] = ' ';
    if (init_rc < 0) initctx[0] = 0;
    else for (int i = 0; i < init_rc; ++i) if ((unsigned char)initctx[i] < 32) initctx[i] = ' ';
    snprintf(summary, sizeof(summary),
        "OBSERVE cmd_rc=%d cmd=[%s] root=%d:%u:%u:%u system=%d:%u:%u:%u vendor=%d:%u:%u:%u metadata=%d:%u:%u:%u data_ext4=%d:%u:%u:%u self_context_rc=%d self_context=[%s] pid1_context_rc=%d pid1_context=[%s]",
        cmd_rc < 0 ? cmd_rc : 0, cmdline, root_rc, root.id, root.major, root.minor,
        system_rc, system.id, system.major, system.minor, vendor_rc, vendor.id, vendor.major, vendor.minor,
        meta_rc, metadata.id, metadata.major, metadata.minor,
        data_rc, data.id, data.major, data.minor,
        self_rc < 0 ? self_rc : 0, selfctx, init_rc < 0 ? init_rc : 0, initctx);
    if (strcmp(summary, last)) {
        record_line(s, "%s", summary);
        snprintf(last, cap, "%s", summary);
    }
}
/* R70 preserves prefix8 order with rebuilt modules. Only the child loads modules; PID1
 * is protected by a separate absolute deadline. A killed D-state child may
 * remain pending, so no subsequent operation or Android exec follows timeout. */
static const char *const bootstrap_modules[] = {
    "iommu-logger.ko", "qcom_iommu_util.ko", "qcom-scm.ko", "qcom-pdc.ko",
    "regmap-spmi.ko", "spmi-pmic-arb.ko", "qcom-spmi-pmic.ko", "nvmem_qcom-spmi-sdam.ko",
    /* R73: the USB/clock/power closure needed before the ACM child waits for a UDC.
     * modules.dep: dwc3-msm -> clk-qcom -> gdsc-regulator -> proxy-consumer;
     * phy-msm-snps-hs -> qcom-scm (already above); arm_smmu -> secure_buffer. */
    "proxy-consumer.ko", "gdsc-regulator.ko", "clk-qcom.ko", "clk-rpmh.ko",
    "rpmh-regulator.ko", "gcc-anorak.ko", "secure_buffer.ko", "arm_smmu.ko",
    "pinctrl-msm.ko", "pinctrl-anorak.ko", "phy-msm-snps-hs.ko",
    "phy-msm-ssusb-qmp.ko", "dwc3-msm.ko"
};
static const char *const bootstrap_options[] = {
    "", "", "r70_fail_stop=1", "",
    "", "", "", "",
    "", "", "", "",
    "handoff_allow=mmcx.lvl,mxc.lvl,ldob5,ldob8,ldob14,ldoc3,ldod3", "", "", "handoff_adopt=1 handoff_skip_tcu_icc=1 handoff_s1_bypass_sids=96 handoff_takeover_devs=smmu_sde_unsec_cb,compute_cb1,compute_cb2,compute_cb3,compute_cb4,compute_cb5,compute_cb6,compute_cb7,compute_cb8,gpi-dma,qupv3_,0000:01:00.0,msm-audio-ion,cvp_dsp_cb,cvp_non_secure_cb,cvp_secure_nonpixel_cb,vidc:,msm_cam_smmu handoff_reuse_cb_devs=gfx3d_user,gfx3d_lpac",
    "", "", "",
    "", "handoff_adopt=1"
};
#define BOOTSTRAP_MODULE_COUNT (sizeof(bootstrap_modules) / sizeof(bootstrap_modules[0]))
_Static_assert(sizeof(bootstrap_options) / sizeof(bootstrap_options[0]) == BOOTSTRAP_MODULE_COUNT,
               "bootstrap options must match module count");
typedef int (*bootstrap_operation)(void *);
struct bootstrap_result { int rc, pending; };
static struct bootstrap_result bounded_child_mode(bootstrap_operation fn, void *arg, long long deadline, int retain)
{
    struct bootstrap_result result = { -ETIMEDOUT, 0 };
    int pipefd[2], value = -EIO, have = 0, status = 0;
    pid_t child;
    if (now_ms() >= deadline) return result;
    if (pipe2(pipefd, O_CLOEXEC | O_NONBLOCK)) { result.rc = -errno; return result; }
    child = fork();
    if (child < 0) { result.rc = -errno; close(pipefd[0]); close(pipefd[1]); return result; }
    if (!child) {
        close(pipefd[0]);
        int rc = fn(arg);
        ssize_t n = write(pipefd[1], &rc, sizeof(rc));
        _exit(n == sizeof(rc) ? 0 : 1);
    }
    close(pipefd[1]);
    while (now_ms() < deadline) {
        if (!have) {
            ssize_t n = read(pipefd[0], &value, sizeof(value));
            if (n == sizeof(value)) have = 1;
            else if (n > 0) { result.rc = -EPROTO; break; }
            else if (n < 0 && errno != EINTR && errno != EAGAIN) { result.rc = -errno; break; }
        }
        pid_t done = waitpid(child, &status, WNOHANG);
        if (done == child) {
            if (!have) { ssize_t n = read(pipefd[0], &value, sizeof(value)); have = n == sizeof(value); }
            result.rc = WIFEXITED(status) && !WEXITSTATUS(status) && have ? value : -ECHILD;
            close(pipefd[0]);
            return result;
        }
        if (done < 0 && errno != EINTR) { result.rc = -errno; break; }
        nap_ms(2);
    }
    if (!retain) {
        (void)kill(child, SIGKILL);
        (void)waitpid(child, NULL, WNOHANG);
    }
    /* The R70 bridge child is never signalled or unwound after timeout. */
    result.pending = 1; /* Conservative: timeout is not completion. */
    close(pipefd[0]);
    return result;
}
static struct bootstrap_result bounded_bootstrap_mode(bootstrap_operation fn, void *arg, long long deadline, int retain)
{
    if (userspace_sdam_relinquished) return (struct bootstrap_result){ -ESHUTDOWN, 0 };
    return bounded_child_mode(fn, arg, deadline, retain);
}
static struct bootstrap_result bounded_bootstrap(bootstrap_operation fn, void *arg, long long deadline)
{
    return bounded_bootstrap_mode(fn, arg, deadline, 0);
}
static int bootstrap_module_accepted(int raw_rc)
{
    return raw_rc == 0 || raw_rc == -EEXIST;
}
struct bootstrap_module_arg { int fd; const char *options; };
static int bootstrap_insert(void *arg)
{
    const struct bootstrap_module_arg *module = arg;
    return syscall(__NR_finit_module, module->fd, module->options, 0) ? -errno : 0;
}
struct bootstrap_stamp { unsigned char stage; long long deadline; uint32_t token; };
static int bootstrap_check_record(int fd, unsigned char stage, uint64_t seconds, uint32_t token)
{
    unsigned char record[SDAM_LENGTH], readback[SDAM_LENGTH];
    sdam_record(record, token, stage == 0xcf ? MILESTONE_EXEC_FAILED : 0,
                seconds, 0, 0, 0, -ENOENT, stage, 0);
    int rc = sdam_write_window(fd, SDAM_OFFSET, record, sizeof(record), pwrite);
    if (rc) return rc;
    ssize_t n = pread(fd, readback, sizeof(readback), SDAM_OFFSET);
    if (n < 0) return -errno;
    if (n != sizeof(readback)) return -EIO;
    return memcmp(record, readback, sizeof(record)) ? -EBADMSG : 0;
}
static int bootstrap_stamp_action(void *arg)
{
    const struct bootstrap_stamp *stamp = arg;
    while (now_ms() < stamp->deadline) {
        int fd = open_sdam_mode("/sys/bus/nvmem/devices", O_RDWR);
        if (fd >= 0) {
            int rc = bootstrap_check_record(fd, stamp->stage, (uint64_t)(now_ms()/1000), stamp->token);
            close(fd);
            return rc;
        }
        if (fd != -ENOENT && fd != -ENODEV) return fd;
        nap_ms(20);
    }
    return -ETIMEDOUT;
}
static struct bootstrap_result bootstrap_stamp_bounded(unsigned char stage, long long deadline, uint32_t token)
{
    struct bootstrap_stamp stamp = { stage, deadline, token };
    return bounded_bootstrap(bootstrap_stamp_action, &stamp, deadline);
}
/* R72 proc ABI v2: exactly 72 bytes, no retries, one accepted request per boot.
 * An expired or unacknowledged attempt is unavailable; it never changes the gate.
 * Kernel checks expiry around I/O and rejects activation after PID1 /init exec.
 * write() contract: 72 armed; -EOWNERDEAD kernel owns the window, arm failed;
 * -EALREADY earlier attempt, ownership unknown; any other errno: kernel never wrote. */
struct checkpoint_io {
    int (*open_sdam_fn)(const char *, int);
    int (*open_fn)(const char *, int, ...);
    ssize_t (*pread_fn)(int, void *, size_t, off_t);
    ssize_t (*write_fn)(int, const void *, size_t);
    int (*close_fn)(int);
    long long (*clock_fn)(void);
    ssize_t (*pwrite_fn)(int, const void *, size_t, off_t); /* U1 final stamp only. */
};
static const struct checkpoint_io checkpoint_syscalls = {
    open_sdam_mode, open, pread, write, close, now_ms, pwrite
};
struct checkpoint_arm_arg {
    uint32_t token;
    long long deadline;
    const struct checkpoint_io *io;
    struct checkpoint_report *report;
};
static int checkpoint_deadline(const struct checkpoint_arm_arg *a)
{
    long long now = a->io->clock_fn();
    if (now <= 0) return -EIO;
    return now >= a->deadline ? -ETIMEDOUT : 0;
}
static int checkpoint_request(unsigned char request[CHECKPOINT_REQUEST_LENGTH],
                              uint32_t token, long long deadline,
                              const unsigned char legacy[SDAM_LENGTH])
{
    if (!token || deadline <= 0 || (uint64_t)deadline > UINT64_MAX / UINT64_C(1000000))
        return -EINVAL;
    if (memcmp(legacy, "Q3K3", 4) || legacy[14] != 0xd1) return -ESTALE;
    for (unsigned i = 0; i < 4; ++i)
        if (legacy[4 + i] != (unsigned char)(token >> (8 * i))) return -ESTALE;
    memset(request, 0, CHECKPOINT_REQUEST_LENGTH);
    memcpy(request, "R71A", 4);
    request[4] = R71_ARM_VERSION;
    request[5] = 1; /* Userspace ownership was irrevocably relinquished. */
    request[6] = CHECKPOINT_REQUEST_LENGTH; /* LE16 length; high byte is zero. */
    for (unsigned i = 0; i < 4; ++i) request[8 + i] = (unsigned char)(token >> (8 * i));
    memcpy(request + 12, r71_dictionary_sha256, 32);
    uint64_t expiry_ns = (uint64_t)deadline * UINT64_C(1000000);
    for (unsigned i = 0; i < 8; ++i) request[44 + i] = (unsigned char)(expiry_ns >> (8 * i));
    memcpy(request + 52, legacy, SDAM_LENGTH);
    return 0;
}
static int checkpoint_arm_attempt(const struct checkpoint_arm_arg *a)
{
    const struct checkpoint_io *io = a->io;
    unsigned char legacy[SDAM_LENGTH], request[CHECKPOINT_REQUEST_LENGTH];
    int rc = checkpoint_deadline(a);
    if (rc) return rc;
    /* d1 child has completed/reaped. Only a read, through the proven SDAM path. */
    int fd = io->open_sdam_fn("/sys/bus/nvmem/devices", O_RDONLY);
    if (fd < 0) return fd;
    ssize_t n = io->pread_fn(fd, legacy, sizeof(legacy), SDAM_OFFSET);
    rc = n == sizeof(legacy) ? 0 : n < 0 ? -errno : -EIO;
    io->close_fn(fd);
    if (rc) return rc;
    rc = checkpoint_deadline(a);
    if (!rc) rc = checkpoint_request(request, a->token, a->deadline, legacy);
    if (rc) return rc;
    fd = io->open_fn(CHECKPOINT_PROC, O_WRONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return -errno;
    rc = checkpoint_deadline(a);
    if (!rc) {
        /* Exactly one write, including EINTR/short/error outcomes. */
        atomic_store(&a->report->write_phase, CHECKPOINT_WRITE_INVOKED);
        n = io->write_fn(fd, request, sizeof(request));
        rc = n == sizeof(request) ? 0 : n < 0 ? -errno : -EIO;
        /* Raw result, recorded before either late-success conversion below. */
        atomic_store(&a->report->write_raw, n < 0 ? rc : (int)n);
        atomic_store(&a->report->write_phase, CHECKPOINT_WRITE_RETURNED);
    }
    io->close_fn(fd);
    if (!rc) rc = checkpoint_deadline(a);
    return rc;
}
static int checkpoint_arm_action(void *arg)
{
    const struct checkpoint_arm_arg *a = arg;
    atomic_store(&a->report->started, 1);
    int rc = checkpoint_arm_attempt(a);
    atomic_store(&a->report->action_rc, rc);
    atomic_store(&a->report->done, 1);
    return rc;
}
/* R72 U1 verdict. Stage 0 means no stamp. Only two outcomes permit one:
 * 0xd3: the reaped child recorded a negative write() result that is neither
 *       -EOWNERDEAD nor -EALREADY (kernel certifies it never took the window);
 * 0xd4: write() was never invoked, by a cleanly finished child or with no child.
 * Pending, killed, timed-out or abnormally ended children, an invoked write with
 * no recorded return, and every non-negative return leave the window alone. */
struct checkpoint_verdict { unsigned char stage; int rc, write_phase, write_raw; };
static struct checkpoint_verdict checkpoint_classify(struct bootstrap_result child,
                                                     struct checkpoint_report *report)
{
    struct checkpoint_verdict v = { 0, 0, atomic_load(&report->write_phase), atomic_load(&report->write_raw) };
    int started = atomic_load(&report->started), done = atomic_load(&report->done);
    int action_rc = atomic_load(&report->action_rc);
    if (child.pending || child.rc == -ECHILD) return v;
    if (!started) {
        /* pipe2/fork failure or entry deadline: no arm child ever existed. */
        if (v.write_phase == CHECKPOINT_WRITE_NOT_INVOKED && !done && child.rc < 0) {
            v.stage = CHECKPOINT_STAGE_WRITE_NOT_INVOKED; v.rc = child.rc;
        }
        return v;
    }
    /* The reaped child must have completed and agree through pipe and report. */
    if (!done || action_rc != child.rc || child.rc >= 0) return v;
    if (v.write_phase == CHECKPOINT_WRITE_NOT_INVOKED) {
        v.stage = CHECKPOINT_STAGE_WRITE_NOT_INVOKED; v.rc = child.rc;
    } else if (v.write_phase == CHECKPOINT_WRITE_RETURNED && v.write_raw < 0 &&
               v.write_raw == child.rc && v.write_raw != -EOWNERDEAD && v.write_raw != -EALREADY) {
        v.stage = CHECKPOINT_STAGE_KERNEL_REJECTED; v.rc = v.write_raw;
    }
    return v;
}
static struct bootstrap_result checkpoint_handoff(uint32_t token, long long deadline,
                                                  const struct checkpoint_io *io,
                                                  struct checkpoint_report *report,
                                                  struct checkpoint_verdict *verdict)
{
    if (userspace_sdam_relinquished) return (struct bootstrap_result){ -EALREADY, 0 };
    /* Set before fork/open/write, even if any of them fails. No rollback. */
    userspace_sdam_relinquished = 1;
    atomic_store(&report->started, 0); atomic_store(&report->done, 0);
    atomic_store(&report->write_phase, CHECKPOINT_WRITE_NOT_INVOKED);
    atomic_store(&report->write_raw, 0); atomic_store(&report->action_rc, 0);
    struct checkpoint_arm_arg arg = { token, deadline, io, report };
    struct bootstrap_result result = bounded_child_mode(checkpoint_arm_action, &arg, deadline, 0);
    /* U1 uses the raw write() result, before the late-ACK conversion below. */
    *verdict = checkpoint_classify(result, report);
    /* A response queued before expiry but collected late is not a timely ACK. */
    if (!result.rc) result.rc = checkpoint_deadline(&arg);
    return result;
}
static long long checkpoint_deadline_for_gate(long long now, long long gate_deadline)
{
    if (now <= 0 || gate_deadline <= now ||
        gate_deadline - now < CHECKPOINT_GATE_MARGIN_MS + CHECKPOINT_MIN_ARM_MS) return 0;
    long long budget = gate_deadline - now - CHECKPOINT_GATE_MARGIN_MS;
    return now + (budget < CHECKPOINT_ARM_MS ? budget : CHECKPOINT_ARM_MS);
}
/* R72 U1 final stamp. The relinquish latch stays set for every other writer;
 * this is the only userspace SDAM write after it, for one forked child, once. */
static long long checkpoint_stamp_deadline_for_gate(long long now, long long gate_deadline)
{
    if (now <= 0 || gate_deadline <= now ||
        gate_deadline - now < CHECKPOINT_GATE_MARGIN_MS + CHECKPOINT_MIN_ARM_MS) return 0;
    long long budget = gate_deadline - now - CHECKPOINT_GATE_MARGIN_MS;
    return now + (budget < CHECKPOINT_STAMP_MS ? budget : CHECKPOINT_STAMP_MS);
}
static int checkpoint_final_stamp_state; /* 0 unused, 1 one child authorized, 2 spent. */
static int sdam_write_final_stamp(int fd, const unsigned char record[SDAM_LENGTH],
                                  pwrite_operation operation)
{
    if (!userspace_sdam_relinquished || checkpoint_final_stamp_state != 1) return -ESHUTDOWN;
    checkpoint_final_stamp_state = 2; /* Spent before the syscall: never a second write. */
    if (memcmp(record, "Q3K3", 4) || record[13] != 0xfe || !(record[11] & 0x80) ||
        (record[14] != CHECKPOINT_STAGE_KERNEL_REJECTED &&
         record[14] != CHECKPOINT_STAGE_WRITE_NOT_INVOKED)) return -EPERM;
    /* Exactly one syscall, even for EINTR or a short write; never extend window. */
    ssize_t n = operation(fd, record, SDAM_LENGTH, SDAM_OFFSET);
    return n == (ssize_t)SDAM_LENGTH ? 0 : n < 0 ? -errno : -EIO;
}
struct checkpoint_stamp_arg {
    unsigned char stage;
    int rc;
    uint32_t token;
    long long deadline;
    const struct checkpoint_io *io;
};
static int checkpoint_stamp_expired(const struct checkpoint_stamp_arg *a, long long *now)
{
    *now = a->io->clock_fn();
    if (*now <= 0) return -EIO;
    return *now >= a->deadline ? -ETIMEDOUT : 0;
}
static int checkpoint_final_stamp_action(void *arg)
{
    const struct checkpoint_stamp_arg *a = arg;
    const struct checkpoint_io *io = a->io;
    unsigned char record[SDAM_LENGTH], readback[SDAM_LENGTH];
    long long now;
    int rc = checkpoint_stamp_expired(a, &now);
    if (rc) return rc;
    /* One open, one pwrite, one readback: no polling and no retry. */
    int fd = io->open_sdam_fn("/sys/bus/nvmem/devices", O_RDWR);
    if (fd < 0) return fd;
    rc = checkpoint_stamp_expired(a, &now);
    if (!rc) {
        /* Bootstrap Q3K3 layout; byte 11 = clamped arm rc, byte 13 = 0xfe, byte 14 = stage. */
        sdam_record(record, a->token, 0, (uint64_t)(now / 1000), 0, a->rc, 0, -ENOENT, a->stage, 0);
        rc = sdam_write_final_stamp(fd, record, io->pwrite_fn);
    }
    if (!rc) {
        ssize_t n = io->pread_fn(fd, readback, sizeof(readback), SDAM_OFFSET);
        rc = n < 0 ? -errno : n != sizeof(readback) ? -EIO :
             memcmp(record, readback, sizeof(record)) ? -EBADMSG : 0;
    }
    io->close_fn(fd);
    return rc;
}
/* Logged only. Skipped when under 50ms of the published gate window remains
 * after the 100ms CONTROL_ARMED reserve, or when that window is unknown. */
static void checkpoint_final_stamp(struct shared_state *s, struct checkpoint_verdict verdict,
                                   long long gate_deadline, const struct checkpoint_io *io)
{
    struct bootstrap_result r = { 0, 0 };
    long long deadline = 0;
    int attempted = 0;
    if (!userspace_sdam_relinquished) return;
    if (verdict.stage && verdict.rc < 0 && !checkpoint_final_stamp_state) {
        deadline = checkpoint_stamp_deadline_for_gate(now_ms(), gate_deadline);
        if (deadline) {
            struct checkpoint_stamp_arg arg = { verdict.stage, verdict.rc, s->run_token, deadline, io };
            checkpoint_final_stamp_state = 1; /* Inherited by exactly this child. */
            r = bounded_child_mode(checkpoint_final_stamp_action, &arg, deadline, 0);
            attempted = 1;
        }
    }
    checkpoint_final_stamp_state = 2; /* One verdict per boot, stamped or not. */
    record_line(s, "R72_CHECKPOINT_STAMP stage=%u arm_rc=%d write_phase=%d write_raw=%d attempted=%d rc=%d pending=%d deadline_ms=%lld once=1 gate=0",
                (unsigned)verdict.stage, verdict.rc, verdict.write_phase, verdict.write_raw,
                attempted, r.rc, r.pending, deadline);
}
static int checkpoint_after_d1(struct shared_state *s, struct bootstrap_result stamp,
                               long long deadline, long long gate_deadline,
                               const struct checkpoint_io *io)
{
    if (stamp.rc || stamp.pending) return stamp.rc;
    struct checkpoint_verdict verdict = { 0, 0, 0, 0 };
    struct bootstrap_result arm = checkpoint_handoff(s->run_token, deadline, io, &s->checkpoint, &verdict);
    atomic_store(&s->sdam_rc, arm.rc);
    record_line(s, "R71_CHECKPOINT_HANDOFF rc=%d pending=%d early_coverage_ack=%d expiry_ms=%lld userspace_sdam_disabled=1 repeat=0 gate_rc=%d",
                arm.rc, arm.pending, !arm.rc && !arm.pending, deadline, stamp.rc);
    checkpoint_final_stamp(s, verdict, gate_deadline, io);
    return stamp.rc; /* Neither recorder availability nor the stamp is ever a gate. */
}

static int wait_control(int fd, int kind, long long deadline)
{
    while (now_ms() < deadline) {
        long long remaining = deadline - now_ms();
        if (remaining <= 0) break;
        struct pollfd p = { fd, POLLIN, 0 };
        int rc = poll(&p, 1, remaining > INT_MAX ? INT_MAX : (int)remaining);
        if (rc < 0 && errno == EINTR) continue;
        if (rc < 0) return -errno;
        if (!rc) return -ETIMEDOUT;
        if (p.revents & POLLIN) {
            struct control_message m;
            ssize_t n = recv(fd, &m, sizeof(m), MSG_DONTWAIT);
            if (n != sizeof(m)) return n < 0 ? -errno : -EPROTO;
            if (m.kind != kind) return -EPROTO;
            return m.rc;
        }
        if (p.revents & (POLLHUP | POLLERR | POLLNVAL)) return -EPIPE;
    }
    return -ETIMEDOUT;
}
static int bootstrap_prefix(int fds[], struct shared_state *s)
{
    if (!valid_id(s->run_id) || s->run_token != run_id_fingerprint(s->run_id)) return -EINVAL;
    long long deadline = now_ms() + BOOTSTRAP_MS;
    for (unsigned i = 0; i < BOOTSTRAP_MODULE_COUNT; ++i) {
        long long action_end = now_ms() + BOOTSTRAP_ACTION_MS;
        if (action_end > deadline) action_end = deadline;
        struct bootstrap_module_arg module = { fds[i], bootstrap_options[i] };
        struct bootstrap_result r = bounded_bootstrap(bootstrap_insert, &module, action_end);
        record_line(s, "BOOTSTRAP_MODULE index=%u name=%s raw_rc=%d pending=%d", i, bootstrap_modules[i], r.rc, r.pending);
        if (r.pending || !bootstrap_module_accepted(r.rc)) {
            if (!r.pending && now_ms() < deadline) {
                long long failure_end = now_ms() + 200;
                if (failure_end > deadline) failure_end = deadline;
                (void)bootstrap_stamp_bounded(0xcf, failure_end, s->run_token);
            }
            return r.rc ? r.rc : -EIO;
        }
    }
    long long stamp_end = now_ms() + BOOTSTRAP_ACTION_MS;
    if (stamp_end > deadline) stamp_end = deadline;
    struct bootstrap_result r = bootstrap_stamp_bounded(0xd0, stamp_end, s->run_token);
    record_line(s, "BOOTSTRAP_VERIFIED rc=%d pending=%d readback_required=1", r.rc, r.pending);
    if (r.rc && !r.pending && now_ms() < deadline)
        (void)bootstrap_stamp_bounded(0xcf, deadline, s->run_token);
    return r.rc;
}

/* Only the collector preloads the packed file, before its private chroot.
 * All new file I/O is on initramfs/tmpfs, capped at 64 calls per read/write
 * loop and the original setup deadline. A deadline does not cancel a syscall. */
struct stage_rc_image { size_t size; unsigned char data[STAGE_RC_CAP]; };
static int stage_rc_deadline(long long deadline)
{
    long long now = now_ms();
    return now <= 0 ? -EIO : now >= deadline ? -ETIMEDOUT : 0;
}
static int stage_rc_stat(const struct stat *st, int sealed)
{
    if (!S_ISREG(st->st_mode) || st->st_uid != 0 ||
        (sealed ? (st->st_mode & 07777) != (sealed == 2 ? 0500 : 0444) : (st->st_mode & 0022) != 0)) return -EPERM;
    return st->st_size < 1 || st->st_size > STAGE_RC_CAP ? -EFBIG : 0;
}
/* Borrow fd; publish image->size only after a complete, validated read. */
static int stage_rc_read_fd(int fd, struct stage_rc_image *image, long long deadline)
{
    struct stat before, after;
    struct statfs fs;
    size_t used = 0;
    int rc = stage_rc_deadline(deadline);
    image->size = 0;
    if (rc) return rc;
    if (fstat(fd, &before) || fstatfs(fd, &fs)) return -errno;
    if (fs.f_type != RAMFS_MAGIC && fs.f_type != TMPFS_MAGIC) return -ENODEV;
    if ((rc = stage_rc_stat(&before, 0))) return rc;
    for (unsigned calls = 0; ; ++calls) {
        unsigned char extra;
        size_t left = (size_t)before.st_size - used;
        if ((rc = stage_rc_deadline(deadline))) return rc;
        if (calls == 64) return -EIO;
        ssize_t n = read(fd, left ? image->data + used : &extra, left ? left : 1);
        if (n < 0) return -errno;
        if (!left) { if (n) return -EFBIG; break; }
        if (!n || (size_t)n > left) return -EIO;
        used += (size_t)n;
    }
    if (fstat(fd, &after)) return -errno;
    if ((rc = stage_rc_stat(&after, 0))) return rc;
    if (after.st_size != before.st_size) return -ESTALE;
    if ((rc = stage_rc_deadline(deadline))) return rc;
    image->size = used;
    return 0;
}
static int preload_stage_rc(const char *name, struct stage_rc_image *image, long long deadline)
{
    struct stat st;
    int rc = stage_rc_deadline(deadline), fd;
    if (rc) return rc;
    char path[128];
    if (snprintf(path, sizeof(path), "/r70-payload/%s", name) >= (int)sizeof(path)) return -ENAMETOOLONG;
    /* Names are a compiled allowlist. No filesystem-supplied names are accepted. */
    if (lstat(path, &st)) return -errno;
    if ((rc = stage_rc_stat(&st, 0))) return rc;
    fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return -errno;
    rc = stage_rc_read_fd(fd, image, deadline);
    if (close(fd) && !rc) rc = -errno;
    if (!rc) rc = stage_rc_deadline(deadline);
    return rc;
}
static int stage_rc_write_fd(int fd, const struct stage_rc_image *image, long long deadline)
{
    struct stat st;
    size_t used = 0;
    int rc;
    if (!image->size || image->size > STAGE_RC_CAP) return -EFBIG;
    for (unsigned calls = 0; used < image->size; ++calls) {
        if ((rc = stage_rc_deadline(deadline))) return rc;
        if (calls == 64) return -EIO;
        ssize_t n = write(fd, image->data + used, image->size - used);
        if (n < 0) return -errno;
        if (!n || (size_t)n > image->size - used) return -EIO;
        used += (size_t)n;
    }
    if ((rc = stage_rc_deadline(deadline))) return rc;
    if (fchmod(fd, 0444) || fstat(fd, &st)) return -errno;
    if ((rc = stage_rc_stat(&st, 1))) return rc;
    if (st.st_size != (off_t)image->size) return -EIO;
    return stage_rc_deadline(deadline);
}
/* Called only after observer_setup; return an owned, CLOEXEC directory fd. */
static int create_stage_rc(const struct stage_rc_image *image, long long deadline)
{
    struct statfs fs;
    int rc = stage_rc_deadline(deadline), fd = -1, dirfd;
    if (rc) return rc;
    dirfd = open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (dirfd < 0) return -errno;
    if (fstatfs(dirfd, &fs)) rc = -errno;
    else if (fs.f_type != TMPFS_MAGIC) rc = -ENODEV;
    if (!rc) rc = stage_rc_deadline(deadline);
    for (unsigned i = 0; !rc && i < STAGE_PAYLOAD_COUNT; ++i) {
        fd = openat(dirfd, stage_payload_names[i], O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
        rc = fd < 0 ? -errno : stage_rc_write_fd(fd, &image[i], deadline);
        if (!rc && (!strcmp(stage_payload_names[i], "guard") ||
                    !strncmp(stage_payload_names[i], "fstab.", 6))) {
            int executable = !strcmp(stage_payload_names[i], "guard");
            const char *label = executable ? "u:object_r:init_exec:s0" : "u:object_r:vendor_configs_file:s0";
            size_t length = strlen(label) + 1;
            char actual[128] = {0};
            if ((executable && fchmod(fd, 0500)) || fsetxattr(fd, "security.selinux", label, length, 0)) rc = -errno;
            else if (fgetxattr(fd, "security.selinux", actual, sizeof(actual)) != (ssize_t)length ||
                     memcmp(actual, label, length)) rc = -EACCES;
        }
        if (fd >= 0 && close(fd) && !rc) rc = -errno;
        fd = -1;
    }
    /* Every compiled payload file exists before READY/Android parses imports. */
    if (!rc) rc = stage_rc_deadline(deadline);
    if (rc) { close(dirfd); return rc; }
    return dirfd;
}
static int control_ready_rcfd(int control, int dirfd)
{
    struct control_message m = { CONTROL_READY, 0 };
    struct iovec iov = { &m, sizeof(m) };
    union { struct cmsghdr align; unsigned char bytes[CMSG_SPACE(sizeof(int))]; } ancillary = {0};
    struct msghdr msg = { .msg_iov = &iov, .msg_iovlen = 1,
                         .msg_control = ancillary.bytes, .msg_controllen = sizeof(ancillary.bytes) };
    struct cmsghdr *c = CMSG_FIRSTHDR(&msg);
    c->cmsg_level = SOL_SOCKET; c->cmsg_type = SCM_RIGHTS; c->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(c), &dirfd, sizeof(dirfd));
    ssize_t n = sendmsg(control, &msg, MSG_DONTWAIT | MSG_NOSIGNAL);
    return n == sizeof(m) ? 0 : n < 0 ? -errno : -EIO;
}
/* Linux can deliver up to 253 SCM_RIGHTS fds. Parse and close every delivered
 * fd even on truncation or extra ancillary data; undisclosed fds are closed by
 * the kernel on MSG_CTRUNC. Only a single exact READY success can retain one. */
static int recv_ready_rcfd(int control)
{
    struct control_message m = {0};
    struct iovec iov = { &m, sizeof(m) };
    union { struct cmsghdr align; unsigned char bytes[CMSG_SPACE(253 * sizeof(int))]; } ancillary = {0};
    struct msghdr msg = { .msg_iov = &iov, .msg_iovlen = 1,
                         .msg_control = ancillary.bytes, .msg_controllen = sizeof(ancillary.bytes) };
    ssize_t n = recvmsg(control, &msg, MSG_DONTWAIT | MSG_CMSG_CLOEXEC);
    if (n < 0) return -errno;
    int retained = -1, bad = n != sizeof(m) || m.kind != CONTROL_READY || m.rc != 0 ||
                             (msg.msg_flags & (MSG_TRUNC | MSG_CTRUNC));
    unsigned rights = 0, count = 0;
    size_t offset = 0, total = msg.msg_controllen;
    if (total > sizeof(ancillary.bytes)) { total = sizeof(ancillary.bytes); bad = 1; }
    while (offset < total) {
        struct cmsghdr c;
        size_t left = total - offset;
        if (left < sizeof(c)) { bad = 1; break; }
        memcpy(&c, ancillary.bytes + offset, sizeof(c));
        if (c.cmsg_len < CMSG_LEN(0)) { bad = 1; break; }
        size_t available = c.cmsg_len > left ? left : c.cmsg_len;
        if (c.cmsg_len > left) bad = 1;
        if (c.cmsg_level == SOL_SOCKET && c.cmsg_type == SCM_RIGHTS) {
            size_t bytes = available - CMSG_LEN(0);
            ++rights;
            if (c.cmsg_len != CMSG_LEN(sizeof(int)) || bytes % sizeof(int)) bad = 1;
            for (size_t i = 0; i < bytes / sizeof(int); ++i) {
                int fd;
                memcpy(&fd, ancillary.bytes + offset + CMSG_LEN(0) + i * sizeof(int), sizeof(fd));
                ++count;
                if (fd < 0) bad = 1;
                else if (retained < 0) retained = fd;
                else { close(fd); bad = 1; }
            }
        } else bad = 1;
        if (c.cmsg_len > left) break;
        size_t step = CMSG_ALIGN(c.cmsg_len);
        if (step > left) { if (c.cmsg_len != left) bad = 1; break; }
        offset += step;
    }
    if (bad || rights != 1 || count != 1 || retained < 0) {
        if (retained >= 0) close(retained);
        return -EPROTO;
    }
    return retained;
}
/* Borrow dirfd and close the check-file on every path, including close errors. */
static int validate_stage_rcfd(int dirfd)
{
    struct stat dir, file;
    struct statfs fs;
    int fd, rc = 0, flags;
    if (fstat(dirfd, &dir) || fstatfs(dirfd, &fs)) return -errno;
    if (!S_ISDIR(dir.st_mode) || dir.st_uid != 0 || fs.f_type != TMPFS_MAGIC) return -ENODEV;
    flags = fcntl(dirfd, F_GETFL);
    if (flags < 0) return -errno;
    if ((flags & O_ACCMODE) != O_RDONLY || !(flags & O_DIRECTORY) || (flags & O_PATH)) return -EPERM;
    for (unsigned i = 0; !rc && i < STAGE_PAYLOAD_COUNT; ++i) {
        fd = openat(dirfd, stage_payload_names[i], O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
        if (fd < 0) return -errno;
        if (fstat(fd, &file)) rc = -errno;
        else if ((rc = stage_rc_stat(&file, !strcmp(stage_payload_names[i], "guard") ? 2 : 1)) == 0 && file.st_dev != dir.st_dev) rc = -EXDEV;
        if (close(fd) && !rc) rc = -errno;
    }
    return rc;
}
static int wait_ready_rcfd(int control, long long deadline)
{
    for (;;) {
        long long now = now_ms(), remaining = deadline - now;
        if (now <= 0) return -EIO;
        if (remaining <= 0) return -ETIMEDOUT;
        struct pollfd p = { control, POLLIN, 0 };
        int rc = poll(&p, 1, remaining > INT_MAX ? INT_MAX : (int)remaining);
        if (rc < 0 && errno == EINTR) continue;
        if (rc < 0) return -errno;
        if (!rc) return -ETIMEDOUT;
        if (p.revents & POLLIN) {
            int dirfd = recv_ready_rcfd(control);
            if (dirfd < 0) return dirfd;
            rc = stage_rc_deadline(deadline);
            if (!rc) rc = validate_stage_rcfd(dirfd);
            if (!rc) rc = stage_rc_deadline(deadline);
            if (rc) { close(dirfd); return rc; }
            return dirfd;
        }
        if (p.revents & (POLLHUP | POLLERR | POLLNVAL)) return -EPIPE;
    }
}
/* Consume dirfd on both success and failure. Never close fd 123 unless this
 * call owns it; dup3 failure leaves an unrelated existing fd 123 untouched. */
static int install_rcfd(int dirfd)
{
    int rc = 0, owned = dirfd == STAGE_RC_FD;
    if (dirfd < 0) return -EBADF;
    if (owned) {
        int flags = fcntl(dirfd, F_GETFD);
        if (flags < 0) rc = -errno;
        else if (fcntl(dirfd, F_SETFD, flags & ~FD_CLOEXEC)) rc = -errno;
    } else {
        if (dup3(dirfd, STAGE_RC_FD, 0) < 0) rc = -errno;
        else owned = 1;
        if (close(dirfd) && !rc) rc = -errno;
    }
    if (rc && owned) close(STAGE_RC_FD);
    return rc;
}

/* The six parameter names and values are the R55 kernel contract. All writes
 * happen in one child, never PID1 or the ring producer. A killed firmware call
 * can remain in D-state; only nonblocking reap/status checks are used here. */
static int qtee_decimal(const char *text, size_t len, int *value)
{
    size_t pos = 0;
    uint64_t number = 0;
    int negative;
    if (len && text[len - 1] == '\n') --len;
    if (!len) return -EINVAL;
    negative = text[0] == '-';
    if (negative) ++pos;
    if (pos == len || (len - pos > 1 && text[pos] == '0')) return -EINVAL;
    uint64_t limit = (uint64_t)INT_MAX + (unsigned)negative;
    for (; pos < len; ++pos) {
        if (text[pos] < '0' || text[pos] > '9') return -EINVAL;
        unsigned digit = (unsigned)(text[pos] - '0');
        if (number > (limit - digit) / 10) return -ERANGE;
        number = number * 10 + digit;
    }
    if (negative && !number) return -EINVAL;
    *value = negative ? (int)(-(int64_t)number) : (int)number;
    return 0;
}
static int qtee_boolean(const char *text, size_t len, int *value)
{
    if (len && text[len - 1] == '\n') --len;
    if (len != 1 || (text[0] != 'Y' && text[0] != 'N')) return -EINVAL;
    *value = text[0] == 'Y';
    return 0;
}
static struct qtee_report qtee_initial_report(void)
{
    struct qtee_report report;
    for (unsigned i = 0; i < QTEE_FIELDS; ++i) report.value[i] = -ENODATA;
    report.value[QTEE_PHASE] = QTEE_IDLE;
    report.value[QTEE_RC] = 0;
    return report;
}
static void qtee_publish(struct qtee_shared *shared, const struct qtee_report *report)
{
    atomic_fetch_add(&shared->sequence, 1);
    for (unsigned i = 0; i < QTEE_FIELDS; ++i) atomic_store(&shared->value[i], report->value[i]);
    atomic_fetch_add(&shared->sequence, 1);
}
static int qtee_snapshot(const struct qtee_shared *shared, struct qtee_report *report)
{
    for (unsigned tries = 0; tries < 4; ++tries) {
        unsigned sequence = atomic_load(&shared->sequence);
        if (sequence & 1) continue;
        for (unsigned i = 0; i < QTEE_FIELDS; ++i) report->value[i] = atomic_load(&shared->value[i]);
        if (sequence == atomic_load(&shared->sequence)) return 0;
    }
    return -EAGAIN;
}
/* Read at most 32 bytes in 16 calls. EINTR, permission errors and malformed
 * values fail closed. The deadline bounds progress, not a blocked syscall. */
static int qtee_read_value(const char *path, int boolean, int *value, long long deadline)
{
    char text[32];
    size_t used = 0;
    int rc = stage_rc_deadline(deadline), ended = 0;
    if (rc) return rc;
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return -errno;
    for (unsigned calls = 0; calls < 16; ++calls) {
        if ((rc = stage_rc_deadline(deadline))) break;
        if (used == sizeof(text)) { rc = -EOVERFLOW; break; }
        ssize_t n = read(fd, text + used, sizeof(text) - used);
        if (n < 0) { rc = -errno; break; }
        if (!n) { ended = 1; break; }
        if ((size_t)n > sizeof(text) - used) { rc = -EIO; break; }
        used += (size_t)n;
    }
    if (!rc && !ended) rc = -EIO;
    if (close(fd) && !rc) rc = -errno;
    if (!rc) rc = stage_rc_deadline(deadline);
    if (!rc) rc = boolean ? qtee_boolean(text, used, value) : qtee_decimal(text, used, value);
    return rc;
}
static int qtee_read_contract(struct qtee_report *report, long long deadline)
{
    static const struct { const char *path; unsigned field; int boolean; } parameters[] = {
        { QTEE_PARAM_ROOT "handoff_shmbridge_stage", QTEE_STAGE, 0 },
        { QTEE_PARAM_ROOT "handoff_shmbridge_rc", QTEE_KERNEL_RC, 0 },
        { QTEE_PARAM_ROOT "handoff_shmbridge_ready", QTEE_READY, 1 },
        { QTEE_PARAM_ROOT "handoff_shmbridge_activate", QTEE_ACTIVATE, 1 },
        { QTEE_PARAM_ROOT "handoff_shmbridge_attempted", QTEE_ATTEMPTED, 1 },
        { QTEE_PARAM_ROOT "handoff_shmbridge_mode", QTEE_MODE, 1 }
    };
    for (unsigned i = 0; i < sizeof(parameters) / sizeof(parameters[0]); ++i)
        report->value[parameters[i].field] = -ENODATA;
    int rc = 0;
    for (unsigned i = 0; i < sizeof(parameters) / sizeof(parameters[0]); ++i) {
        rc = qtee_read_value(parameters[i].path, parameters[i].boolean,
                             &report->value[parameters[i].field], deadline);
        if (rc) break;
    }
    if (!rc && (report->value[QTEE_STAGE] < 0 || report->value[QTEE_STAGE] > 10 ||
                report->value[QTEE_KERNEL_RC] > 0)) rc = -EPROTO;
    report->value[QTEE_PARAMS_RC] = rc;
    return rc;
}
static int qtee_inactive(const struct qtee_report *report)
{
    return report->value[QTEE_PARAMS_RC] == 0 && report->value[QTEE_STAGE] == 1 &&
           report->value[QTEE_KERNEL_RC] == -517 && report->value[QTEE_READY] == 0 &&
           report->value[QTEE_ACTIVATE] == 0 && report->value[QTEE_ATTEMPTED] == 0 &&
           report->value[QTEE_MODE] == 1;
}
static int qtee_success(const struct qtee_report *report)
{
    return report->value[QTEE_PARAMS_RC] == 0 && report->value[QTEE_STAGE] == 8 &&
           report->value[QTEE_KERNEL_RC] == 0 && report->value[QTEE_READY] == 1 &&
           report->value[QTEE_ACTIVATE] == 1 && report->value[QTEE_ATTEMPTED] == 1 &&
           report->value[QTEE_MODE] == 1 && report->value[QTEE_DRIVER_RC] == 1;
}
/* An exact returned count is not proof that the driver bound. Never retry a
 * write, including EINTR/short writes; close errors also prevent success. */
static int qtee_write_once(const char *path, const char *text, size_t len, long long deadline)
{
    int rc = stage_rc_deadline(deadline);
    if (rc) return rc;
    int fd = open(path, O_WRONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return -errno;
    rc = stage_rc_deadline(deadline);
    if (!rc) {
        ssize_t n = write(fd, text, len);
        if (n != (ssize_t)len) rc = n < 0 ? -errno : -EIO;
    }
    if (close(fd) && !rc) rc = -errno;
    if (!rc) rc = stage_rc_deadline(deadline);
    return rc;
}
static int qtee_driver_path_bound(const char *link, const char *target, long long deadline)
{
    char resolved[PATH_MAX];
    struct stat st;
    int rc = stage_rc_deadline(deadline);
    if (rc) return rc;
    if (lstat(link, &st)) return errno == ENOENT ? 0 : -errno;
    if (!S_ISLNK(st.st_mode)) return -EPROTO;
    if (!realpath(link, resolved)) return -errno;
    if (strcmp(resolved, target)) return -EXDEV;
    if (stat(resolved, &st)) return -errno;
    if (!S_ISDIR(st.st_mode)) return -ENOTDIR;
    rc = stage_rc_deadline(deadline);
    return rc ? rc : 1;
}
static int qtee_driver_bound(long long deadline)
{
    return qtee_driver_path_bound(QTEE_DRIVER_LINK, QTEE_DRIVER_TARGET, deadline);
}
static int qtee_worker(struct qtee_shared *shared, long long deadline)
{
    struct qtee_report report = qtee_initial_report();
    int rc;
    report.value[QTEE_PHASE] = QTEE_VALIDATE;
    qtee_publish(shared, &report);
    rc = qtee_read_contract(&report, deadline);
    if (!rc && !qtee_inactive(&report)) rc = -EPROTO;
    if (rc) goto done;
    /* The SCM v1.1 core can fail after publishing its cached pointer. */
    rc = qtee_driver_path_bound("/sys/bus/platform/devices/firmware:qcom_scm/driver",
                                 "/sys/bus/platform/drivers/qcom_scm", deadline);
    if (rc != 1) { if (!rc) rc = -ENODEV; goto done; }
    rc = 0;
    report.value[QTEE_PHASE] = QTEE_ACTIVATE_WRITE;
    qtee_publish(shared, &report);
    rc = qtee_write_once(QTEE_PARAM_ROOT "handoff_shmbridge_activate", "1", 1, deadline);
    if (rc) goto done;
    report.value[QTEE_PHASE] = QTEE_PROBE_WRITE;
    qtee_publish(shared, &report);
    rc = qtee_write_once("/sys/bus/platform/drivers_probe", QTEE_DEVICE, sizeof(QTEE_DEVICE) - 1, deadline);
    report.value[QTEE_PROBE_RC] = rc;
    if (rc) {
        /* Preserve the write error, but cache any immediately readable result. */
        if (!stage_rc_deadline(deadline)) {
            (void)qtee_read_contract(&report, deadline);
            report.value[QTEE_DRIVER_RC] = qtee_driver_bound(deadline);
        }
        goto done;
    }
    report.value[QTEE_PHASE] = QTEE_POLL;
    qtee_publish(shared, &report);
    for (unsigned polls = 0; polls < 128; ++polls) {
        rc = qtee_read_contract(&report, deadline);
        if (rc) goto done;
        report.value[QTEE_DRIVER_RC] = qtee_driver_bound(deadline);
        if (report.value[QTEE_DRIVER_RC] < 0) { rc = report.value[QTEE_DRIVER_RC]; goto done; }
        qtee_publish(shared, &report);
        if (qtee_success(&report)) { rc = stage_rc_deadline(deadline); goto done; }
        if (report.value[QTEE_STAGE] == 9 || report.value[QTEE_STAGE] == 10) {
            rc = report.value[QTEE_KERNEL_RC] ? report.value[QTEE_KERNEL_RC] : -EIO;
            goto done;
        }
        if ((rc = stage_rc_deadline(deadline))) goto done;
        nap_ms(100);
    }
    rc = -ETIMEDOUT;
done:
    report.value[QTEE_RC] = rc;
    report.value[QTEE_PHASE] = rc ? QTEE_FAILED : QTEE_DONE;
    qtee_publish(shared, &report);
    return rc;
}

enum { QG_NO_MARKER = 1, QG_NO_SECOND = 2, QG_EARLY = 4, QG_WRITER = 8,
       QG_SYNC = 16, QG_DROPS = 32, QG_RAM = 64, QG_INTENT = 128,
       QG_BUDGET = 256, QG_CLOCK = 512 };
static unsigned qtee_gate(const struct shared_state *s, int marker, uint64_t ticket, long long now)
{
    unsigned gate = 0;
    uint64_t durable = atomic_load_explicit(&s->durable_cursor, memory_order_acquire);
    if (!marker) gate |= QG_NO_MARKER;
    if (!(atomic_load(&s->milestones) & MILESTONE_SECOND_STAGE)) gate |= QG_NO_SECOND;
    if (now < QTEE_MIN_UPTIME_MS) gate |= QG_EARLY;
    if (now <= 0) gate |= QG_CLOCK;
    if (atomic_load(&s->writer_phase) != WRITER_OPEN || atomic_load(&s->writer_rc)) gate |= QG_WRITER;
    if (!durable || !atomic_load(&s->last_sync_ms) || atomic_load(&s->dir_sync_rc) ||
        !(atomic_load(&s->milestones) & MILESTONE_METADATA) ||
        !(atomic_load(&s->milestones) & MILESTONE_SYNCED)) gate |= QG_SYNC;
    if (atomic_load(&s->disk_drops)) gate |= QG_DROPS;
    /* A later RAM wrap does not undo an acknowledged, loss-free intent. */
    if ((!ticket || durable < ticket) && atomic_load(&s->ring.head) > RAM_CAP) gate |= QG_RAM;
    if (ticket && durable < ticket) gate |= QG_INTENT;
    if (now > s->deadline - QTEE_WORKER_MS) gate |= QG_BUDGET;
    return gate;
}
struct qtee_watch {
    int marker, attempted, killed, last_snapshot_rc, last_wait_rc, have_report;
    unsigned last_gate;
    pid_t pid;
    uint64_t ticket;
    long long deadline;
    struct qtee_report last_report;
};
static void qtee_log_report(struct shared_state *s, struct qtee_watch *watch)
{
    struct qtee_report report;
    int rc = qtee_snapshot(&s->qtee, &report);
    if (rc) {
        if (rc != watch->last_snapshot_rc) record_line(s, "QTEE_STATUS_UNAVAILABLE rc=%d", rc);
        watch->last_snapshot_rc = rc;
        return;
    }
    watch->last_snapshot_rc = 0;
    if (watch->have_report && !memcmp(&report, &watch->last_report, sizeof(report))) return;
    record_line(s, "QTEE_STATUS phase=%d rc=%d params_rc=%d stage=%d kernel_rc=%d ready=%d activate=%d attempted=%d mode=%d driver_bound_rc=%d probe_rc=%d",
                report.value[QTEE_PHASE], report.value[QTEE_RC], report.value[QTEE_PARAMS_RC],
                report.value[QTEE_STAGE], report.value[QTEE_KERNEL_RC], report.value[QTEE_READY],
                report.value[QTEE_ACTIVATE], report.value[QTEE_ATTEMPTED], report.value[QTEE_MODE],
                report.value[QTEE_DRIVER_RC], report.value[QTEE_PROBE_RC]);
    watch->last_report = report;
    watch->have_report = 1;
}
static void qtee_cancel(struct shared_state *s, struct qtee_watch *watch, const char *reason)
{
    if (watch->pid <= 0 || watch->killed) return;
    watch->killed = 1;
    int status = 0, kill_rc = kill(watch->pid, SIGKILL) ? -errno : 0;
    pid_t reaped = waitpid(watch->pid, &status, WNOHANG);
    int wait_rc = reaped < 0 ? -errno : 0;
    record_line(s, "QTEE_WORKER_CANCEL reason=%s pid=%ld kill_rc=%d wait_rc=%d pending=%d status=%d firmware_may_outlive_kill=1 repeat=0",
                reason, (long)watch->pid, kill_rc, wait_rc,
                reaped == 0 || (reaped < 0 && wait_rc != -ECHILD), status);
    if (reaped == watch->pid || wait_rc == -ECHILD) watch->pid = -1;
}
static void qtee_step(struct shared_state *s, struct qtee_watch *watch, int control, int kfd)
{
    long long now = now_ms();
    if (watch->pid > 0) {
        int status = 0;
        pid_t reaped = waitpid(watch->pid, &status, WNOHANG);
        if (reaped == watch->pid) {
            record_line(s, "QTEE_WORKER_EXIT pid=%ld status=%d killed=%d repeat=0", (long)watch->pid, status, watch->killed);
            watch->pid = -1;
        } else if (reaped < 0 && errno != EINTR) {
            int rc = -errno;
            if (rc != watch->last_wait_rc)
                record_line(s, "QTEE_WORKER_WAIT_ERROR pid=%ld rc=%d repeat=0", (long)watch->pid, rc);
            watch->last_wait_rc = rc;
            if (rc == -ECHILD) watch->pid = -1;
        }
        if (watch->pid > 0 && (now <= 0 || now >= watch->deadline)) qtee_cancel(s, watch, "deadline");
    }
    if (watch->attempted) { qtee_log_report(s, watch); return; }
    unsigned gate = qtee_gate(s, watch->marker, watch->ticket, now);
    if (gate != watch->last_gate) {
        record_line(s, "QTEE_GATE mask=0x%x no_trigger=%d second_stage=%d too_early=%d writer_open=%d sync_missing=%d drops=%llu ram_evicted=%d ticket=%llu durable=%llu intent_pending=%d",
                    gate, !!(gate & QG_NO_MARKER), !(gate & QG_NO_SECOND), !!(gate & QG_EARLY),
                    !(gate & QG_WRITER), !!(gate & QG_SYNC), (unsigned long long)atomic_load(&s->disk_drops),
                    !!(gate & QG_RAM), (unsigned long long)watch->ticket,
                    (unsigned long long)atomic_load(&s->durable_cursor), !!(gate & QG_INTENT));
        watch->last_gate = gate;
    }
    if (gate) return;
    if (!watch->ticket) {
        uint64_t before = atomic_load(&s->ring.head);
        record_line(s, "QTEE_ACTIVATE_INTENT action=handoff_shmbridge_activate_then_probe once=1 durable_ack_required=1");
        watch->ticket = atomic_load(&s->ring.head);
        if (watch->ticket <= before) { watch->attempted = 1; record_line(s, "QTEE_INTENT_FAILED repeat=0"); }
        return;
    }
    /* The attempt latch is set even when fork fails; this experiment never retries. */
    watch->attempted = 1;
    watch->deadline = now + QTEE_WORKER_MS;
    watch->pid = fork();
    if (!watch->pid) {
        if (control >= 0) close(control);
        if (kfd >= 0) close(kfd);
        int rc = qtee_worker(&s->qtee, watch->deadline);
        _exit(rc ? 1 : 0);
    }
    if (watch->pid < 0) record_line(s, "QTEE_WORKER_FORK_FAILED rc=%d repeat=0", -errno);
    else record_line(s, "QTEE_WORKER_START pid=%ld deadline_ms=%lld ticket=%llu durable=%llu drops=%llu",
                     (long)watch->pid, watch->deadline, (unsigned long long)watch->ticket,
                     (unsigned long long)atomic_load(&s->durable_cursor),
                     (unsigned long long)atomic_load(&s->disk_drops));
}

/* The only credential mutation is in the collector before READY/policy load.
 * Kernel groups.c:set_current_groups changes only group_info, preserving every
 * primary/fs ID. Also verify those IDs directly; never query with setfs[ug]id.
 * Native tests inject this boundary and must not change the test process groups.
 * get* / setgroups follow libc return/errno conventions; read_status returns
 * a byte count or negative errno and need not supply a trailing NUL. */
struct credential_io {
    int (*getgroups)(int, gid_t *);
    int (*setgroups)(size_t, const gid_t *);
    int (*getresuid)(uid_t *, uid_t *, uid_t *);
    int (*getresgid)(gid_t *, gid_t *, gid_t *);
    int (*read_status)(char *, size_t);
};
struct credential_identity { uid_t uid[4]; gid_t gid[4]; }; /* real, effective, saved, fs */
struct credential_report {
    int step, rc, before_count, after_count, setgroups_called, groups_verified, identity_verified;
    struct credential_identity before, after;
};
enum { CREDENTIAL_IDENTITY_BEFORE = 1, CREDENTIAL_GROUPS_BEFORE, CREDENTIAL_APPEND,
       CREDENTIAL_SETGROUPS, CREDENTIAL_GROUPS_AFTER, CREDENTIAL_VERIFY_GROUPS,
       CREDENTIAL_IDENTITY_AFTER, CREDENTIAL_VERIFY_IDENTITY, CREDENTIAL_DONE };
static int credential_read_status(char *text, size_t cap)
{
    return read_text("/proc/self/status", text, cap);
}
static const struct credential_io credential_syscalls = {
    getgroups, setgroups, getresuid, getresgid, credential_read_status
};
static int credential_error(void) { return errno > 0 ? -errno : -EIO; }
static int credential_parse_ids(const char *text, uint64_t ids[4], uint64_t limit)
{
    for (unsigned i = 0; i < 4; ++i) {
        while (*text == ' ' || *text == '\t') ++text;
        if (*text < '0' || *text > '9') return -EPROTO;
        uint64_t value = 0;
        do {
            unsigned digit = (unsigned)(*text++ - '0');
            if (digit > limit || value > (limit - digit) / 10) return -ERANGE;
            value = value * 10 + digit;
        } while (*text >= '0' && *text <= '9');
        ids[i] = value;
        if (i < 3 && *text != ' ' && *text != '\t') return -EPROTO;
    }
    while (*text == ' ' || *text == '\t') ++text;
    return *text ? -EPROTO : 0;
}
static int credential_identity_read(const struct credential_io *io, struct credential_identity *ids)
{
    char text[CREDENTIAL_STATUS_CAP], *save = NULL;
    uint64_t uid[4], gid[4];
    int have_uid = 0, have_gid = 0;
    if (io->getresuid(&ids->uid[0], &ids->uid[1], &ids->uid[2])) return credential_error();
    if (io->getresgid(&ids->gid[0], &ids->gid[1], &ids->gid[2])) return credential_error();
    int n = io->read_status(text, sizeof(text));
    if (n < 0) return n;
    if (!n || (size_t)n >= sizeof(text)) return -EOVERFLOW;
    if (memchr(text, 0, (size_t)n) || text[n - 1] != '\n') return -EPROTO;
    text[n] = 0;
    for (char *line = strtok_r(text, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        int rc = 0;
        if (!strncmp(line, "Uid:", 4)) {
            if (have_uid++) return -EPROTO;
            rc = credential_parse_ids(line + 4, uid, (uint64_t)((uid_t)-1));
        } else if (!strncmp(line, "Gid:", 4)) {
            if (have_gid++) return -EPROTO;
            rc = credential_parse_ids(line + 4, gid, (uint64_t)((gid_t)-1));
        }
        if (rc) return rc;
    }
    if (have_uid != 1 || have_gid != 1) return -EPROTO;
    for (unsigned i = 0; i < 3; ++i)
        if (uid[i] != ids->uid[i] || gid[i] != ids->gid[i]) return -ESTALE;
    ids->uid[3] = (uid_t)uid[3]; ids->gid[3] = (gid_t)gid[3];
    return 0;
}
static void credential_sort_groups(gid_t *groups, int count)
{
    for (int i = 1; i < count; ++i) {
        gid_t value = groups[i];
        int j = i;
        while (j && groups[j - 1] > value) { groups[j] = groups[j - 1]; --j; }
        groups[j] = value;
    }
}
static int credential_getgroups(const struct credential_io *io, gid_t groups[CREDENTIAL_GROUP_CAP])
{
    int n = io->getgroups(CREDENTIAL_GROUP_CAP, groups);
    if (n < 0) return credential_error();
    return n > CREDENTIAL_GROUP_CAP ? -EOVERFLOW : n;
}
static int credential_has_group(const struct credential_io *io, gid_t group, int *group_count)
{
    gid_t groups[CREDENTIAL_GROUP_CAP];
    int n = credential_getgroups(io, groups);
    *group_count = n < 0 ? -1 : n;
    if (n < 0) return n;
    for (int i = 0; i < n; ++i) if (groups[i] == group) return 0;
    return -EACCES;
}
static int credential_seed(const struct credential_io *io, struct credential_report *report)
{
    gid_t expected[CREDENTIAL_GROUP_CAP], actual[CREDENTIAL_GROUP_CAP];
    int rc, count, present = 0;
    memset(report, 0, sizeof(*report));
    report->before_count = report->after_count = -1;
    memset(&report->before, 0xff, sizeof(report->before));
    memset(&report->after, 0xff, sizeof(report->after));
    report->step = CREDENTIAL_IDENTITY_BEFORE;
    if ((rc = credential_identity_read(io, &report->before))) goto done;
    report->step = CREDENTIAL_GROUPS_BEFORE;
    count = credential_getgroups(io, expected);
    if (count < 0) { rc = count; goto done; }
    report->before_count = count;
    for (int i = 0; i < count; ++i) if (expected[i] == SMCI_DEVICE_GID) present = 1;
    if (!present) {
        report->step = CREDENTIAL_APPEND;
        if (count == CREDENTIAL_GROUP_CAP) { rc = -E2BIG; goto done; }
        expected[count++] = SMCI_DEVICE_GID;
        report->step = CREDENTIAL_SETGROUPS; report->setgroups_called = 1;
        if (io->setgroups((size_t)count, expected)) { rc = credential_error(); goto done; }
    }
    report->step = CREDENTIAL_GROUPS_AFTER;
    int after_count = credential_getgroups(io, actual);
    if (after_count < 0) { rc = after_count; goto done; }
    report->after_count = after_count;
    report->step = CREDENTIAL_VERIFY_GROUPS;
    credential_sort_groups(expected, count); credential_sort_groups(actual, after_count);
    if (after_count != count || memcmp(expected, actual, (size_t)count * sizeof(*expected))) {
        rc = -EPROTO; goto done;
    }
    report->groups_verified = 1;
    report->step = CREDENTIAL_IDENTITY_AFTER;
    if ((rc = credential_identity_read(io, &report->after))) goto done;
    report->step = CREDENTIAL_VERIFY_IDENTITY;
    for (unsigned i = 0; i < 4; ++i)
        if (report->before.uid[i] != report->after.uid[i] || report->before.gid[i] != report->after.gid[i]) {
            rc = -EPERM; goto done;
        }
    report->identity_verified = 1; report->step = CREDENTIAL_DONE; rc = 0;
done:
    report->rc = rc;
    return rc;
}

/* Local, fixed-width copy of the native smcinvoke UAPI. REGISTERLEGACY uses
 * only the UID/time map below: no opaque credential, callback/server, TA or key call. */
struct smci_req {
    uint32_t op, counts;
    int32_t result;
    uint32_t argsize;
    uint64_t args;
};
union smci_arg {
    struct { uint64_t addr, size; } b;
    struct { int64_t fd; int32_t cb_server_fd, reserved; } o;
};
#define SMCI_IOCTL _IOWR(0x98, 1, struct smci_req)
_Static_assert(sizeof(struct smci_req) == 24 && offsetof(struct smci_req, args) == 16 &&
               sizeof(union smci_arg) == 16 && SMCI_IOCTL == 0xc0189801UL, "SMCI native ABI");
/* Injectable syscall boundary for native failure checks; production uses only
 * the fixed paths below. All callbacks run in the SMCI child, never PID1. */
struct smci_io {
    long long (*now)(void);
    int (*open)(const char *, int);
    ssize_t (*read)(int, void *, size_t);
    int (*close)(int);
    int (*fstat)(int, struct stat *);
    int (*fd_flags)(int);
    int (*invoke)(int, unsigned long, void *);
    int (*driver_bound)(long long);
    uid_t (*getuid)(void);
    uid_t (*geteuid)(void);
    int (*clock_gettime)(clockid_t, struct timespec *);
    void (*sleep_ms)(unsigned);
};
static int smci_open(const char *path, int flags) { return open(path, flags); }
static int smci_fd_flags(int fd) { return fcntl(fd, F_GETFD); }
static int smci_invoke(int fd, unsigned long command, void *request) { return ioctl(fd, command, request); }
static int smci_driver_bound(long long deadline)
{
    return qtee_driver_path_bound(SMCI_DRIVER_LINK, SMCI_DRIVER_TARGET, deadline);
}
static const struct smci_io smci_syscalls = {
    now_ms, smci_open, read, close, fstat, smci_fd_flags, smci_invoke, smci_driver_bound,
    getuid, geteuid, clock_gettime, nap_ms
};
static int smci_error(void) { return errno > 0 ? -errno : -EIO; }
static int smci_deadline(const struct smci_io *io, long long deadline)
{
    long long now = io->now();
    return now <= 0 ? -EIO : now >= deadline ? -ETIMEDOUT : 0;
}
/* Canonical unsigned decimal, optional one trailing LF, with exact overflow
 * checks including UINT64_MAX. Do not pass raw firmware status through atoi. */
static int smci_unsigned(const char *text, size_t len, uint64_t limit, uint64_t *value)
{
    uint64_t number = 0;
    if (len && text[len - 1] == '\n') --len;
    if (!len || (len > 1 && text[0] == '0')) return -EINVAL;
    for (size_t i = 0; i < len; ++i) {
        if (text[i] < '0' || text[i] > '9') return -EINVAL;
        unsigned digit = (unsigned)(text[i] - '0');
        if (digit > limit || number > (limit - digit) / 10) return -ERANGE;
        number = number * 10 + digit;
    }
    *value = number;
    return 0;
}
static int smci_read_text(const struct smci_io *io, const char *path, char *text,
                          size_t cap, size_t *length, long long deadline)
{
    size_t used = 0;
    int rc = smci_deadline(io, deadline), ended = 0;
    if (rc) return rc;
    int fd = io->open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return smci_error();
    for (unsigned calls = 0; calls < 16; ++calls) {
        if ((rc = smci_deadline(io, deadline))) break;
        if (used == cap) { rc = -EOVERFLOW; break; }
        ssize_t n = io->read(fd, text + used, cap - used);
        if (n < 0) { rc = smci_error(); break; }
        if (!n) { ended = 1; break; }
        if ((size_t)n > cap - used) { rc = -EIO; break; }
        used += (size_t)n;
    }
    if (!rc && !ended) rc = -EIO;
    if (io->close(fd) && !rc) rc = smci_error();
    if (!rc) rc = smci_deadline(io, deadline);
    if (!rc) *length = used;
    return rc;
}
static struct smci_report smci_initial_report(void)
{
    struct smci_report report;
    memset(&report, 0, sizeof(report));
    for (unsigned i = 0; i < SMCI_FIELDS; ++i) report.value[i] = -ENODATA;
    report.raw_response = UINT64_MAX;
    report.value[SMCI_PHASE] = SMCI_IDLE;
    report.value[SMCI_RC] = report.value[SMCI_IOCTL_CALLED] = 0;
    report.value[SMCI_OUTPUT_FD] = -1;
    report.value[SMCI_OUTPUT_VALID] = report.value[SMCI_RESPONSE_COMPLETE] = 0;
    report.value[SMCI_OBJECT_OBTAINED] = 0;
    report.value[SMCI_PAYLOAD_LENGTH] = 0;
    report.value[SMCI_ADMISSION_STEP] = SMCI_ADMIT_NONE;
    report.value[SMCI_OUTPUT_OWNED] = report.value[SMCI_STATUS_STABLE] = 0;
    report.value[SMCI_STATUS_PENDING] = 1;
    report.value[SMCI_NEEDS_OPEN_INTENT] = report.value[SMCI_NEEDS_APP_INTENT] = 0;
    report.value[SMCI_NEEDS_KEYMASTER_INTENT] = report.value[SMCI_NEEDS_VERSION_INTENT] = 0;
    report.value[SMCI_KVERSION_SIZE] = report.value[SMCI_USER_RESPONSE_SIZE] = 0;
    report.value[SMCI_KVERSION_STATUS] = report.value[SMCI_USER_COMMAND_STATUS] = -EINPROGRESS;
    for (unsigned i = 0; i < 4; ++i)
        report.value[SMCI_KVERSION_WORD0 + i] = report.value[SMCI_USER_WORD0 + i] = UINT32_MAX;
    report.value[SMCI_KVERSION_VALID] = report.value[SMCI_VERSION_PARSED] = 0;
    report.value[SMCI_VERSION_VALID] = report.value[SMCI_OBJECT_SUCCESS] = report.value[SMCI_COPYOUTS_COMPLETE] = 0;
    return report;
}
static void smci_publish(struct smci_shared *shared, const struct smci_report *report)
{
    atomic_fetch_add(&shared->sequence, 1);
    for (unsigned i = 0; i < SMCI_FIELDS; ++i) atomic_store(&shared->value[i], report->value[i]);
    atomic_store(&shared->raw_response, report->raw_response);
    for (unsigned i = 0; i < SMCI_PAYLOAD_CAP; ++i) atomic_store(&shared->payload[i], report->payload[i]);
    atomic_fetch_add(&shared->sequence, 1);
}
/* Admission evidence survives cleanup and the terminal phase assignment. */
static void smci_admission_step(struct smci_shared *shared, struct smci_report *report, int step)
{
    report->value[SMCI_ADMISSION_STEP] = step;
    report->value[SMCI_ADMISSION_RC] = step == SMCI_ADMIT_OK ? 0 : -EINPROGRESS;
    smci_publish(shared, report);
}
static int smci_snapshot(const struct smci_shared *shared, struct smci_report *report)
{
    memset(report, 0, sizeof(*report));
    for (unsigned tries = 0; tries < 4; ++tries) {
        unsigned sequence = atomic_load(&shared->sequence);
        if (sequence & 1) continue;
        for (unsigned i = 0; i < SMCI_FIELDS; ++i) report->value[i] = atomic_load(&shared->value[i]);
        report->raw_response = atomic_load(&shared->raw_response);
        for (unsigned i = 0; i < SMCI_PAYLOAD_CAP; ++i) report->payload[i] = atomic_load(&shared->payload[i]);
        if (sequence == atomic_load(&shared->sequence)) return 0;
    }
    return -EAGAIN;
}
/* All five roles share the once knob and eleven common per-slot status suffixes. */
static int smci_read_contract_slot(const struct smci_io *io, struct smci_report *report,
                                   unsigned slot, long long deadline)
{
    enum { BOOLEAN, SIGNED, UNSIGNED, RAW64 };
    static const struct { const char *suffix; unsigned field, type; } parameters[] = {
        { "once", SMCI_ONCE, BOOLEAN },
        { "stage", SMCI_STAGE, UNSIGNED },
        { "host_rc", SMCI_HOST_RC, SIGNED },
        { "object_result", SMCI_OBJECT_RESULT, SIGNED },
        { "raw_response", SMCI_FIELDS, RAW64 },
        { "data", SMCI_DATA, UNSIGNED },
        { "attempted", SMCI_ATTEMPTED, UNSIGNED },
        { "quarantined", SMCI_QUARANTINED, UNSIGNED },
        { "ioctl_rc", SMCI_KERNEL_IOCTL_RC, SIGNED },
        { "retained_shm", SMCI_RETAINED_SHM, UNSIGNED },
        { "retained_objects", SMCI_RETAINED_OBJECTS, UNSIGNED },
        { "release_skipped", SMCI_RELEASE_SKIPPED, UNSIGNED },
        { "response_size", SMCI_KVERSION_SIZE, UNSIGNED },
        { "command_status", SMCI_KVERSION_STATUS, SIGNED },
        { "word0", SMCI_KVERSION_WORD0, UNSIGNED },
        { "word1", SMCI_KVERSION_WORD1, UNSIGNED },
        { "word2", SMCI_KVERSION_WORD2, UNSIGNED },
        { "word3", SMCI_KVERSION_WORD3, UNSIGNED },
        { "valid", SMCI_KVERSION_VALID, UNSIGNED }
    };
    for (unsigned field = SMCI_ONCE; field <= SMCI_RELEASE_SKIPPED; ++field) report->value[field] = -ENODATA;
    report->raw_response = UINT64_MAX;
    report->value[SMCI_STATUS_STABLE] = 0;
    static const char *const roles[SMCI_SLOT_COUNT] = { "probe", "open", "app", "km", "version" };
    int rc = slot >= SMCI_SLOT_COUNT ? -EINVAL : 0;
    if (slot == 4) {
        report->value[SMCI_KVERSION_SIZE] = 0; report->value[SMCI_KVERSION_STATUS] = -EINPROGRESS;
        for (unsigned i = 0; i < 4; ++i) report->value[SMCI_KVERSION_WORD0 + i] = UINT32_MAX;
        report->value[SMCI_KVERSION_VALID] = 0;
    }
    unsigned count = slot == 4 ? sizeof(parameters) / sizeof(parameters[0]) : 12;
    for (unsigned i = 0; !rc && i < count; ++i) {
        char path[160], text[32]; size_t length = 0;
        int signed_value = 0; uint64_t unsigned_value = 0;
        int n = snprintf(path, sizeof(path), SMCI_PARAM_ROOT "handoff_%s_%s",
                         i ? roles[slot] : "probe", parameters[i].suffix);
        if (n < 0 || (size_t)n >= sizeof(path)) { rc = -EOVERFLOW; break; }
        rc = smci_read_text(io, path, text, sizeof(text), &length, deadline);
        if (rc) break;
        if (parameters[i].type == BOOLEAN || parameters[i].type == SIGNED) {
            rc = parameters[i].type == BOOLEAN ? qtee_boolean(text, length, &signed_value) :
                                                 qtee_decimal(text, length, &signed_value);
            if (!rc) report->value[parameters[i].field] = signed_value;
        } else {
            rc = smci_unsigned(text, length, parameters[i].type == RAW64 ? UINT64_MAX : UINT32_MAX, &unsigned_value);
            if (!rc && parameters[i].type == RAW64) report->raw_response = unsigned_value;
            else if (!rc) report->value[parameters[i].field] = (int64_t)unsigned_value;
        }
    }
    if (!rc && (report->value[SMCI_STAGE] > 5 || report->value[SMCI_ATTEMPTED] > 1 ||
                report->value[SMCI_QUARANTINED] > 1 || report->value[SMCI_RETAINED_OBJECTS] > 1 ||
                report->value[SMCI_RELEASE_SKIPPED] > 1 ||
                (report->value[SMCI_RETAINED_SHM] != 0 && report->value[SMCI_RETAINED_SHM] != 2))) rc = -EPROTO;
    if (!rc && slot == 4 && report->value[SMCI_KVERSION_VALID] > 1) rc = -EPROTO;
    report->value[SMCI_PARAMS_RC] = rc;
    return rc;
}
static int smci_read_contract(const struct smci_io *io, struct smci_report *report, long long deadline)
{
    return smci_read_contract_slot(io, report, 0, deadline);
}
static int smci_read_open_contract(const struct smci_io *io, struct smci_report *report, long long deadline)
{
    return smci_read_contract_slot(io, report, 1, deadline);
}
static int smci_read_app_contract(const struct smci_io *io, struct smci_report *report, long long deadline)
{
    return smci_read_contract_slot(io, report, 2, deadline);
}
static int smci_contract_equal(const struct smci_report *a, const struct smci_report *b)
{
    if (a->value[SMCI_PARAMS_RC] || b->value[SMCI_PARAMS_RC] || a->raw_response != b->raw_response) return 0;
    for (unsigned field = SMCI_ONCE; field <= SMCI_RELEASE_SKIPPED; ++field)
        if (a->value[field] != b->value[field]) return 0;
    for (unsigned field = SMCI_KVERSION_SIZE; field <= SMCI_KVERSION_VALID; ++field)
        if (a->value[field] != b->value[field]) return 0;
    return 1;
}
static int smci_inactive(const struct smci_report *r)
{
    return r->value[SMCI_PARAMS_RC] == 0 && r->value[SMCI_ONCE] == 1 &&
           r->value[SMCI_STAGE] == 0 && r->value[SMCI_HOST_RC] == -EINPROGRESS &&
           r->value[SMCI_OBJECT_RESULT] == -EINPROGRESS && r->raw_response == UINT64_MAX &&
           r->value[SMCI_DATA] == UINT32_MAX && r->value[SMCI_ATTEMPTED] == 0 &&
           r->value[SMCI_QUARANTINED] == 0 && r->value[SMCI_KERNEL_IOCTL_RC] == -EINPROGRESS &&
           r->value[SMCI_RETAINED_SHM] == 0 && r->value[SMCI_RETAINED_OBJECTS] == 0 &&
           r->value[SMCI_RELEASE_SKIPPED] == 0;
}
static int smci_device_number(const char *text, size_t len, dev_t *device)
{
    if (len && text[len - 1] == '\n') --len;
    if (memchr(text, '\n', len)) return -EINVAL;
    size_t split = 0;
    while (split < len && text[split] != ':') ++split;
    if (!split || split == len) return -EINVAL;
    uint64_t maj = 0, min = 0;
    int rc = smci_unsigned(text, split, UINT32_MAX, &maj);
    if (!rc) rc = smci_unsigned(text + split + 1, len - split - 1, UINT32_MAX, &min);
    if (rc) return rc;
    if (!maj) return -EINVAL;
    dev_t parsed = makedev((unsigned)maj, (unsigned)min);
    if (major(parsed) != maj || minor(parsed) != min) return -EOVERFLOW;
    *device = parsed;
    return 0;
}
/* Major type zero, shortest width, network byte order. Caller reserves nine bytes. */
static size_t smci_cbor_uint(unsigned char *out, uint64_t value)
{
    if (value < 24) { out[0] = (unsigned char)value; return 1; }
    unsigned bytes = value <= UINT8_MAX ? 1 : value <= UINT16_MAX ? 2 : value <= UINT32_MAX ? 4 : 8;
    out[0] = bytes == 1 ? 0x18 : bytes == 2 ? 0x19 : bytes == 4 ? 0x1a : 0x1b;
    for (unsigned i = 0; i < bytes; ++i) out[i + 1] = (unsigned char)(value >> (8 * (bytes - i - 1)));
    return 1 + bytes;
}
static int smci_request(const struct smci_io *io, struct smci_req *request,
                        union smci_arg args[2], struct smci_report *report)
{
    int rc = 0;
    memset(request, 0, sizeof(*request)); memset(args, 0, 2 * sizeof(*args));
    memset(report->payload, 0, sizeof(report->payload));
    report->value[SMCI_PAYLOAD_LENGTH] = 0; report->value[SMCI_TIME_MS] = -ENODATA;
    args[1].o.fd = -1; args[1].o.cb_server_fd = -1;
    request->op = 1; request->counts = 0x1001; request->result = -EINPROGRESS;
    request->argsize = sizeof(*args); request->args = (uint64_t)(uintptr_t)args;
    uid_t uid = io->getuid(), euid = io->geteuid();
    report->value[SMCI_REAL_UID] = uid; report->value[SMCI_EFFECTIVE_UID] = euid;
    if (uid != 0 || euid != 0) { rc = -EPERM; goto done; }
    struct timespec time;
    errno = 0;
    if (io->clock_gettime(CLOCK_REALTIME, &time)) { rc = smci_error(); goto done; }
    if (time.tv_sec < 0 || time.tv_nsec < 0 || time.tv_nsec >= 1000000000L) { rc = -ERANGE; goto done; }
    uint64_t seconds = (uint64_t)time.tv_sec, fraction = (uint64_t)time.tv_nsec / 1000000U;
    if (seconds > ((uint64_t)INT64_MAX - fraction) / 1000U) { rc = -EOVERFLOW; goto done; }
    uint64_t epoch_ms = seconds * 1000U + fraction;
    /* Definite canonical map {1: getuid(), 6: CLOCK_REALTIME epoch_ms}.
     * Real time may be near 1970: validity does not establish wall-clock trust. */
    size_t length = 0;
    report->payload[length++] = 0xa2;
    report->payload[length++] = 0x01;
    length += smci_cbor_uint(report->payload + length, uid);
    report->payload[length++] = 0x06;
    length += smci_cbor_uint(report->payload + length, epoch_ms);
    if (length < 5 || length > 13 || length > sizeof(report->payload)) { rc = -EOVERFLOW; goto done; }
    report->value[SMCI_TIME_MS] = (int64_t)epoch_ms;
    report->value[SMCI_PAYLOAD_LENGTH] = (int64_t)length;
    args[0].b.addr = (uint64_t)(uintptr_t)report->payload; args[0].b.size = length;
done:
    report->value[SMCI_REQUEST_RC] = rc;
    return rc;
}
static int smci_response_complete(const struct smci_report *r)
{
    return r->value[SMCI_PARAMS_RC] == 0 && r->value[SMCI_ONCE] == 1 &&
           r->value[SMCI_STAGE] == 3 && r->value[SMCI_HOST_RC] == 0 && r->raw_response == 0 &&
           r->value[SMCI_ATTEMPTED] == 1 && r->value[SMCI_QUARANTINED] == 0 &&
           r->value[SMCI_RETAINED_SHM] == 0 && r->value[SMCI_IOCTL_CALLED] == 1;
}
static int smci_object_obtained(const struct smci_report *r)
{
    return smci_response_complete(r) && r->value[SMCI_OBJECT_RESULT] == 0 &&
           r->value[SMCI_OUTPUT_VALID] == 1;
}
/* Read whole pairs twice: a failure never leaves cached fields marked stable. */
static int __attribute__((unused)) smci_read_pair_stable(const struct smci_io *io, struct smci_report *registration,
                                  struct smci_report *opened, long long deadline)
{
    int first_rc = smci_read_contract(io, registration, deadline);
    int second_rc = smci_read_open_contract(io, opened, deadline);
    struct smci_report before_first = *registration, before_second = *opened;
    if (!first_rc) {
        first_rc = smci_read_contract(io, registration, deadline);
        if (!first_rc && !smci_contract_equal(&before_first, registration)) first_rc = -ESTALE;
    }
    if (!second_rc) {
        second_rc = smci_read_open_contract(io, opened, deadline);
        if (!second_rc && !smci_contract_equal(&before_second, opened)) second_rc = -ESTALE;
    }
    registration->value[SMCI_PARAMS_RC] = first_rc;
    opened->value[SMCI_PARAMS_RC] = second_rc;
    registration->value[SMCI_STATUS_STABLE] = !first_rc;
    opened->value[SMCI_STATUS_STABLE] = !second_rc;
    return first_rc ? first_rc : second_rc;
}
/* Read complete triples twice, never borrowing a cached slot after an error. */
static int __attribute__((unused)) smci_read_triple_stable(const struct smci_io *io, struct smci_report *registration,
                                  struct smci_report *opened, struct smci_report *app, long long deadline)
{
    struct smci_report *reports[3] = { registration, opened, app }, before[3];
    int (*const readers[3])(const struct smci_io *, struct smci_report *, long long) = {
        smci_read_contract, smci_read_open_contract, smci_read_app_contract
    };
    int rc[3];
    for (unsigned slot = 0; slot < 3; ++slot) {
        rc[slot] = readers[slot](io, reports[slot], deadline);
        before[slot] = *reports[slot];
    }
    for (unsigned slot = 0; slot < 3; ++slot) {
        if (!rc[slot]) {
            rc[slot] = readers[slot](io, reports[slot], deadline);
            if (!rc[slot] && !smci_contract_equal(&before[slot], reports[slot])) rc[slot] = -ESTALE;
        }
        reports[slot]->value[SMCI_PARAMS_RC] = rc[slot];
        reports[slot]->value[SMCI_STATUS_STABLE] = !rc[slot];
    }
    return rc[0] ? rc[0] : rc[1] ? rc[1] : rc[2];
}
static int smci_read_chain_stable(const struct smci_io *io, struct smci_report *registration,
                                  struct smci_report *opened, struct smci_report *app,
                                  struct smci_report *keymaster, struct smci_report *version,
                                  long long deadline)
{
    struct smci_report *reports[SMCI_SLOT_COUNT] = { registration, opened, app, keymaster, version };
    struct smci_report before[SMCI_SLOT_COUNT];
    int rc[SMCI_SLOT_COUNT], result = 0;
    for (unsigned slot = 0; slot < SMCI_SLOT_COUNT; ++slot) {
        rc[slot] = smci_read_contract_slot(io, reports[slot], slot, deadline);
        before[slot] = *reports[slot];
    }
    for (unsigned slot = 0; slot < SMCI_SLOT_COUNT; ++slot) {
        if (!rc[slot]) {
            rc[slot] = smci_read_contract_slot(io, reports[slot], slot, deadline);
            if (!rc[slot] && !smci_contract_equal(&before[slot], reports[slot])) rc[slot] = -ESTALE;
        }
        reports[slot]->value[SMCI_PARAMS_RC] = rc[slot];
        reports[slot]->value[SMCI_STATUS_STABLE] = !rc[slot];
        if (!result) result = rc[slot];
    }
    return result;
}
static int smci_version_metadata_empty(const struct smci_report *r)
{
    if (r->value[SMCI_KVERSION_SIZE] || r->value[SMCI_KVERSION_STATUS] != -EINPROGRESS ||
        r->value[SMCI_KVERSION_VALID]) return 0;
    for (unsigned i = 0; i < 4; ++i) if (r->value[SMCI_KVERSION_WORD0 + i] != UINT32_MAX) return 0;
    return 1;
}
static int smci_version_inactive(const struct smci_report *r)
{
    return smci_inactive(r) && smci_version_metadata_empty(r);
}
static int smci_preopen_ready(const struct smci_report *r)
{
    return smci_object_obtained(r) && r->value[SMCI_STATUS_STABLE] == 1 &&
           r->value[SMCI_IOCTL_RC] == 0 && r->value[SMCI_REQUEST_RESULT] == 0 &&
           r->value[SMCI_KERNEL_IOCTL_RC] == 0 && r->value[SMCI_OUTPUT_OWNED] == 1 &&
           r->value[SMCI_OUTPUT_FD] >= 0 && r->value[SMCI_OUTPUT_FD] <= INT_MAX &&
           r->value[SMCI_OUTPUT_CHECK_RC] == 0 && r->value[SMCI_RETAINED_OBJECTS] == 1 &&
           r->value[SMCI_RELEASE_SKIPPED] == 0 && r->value[SMCI_OBJECT_CLOSE_RC] == -ENODATA;
}
static void smci_open_request(struct smci_req *request, union smci_arg args[2],
                               struct smci_report *report)
{
    memset(request, 0, sizeof(*request)); memset(args, 0, 2 * sizeof(*args));
    memset(report->payload, 0, sizeof(report->payload));
    /* IClientEnv.open: BI is exactly one uint32_t UID, little endian. */
    report->payload[0] = 151;
    report->value[SMCI_PAYLOAD_LENGTH] = 4;
    report->value[SMCI_REQUEST_RC] = 0;
    args[0].b.addr = (uint64_t)(uintptr_t)report->payload; args[0].b.size = 4;
    args[1].o.fd = -1; args[1].o.cb_server_fd = -1;
    request->op = 0; request->counts = 0x1001; request->result = -EINPROGRESS;
    request->argsize = sizeof(*args); request->args = (uint64_t)(uintptr_t)args;
}
static void smci_app_request(struct smci_req *request, union smci_arg args[2],
                             struct smci_report *report)
{
    static const unsigned char name[] = "keymaster64";
    memset(request, 0, sizeof(*request)); memset(args, 0, 2 * sizeof(*args));
    memset(report->payload, 0, sizeof(report->payload));
    /* IAppClient.getAppObject: exactly eleven ASCII bytes, no terminating NUL. */
    memcpy(report->payload, name, sizeof(name) - 1);
    report->value[SMCI_PAYLOAD_LENGTH] = sizeof(name) - 1;
    report->value[SMCI_REQUEST_RC] = 0;
    args[0].b.addr = (uint64_t)(uintptr_t)report->payload; args[0].b.size = sizeof(name) - 1;
    args[1].o.fd = -1; args[1].o.cb_server_fd = -1;
    request->op = 0; request->counts = 0x1001; request->result = -EINPROGRESS;
    request->argsize = sizeof(*args); request->args = (uint64_t)(uintptr_t)args;
}
static void smci_keymaster_request(struct smci_req *request, union smci_arg args[2],
                                    struct smci_report *report)
{
    smci_open_request(request, args, report);
    /* appobject.open: exact UID 150, all other ABI fields match UID 151 open. */
    report->payload[0] = 150;
}
struct smci_version_reply {
    uint32_t response_size;
    int32_t command_status;
    uint32_t word[4];
    unsigned valid;
};
static uint32_t smci_le32(const unsigned char *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static int smci_disjoint(uintptr_t a, size_t an, uintptr_t b, size_t bn)
{
    if (!a || !b || an > UINTPTR_MAX - a || bn > UINTPTR_MAX - b) return 0;
    return a + an <= b || b + bn <= a;
}
static void smci_version_request(struct smci_req *request, union smci_arg args[2],
                                 struct smci_report *report, unsigned char output[SMCI_VERSION_CAP])
{
    memset(request, 0, sizeof(*request)); memset(args, 0, 2 * sizeof(*args));
    memset(report->payload, 0, sizeof(report->payload));
    memset(output, 0, SMCI_VERSION_CAP);
    report->payload[1] = 2; /* Read-only BI: uint32_t GET_VERSION command 0x200, LE. */
    report->value[SMCI_PAYLOAD_LENGTH] = 4; report->value[SMCI_REQUEST_RC] = 0;
    args[0].b.addr = (uint64_t)(uintptr_t)report->payload; args[0].b.size = 4;
    args[1].b.addr = (uint64_t)(uintptr_t)output; args[1].b.size = SMCI_VERSION_CAP;
    request->op = 0; request->counts = 0x11; request->result = -EINPROGRESS;
    request->argsize = sizeof(*args); request->args = (uint64_t)(uintptr_t)args;
}
/* Pure bounded parser. No dereference of BO until its fixed address, returned
 * length and all nonalias invariants pass. A command failure can be four bytes;
 * only status zero permits decoding four words. Never inspect a response tail. */
static int smci_version_parse(const struct smci_req *request, const union smci_arg args[2],
                              const unsigned char *input, const unsigned char *output,
                              struct smci_version_reply *reply)
{
    memset(reply, 0, sizeof(*reply)); reply->command_status = -EINPROGRESS;
    for (unsigned i = 0; i < 4; ++i) reply->word[i] = UINT32_MAX;
    if (request->result || request->op || request->counts != 0x11 || request->argsize != 16 ||
        request->args != (uint64_t)(uintptr_t)args ||
        args[0].b.addr != (uint64_t)(uintptr_t)input || args[0].b.size != 4 ||
        args[1].b.addr != (uint64_t)(uintptr_t)output || args[1].b.size > SMCI_VERSION_CAP)
        return -EPROTO;
    const uintptr_t address[4] = { (uintptr_t)request, (uintptr_t)args, (uintptr_t)input, (uintptr_t)output };
    const size_t length[4] = { sizeof(*request), 2 * sizeof(*args), 4, SMCI_VERSION_CAP };
    for (unsigned i = 0; i < 4; ++i)
        for (unsigned j = i + 1; j < 4; ++j)
            if (!smci_disjoint(address[i], length[i], address[j], length[j])) return -EPROTO;
    if (input[0] || input[1] != 2 || input[2] || input[3] || args[1].b.size < 4) return -EPROTO;
    uint32_t raw = smci_le32(output);
    int32_t status = raw <= INT32_MAX ? (int32_t)raw : (int32_t)((int64_t)raw - 0x100000000LL);
    if (!status && args[1].b.size < 20) return -EPROTO;
    reply->response_size = (uint32_t)args[1].b.size; reply->command_status = status;
    if (!status) {
        for (unsigned i = 0; i < 4; ++i) reply->word[i] = smci_le32(output + 4 + 4 * i);
        reply->valid = 1;
    }
    return 0;
}
static int smci_check_fds(const struct smci_io *io, const int *held, unsigned count)
{
    if (!count || count > SMCI_SLOT_COUNT) return -EINVAL;
    for (unsigned i = 0; i < count; ++i) {
        if (held[i] < 0) return -EBADF;
        for (unsigned j = 0; j < i; ++j) if (held[i] == held[j]) return -EPROTO;
        errno = 0;
        if (io->fd_flags(held[i]) < 0) return smci_error();
    }
    return 0;
}
/* Deferred fd_install is part of the R59 kernel contract: failed ioctl/copyout
 * may overwrite numeric OO bytes but exports NO fd. Never adopt those bytes.
 * Own a successful, distinct output before F_GETFD, so even validation failure
 * closes it exactly once; descriptor zero is valid. */
static int smci_call_once(const struct smci_io *io, struct smci_shared *shared,
                           struct smci_report *report, int target, const int *held, unsigned held_count,
                           struct smci_req *request, union smci_arg args[2], int *owned)
{
    report->value[SMCI_PHASE] = SMCI_INVOKE; report->value[SMCI_IOCTL_CALLED] = 1;
    smci_publish(shared, report);
    errno = 0;
    int invoked = io->invoke(target, SMCI_IOCTL, request), saved_errno = errno;
    report->value[SMCI_IOCTL_RC] = invoked;
    report->value[SMCI_IOCTL_ERRNO] = invoked < 0 ? saved_errno : 0;
    report->value[SMCI_REQUEST_RESULT] = request->result;
    report->value[SMCI_OUTPUT_FD] = args[1].o.fd;
    int rc = invoked ? (invoked < 0 && saved_errno > 0 ? -saved_errno : -EIO) : 0;
    report->value[SMCI_OUTPUT_CHECK_RC] = invoked ? -ENODATA : 0;
    if (!invoked) {
        if (request->result == 0) {
            int aliases = args[1].o.fd == target;
            for (unsigned i = 0; i < held_count; ++i) if (args[1].o.fd == held[i]) aliases = 1;
            if (args[1].o.fd < 0 || args[1].o.fd > INT_MAX || aliases)
                report->value[SMCI_OUTPUT_CHECK_RC] = -EPROTO;
            else {
                *owned = (int)args[1].o.fd;
                report->value[SMCI_OUTPUT_OWNED] = 1;
                errno = 0;
                if (io->fd_flags(*owned) < 0) report->value[SMCI_OUTPUT_CHECK_RC] = smci_error();
                else report->value[SMCI_OUTPUT_VALID] = 1;
            }
        } else if (args[1].o.fd != -1) report->value[SMCI_OUTPUT_CHECK_RC] = -EPROTO;
        if (report->value[SMCI_OUTPUT_CHECK_RC]) rc = (int)report->value[SMCI_OUTPUT_CHECK_RC];
    }
    smci_publish(shared, report);
    return rc;
}
static int smci_version_call_once(const struct smci_io *io, struct smci_shared *shared,
                                   struct smci_report *report, int target, struct smci_req *request,
                                   union smci_arg args[2], unsigned char output[SMCI_VERSION_CAP])
{
    report->value[SMCI_PHASE] = SMCI_INVOKE; report->value[SMCI_IOCTL_CALLED] = 1;
    smci_publish(shared, report);
    errno = 0;
    int invoked = io->invoke(target, SMCI_IOCTL, request), saved_errno = errno;
    report->value[SMCI_IOCTL_RC] = invoked;
    report->value[SMCI_IOCTL_ERRNO] = invoked < 0 ? saved_errno : 0;
    report->value[SMCI_REQUEST_RESULT] = request->result;
    int rc = invoked ? (invoked < 0 && saved_errno > 0 ? -saved_errno : -EIO) : 0;
    /* Failed syscall/copyout or nonzero Object result forbids ANY BO read. */
    if (!invoked && !request->result) {
        struct smci_version_reply reply;
        report->value[SMCI_USER_RESPONSE_SIZE] = args[1].b.size <= INT64_MAX ?
                                                (int64_t)args[1].b.size : -EOVERFLOW;
        rc = smci_version_parse(request, args, report->payload, output, &reply);
        report->value[SMCI_VERSION_PARSE_RC] = rc;
        if (!rc) {
            report->value[SMCI_VERSION_PARSED] = 1;
            report->value[SMCI_USER_COMMAND_STATUS] = reply.command_status;
            for (unsigned i = 0; i < 4; ++i) report->value[SMCI_USER_WORD0 + i] = reply.word[i];
        }
    }
    smci_publish(shared, report);
    return rc;
}
/* This health gate uses the ORIGINAL worker deadline, never another 10s grant. */
static unsigned smci_chain_gate(const struct shared_state *s, uint64_t ticket,
                                 long long deadline, long long now)
{
    unsigned gate = 0;
    uint64_t durable = atomic_load_explicit(&s->durable_cursor, memory_order_acquire);
    uint64_t head = atomic_load_explicit(&s->ring.head, memory_order_acquire);
    if (now <= 0) gate |= QG_CLOCK;
    if (now >= deadline || deadline > s->deadline) gate |= QG_BUDGET;
    if (now < SMCI_MIN_UPTIME_MS) gate |= QG_EARLY;
    if (!(atomic_load(&s->milestones) & MILESTONE_SECOND_STAGE)) gate |= QG_NO_SECOND;
    if (atomic_load(&s->writer_phase) != WRITER_OPEN || atomic_load(&s->writer_rc)) gate |= QG_WRITER;
    if (!durable || !atomic_load(&s->last_sync_ms) || atomic_load(&s->dir_sync_rc) ||
        !(atomic_load(&s->milestones) & MILESTONE_METADATA) ||
        !(atomic_load(&s->milestones) & MILESTONE_SYNCED)) gate |= QG_SYNC;
    if (atomic_load(&s->disk_drops)) gate |= QG_DROPS;
    if (head > RAM_CAP) gate |= QG_RAM;
    if (ticket && (durable < ticket || ticket > head || durable > head)) gate |= QG_INTENT;
    struct qtee_report qtee;
    if (qtee_snapshot(&s->qtee, &qtee) || qtee.value[QTEE_PHASE] != QTEE_DONE ||
        qtee.value[QTEE_RC] || !qtee_success(&qtee)) gate |= 1024U;
    return gate;
}
static int smci_ack_matches(const struct smci_handoff *h, uint64_t epoch, uint64_t ticket)
{
    return epoch && ticket > epoch && ticket <= RAM_CAP &&
           atomic_load_explicit(&h->ack_ticket, memory_order_acquire) == ticket &&
           atomic_load(&h->ack_epoch) == epoch && atomic_load(&h->epoch) == epoch &&
           atomic_load(&h->request_epoch) == epoch && atomic_load(&h->intent_epoch) == epoch &&
           atomic_load_explicit(&h->intent_ticket, memory_order_acquire) == ticket && !atomic_load(&h->rc);
}
static int smci_wait_open_ack(struct shared_state *s, const struct smci_io *io,
                               long long deadline, uint64_t epoch, uint64_t *accepted)
{
    struct smci_handoff *h = &s->smci_handoff;
    for (unsigned polls = 0; polls <= SMCI_WORKER_MS / 20; ++polls) {
        int rc = smci_deadline(io, deadline);
        if (rc) return rc;
        if (atomic_load(&h->epoch) != epoch || atomic_load(&h->request_epoch) != epoch) return -ESTALE;
        if ((rc = atomic_load(&h->rc))) return rc;
        uint64_t ticket = atomic_load_explicit(&h->intent_ticket, memory_order_acquire);
        uint64_t ack = atomic_load_explicit(&h->ack_ticket, memory_order_acquire);
        if (ticket && (ticket <= epoch || ticket > RAM_CAP || atomic_load(&h->intent_epoch) != epoch)) return -ESTALE;
        if (ack) {
            if (!smci_ack_matches(h, epoch, ticket)) return -ESTALE;
            if (smci_chain_gate(s, ticket, deadline, io->now())) return -ECANCELED;
            *accepted = ticket;
            return smci_deadline(io, deadline);
        }
        if (smci_chain_gate(s, 0, deadline, io->now())) return -ECANCELED;
        if (polls == SMCI_WORKER_MS / 20) return -ETIMEDOUT;
        io->sleep_ms(20);
    }
    return -ETIMEDOUT;
}
static int smci_app_epoch_matches(const struct shared_state *s, uint64_t epoch)
{
    return epoch && atomic_load(&s->smci_app_handoff.epoch) == epoch &&
           smci_ack_matches(&s->smci_handoff, atomic_load(&s->smci_handoff.epoch), epoch);
}
static int smci_app_ack_matches(const struct shared_state *s, uint64_t epoch, uint64_t ticket)
{
    const struct smci_app_handoff *h = &s->smci_app_handoff;
    return smci_app_epoch_matches(s, epoch) && ticket > epoch && ticket <= RAM_CAP &&
           atomic_load_explicit(&h->ack_ticket, memory_order_acquire) == ticket &&
           atomic_load(&h->ack_epoch) == epoch && atomic_load(&h->request_epoch) == epoch &&
           atomic_load(&h->intent_epoch) == epoch &&
           atomic_load_explicit(&h->intent_ticket, memory_order_acquire) == ticket && !atomic_load(&h->rc);
}
static int smci_wait_app_ack(struct shared_state *s, const struct smci_io *io,
                             long long deadline, uint64_t epoch, uint64_t *accepted)
{
    struct smci_app_handoff *h = &s->smci_app_handoff;
    for (unsigned polls = 0; polls <= SMCI_WORKER_MS / 20; ++polls) {
        int rc = smci_deadline(io, deadline);
        if (rc) return rc;
        if (!smci_app_epoch_matches(s, epoch) || atomic_load(&h->request_epoch) != epoch) return -ESTALE;
        if ((rc = atomic_load(&h->rc))) return rc;
        uint64_t ticket = atomic_load_explicit(&h->intent_ticket, memory_order_acquire);
        uint64_t ack = atomic_load_explicit(&h->ack_ticket, memory_order_acquire);
        if (ticket && (ticket <= epoch || ticket > RAM_CAP || atomic_load(&h->intent_epoch) != epoch)) return -ESTALE;
        if (ack) {
            if (!smci_app_ack_matches(s, epoch, ticket)) return -ESTALE;
            if (smci_chain_gate(s, ticket, deadline, io->now())) return -ECANCELED;
            *accepted = ticket;
            return smci_deadline(io, deadline);
        }
        if (smci_chain_gate(s, 0, deadline, io->now())) return -ECANCELED;
        if (polls == SMCI_WORKER_MS / 20) return -ETIMEDOUT;
        io->sleep_ms(20);
    }
    return -ETIMEDOUT;
}
static struct smci_handoff *smci_extra_handoff(struct shared_state *s, unsigned slot)
{
    return slot == 3 ? &s->smci_keymaster_handoff : &s->smci_version_handoff;
}
static int smci_extra_epoch_matches(const struct shared_state *s, unsigned slot, uint64_t epoch)
{
    if (!epoch || (slot != 3 && slot != 4)) return 0;
    uint64_t app_epoch = atomic_load(&s->smci_app_handoff.epoch);
    uint64_t app_ticket = atomic_load_explicit(&s->smci_app_handoff.ack_ticket, memory_order_acquire);
    if (!smci_app_ack_matches(s, app_epoch, app_ticket)) return 0;
    if (slot == 3) return epoch == app_ticket && atomic_load(&s->smci_keymaster_handoff.epoch) == epoch;
    return atomic_load(&s->smci_version_handoff.epoch) == epoch &&
           smci_ack_matches(&s->smci_keymaster_handoff, app_ticket, epoch);
}
static int smci_extra_ack_matches(const struct shared_state *s, unsigned slot, uint64_t epoch, uint64_t ticket)
{
    const struct smci_handoff *h = slot == 3 ? &s->smci_keymaster_handoff : &s->smci_version_handoff;
    return smci_extra_epoch_matches(s, slot, epoch) && smci_ack_matches(h, epoch, ticket);
}
static int smci_handoff_empty(const struct smci_handoff *h)
{
    return !atomic_load(&h->epoch) && !atomic_load(&h->request_epoch) &&
           !atomic_load(&h->intent_epoch) && !atomic_load(&h->intent_ticket) &&
           !atomic_load(&h->ack_epoch) && !atomic_load(&h->ack_ticket) && !atomic_load(&h->rc);
}
static int smci_wait_extra_ack(struct shared_state *s, const struct smci_io *io, unsigned slot,
                               long long deadline, uint64_t epoch, uint64_t *accepted)
{
    struct smci_handoff *h = smci_extra_handoff(s, slot);
    for (unsigned polls = 0; polls <= SMCI_WORKER_MS / 20; ++polls) {
        int rc = smci_deadline(io, deadline);
        if (rc) return rc;
        if (!smci_extra_epoch_matches(s, slot, epoch) || atomic_load(&h->request_epoch) != epoch) return -ESTALE;
        if ((rc = atomic_load(&h->rc))) return rc;
        uint64_t ticket = atomic_load_explicit(&h->intent_ticket, memory_order_acquire);
        uint64_t ack = atomic_load_explicit(&h->ack_ticket, memory_order_acquire);
        if (ticket && (ticket <= epoch || ticket > RAM_CAP || atomic_load(&h->intent_epoch) != epoch)) return -ESTALE;
        if (ack) {
            if (!smci_extra_ack_matches(s, slot, epoch, ticket)) return -ESTALE;
            if (smci_chain_gate(s, ticket, deadline, io->now())) return -ECANCELED;
            *accepted = ticket;
            return smci_deadline(io, deadline);
        }
        if (smci_chain_gate(s, 0, deadline, io->now())) return -ECANCELED;
        if (polls == SMCI_WORKER_MS / 20) return -ETIMEDOUT;
        io->sleep_ms(20);
    }
    return -ETIMEDOUT;
}
/* Complete transport is independent of Object success. On copyout failure the
 * userspace request/output bytes are untrusted; only kernel status describes it. */
static int smci_consistency(struct smci_report *r)
{
    r->value[SMCI_RESPONSE_COMPLETE] = 0; r->value[SMCI_OBJECT_OBTAINED] = 0;
    r->value[SMCI_STATUS_PENDING] = 1;
    if (r->value[SMCI_PARAMS_RC]) return (int)r->value[SMCI_PARAMS_RC];
    if (!r->value[SMCI_STATUS_STABLE] || r->value[SMCI_ONCE] != 1) return -EPROTO;
    int stage = (int)r->value[SMCI_STAGE];
    int owned = r->value[SMCI_OUTPUT_OWNED] == 1;
    if (r->value[SMCI_RELEASE_SKIPPED] != owned ||
        (owned && (r->value[SMCI_RETAINED_OBJECTS] != 1 ||
                   r->value[SMCI_OBJECT_CLOSE_RC] == -ENODATA))) return -EPROTO;
    if (stage == 0) {
        if (!smci_inactive(r) || owned) return -EPROTO;
        r->value[SMCI_STATUS_PENDING] = 0;
        return 0;
    }
    if (!r->value[SMCI_IOCTL_CALLED]) return -EPROTO;
    int ioctl_rc = r->value[SMCI_IOCTL_RC] < 0 && r->value[SMCI_IOCTL_ERRNO] > 0 ?
                   -(int)r->value[SMCI_IOCTL_ERRNO] : r->value[SMCI_IOCTL_RC] ? -EIO : 0;
    if (stage == 1) return r->value[SMCI_ATTEMPTED] ? -EPROTO : -EINPROGRESS;
    if (stage == 2) return r->value[SMCI_ATTEMPTED] == 1 ? -EINPROGRESS : -EPROTO;
    if (r->value[SMCI_KERNEL_IOCTL_RC] != ioctl_rc) return -EPROTO;
    if (stage == 5) {
        if (r->value[SMCI_ATTEMPTED] || r->value[SMCI_QUARANTINED] || r->value[SMCI_RETAINED_SHM] ||
            r->value[SMCI_RETAINED_OBJECTS] || owned || r->value[SMCI_HOST_RC] >= 0 || ioctl_rc >= 0 ||
            r->value[SMCI_OBJECT_RESULT] != -EINPROGRESS || r->raw_response != UINT64_MAX ||
            r->value[SMCI_DATA] != UINT32_MAX) return -EPROTO;
        r->value[SMCI_STATUS_PENDING] = 0;
        return 0;
    }
    if (r->value[SMCI_ATTEMPTED] != 1) return -EPROTO;
    if (stage == 4) {
        if (r->value[SMCI_QUARANTINED] != 1 || r->value[SMCI_RETAINED_SHM] != 2 || owned ||
            ioctl_rc >= 0) return -EPROTO;
        return 0; /* Firmware may still own these pages; never claim completion. */
    }
    if (!smci_response_complete(r)) return -EPROTO;
    r->value[SMCI_RESPONSE_COMPLETE] = 1; r->value[SMCI_STATUS_PENDING] = 0;
    if (r->value[SMCI_OBJECT_RESULT]) {
        if (owned || r->value[SMCI_RETAINED_OBJECTS]) return -EPROTO;
        if (!ioctl_rc && (r->value[SMCI_REQUEST_RESULT] != r->value[SMCI_OBJECT_RESULT] ||
                         r->value[SMCI_OUTPUT_FD] != -1)) return -EPROTO;
    } else if (!ioctl_rc) {
        if (r->value[SMCI_REQUEST_RESULT] || !owned || r->value[SMCI_RETAINED_OBJECTS] != 1) return -EPROTO;
        r->value[SMCI_OBJECT_OBTAINED] = smci_object_obtained(r);
    } else if (owned) return -EPROTO;
    return 0;
}
/* No OO exists in this slot. Kernel response metadata describes its validated
 * BO; userspace validity additionally requires successful final copyouts and an
 * exact independent parse match. A command error is completed, but not valid. */
static int smci_version_consistency(struct smci_report *r)
{
    r->value[SMCI_RESPONSE_COMPLETE] = r->value[SMCI_OBJECT_SUCCESS] = 0;
    r->value[SMCI_COPYOUTS_COMPLETE] = r->value[SMCI_VERSION_VALID] = 0;
    r->value[SMCI_STATUS_PENDING] = 1;
    if (r->value[SMCI_PARAMS_RC]) return (int)r->value[SMCI_PARAMS_RC];
    if (!r->value[SMCI_STATUS_STABLE] || r->value[SMCI_ONCE] != 1 ||
        r->value[SMCI_OUTPUT_OWNED] || r->value[SMCI_OUTPUT_VALID] || r->value[SMCI_OUTPUT_FD] != -1 ||
        r->value[SMCI_RETAINED_OBJECTS] || r->value[SMCI_RELEASE_SKIPPED]) return -EPROTO;
    int stage = (int)r->value[SMCI_STAGE];
    if (!stage) {
        if (!smci_version_inactive(r) || r->value[SMCI_IOCTL_CALLED]) return -EPROTO;
        r->value[SMCI_STATUS_PENDING] = 0;
        return 0;
    }
    if (!r->value[SMCI_IOCTL_CALLED]) return -EPROTO;
    int ioctl_rc = r->value[SMCI_IOCTL_RC] < 0 && r->value[SMCI_IOCTL_ERRNO] > 0 ?
                   -(int)r->value[SMCI_IOCTL_ERRNO] : r->value[SMCI_IOCTL_RC] ? -EIO : 0;
    if (stage == 1 || stage == 2) {
        if (!smci_version_metadata_empty(r) || r->value[SMCI_ATTEMPTED] != (stage == 2)) return -EPROTO;
        return -EINPROGRESS;
    }
    if (r->value[SMCI_KERNEL_IOCTL_RC] != ioctl_rc) return -EPROTO;
    if (stage == 5) {
        if (r->value[SMCI_ATTEMPTED] || r->value[SMCI_QUARANTINED] || r->value[SMCI_RETAINED_SHM] ||
            r->value[SMCI_HOST_RC] >= 0 || ioctl_rc >= 0 ||
            r->value[SMCI_OBJECT_RESULT] != -EINPROGRESS || r->raw_response != UINT64_MAX ||
            r->value[SMCI_DATA] != UINT32_MAX || !smci_version_metadata_empty(r)) return -EPROTO;
        r->value[SMCI_STATUS_PENDING] = 0;
        return 0;
    }
    if (stage == 4) {
        if (r->value[SMCI_ATTEMPTED] != 1 || r->value[SMCI_QUARANTINED] != 1 ||
            r->value[SMCI_RETAINED_SHM] != 2 || ioctl_rc >= 0 || !smci_version_metadata_empty(r)) return -EPROTO;
        return 0;
    }
    if (!smci_response_complete(r)) return -EPROTO;
    r->value[SMCI_RESPONSE_COMPLETE] = 1; r->value[SMCI_STATUS_PENDING] = 0;
    r->value[SMCI_OBJECT_SUCCESS] = r->value[SMCI_OBJECT_RESULT] == 0;
    if (!ioctl_rc) {
        if (r->value[SMCI_REQUEST_RESULT] != r->value[SMCI_OBJECT_RESULT]) return -EPROTO;
        r->value[SMCI_COPYOUTS_COMPLETE] = 1;
    }
    if (r->value[SMCI_OBJECT_RESULT]) {
        return smci_version_metadata_empty(r) && !r->value[SMCI_VERSION_PARSED] ? 0 : -EPROTO;
    }
    /* No userspace response is trusted on failed final copyout. A kernel parse
     * failure may also leave only the empty metadata record. */
    if (ioctl_rc) return r->value[SMCI_VERSION_PARSED] ? -EPROTO : 0;
    if (!r->value[SMCI_VERSION_PARSED] || r->value[SMCI_VERSION_PARSE_RC]) return -EPROTO;
    if (r->value[SMCI_KVERSION_SIZE] != r->value[SMCI_USER_RESPONSE_SIZE] ||
        r->value[SMCI_KVERSION_STATUS] != r->value[SMCI_USER_COMMAND_STATUS]) return -EPROTO;
    for (unsigned i = 0; i < 4; ++i)
        if (r->value[SMCI_KVERSION_WORD0 + i] != r->value[SMCI_USER_WORD0 + i]) return -EPROTO;
    if (r->value[SMCI_KVERSION_SIZE] < 4 || r->value[SMCI_KVERSION_SIZE] > SMCI_VERSION_CAP) return -EPROTO;
    if (r->value[SMCI_KVERSION_STATUS]) {
        if (r->value[SMCI_KVERSION_VALID]) return -EPROTO;
        for (unsigned i = 0; i < 4; ++i) if (r->value[SMCI_KVERSION_WORD0 + i] != UINT32_MAX) return -EPROTO;
    } else {
        if (r->value[SMCI_KVERSION_SIZE] < 20 || r->value[SMCI_KVERSION_VALID] != 1) return -EPROTO;
        r->value[SMCI_VERSION_VALID] = 1;
    }
    return 0;
}
static int smci_worker(struct shared_state *s, const struct smci_io *io,
                       const struct credential_io *credentials, long long deadline, uint64_t epoch)
{
    struct smci_shared *shared = &s->smci;
    struct smci_report report = smci_initial_report(), opened = smci_initial_report(), app = smci_initial_report();
    struct smci_report keymaster = smci_initial_report(), version = smci_initial_report();
    struct smci_report initial, initial_open, initial_app;
    struct smci_report *reports[SMCI_SLOT_COUNT] = { &report, &opened, &app, &keymaster, &version };
    struct smci_shared *slots[SMCI_SLOT_COUNT] = { &s->smci, &s->smci_open, &s->smci_app, &s->smci_keymaster, &s->smci_version };
    unsigned char version_output[SMCI_VERSION_CAP];
    struct smci_handoff *h = &s->smci_handoff;
    struct smci_app_handoff *app_h = &s->smci_app_handoff;
    int rc = 0, rootfd = -1, objectfd = -1, appfd = -1, keyfd = -1, opening = 0, getting_app = 0;
    int kmfd = -1, opening_keymaster = 0, getting_version = 0;
    uint64_t accepted_ticket = 0, app_ticket = 0, km_ticket = 0, version_ticket = 0;
    if (!epoch || atomic_load(&h->epoch) != epoch || atomic_load(&h->request_epoch) ||
        atomic_load(&h->intent_epoch) || atomic_load(&h->intent_ticket) ||
        atomic_load(&h->ack_epoch) || atomic_load(&h->ack_ticket) || atomic_load(&h->rc) ||
        atomic_load(&app_h->epoch) || atomic_load(&app_h->request_epoch) ||
        atomic_load(&app_h->intent_epoch) || atomic_load(&app_h->intent_ticket) ||
        atomic_load(&app_h->ack_epoch) || atomic_load(&app_h->ack_ticket) || atomic_load(&app_h->rc) ||
        !smci_handoff_empty(&s->smci_keymaster_handoff) || !smci_handoff_empty(&s->smci_version_handoff)) {
        rc = -ESTALE; goto cleanup;
    }
    report.value[SMCI_PHASE] = SMCI_VALIDATE;
    smci_admission_step(shared, &report, SMCI_ADMIT_CONTRACT);
    rc = smci_read_chain_stable(io, &report, &opened, &app, &keymaster, &version, deadline);
    if (!rc && (!smci_inactive(&keymaster) || !smci_version_inactive(&version))) rc = -EPROTO;
    if (!rc && (!smci_inactive(&report) || !smci_inactive(&opened) || !smci_inactive(&app))) rc = -EPROTO;
    if (rc) goto cleanup;
    initial = report; initial_open = opened; initial_app = app;
    smci_admission_step(shared, &report, SMCI_ADMIT_DRIVER);
    report.value[SMCI_DRIVER_RC] = io->driver_bound(deadline);
    if (report.value[SMCI_DRIVER_RC] != 1) {
        rc = report.value[SMCI_DRIVER_RC] < 0 ? (int)report.value[SMCI_DRIVER_RC] : -ENODEV; goto cleanup;
    }
    char text[32]; size_t length = 0; dev_t expected = 0;
    smci_admission_step(shared, &report, SMCI_ADMIT_DEVICE_NUMBER_READ);
    rc = smci_read_text(io, SMCI_DEVICE_NUMBER, text, sizeof(text), &length, deadline);
    report.value[SMCI_DEVICE_NUMBER_RC] = rc;
    if (rc) goto cleanup;
    smci_admission_step(shared, &report, SMCI_ADMIT_DEVICE_NUMBER_PARSE);
    rc = smci_device_number(text, length, &expected);
    report.value[SMCI_DEVICE_PARSE_RC] = rc;
    if (rc) goto cleanup;
    /* Read-only after policy load: use the collector's inherited pre-policy seed. */
    smci_admission_step(shared, &report, SMCI_ADMIT_GROUPS);
    int group_count = -1;
    rc = credential_has_group(credentials, SMCI_DEVICE_GID, &group_count);
    report.value[SMCI_GROUPS_RC] = rc; report.value[SMCI_GROUP_COUNT] = group_count;
    if (rc) goto cleanup;
    report.value[SMCI_PHASE] = SMCI_OPEN;
    smci_admission_step(shared, &report, SMCI_ADMIT_DEADLINE);
    if ((rc = smci_deadline(io, deadline))) goto cleanup;
    smci_admission_step(shared, &report, SMCI_ADMIT_OPEN);
    rootfd = io->open(SMCI_DEVICE_PATH, O_RDWR | O_CLOEXEC | O_NOFOLLOW);
    report.value[SMCI_OPEN_RC] = rootfd < 0 ? smci_error() : 0;
    if (rootfd < 0) { rc = (int)report.value[SMCI_OPEN_RC]; goto cleanup; }
    struct stat st;
    smci_admission_step(shared, &report, SMCI_ADMIT_FSTAT);
    rc = io->fstat(rootfd, &st) ? smci_error() : 0;
    report.value[SMCI_FSTAT_RC] = rc;
    if (rc) goto cleanup;
    smci_admission_step(shared, &report, SMCI_ADMIT_NODE);
    report.value[SMCI_NODE_UID] = st.st_uid; report.value[SMCI_NODE_GID] = st.st_gid;
    report.value[SMCI_NODE_MODE] = st.st_mode & 07777;
    report.value[SMCI_NODE_MAJOR] = major(st.st_rdev); report.value[SMCI_NODE_MINOR] = minor(st.st_rdev);
    if (!S_ISCHR(st.st_mode) || st.st_rdev != expected) rc = -ENODEV;
    else if (st.st_uid != SMCI_DEVICE_UID || st.st_gid != SMCI_DEVICE_GID ||
             (st.st_mode & 07777) != 0660) rc = -EPERM;
    report.value[SMCI_NODE_RC] = rc;
    if (rc) goto cleanup;
    smci_admission_step(shared, &report, SMCI_ADMIT_RECHECK);
    rc = smci_read_chain_stable(io, &report, &opened, &app, &keymaster, &version, deadline);
    if (!rc && (!smci_inactive(&keymaster) || !smci_version_inactive(&version))) rc = -EPROTO;
    if (!rc && (!smci_inactive(&report) || !smci_inactive(&opened) || !smci_inactive(&app) ||
                !smci_contract_equal(&initial, &report) || !smci_contract_equal(&initial_open, &opened) ||
                !smci_contract_equal(&initial_app, &app))) rc = -EPROTO;
    if (rc) goto cleanup;
    smci_admission_step(shared, &report, SMCI_ADMIT_REQUEST);
    struct smci_req request; union smci_arg args[2];
    if ((rc = smci_request(io, &request, args, &report))) goto cleanup;
    smci_admission_step(shared, &report, SMCI_ADMIT_DEADLINE);
    if ((rc = smci_deadline(io, deadline))) goto cleanup;
    if (smci_chain_gate(s, epoch, deadline, io->now())) { rc = -ECANCELED; goto cleanup; }
    smci_admission_step(shared, &report, SMCI_ADMIT_OK);
    if ((rc = smci_check_fds(io, (int[]){ rootfd }, 1)) || (rc = smci_deadline(io, deadline))) goto cleanup;
    rc = smci_call_once(io, shared, &report, rootfd, (int[]){ rootfd }, 1, &request, args, &objectfd);
    if (rc) goto cleanup;
    rc = smci_read_chain_stable(io, &report, &opened, &app, &keymaster, &version, deadline);
    if (!rc && (!smci_inactive(&keymaster) || !smci_version_inactive(&version))) rc = -EPROTO;
    if (rc) goto cleanup;
    report.value[SMCI_RESPONSE_COMPLETE] = smci_response_complete(&report);
    report.value[SMCI_OBJECT_OBTAINED] = smci_object_obtained(&report);
    if (!report.value[SMCI_RESPONSE_COMPLETE] || report.value[SMCI_KERNEL_IOCTL_RC] != 0 ||
        report.value[SMCI_REQUEST_RESULT] != report.value[SMCI_OBJECT_RESULT]) { rc = -EPROTO; goto cleanup; }
    if (report.value[SMCI_OBJECT_RESULT]) {
        /* A completed Object error terminates registration, without OPEN. */
        if (report.value[SMCI_OUTPUT_FD] != -1 || report.value[SMCI_RETAINED_OBJECTS] ||
            report.value[SMCI_RELEASE_SKIPPED]) rc = -EPROTO;
        goto cleanup;
    }
    if (!smci_preopen_ready(&report) || !smci_inactive(&opened) || !smci_inactive(&app) ||
        !smci_contract_equal(&initial_open, &opened) || !smci_contract_equal(&initial_app, &app)) {
        rc = -EPROTO; goto cleanup;
    }
    report.value[SMCI_STATUS_PENDING] = 0;
    report.value[SMCI_CONSISTENCY_RC] = 0; /* Strict pre-close contract passed. */
    initial = report; initial_open = opened; initial_app = app;
    opening = 1;
    report.value[SMCI_PHASE] = SMCI_WAIT_OPEN_INTENT;
    report.value[SMCI_NEEDS_OPEN_INTENT] = 1;
    opened.value[SMCI_PHASE] = SMCI_WAIT_OPEN_INTENT;
    /* Publish the result before requesting intent. The worker NEVER writes the ring. */
    smci_publish(shared, &report); smci_publish(&s->smci_open, &opened);
    atomic_store_explicit(&h->request_epoch, epoch, memory_order_release);
    if (!io->sleep_ms) { rc = -EINVAL; goto cleanup; }
    rc = smci_wait_open_ack(s, io, deadline, epoch, &accepted_ticket);
    report.value[SMCI_NEEDS_OPEN_INTENT] = 0;
    report.value[SMCI_PHASE] = SMCI_STATUS;
    smci_publish(shared, &report);
    if (rc) goto cleanup;
    /* Both descriptors remain owned by this same worker throughout the wait. */
    smci_admission_step(&s->smci_open, &opened, SMCI_ADMIT_RECHECK);
    rc = smci_read_chain_stable(io, &report, &opened, &app, &keymaster, &version, deadline);
    if (!rc && (!smci_inactive(&keymaster) || !smci_version_inactive(&version))) rc = -EPROTO;
    if (!rc && (!smci_preopen_ready(&report) || !smci_inactive(&opened) || !smci_inactive(&app) ||
                !smci_contract_equal(&initial, &report) || !smci_contract_equal(&initial_open, &opened) ||
                !smci_contract_equal(&initial_app, &app))) rc = -EPROTO;
    if (rc) goto cleanup;
    opened.value[SMCI_DRIVER_RC] = io->driver_bound(deadline);
    if (opened.value[SMCI_DRIVER_RC] != 1) {
        rc = opened.value[SMCI_DRIVER_RC] < 0 ? (int)opened.value[SMCI_DRIVER_RC] : -ENODEV; goto cleanup;
    }
    smci_admission_step(&s->smci_open, &opened, SMCI_ADMIT_REQUEST);
    smci_open_request(&request, args, &opened);
    if (!smci_ack_matches(h, epoch, accepted_ticket)) { rc = -ESTALE; goto cleanup; }
    if (smci_chain_gate(s, accepted_ticket, deadline, io->now())) { rc = -ECANCELED; goto cleanup; }
    smci_admission_step(&s->smci_open, &opened, SMCI_ADMIT_DEADLINE);
    if ((rc = smci_deadline(io, deadline))) goto cleanup;
    smci_admission_step(&s->smci_open, &opened, SMCI_ADMIT_OK);
    if ((rc = smci_check_fds(io, (int[]){ rootfd, objectfd }, 2)) || (rc = smci_deadline(io, deadline))) goto cleanup;
    rc = smci_call_once(io, &s->smci_open, &opened, objectfd, (int[]){ rootfd, objectfd }, 2, &request, args, &appfd);
    if (rc) goto cleanup;
    rc = smci_read_chain_stable(io, &report, &opened, &app, &keymaster, &version, deadline);
    if (!rc && (!smci_inactive(&keymaster) || !smci_version_inactive(&version))) rc = -EPROTO;
    if (rc) goto cleanup;
    opened.value[SMCI_RESPONSE_COMPLETE] = smci_response_complete(&opened);
    opened.value[SMCI_OBJECT_OBTAINED] = smci_object_obtained(&opened);
    if (!smci_preopen_ready(&report) || !smci_contract_equal(&initial, &report) ||
        !smci_inactive(&app) || !smci_contract_equal(&initial_app, &app) ||
        !opened.value[SMCI_RESPONSE_COMPLETE] || opened.value[SMCI_KERNEL_IOCTL_RC] != 0 ||
        opened.value[SMCI_REQUEST_RESULT] != opened.value[SMCI_OBJECT_RESULT]) { rc = -EPROTO; goto cleanup; }
    if (opened.value[SMCI_OBJECT_RESULT]) {
        /* A completed OPEN Object error terminates without getAppObject. */
        if (opened.value[SMCI_OUTPUT_FD] != -1 || opened.value[SMCI_RETAINED_OBJECTS] ||
            opened.value[SMCI_RELEASE_SKIPPED]) rc = -EPROTO;
        goto cleanup;
    }
    if (!smci_preopen_ready(&opened)) { rc = -EPROTO; goto cleanup; }
    opened.value[SMCI_STATUS_PENDING] = 0;
    opened.value[SMCI_CONSISTENCY_RC] = 0; /* Both held-object contracts passed. */
    initial = report; initial_open = opened; initial_app = app;
    getting_app = 1;
    if (!smci_ack_matches(h, epoch, accepted_ticket) ||
        !smci_app_epoch_matches(s, accepted_ticket) || atomic_load(&app_h->request_epoch) ||
        atomic_load(&app_h->intent_epoch) || atomic_load(&app_h->intent_ticket) ||
        atomic_load(&app_h->ack_epoch) || atomic_load(&app_h->ack_ticket) || atomic_load(&app_h->rc)) {
        rc = -ESTALE; goto cleanup;
    }
    opened.value[SMCI_PHASE] = SMCI_WAIT_APP_INTENT;
    opened.value[SMCI_NEEDS_APP_INTENT] = 1;
    app.value[SMCI_PHASE] = SMCI_WAIT_APP_INTENT;
    app.value[SMCI_NEEDS_APP_INTENT] = 1;
    /* First and second successes precede the third request; only the collector logs. */
    smci_publish(shared, &report); smci_publish(&s->smci_open, &opened); smci_publish(&s->smci_app, &app);
    atomic_store_explicit(&app_h->request_epoch, accepted_ticket, memory_order_release);
    rc = smci_wait_app_ack(s, io, deadline, accepted_ticket, &app_ticket);
    app.value[SMCI_NEEDS_APP_INTENT] = 0;
    opened.value[SMCI_NEEDS_APP_INTENT] = 0;
    opened.value[SMCI_PHASE] = SMCI_STATUS;
    smci_publish(&s->smci_open, &opened);
    if (rc) goto cleanup;
    /* Root, ClientEnv and AppClient remain held by the one worker until terminal. */
    smci_admission_step(&s->smci_app, &app, SMCI_ADMIT_RECHECK);
    rc = smci_read_chain_stable(io, &report, &opened, &app, &keymaster, &version, deadline);
    if (!rc && (!smci_inactive(&keymaster) || !smci_version_inactive(&version))) rc = -EPROTO;
    if (!rc && (!smci_preopen_ready(&report) || !smci_preopen_ready(&opened) || !smci_inactive(&app) ||
                !smci_contract_equal(&initial, &report) || !smci_contract_equal(&initial_open, &opened) ||
                !smci_contract_equal(&initial_app, &app))) rc = -EPROTO;
    if (rc) goto cleanup;
    app.value[SMCI_DRIVER_RC] = io->driver_bound(deadline);
    if (app.value[SMCI_DRIVER_RC] != 1) {
        rc = app.value[SMCI_DRIVER_RC] < 0 ? (int)app.value[SMCI_DRIVER_RC] : -ENODEV; goto cleanup;
    }
    if ((rc = smci_check_fds(io, (int[]){ rootfd, objectfd, appfd }, 3))) goto cleanup;
    smci_admission_step(&s->smci_app, &app, SMCI_ADMIT_REQUEST);
    smci_app_request(&request, args, &app);
    if (!smci_ack_matches(h, epoch, accepted_ticket) ||
        !smci_app_ack_matches(s, accepted_ticket, app_ticket)) { rc = -ESTALE; goto cleanup; }
    if (smci_chain_gate(s, app_ticket, deadline, io->now())) { rc = -ECANCELED; goto cleanup; }
    smci_admission_step(&s->smci_app, &app, SMCI_ADMIT_DEADLINE);
    if ((rc = smci_deadline(io, deadline))) goto cleanup;
    smci_admission_step(&s->smci_app, &app, SMCI_ADMIT_OK);
    rc = smci_call_once(io, &s->smci_app, &app, appfd, (int[]){ rootfd, objectfd, appfd }, 3, &request, args, &keyfd);
    if (rc) goto cleanup;
    /* Two new slots, each independently acknowledged while all earlier objects
     * remain owned. No worker path appends to the collector's evidence ring. */
    for (unsigned slot = 3; slot < SMCI_SLOT_COUNT; ++slot) {
        struct smci_report *current = reports[slot], *previous = reports[slot - 1];
        struct smci_report before[SMCI_SLOT_COUNT];
        rc = smci_read_chain_stable(io, &report, &opened, &app, &keymaster, &version, deadline);
        if (rc) goto cleanup;
        previous->value[SMCI_RESPONSE_COMPLETE] = smci_response_complete(previous);
        previous->value[SMCI_OBJECT_OBTAINED] = smci_object_obtained(previous);
        if (!previous->value[SMCI_RESPONSE_COMPLETE] || previous->value[SMCI_KERNEL_IOCTL_RC] ||
            previous->value[SMCI_REQUEST_RESULT] != previous->value[SMCI_OBJECT_RESULT]) { rc = -EPROTO; goto cleanup; }
        if (previous->value[SMCI_OBJECT_RESULT]) {
            if (previous->value[SMCI_OUTPUT_FD] != -1 || previous->value[SMCI_RETAINED_OBJECTS] ||
                previous->value[SMCI_RELEASE_SKIPPED]) rc = -EPROTO;
            goto cleanup;
        }
        if (!smci_contract_equal(&initial, &report) || !smci_contract_equal(&initial_open, &opened)) {
            rc = -EPROTO; goto cleanup;
        }
        for (unsigned i = 0; i < slot; ++i) {
            if (!smci_preopen_ready(reports[i])) { rc = -EPROTO; goto cleanup; }
            reports[i]->value[SMCI_STATUS_PENDING] = reports[i]->value[SMCI_CONSISTENCY_RC] = 0;
        }
        if (!smci_version_inactive(&version) || (slot == 3 && !smci_inactive(&keymaster))) { rc = -EPROTO; goto cleanup; }
        for (unsigned i = 0; i < SMCI_SLOT_COUNT; ++i) before[i] = *reports[i];
        if (slot == 3) opening_keymaster = 1; else getting_version = 1;
        uint64_t previous_ticket = slot == 3 ? app_ticket : km_ticket;
        uint64_t *accepted = slot == 3 ? &km_ticket : &version_ticket;
        struct smci_handoff *next = smci_extra_handoff(s, slot);
        if (!smci_extra_epoch_matches(s, slot, previous_ticket) || atomic_load(&next->request_epoch) ||
            atomic_load(&next->intent_epoch) || atomic_load(&next->intent_ticket) ||
            atomic_load(&next->ack_epoch) || atomic_load(&next->ack_ticket) || atomic_load(&next->rc)) {
            rc = -ESTALE; goto cleanup;
        }
        unsigned needs = slot == 3 ? SMCI_NEEDS_KEYMASTER_INTENT : SMCI_NEEDS_VERSION_INTENT;
        int phase = slot == 3 ? SMCI_WAIT_KEYMASTER_INTENT : SMCI_WAIT_VERSION_INTENT;
        previous->value[SMCI_PHASE] = current->value[SMCI_PHASE] = phase;
        previous->value[needs] = current->value[needs] = 1;
        for (unsigned i = 0; i < SMCI_SLOT_COUNT; ++i) smci_publish(slots[i], reports[i]);
        atomic_store_explicit(&next->request_epoch, previous_ticket, memory_order_release);
        rc = smci_wait_extra_ack(s, io, slot, deadline, previous_ticket, accepted);
        previous->value[needs] = current->value[needs] = 0;
        previous->value[SMCI_PHASE] = SMCI_STATUS; smci_publish(slots[slot - 1], previous);
        if (rc) goto cleanup;
        smci_admission_step(slots[slot], current, SMCI_ADMIT_RECHECK);
        rc = smci_read_chain_stable(io, &report, &opened, &app, &keymaster, &version, deadline);
        if (rc) goto cleanup;
        for (unsigned i = 0; i < SMCI_SLOT_COUNT; ++i) {
            if (!smci_contract_equal(&before[i], reports[i]) || (i < slot && !smci_preopen_ready(reports[i]))) {
                rc = -EPROTO; goto cleanup;
            }
        }
        if (!smci_version_inactive(&version) || (slot == 3 && !smci_inactive(&keymaster))) { rc = -EPROTO; goto cleanup; }
        current->value[SMCI_DRIVER_RC] = io->driver_bound(deadline);
        if (current->value[SMCI_DRIVER_RC] != 1) {
            rc = current->value[SMCI_DRIVER_RC] < 0 ? (int)current->value[SMCI_DRIVER_RC] : -ENODEV; goto cleanup;
        }
        int held[SMCI_SLOT_COUNT] = { rootfd, objectfd, appfd, keyfd, kmfd };
        smci_admission_step(slots[slot], current, SMCI_ADMIT_REQUEST);
        if (slot == 3) smci_keymaster_request(&request, args, current);
        else smci_version_request(&request, args, current, version_output);
        if (!smci_extra_ack_matches(s, slot, previous_ticket, *accepted)) { rc = -ESTALE; goto cleanup; }
        if (smci_chain_gate(s, *accepted, deadline, io->now())) { rc = -ECANCELED; goto cleanup; }
        smci_admission_step(slots[slot], current, SMCI_ADMIT_DEADLINE);
        if ((rc = smci_check_fds(io, held, slot + 1)) || (rc = smci_deadline(io, deadline))) goto cleanup;
        smci_admission_step(slots[slot], current, SMCI_ADMIT_OK);
        if (slot == 3) rc = smci_call_once(io, slots[slot], current, keyfd, held, 4, &request, args, &kmfd);
        else rc = smci_version_call_once(io, slots[slot], current, kmfd, &request, args, version_output);
        if (rc) goto cleanup;
        rc = smci_read_chain_stable(io, &report, &opened, &app, &keymaster, &version, deadline);
        if (rc) goto cleanup;
        for (unsigned i = 0; i < slot; ++i) {
            if (!smci_contract_equal(&before[i], reports[i]) || !smci_preopen_ready(reports[i])) { rc = -EPROTO; goto cleanup; }
        }
        if (slot == 4) rc = smci_version_consistency(&version);
        if (rc) goto cleanup;
    }
cleanup:
    report.value[SMCI_NEEDS_OPEN_INTENT] = 0;
    app.value[SMCI_NEEDS_APP_INTENT] = 0;
    opened.value[SMCI_NEEDS_APP_INTENT] = 0;
    for (unsigned i = 0; i < SMCI_SLOT_COUNT; ++i)
        reports[i]->value[SMCI_NEEDS_KEYMASTER_INTENT] = reports[i]->value[SMCI_NEEDS_VERSION_INTENT] = 0;
    if (getting_version) version.value[SMCI_RC] = rc;
    else if (opening_keymaster) keymaster.value[SMCI_RC] = rc;
    else if (getting_app) app.value[SMCI_RC] = rc;
    else if (opening) opened.value[SMCI_RC] = rc;
    else report.value[SMCI_RC] = rc;
    if (report.value[SMCI_ADMISSION_RC] == -EINPROGRESS) report.value[SMCI_ADMISSION_RC] = rc;
    if (opened.value[SMCI_ADMISSION_RC] == -EINPROGRESS) opened.value[SMCI_ADMISSION_RC] = rc;
    if (app.value[SMCI_ADMISSION_RC] == -EINPROGRESS) app.value[SMCI_ADMISSION_RC] = rc;
    if (keymaster.value[SMCI_ADMISSION_RC] == -EINPROGRESS) keymaster.value[SMCI_ADMISSION_RC] = rc;
    if (version.value[SMCI_ADMISSION_RC] == -EINPROGRESS) version.value[SMCI_ADMISSION_RC] = rc;
    /* Consume each distinct owned fd exactly once, even for EINTR. Kernel once
     * mode fences secure RELEASE on these close paths and keeps each TZ reference. */
    if (kmfd >= 0) {
        keymaster.value[SMCI_PHASE] = SMCI_CLOSE_OBJECT; smci_publish(&s->smci_keymaster, &keymaster);
        keymaster.value[SMCI_OBJECT_CLOSE_RC] = io->close(kmfd) ? smci_error() : 0;
        kmfd = -1;
        if (!keymaster.value[SMCI_RC]) keymaster.value[SMCI_RC] = keymaster.value[SMCI_OBJECT_CLOSE_RC];
    }
    if (keyfd >= 0) {
        app.value[SMCI_PHASE] = SMCI_CLOSE_OBJECT; smci_publish(&s->smci_app, &app);
        app.value[SMCI_OBJECT_CLOSE_RC] = io->close(keyfd) ? smci_error() : 0;
        keyfd = -1;
        if (!app.value[SMCI_RC]) app.value[SMCI_RC] = app.value[SMCI_OBJECT_CLOSE_RC];
    }
    if (appfd >= 0) {
        opened.value[SMCI_PHASE] = SMCI_CLOSE_OBJECT; smci_publish(&s->smci_open, &opened);
        opened.value[SMCI_OBJECT_CLOSE_RC] = io->close(appfd) ? smci_error() : 0;
        appfd = -1;
        if (!opened.value[SMCI_RC]) opened.value[SMCI_RC] = opened.value[SMCI_OBJECT_CLOSE_RC];
    }
    if (objectfd >= 0) {
        report.value[SMCI_PHASE] = SMCI_CLOSE_OBJECT; smci_publish(shared, &report);
        report.value[SMCI_OBJECT_CLOSE_RC] = io->close(objectfd) ? smci_error() : 0;
        objectfd = -1;
        if (!report.value[SMCI_RC]) report.value[SMCI_RC] = report.value[SMCI_OBJECT_CLOSE_RC];
    }
    if (rootfd >= 0) {
        report.value[SMCI_PHASE] = SMCI_CLOSE_DEVICE; smci_publish(shared, &report);
        report.value[SMCI_DEVICE_CLOSE_RC] = io->close(rootfd) ? smci_error() : 0;
        rootfd = -1;
        if (!report.value[SMCI_RC]) report.value[SMCI_RC] = report.value[SMCI_DEVICE_CLOSE_RC];
    }
    for (unsigned i = 0; i < SMCI_SLOT_COUNT; ++i) {
        reports[i]->value[SMCI_PHASE] = SMCI_STATUS; smci_publish(slots[i], reports[i]);
    }
    (void)smci_read_chain_stable(io, &report, &opened, &app, &keymaster, &version, deadline);
    int combined = 0;
    for (unsigned i = 0; i < SMCI_SLOT_COUNT; ++i) {
        reports[i]->value[SMCI_CONSISTENCY_RC] = i == 4 ? smci_version_consistency(reports[i]) : smci_consistency(reports[i]);
        if (!reports[i]->value[SMCI_RC]) reports[i]->value[SMCI_RC] = reports[i]->value[SMCI_CONSISTENCY_RC];
        if (!combined) combined = (int)reports[i]->value[SMCI_RC];
    }
    rc = smci_deadline(io, deadline);
    if (rc && !combined) {
        unsigned active = getting_version ? 4 : opening_keymaster ? 3 : getting_app ? 2 : opening ? 1 : 0;
        reports[active]->value[SMCI_RC] = rc; combined = rc;
    }
    for (unsigned i = 0; i < SMCI_SLOT_COUNT; ++i) {
        reports[i]->value[SMCI_PHASE] = reports[i]->value[SMCI_RC] ? SMCI_FAILED :
                                       !i || reports[i]->value[SMCI_IOCTL_CALLED] ? SMCI_DONE : SMCI_IDLE;
        smci_publish(slots[i], reports[i]);
    }
    return combined;
}

enum { SG_QTEE = 1024, SG_NOT_BEFORE = 2048 };
static unsigned smci_gate(const struct shared_state *s, int marker, uint64_t ticket, long long now)
{
    unsigned gate = qtee_gate(s, marker, ticket, now);
    if (now < SMCI_MIN_UPTIME_MS) gate |= SG_NOT_BEFORE;
    struct qtee_report qtee;
    if (qtee_snapshot(&s->qtee, &qtee) || qtee.value[QTEE_PHASE] != QTEE_DONE ||
        qtee.value[QTEE_RC] || !qtee_success(&qtee)) gate |= SG_QTEE;
    /* SMCI requires zero total RAM eviction, including after its intent ack. */
    if (atomic_load(&s->ring.head) > RAM_CAP) gate |= QG_RAM;
    if (now > s->deadline - SMCI_WORKER_MS) gate |= QG_BUDGET;
    return gate;
}
struct smci_watch {
    int attempted, killed, last_snapshot_rc, last_wait_rc, have_report;
    unsigned last_gate;
    pid_t pid;
    uint64_t ticket;
    long long deadline;
    struct smci_report last_report, last_open_report;
    int have_open_report, last_open_snapshot_rc, open_intent_started, open_acknowledged;
    uint64_t open_ticket;
    struct smci_report last_app_report;
    int have_app_report, last_app_snapshot_rc, app_intent_started, app_acknowledged;
    uint64_t app_ticket;
    struct smci_report last_keymaster_report, last_version_report;
    int have_keymaster_report, have_version_report, last_keymaster_snapshot_rc, last_version_snapshot_rc;
    int keymaster_intent_started, version_intent_started, keymaster_acknowledged, version_acknowledged;
    uint64_t keymaster_ticket, version_ticket;
};
static void smci_log_slot(struct shared_state *s, const struct smci_report *report, unsigned slot)
{
    static const char *const prefixes[SMCI_SLOT_COUNT] = { "SMCI_REGISTRATION", "SMCI_OPEN", "SMCI_APP", "SMCI_KEYMASTER", "SMCI_VERSION" };
    if (slot >= SMCI_SLOT_COUNT) return;
    const char *prefix = prefixes[slot];
    char payload_hex[2 * SMCI_PAYLOAD_CAP + 1] = "-";
    if (report->value[SMCI_PAYLOAD_LENGTH] > 0 && report->value[SMCI_PAYLOAD_LENGTH] <= SMCI_PAYLOAD_CAP) {
        static const char hex[] = "0123456789abcdef";
        size_t length = (size_t)report->value[SMCI_PAYLOAD_LENGTH];
        for (size_t i = 0; i < length; ++i) {
            payload_hex[2 * i] = hex[report->payload[i] >> 4];
            payload_hex[2 * i + 1] = hex[report->payload[i] & 15];
        }
        payload_hex[2 * length] = 0;
    }
    if (!slot) record_line(s, "SMCI_REGISTRATION_REQUEST action=REGISTERLEGACY op=1 counts=0x1001 argsize=16 bi=1 oo=1 request_rc=%lld payload_len=%lld payload_hex=%s uid=%lld euid=%lld time_ms=%lld clock=CLOCK_REALTIME wallclock_trust=unverified success_scope=clientenv_oo_only",
                (long long)report->value[SMCI_REQUEST_RC], (long long)report->value[SMCI_PAYLOAD_LENGTH], payload_hex,
                (long long)report->value[SMCI_REAL_UID], (long long)report->value[SMCI_EFFECTIVE_UID],
                (long long)report->value[SMCI_TIME_MS]);
    else if (slot == 1) record_line(s, "SMCI_OPEN_REQUEST action=ClientEnv.open uid=151 op=0 counts=0x1001 argsize=16 bi_bytes=4 payload_hex=%s request_rc=%lld success_scope=appclient_oo_only stop_at_oo=0 no_ta=0 next_stage_requires_intent=1",
                     payload_hex, (long long)report->value[SMCI_REQUEST_RC]);
    else if (slot == 2) record_line(s, "SMCI_APP_REQUEST action=AppClient.getAppObject app=keymaster64 op=0 counts=0x1001 argsize=16 bi_bytes=11 oo=1 payload_hex=%s request_rc=%lld success_scope=keymaster_app_object_only no_followup_method=0 next_stage_requires_intent=1 ta_load_restart_not_excluded=1",
                     payload_hex, (long long)report->value[SMCI_REQUEST_RC]);
    else if (slot == 3) record_line(s, "SMCI_KEYMASTER_REQUEST action=appobject.open uid=150 op=0 counts=0x1001 argsize=16 bi_bytes=4 oi=0 oo=1 payload_hex=%s request_rc=%lld success_scope=keymaster_interface_only",
                     payload_hex, (long long)report->value[SMCI_REQUEST_RC]);
    else record_line(s, "SMCI_VERSION_REQUEST action=Keymaster.GET_VERSION command=0x200 op=0 counts=0x11 argsize=16 bi_bytes=4 bo_capacity=40956 oi=0 oo=0 payload_hex=%s request_rc=%lld scope=raw_get_version_response",
                     payload_hex, (long long)report->value[SMCI_REQUEST_RC]);
    record_line(s, "%s_STATUS phase=%lld rc=%lld params_rc=%lld once=%lld stage=%lld host_rc=%lld object_result=%lld raw_response=%llu data=%lld attempted=%lld quarantined=%lld kernel_ioctl_rc=%lld retained_shm=%lld retained_objects=%lld release_skipped=%lld driver_bound_rc=%lld",
                prefix, (long long)report->value[SMCI_PHASE], (long long)report->value[SMCI_RC],
                (long long)report->value[SMCI_PARAMS_RC], (long long)report->value[SMCI_ONCE],
                (long long)report->value[SMCI_STAGE], (long long)report->value[SMCI_HOST_RC],
                (long long)report->value[SMCI_OBJECT_RESULT], (unsigned long long)report->raw_response,
                (long long)report->value[SMCI_DATA], (long long)report->value[SMCI_ATTEMPTED],
                (long long)report->value[SMCI_QUARANTINED], (long long)report->value[SMCI_KERNEL_IOCTL_RC],
                (long long)report->value[SMCI_RETAINED_SHM], (long long)report->value[SMCI_RETAINED_OBJECTS],
                (long long)report->value[SMCI_RELEASE_SKIPPED], (long long)report->value[SMCI_DRIVER_RC]);
    record_line(s, "%s_ADMISSION step=%lld rc=%lld groups_rc=%lld group_count=%lld required_gid=%u device_number_rc=%lld device_parse_rc=%lld open_rc=%lld fstat_rc=%lld node_rc=%lld node_uid=%lld node_gid=%lld node_mode=0%llo node_dev=%lld:%lld inherited_seed=1 postpolicy_setgroups=0",
                prefix, (long long)report->value[SMCI_ADMISSION_STEP], (long long)report->value[SMCI_ADMISSION_RC],
                (long long)report->value[SMCI_GROUPS_RC], (long long)report->value[SMCI_GROUP_COUNT], SMCI_DEVICE_GID,
                (long long)report->value[SMCI_DEVICE_NUMBER_RC], (long long)report->value[SMCI_DEVICE_PARSE_RC],
                (long long)report->value[SMCI_OPEN_RC], (long long)report->value[SMCI_FSTAT_RC],
                (long long)report->value[SMCI_NODE_RC], (long long)report->value[SMCI_NODE_UID],
                (long long)report->value[SMCI_NODE_GID], (unsigned long long)report->value[SMCI_NODE_MODE],
                (long long)report->value[SMCI_NODE_MAJOR], (long long)report->value[SMCI_NODE_MINOR]);
    if (slot == 4) {
        record_line(s, "SMCI_VERSION_RESULT ioctl_called=%lld ioctl_rc=%lld errno=%lld req_result=%lld transport_complete=%lld object_success=%lld copyouts_complete=%lld parse_rc=%lld parsed=%lld version_valid=%lld command_success=%lld query_failed=%d status_pending=%lld consistency_rc=%lld stable=%lld record_final=%d repeat=0 scope=raw_get_version_response",
                    (long long)report->value[SMCI_IOCTL_CALLED], (long long)report->value[SMCI_IOCTL_RC],
                    (long long)report->value[SMCI_IOCTL_ERRNO], (long long)report->value[SMCI_REQUEST_RESULT],
                    (long long)report->value[SMCI_RESPONSE_COMPLETE], (long long)report->value[SMCI_OBJECT_SUCCESS],
                    (long long)report->value[SMCI_COPYOUTS_COMPLETE], (long long)report->value[SMCI_VERSION_PARSE_RC],
                    (long long)report->value[SMCI_VERSION_PARSED], (long long)report->value[SMCI_VERSION_VALID],
                    (long long)report->value[SMCI_VERSION_VALID],
                    report->value[SMCI_VERSION_PARSED] == 1 && report->value[SMCI_COPYOUTS_COMPLETE] == 1 &&
                    !report->value[SMCI_CONSISTENCY_RC] && report->value[SMCI_USER_COMMAND_STATUS] != 0,
                    (long long)report->value[SMCI_STATUS_PENDING], (long long)report->value[SMCI_CONSISTENCY_RC],
                    (long long)report->value[SMCI_STATUS_STABLE],
                    report->value[SMCI_PHASE] == SMCI_DONE || report->value[SMCI_PHASE] == SMCI_FAILED);
        record_line(s, "SMCI_VERSION_RESPONSE response_size=%lld command_status=%lld word0=%lld word1=%lld word2=%lld word3=%lld version_valid=%lld decoded_bytes_max=20 arbitrary_tail_logged=0",
                    (long long)report->value[SMCI_USER_RESPONSE_SIZE], (long long)report->value[SMCI_USER_COMMAND_STATUS],
                    (long long)report->value[SMCI_USER_WORD0], (long long)report->value[SMCI_USER_WORD1],
                    (long long)report->value[SMCI_USER_WORD2], (long long)report->value[SMCI_USER_WORD3],
                    (long long)report->value[SMCI_VERSION_VALID]);
        record_line(s, "SMCI_VERSION_KERNEL_RESPONSE response_size=%lld command_status=%lld word0=%lld word1=%lld word2=%lld word3=%lld valid=%lld needs_version_intent=%lld",
                    (long long)report->value[SMCI_KVERSION_SIZE], (long long)report->value[SMCI_KVERSION_STATUS],
                    (long long)report->value[SMCI_KVERSION_WORD0], (long long)report->value[SMCI_KVERSION_WORD1],
                    (long long)report->value[SMCI_KVERSION_WORD2], (long long)report->value[SMCI_KVERSION_WORD3],
                    (long long)report->value[SMCI_KVERSION_VALID], (long long)report->value[SMCI_NEEDS_VERSION_INTENT]);
        return;
    }
    record_line(s, "%s_RESULT ioctl_called=%lld ioctl_rc=%lld errno=%lld req_result=%lld output_fd=%lld output_valid=%lld output_check_rc=%lld object_close_rc=%lld device_close_rc=%lld response_complete=%lld object_obtained=%lld service_success_not_inferred=1 obtained_tz_reference_retained_until_reboot=1 repeat=0",
                prefix, (long long)report->value[SMCI_IOCTL_CALLED], (long long)report->value[SMCI_IOCTL_RC],
                (long long)report->value[SMCI_IOCTL_ERRNO], (long long)report->value[SMCI_REQUEST_RESULT],
                (long long)report->value[SMCI_OUTPUT_FD], (long long)report->value[SMCI_OUTPUT_VALID],
                (long long)report->value[SMCI_OUTPUT_CHECK_RC], (long long)report->value[SMCI_OBJECT_CLOSE_RC],
                (long long)report->value[SMCI_DEVICE_CLOSE_RC], (long long)report->value[SMCI_RESPONSE_COMPLETE],
                (long long)report->value[SMCI_OBJECT_OBTAINED]);
    if (slot == 2) record_line(s, "SMCI_APP_EVIDENCE stable=%lld status_pending=%lld consistency_rc=%lld output_owned=%lld needs_app_intent=%lld success_scope=keymaster_app_object_only no_followup_method=0 next_stage_requires_intent=1 ta_load_restart_not_excluded=1",
                (long long)report->value[SMCI_STATUS_STABLE], (long long)report->value[SMCI_STATUS_PENDING],
                (long long)report->value[SMCI_CONSISTENCY_RC], (long long)report->value[SMCI_OUTPUT_OWNED],
                (long long)report->value[SMCI_NEEDS_APP_INTENT]);
    else if (slot == 3) record_line(s, "SMCI_KEYMASTER_EVIDENCE stable=%lld status_pending=%lld consistency_rc=%lld output_owned=%lld needs_keymaster_intent=%lld needs_version_intent=%lld record_final=%d success_scope=keymaster_interface_only",
                (long long)report->value[SMCI_STATUS_STABLE], (long long)report->value[SMCI_STATUS_PENDING],
                (long long)report->value[SMCI_CONSISTENCY_RC], (long long)report->value[SMCI_OUTPUT_OWNED],
                (long long)report->value[SMCI_NEEDS_KEYMASTER_INTENT], (long long)report->value[SMCI_NEEDS_VERSION_INTENT],
                report->value[SMCI_PHASE] == SMCI_DONE || report->value[SMCI_PHASE] == SMCI_FAILED);
    else record_line(s, "%s_EVIDENCE stable=%lld status_pending=%lld consistency_rc=%lld output_owned=%lld needs_open_intent=%lld",
                prefix, (long long)report->value[SMCI_STATUS_STABLE], (long long)report->value[SMCI_STATUS_PENDING],
                (long long)report->value[SMCI_CONSISTENCY_RC], (long long)report->value[SMCI_OUTPUT_OWNED],
                (long long)report->value[SMCI_NEEDS_OPEN_INTENT]);
}
static void smci_log_report(struct shared_state *s, struct smci_watch *watch)
{
    struct smci_shared *slots[SMCI_SLOT_COUNT] = { &s->smci, &s->smci_open, &s->smci_app, &s->smci_keymaster, &s->smci_version };
    struct smci_report *last_reports[SMCI_SLOT_COUNT] = { &watch->last_report, &watch->last_open_report,
        &watch->last_app_report, &watch->last_keymaster_report, &watch->last_version_report };
    int *have_reports[SMCI_SLOT_COUNT] = { &watch->have_report, &watch->have_open_report,
        &watch->have_app_report, &watch->have_keymaster_report, &watch->have_version_report };
    int *last_rcs[SMCI_SLOT_COUNT] = { &watch->last_snapshot_rc, &watch->last_open_snapshot_rc,
        &watch->last_app_snapshot_rc, &watch->last_keymaster_snapshot_rc, &watch->last_version_snapshot_rc };
    static const char *const prefixes[SMCI_SLOT_COUNT] = { "SMCI_REGISTRATION", "SMCI_OPEN", "SMCI_APP", "SMCI_KEYMASTER", "SMCI_VERSION" };
    for (unsigned slot = 0; slot < SMCI_SLOT_COUNT; ++slot) {
        struct smci_report report;
        struct smci_report *last = last_reports[slot];
        int *have = have_reports[slot], *last_rc = last_rcs[slot];
        int rc = smci_snapshot(slots[slot], &report);
        if (rc) {
            if (rc != *last_rc) record_line(s, "%s_STATUS_UNAVAILABLE rc=%d status_pending=1",
                                           prefixes[slot], rc);
            *last_rc = rc; continue;
        }
        *last_rc = 0;
        if (*have && !memcmp(&report, last, sizeof(report))) continue;
        smci_log_slot(s, &report, slot);
        /* Snapshot clears all padding, and memcpy retains it for byte comparison. */
        memcpy(last, &report, sizeof(*last)); *have = 1;
    }
}
/* Collector only: registration records precede this distinct OPEN intent. Its
 * end ticket is published once, then acknowledged only after writer fsync. */
static void smci_open_intent_step(struct shared_state *s, struct smci_watch *watch, long long now)
{
    struct smci_handoff *h = &s->smci_handoff;
    if (!watch->attempted || watch->pid <= 0 || watch->killed || watch->open_acknowledged || atomic_load(&h->rc)) return;
    uint64_t requested = atomic_load_explicit(&h->request_epoch, memory_order_acquire);
    if (!requested) return;
    int rc = 0;
    uint64_t epoch = watch->ticket;
    if (!epoch || requested != epoch || atomic_load(&h->epoch) != epoch) { rc = -ESTALE; goto fail; }
    struct smci_report report;
    if (smci_snapshot(&s->smci, &report)) return;
    if (report.value[SMCI_PHASE] != SMCI_WAIT_OPEN_INTENT || report.value[SMCI_NEEDS_OPEN_INTENT] != 1) return;
    if (!smci_preopen_ready(&report)) { rc = -EPROTO; goto fail; }
    if (!watch->open_intent_started) {
        if (atomic_load(&h->intent_epoch) || atomic_load(&h->intent_ticket) ||
            atomic_load(&h->ack_epoch) || atomic_load(&h->ack_ticket)) { rc = -ESTALE; goto fail; }
        if (smci_chain_gate(s, 0, watch->deadline, now)) { rc = -ECANCELED; goto fail; }
        watch->open_intent_started = 1;
        uint64_t before = atomic_load(&s->ring.head);
        smci_log_slot(s, &report, 0);
        record_line(s, "SMCI_OPEN_INTENT action=ClientEnv.open uid=151 op=0 counts=0x1001 argsize=16 bi_bytes=4 payload_hex=97000000 epoch=%llu clientenv_fd=%lld once=1 durable_ack_required=1 stop_at_oo=0 no_ta=0 next_stage_requires_intent=1",
                    (unsigned long long)epoch, (long long)report.value[SMCI_OUTPUT_FD]);
        watch->open_ticket = atomic_load(&s->ring.head);
        if (watch->open_ticket <= before || watch->open_ticket <= epoch || watch->open_ticket > RAM_CAP) {
            rc = -EOVERFLOW; goto fail;
        }
        atomic_store(&h->intent_epoch, epoch);
        atomic_store_explicit(&h->intent_ticket, watch->open_ticket, memory_order_release);
        return;
    }
    uint64_t ticket = atomic_load_explicit(&h->intent_ticket, memory_order_acquire);
    if (!watch->open_ticket || ticket != watch->open_ticket || atomic_load(&h->intent_epoch) != epoch ||
        atomic_load(&h->ack_epoch) || atomic_load(&h->ack_ticket)) { rc = -ESTALE; goto fail; }
    unsigned gate = smci_chain_gate(s, ticket, watch->deadline, now);
    if (gate & ~QG_INTENT) { rc = -ECANCELED; goto fail; }
    if (gate) return;
    /* Seed a distinct third-stage epoch before releasing the OPEN ACK. */
    struct smci_app_handoff *app_h = &s->smci_app_handoff;
    if (atomic_load(&app_h->epoch) || atomic_load(&app_h->request_epoch) ||
        atomic_load(&app_h->intent_epoch) || atomic_load(&app_h->intent_ticket) ||
        atomic_load(&app_h->ack_epoch) || atomic_load(&app_h->ack_ticket) || atomic_load(&app_h->rc)) {
        rc = -ESTALE; goto fail;
    }
    atomic_store_explicit(&app_h->epoch, ticket, memory_order_release);
    /* No other producer can move the ticket or reuse this transaction. */
    atomic_store(&h->ack_epoch, epoch);
    atomic_store_explicit(&h->ack_ticket, ticket, memory_order_release);
    watch->open_acknowledged = 1;
    record_line(s, "SMCI_OPEN_ACK epoch=%llu ticket=%llu durable=%llu whole_chain_deadline_ms=%lld",
                (unsigned long long)epoch, (unsigned long long)ticket,
                (unsigned long long)atomic_load(&s->durable_cursor), watch->deadline);
    return;
fail:
    atomic_store_explicit(&h->rc, rc, memory_order_release);
    record_line(s, "SMCI_OPEN_INTENT_FAILED rc=%d epoch=%llu ticket=%llu repeat=0",
                rc, (unsigned long long)epoch, (unsigned long long)watch->open_ticket);
}

/* Collector alone appends the AppClient proof and third intent, and only the
 * writer can advance durable_cursor beyond that independent ticket. */
static void smci_app_intent_step(struct shared_state *s, struct smci_watch *watch, long long now)
{
    struct smci_app_handoff *h = &s->smci_app_handoff;
    if (!watch->attempted || watch->pid <= 0 || watch->killed || watch->app_acknowledged || atomic_load(&h->rc)) return;
    uint64_t requested = atomic_load_explicit(&h->request_epoch, memory_order_acquire);
    if (!requested) return;
    int rc = 0;
    uint64_t epoch = watch->open_ticket;
    if (!watch->open_acknowledged || requested != epoch ||
        !smci_ack_matches(&s->smci_handoff, watch->ticket, epoch) ||
        !smci_app_epoch_matches(s, epoch)) { rc = -ESTALE; goto fail; }
    struct smci_report report, opened, app;
    if (smci_snapshot(&s->smci, &report) || smci_snapshot(&s->smci_open, &opened) ||
        smci_snapshot(&s->smci_app, &app)) return;
    if (opened.value[SMCI_PHASE] != SMCI_WAIT_APP_INTENT || opened.value[SMCI_NEEDS_APP_INTENT] != 1 ||
        app.value[SMCI_PHASE] != SMCI_WAIT_APP_INTENT || app.value[SMCI_NEEDS_APP_INTENT] != 1) return;
    if (!smci_preopen_ready(&report) || !smci_preopen_ready(&opened) ||
        report.value[SMCI_STATUS_PENDING] || report.value[SMCI_CONSISTENCY_RC] ||
        opened.value[SMCI_STATUS_PENDING] || opened.value[SMCI_CONSISTENCY_RC] ||
        report.value[SMCI_OUTPUT_FD] == opened.value[SMCI_OUTPUT_FD] ||
        !smci_inactive(&app) || app.value[SMCI_STATUS_STABLE] != 1 ||
        app.value[SMCI_IOCTL_CALLED] || app.value[SMCI_OUTPUT_OWNED] || app.value[SMCI_OUTPUT_FD] != -1) {
        rc = -EPROTO; goto fail;
    }
    if (!watch->app_intent_started) {
        if (atomic_load(&h->intent_epoch) || atomic_load(&h->intent_ticket) ||
            atomic_load(&h->ack_epoch) || atomic_load(&h->ack_ticket)) { rc = -ESTALE; goto fail; }
        if (smci_chain_gate(s, epoch, watch->deadline, now)) { rc = -ECANCELED; goto fail; }
        watch->app_intent_started = 1;
        uint64_t before = atomic_load(&s->ring.head);
        smci_log_slot(s, &opened, 1);
        record_line(s, "SMCI_APP_INTENT action=AppClient.getAppObject app=keymaster64 op=0 counts=0x1001 argsize=16 bi_bytes=11 oo=1 payload_hex=6b65796d61737465723634 epoch=%llu appclient_fd=%lld once=1 durable_ack_required=1 success_scope=keymaster_app_object_only no_followup_method=0 next_stage_requires_intent=1 ta_load_restart_not_excluded=1",
                    (unsigned long long)epoch, (long long)opened.value[SMCI_OUTPUT_FD]);
        watch->app_ticket = atomic_load(&s->ring.head);
        if (watch->app_ticket <= before || watch->app_ticket <= epoch || watch->app_ticket > RAM_CAP) {
            rc = -EOVERFLOW; goto fail;
        }
        atomic_store(&h->intent_epoch, epoch);
        atomic_store_explicit(&h->intent_ticket, watch->app_ticket, memory_order_release);
        return;
    }
    uint64_t ticket = atomic_load_explicit(&h->intent_ticket, memory_order_acquire);
    if (!watch->app_ticket || ticket != watch->app_ticket || ticket <= epoch ||
        atomic_load(&h->intent_epoch) != epoch || atomic_load(&h->ack_epoch) || atomic_load(&h->ack_ticket)) {
        rc = -ESTALE; goto fail;
    }
    unsigned gate = smci_chain_gate(s, ticket, watch->deadline, now);
    if (gate & ~QG_INTENT) { rc = -ECANCELED; goto fail; }
    if (gate) return;
    if (!smci_handoff_empty(&s->smci_keymaster_handoff)) { rc = -ESTALE; goto fail; }
    atomic_store_explicit(&s->smci_keymaster_handoff.epoch, ticket, memory_order_release);
    atomic_store(&h->ack_epoch, epoch);
    atomic_store_explicit(&h->ack_ticket, ticket, memory_order_release);
    watch->app_acknowledged = 1;
    record_line(s, "SMCI_APP_ACK epoch=%llu ticket=%llu durable=%llu whole_chain_deadline_ms=%lld success_scope=keymaster_app_object_only no_followup_method=0 next_stage_requires_intent=1",
                (unsigned long long)epoch, (unsigned long long)ticket,
                (unsigned long long)atomic_load(&s->durable_cursor), watch->deadline);
    return;
fail:
    atomic_store_explicit(&h->rc, rc, memory_order_release);
    record_line(s, "SMCI_APP_INTENT_FAILED rc=%d epoch=%llu ticket=%llu success_scope=keymaster_app_object_only no_followup_method=0 next_stage_requires_intent=1 repeat=0",
                rc, (unsigned long long)epoch, (unsigned long long)watch->app_ticket);
}
/* Collector-only durable intent: the preceding ACK is this transaction's epoch.
 * All report proofs are stable held objects; the worker rechecks their real FD
 * flags immediately before the next one-shot ioctl. */
static void smci_extra_intent_step(struct shared_state *s, struct smci_watch *watch, unsigned slot, long long now)
{
    if (slot != 3 && slot != 4) return;
    struct smci_handoff *h = smci_extra_handoff(s, slot);
    int *started = slot == 3 ? &watch->keymaster_intent_started : &watch->version_intent_started;
    int *acknowledged = slot == 3 ? &watch->keymaster_acknowledged : &watch->version_acknowledged;
    uint64_t *saved_ticket = slot == 3 ? &watch->keymaster_ticket : &watch->version_ticket;
    const char *prefix = slot == 3 ? "SMCI_KEYMASTER" : "SMCI_VERSION";
    if (!watch->attempted || watch->pid <= 0 || watch->killed || *acknowledged || atomic_load(&h->rc)) return;
    uint64_t requested = atomic_load_explicit(&h->request_epoch, memory_order_acquire);
    if (!requested) return;
    int rc = 0;
    uint64_t epoch = slot == 3 ? watch->app_ticket : watch->keymaster_ticket;
    if (!(slot == 3 ? watch->app_acknowledged : watch->keymaster_acknowledged) ||
        requested != epoch || !smci_extra_epoch_matches(s, slot, epoch)) { rc = -ESTALE; goto fail; }
    struct smci_shared *slots[SMCI_SLOT_COUNT] = { &s->smci, &s->smci_open, &s->smci_app, &s->smci_keymaster, &s->smci_version };
    struct smci_report reports[SMCI_SLOT_COUNT];
    for (unsigned i = 0; i < SMCI_SLOT_COUNT; ++i) if (smci_snapshot(slots[i], &reports[i])) return;
    unsigned needs = slot == 3 ? SMCI_NEEDS_KEYMASTER_INTENT : SMCI_NEEDS_VERSION_INTENT;
    int phase = slot == 3 ? SMCI_WAIT_KEYMASTER_INTENT : SMCI_WAIT_VERSION_INTENT;
    if (reports[slot - 1].value[SMCI_PHASE] != phase || reports[slot - 1].value[needs] != 1 ||
        reports[slot].value[SMCI_PHASE] != phase || reports[slot].value[needs] != 1) return;
    for (unsigned i = 0; i < slot; ++i) {
        if (!smci_preopen_ready(&reports[i]) || reports[i].value[SMCI_STATUS_PENDING] ||
            reports[i].value[SMCI_CONSISTENCY_RC]) { rc = -EPROTO; goto fail; }
        for (unsigned j = 0; j < i; ++j) if (reports[i].value[SMCI_OUTPUT_FD] == reports[j].value[SMCI_OUTPUT_FD]) {
            rc = -EPROTO; goto fail;
        }
    }
    for (unsigned i = slot; i < SMCI_SLOT_COUNT; ++i) {
        if (!(i == 4 ? smci_version_inactive(&reports[i]) : smci_inactive(&reports[i])) ||
            reports[i].value[SMCI_STATUS_STABLE] != 1 || reports[i].value[SMCI_IOCTL_CALLED] ||
            reports[i].value[SMCI_OUTPUT_OWNED] || reports[i].value[SMCI_OUTPUT_FD] != -1) { rc = -EPROTO; goto fail; }
    }
    if (!*started) {
        if (atomic_load(&h->intent_epoch) || atomic_load(&h->intent_ticket) ||
            atomic_load(&h->ack_epoch) || atomic_load(&h->ack_ticket)) { rc = -ESTALE; goto fail; }
        if (smci_chain_gate(s, epoch, watch->deadline, now)) { rc = -ECANCELED; goto fail; }
        *started = 1;
        uint64_t before = atomic_load(&s->ring.head);
        smci_log_slot(s, &reports[slot - 1], slot - 1);
        if (slot == 3)
            record_line(s, "SMCI_KEYMASTER_INTENT action=appobject.open uid=150 op=0 counts=0x1001 argsize=16 bi_bytes=4 oi=0 oo=1 payload_hex=96000000 epoch=%llu app_object_fd=%lld once=1 durable_ack_required=1 whole_chain_deadline_ms=%lld success_scope=keymaster_interface_only",
                        (unsigned long long)epoch, (long long)reports[slot - 1].value[SMCI_OUTPUT_FD], watch->deadline);
        else
            record_line(s, "SMCI_VERSION_INTENT action=Keymaster.GET_VERSION command=0x200 op=0 counts=0x11 argsize=16 bi_bytes=4 bo_capacity=40956 oi=0 oo=0 payload_hex=00020000 epoch=%llu keymaster_fd=%lld once=1 durable_ack_required=1 whole_chain_deadline_ms=%lld scope=raw_get_version_response",
                        (unsigned long long)epoch, (long long)reports[slot - 1].value[SMCI_OUTPUT_FD], watch->deadline);
        *saved_ticket = atomic_load(&s->ring.head);
        if (*saved_ticket <= before || *saved_ticket <= epoch || *saved_ticket > RAM_CAP) { rc = -EOVERFLOW; goto fail; }
        atomic_store(&h->intent_epoch, epoch);
        atomic_store_explicit(&h->intent_ticket, *saved_ticket, memory_order_release);
        return;
    }
    uint64_t ticket = atomic_load_explicit(&h->intent_ticket, memory_order_acquire);
    if (!*saved_ticket || ticket != *saved_ticket || ticket <= epoch ||
        atomic_load(&h->intent_epoch) != epoch || atomic_load(&h->ack_epoch) || atomic_load(&h->ack_ticket)) {
        rc = -ESTALE; goto fail;
    }
    unsigned gate = smci_chain_gate(s, ticket, watch->deadline, now);
    if (gate & ~QG_INTENT) { rc = -ECANCELED; goto fail; }
    if (gate) return;
    if (slot == 3) {
        if (!smci_handoff_empty(&s->smci_version_handoff)) { rc = -ESTALE; goto fail; }
        atomic_store_explicit(&s->smci_version_handoff.epoch, ticket, memory_order_release);
    }
    atomic_store(&h->ack_epoch, epoch);
    atomic_store_explicit(&h->ack_ticket, ticket, memory_order_release);
    *acknowledged = 1;
    record_line(s, "%s_ACK epoch=%llu ticket=%llu durable=%llu whole_chain_deadline_ms=%lld",
                prefix, (unsigned long long)epoch, (unsigned long long)ticket,
                (unsigned long long)atomic_load(&s->durable_cursor), watch->deadline);
    return;
fail:
    atomic_store_explicit(&h->rc, rc, memory_order_release);
    record_line(s, "%s_INTENT_FAILED rc=%d epoch=%llu ticket=%llu repeat=0",
                prefix, rc, (unsigned long long)epoch, (unsigned long long)*saved_ticket);
}
static void smci_cancel(struct shared_state *s, struct smci_watch *watch, const char *reason)
{
    if (watch->pid <= 0 || watch->killed) return;
    watch->killed = 1;
    int status = 0, kill_rc = kill(watch->pid, SIGKILL) ? -errno : 0;
    pid_t reaped = waitpid(watch->pid, &status, WNOHANG);
    int wait_rc = reaped < 0 ? -errno : 0;
    record_line(s, "SMCI_WORKER_CANCEL reason=%s pid=%ld kill_rc=%d wait_rc=%d pending=%d status=%d firmware_may_outlive_kill=1 repeat=0",
                reason, (long)watch->pid, kill_rc, wait_rc,
                reaped == 0 || (reaped < 0 && wait_rc != -ECHILD), status);
    if (reaped == watch->pid || wait_rc == -ECHILD) watch->pid = -1;
}
static void smci_step(struct shared_state *s, struct smci_watch *watch, int marker, int control, int kfd)
{
    long long now = now_ms();
    if (watch->pid > 0) {
        int status = 0;
        pid_t reaped = waitpid(watch->pid, &status, WNOHANG);
        if (reaped == watch->pid) {
            record_line(s, "SMCI_WORKER_EXIT pid=%ld status=%d killed=%d repeat=0", (long)watch->pid, status, watch->killed);
            watch->pid = -1;
        } else if (reaped < 0 && errno != EINTR) {
            int rc = -errno;
            if (rc != watch->last_wait_rc) record_line(s, "SMCI_WORKER_WAIT_ERROR pid=%ld rc=%d repeat=0", (long)watch->pid, rc);
            watch->last_wait_rc = rc;
            if (rc == -ECHILD) watch->pid = -1;
        }
        if (watch->pid > 0 && (now <= 0 || now >= watch->deadline)) smci_cancel(s, watch, "deadline");
    }
    if (watch->attempted) {
        smci_log_report(s, watch);
        smci_open_intent_step(s, watch, now_ms());
        smci_app_intent_step(s, watch, now_ms());
        smci_extra_intent_step(s, watch, 3, now_ms());
        smci_extra_intent_step(s, watch, 4, now_ms());
        return;
    }
    unsigned gate = smci_gate(s, marker, watch->ticket, now);
    if (gate != watch->last_gate) {
        record_line(s, "SMCI_GATE mask=0x%x no_trigger=%d qtee_missing=%d writer_open=%d sync_missing=%d drops=%llu ram_evicted=%d ticket=%llu durable=%llu intent_pending=%d not_before_ms=%lld uptime_ms=%lld not_before_pending=%d observation_window=pre_request",
                    gate, !!(gate & QG_NO_MARKER), !!(gate & SG_QTEE), !(gate & QG_WRITER),
                    !!(gate & QG_SYNC), (unsigned long long)atomic_load(&s->disk_drops), !!(gate & QG_RAM),
                    (unsigned long long)watch->ticket, (unsigned long long)atomic_load(&s->durable_cursor),
                    !!(gate & QG_INTENT), SMCI_MIN_UPTIME_MS, now, !!(gate & SG_NOT_BEFORE));
        watch->last_gate = gate;
    }
    if (gate) return;
    if (!watch->ticket) {
        uint64_t before = atomic_load(&s->ring.head);
        record_line(s, "SMCI_PROBE_INTENT action=REGISTERLEGACY_root op=1 counts=0x1001 once=1 durable_ack_required=1");
        watch->ticket = atomic_load(&s->ring.head);
        if (watch->ticket <= before) { watch->attempted = 1; record_line(s, "SMCI_INTENT_FAILED repeat=0"); }
        return;
    }
    watch->attempted = 1; watch->deadline = now + SMCI_WORKER_MS;
    atomic_store_explicit(&s->smci_handoff.epoch, watch->ticket, memory_order_release);
    watch->pid = fork();
    if (!watch->pid) {
        if (control >= 0) close(control);
        if (kfd >= 0) close(kfd);
        int rc = smci_worker(s, &smci_syscalls, &credential_syscalls, watch->deadline, watch->ticket);
        _exit(rc ? 1 : 0);
    }
    if (watch->pid < 0) record_line(s, "SMCI_WORKER_FORK_FAILED rc=%d repeat=0", -errno);
    else record_line(s, "SMCI_WORKER_START pid=%ld deadline_ms=%lld ticket=%llu durable=%llu drops=%llu",
                     (long)watch->pid, watch->deadline, (unsigned long long)watch->ticket,
                     (unsigned long long)atomic_load(&s->durable_cursor),
                     (unsigned long long)atomic_load(&s->disk_drops));
}

struct r70_bridge_arg { struct shared_state *shared; long long deadline; };
static int r70_bridge_child(void *arg)
{
    struct r70_bridge_arg *a = arg;
    int flag = 0;
    int rc = qtee_read_value(QTEE_PARAM_ROOT "r70_fail_stop", 1, &flag, a->deadline);
    if (rc || flag != 1) return rc ? rc : -EPROTO;
    rc = qtee_read_value(QTEE_PARAM_ROOT "handoff_shmbridge_quarantined", 1, &flag, a->deadline);
    if (rc || flag != 0) return rc ? rc : -EPROTO;
    rc = qtee_worker(&a->shared->qtee, a->deadline);
    if (rc) return rc;
    rc = qtee_read_value(QTEE_PARAM_ROOT "handoff_shmbridge_quarantined", 1, &flag, a->deadline);
    if (rc || flag != 0) return rc ? rc : -EPROTO;
    rc = qtee_read_value(QTEE_PARAM_ROOT "shmbridge_pool_ready", 1, &flag, a->deadline);
    return rc ? rc : flag == 1 ? 0 : -EPROTO;
}
static int r70_activate_bridge(struct shared_state *s, long long setup_deadline)
{
    long long stamp_end = now_ms() + BOOTSTRAP_ACTION_MS;
    if (stamp_end > setup_deadline) stamp_end = setup_deadline;
    struct bootstrap_result stamp = bootstrap_stamp_bounded(0xd2, stamp_end, s->run_token);
    record_line(s, "R70_EARLY_BRIDGE_INTENT sdam_stage=210 rc=%d pending=%d once=1", stamp.rc, stamp.pending);
    if (stamp.rc || stamp.pending) return stamp.rc ? stamp.rc : -EIO;
    long long deadline = now_ms() + QTEE_WORKER_MS;
    if (deadline > setup_deadline) deadline = setup_deadline;
    struct r70_bridge_arg arg = { s, deadline };
    struct bootstrap_result r = bounded_bootstrap_mode(r70_bridge_child, &arg, deadline, 1);
    record_line(s, "R70_EARLY_BRIDGE_RESULT rc=%d pending=%d retain_on_timeout=1 repeat=0", r.rc, r.pending);
    if (r.rc || r.pending) return r.rc ? r.rc : -EIO;
    record_line(s, "R70_EARLY_BRIDGE_READY before_android_modules=1");
    return 0;
}

static void collector(int control, const char *run_id, int run_id_rc, long long setup_deadline)
{
    /* Bounded BSS avoids large stack frames; only actual payload pages are touched. */
    static struct stage_rc_image stage[STAGE_PAYLOAD_COUNT];
    int fds[BOOTSTRAP_MODULE_COUNT], rcdir = -1, kfd = -1, boot_rc, writer_status;
    if (run_id_rc || !valid_id(run_id)) { control_send(control, CONTROL_READY, run_id_rc ? run_id_rc : -EINVAL); _exit(1); }
    int rc = 0;
    size_t payload_total = 0;
    for (unsigned i = 0; !rc && i < STAGE_PAYLOAD_COUNT; ++i) {
        rc = preload_stage_rc(stage_payload_names[i], &stage[i], setup_deadline);
        if (!rc && stage[i].size > STAGE_PAYLOAD_TOTAL_CAP - payload_total) rc = -EFBIG;
        if (!rc) payload_total += stage[i].size;
    }
    for (unsigned i = 0; i < BOOTSTRAP_MODULE_COUNT; ++i) fds[i] = -1;
    for (unsigned i = 0; !rc && i < BOOTSTRAP_MODULE_COUNT; ++i) {
        char path[128];
        snprintf(path, sizeof(path), "/lib/modules/%s", bootstrap_modules[i]);
        fds[i] = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
        if (fds[i] < 0) { rc = -errno; break; }
    }
    r73_slock_fd = open("/lib/modules/sensorlock.ko", O_RDONLY | O_CLOEXEC); /* optional */
    r73_vidc_fd = open("/lib/modules/msm_video.ko", O_RDONLY | O_CLOEXEC); /* optional */
    r73_btf_fd = open("/lib/modules/r73_btf.ko", O_RDONLY | O_CLOEXEC); /* optional */
    r73_ccfg_fd = open("/lib/modules/r73_compat_config.ko", O_RDONLY | O_CLOEXEC); /* optional */
    r73_wlan_fd = open("/lib/modules/wlan.ko", O_RDONLY | O_CLOEXEC); /* optional */
    r73_nosusp_fd = open("/lib/modules/r73_nosuspend.ko", O_RDONLY | O_CLOEXEC); /* optional */
    if (!rc) rc = observer_setup();
    if (!rc) { rcdir = create_stage_rc(stage, setup_deadline); if (rcdir < 0) rc = rcdir; }
    pid_t writer = -1, acm = -1;
    struct qtee_watch qtee = { .pid = -1, .last_gate = UINT_MAX };
    struct smci_watch smci = { .pid = -1, .last_gate = UINT_MAX };
    uint64_t kbytes = 0, gaps = 0;
    long long next_heartbeat, next_sample;
    char last_observation[2048] = {0};
    struct shared_state *s;
    if (rc) { control_send(control, CONTROL_READY, rc); _exit(1); }
    s = mmap(NULL, sizeof(*s), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (s == MAP_FAILED) { control_send(control, CONTROL_READY, -errno); _exit(1); }
    memset(s, 0, sizeof(*s));
    atomic_init(&s->ring.sequence, 0); atomic_init(&s->ring.head, 0);
    atomic_flag_clear(&s->ring.lock);
    atomic_init(&s->writer_phase, 0); atomic_init(&s->writer_rc, 0);
    atomic_init(&s->mount_rc, -ENOENT); atomic_init(&s->dir_sync_rc, 0);
    atomic_init(&s->sdam_rc, 0); atomic_init(&s->milestones, MILESTONE_OBSERVER);
    atomic_init(&s->main_loop_ms, 0);
    atomic_init(&s->writer_step, 0); atomic_init(&s->mount_step, 0); atomic_init(&s->writer_access, 0);
    atomic_init(&s->file_bytes, 0); atomic_init(&s->disk_drops, 0); atomic_init(&s->last_sync_ms, 0);
    atomic_init(&s->durable_cursor, 0); atomic_init(&s->qtee.sequence, 0);
    struct qtee_report initial_qtee = qtee_initial_report();
    for (unsigned i = 0; i < QTEE_FIELDS; ++i) atomic_init(&s->qtee.value[i], initial_qtee.value[i]);
    struct smci_report initial_smci = smci_initial_report();
    atomic_init(&s->smci.sequence, 0); atomic_init(&s->smci.raw_response, initial_smci.raw_response);
    for (unsigned i = 0; i < SMCI_FIELDS; ++i) atomic_init(&s->smci.value[i], initial_smci.value[i]);
    for (unsigned i = 0; i < SMCI_PAYLOAD_CAP; ++i) atomic_init(&s->smci.payload[i], initial_smci.payload[i]);
    atomic_init(&s->smci_open.sequence, 0); atomic_init(&s->smci_open.raw_response, initial_smci.raw_response);
    for (unsigned i = 0; i < SMCI_FIELDS; ++i) atomic_init(&s->smci_open.value[i], initial_smci.value[i]);
    for (unsigned i = 0; i < SMCI_PAYLOAD_CAP; ++i) atomic_init(&s->smci_open.payload[i], initial_smci.payload[i]);
    atomic_init(&s->smci_handoff.epoch, 0); atomic_init(&s->smci_handoff.request_epoch, 0);
    atomic_init(&s->smci_handoff.intent_epoch, 0); atomic_init(&s->smci_handoff.intent_ticket, 0);
    atomic_init(&s->smci_handoff.ack_epoch, 0); atomic_init(&s->smci_handoff.ack_ticket, 0);
    atomic_init(&s->smci_handoff.rc, 0);
    atomic_init(&s->smci_app.sequence, 0); atomic_init(&s->smci_app.raw_response, initial_smci.raw_response);
    for (unsigned i = 0; i < SMCI_FIELDS; ++i) atomic_init(&s->smci_app.value[i], initial_smci.value[i]);
    for (unsigned i = 0; i < SMCI_PAYLOAD_CAP; ++i) atomic_init(&s->smci_app.payload[i], initial_smci.payload[i]);
    atomic_init(&s->smci_app_handoff.epoch, 0); atomic_init(&s->smci_app_handoff.request_epoch, 0);
    atomic_init(&s->smci_app_handoff.intent_epoch, 0); atomic_init(&s->smci_app_handoff.intent_ticket, 0);
    atomic_init(&s->smci_app_handoff.ack_epoch, 0); atomic_init(&s->smci_app_handoff.ack_ticket, 0);
    atomic_init(&s->smci_app_handoff.rc, 0);
    struct smci_shared *extra_slots[2] = { &s->smci_keymaster, &s->smci_version };
    struct smci_handoff *extra_handoffs[2] = { &s->smci_keymaster_handoff, &s->smci_version_handoff };
    for (unsigned slot = 0; slot < 2; ++slot) {
        atomic_init(&extra_slots[slot]->sequence, 0); atomic_init(&extra_slots[slot]->raw_response, initial_smci.raw_response);
        for (unsigned i = 0; i < SMCI_FIELDS; ++i) atomic_init(&extra_slots[slot]->value[i], initial_smci.value[i]);
        for (unsigned i = 0; i < SMCI_PAYLOAD_CAP; ++i) atomic_init(&extra_slots[slot]->payload[i], initial_smci.payload[i]);
        atomic_init(&extra_handoffs[slot]->epoch, 0); atomic_init(&extra_handoffs[slot]->request_epoch, 0);
        atomic_init(&extra_handoffs[slot]->intent_epoch, 0); atomic_init(&extra_handoffs[slot]->intent_ticket, 0);
        atomic_init(&extra_handoffs[slot]->ack_epoch, 0); atomic_init(&extra_handoffs[slot]->ack_ticket, 0);
        atomic_init(&extra_handoffs[slot]->rc, 0);
    }
    for (size_t i = 0; i < RAM_CAP; ++i) atomic_init(&s->ring.data[i], 0);
    s->deadline = now_ms() + LIFESPAN_MS;
    snprintf(s->run_id, sizeof(s->run_id), "%s", run_id);
    s->run_token = run_id_fingerprint(run_id);
    boot_rc = load_boot_id(s->boot_id);
    kfd = open("/dev/kmsg", O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    rc = kfd < 0 ? -errno : 0;
    record_line(s, "COLLECTOR_BEGIN run_id=%s target_boot_id=%s run_id_rc=%d boot_id_rc=%d kmsg_rc=%d ram_cap=%u deadline_ms=%lld history=oldest_available ram_is_volatile=1",
                s->run_id, s->boot_id, run_id_rc, boot_rc, rc, RAM_CAP, s->deadline);
    /* R73: start the ACM transport before PID1 is released, so its replay
     * covers this ring from the first record. Its 30 s UDC wait overlaps the
     * module bootstrap below; a bootstrap failure is still visible in the ring.
     * The child owns no control fd. */
    pid_t collector_pid = getpid();
    acm = fork();
    if (!acm) {
        acm_child(s, collector_pid, control, kfd, rcdir);
        _exit(0);
    }
    if (acm < 0) record_line(s, "R73_ACM_FORK_FAILED rc=%d", -errno);
    {   pid_t wd = fork();
        if (!wd) { stall_child(s, control, kfd, rcdir); _exit(0); }
        if (wd < 0) record_line(s, "R73_WDOG_FORK_FAILED rc=%d", -errno);
    }
    {   pid_t sp = fork();
        if (!sp) { sepol_child(s, control, kfd, rcdir); _exit(0); }
        if (sp < 0) record_line(s, "R73_SEPOL_FORK_FAILED rc=%d", -errno);
    }
    {   pid_t lc = fork();
        if (!lc) { logcat_child(s, control, kfd, rcdir); _exit(0); }
        if (lc < 0) record_line(s, "R73_LC_FORK_FAILED rc=%d", -errno);
    }
    {   pid_t mr = fork();
        if (!mr) { miscro_child(s, control, kfd, rcdir); _exit(0); }
        if (mr < 0) { record_line(s, "R73_MISC_FORK_FAILED rc=%d", -errno); r73_deadman_write(1); }
    }
    {   pid_t pc = fork();
        if (!pc) { persist_child(s, control, kfd, rcdir); _exit(0); }
        if (pc < 0) record_line(s, "R73_PERSIST_FORK_FAILED rc=%d", -errno);
    }
    {   pid_t sl = fork();
        if (!sl) { sensorlock_child(s, control, kfd, rcdir); _exit(0); }
        if (sl < 0) record_line(s, "R73_SLOCK_FORK_FAILED rc=%d", -errno);
    }
    {   pid_t wl = fork();
        if (!wl) { wlan_child(s, control, kfd, rcdir); _exit(0); }
        if (wl < 0) record_line(s, "R73_WLAN_FORK_FAILED rc=%d", -errno);
        if (r73_wlan_fd >= 0) { close(r73_wlan_fd); r73_wlan_fd = -1; }
    }
    {   pid_t dc = fork();
        if (!dc) { display_child(s, control, kfd, rcdir); _exit(0); }
        if (dc < 0) record_line(s, "R73_DISP_FORK_FAILED rc=%d", -errno);
    }
    for (int k = 1; k <= R73_SHELL_PORTS; ++k) {
        pid_t sc = fork();
        if (!sc) { shell_child(s, control, kfd, rcdir, k); _exit(0); }
        if (sc < 0) record_line(s, "R73_SHELL_FORK_FAILED rc=%d", -errno);
    }
    /* SDAM readiness is independent of /dev/kmsg availability. The USB/clock/
     * power closure must be present before the child's UDC wait expires. */
    rc = bootstrap_prefix(fds, s);
    for (unsigned i = 0; i < BOOTSTRAP_MODULE_COUNT; ++i) if (fds[i] >= 0) close(fds[i]);
    if (rc) { control_send(control, CONTROL_READY, rc); _exit(1); }
    {   /* R73b: hold Android until the ACM transport is enumerated by the host. */
        long long acm_end = now_ms() + 35000; int cfg = 0;
        while (now_ms() < acm_end) {
            DIR *ud = opendir("/sys/class/udc");
            if (ud) { struct dirent *ue; while ((ue = readdir(ud))) { if (ue->d_name[0] == '.') continue;
                char sp[300], st[64] = {0}; snprintf(sp, sizeof sp, "/sys/class/udc/%s/state", ue->d_name);
                if (read_text(sp, st, sizeof st) > 0 && strstr(st, "configured")) cfg = 1; } closedir(ud); }
            if (cfg) break;
            nap_ms(100);
        }
        record_line(s, "R73_ACM_HOLD configured=%d waited_ms=%lld", cfg, 35000 - (acm_end - now_ms()));
        nap_ms(3000);
    }
    /* Seed only this collector and future descendants, while PID1 waits for READY.
     * Private procfs and SDAM d0 readback are already ready; never change PID1. */
    struct credential_report credential;
    rc = credential_seed(&credential_syscalls, &credential);
    record_line(s, "CREDENTIAL_SEED gid=%u rc=%d step=%d before_groups=%d after_groups=%d setgroups_called=%d groups_verified=%d identity_verified=%d uid_before=%u/%u/%u/%u gid_before=%u/%u/%u/%u uid_after=%u/%u/%u/%u gid_after=%u/%u/%u/%u prepolicy=1 pid1_unchanged=1",
                SMCI_DEVICE_GID, rc, credential.step, credential.before_count, credential.after_count,
                credential.setgroups_called, credential.groups_verified, credential.identity_verified,
                (unsigned)credential.before.uid[0], (unsigned)credential.before.uid[1],
                (unsigned)credential.before.uid[2], (unsigned)credential.before.uid[3],
                (unsigned)credential.before.gid[0], (unsigned)credential.before.gid[1],
                (unsigned)credential.before.gid[2], (unsigned)credential.before.gid[3],
                (unsigned)credential.after.uid[0], (unsigned)credential.after.uid[1],
                (unsigned)credential.after.uid[2], (unsigned)credential.after.uid[3],
                (unsigned)credential.after.gid[0], (unsigned)credential.after.gid[1],
                (unsigned)credential.after.gid[2], (unsigned)credential.after.gid[3]);
    if (rc) {
        long long failure_end = now_ms() + BOOTSTRAP_ACTION_MS;
        if (failure_end > setup_deadline) failure_end = setup_deadline;
        (void)bootstrap_stamp_bounded(0xcf, failure_end, s->run_token);
        control_send(control, CONTROL_READY, rc); _exit(1);
    }
    record_line(s, "R73_STEP bridge_begin cred_rc=%d", rc);
    rc = r70_activate_bridge(s, setup_deadline);
    record_line(s, "R73_STEP bridge_done rc=%d", rc);
    if (rc) { control_send(control, CONTROL_READY, rc); _exit(1); }
    /* Prefix8, SDAM, credentials and one completed bridge activation precede Android. */
    rc = stage_rc_deadline(setup_deadline);
    record_line(s, "R73_STEP stage_rc rc=%d", rc);
    if (!rc) rc = control_ready_rcfd(control, rcdir);
    record_line(s, "R73_STEP ready_sent rc=%d", rc);
    if (close(rcdir) && !rc) rc = -errno;
    if (rc) _exit(1);
    rc = wait_control(control, CONTROL_EXEC, now_ms() + 2000);
    if (!rc) {
        struct bootstrap_result stamp = bootstrap_stamp_bounded(0xd1, now_ms() + BOOTSTRAP_ACTION_MS, s->run_token);
        rc = stamp.rc;
        record_line(s, "ANDROID_EXEC_INTENT rc=%d pending=%d success_not_inferred=1", rc, stamp.pending);
        long long parent_deadline = control_arm_window_read(control);
        long long arm_deadline = checkpoint_deadline_for_gate(now_ms(), parent_deadline);
        rc = checkpoint_after_d1(s, stamp, arm_deadline, parent_deadline, &checkpoint_syscalls);
    }
    control_send(control, CONTROL_ARMED, rc);
    if (rc) _exit(1);
    writer = fork();
    if (!writer) {
        close(control);
        if (kfd >= 0) close(kfd);
        storage_writer(s);
        _exit(0);
    }
    if (writer < 0) {
        writer_finish(s, -errno);
        record_line(s, "WRITER_FORK_FAILED rc=%d", atomic_load(&s->writer_rc));
    }
    /* R71: no periodic SDAM child, even when the recorder arm was unavailable. */
    next_heartbeat = next_sample = now_ms();
    while (now_ms() < s->deadline) {
        atomic_store(&s->main_loop_ms, (uint64_t)now_ms()); /* R65: liveness beacon for SDAM */
        if (kfd >= 0) {
            struct input_result r = drain_kmsg(kfd, &s->ring, &input_syscalls);
            kbytes += r.bytes; gaps += r.gaps;
            /* R70 full Android owns QTEE/SMCI. Markers never launch probe workers. */
            if (r.gaps) record_line(s, "KMSG_GAPS batch=%u total=%llu", r.gaps, (unsigned long long)gaps);
            if (r.rc) {
                record_line(s, "KMSG_UNAVAILABLE rc=%d policy_may_revalidate_existing_fd=1", r.rc);
                close(kfd); kfd = -1;
            }
        }
        control_drain(&control, s);
        if (now_ms() >= next_sample) {
            observe_pid1(s, last_observation, sizeof(last_observation));
            next_sample = now_ms() + SAMPLE_MS;
        }
        /* R70: qtee_step and smci_step intentionally unreachable. */
        if (now_ms() >= next_heartbeat) {
            uint64_t head = atomic_load(&s->ring.head);
            record_line(s, "HEARTBEAT kmsg_bytes=%llu kmsg_gaps=%llu ram_head=%llu ram_evicted=%llu writer_phase=%d writer_rc=%d mount_rc=%d file_bytes=%llu disk_drops=%llu last_fsync_ms=%llu dir_sync_rc=%d sdam_rc=%d milestones=0x%x",
                (unsigned long long)kbytes, (unsigned long long)gaps, (unsigned long long)head,
                (unsigned long long)(head > RAM_CAP ? head - RAM_CAP : 0), atomic_load(&s->writer_phase),
                atomic_load(&s->writer_rc), atomic_load(&s->mount_rc), (unsigned long long)atomic_load(&s->file_bytes),
                (unsigned long long)atomic_load(&s->disk_drops), (unsigned long long)atomic_load(&s->last_sync_ms),
                atomic_load(&s->dir_sync_rc), atomic_load(&s->sdam_rc), atomic_load(&s->milestones));
            next_heartbeat = now_ms() + SYNC_MS;
        }
        if (writer > 0) {
            pid_t result = waitpid(writer, &writer_status, WNOHANG);
            if (result == writer) {
                record_line(s, "WRITER_EXIT status=%d phase=%d rc=%d", writer_status,
                            atomic_load(&s->writer_phase), atomic_load(&s->writer_rc));
                writer = -1;
            }
        }
        nap_ms(20);
    }
    qtee_cancel(s, &qtee, "observer_deadline");
    if (qtee.attempted) qtee_log_report(s, &qtee);
    record_line(s, "QTEE_ACTIVATE_END attempted=%d no_trigger=%d ticket=%llu durable=%llu pending=%d last_gate=0x%x repeat=0",
                qtee.attempted, !qtee.marker, (unsigned long long)qtee.ticket,
                (unsigned long long)atomic_load(&s->durable_cursor), qtee.pid > 0, qtee.last_gate);
    smci_cancel(s, &smci, "observer_deadline");
    if (smci.attempted) smci_log_report(s, &smci);
    record_line(s, "SMCI_PROBE_END attempted=%d no_trigger=%d ticket=%llu durable=%llu pending=%d last_gate=0x%x repeat=0",
                smci.attempted, !qtee.marker, (unsigned long long)smci.ticket,
                (unsigned long long)atomic_load(&s->durable_cursor), smci.pid > 0, smci.last_gate);
    record_line(s, "SMCI_CHAIN_END registration_ticket=%llu open_ticket=%llu open_intent=%d open_acknowledged=%d ack_ticket=%llu durable=%llu pending=%d whole_worker_budget_ms=%lld stop_at_oo=0 no_ta=0 next_stage_requires_intent=1 repeat=0 scope=registration_open",
                (unsigned long long)smci.ticket, (unsigned long long)smci.open_ticket,
                smci.open_intent_started, smci.open_acknowledged,
                (unsigned long long)atomic_load(&s->smci_handoff.ack_ticket),
                (unsigned long long)atomic_load(&s->durable_cursor), smci.pid > 0, SMCI_WORKER_MS);
    record_line(s, "SMCI_APP_CHAIN_END registration_ticket=%llu open_ticket=%llu app_ticket=%llu app_intent=%d app_acknowledged=%d ack_epoch=%llu ack_ticket=%llu durable=%llu pending=%d whole_worker_budget_ms=%lld success_scope=keymaster_app_object_only no_followup_method=0 next_stage_requires_intent=1 ta_load_restart_not_excluded=1 repeat=0",
                (unsigned long long)smci.ticket, (unsigned long long)smci.open_ticket,
                (unsigned long long)smci.app_ticket, smci.app_intent_started, smci.app_acknowledged,
                (unsigned long long)atomic_load(&s->smci_app_handoff.ack_epoch),
                (unsigned long long)atomic_load(&s->smci_app_handoff.ack_ticket),
                (unsigned long long)atomic_load(&s->durable_cursor), smci.pid > 0, SMCI_WORKER_MS);
    record_line(s, "SMCI_KEYMASTER_CHAIN_END app_ticket=%llu keymaster_ticket=%llu intent=%d acknowledged=%d ack_epoch=%llu ack_ticket=%llu durable=%llu pending=%d whole_worker_budget_ms=%lld success_scope=keymaster_interface_only repeat=0",
                (unsigned long long)smci.app_ticket, (unsigned long long)smci.keymaster_ticket,
                smci.keymaster_intent_started, smci.keymaster_acknowledged,
                (unsigned long long)atomic_load(&s->smci_keymaster_handoff.ack_epoch),
                (unsigned long long)atomic_load(&s->smci_keymaster_handoff.ack_ticket),
                (unsigned long long)atomic_load(&s->durable_cursor), smci.pid > 0, SMCI_WORKER_MS);
    record_line(s, "SMCI_VERSION_CHAIN_END keymaster_ticket=%llu version_ticket=%llu intent=%d acknowledged=%d ack_epoch=%llu ack_ticket=%llu durable=%llu pending=%d whole_worker_budget_ms=%lld scope=raw_get_version_response repeat=0",
                (unsigned long long)smci.keymaster_ticket, (unsigned long long)smci.version_ticket,
                smci.version_intent_started, smci.version_acknowledged,
                (unsigned long long)atomic_load(&s->smci_version_handoff.ack_epoch),
                (unsigned long long)atomic_load(&s->smci_version_handoff.ack_ticket),
                (unsigned long long)atomic_load(&s->durable_cursor), smci.pid > 0, SMCI_WORKER_MS);
    record_line(s, "COLLECTOR_END reason=deadline no_reboot=1");
    /* Give the writer its bounded footer grace without blocking waitpid. */
    while (writer > 0 && now_ms() < s->deadline + FINISH_GRACE_MS) {
        if (waitpid(writer, NULL, WNOHANG) == writer) { writer = -1; break; }
        nap_ms(10);
    }
    /* A D-state worker can outlive SIGKILL; no claim otherwise. */
    if (writer > 0) { (void)kill(writer, SIGKILL); (void)waitpid(writer, NULL, WNOHANG); }
    if (acm > 0) { (void)kill(acm, SIGKILL); (void)waitpid(acm, NULL, WNOHANG); }
    if (kfd >= 0) close(kfd);
    if (control >= 0) close(control);
    munmap(s, sizeof(*s));
    _exit(0);
}
#ifndef R49_TEST

/* R73m: sequential preload of the Android first-stage module list with SDAM crumbs. */
static int r73_read_file(const char *path, char *buf, size_t cap)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC); if (fd < 0) return -errno;
    size_t n = 0; for (;;) { ssize_t r = read(fd, buf + n, cap - 1 - n); if (r <= 0) break; n += (size_t)r; if (n >= cap - 1) break; }
    close(fd); buf[n] = 0; return (int)n;
}
/* R73: after each preloaded module, read 4K from the UFS LUN with O_DIRECT so a
 * module that breaks the (handed-over) UFS link shows up right after its load. */
static int r73_ufs_fd = -1, r73_ufs_ok;
static unsigned char r73_ufs_buf[4096] __attribute__((aligned(4096)));
static void r73_ufs_probe(int kw, int idx, const char *name)
{
    if (r73_ufs_fd < 0) {
        char dev[32];
        if (r73_read_file("/sys/block/sda/dev", dev, sizeof dev) <= 0) return;
        unsigned maj = 0, mnr = 0;
        if (sscanf(dev, "%u:%u", &maj, &mnr) != 2) return;
        (void)unlink("/r73-sda");
        if (mknod("/r73-sda", S_IFBLK | 0600, makedev(maj, mnr))) return;
        r73_ufs_fd = open("/r73-sda", O_RDONLY | O_DIRECT | O_CLOEXEC);
        (void)unlink("/r73-sda");
        if (r73_ufs_fd < 0) return;
    }
    char c8[16]; snprintf(c8, sizeof c8, "M%03dR", idx); r73_crumb8(0x60, c8);
    long long t0 = now_ms();
    off_t off = (off_t)((idx * 37) % 4096) * 4096;
    ssize_t r = pread(r73_ufs_fd, r73_ufs_buf, sizeof r73_ufs_buf, off);
    int err = r < 0 ? errno : 0;
    long long dt = now_ms() - t0;
    if (kw >= 0 && (r != (ssize_t)sizeof r73_ufs_buf || dt > 100 || !r73_ufs_ok)) {
        char m[200]; int n = snprintf(m, sizeof m, "<4>R73_UFSCHK after %03d %s r=%zd errno=%d ms=%lld", idx, name, r, err, dt);
        (void)!write(kw, m, (size_t)n);
    }
    if (r == (ssize_t)sizeof r73_ufs_buf) r73_ufs_ok = 1;
}
static void r73_seq_modules(void)
{
    static char list[16384], opts[8192];
    (void)mkdir("/sys", 0555);
    int sysm = mount("sysfs", "/sys", "sysfs", MS_NOSUID | MS_NOEXEC | MS_NODEV, NULL) == 0;
    (void)unlink("/r73-kmsg");
    int kw = -1;
    if (!mknod("/r73-kmsg", S_IFCHR | 0600, makedev(1, 11))) kw = open("/r73-kmsg", O_WRONLY | O_CLOEXEC);
    if (r73_read_file("/lib/modules/modules.load", list, sizeof list) <= 0) goto out;
    if (r73_read_file("/lib/modules/modules.options", opts, sizeof opts) < 0) opts[0] = 0;
    int idx = 0; char *save = NULL;
    /* Diagnostic images only (files absent otherwise): r73_memwatch.ko watches free memory for
     * foreign writes, r73_xta/xtb.ko test module text coherency between the driver loads. */
    int xfd[2] = { open("/lib/modules/r73_xta.ko", O_RDONLY | O_CLOEXEC), open("/lib/modules/r73_xtb.ko", O_RDONLY | O_CLOEXEC) };
    unsigned xn = 0, xbad = 0;
    /* R73k4: before any driver text is placed, keep every free page that does not execute out of
     * use (stage 2 permissions left behind by stock's hyp_assign; the random early crash). */
    {   int fd = open("/lib/modules/r73_xnscan.ko", O_RDONLY | O_CLOEXEC);
        if (fd >= 0) {
            long long x0 = now_ms(); int rc = syscall(__NR_finit_module, fd, "", 0) ? -errno : 0; close(fd);
            if (kw >= 0) { char m[96]; int n = snprintf(m, sizeof m, "<4>R73_XN load rc=%d ms=%lld", rc, now_ms() - x0); (void)!write(kw, m, (size_t)n); }
        } }
    {   int fd = open("/lib/modules/r73_memwatch.ko", O_RDONLY | O_CLOEXEC);
        if (fd >= 0) { (void)syscall(__NR_finit_module, fd, "", 0); close(fd); } }
    for (char *name = strtok_r(list, "\n", &save); name; name = strtok_r(NULL, "\n", &save), ++idx) {
        while (*name == ' ') ++name;
        if (!*name) continue;
        for (int x = 0; x < 2; ++x) if (xfd[x] >= 0) { ++xn; if (syscall(__NR_finit_module, xfd[x], "", 0) && errno != EAGAIN) ++xbad; }
        char mod[128]; snprintf(mod, sizeof mod, "%s", name);
        char *dot = strstr(mod, ".ko"); if (dot) *dot = 0;
        for (char *q = mod; *q; ++q) if (*q == '-') *q = '_';
        char arg[512] = "";
        {   char key[160]; snprintf(key, sizeof key, "options %s ", mod);
            char *o = strstr(opts, key);
            if (o) { o += strlen(key); size_t k = 0; while (o[k] && o[k] != '\n' && k + 1 < sizeof arg) { arg[k] = o[k]; ++k; } arg[k] = 0; } }
        char c8[16]; snprintf(c8, sizeof c8, "M%03dB", idx); r73_crumb8(0x60, c8); r73_crumb(0x68, name);
        if (kw >= 0) { char m[256]; int n = snprintf(m, sizeof m, "<4>R73_SEQ %03d begin %s", idx, name); (void)!write(kw, m, (size_t)n); }
        char path[256]; snprintf(path, sizeof path, "/lib/modules/%s", name);
        int fd = open(path, O_RDONLY | O_CLOEXEC); int rc;
        if (fd < 0) rc = -errno; else { rc = syscall(__NR_finit_module, fd, arg, 0) ? -errno : 0; close(fd); }
        snprintf(c8, sizeof c8, "M%03dE%d", idx, rc == -EEXIST ? 0 : rc); r73_crumb8(0x60, c8);
        if (kw >= 0 && rc && rc != -EEXIST) { char m[256]; int n = snprintf(m, sizeof m, "<4>R73_SEQ %03d %s rc=%d", idx, name, rc); (void)!write(kw, m, (size_t)n); }
        if (xfd[0] >= 0) r73_ufs_probe(kw, idx, name);   /* diagnostic images only since R73z74 */
    }
    for (int x = 0; x < 2; ++x) if (xfd[x] >= 0) close(xfd[x]);
    if (!access("/lib/modules/r73_early_loop", F_OK)) {   /* diagnostic images: early phase only, then back to stock */
        if (kw >= 0) { static const char m[] = "<4>R73_EARLY_LOOP waiting"; (void)!write(kw, m, sizeof m - 1); }
        while (r73_uptime_s() < 16) nap_ms(200);
        if (kw >= 0) { static const char m[] = "<4>R73_EARLY_LOOP ok, resetting"; (void)!write(kw, m, sizeof m - 1); }
        nap_ms(1500);
        int dfd = open("/sys/module/quest_handoff/parameters/deadman", O_WRONLY | O_CLOEXEC);
        if (dfd >= 0) { (void)!write(dfd, "1", 1); close(dfd); }
        for (;;) nap_ms(1000);
    }
    if (xn && kw >= 0) { char m[96]; int n = snprintf(m, sizeof m, "<4>R73_XT loads=%u bad=%u", xn, xbad); (void)!write(kw, m, (size_t)n); }
    if (r73_ufs_fd >= 0) { close(r73_ufs_fd); r73_ufs_fd = -1; }
    {   char c8[16]; snprintf(c8, sizeof c8, "SEQDONE%d", idx > 9 ? 9 : idx); r73_crumb8(0x60, "SEQDONE"); r73_crumb(0x68, "SEQDONE_ALL"); }
    if (kw >= 0) { char m[64]; int n = snprintf(m, sizeof m, "<4>R73_SEQ done count=%d", idx); (void)!write(kw, m, (size_t)n); }
out:
    if (kw >= 0) close(kw);
    (void)unlink("/r73-kmsg");
    if (sysm) (void)umount2("/sys", MNT_DETACH);
}

/* R73p: the collector's stage tmpfs lives in its private mount namespace, so
 * stage.rc's "mount none /proc/1/fd/123/guard ... bind" fails with EINVAL in
 * init's namespace. PID1 (initial namespace) copies the payload files, with mode,
 * owner and security.selinux label, onto a tmpfs at /oem (present in the ramdisk
 * and the system root, never mounted on Quest, so SwitchRoot's MS_MOVE succeeds)
 * and replaces fd 123 with that directory. On any failure fd 123 stays untouched. */
static int r73_kmsg_line(const char *fmt, ...)
{
    char m[256]; va_list ap; va_start(ap, fmt);
    int n = vsnprintf(m, sizeof m, fmt, ap); va_end(ap);
    if (n < 0) return n; if (n >= (int)sizeof m) n = sizeof m - 1;
    (void)unlink("/r73-kmsg2");
    if (mknod("/r73-kmsg2", S_IFCHR | 0600, makedev(1, 11))) return -errno;
    int fd = open("/r73-kmsg2", O_WRONLY | O_CLOEXEC); (void)unlink("/r73-kmsg2");
    if (fd < 0) return -errno;
    (void)!write(fd, m, (size_t)n); close(fd); return 0;
}
static int r73_relocate_stage_tmpfs(void)
{
    static unsigned char buf[STAGE_RC_CAP];
    const char *dst = "/oem";
    int rc = 0, dfd = -1, copied = 0;
    struct stat st;
    if (fcntl(STAGE_RC_FD, F_GETFD) < 0) return -EBADF;
    (void)mkdir(dst, 0755);
    if (mount("tmpfs", dst, "tmpfs", MS_NOSUID | MS_NODEV, "mode=0755,size=16m")) return -errno;
    dfd = open(dst, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (dfd < 0) { rc = -errno; goto fail; }
    for (unsigned i = 0; !rc && i < STAGE_PAYLOAD_COUNT; ++i) {
        const char *name = stage_payload_names[i];
        int in = openat(STAGE_RC_FD, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
        if (in < 0) { rc = -errno; r73_kmsg_line("<4>R73_RELOC open %s rc=%d", name, rc); break; }
        if (fstat(in, &st) || !S_ISREG(st.st_mode) || st.st_size > (off_t)sizeof buf) { rc = -EINVAL; close(in); break; }
        size_t used = 0;
        while (used < (size_t)st.st_size) { ssize_t n = read(in, buf + used, (size_t)st.st_size - used); if (n <= 0) { rc = n ? -errno : -EIO; break; } used += (size_t)n; }
        char label[128]; ssize_t ll = fgetxattr(in, "security.selinux", label, sizeof label);
        close(in);
        if (rc) break;
        int out = openat(dfd, name, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (out < 0) { rc = -errno; break; }
        size_t off = 0;
        while (off < used) { ssize_t n = write(out, buf + off, used - off); if (n <= 0) { rc = n ? -errno : -EIO; break; } off += (size_t)n; }
        if (!rc && fchown(out, 0, 0)) rc = -errno;
        if (!rc && fchmod(out, st.st_mode & 07777)) rc = -errno;
        if (!rc && ll > 0 && fsetxattr(out, "security.selinux", label, (size_t)ll, 0)) rc = -errno;
        if (close(out) && !rc) rc = -errno;
        if (!rc) ++copied;
    }
    if (rc) goto fail;
    if (dup3(dfd, STAGE_RC_FD, 0) < 0) { rc = -errno; goto fail; }
    close(dfd);
    r73_kmsg_line("<4>R73_RELOC ok files=%d dst=%s", copied, dst);
    r73_crumb(0x68, "RELOC_OK");
    return 0;
fail:
    if (dfd >= 0) close(dfd);
    (void)umount2(dst, MNT_DETACH);
    r73_kmsg_line("<4>R73_RELOC fail rc=%d copied=%d", rc, copied);
    { char c[24]; snprintf(c, sizeof c, "RELOC_FAIL%d", rc); r73_crumb(0x68, c); }
    return rc;
}

/* R73s: tmpfs is fs_use_trans in Android policy, so a security.selinux label
 * written before policy load does not survive; guard then runs as "tmpfs" and
 * init may not execute it (guard also checks its own init_exec label). The host
 * builds /r73-stage.img: ro ext4 (fs_use_xattr) holding the same 123 payload
 * files with on-disk labels. PID1 loop-mounts it at /oem, proves every file is
 * byte-identical to fd 123, then installs it as fd 123. Else: tmpfs fallback. */
#include <linux/loop.h>
static int r73_files_equal(int a, int b)
{
    static unsigned char x[65536], y[65536];
    for (;;) {
        ssize_t n = read(a, x, sizeof x);
        if (n < 0) return -errno;
        size_t got = 0;
        while (got < (size_t)n) { ssize_t m = read(b, y + got, (size_t)n - got); if (m <= 0) return m ? -errno : -EIO; got += (size_t)m; }
        if (n == 0) { ssize_t m = read(b, y, 1); return m == 0 ? 0 : -EIO; }
        if (memcmp(x, y, (size_t)n)) return -EIO;
    }
}
static int r73_stage_loop(void)
{
    const char *dst = "/oem", *img = "/r73-stage.img";
    int rc = 0, ctl = -1, dev = -1, bfd = -1, dfd = -1, mounted = 0, n = -1;
    char label[64];
    if (fcntl(STAGE_RC_FD, F_GETFD) < 0) return -EBADF;
    bfd = open(img, O_RDONLY | O_CLOEXEC);
    if (bfd < 0) return -errno;
    (void)unlink("/r73-loopctl"); (void)unlink("/r73-loopdev");
    if (mknod("/r73-loopctl", S_IFCHR | 0600, makedev(10, 237))) { rc = -errno; goto out; }
    ctl = open("/r73-loopctl", O_RDWR | O_CLOEXEC);
    if (ctl < 0) { rc = -errno; goto out; }
    n = ioctl(ctl, LOOP_CTL_GET_FREE);
    if (n < 0) { rc = -errno; goto out; }
    if (mknod("/r73-loopdev", S_IFBLK | 0600, makedev(7, (unsigned)n))) { rc = -errno; goto out; }
    dev = open("/r73-loopdev", O_RDONLY | O_CLOEXEC);
    if (dev < 0) { rc = -errno; goto out; }
    {   struct loop_config cfg; memset(&cfg, 0, sizeof cfg);
        cfg.fd = (unsigned)bfd; cfg.info.lo_flags = LO_FLAGS_READ_ONLY | LO_FLAGS_AUTOCLEAR;
        snprintf((char *)cfg.info.lo_file_name, sizeof cfg.info.lo_file_name, "r73-stage");
        if (ioctl(dev, LOOP_CONFIGURE, &cfg)) { rc = -errno; goto out; } }
    (void)mkdir(dst, 0755);
    if (mount("/r73-loopdev", dst, "ext4", MS_RDONLY | MS_NOSUID | MS_NODEV, "")) { rc = -errno; goto out; }
    mounted = 1;
    dfd = open(dst, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (dfd < 0) { rc = -errno; goto out; }
    for (unsigned i = 0; !rc && i < STAGE_PAYLOAD_COUNT; ++i) {
        int a = openat(STAGE_RC_FD, stage_payload_names[i], O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
        int b = openat(dfd, stage_payload_names[i], O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
        if (a < 0 || b < 0) rc = -ENOENT; else rc = r73_files_equal(a, b);
        if (a >= 0) close(a);
        if (b >= 0) close(b);
        if (rc) r73_kmsg_line("<4>R73_RELOC loop mismatch %s rc=%d", stage_payload_names[i], rc);
    }
    if (rc) goto out;
    {   int g = openat(dfd, "guard", O_RDONLY | O_CLOEXEC);
        ssize_t ll = g < 0 ? -1 : fgetxattr(g, "security.selinux", label, sizeof label - 1);
        if (g >= 0) close(g);
        label[ll > 0 ? ll : 0] = 0;
        if (strncmp(label, "u:object_r:init_exec:s0", 23)) { rc = -EACCES; goto out; } }
    if (dup3(dfd, STAGE_RC_FD, 0) < 0) { rc = -errno; goto out; }
out:
    if (dfd >= 0) close(dfd);
    if (rc && mounted) (void)umount2(dst, MNT_DETACH);
    if (dev >= 0) close(dev);
    if (ctl >= 0) close(ctl);
    if (bfd >= 0) close(bfd);
    (void)unlink("/r73-loopctl"); (void)unlink("/r73-loopdev");
    if (rc) { r73_kmsg_line("<4>R73_RELOC loop fail rc=%d loop=%d", rc, n); }
    else { r73_kmsg_line("<4>R73_RELOC loop ok loop=%d files=%u guard_label=%s", n, STAGE_PAYLOAD_COUNT, label); r73_crumb(0x68, "RELOC_LOOP_OK"); }
    return rc;
}

/* R73t: record which dma-buf heaps exist before Android starts (sysfs mounted by caller). */
static void r73_heap_diag(void)
{
    char line[200]; size_t used = 0;
    DIR *d = opendir("/sys/class/dma_heap");
    if (!d) { r73_kmsg_line("<4>R73_HEAPS opendir rc=%d", -errno); return; }
    struct dirent *e;
    used += (size_t)snprintf(line, sizeof line, "<4>R73_HEAPS");
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        int n = snprintf(line + used, sizeof line - used, " %s", e->d_name);
        if (n < 0 || (size_t)n >= sizeof line - used) { r73_kmsg_line("%s", line); used = (size_t)snprintf(line, sizeof line, "<4>R73_HEAPS+ %s", e->d_name); continue; }
        used += (size_t)n;
    }
    closedir(d);
    r73_kmsg_line("%s", line);
    char dev[32] = "";
    int fd = open("/sys/class/dma_heap/qcom,qseecom/dev", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) { ssize_t n = read(fd, dev, sizeof dev - 1); if (n > 0) { dev[n] = 0; char *nl = strchr(dev, '\n'); if (nl) *nl = 0; } close(fd); }
    r73_kmsg_line("<4>R73_HEAPS qseecom dev=%s rc=%d", dev, fd < 0 ? -errno : 0);
}

/* R73v: no printk/devkmsg rate limiting, so avc and init lines are not dropped. */
static int r73_write_str(const char *path, const char *v)
{
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return -errno;
    ssize_t w = write(fd, v, strlen(v)); int e = errno; close(fd);
    return w == (ssize_t)strlen(v) ? 0 : (w < 0 ? -e : -EIO);
}
static void r73_printk_unlimit(void)
{
    int pm = mount("proc", "/proc", "proc", MS_NOSUID | MS_NOEXEC | MS_NODEV, NULL) == 0;
    int r1 = r73_write_str("/proc/sys/kernel/printk_ratelimit", "0");
    int r2 = r73_write_str("/proc/sys/kernel/printk_devkmsg", "on");
    if (pm) (void)umount2("/proc", MNT_DETACH);
    r73_kmsg_line("<4>R73_PRINTK ratelimit_rc=%d devkmsg_rc=%d proc_mounted=%d", r1, r2, pm);
}

/* R73x: why are the DSP remoteprocs not bound? (no debugfs in this kernel: use
 * the driver link, waiting_for_supplier and the fw_devlink device links). */
static void r73_read_small(const char *path, char *out, size_t cap)
{
    out[0] = 0;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) { snprintf(out, cap, "rc=%d", -errno); return; }
    ssize_t n = read(fd, out, cap - 1); close(fd);
    if (n < 0) { snprintf(out, cap, "rd=%d", -errno); return; }
    out[n] = 0; char *nl = strchr(out, '\n'); if (nl) *nl = 0;
}
static void r73_deferred_diag(void)
{
    static const char *const devs[] = { "3000000.remoteproc-adsp", "32300000.remoteproc-cdsp",
        "c300000.power-controller", "soc:qcom,msm-adsp-loader", "soc:qcom,msm-cdsp-loader", NULL };
    char path[320], v[128], tgt[256];
    for (int i = 0; devs[i]; ++i) {
        snprintf(path, sizeof path, "/sys/bus/platform/devices/%s/driver", devs[i]);
        ssize_t n = readlink(path, tgt, sizeof tgt - 1);
        if (n >= 0) tgt[n] = 0; else snprintf(tgt, sizeof tgt, "none(%d)", -errno);
        char *drv = strrchr(tgt, '/'); drv = drv ? drv + 1 : tgt;
        snprintf(path, sizeof path, "/sys/bus/platform/devices/%s/waiting_for_supplier", devs[i]);
        r73_read_small(path, v, sizeof v);
        r73_kmsg_line("<4>R73_DEFER dev=%s driver=%s waiting_for_supplier=%s", devs[i], drv, v);
    }
    DIR *d = opendir("/sys/class/devlink");
    if (!d) { r73_kmsg_line("<4>R73_DEFER devlink opendir rc=%d", -errno); return; }
    struct dirent *e; int shown = 0, total = 0, notactive = 0;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        ++total;
        snprintf(path, sizeof path, "/sys/class/devlink/%s/status", e->d_name);
        r73_read_small(path, v, sizeof v);
        int interesting = strstr(e->d_name, "remoteproc") || strstr(e->d_name, "loader") ||
                          strstr(e->d_name, "power-controller");
        if (strcmp(v, "active")) ++notactive;
        if ((interesting || strcmp(v, "active")) && shown < 80) {
            r73_kmsg_line("<4>R73_DEFER link %s status=%s", e->d_name, v); ++shown; }
    }
    closedir(d);
    r73_kmsg_line("<4>R73_DEFER devlinks total=%d not_active=%d shown=%d", total, notactive, shown);
}

static int r73_relocate_stage(void)
{
    int rc = r73_stage_loop();
    return rc ? r73_relocate_stage_tmpfs() : 0;
}
int main(int argc, char **argv, char **envp)
{
    int sockets[2], run_rc, gate_rc = -EIO, rcfd_installed = 0;
    char run_id[ID_CAP];
    pid_t child;
    (void)argc; (void)argv;
    if (getpid() != 1) {
        fprintf(stderr, "r61 observer must be started as PID1 with rdinit=/r49-init\n");
        return 2;
    }
    run_rc = load_run_id(run_id); /* Original ramdisk path, before child chroot. */
    if (run_rc) { for (;;) pause(); } /* Invalid round identity: no bootstrap writes. */
    int control = -1;
    long long setup_deadline = now_ms() + SETUP_MS;
    if (!socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0, sockets)) {
        /* Keep the parent's CLOEXEC control socket out of the inherited rc slot. */
        if (sockets[0] == STAGE_RC_FD) { int swap = sockets[0]; sockets[0] = sockets[1]; sockets[1] = swap; }
        child = fork();
        if (!child) { close(sockets[0]); collector(sockets[1], run_id, run_rc, setup_deadline); }
        close(sockets[1]);
        if (child > 0) {
            control = sockets[0];
            int rcdir = wait_ready_rcfd(control, setup_deadline);
            gate_rc = rcdir < 0 ? rcdir : install_rcfd(rcdir);
            if (!gate_rc) rcfd_installed = 1;
        } else close(sockets[0]);
    }
    if (!gate_rc && control >= 0) {
        control_send(control, CONTROL_EXEC, 0);
        long long armed_deadline = now_ms() + 3000;
        control_arm_window_send(control, armed_deadline);
        gate_rc = wait_control(control, CONTROL_ARMED, armed_deadline);
    }
    /* Fail closed before Android: the kernel deadman remains the only reset. */
    if (gate_rc) {
        if (rcfd_installed) close(STAGE_RC_FD);
        for (;;) pause();
    }
    r73_seq_modules();
    r73_printk_unlimit();
    {   int sm = mount("sysfs", "/sys", "sysfs", MS_NOSUID | MS_NOEXEC | MS_NODEV, NULL) == 0;
        r73_heap_diag();
        r73_deferred_diag();
        (void)r73_relocate_stage();
        if (sm) (void)umount2("/sys", MNT_DETACH); }
    char *const init_argv[] = { (char *)"/init", NULL };
    execve("/init", init_argv, envp);
    int exec_rc = -errno;
    if (rcfd_installed) close(STAGE_RC_FD);
    if (control >= 0) control_send(control, CONTROL_EXEC_FAILED, exec_rc);
    /* PID1 never exits and never reboots. The existing kernel guard owns recovery. */
    for (;;) pause();
}
#endif
