// Drawing primitives only. A canvas, its layout and its PNG buffer belong to one
// render call. No URLs, markup parsers, global mutable state or retained slices.
#include <setjmp.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <pango/pangocairo.h>
#include <png.h>

int xto_picture(cairo_t *cr, const unsigned char *data, size_t len,
                int x, int y, int w, int h, int cover);

typedef struct {
    cairo_t *cr;
    PangoLayout *layout;
    PangoFontDescription *font;
    unsigned char *out;
    size_t len, cap;
} Canvas;

Canvas *xto_canvas(uint64_t width, uint64_t height, const char *families) {
    Canvas *c = calloc(1, sizeof(*c));
    if (!c) return NULL;
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height);
    c->cr = cairo_create(s);
    cairo_surface_destroy(s);
    if (cairo_status(c->cr)) {
        cairo_destroy(c->cr);
        free(c);
        return NULL;
    }
    cairo_font_options_t *opts = cairo_font_options_create();
    cairo_font_options_set_hint_metrics(opts, CAIRO_HINT_METRICS_OFF);
    cairo_font_options_set_antialias(opts, CAIRO_ANTIALIAS_GRAY);
    cairo_set_font_options(c->cr, opts);
    cairo_font_options_destroy(opts);
    c->layout = pango_cairo_create_layout(c->cr);
    PangoContext *ctx = pango_layout_get_context(c->layout);
    pango_context_set_round_glyph_positions(ctx, FALSE);
    pango_context_set_language(ctx, pango_language_from_string("en"));
    pango_layout_set_wrap(c->layout, PANGO_WRAP_WORD_CHAR);
    c->font = pango_font_description_new();
    pango_font_description_set_family(c->font, families);
    return c;
}

void xto_canvas_free(Canvas *c) {
    pango_font_description_free(c->font);
    g_object_unref(c->layout);
    cairo_destroy(c->cr);
    free(c->out);
    free(c);
}

static void color(Canvas *c, uint32_t argb) {
    cairo_set_source_rgba(c->cr, ((argb >> 16) & 255) / 255., ((argb >> 8) & 255) / 255.,
                          (argb & 255) / 255., (argb >> 24) / 255.);
}

void xto_save(Canvas *c) { cairo_save(c->cr); }
void xto_restore(Canvas *c) { cairo_restore(c->cr); }
void xto_translate(Canvas *c, uint64_t x, uint64_t y) { cairo_translate(c->cr, x, y); }
void xto_clip(Canvas *c) { cairo_clip(c->cr); }
void xto_clear(Canvas *c) {
    cairo_save(c->cr);
    cairo_set_operator(c->cr, CAIRO_OPERATOR_CLEAR);
    cairo_fill(c->cr);
    cairo_restore(c->cr);
}
void xto_fill(Canvas *c, uint32_t argb) {
    color(c, argb);
    cairo_fill(c->cr);
}
void xto_under(Canvas *c, uint32_t argb) {
    cairo_save(c->cr);
    cairo_set_operator(c->cr, CAIRO_OPERATOR_DEST_OVER);
    xto_fill(c, argb);
    cairo_restore(c->cr);
}
void xto_stroke(Canvas *c, uint32_t argb, double width) {
    color(c, argb);
    cairo_set_line_width(c->cr, width);
    cairo_stroke(c->cr);
}
void xto_lines(Canvas *c, const double *xy, size_t n) {
    if (n < 2) return;
    cairo_move_to(c->cr, xy[0], xy[1]);
    for (size_t i = 2; i + 1 < n; i += 2) cairo_line_to(c->cr, xy[i], xy[i+1]);
}
void xto_curve(Canvas *c, double a, double b, double d, double e, double x, double y) {
    cairo_curve_to(c->cr, a, b, d, e, x, y);
}
void xto_box(Canvas *c, uint64_t x, uint64_t y, uint64_t w, uint64_t h, uint64_t radius, double inset) {
    double l = x + inset, t = y + inset, right = x + w - inset, bottom = y + h - inset;
    double limit = (w < h ? w : h) / 2.;
    double r = (radius < limit ? radius : limit) - inset;
    if (r <= 0) {
        cairo_rectangle(c->cr, l, t, right - l, bottom - t);
        return;
    }
    const double q = 1.5707963267948966;
    cairo_new_sub_path(c->cr);
    cairo_arc(c->cr, right - r, t + r, r, -q, 0);
    cairo_arc(c->cr, right - r, bottom - r, r, 0, q);
    cairo_arc(c->cr, l + r, bottom - r, r, q, 2*q);
    cairo_arc(c->cr, l + r, t + r, r, 2*q, 3*q);
    cairo_close_path(c->cr);
}

