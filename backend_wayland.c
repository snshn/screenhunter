/* See LICENSE for license details. */
#include "screenhunter.h"

#ifdef SH_BACKEND_WAYLAND

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <linux/uinput.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

typedef enum {
    WL_CAP_NONE = 0,
    WL_CAP_GRIM,
    WL_CAP_WAYSHOT,
    WL_CAP_SPECTACLE,
    WL_CAP_GNOME_SCREENSHOT
} WaylandCaptureTool;

typedef struct {
    const char *progname;
    int verbose;
    int just_scan;
    WaylandCaptureTool cap_tool;
    int use_ydotool;
    int uinput_fd;
    unsigned int uinput_w;
    unsigned int uinput_h;
    unsigned int last_w;
    unsigned int last_h;
} WaylandContext;

static int find_in_path(const char *cmd)
{
    const char *path_env = getenv("PATH");
    const char *p;
    size_t cmd_len;

    if (!cmd || !path_env) {
        return 0;
    }
    cmd_len = strlen(cmd);

    p = path_env;
    while (*p) {
        const char *colon = strchr(p, ':');
        size_t dir_len = colon ? (size_t)(colon - p) : strlen(p);
        char *buf = malloc(dir_len + 1U + cmd_len + 1U);
        if (!buf) {
            return 0;
        }
        if (dir_len == 0) {
            memcpy(buf, ".", 1);
            dir_len = 1;
        } else {
            memcpy(buf, p, dir_len);
        }
        buf[dir_len] = '/';
        memcpy(buf + dir_len + 1U, cmd, cmd_len + 1U);
        if (access(buf, X_OK) == 0) {
            free(buf);
            return 1;
        }
        free(buf);
        if (!colon) {
            break;
        }
        p = colon + 1;
    }
    return 0;
}

static int run_argv(char *const argv[])
{
    pid_t pid = fork();
    int status = 0;

    if (pid < 0) {
        return -1;
    }
    if (pid == 0) {
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            close(devnull);
        }
        execvp(argv[0], argv);
        _exit(127);
    }

    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            return -1;
        }
    }
    return (WIFEXITED(status) && WEXITSTATUS(status) == 0) ? 0 : -1;
}

static int ppm_read_token(FILE *fp, char *buf, size_t buf_size)
{
    int c;
    size_t n = 0;

    for (;;) {
        c = fgetc(fp);
        if (c == EOF) {
            return -1;
        }
        if (c == '#') {
            while ((c = fgetc(fp)) != EOF && c != '\n') {
                /* skip comment */
            }
            continue;
        }
        if (!isspace(c)) {
            break;
        }
    }

    while (c != EOF && !isspace(c)) {
        if (n + 1U < buf_size) {
            buf[n++] = (char)c;
        }
        c = fgetc(fp);
    }
    buf[n] = '\0';
    return (n > 0) ? 0 : -1;
}

static int read_ppm_stream(FILE *fp, SHImage *out)
{
    char tok[64];
    unsigned long w, h, maxval;
    size_t count;
    uint8_t *rgb = NULL;
    uint8_t *rgba = NULL;

    if (ppm_read_token(fp, tok, sizeof(tok)) != 0 || strcmp(tok, "P6") != 0) {
        return -1;
    }
    if (ppm_read_token(fp, tok, sizeof(tok)) != 0) {
        return -1;
    }
    w = strtoul(tok, NULL, 10);
    if (ppm_read_token(fp, tok, sizeof(tok)) != 0) {
        return -1;
    }
    h = strtoul(tok, NULL, 10);
    if (ppm_read_token(fp, tok, sizeof(tok)) != 0) {
        return -1;
    }
    maxval = strtoul(tok, NULL, 10);

    if (w == 0 || h == 0 || maxval == 0 || maxval > 255UL ||
        w > SIZE_MAX / h || (size_t)(w * h) > SIZE_MAX / 4U) {
        return -1;
    }

    count = (size_t)w * (size_t)h;
    rgb = malloc(count * 3U);
    rgba = malloc(count * 4U);
    if (!rgb || !rgba) {
        free(rgb);
        free(rgba);
        return -1;
    }

    if (fread(rgb, 1, count * 3U, fp) != count * 3U) {
        free(rgb);
        free(rgba);
        return -1;
    }

    for (size_t i = 0; i < count; i++) {
        uint8_t r = rgb[i * 3U + 0];
        uint8_t g = rgb[i * 3U + 1];
        uint8_t b = rgb[i * 3U + 2];
        if (maxval != 255UL) {
            r = (uint8_t)((r * 255UL) / maxval);
            g = (uint8_t)((g * 255UL) / maxval);
            b = (uint8_t)((b * 255UL) / maxval);
        }
        rgba[i * 4U + 0] = r;
        rgba[i * 4U + 1] = g;
        rgba[i * 4U + 2] = b;
        rgba[i * 4U + 3] = 255;
    }

    free(rgb);
    out->width = (unsigned int)w;
    out->height = (unsigned int)h;
    out->has_alpha = 0;
    out->pixels = rgba;
    return 0;
}

