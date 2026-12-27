// cc -std=c11 tests/picture.c native/picture.c $(pkg-config --cflags --libs cairo libpng libjpeg libwebpdemux libwebp) -lgif -lm -o test-picture
#include <assert.h>
#include <cairo.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <jpeglib.h>

void xto_picture_size(const unsigned char *, size_t, uint64_t *, uint64_t *);
int xto_picture(cairo_t *, const unsigned char *, size_t, int, int, int, int, int);

// Synthetic 4x2 red/transparent first frames. GIF and WebP then turn blue;
// PNG uses RGB tRNS. The 1x1 alpha PNG is half-transparent red.
static const unsigned char gif[] =
    "\x47\x49\x46\x38\x39\x61\x04\x00\x02\x00\x81\x00\x00\x00\xff\x00"
    "\xff\x00\x00\x00\x00\x00\x00\x00\x00\x21\xf9\x04\x01\x0a\x00\x00"
    "\x00\x2c\x00\x00\x00\x00\x04\x00\x02\x00\x00\x08\x09\x00\x03\x04"
    "\x00\x00\x40\x20\xc1\x80\x00\x21\xf9\x04\x01\x0a\x00\x01\x00\x2c"
    "\x00\x00\x00\x00\x04\x00\x02\x00\x81\x00\x00\xff\x00\x00\x00\x00"
    "\x00\x00\x00\x00\x00\x08\x07\x00\x01\x08\x1c\x28\x30\x20\x00\x3b";
static const unsigned char webp[] =
    "\x52\x49\x46\x46\x8a\x00\x00\x00\x57\x45\x42\x50\x56\x50\x38\x58"
    "\x0a\x00\x00\x00\x12\x00\x00\x00\x03\x00\x00\x01\x00\x00\x41\x4e"
    "\x49\x4d\x06\x00\x00\x00\x00\x00\x00\x00\x00\x00\x41\x4e\x4d\x46"
    "\x2e\x00\x00\x00\x00\x00\x00\x00\x00\x00\x03\x00\x00\x01\x00\x00"
    "\x64\x00\x00\x02\x56\x50\x38\x4c\x15\x00\x00\x00\x2f\x03\x40\x00"
    "\x10\x0f\x10\xf3\x1f\xf3\x1f\x0c\x85\x00\x02\xa0\xa0\x89\xe8\x7f"
    "\x3c\x00\x41\x4e\x4d\x46\x28\x00\x00\x00\x00\x00\x00\x00\x00\x00"
    "\x03\x00\x00\x01\x00\x00\x64\x00\x00\x00\x56\x50\x38\x4c\x0f\x00"
    "\x00\x00\x2f\x03\x40\x00\x00\x07\x10\xd1\xff\xfe\x07\x22\xa2\xff"
    "\x01\x00";
static const unsigned char png[] =
    "\x89\x50\x4e\x47\x0d\x0a\x1a\x0a\x00\x00\x00\x0d\x49\x48\x44\x52"
    "\x00\x00\x00\x04\x00\x00\x00\x02\x08\x02\x00\x00\x00\xf0\xca\xea"
    "\x34\x00\x00\x00\x06\x74\x52\x4e\x53\x00\x00\x00\xff\x00\x00\xd0"
    "\x3e\x33\x7c\x00\x00\x00\x19\x49\x44\x41\x54\x78\x9c\x63\xfc\xcf"
    "\xc0\xc0\xc0\xc0\xc0\xf8\x9f\x81\x81\x81\x81\x89\x01\x09\x00\x00"
    "\x2b\x36\x02\x03\x75\x67\x2b\xe3\x00\x00\x00\x00\x49\x45\x4e\x44"
    "\xae\x42\x60\x82";
static const unsigned char alpha[] =
    "\x89\x50\x4e\x47\x0d\x0a\x1a\x0a\x00\x00\x00\x0d\x49\x48\x44\x52"
    "\x00\x00\x00\x01\x00\x00\x00\x01\x08\x06\x00\x00\x00\x1f\x15\xc4"
    "\x89\x00\x00\x00\x0d\x49\x44\x41\x54\x78\x9c\x63\xf8\xcf\xc0\xd0"
    "\x00\x00\x04\x81\x01\x80\x2c\x55\xce\xb0\x00\x00\x00\x00\x49\x45"
    "\x4e\x44\xae\x42\x60\x82";

static uint32_t pixel(cairo_t *cr, int x, int y) {
    cairo_surface_t *s = cairo_get_target(cr);
    cairo_surface_flush(s);
    uint32_t *data = (uint32_t *)cairo_image_surface_get_data(s);
    return data[y * cairo_image_surface_get_width(s) + x];
}

static void first_frame(const unsigned char *data, size_t len) {
    uint64_t w, h;
    xto_picture_size(data, len, &w, &h);
    assert(w == 4 && h == 2);
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 12, 12);
    cairo_t *cr = cairo_create(s);
    cairo_set_source_rgb(cr, 0, 1, 0);
    cairo_pattern_t *source = cairo_get_source(cr);
    cairo_rectangle(cr, 0, 0, 12, 10);
    cairo_clip(cr);
    cairo_move_to(cr, 7, 9);
    assert(xto_picture(cr, data, len, 2, 2, 8, 8, 0));
    assert(pixel(cr, 2, 4) == 0xffff0000 && pixel(cr, 9, 4) == 0);
    assert(pixel(cr, 2, 3) == 0 && pixel(cr, 2, 8) == 0);
    assert(xto_picture(cr, data, len, 2, 3, 8, 8, 1));
    assert(pixel(cr, 2, 3) == 0xffff0000 && pixel(cr, 9, 3) == 0);
    assert(pixel(cr, 1, 3) == 0 && pixel(cr, 2, 10) == 0);
    double x, y;
    cairo_get_current_point(cr, &x, &y);
    assert(x == 7 && y == 9 && cairo_get_source(cr) == source);
    cairo_matrix_t m;
    cairo_get_matrix(cr, &m);
    assert(m.xx == 1 && m.yy == 1 && m.x0 == 0 && m.y0 == 0);
    cairo_destroy(cr);
    cairo_surface_destroy(s);
}

