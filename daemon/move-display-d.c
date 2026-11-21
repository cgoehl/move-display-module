/*
 * move-display-d: stream the Move's composited screen to ESP32 clients.
 *
 * Reads /dev/shm/schwung-display-live (1024 bytes, read-only mmap), and sends
 * whole frames over UDP to every client that said HELLO recently. The wire
 * format is docs/PROTOCOL.md; the device rules are docs/SCHWUNG_INTEGRATION.md
 * section 4.
 *
 * Single file, libc only. Runs on a Linux PC against a plain file:
 *
 *   move-display-d --run --source frame.bin --control none --state-dir ./state -v
 *
 * Verbs (used by the Schwung tool through host_system_cmd):
 *   --start    detach, write the pid file, return 0 once listening
 *   --stop     SIGTERM the running daemon, wait up to 1 s
 *   --status   exit 0 if running, 1 if not
 *   --run      run in the foreground (testing)
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "protocol.h"

#define DEFAULT_SOURCE "/dev/shm/schwung-display-live"
#define DEFAULT_CONTROL "/dev/shm/schwung-control"
#define DEFAULT_STATE_DIR "/data/UserData/move-display"
#define CONTROL_MIRROR_OFFSET 33

#define MAX_CLIENTS 4
#define CLIENT_TIMEOUT_US 5000000ull
#define REFRESH_US 1000000ull
#define NO_SOURCE_AFTER_US 2000000ull
#define NO_SOURCE_REPEAT_US 1000000ull
#define SOURCE_RETRY_US 2000000ull
#define MIRROR_CHECK_US 100000ull
#define TICK_NS 1000000l /* 1 kHz */
#define READ_ATTEMPTS 4
#define LOG_MAX_BYTES (64 * 1024)
#define PROC_NAME "move-display-d"

struct options {
    const char *source;
    const char *control; /* NULL: no mirror switch to check */
    const char *state_dir;
    int port;
    int verbose;
};

struct client {
    int used;
    struct sockaddr_in addr;
    uint64_t last_hello_us;
    char name[MD_HELLO_NAME_MAX + 1];
};

enum source_state { SRC_MISSING, SRC_STALE, SRC_LIVE };

static const char *source_state_name[] = { "missing", "stale", "live" };

struct daemon {
    struct options opt;
    int sock;
    uint32_t session;
    uint32_t seq;

    const uint8_t *src; /* mmap of the source, or NULL */
    uint64_t next_source_try_us;

    int mirror_on;          /* last value of the mirror switch; 1 if not checked */
    uint64_t next_mirror_us;

    enum source_state state;
    uint64_t unavailable_since_us; /* 0 while available */
    uint64_t next_no_source_us;

    uint8_t frame[MD_FRAME_BYTES]; /* last frame taken from the source */
    int have_frame;
    uint8_t sent[MD_FRAME_BYTES]; /* last frame sent */
    int have_sent;
    uint32_t frame_t_us;
    uint64_t last_send_us;

    struct client clients[MAX_CLIENTS];
    int status_dirty;

    char pid_path[512];
    char status_path[512];
    char log_path[512];
};

static volatile sig_atomic_t g_stop;

/* ---------- time, logging ---------- */

static uint64_t now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)ts.tv_nsec / 1000ull;
}

static const char *g_log_path;
static int g_log_stderr;

static void md_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void md_log(const char *fmt, ...)
{
    char line[512];
    char stamp[32];
    time_t t = time(NULL);
    struct tm tm;
    va_list ap;

    localtime_r(&t, &tm);
    strftime(stamp, sizeof stamp, "%Y-%m-%d %H:%M:%S", &tm);
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);

    if (g_log_stderr)
        fprintf(stderr, "%s %s\n", stamp, line);
    if (g_log_path) {
        struct stat st;
        /* Size cap: the log lives on eMMC and only gets rare lines. */
        if (stat(g_log_path, &st) == 0 && st.st_size > LOG_MAX_BYTES) {
            char old[600];
            snprintf(old, sizeof old, "%s.1", g_log_path);
            rename(g_log_path, old);
        }
        FILE *f = fopen(g_log_path, "a");
        if (f) {
            fprintf(f, "%s %s\n", stamp, line);
            fclose(f);
        }
    }
}