int xto_draw_picture(Canvas *c, const unsigned char *bytes, size_t n,
                     uint64_t x, uint64_t y, uint64_t w, uint64_t h, int cover) {
    int ok = xto_picture(c->cr, bytes, n, x, y, w, h, cover);
    cairo_new_path(c->cr); // Unlike the clip, a path isn't part of cairo_save().
    return ok;
}

// Pango copies the UTF-8 slice. Return logical pixel extents and keep the shaped
// layout for immediate painting, including bidi runs, emoji and font fallback.
void xto_layout(Canvas *c, const char *text, size_t len, uint64_t wrap, uint64_t size,
                uint64_t weight, double line, double tracking, uint64_t *w, uint64_t *h) {
    pango_font_description_set_absolute_size(c->font, size * PANGO_SCALE);
    pango_font_description_set_weight(c->font, weight);
    pango_layout_set_font_description(c->layout, c->font);
    pango_layout_set_width(c->layout, wrap ? (int)wrap * PANGO_SCALE : -1);
    PangoAttrList *attrs = pango_attr_list_new();
    pango_attr_list_insert(attrs, pango_attr_line_height_new_absolute(line * PANGO_SCALE));
    pango_attr_list_insert(attrs, pango_attr_insert_hyphens_new(FALSE));
    if (tracking) pango_attr_list_insert(attrs, pango_attr_letter_spacing_new(tracking * PANGO_SCALE));
    pango_layout_set_attributes(c->layout, attrs);
    pango_attr_list_unref(attrs);
    pango_layout_set_text(c->layout, len ? text : "", (int)len);
    int width, height;
    pango_layout_get_pixel_size(c->layout, &width, &height);
    *w = width;
    *h = height;
}

void xto_paint_text(Canvas *c, uint64_t x, uint64_t y, uint32_t argb) {
    color(c, argb);
    cairo_move_to(c->cr, x, y);
    pango_cairo_show_layout(c->cr, c->layout);
    cairo_new_path(c->cr);
}

static void append_png(png_structp png, png_bytep data, size_t n) {
    Canvas *c = png_get_io_ptr(png);
    if (n > (SIZE_MAX - 8192) / 2 - c->len) png_error(png, "size");
    if (c->len + n > c->cap) {
        size_t cap = 2 * (c->len + n) + 8192;
        void *out = realloc(c->out, cap);
        if (!out) png_error(png, "memory");
        c->out = out;
        c->cap = cap;
    }
    memcpy(c->out + c->len, data, n);
    c->len += n;
}

uint64_t xto_png(Canvas *c, uint64_t x, uint64_t y, uint64_t w, uint64_t h, int alpha) {
    cairo_surface_t *s = cairo_get_target(c->cr);
    cairo_surface_flush(s);
    size_t width = cairo_image_surface_get_width(s), height = cairo_image_surface_get_height(s);
    if (cairo_status(c->cr) || cairo_surface_status(s) || !w || !h ||
        x >= width || y >= height || w > width - x || h > height - y) return 0;
    c->len = 0;
    png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    if (!png) return 0;
    png_infop info = png_create_info_struct(png);
    unsigned char *row = malloc(w * 4);
    if (!info || !row) goto error;
    if (setjmp(png_jmpbuf(png))) goto error;
    png_set_write_fn(png, c, append_png, NULL);
    png_set_IHDR(png, info, w, h, 8, alpha ? PNG_COLOR_TYPE_RGBA : PNG_COLOR_TYPE_RGB,
                 PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
    png_set_compression_level(png, 1);
    png_set_filter(png, PNG_FILTER_TYPE_BASE, PNG_FILTER_NONE);
    png_write_info(png, info);
    size_t stride = cairo_image_surface_get_stride(s);
    const unsigned char *src = cairo_image_surface_get_data(s) + y * stride + x * 4;
    for (size_t j = 0; j < h; j++) {
        const uint32_t *p = (const uint32_t *)(src + j * stride);
        if (!alpha) {
            for (size_t i = 0; i < w; i++) {
                row[i*3] = p[i] >> 16;
                row[i*3+1] = p[i] >> 8;
                row[i*3+2] = p[i];
            }
        } else {
            // Cairo's ARGB is premultiplied; PNG needs straight alpha at soft edges.
            for (size_t i = 0; i < w; i++) {
                unsigned a = p[i] >> 24;
                row[i*4+3] = a;
                for (int k = 0; k < 3; k++) {
                    unsigned v = (p[i] >> (16 - 8*k)) & 255;
                    row[i*4+k] = (a && a < 255) ? (v * 255 + a/2) / a : v;
                }
            }
        }
        png_write_row(png, row);
    }
    png_write_end(png, info);
    png_destroy_write_struct(&png, &info);
    free(row);
    return c->len;

error:
    free(row);
    png_destroy_write_struct(&png, &info);
    return 0;
}

void xto_png_copy(Canvas *c, unsigned char *out, size_t len) {
    if (len == c->len) memcpy(out, c->out, len);
}
