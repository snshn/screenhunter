/* See LICENSE for license details. */
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/XTest.h>
#include <png.h>

#define SCREENHUNTER_VERSION "0.9.0"
#define SCREENHUNTER_VERBOSE 0

#define SH_EXIT_MATCH    0
#define SH_EXIT_NO_MATCH 1
#define SH_EXIT_ERROR    2

typedef unsigned char uchar;
typedef unsigned int uint;
typedef unsigned long ulong;
typedef unsigned short ushort;

typedef struct {
    uint width;
    uint height;
    int has_alpha;
    uint8_t *pixels; /* contiguous RGBA8, 4 bytes per pixel */
} Image;

/* Executable name */
char *progname;

/* Default option values */
uchar optJustScan = 0;
uchar optOneMatch = 0;
uchar optKeepPosition = 0;
uchar optRandom = 0;
uchar optClicksPerMatch = 1;

static int x11_error_occurred = 0;
static int x11_error_code = 0;

static int x11_error_handler(Display *display, XErrorEvent *event)
{
    (void)display;
    x11_error_occurred = 1;
    x11_error_code = event ? event->error_code : 0;
    return 0;
}

static const char *path_basename(const char *path)
{
    const char *slash;

    if (!path) {
        return "";
    }
    slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

static void image_free(Image *img)
{
    if (!img) {
        return;
    }
    free(img->pixels);
    img->pixels = NULL;
    img->width = 0;
    img->height = 0;
    img->has_alpha = 0;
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

static int ximage_to_rgba(XImage *ximg, Image *out)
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
    out->width = (uint)ximg->width;
    out->height = (uint)ximg->height;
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

static int load_png_rgba(const char *filename, Image *out)
{
    FILE *file_ptr = NULL;
    png_structp png_ptr = NULL;
    png_infop info_ptr = NULL;
    png_bytep *rows = NULL;
    uint8_t *pixels = NULL;
    uchar header[8];
    const char *base = path_basename(filename);
    png_byte color_type;
    int bit_depth;
    uint width, height;
    size_t rowbytes;
    int had_alpha = 0;

    memset(out, 0, sizeof(*out));

    file_ptr = fopen(filename, "rb");
    if (!file_ptr) {
        fprintf(stderr, "%s: file '%s' could not be opened for reading: %s\n",
                progname, filename, strerror(errno));
        return -1;
    }

    if (fread(header, 1, sizeof(header), file_ptr) != sizeof(header) ||
        png_sig_cmp(header, 0, sizeof(header))) {
        fprintf(stderr, "%s: '%s' is not a valid PNG file\n", progname, base);
        goto fail;
    }

    png_ptr = png_create_read_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    if (!png_ptr) {
        fprintf(stderr, "%s: unable to process file '%s' "
                        "(png_create_read_struct failed)\n",
                progname, base);
        goto fail;
    }

    info_ptr = png_create_info_struct(png_ptr);
    if (!info_ptr) {
        fprintf(stderr, "%s: unable to process file '%s' "
                        "(png_create_info_struct failed)\n",
                progname, base);
        goto fail;
    }

    if (setjmp(png_jmpbuf(png_ptr))) {
        fprintf(stderr, "%s: unable to process file '%s' (libpng read failed)\n",
                progname, base);
        goto fail;
    }

    png_init_io(png_ptr, file_ptr);
    png_set_sig_bytes(png_ptr, (int)sizeof(header));
    png_read_info(png_ptr, info_ptr);

    color_type = png_get_color_type(png_ptr, info_ptr);
    bit_depth = png_get_bit_depth(png_ptr, info_ptr);

    /* Normalize any valid PNG into 8-bit RGBA */
    if (bit_depth == 16) {
        png_set_strip_16(png_ptr);
    }
    if (color_type == PNG_COLOR_TYPE_PALETTE) {
        png_set_palette_to_rgb(png_ptr);
    }
    if (color_type == PNG_COLOR_TYPE_GRAY && bit_depth < 8) {
        png_set_expand_gray_1_2_4_to_8(png_ptr);
    }
    if (png_get_valid(png_ptr, info_ptr, PNG_INFO_tRNS)) {
        png_set_tRNS_to_alpha(png_ptr);
        had_alpha = 1;
    }
    if (color_type == PNG_COLOR_TYPE_GRAY ||
        color_type == PNG_COLOR_TYPE_GRAY_ALPHA) {
        png_set_gray_to_rgb(png_ptr);
    }
    if (color_type == PNG_COLOR_TYPE_RGBA ||
        color_type == PNG_COLOR_TYPE_GRAY_ALPHA) {
        had_alpha = 1;
    }
    if (!had_alpha) {
        png_set_filler(png_ptr, 0xFF, PNG_FILLER_AFTER);
    }

    png_read_update_info(png_ptr, info_ptr);

    width = png_get_image_width(png_ptr, info_ptr);
    height = png_get_image_height(png_ptr, info_ptr);
    rowbytes = png_get_rowbytes(png_ptr, info_ptr);

    if (width == 0 || height == 0 || rowbytes != (size_t)width * 4U ||
        (size_t)height > SIZE_MAX / rowbytes) {
        fprintf(stderr, "%s: file '%s' has invalid dimensions\n", progname, base);
        goto fail;
    }

    if (had_alpha && SCREENHUNTER_VERBOSE) {
        fprintf(stderr, "%s: file '%s' has an alpha channel, "
                        "all non-opaque pixels will be treated as positive matches\n",
                progname, base);
    }

    pixels = malloc((size_t)height * rowbytes);
    rows = malloc(sizeof(png_bytep) * (size_t)height);
    if (!pixels || !rows) {
        fprintf(stderr, "%s: out of memory reading '%s'\n", progname, base);
        goto fail;
    }

    for (uint y = 0; y < height; y++) {
        rows[y] = pixels + (size_t)y * rowbytes;
    }

    png_read_image(png_ptr, rows);
    png_read_end(png_ptr, NULL);

    free(rows);
    png_destroy_read_struct(&png_ptr, &info_ptr, NULL);
    fclose(file_ptr);

    out->width = width;
    out->height = height;
    out->has_alpha = had_alpha;
    out->pixels = pixels;
    return 0;

fail:
    free(rows);
    free(pixels);
    if (png_ptr) {
        png_destroy_read_struct(&png_ptr, info_ptr ? &info_ptr : NULL, NULL);
    }
    if (file_ptr) {
        fclose(file_ptr);
    }
    return -1;
}

void msleep(const uint milliseconds)
{
    struct timespec ts;

    ts.tv_sec = (time_t)(milliseconds / 1000);
    ts.tv_nsec = (long)(milliseconds % 1000) * 1000000L;

    while (nanosleep(&ts, &ts) == -1 && errno == EINTR) {
        /* retry remaining sleep duration */
    }
}

int randr(const int min, const int max)
{
    unsigned long span;

    if (max <= min) {
        return min;
    }
    span = (unsigned long)((long)max - (long)min) + 1UL;
    return min + (int)((unsigned long)rand() % span);
}

static void seed_rng(void)
{
    struct timespec ts;
    unsigned int seed = (unsigned int)time(NULL) ^ (unsigned int)getpid();

    if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0) {
        seed ^= (unsigned int)ts.tv_nsec ^ ((unsigned int)ts.tv_sec << 16);
    }
    srand(seed);
}

void aim(Display *display, Window window, int x1, int y1, int x2, int y2)
{
    int dest_x, dest_y;

    if (optRandom) { /* random point within the matching zone */
        dest_x = randr(x1, x2);
        dest_y = randr(y1, y2);
    } else { /* center */
        dest_x = x1 + (x2 - x1) / 2;
        dest_y = y1 + (y2 - y1) / 2;
    }

    XWarpPointer(display, None, window, 0, 0, 0, 0, dest_x, dest_y);
    XFlush(display);
}

void click(Display *display, const ushort button)
{
    XTestFakeButtonEvent(display, button, True, CurrentTime);
    XFlush(display);
    msleep((optRandom) ? (uint)randr(221, 299) : 230U);
    XTestFakeButtonEvent(display, button, False, CurrentTime);
    XFlush(display);
}

int seek_and_click(const char *filename, Display *display,
                   Window window, const Image *snapshot)
{
    Image target;
    int res = 0;

    if (load_png_rgba(filename, &target) != 0) {
        return -1;
    }

    if (target.width > snapshot->width || target.height > snapshot->height) {
        image_free(&target);
        return 0;
    }

    {
        uint max_y = snapshot->height - target.height;
        uint max_x = snapshot->width - target.width;
        size_t snap_stride = (size_t)snapshot->width * 4U;
        size_t tgt_stride = (size_t)target.width * 4U;
        ulong matches = 0;

        for (uint y = 0; y <= max_y; y++) {
            for (uint x = 0; x <= max_x; x++) {
                int matched = 1;

                for (uint ty = 0; ty < target.height && matched; ty++) {
                    const uint8_t *trow = target.pixels + (size_t)ty * tgt_stride;
                    const uint8_t *srow = snapshot->pixels +
                                          (size_t)(y + ty) * snap_stride +
                                          (size_t)x * 4U;

                    for (uint tx = 0; tx < target.width; tx++) {
                        const uint8_t *tp = trow + (size_t)tx * 4U;
                        const uint8_t *sp = srow + (size_t)tx * 4U;

                        if (target.has_alpha && tp[3] < 255) {
                            continue;
                        }
                        if (sp[0] != tp[0] || sp[1] != tp[1] || sp[2] != tp[2]) {
                            matched = 0;
                            break;
                        }
                    }
                }

                if (matched) {
                    matches++;

                    if (!optJustScan) {
                        aim(display, window,
                            (int)x, (int)y,
                            (int)(x + target.width - 1),
                            (int)(y + target.height - 1));

                        /* small delay before the click */
                        msleep((optRandom) ? (uint)randr(99, 399) : 30U);

                        /* simulate a left mouse button click */
                        for (uchar c = optClicksPerMatch; c; c--) {
                            click(display, Button1);
                            if (c > 1) {
                                msleep((optRandom) ? (uint)randr(40, 110) : 50U);
                            }
                        }

                        /* small delay after the click */
                        msleep((optRandom) ? (uint)randr(99, 399) : 30U);
                    }

                    if (optOneMatch) {
                        goto done_scanning;
                    }
                }
            }
        }

done_scanning:
        if (matches) {
            res = (matches > (ulong)INT_MAX) ? INT_MAX : (int)matches;
        }
    }

    image_free(&target);
    return res;
}

static void print_usage(FILE *stream)
{
    fprintf(stream,
"Usage: %s [options] path/to/target1.png [path/to/target2.png [...]]\n"
"\n"
"  -s          scan only, do not perform any clicks\n"
"  -k          do not return the cursor to its original position\n"
"  -r          randomize delays and coordinates\n"
"  -o          exit after the first match\n"
"  -c <count>  set the amount of clicks done per matching area (1-255)\n"
"  -w <ID>     target a specific X11 window by its ID\n"
"  -v          output version information and exit\n"
"  -h          display this help message and exit\n"
"\n"
"Exit status:\n"
"  0  one or more matches found\n"
"  1  no matches found\n"
"  2  an error occurred\n\n",
            progname);
}

static int parse_ulong_arg(const char *arg, unsigned long *out)
{
    char *endptr = NULL;
    unsigned long val;

    if (!arg || *arg == '\0' || *arg == '-') {
        return -1;
    }
    errno = 0;
    val = strtoul(arg, &endptr, 0);
    if (errno != 0 || endptr == arg || *endptr != '\0') {
        return -1;
    }
    *out = val;
    return 0;
}

int main(int argc, char **argv)
{
    int opt, ret, res = SH_EXIT_NO_MATCH;
    ulong win_id = 0;
    int root_x = 0, root_y = 0, win_x = 0, win_y = 0;
    uint mask = 0;
    char cursorMoved = 0;
    Bool have_initial_pointer = False;
    Display *display = NULL;
    XImage *xsnapshot = NULL;
    Image snapshot;
    Window window, root = None, child = None;
    XWindowAttributes windowAttrs;
    int xtest_event_base, xtest_error_base, xtest_major, xtest_minor;

    memset(&snapshot, 0, sizeof(snapshot));
    progname = argv[0];

    if (argc < 2) {
        fprintf(stderr, "%s: missing file operand\n", progname);
        fprintf(stderr, "Try '%s -h' for more information.\n", progname);
        res = SH_EXIT_ERROR;
        goto exit;
    }

    while ((opt = getopt(argc, argv, "sokrw:c:vh")) != -1) {
        switch (opt) {
            case 's': optJustScan = 1; break;
            case 'o': optOneMatch = 1; break;
            case 'k': optKeepPosition = 1; break;
            case 'r': optRandom = 1; break;

            case 'w': {
                unsigned long parsed = 0;
                if (parse_ulong_arg(optarg, &parsed) != 0 || parsed == 0) {
                    fprintf(stderr, "%s: invalid window ID '%s'\n",
                            progname, optarg);
                    res = SH_EXIT_ERROR;
                    goto exit;
                }
                win_id = parsed;
                break;
            }
            case 'c': {
                unsigned long parsed = 0;
                if (parse_ulong_arg(optarg, &parsed) != 0 ||
                    parsed < 1 || parsed > 255) {
                    fprintf(stderr, "%s: invalid click count '%s' (expected 1-255)\n",
                            progname, optarg);
                    res = SH_EXIT_ERROR;
                    goto exit;
                }
                optClicksPerMatch = (uchar)parsed;
                break;
            }

            case 'v':
                printf("%s %s\n", path_basename(progname), SCREENHUNTER_VERSION);
                res = SH_EXIT_MATCH;
                goto exit;
            case 'h':
                print_usage(stdout);
                res = SH_EXIT_MATCH;
                goto exit;

            case '?':
                fprintf(stderr, "Try '%s -h' for more information.\n", progname);
                res = SH_EXIT_ERROR;
                goto exit;
        }
    }

    if (optind >= argc) {
        fprintf(stderr, "%s: input file required\n", progname);
        fprintf(stderr, "Try '%s -h' for more information.\n", progname);
        res = SH_EXIT_ERROR;
        goto exit;
    }

    display = XOpenDisplay(NULL);
    if (!display) {
        fprintf(stderr, "%s: unable to open display '%s'\n",
                progname, XDisplayName(NULL));
        res = SH_EXIT_ERROR;
        goto exit;
    }

    if (!optJustScan &&
        !XTestQueryExtension(display, &xtest_event_base, &xtest_error_base,
                             &xtest_major, &xtest_minor)) {
        fprintf(stderr, "%s: XTest extension is not available on this display\n",
                progname);
        res = SH_EXIT_ERROR;
        goto free_display_and_exit;
    }

    XSetErrorHandler(x11_error_handler);

    window = (win_id) ? (Window)win_id : DefaultRootWindow(display);
    x11_error_occurred = 0;
    if (!XGetWindowAttributes(display, window, &windowAttrs) || x11_error_occurred) {
        fprintf(stderr, "%s: unable to inspect window 0x%lx (X11 error %d)\n",
                progname, (unsigned long)window, x11_error_code);
        res = SH_EXIT_ERROR;
        goto free_display_and_exit;
    }

    x11_error_occurred = 0;
    xsnapshot = XGetImage(display, window, 0, 0,
                          (unsigned int)windowAttrs.width,
                          (unsigned int)windowAttrs.height,
                          AllPlanes, ZPixmap);
    if (!xsnapshot || x11_error_occurred) {
        fprintf(stderr, "%s: unable to capture image for window 0x%lx "
                        "(window may be unmapped or partially off-screen, X11 error %d)\n",
                progname, (unsigned long)window, x11_error_code);
        res = SH_EXIT_ERROR;
        goto free_everything_and_exit;
    }

    if (ximage_to_rgba(xsnapshot, &snapshot) != 0) {
        fprintf(stderr, "%s: failed to decode captured X11 image\n", progname);
        res = SH_EXIT_ERROR;
        goto free_everything_and_exit;
    }
    XDestroyImage(xsnapshot);
    xsnapshot = NULL;

    /* Remember the initial cursor position in root coordinates */
    have_initial_pointer = XQueryPointer(display, window, &root, &child,
                                         &root_x, &root_y, &win_x, &win_y, &mask);

    if (optRandom) {
        seed_rng();
    }

    do {
        ret = seek_and_click(argv[optind], display, window, &snapshot);

        /* Set status to error if unable to read any of target images */
        if (ret < 0) {
            res = SH_EXIT_ERROR;
            break;
        } else if (ret > 0) {
            res = SH_EXIT_MATCH;

            if (!optJustScan) {
                cursorMoved = 1;
            }

            if (optOneMatch) {
                /* Do not proceed with the rest of target files (if any) */
                break;
            }
        }
    } while (++optind < argc);

    if (cursorMoved && !optKeepPosition && have_initial_pointer) {
        /* Return cursor to its original position on the root window */
        Window restore_win = (root != None) ? root : DefaultRootWindow(display);
        XWarpPointer(display, None, restore_win, 0, 0, 0, 0, root_x, root_y);
        XFlush(display);
    }

free_everything_and_exit:
    image_free(&snapshot);
    if (xsnapshot) {
        XDestroyImage(xsnapshot);
    }
free_display_and_exit:
    XFlush(display);
    XCloseDisplay(display);
exit:
    return res;
}
