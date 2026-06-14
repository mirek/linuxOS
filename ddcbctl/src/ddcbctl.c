/*
 * ddcbctl - DDC/CI brightness control for Linux
 *
 * Drives any DDC/CI-capable display (an iMac's internal panel, an external
 * monitor, ...) by reading/writing VCP feature 0x10 over /dev/i2c-*.  Speaks
 * the I2C transactions directly; zero external dependencies (no libddcutil,
 * no libm).  Sibling of asdbctl, which does the same job for the Apple Studio
 * Display over USB HID.
 *
 * In daemon mode the binary keeps the i2c FD open and listens on a Unix socket
 * at $XDG_RUNTIME_DIR/ddcbctl.sock, so each brightness change is a single DDC
 * write (~50ms) rather than a fresh bus scan.  After every change the daemon
 * fires GNOME's native OSD by forking gdbus against the SAME Shell extension
 * asdbctl ships (linuxOS-asdbctl@mirek.github.io) — install/enable it from the
 * asdbctl project to get the overlay; without it brightness still changes and
 * the gdbus call simply no-ops.
 *
 * CLI commands (get/set/up/down) auto-detect the daemon: if it's running they
 * are forwarded over the socket; otherwise they fall back to a direct DDC
 * operation (slower, but works without the daemon).
 *
 * The display's i2c bus is auto-detected by probing the openable /dev/i2c-*
 * buses for the first that answers a Get-VCP on feature 0x10.  Set the
 * environment variable DDCBCTL_BUS=N to pin a specific bus and skip probing.
 *
 * Usage:
 *   ddcbctl daemon            Run as daemon
 *   ddcbctl get               Print current brightness (0-100)
 *   ddcbctl set <0-100>       Set brightness percentage
 *   ddcbctl up [step]         Increase (default +5%)
 *   ddcbctl down [step]       Decrease (default -5%)
 */

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <linux/i2c-dev.h>

#include "version.h"

#define DDC_ADDR        0x37    /* DDC/CI slave address */
#define VCP_BRIGHTNESS  0x10
#define WRITE_SEED      (DDC_ADDR << 1)         /* 0x6e: checksum seed for writes */
#define READ_SEED       0x50                    /* checksum seed for read replies */
#define DDC_GAP_MS      50      /* DDC/CI spec: >=40ms between transactions */
#define MAX_I2C_BUS     32
#define DEFAULT_STEP    5
#define MAX_CLIENTS     16

#define SOCK_NAME       "ddcbctl.sock"
/* Reuse asdbctl's GNOME OSD extension (same Show(i) D-Bus method). */
#define OSD_BUS         "org.gnome.Shell"
#define OSD_PATH        "/org/gnome/Shell/Extensions/Asdbctl"
#define OSD_METHOD      "org.gnome.Shell.Extensions.Asdbctl.Show"

/* Per-display max from the Get-VCP reply (this panel reports 65535; many
 * external monitors report 100). Seeded when the bus is opened. */
static int g_max_raw = 100;

/* ---------- DDC/CI over i2c ---------- */

static long long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* Honour the DDC/CI minimum inter-transaction gap. */
static void ddc_pace(void)
{
    static long long last_op_ms = 0;
    long long wait = DDC_GAP_MS - (now_ms() - last_op_ms);
    if (wait > 0 && wait <= DDC_GAP_MS)
        usleep((useconds_t)wait * 1000);
    last_op_ms = now_ms();
}

/* Read a VCP feature; fills *cur and (if non-NULL) *max. Returns 0 on success,
 * -1 on any framing/checksum mismatch (also used to reject non-DDC buses). */
static int ddc_get_vcp(int fd, int code, int *cur, int *max)
{
    unsigned char req[5] = { 0x51, 0x82, 0x01, (unsigned char)code, 0 };
    unsigned char c = WRITE_SEED;
    for (int i = 0; i < 4; i++) c ^= req[i];
    req[4] = c;

    ddc_pace();
    if (write(fd, req, sizeof req) != (ssize_t)sizeof req)
        return -1;

    usleep(DDC_GAP_MS * 1000);                  /* let the display compose its reply */

    unsigned char resp[11];
    ddc_pace();
    if (read(fd, resp, sizeof resp) != (ssize_t)sizeof resp)
        return -1;

    unsigned char xc = READ_SEED;
    for (int i = 0; i < 10; i++) xc ^= resp[i];
    if (xc != resp[10])         return -1;       /* bad checksum */
    if (resp[2] != 0x02)        return -1;       /* not a Get-VCP reply */
    if (resp[3] != 0x00)        return -1;       /* result code != OK */
    if (resp[4] != (unsigned char)code) return -1;

    if (max) *max = (resp[6] << 8) | resp[7];
    if (cur) *cur = (resp[8] << 8) | resp[9];
    return 0;
}

