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

typedef struct {
    uint x;
    uint y;
    uint width;
    uint height;
} MatchRect;

typedef struct {
    MatchRect *items;
    size_t count;
    size_t capacity;
} MatchList;

/* Executable name */
char *progname;

/* Default option values */
uchar optJustScan = 0;
uchar optOneMatch = 0;
uchar optKeepPosition = 0;
uchar optRandom = 0;
uchar optVerbose = 0;
uchar optFreshSnapshot = 0;
uchar optAllowOverlap = 0;
uchar optClicksPerMatch = 1;
uchar optTolerance = 0;
ushort optButton = Button1;
ulong optWaitSeconds = 0;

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

static void match_list_free(MatchList *list)
{
    if (!list) {
        return;
    }
    free(list->items);
    list->items = NULL;
    list->count = 0;
    list->capacity = 0;
}

static int match_list_push(MatchList *list, MatchRect rect)
{
    if (list->count == list->capacity) {
        size_t new_cap = list->capacity ? list->capacity * 2U : 16U;
        MatchRect *grown = realloc(list->items, new_cap * sizeof(MatchRect));
        if (!grown) {
            return -1;
        }
        list->items = grown;
        list->capacity = new_cap;
    }
    list->items[list->count++] = rect;
    return 0;
}

static int rects_overlap(const MatchRect *a, uint bx, uint by, uint bw, uint bh)
{
    return (a->x < bx + bw) && (bx < a->x + a->width) &&
           (a->y < by + bh) && (by < a->y + a->height);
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

static int capture_x11_window(Display *display, Window window, Image *out)
{
    XWindowAttributes attrs;
    XImage *ximg = NULL;
    int rc;

    image_free(out);
    x11_error_occurred = 0;
    if (!XGetWindowAttributes(display, window, &attrs) || x11_error_occurred) {
        fprintf(stderr, "%s: unable to inspect window 0x%lx (X11 error %d)\n",
                progname, (unsigned long)window, x11_error_code);
        return -1;
    }

    x11_error_occurred = 0;
    ximg = XGetImage(display, window, 0, 0,
                     (unsigned int)attrs.width,
                     (unsigned int)attrs.height,
                     AllPlanes, ZPixmap);
    if (!ximg || x11_error_occurred) {
        fprintf(stderr, "%s: unable to capture image for window 0x%lx "
                        "(window may be unmapped or partially off-screen, X11 error %d)\n",
                progname, (unsigned long)window, x11_error_code);
        if (ximg) {
            XDestroyImage(ximg);
        }
        return -1;
    }

    rc = ximage_to_rgba(ximg, out);
    XDestroyImage(ximg);
    if (rc != 0) {
        fprintf(stderr, "%s: failed to decode captured X11 image\n", progname);
        return -1;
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

    if (had_alpha && optVerbose) {
        fprintf(stderr, "%s: file '%s' has an alpha channel; "
                        "non-opaque pixels will be treated as wildcards\n",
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

static inline int pixel_matches(const uint8_t *sp, const uint8_t *tp, int tol)
{
    if (tol == 0) {
        return sp[0] == tp[0] && sp[1] == tp[1] && sp[2] == tp[2];
    }
    return abs((int)sp[0] - (int)tp[0]) <= tol &&
           abs((int)sp[1] - (int)tp[1]) <= tol &&
           abs((int)sp[2] - (int)tp[2]) <= tol;
}

static int find_anchor_pixel(const Image *target, uint *ax, uint *ay)
{
    size_t stride = (size_t)target->width * 4U;

    for (uint y = 0; y < target->height; y++) {
        const uint8_t *row = target->pixels + (size_t)y * stride;
        for (uint x = 0; x < target->width; x++) {
            if (!target->has_alpha || row[(size_t)x * 4U + 3U] == 255) {
                *ax = x;
                *ay = y;
                return 1;
            }
        }
    }
    return 0;
}

static int match_at(const Image *snapshot, const Image *target,
                    uint x, uint y, int tol)
{
    size_t snap_stride = (size_t)snapshot->width * 4U;
    size_t tgt_stride = (size_t)target->width * 4U;

    for (uint ty = 0; ty < target->height; ty++) {
        const uint8_t *trow = target->pixels + (size_t)ty * tgt_stride;
        const uint8_t *srow = snapshot->pixels +
                              (size_t)(y + ty) * snap_stride +
                              (size_t)x * 4U;

        for (uint tx = 0; tx < target->width; tx++) {
            const uint8_t *tp = trow + (size_t)tx * 4U;
            if (target->has_alpha && tp[3] < 255) {
                continue;
            }
            if (!pixel_matches(srow + (size_t)tx * 4U, tp, tol)) {
                return 0;
            }
        }
    }
    return 1;
}

static int find_matches(const Image *snapshot, const Image *target,
                        int tolerance, int one_match, int allow_overlap,
                        MatchList *out)
{
    uint max_x, max_y;
    uint anchor_x = 0, anchor_y = 0;
    int has_anchor;
    size_t snap_stride;
    const uint8_t *anchor_px = NULL;

    memset(out, 0, sizeof(*out));
    if (target->width == 0 || target->height == 0 ||
        target->width > snapshot->width || target->height > snapshot->height) {
        return 0;
    }

    max_x = snapshot->width - target->width;
    max_y = snapshot->height - target->height;
    snap_stride = (size_t)snapshot->width * 4U;
    has_anchor = find_anchor_pixel(target, &anchor_x, &anchor_y);
    if (has_anchor) {
        anchor_px = target->pixels +
                    ((size_t)anchor_y * (size_t)target->width + (size_t)anchor_x) * 4U;
    }

    for (uint y = 0; y <= max_y; y++) {
        const uint8_t *anchor_row = has_anchor
            ? snapshot->pixels + (size_t)(y + anchor_y) * snap_stride
            : NULL;

        for (uint x = 0; x <= max_x; x++) {
            if (has_anchor) {
                const uint8_t *sp = anchor_row + (size_t)(x + anchor_x) * 4U;
                if (!pixel_matches(sp, anchor_px, tolerance)) {
                    continue;
                }
            }

            if (!allow_overlap && out->count > 0) {
                int overlapped = 0;
                for (size_t i = 0; i < out->count; i++) {
                    if (rects_overlap(&out->items[i], x, y,
                                      target->width, target->height)) {
                        overlapped = 1;
                        break;
                    }
                }
                if (overlapped) {
                    continue;
                }
            }

            if (match_at(snapshot, target, x, y, tolerance)) {
                MatchRect rect = { x, y, target->width, target->height };
                if (match_list_push(out, rect) != 0) {
                    match_list_free(out);
                    return -1;
                }
                if (one_match) {
                    return 0;
                }
            }
        }
    }
    return 0;
}

static uint64_t monotonic_ms(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return (uint64_t)time(NULL) * 1000ULL;
    }
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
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

static int seek_and_click(const char *filename, const Image *target,
                          Display *display, Window window,
                          const Image *snapshot)
{
    MatchList matches;
    int res;

    if (find_matches(snapshot, target, (int)optTolerance,
                     optOneMatch, optAllowOverlap, &matches) != 0) {
        fprintf(stderr, "%s: out of memory recording matches for '%s'\n",
                progname, path_basename(filename));
        return -1;
    }

    for (size_t i = 0; i < matches.count; i++) {
        const MatchRect *r = &matches.items[i];

        if (optVerbose) {
            fprintf(stderr, "%s: matched '%s' at (%u, %u) [%ux%u]\n",
                    progname, path_basename(filename),
                    r->x, r->y, r->width, r->height);
        }

        if (!optJustScan) {
            aim(display, window,
                (int)r->x, (int)r->y,
                (int)(r->x + r->width - 1),
                (int)(r->y + r->height - 1));

            /* small delay before the click */
            msleep((optRandom) ? (uint)randr(99, 399) : 30U);

            for (uchar c = optClicksPerMatch; c; c--) {
                click(display, optButton);
                if (c > 1) {
                    msleep((optRandom) ? (uint)randr(40, 110) : 50U);
                }
            }

            /* small delay after the click */
            msleep((optRandom) ? (uint)randr(99, 399) : 30U);
        }
    }

    res = (matches.count > (size_t)INT_MAX) ? INT_MAX : (int)matches.count;
    match_list_free(&matches);
    return res;
}

static void print_usage(FILE *stream)
{
    fprintf(stream,
"Usage: %s [options] path/to/target1.png [path/to/target2.png [...]]\n"
"\n"
"  -s            scan only, do not perform any clicks\n"
"  -k            do not return the cursor to its original position\n"
"  -r            randomize delays and coordinates\n"
"  -o            exit after the first match\n"
"  -f            capture a fresh screenshot before each target file\n"
"  -a            allow overlapping matches (disable overlap deduplication)\n"
"  -c <count>    set the amount of clicks done per matching area (1-255)\n"
"  -b <button>   mouse button to click: 1=left (default), 2=middle, 3=right\n"
"  -t <0-255>    per-channel RGB matching tolerance (default: 0 = exact)\n"
"  -W <seconds>  wait/poll up to N seconds until a match appears\n"
"  -w <ID>       target a specific X11 window by its ID\n"
"  -V            verbose output (print match coordinates to stderr)\n"
"  -v            output version information and exit\n"
"  -h            display this help message and exit\n"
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
    Image snapshot;
    Image *targets = NULL;
    size_t target_count = 0;
    Window window, root = None, child = None;
    int xtest_event_base, xtest_error_base, xtest_major, xtest_minor;
    uint64_t deadline_ms = 0;

    memset(&snapshot, 0, sizeof(snapshot));
    progname = argv[0];

    if (argc < 2) {
        fprintf(stderr, "%s: missing file operand\n", progname);
        fprintf(stderr, "Try '%s -h' for more information.\n", progname);
        res = SH_EXIT_ERROR;
        goto exit;
    }

    while ((opt = getopt(argc, argv, "sokrfaw:c:b:t:W:Vvh")) != -1) {
        switch (opt) {
            case 's': optJustScan = 1; break;
            case 'o': optOneMatch = 1; break;
            case 'k': optKeepPosition = 1; break;
            case 'r': optRandom = 1; break;
            case 'f': optFreshSnapshot = 1; break;
            case 'a': optAllowOverlap = 1; break;
            case 'V': optVerbose = 1; break;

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
            case 'b': {
                unsigned long parsed = 0;
                if (parse_ulong_arg(optarg, &parsed) != 0 ||
                    parsed < 1 || parsed > 3) {
                    fprintf(stderr, "%s: invalid mouse button '%s' (expected 1-3)\n",
                            progname, optarg);
                    res = SH_EXIT_ERROR;
                    goto exit;
                }
                optButton = (parsed == 1) ? Button1 :
                            (parsed == 2) ? Button2 : Button3;
                break;
            }
            case 't': {
                unsigned long parsed = 0;
                if (parse_ulong_arg(optarg, &parsed) != 0 || parsed > 255) {
                    fprintf(stderr, "%s: invalid tolerance '%s' (expected 0-255)\n",
                            progname, optarg);
                    res = SH_EXIT_ERROR;
                    goto exit;
                }
                optTolerance = (uchar)parsed;
                break;
            }
            case 'W': {
                unsigned long parsed = 0;
                if (parse_ulong_arg(optarg, &parsed) != 0) {
                    fprintf(stderr, "%s: invalid wait duration '%s'\n",
                            progname, optarg);
                    res = SH_EXIT_ERROR;
                    goto exit;
                }
                optWaitSeconds = parsed;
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

    target_count = (size_t)(argc - optind);
    targets = calloc(target_count, sizeof(Image));
    if (!targets) {
        fprintf(stderr, "%s: out of memory\n", progname);
        res = SH_EXIT_ERROR;
        goto exit;
    }

    /* Preload all target PNGs once (avoids re-decoding during -W polling) */
    for (size_t i = 0; i < target_count; i++) {
        if (load_png_rgba(argv[optind + (int)i], &targets[i]) != 0) {
            res = SH_EXIT_ERROR;
            goto free_targets_and_exit;
        }
    }

    display = XOpenDisplay(NULL);
    if (!display) {
        fprintf(stderr, "%s: unable to open display '%s'\n",
                progname, XDisplayName(NULL));
        res = SH_EXIT_ERROR;
        goto free_targets_and_exit;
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

    /* Remember the initial cursor position in root coordinates */
    have_initial_pointer = XQueryPointer(display, window, &root, &child,
                                         &root_x, &root_y, &win_x, &win_y, &mask);

    if (optRandom) {
        seed_rng();
    }

    if (optWaitSeconds > 0) {
        deadline_ms = monotonic_ms() + (uint64_t)optWaitSeconds * 1000ULL;
    }

    for (;;) {
        if (capture_x11_window(display, window, &snapshot) != 0) {
            res = SH_EXIT_ERROR;
            goto free_everything_and_exit;
        }

        for (size_t i = 0; i < target_count; i++) {
            if (i > 0 && optFreshSnapshot) {
                if (capture_x11_window(display, window, &snapshot) != 0) {
                    res = SH_EXIT_ERROR;
                    goto free_everything_and_exit;
                }
            }

            ret = seek_and_click(argv[optind + (int)i], &targets[i],
                                 display, window, &snapshot);
            if (ret < 0) {
                res = SH_EXIT_ERROR;
                goto free_everything_and_exit;
            } else if (ret > 0) {
                res = SH_EXIT_MATCH;
                if (!optJustScan) {
                    cursorMoved = 1;
                }
                if (optOneMatch) {
                    break;
                }
            }
        }

        if (res == SH_EXIT_MATCH || optWaitSeconds == 0 ||
            monotonic_ms() >= deadline_ms) {
            break;
        }
        msleep(200U);
    }

    if (cursorMoved && !optKeepPosition && have_initial_pointer) {
        /* Return cursor to its original position on the root window */
        Window restore_win = (root != None) ? root : DefaultRootWindow(display);
        XWarpPointer(display, None, restore_win, 0, 0, 0, 0, root_x, root_y);
        XFlush(display);
    }

free_everything_and_exit:
    image_free(&snapshot);
free_display_and_exit:
    XFlush(display);
    XCloseDisplay(display);
free_targets_and_exit:
    if (targets) {
        for (size_t i = 0; i < target_count; i++) {
            image_free(&targets[i]);
        }
        free(targets);
    }
exit:
    return res;
}