static int capture_via_grim(SHImage *out)
{
    int pipefd[2];
    pid_t pid;
    FILE *fp;
    int rc;
    int status = 0;

    if (pipe(pipefd) != 0) {
        return -1;
    }

    pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return -1;
    }
    if (pid == 0) {
        char *argv[] = { "grim", "-t", "ppm", "-", NULL };
        int devnull = open("/dev/null", O_WRONLY);
        close(pipefd[0]);
        dup2(pipefd[1], STDOUT_FILENO);
        close(pipefd[1]);
        if (devnull >= 0) {
            dup2(devnull, STDERR_FILENO);
            close(devnull);
        }
        execvp(argv[0], argv);
        _exit(127);
    }

    close(pipefd[1]);
    fp = fdopen(pipefd[0], "rb");
    if (!fp) {
        close(pipefd[0]);
        waitpid(pid, &status, 0);
        return -1;
    }

    rc = read_ppm_stream(fp, out);
    fclose(fp);

    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            sh_image_free(out);
            return -1;
        }
    }
    if (rc != 0 || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        sh_image_free(out);
        return -1;
    }
    return 0;
}

static int capture_via_temp_png(WaylandContext *ctx, SHImage *out)
{
    char dir_path[96];
    char img_path[128];
    unsigned long pid = (unsigned long)getpid();
    int created = 0;
    int rc = -1;

    for (unsigned int attempt = 0; attempt < 64U; attempt++) {
        snprintf(dir_path, sizeof(dir_path),
                 "/tmp/screenhunter-wl-%lu-%u", pid, attempt);
        if (mkdir(dir_path, 0700) == 0) {
            created = 1;
            break;
        }
        if (errno != EEXIST) {
            return -1;
        }
    }
    if (!created) {
        return -1;
    }

    snprintf(img_path, sizeof(img_path), "%s/capture.png", dir_path);

    if (ctx->cap_tool == WL_CAP_WAYSHOT) {
        char *argv[] = { "wayshot", "-f", img_path, NULL };
        rc = run_argv(argv);
    } else if (ctx->cap_tool == WL_CAP_SPECTACLE) {
        char *argv[] = { "spectacle", "-b", "-n", "-f", "-o", img_path, NULL };
        rc = run_argv(argv);
    } else if (ctx->cap_tool == WL_CAP_GNOME_SCREENSHOT) {
        char *argv[] = { "gnome-screenshot", "-f", img_path, NULL };
        rc = run_argv(argv);
    }

    if (rc == 0) {
        rc = sh_load_png(img_path, 0, ctx->progname, out);
    }
    unlink(img_path);
    rmdir(dir_path);
    return rc;
}

