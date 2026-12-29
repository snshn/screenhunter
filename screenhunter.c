/* See LICENSE for license details. */
#include "screenhunter.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef _WIN32
#include <unistd.h>
#endif

static const char *progname = "screenhunter";

static SHBackend *select_backend(const char *requested)
{
    SHBackend *candidates[4];
    size_t count = 0;

#ifdef SH_BACKEND_WAYLAND
    candidates[count++] = sh_backend_wayland();
#endif
#ifdef SH_BACKEND_X11
    candidates[count++] = sh_backend_x11();
#endif
#ifdef SH_BACKEND_MACOS
    candidates[count++] = sh_backend_macos();
#endif
#ifdef SH_BACKEND_WIN32
    candidates[count++] = sh_backend_win32();
#endif

    if (requested && requested[0] != '\0') {
        for (size_t i = 0; i < count; i++) {
            if (strcmp(candidates[i]->name, requested) == 0) {
                return candidates[i];
            }
        }
        fprintf(stderr, "%s: unknown or unsupported backend '%s' (available:",
                progname, requested);
        for (size_t i = 0; i < count; i++) {
            fprintf(stderr, " %s", candidates[i]->name);
        }
        fprintf(stderr, ")\n");
        return NULL;
    }

    for (size_t i = 0; i < count; i++) {
        if (candidates[i]->available && candidates[i]->available()) {
            return candidates[i];
        }
    }

    if (count > 0) {
        return candidates[0];
    }

    fprintf(stderr, "%s: no display backend compiled in\n", progname);
    return NULL;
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
"  -w <ID>       target a specific window by its platform ID (X11/macOS/Win32)\n"
"  -B <backend>  force a specific display backend (e.g. x11, wayland, macos, win32)\n"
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

static int parse_u64_arg(const char *arg, uint64_t *out)
{
    char *endptr = NULL;
    unsigned long long val;

    if (!arg || *arg == '\0' || *arg == '-') {
        return -1;
    }
    errno = 0;
    val = strtoull(arg, &endptr, 0);
    if (errno != 0 || endptr == arg || *endptr != '\0') {
        return -1;
    }
    *out = (uint64_t)val;
    return 0;
}

static int seek_and_click(const char *filename, const SHImage *target,
                          SHBackend *backend, const SHImage *snapshot,
                          const SHOptions *opts)
{
    SHMatchList matches;
    int res;

    if (sh_find_matches(snapshot, target, (int)opts->tolerance,
                        opts->one_match, opts->allow_overlap, &matches) != 0) {
        fprintf(stderr, "%s: out of memory recording matches for '%s'\n",
                progname, sh_path_basename(filename));
        return -1;
    }

    for (size_t i = 0; i < matches.count; i++) {
        const SHMatchRect *r = &matches.items[i];

        if (opts->verbose) {
            fprintf(stderr, "%s: matched '%s' at (%u, %u) [%ux%u]\n",
                    progname, sh_path_basename(filename),
                    r->x, r->y, r->width, r->height);
        }

        if (!opts->just_scan) {
            int x1 = (int)r->x;
            int y1 = (int)r->y;
            int x2 = (int)(r->x + r->width - 1U);
            int y2 = (int)(r->y + r->height - 1U);
            int dest_x = opts->random ? sh_randr(x1, x2) : (x1 + (x2 - x1) / 2);
            int dest_y = opts->random ? sh_randr(y1, y2) : (y1 + (y2 - y1) / 2);

            if (backend->move(backend, dest_x, dest_y) != 0) {
                sh_match_list_free(&matches);
                return -1;
            }

            /* small delay before the click */
            sh_msleep(opts->random ? (unsigned int)sh_randr(99, 399) : 30U);

            for (unsigned int c = opts->clicks_per_match; c > 0; c--) {
                unsigned int hold_ms = opts->random
                    ? (unsigned int)sh_randr(221, 299)
                    : 230U;
                if (backend->click(backend, opts->button, hold_ms) != 0) {
                    sh_match_list_free(&matches);
                    return -1;
                }
                if (c > 1) {
                    sh_msleep(opts->random ? (unsigned int)sh_randr(40, 110) : 50U);
                }
            }

            /* small delay after the click */
            sh_msleep(opts->random ? (unsigned int)sh_randr(99, 399) : 30U);
        }
    }

    res = (matches.count > (size_t)INT_MAX) ? INT_MAX : (int)matches.count;
    sh_match_list_free(&matches);
    return res;
}

/* Minimal portable option parser (avoids POSIX getopt dependency on MSVC) */
static int parse_args(int argc, char **argv, SHOptions *opts,
                      int *first_file_idx, int *early_exit_code)
{
    int i = 1;

    *early_exit_code = -1;
    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        const char *arg = argv[i];
        if (strcmp(arg, "--") == 0) {
            i++;
            break;
        }
        for (size_t j = 1; arg[j] != '\0'; j++) {
            char opt = arg[j];
            const char *optval = NULL;
            int needs_val = (opt == 'w' || opt == 'c' || opt == 'b' ||
                             opt == 't' || opt == 'W' || opt == 'B');
            if (needs_val) {
                if (arg[j + 1] != '\0') {
                    optval = &arg[j + 1];
                } else if (i + 1 < argc) {
                    optval = argv[++i];
                } else {
                    fprintf(stderr, "%s: option '-%c' requires an argument\n",
                            progname, opt);
                    fprintf(stderr, "Try '%s -h' for more information.\n", progname);
                    return -1;
                }
            }

            switch (opt) {
                case 's': opts->just_scan = 1; break;
                case 'o': opts->one_match = 1; break;
                case 'k': opts->keep_position = 1; break;
                case 'r': opts->random = 1; break;
                case 'f': opts->fresh_snapshot = 1; break;
                case 'a': opts->allow_overlap = 1; break;
                case 'V': opts->verbose = 1; break;

                case 'w': {
                    uint64_t parsed = 0;
                    if (parse_u64_arg(optval, &parsed) != 0 || parsed == 0) {
                        fprintf(stderr, "%s: invalid window ID '%s'\n",
                                progname, optval);
                        return -1;
                    }
                    opts->window_id = parsed;
                    break;
                }
                case 'c': {
                    uint64_t parsed = 0;
                    if (parse_u64_arg(optval, &parsed) != 0 ||
                        parsed < 1 || parsed > 255) {
                        fprintf(stderr, "%s: invalid click count '%s' (expected 1-255)\n",
                                progname, optval);
                        return -1;
                    }
                    opts->clicks_per_match = (unsigned int)parsed;
                    break;
                }
                case 'b': {
                    uint64_t parsed = 0;
                    if (parse_u64_arg(optval, &parsed) != 0 ||
                        parsed < 1 || parsed > 3) {
                        fprintf(stderr, "%s: invalid mouse button '%s' (expected 1-3)\n",
                                progname, optval);
                        return -1;
                    }
                    opts->button = (SHButton)parsed;
                    break;
                }
                case 't': {
                    uint64_t parsed = 0;
                    if (parse_u64_arg(optval, &parsed) != 0 || parsed > 255) {
                        fprintf(stderr, "%s: invalid tolerance '%s' (expected 0-255)\n",
                                progname, optval);
                        return -1;
                    }
                    opts->tolerance = (unsigned int)parsed;
                    break;
                }
                case 'W': {
                    uint64_t parsed = 0;
                    if (parse_u64_arg(optval, &parsed) != 0) {
                        fprintf(stderr, "%s: invalid wait duration '%s'\n",
                                progname, optval);
                        return -1;
                    }
                    opts->wait_seconds = (unsigned long)parsed;
                    break;
                }
                case 'B':
                    opts->backend_name = optval;
                    break;
                case 'v':
                    printf("%s %s\n", sh_path_basename(progname), SCREENHUNTER_VERSION);
                    *early_exit_code = SH_EXIT_MATCH;
                    return 0;
                case 'h':
                    print_usage(stdout);
                    *early_exit_code = SH_EXIT_MATCH;
                    return 0;
                default:
                    fprintf(stderr, "%s: invalid option -- '%c'\n", progname, opt);
                    fprintf(stderr, "Try '%s -h' for more information.\n", progname);
                    return -1;
            }

            if (needs_val) {
                break;
            }
        }
        i++;
    }

    *first_file_idx = i;
    return 0;
}

