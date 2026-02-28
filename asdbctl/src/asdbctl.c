/*
 * asdbctl - Apple Studio Display brightness control for Linux
 *
 * Speaks USB HID directly to the display (vendor 05ac, product 1114).  Zero
 * external dependencies; links only -lm.
 *
 * In daemon mode the binary keeps the hidraw FD open and listens on a Unix
 * socket at $XDG_RUNTIME_DIR/asdbctl.sock, so each brightness change is a
 * single ioctl (~1ms) rather than a fresh hidraw scan.  After every change
 * the daemon fires GNOME's native OSD by forking gdbus against the
 * linuxOS-asdbctl@mirek.github.io Shell extension.
 *
 * CLI commands (get/set/up/down) auto-detect the daemon: if it's running
 * they're forwarded over the socket; otherwise they fall back to a direct
 * hidraw operation (slower, but works without the daemon).
 *
 * Usage:
 *   asdbctl daemon            Run as daemon
 *   asdbctl get               Print current brightness (0-100)
 *   asdbctl set <0-100>       Set brightness percentage
 *   asdbctl up [step]         Increase (default +5%)
 *   asdbctl down [step]       Decrease (default -5%)
 */

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#include <linux/hidraw.h>

#include "version.h"

#define APPLE_VID       0x05ac
#define ASD_PID         0x1114
#define REPORT_ID       0x01
#define REPORT_SIZE     7

#define BRIGHTNESS_MIN  400
#define BRIGHTNESS_MAX  60000
#define DEFAULT_STEP    5
#define GAMMA           2.2
#define MAX_CLIENTS     16

#define SOCK_NAME       "asdbctl.sock"
#define OSD_BUS         "org.gnome.Shell"
#define OSD_PATH        "/org/gnome/Shell/Extensions/Asdbctl"
#define OSD_METHOD      "org.gnome.Shell.Extensions.Asdbctl.Show"

/* ---------- HID brightness ---------- */

static int is_monitor_interface(int fd)
{
    int desc_size = 0;
    if (ioctl(fd, HIDIOCGRDESCSIZE, &desc_size) < 0 || desc_size <= 0)
        return 0;

    struct hidraw_report_descriptor rdesc;
    rdesc.size = desc_size;
    if (ioctl(fd, HIDIOCGRDESC, &rdesc) < 0)
        return 0;

    for (int i = 0; i < desc_size; ) {
        unsigned char b = rdesc.value[i];
        /* long items */
        if (b == 0xfe) {
            if (i + 1 >= desc_size) break;
            i += 3 + rdesc.value[i + 1];
            continue;
        }
        int sz = b & 0x03;
        if (sz == 3) sz = 4;
        int type = (b >> 2) & 0x03;
        int tag  = (b >> 4) & 0x0f;
        /* Global / Usage Page */
        if (type == 1 && tag == 0 && sz >= 1 && i + sz < desc_size) {
            int page = rdesc.value[i + 1];
            if (sz >= 2)
                page |= rdesc.value[i + 2] << 8;
            if (page == 0x80)  /* USB Monitor page */
                return 1;
        }
        i += 1 + sz;
    }
    return 0;
}

static int open_display(void)
{
    char path[32];
    struct hidraw_devinfo info;

    for (int i = 0; i < 64; i++) {
        snprintf(path, sizeof(path), "/dev/hidraw%d", i);
        int fd = open(path, O_RDWR | O_CLOEXEC);
        if (fd < 0)
            continue;
        if (ioctl(fd, HIDIOCGRAWINFO, &info) < 0 ||
            info.vendor != APPLE_VID || info.product != ASD_PID) {
            close(fd);
            continue;
        }
        if (!is_monitor_interface(fd)) {
            close(fd);
            continue;
        }
        return fd;
    }
    return -1;
}

static int get_raw(int fd)
{
    unsigned char buf[REPORT_SIZE] = { REPORT_ID };
    if (ioctl(fd, HIDIOCGFEATURE(REPORT_SIZE), buf) < 0)
        return -1;
    return buf[1] | (buf[2] << 8);
}

static int set_raw(int fd, int val)
{
    if (val < BRIGHTNESS_MIN) val = BRIGHTNESS_MIN;
    if (val > BRIGHTNESS_MAX) val = BRIGHTNESS_MAX;

    /* Read first to preserve vendor field (bytes 5-6) */
    unsigned char buf[REPORT_SIZE] = {0};
    buf[0] = REPORT_ID;
    if (ioctl(fd, HIDIOCGFEATURE(REPORT_SIZE), buf) < 0)
        memset(buf, 0, sizeof(buf));

    buf[0] = REPORT_ID;
    buf[1] = val & 0xff;
    buf[2] = (val >> 8) & 0xff;
    buf[3] = 0;
    buf[4] = 0;
    return ioctl(fd, HIDIOCSFEATURE(REPORT_SIZE), buf) < 0 ? -1 : 0;
}