/* Printable ASCII only; used for client names in logs and JSON. */
static void sanitize(char *dst, size_t cap, const uint8_t *src, size_t n)
{
    size_t j = 0;
    for (size_t i = 0; i < n && j + 1 < cap; i++) {
        uint8_t c = src[i];
        dst[j++] = (c >= 0x20 && c < 0x7f && c != '"' && c != '\\') ? (char)c : '?';
    }
    dst[j] = 0;
}

static void addr_str(const struct sockaddr_in *a, char *buf, size_t cap)
{
    char ip[INET_ADDRSTRLEN];
    inet_ntop(AF_INET, &a->sin_addr, ip, sizeof ip);
    snprintf(buf, cap, "%s:%u", ip, (unsigned)ntohs(a->sin_port));
}

/* ---------- state files ---------- */

static int ensure_dir(const char *path)
{
    if (mkdir(path, 0755) == 0 || errno == EEXIST)
        return 0;
    return -1;
}

static void set_paths(struct daemon *d)
{
    snprintf(d->pid_path, sizeof d->pid_path, "%s/move-display.pid", d->opt.state_dir);
    snprintf(d->status_path, sizeof d->status_path, "%s/status.json", d->opt.state_dir);
    snprintf(d->log_path, sizeof d->log_path, "%s/daemon.log", d->opt.state_dir);
}

static int write_file_atomic(const char *path, const char *data, size_t len)
{
    char tmp[600];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0)
        return -1;
    ssize_t w = write(fd, data, len);
    close(fd);
    if (w != (ssize_t)len) {
        unlink(tmp);
        return -1;
    }
    return rename(tmp, path);
}

static void write_status(struct daemon *d)
{
    char buf[1024];
    size_t n = 0;
    int first = 1;

    n += (size_t)snprintf(buf + n, sizeof buf - n,
                          "{\"pid\":%d,\"port\":%d,\"source\":\"%s\",\"clients\":[",
                          (int)getpid(), d->opt.port, source_state_name[d->state]);
    for (int i = 0; i < MAX_CLIENTS; i++) {
        const struct client *c = &d->clients[i];
        char a[32];
        if (!c->used)
            continue;
        addr_str(&c->addr, a, sizeof a);
        n += (size_t)snprintf(buf + n, sizeof buf - n, "%s{\"addr\":\"%s\",\"name\":\"%s\"}",
                              first ? "" : ",", a, c->name);
        first = 0;
    }
    n += (size_t)snprintf(buf + n, sizeof buf - n, "]}\n");
    if (write_file_atomic(d->status_path, buf, n) != 0 && d->opt.verbose)
        md_log("cannot write %s: %s", d->status_path, strerror(errno));
    d->status_dirty = 0;
}

static pid_t read_pid(const char *pid_path)
{
    char buf[32] = { 0 };
    int fd = open(pid_path, O_RDONLY);
    if (fd < 0)
        return 0;
    ssize_t n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n <= 0)
        return 0;
    long v = strtol(buf, NULL, 10);
    return v > 1 ? (pid_t)v : 0;
}

/* Running and really ours (guards against pid reuse after a reboot). */
static int pid_is_daemon(pid_t pid)
{
    char path[64], comm[64] = { 0 };
    if (pid <= 1 || kill(pid, 0) != 0)
        return 0;
    snprintf(path, sizeof path, "/proc/%d/comm", (int)pid);
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return 1; /* no /proc: trust kill() */
    ssize_t n = read(fd, comm, sizeof comm - 1);
    close(fd);
    if (n > 0 && comm[n - 1] == '\n')
        comm[n - 1] = 0;
    return strcmp(comm, PROC_NAME) == 0;
}

/* ---------- source ---------- */

static void try_map_source(struct daemon *d, uint64_t now)
{
    struct stat st;
    if (d->src || now < d->next_source_try_us)
        return;
    d->next_source_try_us = now + SOURCE_RETRY_US;

    int fd = open(d->opt.source, O_RDONLY);
    if (fd < 0)
        return;
    /* Never map past the end of the file (SIGBUS). */
    if (fstat(fd, &st) != 0 || st.st_size < MD_FRAME_BYTES) {
        close(fd);
        return;
    }
    void *p = mmap(NULL, MD_FRAME_BYTES, PROT_READ, MAP_SHARED, fd, 0);
    close(fd);
    if (p == MAP_FAILED) {
        md_log("mmap %s: %s", d->opt.source, strerror(errno));
        return;
    }
    d->src = p; /* kept for the daemon's lifetime: the segment is never unlinked */
    md_log("source mapped: %s", d->opt.source);
}