int main(int argc, char **argv)
{
    SHOptions opts;
    SHBackend *backend = NULL;
    SHImage snapshot;
    SHImage *targets = NULL;
    size_t target_count = 0;
    int first_file = 1;
    int early_exit = -1;
    int res = SH_EXIT_NO_MATCH;
    int cursor_moved = 0;
    uint64_t deadline_ms = 0;

    memset(&opts, 0, sizeof(opts));
    memset(&snapshot, 0, sizeof(snapshot));
    opts.clicks_per_match = 1;
    opts.button = SH_BUTTON_LEFT;

    if (argc > 0 && argv[0]) {
        progname = argv[0];
    }

    if (argc < 2) {
        fprintf(stderr, "%s: missing file operand\n", progname);
        fprintf(stderr, "Try '%s -h' for more information.\n", progname);
        return SH_EXIT_ERROR;
    }

    if (parse_args(argc, argv, &opts, &first_file, &early_exit) != 0) {
        return SH_EXIT_ERROR;
    }
    if (early_exit >= 0) {
        return early_exit;
    }

    if (first_file >= argc) {
        fprintf(stderr, "%s: input file required\n", progname);
        fprintf(stderr, "Try '%s -h' for more information.\n", progname);
        return SH_EXIT_ERROR;
    }

    target_count = (size_t)(argc - first_file);
    targets = calloc(target_count, sizeof(SHImage));
    if (!targets) {
        fprintf(stderr, "%s: out of memory\n", progname);
        return SH_EXIT_ERROR;
    }

    /* Preload all target PNGs once */
    for (size_t i = 0; i < target_count; i++) {
        if (sh_load_png(argv[first_file + (int)i], opts.verbose,
                        progname, &targets[i]) != 0) {
            res = SH_EXIT_ERROR;
            goto cleanup_targets;
        }
    }

    backend = select_backend(opts.backend_name);
    if (!backend) {
        res = SH_EXIT_ERROR;
        goto cleanup_targets;
    }
    if (opts.verbose) {
        fprintf(stderr, "%s: using backend '%s'\n", progname, backend->name);
    }

    if (backend->init(backend, &opts, progname) != 0) {
        res = SH_EXIT_ERROR;
        goto cleanup_targets;
    }

    if (opts.random) {
        sh_seed_rng();
    }
    if (opts.wait_seconds > 0) {
        deadline_ms = sh_monotonic_ms() + (uint64_t)opts.wait_seconds * 1000ULL;
    }

    for (;;) {
        if (backend->capture(backend, &snapshot) != 0) {
            res = SH_EXIT_ERROR;
            goto cleanup_backend;
        }

        for (size_t i = 0; i < target_count; i++) {
            int ret;

            if (i > 0 && opts.fresh_snapshot) {
                if (backend->capture(backend, &snapshot) != 0) {
                    res = SH_EXIT_ERROR;
                    goto cleanup_backend;
                }
            }

            ret = seek_and_click(argv[first_file + (int)i], &targets[i],
                                 backend, &snapshot, &opts);
            if (ret < 0) {
                res = SH_EXIT_ERROR;
                goto cleanup_backend;
            } else if (ret > 0) {
                res = SH_EXIT_MATCH;
                if (!opts.just_scan) {
                    cursor_moved = 1;
                }
                if (opts.one_match) {
                    break;
                }
            }
        }

        if (res == SH_EXIT_MATCH || opts.wait_seconds == 0 ||
            sh_monotonic_ms() >= deadline_ms) {
            break;
        }
        sh_msleep(200U);
    }

    if (cursor_moved && !opts.keep_position && backend->restore_cursor) {
        backend->restore_cursor(backend);
    }

cleanup_backend:
    sh_image_free(&snapshot);
    backend->shutdown(backend);
cleanup_targets:
    for (size_t i = 0; i < target_count; i++) {
        sh_image_free(&targets[i]);
    }
    free(targets);
    return res;
}
