/* See LICENSE for license details. */
#include "screenhunter.h"

#include <stdlib.h>
#include <string.h>

void sh_match_list_free(SHMatchList *list)
{
    if (!list) {
        return;
    }
    free(list->items);
    list->items = NULL;
    list->count = 0;
    list->capacity = 0;
}

static int match_list_push(SHMatchList *list, SHMatchRect rect)
{
    if (list->count == list->capacity) {
        size_t new_cap = list->capacity ? list->capacity * 2U : 16U;
        SHMatchRect *grown = realloc(list->items, new_cap * sizeof(SHMatchRect));
        if (!grown) {
            return -1;
        }
        list->items = grown;
        list->capacity = new_cap;
    }
    list->items[list->count++] = rect;
    return 0;
}

static int rects_overlap(const SHMatchRect *a,
                         unsigned int bx, unsigned int by,
                         unsigned int bw, unsigned int bh)
{
    return (a->x < bx + bw) && (bx < a->x + a->width) &&
           (a->y < by + bh) && (by < a->y + a->height);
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

static int find_anchor_pixel(const SHImage *target,
                             unsigned int *ax, unsigned int *ay)
{
    size_t stride = (size_t)target->width * 4U;

    for (unsigned int y = 0; y < target->height; y++) {
        const uint8_t *row = target->pixels + (size_t)y * stride;
        for (unsigned int x = 0; x < target->width; x++) {
            if (!target->has_alpha || row[(size_t)x * 4U + 3U] == 255) {
                *ax = x;
                *ay = y;
                return 1;
            }
        }
    }
    return 0;
}

static int match_at(const SHImage *snapshot, const SHImage *target,
                    unsigned int x, unsigned int y, int tol)
{
    size_t snap_stride = (size_t)snapshot->width * 4U;
    size_t tgt_stride = (size_t)target->width * 4U;

    for (unsigned int ty = 0; ty < target->height; ty++) {
        const uint8_t *trow = target->pixels + (size_t)ty * tgt_stride;
        const uint8_t *srow = snapshot->pixels +
                              (size_t)(y + ty) * snap_stride +
                              (size_t)x * 4U;

        for (unsigned int tx = 0; tx < target->width; tx++) {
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

int sh_find_matches(const SHImage *snapshot, const SHImage *target,
                    int tolerance, int one_match, int allow_overlap,
                    SHMatchList *out)
{
    unsigned int max_x, max_y;
    unsigned int anchor_x = 0, anchor_y = 0;
    int has_anchor;
    size_t snap_stride;
    const uint8_t *anchor_px = NULL;

    memset(out, 0, sizeof(*out));
    if (!snapshot || !target || !snapshot->pixels || !target->pixels ||
        target->width == 0 || target->height == 0 ||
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

    for (unsigned int y = 0; y <= max_y; y++) {
        const uint8_t *anchor_row = has_anchor
            ? snapshot->pixels + (size_t)(y + anchor_y) * snap_stride
            : NULL;

        for (unsigned int x = 0; x <= max_x; x++) {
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
                SHMatchRect rect = { x, y, target->width, target->height };
                if (match_list_push(out, rect) != 0) {
                    sh_match_list_free(out);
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