static int ddc_set_vcp(int fd, int code, int val)
{
    unsigned char msg[7] = {
        0x51, 0x84, 0x03, (unsigned char)code,
        (unsigned char)((val >> 8) & 0xff), (unsigned char)(val & 0xff), 0
    };
    unsigned char c = WRITE_SEED;
    for (int i = 0; i < 6; i++) c ^= msg[i];
    msg[6] = c;

    ddc_pace();
    return write(fd, msg, sizeof msg) == (ssize_t)sizeof msg ? 0 : -1;
}

/* Open one i2c bus, point it at the DDC slave, and verify a display answers.
 * On success seeds g_max_raw and returns the fd; otherwise -1. */
static int try_open_bus(int n)
{
    char path[32];
    snprintf(path, sizeof path, "/dev/i2c-%d", n);
    int fd = open(path, O_RDWR | O_CLOEXEC);
    if (fd < 0)
        return -1;
    if (ioctl(fd, I2C_SLAVE, DDC_ADDR) < 0) {
        close(fd);
        return -1;
    }
    int cur, max;
    if (ddc_get_vcp(fd, VCP_BRIGHTNESS, &cur, &max) < 0 || max <= 0) {
        close(fd);
        return -1;
    }
    g_max_raw = max;
    return fd;
}

/* DDCBCTL_BUS pins a bus; otherwise probe every openable /dev/i2c-* (the
 * uaccess udev rule keeps non-display buses root-only, so probing is safe). */
static int open_display(void)
{
    const char *env = getenv("DDCBCTL_BUS");
    if (env && *env)
        return try_open_bus(atoi(env));

    for (int n = 0; n < MAX_I2C_BUS; n++) {
        int fd = try_open_bus(n);
        if (fd >= 0)
            return fd;
    }
    return -1;
}

/* ---------- percent <-> raw (linear; VCP 0x10 is already perceptual) ---------- */

static int pct_to_raw(int p)
{
    if (p <= 0)   return 0;
    if (p >= 100) return g_max_raw;
    return (int)((long)p * g_max_raw / 100);
}

static int raw_to_pct(int r)
{
    if (r <= 0)          return 0;
    if (r >= g_max_raw)  return 100;
    return (int)(((long)r * 100 + g_max_raw / 2) / g_max_raw);
}

static int clamp_pct(int p) { return p < 0 ? 0 : (p > 100 ? 100 : p); }

/* ---------- socket plumbing ---------- */

static void make_sockaddr(struct sockaddr_un *addr)
{
    memset(addr, 0, sizeof(*addr));
    addr->sun_family = AF_UNIX;
    const char *runtime = getenv("XDG_RUNTIME_DIR");
    if (!runtime) runtime = "/tmp";
    snprintf(addr->sun_path, sizeof(addr->sun_path), "%s/" SOCK_NAME, runtime);
}

static int connect_to_daemon(void)
{
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;

    struct sockaddr_un addr;
    make_sockaddr(&addr);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(fd);
        return -1;
    }

    struct timeval tv = { .tv_sec = 2, .tv_usec = 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    return fd;
}

/* Returns listen fd; -1 on error; -2 if another daemon already bound. */
static int start_listen_socket(struct sockaddr_un *out_addr)
{
    make_sockaddr(out_addr);

    int test = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (test >= 0) {
        if (connect(test, (struct sockaddr *)out_addr, sizeof(*out_addr)) == 0) {
            close(test);
            return -2;
        }
        close(test);
    }
    unlink(out_addr->sun_path);

    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) return -1;

    if (bind(fd, (struct sockaddr *)out_addr, sizeof(*out_addr)) < 0) {
        close(fd);
        return -1;
    }
    chmod(out_addr->sun_path, 0600);

    if (listen(fd, 16) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

/* ---------- OSD trigger ---------- */

/* Fork+exec gdbus against asdbctl's Shell extension. Fire and forget. */
static void fire_osd(int pct)
{
    char level[16];
    snprintf(level, sizeof(level), "%d", pct);

    pid_t pid = fork();
    if (pid < 0) return;
    if (pid == 0) {
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); close(dn); }
        execlp("gdbus", "gdbus", "call", "--session",
               "--dest", OSD_BUS,
               "--object-path", OSD_PATH,
               "--method", OSD_METHOD,
               level, (char *)NULL);
        _exit(127);
    }
}