static int emit_uinput_event(int fd, uint16_t type, uint16_t code, int32_t value)
{
    struct input_event ev;

    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.code = code;
    ev.value = value;
    return (write(fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) ? 0 : -1;
}

static void uinput_destroy(WaylandContext *ctx)
{
    if (ctx->uinput_fd >= 0) {
        ioctl(ctx->uinput_fd, UI_DEV_DESTROY);
        close(ctx->uinput_fd);
        ctx->uinput_fd = -1;
        ctx->uinput_w = 0;
        ctx->uinput_h = 0;
    }
}

static int uinput_ensure(WaylandContext *ctx, unsigned int w, unsigned int h)
{
    struct uinput_setup usetup;
    struct uinput_abs_setup abs_x, abs_y;
    int fd;

    if (ctx->uinput_fd >= 0 && ctx->uinput_w == w && ctx->uinput_h == h) {
        return 0;
    }

    uinput_destroy(ctx);
    if (w == 0 || h == 0) {
        return -1;
    }

    fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK);
    if (fd < 0) {
        return -1;
    }

    if (ioctl(fd, UI_SET_EVBIT, EV_KEY) < 0 ||
        ioctl(fd, UI_SET_KEYBIT, BTN_LEFT) < 0 ||
        ioctl(fd, UI_SET_KEYBIT, BTN_RIGHT) < 0 ||
        ioctl(fd, UI_SET_KEYBIT, BTN_MIDDLE) < 0 ||
        ioctl(fd, UI_SET_EVBIT, EV_ABS) < 0 ||
        ioctl(fd, UI_SET_ABSBIT, ABS_X) < 0 ||
        ioctl(fd, UI_SET_ABSBIT, ABS_Y) < 0 ||
        ioctl(fd, UI_SET_PROPBIT, INPUT_PROP_DIRECT) < 0) {
        close(fd);
        return -1;
    }

    memset(&abs_x, 0, sizeof(abs_x));
    abs_x.code = ABS_X;
    abs_x.absinfo.minimum = 0;
    abs_x.absinfo.maximum = (int32_t)(w - 1U);

    memset(&abs_y, 0, sizeof(abs_y));
    abs_y.code = ABS_Y;
    abs_y.absinfo.minimum = 0;
    abs_y.absinfo.maximum = (int32_t)(h - 1U);

    memset(&usetup, 0, sizeof(usetup));
    usetup.id.bustype = BUS_VIRTUAL;
    usetup.id.vendor = 0x1234;
    usetup.id.product = 0x5678;
    snprintf(usetup.name, sizeof(usetup.name), "screenhunter-virtual-pointer");

    if (ioctl(fd, UI_ABS_SETUP, &abs_x) < 0 ||
        ioctl(fd, UI_ABS_SETUP, &abs_y) < 0 ||
        ioctl(fd, UI_DEV_SETUP, &usetup) < 0 ||
        ioctl(fd, UI_DEV_CREATE) < 0) {
        close(fd);
        return -1;
    }

    /* Give udev/libinput a brief moment to attach the new virtual pointer */
    sh_msleep(80U);

    ctx->uinput_fd = fd;
    ctx->uinput_w = w;
    ctx->uinput_h = h;
    return 0;
}

static int wayland_available(void)
{
    const char *wl = getenv("WAYLAND_DISPLAY");
    return (wl && wl[0] != '\0') ? 1 : 0;
}

static int wayland_init(SHBackend *self, const SHOptions *opts, const char *progname)
{
    WaylandContext *ctx;

    if (opts->window_id != 0) {
        fprintf(stderr, "%s: Wayland does not support targeting windows by ID (-w)\n",
                progname);
        return -1;
    }

    ctx = calloc(1, sizeof(*ctx));
    if (!ctx) {
        return -1;
    }
    ctx->progname = progname ? progname : "screenhunter";
    ctx->verbose = opts->verbose;
    ctx->just_scan = opts->just_scan;
    ctx->uinput_fd = -1;

    if (find_in_path("grim")) {
        ctx->cap_tool = WL_CAP_GRIM;
    } else if (find_in_path("wayshot")) {
        ctx->cap_tool = WL_CAP_WAYSHOT;
    } else if (find_in_path("spectacle")) {
        ctx->cap_tool = WL_CAP_SPECTACLE;
    } else if (find_in_path("gnome-screenshot")) {
        ctx->cap_tool = WL_CAP_GNOME_SCREENSHOT;
    } else {
        fprintf(stderr,
                "%s: no Wayland screenshot tool found in PATH "
                "(install grim, wayshot, spectacle, or gnome-screenshot)\n",
                ctx->progname);
        free(ctx);
        return -1;
    }

    if (!opts->just_scan) {
        int probe_fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK);
        if (probe_fd >= 0) {
            close(probe_fd);
            ctx->use_ydotool = 0;
        } else if (find_in_path("ydotool")) {
            ctx->use_ydotool = 1;
            if (opts->verbose) {
                fprintf(stderr,
                        "%s: /dev/uinput unavailable (%s); falling back to ydotool\n",
                        ctx->progname, strerror(errno));
            }
        } else {
            fprintf(stderr,
                    "%s: cannot open /dev/uinput (%s) and 'ydotool' was not found; "
                    "grant /dev/uinput access or install ydotool\n",
                    ctx->progname, strerror(errno));
            free(ctx);
            return -1;
        }
    }

    self->ctx = ctx;
    return 0;
}

