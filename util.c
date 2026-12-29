/* See LICENSE for license details. */
#include "screenhunter.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

const char *sh_path_basename(const char *path)
{
    const char *slash;
    const char *backslash;
    const char *sep;

    if (!path) {
        return "";
    }
    slash = strrchr(path, '/');
    backslash = strrchr(path, '\\');
    sep = slash;
    if (backslash && (!sep || backslash > sep)) {
        sep = backslash;
    }
    return sep ? sep + 1 : path;
}

void sh_image_free(SHImage *img)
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

void sh_msleep(unsigned int milliseconds)
{
#ifdef _WIN32
    Sleep((DWORD)milliseconds);
#else
    struct timespec ts;

    ts.tv_sec = (time_t)(milliseconds / 1000U);
    ts.tv_nsec = (long)(milliseconds % 1000U) * 1000000L;

    while (nanosleep(&ts, &ts) == -1 && errno == EINTR) {
        /* retry remaining sleep duration */
    }
#endif
}

uint64_t sh_monotonic_ms(void)
{
#ifdef _WIN32
    return (uint64_t)GetTickCount64();
#else
    struct timespec ts;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return (uint64_t)time(NULL) * 1000ULL;
    }
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
#endif
}

int sh_randr(int min, int max)
{
    unsigned long span;

    if (max <= min) {
        return min;
    }
    span = (unsigned long)((long)max - (long)min) + 1UL;
    return min + (int)((unsigned long)rand() % span);
}

void sh_seed_rng(void)
{
#ifdef _WIN32
    unsigned int seed = (unsigned int)GetTickCount64() ^
                        (unsigned int)GetCurrentProcessId() ^
                        (unsigned int)time(NULL);
    srand(seed);
#else
    struct timespec ts;
    unsigned int seed = (unsigned int)time(NULL) ^ (unsigned int)getpid();

    if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0) {
        seed ^= (unsigned int)ts.tv_nsec ^ ((unsigned int)ts.tv_sec << 16);
    }
    srand(seed);
#endif
}
