/* See LICENSE for license details. */
#include "screenhunter.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <png.h>

int sh_load_png(const char *filename, int verbose, const char *progname, SHImage *out)
{
    FILE *file_ptr = NULL;
    png_structp png_ptr = NULL;
    png_infop info_ptr = NULL;
    png_bytep *rows = NULL;
    uint8_t *pixels = NULL;
    unsigned char header[8];
    const char *base = sh_path_basename(filename);
    const char *prog = progname ? progname : "screenhunter";
    png_byte color_type;
    int bit_depth;
    unsigned int width, height;
    size_t rowbytes;
    int had_alpha = 0;

    memset(out, 0, sizeof(*out));

    file_ptr = fopen(filename, "rb");
    if (!file_ptr) {
        fprintf(stderr, "%s: file '%s' could not be opened for reading: %s\n",
                prog, filename, strerror(errno));
        return -1;
    }

    if (fread(header, 1, sizeof(header), file_ptr) != sizeof(header) ||
        png_sig_cmp(header, 0, sizeof(header))) {
        fprintf(stderr, "%s: '%s' is not a valid PNG file\n", prog, base);
        goto fail;
    }

    png_ptr = png_create_read_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    if (!png_ptr) {
        fprintf(stderr, "%s: unable to process file '%s' "
                        "(png_create_read_struct failed)\n",
                prog, base);
        goto fail;
    }

    info_ptr = png_create_info_struct(png_ptr);
    if (!info_ptr) {
        fprintf(stderr, "%s: unable to process file '%s' "
                        "(png_create_info_struct failed)\n",
                prog, base);
        goto fail;
    }

    if (setjmp(png_jmpbuf(png_ptr))) {
        fprintf(stderr, "%s: unable to process file '%s' (libpng read failed)\n",
                prog, base);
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

    width = (unsigned int)png_get_image_width(png_ptr, info_ptr);
    height = (unsigned int)png_get_image_height(png_ptr, info_ptr);
    rowbytes = png_get_rowbytes(png_ptr, info_ptr);

    if (width == 0 || height == 0 || rowbytes != (size_t)width * 4U ||
        (size_t)height > SIZE_MAX / rowbytes) {
        fprintf(stderr, "%s: file '%s' has invalid dimensions\n", prog, base);
        goto fail;
    }

    if (had_alpha && verbose) {
        fprintf(stderr, "%s: file '%s' has an alpha channel; "
                        "non-opaque pixels will be treated as wildcards\n",
                prog, base);
    }

    pixels = malloc((size_t)height * rowbytes);
    rows = malloc(sizeof(png_bytep) * (size_t)height);
    if (!pixels || !rows) {
        fprintf(stderr, "%s: out of memory reading '%s'\n", prog, base);
        goto fail;
    }

    for (unsigned int y = 0; y < height; y++) {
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
