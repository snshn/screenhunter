/* See LICENSE for license details. */
#include "../screenhunter.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <png.h>

static SHImage make_image(unsigned int w, unsigned int h,
                          uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
    SHImage img;
    size_t count = (size_t)w * (size_t)h;

    img.width = w;
    img.height = h;
    img.has_alpha = (a < 255);
    img.pixels = malloc(count * 4U);
    assert(img.pixels != NULL);
    for (size_t i = 0; i < count; i++) {
        img.pixels[i * 4U + 0] = r;
        img.pixels[i * 4U + 1] = g;
        img.pixels[i * 4U + 2] = b;
        img.pixels[i * 4U + 3] = a;
    }
    return img;
}

static void set_px(SHImage *img, unsigned int x, unsigned int y,
                   uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
    size_t idx = ((size_t)y * (size_t)img->width + (size_t)x) * 4U;
    img->pixels[idx + 0] = r;
    img->pixels[idx + 1] = g;
    img->pixels[idx + 2] = b;
    img->pixels[idx + 3] = a;
    if (a < 255) {
        img->has_alpha = 1;
    }
}

static void write_test_png(const char *path, int color_type, int bit_depth,
                           unsigned int w, unsigned int h,
                           const uint8_t *raw_rows, size_t row_stride,
                           const png_color *palette, int num_palette)
{
    FILE *fp = fopen(path, "wb");
    png_structp png_ptr;
    png_infop info_ptr;
    png_bytep *rows;

    assert(fp != NULL);
    png_ptr = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    assert(png_ptr != NULL);
    info_ptr = png_create_info_struct(png_ptr);
    assert(info_ptr != NULL);
    assert(setjmp(png_jmpbuf(png_ptr)) == 0);

    png_init_io(png_ptr, fp);
    png_set_IHDR(png_ptr, info_ptr, w, h, bit_depth, color_type,
                 PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT,
                 PNG_FILTER_TYPE_DEFAULT);
    if (palette && num_palette > 0) {
        png_set_PLTE(png_ptr, info_ptr, palette, num_palette);
    }
    png_write_info(png_ptr, info_ptr);

    rows = malloc(sizeof(png_bytep) * h);
    assert(rows != NULL);
    for (unsigned int y = 0; y < h; y++) {
        rows[y] = (png_bytep)(raw_rows + (size_t)y * row_stride);
    }
    png_write_image(png_ptr, rows);
    png_write_end(png_ptr, NULL);

    free(rows);
    png_destroy_write_struct(&png_ptr, &info_ptr);
    fclose(fp);
}

static void test_exact_and_edge_matches(void)
{
    SHImage snap = make_image(10, 10, 0, 0, 0, 255);
    SHImage tgt = make_image(2, 2, 10, 20, 30, 255);
    SHMatchList list;

    /* Place match at very bottom-right corner (8, 8) to catch off-by-one bugs */
    set_px(&snap, 8, 8, 10, 20, 30, 255);
    set_px(&snap, 9, 8, 10, 20, 30, 255);
    set_px(&snap, 8, 9, 10, 20, 30, 255);
    set_px(&snap, 9, 9, 10, 20, 30, 255);

    assert(sh_find_matches(&snap, &tgt, 0, 0, 0, &list) == 0);
    assert(list.count == 1);
    assert(list.items[0].x == 8 && list.items[0].y == 8);
    sh_match_list_free(&list);

    /* Exact same dimensions as snapshot */
    assert(sh_find_matches(&snap, &snap, 0, 0, 0, &list) == 0);
    assert(list.count == 1);
    assert(list.items[0].x == 0 && list.items[0].y == 0);
    sh_match_list_free(&list);

    sh_image_free(&snap);
    sh_image_free(&tgt);
}

static void test_oversized_target_does_not_underflow(void)
{
    SHImage snap = make_image(4, 4, 1, 2, 3, 255);
    SHImage tgt = make_image(8, 8, 1, 2, 3, 255);
    SHMatchList list;

    assert(sh_find_matches(&snap, &tgt, 0, 0, 0, &list) == 0);
    assert(list.count == 0);
    sh_match_list_free(&list);

    sh_image_free(&snap);
    sh_image_free(&tgt);
}

static void test_one_match_stops_immediately(void)
{
    SHImage snap = make_image(10, 4, 100, 100, 100, 255);
    SHImage tgt = make_image(2, 2, 100, 100, 100, 255);
    SHMatchList list;

    /* Multiple matches exist on the same row and bottom row; -o must return 1 */
    assert(sh_find_matches(&snap, &tgt, 0, 1, 1, &list) == 0);
    assert(list.count == 1);
    assert(list.items[0].x == 0 && list.items[0].y == 0);
    sh_match_list_free(&list);

    sh_image_free(&snap);
    sh_image_free(&tgt);
}