/* Copy twice, accept only identical copies (no sequence counter in the
 * segment, so this guards against a torn read). */
static int take_frame(struct daemon *d)
{
    uint8_t a[MD_FRAME_BYTES], b[MD_FRAME_BYTES];
    if (!d->src)
        return 0;
    for (int i = 0; i < READ_ATTEMPTS; i++) {
        memcpy(a, d->src, MD_FRAME_BYTES);
        memcpy(b, d->src, MD_FRAME_BYTES);
        if (memcmp(a, b, MD_FRAME_BYTES) == 0) {
            memcpy(d->frame, a, MD_FRAME_BYTES);
            d->have_frame = 1;
            return 1;
        }
    }
    return 0;
}

static void check_mirror(struct daemon *d, uint64_t now)
{
    uint8_t v;
    if (!d->opt.control) {
        d->mirror_on = 1;
        return;
    }
    if (now < d->next_mirror_us)
        return;
    d->next_mirror_us = now + MIRROR_CHECK_US;

    int fd = open(d->opt.control, O_RDONLY);
    if (fd < 0) {
        d->mirror_on = 0;
        return;
    }
    /* pread: reads only what exists, never maps past the end. */
    d->mirror_on = pread(fd, &v, 1, CONTROL_MIRROR_OFFSET) == 1 && v != 0;
    close(fd);
}

/* ---------- sending ---------- */

static void send_to(struct daemon *d, const struct client *c, const uint8_t *buf, size_t len)
{
    ssize_t r = sendto(d->sock, buf, len, 0, (const struct sockaddr *)&c->addr, sizeof c->addr);
    /* No queueing: on EAGAIN/ENOBUFS the frame is skipped; the next change or
     * refresh carries the truth. */
    if (r < 0 && d->opt.verbose && errno != EAGAIN && errno != ENOBUFS) {
        char a[32];
        addr_str(&c->addr, a, sizeof a);
        md_log("sendto %s: %s", a, strerror(errno));
    }
}

static int client_count(const struct daemon *d)
{
    int n = 0;
    for (int i = 0; i < MAX_CLIENTS; i++)
        n += d->clients[i].used;
    return n;
}

/* Sends the current frame to one client (only != NULL) or all. */
static void send_frame(struct daemon *d, const struct client *only, int refresh, uint64_t now)
{
    uint8_t buf[MD_FRAME_LEN];
    struct md_head h = { 0 };

    if (!d->have_frame || (!only && client_count(d) == 0))
        return;
    h.flags = (uint8_t)((refresh ? MD_FRAME_REFRESH : 0) |
                        (d->state != SRC_LIVE ? MD_FRAME_SOURCE_STALE : 0));
    h.session = d->session;
    h.seq = ++d->seq;
    h.t_us = d->frame_t_us;
    md_encode_frame(buf, &h, d->frame);

    for (int i = 0; i < MAX_CLIENTS; i++) {
        const struct client *c = &d->clients[i];
        if (c->used && (!only || c == only))
            send_to(d, c, buf, sizeof buf);
    }
    memcpy(d->sent, d->frame, MD_FRAME_BYTES);
    d->have_sent = 1;
    d->last_send_us = now;
}

static void send_status(struct daemon *d, const struct client *only, uint32_t code, uint64_t now)
{
    uint8_t buf[MD_STATUS_LEN];
    struct md_head h = { 0 };
    h.session = d->session;
    h.t_us = (uint32_t)now;
    md_encode_status(buf, &h, code);
    for (int i = 0; i < MAX_CLIENTS; i++) {
        const struct client *c = &d->clients[i];
        if (c->used && (!only || c == only))
            send_to(d, c, buf, sizeof buf);
    }
}

/* ---------- clients ---------- */

static int same_addr(const struct sockaddr_in *a, const struct sockaddr_in *b)
{
    return a->sin_addr.s_addr == b->sin_addr.s_addr && a->sin_port == b->sin_port;
}

