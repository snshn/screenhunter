/* See LICENSE for license details. */
#ifndef SCREENHUNTER_H
#define SCREENHUNTER_H

#include <stddef.h>
#include <stdint.h>

#define SCREENHUNTER_VERSION "1.0.0"

#define SH_EXIT_MATCH    0
#define SH_EXIT_NO_MATCH 1
#define SH_EXIT_ERROR    2

typedef enum {
    SH_BUTTON_LEFT   = 1,
    SH_BUTTON_MIDDLE = 2,
    SH_BUTTON_RIGHT  = 3
} SHButton;

typedef struct {
    unsigned int width;
    unsigned int height;
    int has_alpha;
    uint8_t *pixels; /* contiguous RGBA8, 4 bytes per pixel */
} SHImage;

typedef struct {
    unsigned int x;
    unsigned int y;
    unsigned int width;
    unsigned int height;
} SHMatchRect;

typedef struct {
    SHMatchRect *items;
    size_t count;
    size_t capacity;
} SHMatchList;

typedef struct {
    int just_scan;
    int one_match;
    int keep_position;
    int random;
    int verbose;
    int fresh_snapshot;
    int allow_overlap;
    unsigned int clicks_per_match;
    unsigned int tolerance;
    SHButton button;
    unsigned long wait_seconds;
    uint64_t window_id;
    const char *backend_name;
} SHOptions;

typedef struct SHBackend SHBackend;
struct SHBackend {
    const char *name;
    int (*available)(void);
    int (*init)(SHBackend *self, const SHOptions *opts, const char *progname);
    int (*capture)(SHBackend *self, SHImage *out);
    int (*move)(SHBackend *self, int x, int y);
    int (*click)(SHBackend *self, SHButton button, unsigned int hold_ms);
    int (*restore_cursor)(SHBackend *self);
    void (*shutdown)(SHBackend *self);
    void *ctx;
};

/* Utility helpers (util.c) */
const char *sh_path_basename(const char *path);
void sh_image_free(SHImage *img);
void sh_msleep(unsigned int milliseconds);
uint64_t sh_monotonic_ms(void);
int sh_randr(int min, int max);
void sh_seed_rng(void);

/* PNG loader (png_loader.c) */
int sh_load_png(const char *filename, int verbose, const char *progname, SHImage *out);

/* Matcher (matcher.c) */
void sh_match_list_free(SHMatchList *list);
int sh_find_matches(const SHImage *snapshot, const SHImage *target,
                    int tolerance, int one_match, int allow_overlap,
                    SHMatchList *out);

/* Platform backends (compiled conditionally via Makefile) */
#ifdef SH_BACKEND_X11
SHBackend *sh_backend_x11(void);
#endif
#ifdef SH_BACKEND_WAYLAND
SHBackend *sh_backend_wayland(void);
#endif
#ifdef SH_BACKEND_MACOS
SHBackend *sh_backend_macos(void);
#endif
#ifdef SH_BACKEND_WIN32
SHBackend *sh_backend_win32(void);
#endif

#endif /* SCREENHUNTER_H */