/* ---------- command dispatch ---------- */

typedef enum { CMD_GET, CMD_SET, CMD_UP, CMD_DOWN, CMD_UNKNOWN } cmd_t;

static cmd_t parse_command(const char *line, int *arg, int *have_arg)
{
    char verb[16];
    int n = sscanf(line, "%15s %d", verb, arg);
    if (n < 1) return CMD_UNKNOWN;
    *have_arg = (n == 2);

    if (!strcmp(verb, "get"))  return CMD_GET;
    if (!strcmp(verb, "set"))  return CMD_SET;
    if (!strcmp(verb, "up"))   return CMD_UP;
    if (!strcmp(verb, "down")) return CMD_DOWN;
    return CMD_UNKNOWN;
}

/* Run one command against an i2c FD. Returns the (new or queried) pct, or -1.
 * Lazily seeds *cached_pct from the display. Fires OSD if brightness changed. */
static int run_command(int fd, int *cached_pct, cmd_t cmd, int arg, int have_arg)
{
    if (*cached_pct < 0) {
        int raw;
        if (ddc_get_vcp(fd, VCP_BRIGHTNESS, &raw, NULL) < 0) return -1;
        *cached_pct = raw_to_pct(raw);
    }

    int target = *cached_pct;
    int changed = 0;

    switch (cmd) {
    case CMD_GET:
        break;
    case CMD_SET:
        if (!have_arg) return -1;
        target = clamp_pct(arg);
        changed = (target != *cached_pct);
        break;
    case CMD_UP:
        target = clamp_pct(*cached_pct + (have_arg ? arg : DEFAULT_STEP));
        changed = (target != *cached_pct);
        break;
    case CMD_DOWN:
        target = clamp_pct(*cached_pct - (have_arg ? arg : DEFAULT_STEP));
        changed = (target != *cached_pct);
        break;
    default:
        return -1;
    }

    if (changed) {
        if (ddc_set_vcp(fd, VCP_BRIGHTNESS, pct_to_raw(target)) < 0) return -1;
        *cached_pct = target;
        fire_osd(target);
    }
    return *cached_pct;
}

/* ---------- daemon ---------- */

static volatile sig_atomic_t shutdown_flag = 0;

static void on_signal(int sig) { (void)sig; shutdown_flag = 1; }
static void on_sigchld(int sig)
{
    (void)sig;
    int saved = errno;
    while (waitpid(-1, NULL, WNOHANG) > 0) {}
    errno = saved;
}

static int run_daemon(void)
{
    struct sockaddr_un addr;
    int listen_fd = start_listen_socket(&addr);
    if (listen_fd == -2) {
        fprintf(stderr, "ddcbctl: another daemon is already running on %s\n",
                addr.sun_path);
        return 1;
    }
    if (listen_fd < 0) {
        fprintf(stderr, "ddcbctl: failed to bind %s: %s\n",
                addr.sun_path, strerror(errno));
        return 1;
    }

    int ddc_fd = open_display();
    if (ddc_fd < 0) {
        fprintf(stderr, "ddcbctl: no DDC/CI display found\n");
        close(listen_fd);
        unlink(addr.sun_path);
        return 1;
    }

    int cached_pct = -1;

    struct sigaction sa = {0};
    sa.sa_handler = on_signal;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT,  &sa, NULL);
    sa.sa_handler = on_sigchld;
    sa.sa_flags = SA_RESTART | SA_NOCLDSTOP;
    sigaction(SIGCHLD, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    struct pollfd fds[MAX_CLIENTS + 1];
    fds[0].fd = listen_fd;
    fds[0].events = POLLIN;
    int nfds = 1;

    fprintf(stderr, "ddcbctl %s: daemon ready on %s (max_raw=%d)\n",
            DDCBCTL_VERSION, addr.sun_path, g_max_raw);

    while (!shutdown_flag) {
        int ret = poll(fds, nfds, -1);
        if (ret < 0) {
            if (errno == EINTR) continue;
            break;
        }

        if (fds[0].revents & POLLIN) {
            for (;;) {
                int cli = accept4(listen_fd, NULL, NULL,
                                  SOCK_CLOEXEC | SOCK_NONBLOCK);
                if (cli < 0) break;
                if (nfds > MAX_CLIENTS) {
                    close(cli);
                    continue;
                }
                fds[nfds].fd = cli;
                fds[nfds].events = POLLIN;
                nfds++;
            }
        }

        for (int i = 1; i < nfds; ) {
            short ev = fds[i].revents;
            if (!(ev & (POLLIN | POLLHUP | POLLERR))) { i++; continue; }

            char buf[256];
            ssize_t n = read(fds[i].fd, buf, sizeof(buf) - 1);
            if (n > 0) {
                buf[n] = '\0';
                int arg = 0, have_arg = 0;
                cmd_t cmd = parse_command(buf, &arg, &have_arg);
                int pct = run_command(ddc_fd, &cached_pct, cmd, arg, have_arg);

                char out[16];
                int len = pct < 0
                    ? snprintf(out, sizeof(out), "err\n")
                    : snprintf(out, sizeof(out), "%d\n", pct);
                ssize_t w = write(fds[i].fd, out, len);
                (void)w;
            }

            close(fds[i].fd);
            fds[i] = fds[--nfds];
        }
    }

    close(ddc_fd);
    close(listen_fd);
    unlink(addr.sun_path);
    return 0;
}