static void handle_hello(struct daemon *d, const uint8_t *buf, size_t len,
                         const struct md_head *h, const struct sockaddr_in *from, uint64_t now)
{
    struct client *c = NULL, *free_slot = NULL;
    int is_new = 0;
    char a[32];

    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (d->clients[i].used && same_addr(&d->clients[i].addr, from))
            c = &d->clients[i];
        else if (!d->clients[i].used && !free_slot)
            free_slot = &d->clients[i];
    }
    addr_str(from, a, sizeof a);
    if (!c) {
        if (!free_slot) {
            if (d->opt.verbose)
                md_log("client table full, ignoring %s", a);
            return;
        }
        c = free_slot;
        memset(c, 0, sizeof *c);
        c->used = 1;
        c->addr = *from;
        is_new = 1;
    }
    c->last_hello_us = now;
    if (len > MD_HEADER_LEN) {
        char name[MD_HELLO_NAME_MAX + 1];
        sanitize(name, sizeof name, buf + MD_HEADER_LEN, len - MD_HEADER_LEN);
        if (strcmp(name, c->name) != 0) {
            strcpy(c->name, name);
            d->status_dirty = 1;
        }
    }
    if (is_new) {
        md_log("client added: %s (%s)", a, c->name[0] ? c->name : "unnamed");
        d->status_dirty = 1;
    }
    if (d->opt.verbose && h->seq != 0 && h->session != 0) {
        /* t_us echoes the last drawn FRAME: an approximate sent→drawn age. */
        uint32_t age = (uint32_t)now - h->t_us;
        md_log("hello %s seq=%u drawn_age<=%u.%03u ms", a, h->seq, age / 1000, age % 1000);
    }
    if (is_new || (h->flags & MD_HELLO_WANT_FRAME_NOW)) {
        if (d->have_frame)
            send_frame(d, c, 0, now);
        else if (d->unavailable_since_us && now - d->unavailable_since_us >= NO_SOURCE_AFTER_US)
            send_status(d, c, MD_STATUS_NO_SOURCE, now);
    }
}

static void expire_clients(struct daemon *d, uint64_t now)
{
    for (int i = 0; i < MAX_CLIENTS; i++) {
        struct client *c = &d->clients[i];
        if (c->used && now - c->last_hello_us > CLIENT_TIMEOUT_US) {
            char a[32];
            addr_str(&c->addr, a, sizeof a);
            md_log("client dropped: %s (%s)", a, c->name[0] ? c->name : "unnamed");
            c->used = 0;
            d->status_dirty = 1;
        }
    }
}

static void drain_socket(struct daemon *d, uint64_t now)
{
    uint8_t buf[256];
    for (;;) {
        struct sockaddr_in from;
        socklen_t fl = sizeof from;
        ssize_t n = recvfrom(d->sock, buf, sizeof buf, MSG_DONTWAIT, (struct sockaddr *)&from, &fl);
        struct md_head h;
        if (n < 0)
            return;
        if (fl != sizeof from || from.sin_family != AF_INET)
            continue;
        /* Wrong magic, version or length: drop, never reply. */
        if (!md_decode_header(buf, (size_t)n, &h) || h.type != MD_TYPE_HELLO)
            continue;
        handle_hello(d, buf, (size_t)n, &h, &from, now);
    }
}

/* ---------- main loop ---------- */

static void update_source_state(struct daemon *d, uint64_t now)
{
    enum source_state s = !d->src ? SRC_MISSING : d->mirror_on ? SRC_LIVE : SRC_STALE;
    if (s != d->state) {
        md_log("source %s -> %s", source_state_name[d->state], source_state_name[s]);
        d->state = s;
        d->status_dirty = 1;
    }
    if (s == SRC_LIVE) {
        d->unavailable_since_us = 0;
        return;
    }
    if (!d->unavailable_since_us) {
        d->unavailable_since_us = now;
        d->next_no_source_us = now + NO_SOURCE_AFTER_US;
    }
    /* NO_SOURCE once after 2 s, then every 1000 ms while it lasts. */
    if (now >= d->next_no_source_us) {
        send_status(d, NULL, MD_STATUS_NO_SOURCE, now);
        d->next_no_source_us = now + NO_SOURCE_REPEAT_US;
    }
}

static void tick(struct daemon *d)
{
    uint64_t now = now_us();

    try_map_source(d, now);
    check_mirror(d, now);
    update_source_state(d, now);
    drain_socket(d, now);
    expire_clients(d, now);

    if (take_frame(d) && (!d->have_sent || memcmp(d->frame, d->sent, MD_FRAME_BYTES) != 0)) {
        d->frame_t_us = (uint32_t)now;
        send_frame(d, NULL, 0, now);
    } else if (d->have_frame && now - d->last_send_us >= REFRESH_US) {
        d->frame_t_us = (uint32_t)now;
        send_frame(d, NULL, 1, now);
        if (client_count(d) == 0)
            d->last_send_us = now; /* nobody to refresh; keep the timer moving */
    }
    if (d->status_dirty)
        write_status(d);
}