static void test_alpha_wildcard_and_tolerance(void)
{
    SHImage snap = make_image(6, 6, 50, 50, 50, 255);
    SHImage tgt = make_image(2, 2, 200, 100, 50, 255);
    SHMatchList list;

    /* Make top-left pixel transparent wildcard (forces anchor to move to (1,0)) */
    set_px(&tgt, 0, 0, 0, 0, 0, 0);

    /* Place slightly noisy match at (3, 2) with delta <= 3 */
    set_px(&snap, 3, 2, 1, 2, 3, 255);       /* under transparent wildcard */
    set_px(&snap, 4, 2, 202, 98, 53, 255);   /* delta (2, 2, 3) */
    set_px(&snap, 3, 3, 199, 101, 49, 255);  /* delta (1, 1, 1) */
    set_px(&snap, 4, 3, 200, 100, 50, 255);  /* exact */

    assert(sh_find_matches(&snap, &tgt, 0, 0, 0, &list) == 0);
    assert(list.count == 0);
    sh_match_list_free(&list);

    assert(sh_find_matches(&snap, &tgt, 3, 0, 0, &list) == 0);
    assert(list.count == 1);
    assert(list.items[0].x == 3 && list.items[0].y == 2);
    sh_match_list_free(&list);

    sh_image_free(&snap);
    sh_image_free(&tgt);
}

static void test_overlap_deduplication(void)
{
    SHImage snap = make_image(6, 6, 77, 88, 99, 255);
    SHImage tgt = make_image(3, 3, 77, 88, 99, 255);
    SHMatchList list;

    /* Deduplicated: 6x6 tiled by 3x3 gives 4 non-overlapping matches */
    assert(sh_find_matches(&snap, &tgt, 0, 0, 0, &list) == 0);
    assert(list.count == 4);
    sh_match_list_free(&list);

    /* With overlap allowed: (6-3+1)*(6-3+1) = 16 matches */
    assert(sh_find_matches(&snap, &tgt, 0, 0, 1, &list) == 0);
    assert(list.count == 16);
    sh_match_list_free(&list);

    sh_image_free(&snap);
    sh_image_free(&tgt);
}

static void test_png_formats(void)
{
    const char *p_gray = "/tmp/sh_test_gray.png";
    const char *p_pal = "/tmp/sh_test_pal.png";
    const char *p_16 = "/tmp/sh_test_16.png";
    const char *p_bad = "/tmp/sh_test_short.png";
    SHImage img;

    /* 1. 8-bit grayscale */
    {
        uint8_t gray[4] = { 12, 34, 56, 78 };
        write_test_png(p_gray, PNG_COLOR_TYPE_GRAY, 8, 2, 2, gray, 2, NULL, 0);
        assert(sh_load_png(p_gray, 0, "test", &img) == 0);
        assert(img.width == 2 && img.height == 2 && img.has_alpha == 0);
        assert(img.pixels[0] == 12 && img.pixels[1] == 12 && img.pixels[2] == 12 && img.pixels[3] == 255);
        assert(img.pixels[12] == 78 && img.pixels[15] == 255);
        sh_image_free(&img);
        remove(p_gray);
    }

    /* 2. Palette (indexed) PNG */
    {
        png_color pal[2] = { { 10, 20, 30 }, { 200, 150, 100 } };
        uint8_t idx[4] = { 0, 1, 1, 0 };
        write_test_png(p_pal, PNG_COLOR_TYPE_PALETTE, 8, 2, 2, idx, 2, pal, 2);
        assert(sh_load_png(p_pal, 0, "test", &img) == 0);
        assert(img.width == 2 && img.height == 2);
        assert(img.pixels[0] == 10 && img.pixels[1] == 20 && img.pixels[2] == 30);
        assert(img.pixels[4] == 200 && img.pixels[5] == 150 && img.pixels[6] == 100);
        sh_image_free(&img);
        remove(p_pal);
    }

    /* 3. 16-bit RGB PNG (big-endian per PNG spec) */
    {
        uint8_t rgb16[6] = { 0xAB, 0x00, 0xCD, 0x00, 0xEF, 0x00 };
        write_test_png(p_16, PNG_COLOR_TYPE_RGB, 16, 1, 1, rgb16, 6, NULL, 0);
        assert(sh_load_png(p_16, 0, "test", &img) == 0);
        assert(img.width == 1 && img.height == 1);
        assert(img.pixels[0] == 0xAB && img.pixels[1] == 0xCD && img.pixels[2] == 0xEF);
        sh_image_free(&img);
        remove(p_16);
    }

    /* 4. Short / invalid file must fail cleanly */
    {
        FILE *fp = fopen(p_bad, "wb");
        assert(fp != NULL);
        fwrite("abc", 1, 3, fp);
        fclose(fp);
        assert(sh_load_png(p_bad, 0, "test", &img) != 0);
        remove(p_bad);
    }
}

int main(void)
{
    test_exact_and_edge_matches();
    test_oversized_target_does_not_underflow();
    test_one_match_stops_immediately();
    test_alpha_wildcard_and_tolerance();
    test_overlap_deduplication();
    test_png_formats();
    printf("All screenhunter unit tests passed!\n");
    return 0;
}