static void rotated_jpeg(cairo_t *cr) {
    // 128x64, dark left half, light right half. EXIF 6 rotates 90 degrees CW.
    struct jpeg_compress_struct c;
    struct jpeg_error_mgr err;
    c.err = jpeg_std_error(&err);
    jpeg_create_compress(&c);
    unsigned char *data = NULL;
    unsigned long size = 0;
    jpeg_mem_dest(&c, &data, &size);
    c.image_width = 128;
    c.image_height = 64;
    c.input_components = 1;
    c.in_color_space = JCS_GRAYSCALE;
    jpeg_set_defaults(&c);
    jpeg_start_compress(&c, TRUE);
    const unsigned char exif[] = {
        'E','x','i','f',0,0, 'I','I',42,0,8,0,0,0, 1,0,
        0x12,1, 3,0, 1,0,0,0, 6,0,0,0, 0,0,0,0,
    };
    jpeg_write_marker(&c, JPEG_APP0 + 1, exif, sizeof(exif));
    unsigned char row[128] = {0};
    memset(row + 64, 255, 64);
    JSAMPROW rows[] = {row};
    while (c.next_scanline < c.image_height) jpeg_write_scanlines(&c, rows, 1);
    jpeg_finish_compress(&c);
    jpeg_destroy_compress(&c);
    uint64_t w, h;
    xto_picture_size(data, size, &w, &h);
    assert(w == 64 && h == 128);
    assert(!xto_picture(cr, data, size - 2, 0, 0, 16, 16, 0));
    assert(xto_picture(cr, data, size, 0, 0, 16, 16, 0));
    assert(pixel(cr, 3, 4) == 0 && pixel(cr, 8, 4) == 0xff000000);
    assert(pixel(cr, 8, 12) == 0xffffffff && pixel(cr, 12, 12) == 0);
    // Force a non-power-of-two reduction after IDCT and check both
    // orientation and the centered horizontal bounds.
    cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    assert(xto_picture(cr, data, size, 0, 0, 16, 12, 0));
    assert(pixel(cr, 4, 2) == 0 && pixel(cr, 5, 2) == 0xff000000);
    assert(pixel(cr, 10, 10) == 0xffffffff && pixel(cr, 11, 10) == 0);
#if __has_include(<stb/stb_image_resize2.h>)
    cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    assert(xto_picture(cr, data, size, 0, 0, 15, 12, 0));
    assert(pixel(cr, 4, 2) == 0xff000000 && pixel(cr, 10, 2) == 0);
#endif
    free(data);
}

static void cmyk_jpeg(cairo_t *cr) {
    struct jpeg_compress_struct c;
    struct jpeg_error_mgr err;
    c.err = jpeg_std_error(&err);
    jpeg_create_compress(&c);
    unsigned char *data = NULL;
    unsigned long size = 0;
    jpeg_mem_dest(&c, &data, &size);
    c.image_width = c.image_height = 1;
    c.input_components = 4;
    c.in_color_space = JCS_CMYK;
    jpeg_set_defaults(&c);
    jpeg_start_compress(&c, TRUE);
    unsigned char red[] = {255, 0, 0, 255}; // Adobe inverted CMYK
    JSAMPROW row = red;
    jpeg_write_scanlines(&c, &row, 1);
    jpeg_finish_compress(&c);
    jpeg_destroy_compress(&c);
    assert(xto_picture(cr, data, size, 1, 1, 1, 1, 1));
    assert(pixel(cr, 1, 1) == 0xffff0000);
    free(data);
}

int main(void) {
    first_frame(gif, sizeof(gif) - 1);
    first_frame(webp, sizeof(webp) - 1);
    first_frame(png, sizeof(png) - 1);
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 16, 16);
    cairo_t *cr = cairo_create(s);
    unsigned char huge[sizeof(gif)];
    memcpy(huge, gif, sizeof(gif));
    memset(huge + 6, 255, 4); // 65535 x 65535 logical screen, tiny first frame.
    assert(!xto_picture(cr, huge, sizeof(huge) - 1, 0, 0, 16, 16, 0));
    unsigned char *padded = calloc(8000001, 1);
    assert(padded);
    memcpy(padded, png, sizeof(png));
    assert(!xto_picture(cr, padded, 8000001, 0, 0, 16, 16, 0));
    free(padded);
    const unsigned char svg[] = "<svg><image href='file:///etc/passwd'/></svg>";
    assert(!xto_picture(cr, svg, sizeof(svg), 0, 0, 16, 16, 1));
    assert(!xto_picture(cr, png, 32, 0, 0, 16, 16, 1));
    assert(!xto_picture(cr, gif, 16, 0, 0, 16, 16, 1));
    assert(!xto_picture(cr, webp, 32, 0, 0, 16, 16, 1));
    rotated_jpeg(cr);
    cmyk_jpeg(cr);
    assert(xto_picture(cr, alpha, sizeof(alpha) - 1, 0, 0, 1, 1, 1));
    assert(pixel(cr, 0, 0) == 0x80800000);
    cairo_destroy(cr);
    cairo_surface_destroy(s);
    return 0;
}