/* Perceptual brightness curve (gamma 2.2) so each 1% step feels equal. */
static int pct_to_raw(int p)
{
    if (p <= 0) return BRIGHTNESS_MIN;
    if (p >= 100) return BRIGHTNESS_MAX;
    double t = pow(p / 100.0, GAMMA);
    return BRIGHTNESS_MIN + (int)((BRIGHTNESS_MAX - BRIGHTNESS_MIN) * t + 0.5);
}

static int raw_to_pct(int r)
{
    if (r <= BRIGHTNESS_MIN) return 0;
    if (r >= BRIGHTNESS_MAX) return 100;
    double t = (double)(r - BRIGHTNESS_MIN) / (BRIGHTNESS_MAX - BRIGHTNESS_MIN);
    return (int)(100.0 * pow(t, 1.0 / GAMMA) + 0.5);
}

static int clamp_pct(int p) { return p < 0 ? 0 : (p > 100 ? 100 : p); }

/* ---------- socket plumbing ---------- */

static void make_sockaddr(struct sockaddr_un *addr)
{
    memset(addr, 0, sizeof(*addr));
    addr->sun_family = AF_UNIX;
    const char *runtime = getenv("XDG_RUNTIME_DIR");
    if (!runtime) runtime = "/tmp";
    snprintf(addr->sun_path, sizeof(addr->sun_path),
             "%s/" SOCK_NAME, runtime);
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

    /* Safety timeout so a wedged daemon can't hang the CLI forever. */
    struct timeval tv = { .tv_sec = 2, .tv_usec = 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    return fd;
}

/* Returns listen fd; -1 on error; -2 if another daemon already bound.
 * On success, *out_addr holds the bound address (use .sun_path for unlink). */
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

/* Fork+exec gdbus against the linuxOS-asdbctl@mirek.github.io Shell extension.  Fire and
 * forget; SIGCHLD reaps. */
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

/* Run one command against a hidraw FD. Returns the (new or queried) pct,
 * or -1 on error.  Lazily populates *cached_pct from hardware.  Fires OSD
 * if brightness actually changed. */
static int run_command(int hid_fd, int *cached_pct,
                       cmd_t cmd, int arg, int have_arg)
{
    if (*cached_pct < 0) {
        int raw = get_raw(hid_fd);
        if (raw < 0) return -1;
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
        if (set_raw(hid_fd, pct_to_raw(target)) < 0) return -1;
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
        fprintf(stderr, "asdbctl: another daemon is already running on %s\n",
                addr.sun_path);
        return 1;
    }
    if (listen_fd < 0) {
        fprintf(stderr, "asdbctl: failed to bind %s: %s\n",
                addr.sun_path, strerror(errno));
        return 1;
    }

    int hid_fd = open_display();
    if (hid_fd < 0) {
        fprintf(stderr, "asdbctl: Apple Studio Display not found\n");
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

    fprintf(stderr, "asdbctl %s: daemon ready on %s\n",
            ASDBCTL_VERSION, addr.sun_path);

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
                int pct = run_command(hid_fd, &cached_pct, cmd, arg, have_arg);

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

    close(hid_fd);
    close(listen_fd);
    unlink(addr.sun_path);
    return 0;
}

/* ---------- client helpers ---------- */

/* Send a single command to the daemon, read back the percent or "err". */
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
        "asdbctl " ASDBCTL_VERSION " - Apple Studio Display brightness control\n"
        "\n"
        "Usage: %s <command> [args]\n"
        "  daemon            Run as background daemon (listens on socket)\n"
        "  get               Print current brightness (0-100)\n"
        "  set <0-100>       Set brightness percentage\n"
        "  up [step]         Increase (default +%d%%)\n"
        "  down [step]       Decrease (default -%d%%)\n",
        prog, DEFAULT_STEP, DEFAULT_STEP);
}

static int do_client(cmd_t cmd, int arg, int have_arg, const char *verb)
{
    int pct = send_to_daemon(verb, arg, have_arg);
    if (pct >= 0) {
        printf("%d\n", pct);
        return 0;
    }

    /* Daemon not running - fall back to direct hidraw. */
    int hid_fd = open_display();
    if (hid_fd < 0) {
        fprintf(stderr, "asdbctl: Apple Studio Display not found\n");
        return 1;
    }
    int cached = -1;
    pct = run_command(hid_fd, &cached, cmd, arg, have_arg);
    close(hid_fd);
    if (pct < 0) {
        fprintf(stderr, "asdbctl: command failed\n");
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
        printf("%s\n", ASDBCTL_VERSION);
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
            fprintf(stderr, "asdbctl: invalid number: %s\n", argv[2]);
            return 1;
        }
        have_arg = 1;
    }

    if (cmd == CMD_SET && !have_arg) {
        fprintf(stderr, "asdbctl: 'set' requires a percentage\n");
        return 1;
    }

    return do_client(cmd, arg, have_arg, argv[1]);
}