static void on_signal(int sig)
{
    (void)sig;
    g_stop = 1;
}

static void set_scheduling(void)
{
    struct sched_param sp = { 0 };
    cpu_set_t set;
    long ncpu = sysconf(_SC_NPROCESSORS_CONF);

    /* Never realtime: shadow_ui runs SCHED_FIFO and host_system_cmd already
     * drops to SCHED_OTHER, but be explicit. */
    if (sched_setscheduler(0, SCHED_OTHER, &sp) != 0)
        md_log("sched_setscheduler: %s", strerror(errno));
    /* Cores 0-2; core 3 is the audio/SPI thread. */
    CPU_ZERO(&set);
    for (int i = 0; i < 3 && i < ncpu; i++)
        CPU_SET(i, &set);
    if (sched_setaffinity(0, sizeof set, &set) != 0)
        md_log("sched_setaffinity: %s", strerror(errno));
}

static uint32_t random_u32(void)
{
    uint32_t v = 0;
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd >= 0) {
        if (read(fd, &v, sizeof v) != sizeof v)
            v = 0;
        close(fd);
    }
    if (!v)
        v = (uint32_t)now_us() ^ ((uint32_t)getpid() << 16);
    return v ? v : 1;
}

static int open_socket(int port)
{
    struct sockaddr_in a;
    int one = 1;
    int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (s < 0)
        return -1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(s, (struct sockaddr *)&a, sizeof a) != 0) {
        int e = errno;
        close(s);
        errno = e;
        return -1;
    }
    fcntl(s, F_SETFL, fcntl(s, F_GETFL) | O_NONBLOCK);
    return s;
}

/* Runs the daemon. ready_fd >= 0: write one byte once listening (--start). */
static int run(struct options *opt, int ready_fd)
{
    static struct daemon d; /* static: zeroed, off the stack */
    struct sigaction sa;
    struct timespec next;

    d.opt = *opt;
    set_paths(&d);
    g_log_path = d.log_path;

    d.sock = open_socket(opt->port);
    if (d.sock < 0) {
        md_log("bind UDP %d: %s", opt->port, strerror(errno));
        return 1;
    }
    {
        char pid[32];
        int n = snprintf(pid, sizeof pid, "%d\n", (int)getpid());
        if (write_file_atomic(d.pid_path, pid, (size_t)n) != 0) {
            md_log("cannot write %s: %s", d.pid_path, strerror(errno));
            close(d.sock);
            return 1;
        }
    }

    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);
    signal(SIGHUP, SIG_IGN);
    set_scheduling();

    d.session = random_u32();
    d.state = SRC_MISSING;
    d.mirror_on = 1;
    d.status_dirty = 1;
    md_log("started pid=%d port=%d session=%08x source=%s", (int)getpid(), opt->port, d.session,
         opt->source);

    if (ready_fd >= 0) {
        char ok = 1;
        if (write(ready_fd, &ok, 1) != 1) { /* parent gone; keep running */
        }
        close(ready_fd);
    }

    clock_gettime(CLOCK_MONOTONIC, &next);
    while (!g_stop) {
        tick(&d);
        /* Sleep against a deadline, not after the work. */
        next.tv_nsec += TICK_NS;
        if (next.tv_nsec >= 1000000000l) {
            next.tv_nsec -= 1000000000l;
            next.tv_sec++;
        }
        while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL) == EINTR && !g_stop) {
        }
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        if (ts.tv_sec > next.tv_sec + 1) /* clock jump or long stall: resync */
            next = ts;
    }

    send_status(&d, NULL, MD_STATUS_STOPPING, now_us());
    unlink(d.status_path);
    if (read_pid(d.pid_path) == getpid())
        unlink(d.pid_path);
    md_log("stopped");
    close(d.sock);
    return 0;
}

/* ---------- verbs ---------- */

static int verb_status(struct options *opt)
{
    struct daemon d;
    memset(&d, 0, sizeof d);
    d.opt = *opt;
    set_paths(&d);
    return pid_is_daemon(read_pid(d.pid_path)) ? 0 : 1;
}