static int wayland_capture(SHBackend *self, SHImage *out)
{
    WaylandContext *ctx = (WaylandContext *)self->ctx;
    int rc;

    sh_image_free(out);
    if (ctx->cap_tool == WL_CAP_GRIM) {
        rc = capture_via_grim(out);
    } else {
        rc = capture_via_temp_png(ctx, out);
    }

    if (rc != 0) {
        fprintf(stderr, "%s: Wayland screen capture failed\n", ctx->progname);
        return -1;
    }

    ctx->last_w = out->width;
    ctx->last_h = out->height;
    return 0;
}

static int wayland_move(SHBackend *self, int x, int y)
{
    WaylandContext *ctx = (WaylandContext *)self->ctx;

    if (ctx->use_ydotool) {
        char xbuf[32], ybuf[32];
        char *argv[] = { "ydotool", "mousemove", "--absolute",
                         "-x", xbuf, "-y", ybuf, NULL };
        snprintf(xbuf, sizeof(xbuf), "%d", x);
        snprintf(ybuf, sizeof(ybuf), "%d", y);
        return run_argv(argv);
    }

    if (uinput_ensure(ctx, ctx->last_w, ctx->last_h) != 0) {
        fprintf(stderr, "%s: failed to initialize /dev/uinput virtual pointer\n",
                ctx->progname);
        return -1;
    }

    if (emit_uinput_event(ctx->uinput_fd, EV_ABS, ABS_X, (int32_t)x) != 0 ||
        emit_uinput_event(ctx->uinput_fd, EV_ABS, ABS_Y, (int32_t)y) != 0 ||
        emit_uinput_event(ctx->uinput_fd, EV_SYN, SYN_REPORT, 0) != 0) {
        return -1;
    }
    return 0;
}

static int wayland_click(SHBackend *self, SHButton button, unsigned int hold_ms)
{
    WaylandContext *ctx = (WaylandContext *)self->ctx;
    uint16_t code = (button == SH_BUTTON_MIDDLE) ? BTN_MIDDLE :
                    (button == SH_BUTTON_RIGHT)  ? BTN_RIGHT  : BTN_LEFT;

    if (ctx->use_ydotool) {
        /* ydotool click codes: 0x40=down, 0x80=up; 0x00=left, 0x01=right, 0x02=middle */
        const char *down = (button == SH_BUTTON_MIDDLE) ? "0x42" :
                           (button == SH_BUTTON_RIGHT)  ? "0x41" : "0x40";
        const char *up   = (button == SH_BUTTON_MIDDLE) ? "0x82" :
                           (button == SH_BUTTON_RIGHT)  ? "0x81" : "0x80";
        char *argv_down[] = { "ydotool", "click", (char *)down, NULL };
        char *argv_up[]   = { "ydotool", "click", (char *)up, NULL };
        if (run_argv(argv_down) != 0) {
            return -1;
        }
        sh_msleep(hold_ms);
        return run_argv(argv_up);
    }

    if (uinput_ensure(ctx, ctx->last_w, ctx->last_h) != 0) {
        return -1;
    }
    if (emit_uinput_event(ctx->uinput_fd, EV_KEY, code, 1) != 0 ||
        emit_uinput_event(ctx->uinput_fd, EV_SYN, SYN_REPORT, 0) != 0) {
        return -1;
    }
    sh_msleep(hold_ms);
    if (emit_uinput_event(ctx->uinput_fd, EV_KEY, code, 0) != 0 ||
        emit_uinput_event(ctx->uinput_fd, EV_SYN, SYN_REPORT, 0) != 0) {
        return -1;
    }
    return 0;
}

static int wayland_restore_cursor(SHBackend *self)
{
    WaylandContext *ctx = (WaylandContext *)self->ctx;
    if (ctx && ctx->verbose) {
        fprintf(stderr, "%s: Wayland does not allow querying initial cursor position; "
                        "skipping cursor restore\n",
                ctx->progname);
    }
    return 0;
}

static void wayland_shutdown(SHBackend *self)
{
    WaylandContext *ctx = (WaylandContext *)self->ctx;

    if (!ctx) {
        return;
    }
    uinput_destroy(ctx);
    free(ctx);
    self->ctx = NULL;
}

static SHBackend g_wayland_backend = {
    "wayland",
    wayland_available,
    wayland_init,
    wayland_capture,
    wayland_move,
    wayland_click,
    wayland_restore_cursor,
    wayland_shutdown,
    NULL
};

SHBackend *sh_backend_wayland(void)
{
    return &g_wayland_backend;
}

#endif /* SH_BACKEND_WAYLAND */
