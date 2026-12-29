/* See LICENSE for license details. */
#include "screenhunter.h"

#ifdef SH_BACKEND_X11

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/XTest.h>

typedef struct {
    Display *display;
    Window window;
    Window restore_root;
    int saved_root_x;
    int saved_root_y;
    int has_saved_cursor;
    const char *progname;
} X11Context;

static int x11_error_occurred = 0;
static int x11_error_code = 0;

static int x11_error_handler(Display *display, XErrorEvent *event)
{
    (void)display;
    x11_error_occurred = 1;
    x11_error_code = event ? event->error_code : 0;
    return 0;
}

static void mask_info(unsigned long mask, unsigned int *shift, unsigned long *max_val)
{
    unsigned int s = 0;

    if (mask == 0) {
        *shift = 0;
        *max_val = 0;
        return;
    }
    while ((mask & 1UL) == 0) {
        mask >>= 1;
        s++;
    }
    *shift = s;
    *max_val = mask;
}

static uint8_t scale_channel(unsigned long value, unsigned long max_val)
{
    if (max_val == 0) {
        return 0;
    }
    if (max_val == 255UL) {
        return (uint8_t)value;
    }
    return (uint8_t)((value * 255UL + max_val / 2UL) / max_val);
}

static int ximage_to_rgba(XImage *ximg, SHImage *out)
{
    size_t pixel_count;
    uint8_t *dst;
    unsigned int r_shift, g_shift, b_shift;
    unsigned long r_max, g_max, b_max;

    memset(out, 0, sizeof(*out));
    if (!ximg || ximg->width <= 0 || ximg->height <= 0) {
        return -1;
    }

    pixel_count = (size_t)ximg->width * (size_t)ximg->height;
    if (pixel_count > SIZE_MAX / 4U) {
        return -1;
    }

    out->pixels = malloc(pixel_count * 4U);
    if (!out->pixels) {
        return -1;
    }
    out->width = (unsigned int)ximg->width;
    out->height = (unsigned int)ximg->height;
    out->has_alpha = 0;

    mask_info(ximg->red_mask, &r_shift, &r_max);
    mask_info(ximg->green_mask, &g_shift, &g_max);
    mask_info(ximg->blue_mask, &b_shift, &b_max);

    /* Fast path: common 24/32-bit little-endian BGRX / BGR */
    if (ximg->byte_order == LSBFirst &&
        (ximg->bits_per_pixel == 32 || ximg->bits_per_pixel == 24) &&
        ximg->red_mask == 0x00FF0000UL &&
        ximg->green_mask == 0x0000FF00UL &&
        ximg->blue_mask == 0x000000FFUL) {
        size_t bpp = (size_t)ximg->bits_per_pixel / 8U;
        dst = out->pixels;
        for (int y = 0; y < ximg->height; y++) {
            const uint8_t *src = (const uint8_t *)ximg->data +
                                 (size_t)y * (size_t)ximg->bytes_per_line;
            for (int x = 0; x < ximg->width; x++) {
                dst[0] = src[2];
                dst[1] = src[1];
                dst[2] = src[0];
                dst[3] = 255;
                src += bpp;
                dst += 4;
            }
        }
        return 0;
    }

    /* General path: handles 16-bit, 30-bit (10bpc), RGB order, big-endian, etc. */
    dst = out->pixels;
    for (int y = 0; y < ximg->height; y++) {
        for (int x = 0; x < ximg->width; x++) {
            unsigned long px = XGetPixel(ximg, x, y);
            dst[0] = scale_channel((px & ximg->red_mask) >> r_shift, r_max);
            dst[1] = scale_channel((px & ximg->green_mask) >> g_shift, g_max);
            dst[2] = scale_channel((px & ximg->blue_mask) >> b_shift, b_max);
            dst[3] = 255;
            dst += 4;
        }
    }
    return 0;
}

static int x11_available(void)
{
    const char *disp = getenv("DISPLAY");
    return (disp && disp[0] != '\0') ? 1 : 0;
}