static int verb_stop(struct options *opt)
{
    struct daemon d;
    memset(&d, 0, sizeof d);
    d.opt = *opt;
    set_paths(&d);
    pid_t pid = read_pid(d.pid_path);
    if (!pid_is_daemon(pid)) {
        unlink(d.pid_path);
        return 0;
    }
    kill(pid, SIGTERM);
    for (int i = 0; i < 100; i++) { /* up to 1 s */
        if (!pid_is_daemon(pid))
            return 0;
        usleep(10000);
    }
    kill(pid, SIGKILL);
    usleep(50000);
    if (pid_is_daemon(pid))
        return 1;
    unlink(d.pid_path);
    unlink(d.status_path);
    return 0;
}

static int verb_start(struct options *opt)
{
    int pfd[2];
    if (verb_status(opt) == 0)
        return 0; /* already running */
    if (pipe(pfd) != 0)
        return 1;

    pid_t p = fork();
    if (p < 0)
        return 1;
    if (p == 0) {
        /* Double fork + setsid: detach from shadow_ui's shell entirely. */
        close(pfd[0]);
        if (setsid() < 0)
            _exit(1);
        p = fork();
        if (p < 0)
            _exit(1);
        if (p > 0)
            _exit(0);
        int null = open("/dev/null", O_RDWR);
        if (null >= 0) {
            dup2(null, 0);
            dup2(null, 1);
            dup2(null, 2);
            if (null > 2)
                close(null);
        }
        umask(022);
        if (chdir("/") != 0) { /* not fatal */
        }
        g_log_stderr = 0;
        _exit(run(opt, pfd[1]));
    }

    close(pfd[1]);
    waitpid(p, NULL, 0);
    /* Wait until the daemon is listening (or has failed and closed the pipe). */
    char ok = 0;
    ssize_t n;
    do {
        n = read(pfd[0], &ok, 1);
    } while (n < 0 && errno == EINTR);
    close(pfd[0]);
    return (n == 1 && ok == 1) ? 0 : 1;
}

static void usage(FILE *f)
{
    fprintf(f,
            "usage: " PROC_NAME " --start|--stop|--status|--run [options]\n"
            "  --source PATH     frame source (default " DEFAULT_SOURCE ")\n"
            "  --control PATH    Schwung control segment, or 'none' (default " DEFAULT_CONTROL ")\n"
            "  --state-dir DIR   pid, status and log (default " DEFAULT_STATE_DIR ")\n"
            "  --port N          UDP port (default %d)\n"
            "  -v                verbose (log every hello; with --run also to stderr)\n",
            MD_PORT);
}

int main(int argc, char **argv)
{
    struct options opt = { DEFAULT_SOURCE, DEFAULT_CONTROL, DEFAULT_STATE_DIR, MD_PORT, 0 };
    const char *verb = NULL;

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        int has_val = i + 1 < argc;
        if (!strcmp(a, "--start") || !strcmp(a, "--stop") || !strcmp(a, "--status") ||
            !strcmp(a, "--run")) {
            verb = a + 2;
        } else if (!strcmp(a, "--source") && has_val) {
            opt.source = argv[++i];
        } else if (!strcmp(a, "--control") && has_val) {
            opt.control = argv[++i];
            if (!strcmp(opt.control, "none"))
                opt.control = NULL;
        } else if (!strcmp(a, "--state-dir") && has_val) {
            opt.state_dir = argv[++i];
        } else if (!strcmp(a, "--port") && has_val) {
            opt.port = atoi(argv[++i]);
        } else if (!strcmp(a, "-v")) {
            opt.verbose = 1;
        } else if (!strcmp(a, "-h") || !strcmp(a, "--help")) {
            usage(stdout);
            return 0;
        } else {
            usage(stderr);
            return 2;
        }
    }
    if (!verb || opt.port <= 0 || opt.port > 65535) {
        usage(stderr);
        return 2;
    }
    if (!strcmp(verb, "status"))
        return verb_status(&opt);
    if (!strcmp(verb, "stop"))
        return verb_stop(&opt);
    if (ensure_dir(opt.state_dir) != 0) {
        fprintf(stderr, "cannot create %s: %s\n", opt.state_dir, strerror(errno));
        return 1;
    }
    if (!strcmp(verb, "start"))
        return verb_start(&opt);
    if (verb_status(&opt) == 0) {
        fprintf(stderr, PROC_NAME " is already running\n");
        return 1;
    }
    g_log_stderr = 1;
    return run(&opt, -1);
}
