#include "clip/clip.h"
#include "common/util.h"

#include <png.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    uint8_t* data;
    size_t len;
    size_t cap;
} PngWriteBuf;

typedef struct {
    const uint8_t* data;
    size_t len;
    size_t pos;
} PngReadBuf;

static void
png_mem_write(png_structp png, png_bytep src, png_size_t n) {
    PngWriteBuf* wb = (PngWriteBuf*) png_get_io_ptr(png);
    if (wb->len + n > wb->cap) {
        size_t ncap = wb->cap ? wb->cap * 2 : 16384;
        while (ncap < wb->len + n)
            ncap *= 2;
        wb->data = as_xrealloc(wb->data, ncap);
        wb->cap = ncap;
    }
    memcpy(wb->data + wb->len, src, n);
    wb->len += n;
}

static void
png_mem_flush(png_structp png) {
    (void) png;
}

static void
png_mem_read(png_structp png, png_bytep dst, png_size_t n) {
    PngReadBuf* rb = (PngReadBuf*) png_get_io_ptr(png);
    if (rb->pos + n > rb->len)
        png_error(png, "truncated PNG buffer");
    memcpy(dst, rb->data + rb->pos, n);
    rb->pos += n;
}

int clip_png_encode_rgb(const uint8_t* rgb, int w, int h, uint8_t** out_png, size_t* out_len) {
    if (!rgb || w <= 0 || h <= 0)
        return -1;

    png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    if (!png)
        return -1;
    png_infop info = png_create_info_struct(png);
    if (!info) {
        png_destroy_write_struct(&png, NULL);
        return -1;
    }

    PngWriteBuf wb = {NULL, 0, 0};
    png_bytep* rows = as_xmalloc((size_t) h * sizeof(png_bytep));

    if (setjmp(png_jmpbuf(png))) {
        free(rows);
        free(wb.data);
        png_destroy_write_struct(&png, &info);
        return -1;
    }

    png_set_write_fn(png, &wb, png_mem_write, png_mem_flush);
    png_set_IHDR(png, info, (png_uint_32) w, (png_uint_32) h, 8,
                 PNG_COLOR_TYPE_RGB, PNG_INTERLACE_NONE,
                 PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
    png_write_info(png, info);

    for (int y = 0; y < h; y++)
        rows[y] = (png_bytep) (rgb + (size_t) y * (size_t) w * 3);
    png_write_image(png, rows);
    png_write_end(png, NULL);

    free(rows);
    png_destroy_write_struct(&png, &info);

    *out_png = wb.data;
    *out_len = wb.len;
    return 0;
}

int clip_png_decode_rgb(const uint8_t* png_data, size_t len, uint8_t** out_rgb, int* out_w, int* out_h) {
    if (!png_data || len < 8 || png_sig_cmp(png_data, 0, 8) != 0)
        return -1;

    png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    if (!png)
        return -1;
    png_infop info = png_create_info_struct(png);
    if (!info) {
        png_destroy_read_struct(&png, NULL, NULL);
        return -1;
    }

    PngReadBuf rb = {png_data, len, 0};
    uint8_t* volatile rgb = NULL;
    png_bytep* volatile rows = NULL;

    if (setjmp(png_jmpbuf(png))) {
        free(rows);
        free(rgb);
        png_destroy_read_struct(&png, &info, NULL);
        return -1;
    }

    png_set_read_fn(png, &rb, png_mem_read);
    png_read_info(png, info);

    png_uint_32 w = png_get_image_width(png, info);
    png_uint_32 h = png_get_image_height(png, info);
    int color_type = png_get_color_type(png, info);
    int bit_depth = png_get_bit_depth(png, info);

    if (w == 0 || h == 0 || w > 16384 || h > 16384)
        png_error(png, "invalid PNG dimensions");

    if (bit_depth == 16)
        png_set_strip_16(png);
    if (color_type == PNG_COLOR_TYPE_PALETTE)
        png_set_palette_to_rgb(png);
    if (color_type == PNG_COLOR_TYPE_GRAY && bit_depth < 8)
        png_set_expand_gray_1_2_4_to_8(png);
    if (color_type == PNG_COLOR_TYPE_GRAY || color_type == PNG_COLOR_TYPE_GRAY_ALPHA)
        png_set_gray_to_rgb(png);
    if (color_type & PNG_COLOR_MASK_ALPHA)
        png_set_strip_alpha(png);
    if (png_get_valid(png, info, PNG_INFO_tRNS))
        png_set_tRNS_to_alpha(png), png_set_strip_alpha(png);

    png_read_update_info(png, info);

    rgb = as_xmalloc((size_t) w * (size_t) h * 3);
    rows = as_xmalloc((size_t) h * sizeof(png_bytep));
    for (png_uint_32 y = 0; y < h; y++)
        rows[y] = rgb + (size_t) y * (size_t) w * 3;

    png_read_image(png, rows);
    png_read_end(png, NULL);

    free(rows);
    png_destroy_read_struct(&png, &info, NULL);

    *out_rgb = rgb;
    *out_w = (int) w;
    *out_h = (int) h;
    return 0;
}