/* ---------- client helpers ---------- */

static int send_to_daemon(const char *verb, int arg, int have_arg)
{
    int fd = connect_to_daemon();
    if (fd < 0) return -1;

    char req[64];
    int len = have_arg
        ? snprintf(req, sizeof(req), "%s %d\n", verb, arg)
        : snprintf(req, sizeof(req), "%s\n", verb);
    if (write(fd, req, len) != len) { close(fd); return -1; }

    char resp[64];
    ssize_t n = read(fd, resp, sizeof(resp) - 1);
    close(fd);
    if (n <= 0) return -1;
    resp[n] = '\0';
    if (!strncmp(resp, "err", 3)) return -1;
    return atoi(resp);
}

/* ---------- main ---------- */

static int parse_int(const char *s, int *out)
{
    char *end;
    long v = strtol(s, &end, 10);
    if (end == s || *end != '\0') return -1;
    *out = (int)v;
    return 0;
}

static void usage(const char *prog)
{
    fprintf(stderr,
        "ddcbctl " DDCBCTL_VERSION " - DDC/CI display brightness control\n"
        "\n"
        "Usage: %s <command> [args]\n"
        "  daemon            Run as background daemon (listens on socket)\n"
        "  get               Print current brightness (0-100)\n"
        "  set <0-100>       Set brightness percentage\n"
        "  up [step]         Increase (default +%d%%)\n"
        "  down [step]       Decrease (default -%d%%)\n"
        "\n"
        "Env: DDCBCTL_BUS=N   Pin /dev/i2c-N instead of auto-probing\n",
        prog, DEFAULT_STEP, DEFAULT_STEP);
}

static int do_client(cmd_t cmd, int arg, int have_arg, const char *verb)
{
    int pct = send_to_daemon(verb, arg, have_arg);
    if (pct >= 0) {
        printf("%d\n", pct);
        return 0;
    }

    /* Daemon not running - fall back to direct DDC. */
    int ddc_fd = open_display();
    if (ddc_fd < 0) {
        fprintf(stderr, "ddcbctl: no DDC/CI display found\n");
        return 1;
    }
    int cached = -1;
    pct = run_command(ddc_fd, &cached, cmd, arg, have_arg);
    close(ddc_fd);
    if (pct < 0) {
        fprintf(stderr, "ddcbctl: command failed\n");
        return 1;
    }
    printf("%d\n", pct);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2) { usage(argv[0]); return 1; }

    if (!strcmp(argv[1], "daemon"))    return run_daemon();
    if (!strcmp(argv[1], "--version") || !strcmp(argv[1], "-v")) {
        printf("%s\n", DDCBCTL_VERSION);
        return 0;
    }
    if (!strcmp(argv[1], "--help") || !strcmp(argv[1], "-h")) {
        usage(argv[0]);
        return 0;
    }

    cmd_t cmd;
    if (!strcmp(argv[1], "get"))       cmd = CMD_GET;
    else if (!strcmp(argv[1], "set"))  cmd = CMD_SET;
    else if (!strcmp(argv[1], "up"))   cmd = CMD_UP;
    else if (!strcmp(argv[1], "down")) cmd = CMD_DOWN;
    else { usage(argv[0]); return 1; }

    int arg = 0, have_arg = 0;
    if (argc >= 3) {
        if (parse_int(argv[2], &arg) < 0) {
            fprintf(stderr, "ddcbctl: invalid number: %s\n", argv[2]);
            return 1;
        }
        have_arg = 1;
    }

    if (cmd == CMD_SET && !have_arg) {
        fprintf(stderr, "ddcbctl: 'set' requires a percentage\n");
        return 1;
    }

    return do_client(cmd, arg, have_arg, argv[1]);
}