static int x11_init(SHBackend *self, const SHOptions *opts, const char *progname)
{
    X11Context *ctx;
    Window root = None, child = None;
    int win_x = 0, win_y = 0;
    unsigned int mask = 0;
    int ev_base, err_base, major, minor;

    ctx = calloc(1, sizeof(*ctx));
    if (!ctx) {
        return -1;
    }
    ctx->progname = progname ? progname : "screenhunter";

    ctx->display = XOpenDisplay(NULL);
    if (!ctx->display) {
        fprintf(stderr, "%s: unable to open X11 display '%s'\n",
                ctx->progname, XDisplayName(NULL));
        free(ctx);
        return -1;
    }

    if (!opts->just_scan &&
        !XTestQueryExtension(ctx->display, &ev_base, &err_base, &major, &minor)) {
        fprintf(stderr, "%s: XTest extension is not available on this display\n",
                ctx->progname);
        XCloseDisplay(ctx->display);
        free(ctx);
        return -1;
    }

    XSetErrorHandler(x11_error_handler);
    ctx->window = opts->window_id ? (Window)opts->window_id
                                  : DefaultRootWindow(ctx->display);

    if (XQueryPointer(ctx->display, ctx->window, &root, &child,
                      &ctx->saved_root_x, &ctx->saved_root_y,
                      &win_x, &win_y, &mask)) {
        ctx->restore_root = (root != None) ? root : DefaultRootWindow(ctx->display);
        ctx->has_saved_cursor = 1;
    }

    self->ctx = ctx;
    return 0;
}

static int x11_capture(SHBackend *self, SHImage *out)
{
    X11Context *ctx = (X11Context *)self->ctx;
    XWindowAttributes attrs;
    XImage *ximg = NULL;
    int rc;

    sh_image_free(out);

    x11_error_occurred = 0;
    if (!XGetWindowAttributes(ctx->display, ctx->window, &attrs) || x11_error_occurred) {
        fprintf(stderr, "%s: unable to inspect window 0x%lx (X11 error %d)\n",
                ctx->progname, (unsigned long)ctx->window, x11_error_code);
        return -1;
    }

    x11_error_occurred = 0;
    ximg = XGetImage(ctx->display, ctx->window, 0, 0,
                     (unsigned int)attrs.width, (unsigned int)attrs.height,
                     AllPlanes, ZPixmap);
    if (!ximg || x11_error_occurred) {
        fprintf(stderr, "%s: unable to capture image for window 0x%lx "
                        "(window may be unmapped or partially off-screen, X11 error %d)\n",
                ctx->progname, (unsigned long)ctx->window, x11_error_code);
        if (ximg) {
            XDestroyImage(ximg);
        }
        return -1;
    }

    rc = ximage_to_rgba(ximg, out);
    XDestroyImage(ximg);
    if (rc != 0) {
        fprintf(stderr, "%s: failed to decode captured X11 image\n", ctx->progname);
        return -1;
    }
    return 0;
}

static int x11_move(SHBackend *self, int x, int y)
{
    X11Context *ctx = (X11Context *)self->ctx;

    XWarpPointer(ctx->display, None, ctx->window, 0, 0, 0, 0, x, y);
    XFlush(ctx->display);
    return 0;
}

static int x11_click(SHBackend *self, SHButton button, unsigned int hold_ms)
{
    X11Context *ctx = (X11Context *)self->ctx;
    unsigned int xbtn = (button == SH_BUTTON_MIDDLE) ? Button2 :
                        (button == SH_BUTTON_RIGHT)  ? Button3 : Button1;

    XTestFakeButtonEvent(ctx->display, xbtn, True, CurrentTime);
    XFlush(ctx->display);
    sh_msleep(hold_ms);
    XTestFakeButtonEvent(ctx->display, xbtn, False, CurrentTime);
    XFlush(ctx->display);
    return 0;
}

static int x11_restore_cursor(SHBackend *self)
{
    X11Context *ctx = (X11Context *)self->ctx;

    if (!ctx->has_saved_cursor) {
        return 0;
    }
    XWarpPointer(ctx->display, None, ctx->restore_root, 0, 0, 0, 0,
                 ctx->saved_root_x, ctx->saved_root_y);
    XFlush(ctx->display);
    return 0;
}

static void x11_shutdown(SHBackend *self)
{
    X11Context *ctx = (X11Context *)self->ctx;

    if (!ctx) {
        return;
    }
    if (ctx->display) {
        XFlush(ctx->display);
        XCloseDisplay(ctx->display);
    }
    free(ctx);
    self->ctx = NULL;
}

static SHBackend g_x11_backend = {
    "x11",
    x11_available,
    x11_init,
    x11_capture,
    x11_move,
    x11_click,
    x11_restore_cursor,
    x11_shutdown,
    NULL
};

SHBackend *sh_backend_x11(void)
{
    return &g_x11_backend;
}

#endif /* SH_BACKEND_X11 */
