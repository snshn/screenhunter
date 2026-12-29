/* See LICENSE for license details. */
#include <errno.h>
#include <limits.h>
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
    const char *filename;   /* base file name */
    uint width;             /* width in pixels */
    uint height;            /* height in pixels */
    ushort colors;          /* colors per pixel */
    png_byte color_type;    /* png color type */
    png_infop info_ptr;     /* png info struct */
    png_structp png_ptr;    /* png struct pointer */
    png_bytep *image_data;  /* png row pointers */
} Target;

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
                   Window window, XImage *snapshot)
{
    FILE *file_ptr = NULL;
    Target target;
    uchar header[8];
    int res = 0;
    uint allocated_rows = 0;

    memset(&target, 0, sizeof(target));
    target.filename = path_basename(filename);

    /* Open file */
    if (!(file_ptr = fopen(filename, "rb"))) {
        fprintf(stderr, "%s: file '%s' could not be opened for reading: %s\n",
                progname, filename, strerror(errno));
        res = -1;
        goto exit;
    }

    if (fread(header, 1, sizeof(header), file_ptr) != sizeof(header) ||
        png_sig_cmp(header, 0, sizeof(header))) {
        fprintf(stderr, "%s: '%s' is not a valid PNG file\n",
                progname, target.filename);
        res = -1;
        goto fclose_and_exit;
    }

    /* Initialize an instance of libpng read structure */
    target.png_ptr = png_create_read_struct(PNG_LIBPNG_VER_STRING, NULL, NULL,
                                            NULL);
    if (!target.png_ptr) {
        fprintf(stderr, "%s: unable to process file '%s' "
                        "(png_create_read_struct failed)\n",
                progname, target.filename);
        res = -1;
        goto fclose_and_exit;
    }

    target.info_ptr = png_create_info_struct(target.png_ptr);
    if (!target.info_ptr) {
        fprintf(stderr, "%s: unable to process file '%s' "
                        "(png_create_info_struct failed)\n",
                progname, target.filename);
        res = -1;
        goto free_read_struct_and_exit;
    }

    if (setjmp(png_jmpbuf(target.png_ptr))) {
        fprintf(stderr, "%s: unable to process file '%s' (libpng read failed)\n",
                progname, target.filename);
        res = -1;
        goto free_image_data_and_exit;
    }

    png_init_io(target.png_ptr, file_ptr);
    png_set_sig_bytes(target.png_ptr, (int)sizeof(header));

    png_read_info(target.png_ptr, target.info_ptr);

    target.color_type = png_get_color_type(target.png_ptr, target.info_ptr);
    if (target.color_type == PNG_COLOR_TYPE_RGB) {
        target.colors = 3;
    } else if (target.color_type == PNG_COLOR_TYPE_RGBA) {
        target.colors = 4;
        if (SCREENHUNTER_VERBOSE) {
            /* Give a warning about non-opaque pixels */
            fprintf(stderr, "%s: file '%s' has an alpha channel, "
                            "all non-opaque pixels "
                            "will be treated as positive matches\n",
                    progname, target.filename);
        }
    } else {
        fprintf(stderr, "%s: the required color type is either "
                        "PNG_COLOR_TYPE_RGB (%d) or PNG_COLOR_TYPE_RGBA (%d), "
                        "the input file '%s' has unsupported color type (%d)\n",
                progname,
                PNG_COLOR_TYPE_RGB, PNG_COLOR_TYPE_RGBA,
                target.filename, target.color_type);
        res = -1;
        goto free_read_struct_and_exit;
    }

    if (png_get_bit_depth(target.png_ptr, target.info_ptr) != 8) {
        fprintf(stderr, "%s: file '%s' has bit depth of %d (expected 8)\n",
                progname, target.filename,
                png_get_bit_depth(target.png_ptr, target.info_ptr));
        res = -1;
        goto free_read_struct_and_exit;
    }

    target.width = png_get_image_width(target.png_ptr, target.info_ptr);
    target.height = png_get_image_height(target.png_ptr, target.info_ptr);

    if (target.width == 0 || target.height == 0) {
        fprintf(stderr, "%s: file '%s' has empty dimensions\n",
                progname, target.filename);
        res = -1;
        goto free_read_struct_and_exit;
    }

    if (snapshot->width <= 0 || snapshot->height <= 0 ||
        target.width > (uint)snapshot->width ||
        target.height > (uint)snapshot->height) {
        res = 0;
        goto free_read_struct_and_exit;
    }

    target.image_data = malloc(sizeof(png_bytep) * target.height);
    if (!target.image_data) {
        fprintf(stderr, "%s: out of memory allocating rows for '%s'\n",
                progname, target.filename);
        res = -1;
        goto free_read_struct_and_exit;
    }

    {
        size_t rowbytes = png_get_rowbytes(target.png_ptr, target.info_ptr);
        for (uint target_y = 0; target_y < target.height; target_y++) {
            target.image_data[target_y] = malloc(rowbytes);
            if (!target.image_data[target_y]) {
                fprintf(stderr, "%s: out of memory allocating row %u for '%s'\n",
                        progname, target_y, target.filename);
                res = -1;
                goto free_image_data_and_exit;
            }
            allocated_rows = target_y + 1;
        }
    }

    png_read_image(target.png_ptr, target.image_data);
    png_read_end(target.png_ptr, NULL);

    /*
     * 1. Loop through valid top-left positions in the window snapshot.
     * 2. Compare each pixel of the target image against the snapshot.
     * 3. Abort early on the first mismatch.
     * 4. If all pixels match, perform the click within the matching area.
     */
    {
        png_byte *target_row, *target_pixel;
        uchar *snapshot_pixel;
        uchar target_has_alpha = (uchar)(target.colors - 3);
        size_t target_amount_of_pixels = (size_t)target.width * (size_t)target.height;
        uint max_y = (uint)snapshot->height - target.height;
        uint max_x = (uint)snapshot->width - target.width;
        size_t ok;
        ulong matches = 0;

        for (uint y = 0; y <= max_y; y++) {
            for (uint x = 0; x <= max_x; x++) {
                ok = 0;

                for (uint ty = 0; ty < target.height && (ok || ty == 0); ty++) {
                    target_row = target.image_data[ty];

                    for (uint tx = 0; tx < target.width && (ok || tx == 0); tx++) {
                        target_pixel = &(target_row[tx * target.colors]);

                        snapshot_pixel = (uchar *)&(snapshot->data[
                            (size_t)snapshot->bytes_per_line * (y + ty) +
                            (size_t)snapshot->bits_per_pixel * (x + tx) / CHAR_BIT
                        ]);

                        if ((target_has_alpha && target_pixel[3] < 255) ||
                            (snapshot_pixel[2] == target_pixel[0] &&
                             snapshot_pixel[1] == target_pixel[1] &&
                             snapshot_pixel[0] == target_pixel[2])) {
                            ok++;

                            if (ok == target_amount_of_pixels) {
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
                        } else {
                            ok = 0;
                        }
                    }
                }
            }
        }

done_scanning:
        if (matches) {
            res = (matches > (ulong)INT_MAX) ? INT_MAX : (int)matches;
        }
    }

free_image_data_and_exit:
    if (target.image_data) {
        for (uint j = 0; j < allocated_rows; j++) {
            free(target.image_data[j]);
        }
        free(target.image_data);
    }
free_read_struct_and_exit:
    if (target.png_ptr) {
        png_destroy_read_struct(&target.png_ptr,
                                target.info_ptr ? &target.info_ptr : NULL,
                                NULL);
    }
fclose_and_exit:
    if (file_ptr) {
        fclose(file_ptr);
    }
exit:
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
    XImage *snapshot = NULL;
    Window window, root = None, child = None;
    XWindowAttributes windowAttrs;
    int xtest_event_base, xtest_error_base, xtest_major, xtest_minor;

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
    snapshot = XGetImage(display, window, 0, 0,
                         (unsigned int)windowAttrs.width,
                         (unsigned int)windowAttrs.height,
                         AllPlanes, ZPixmap);
    if (!snapshot || x11_error_occurred) {
        fprintf(stderr, "%s: unable to capture image for window 0x%lx "
                        "(window may be unmapped or partially off-screen, X11 error %d)\n",
                progname, (unsigned long)window, x11_error_code);
        res = SH_EXIT_ERROR;
        goto free_everything_and_exit;
    }

    /* Remember the initial cursor position in root coordinates */
    have_initial_pointer = XQueryPointer(display, window, &root, &child,
                                         &root_x, &root_y, &win_x, &win_y, &mask);

    if (optRandom) {
        seed_rng();
    }

    do {
        ret = seek_and_click(argv[optind], display, window, snapshot);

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
    if (snapshot) {
        XDestroyImage(snapshot);
    }
free_display_and_exit:
    XFlush(display);
    XCloseDisplay(display);
exit:
    return res;
}
