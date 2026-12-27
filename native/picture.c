// In-memory codecs only: no auto-detection, plugins, global caches or log handlers.
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <cairo.h>
#include <gif_lib.h>
#include <jpeglib.h>
#include <png.h>
#include <webp/demux.h>

// Debian trixie and newer ship the SIMD, separable resize API. Older
// systems keep Cairo's high-quality convolution without an extra dependency.
#if __has_include(<stb/stb_image_resize2.h>)
#define STB_IMAGE_RESIZE_IMPLEMENTATION
#include <stb/stb_image_resize2.h>
#endif

#define MAX_BYTES 8000000
#define MAX_PIXELS 16000000

typedef unsigned char Byte;

// Cairo ARGB32 is native-endian, premultiplied; its image stride is width * 4.
static cairo_surface_t *canvas(uint32_t w, uint32_t h) {
    if (!w || !h || (uint64_t)w * h > MAX_PIXELS) return NULL;
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    if (!cairo_surface_status(s)) return s;
    cairo_surface_destroy(s);
    return NULL;
}

static uint32_t *pixels(cairo_surface_t *s) {
    return (uint32_t *)cairo_image_surface_get_data(s);
}

static uint32_t word(const Byte *p, int le) {
    return le ? (p[1] << 8) | p[0] : (p[0] << 8) | p[1];
}

static uint32_t dword(const Byte *p, int le) {
    return le ? word(p, 1) | (word(p + 2, 1) << 16) : (word(p, 0) << 16) | word(p + 2, 0);
}

// Only the single inline SHORT in TIFF IFD0. Never follow subdirectories or thumbnails.
static int orientation(const Byte *p, size_t n) {
    if (n >= 6 && !memcmp(p, "Exif\0\0", 6)) { p += 6; n -= 6; }
    if (n < 10) return 1;
    int le = !memcmp(p, "II", 2);
    if ((!le && memcmp(p, "MM", 2)) || word(p + 2, le) != 42) return 1;
    size_t offset = dword(p + 4, le);
    if (offset < 8 || offset > n - 2) return 1;
    unsigned count = word(p + offset, le);
    for (offset += 2; count && n - offset >= 12; offset += 12, count--) {
        const Byte *tag = p + offset;
        if (word(tag, le) == 274 && word(tag + 2, le) == 3 && dword(tag + 4, le) == 1) {
            int value = word(tag + 8, le);
            return value >= 1 && value <= 8 ? value : 1;
        }
    }
    return 1;
}

static double fit(int w, int h, int cover, int sw, int sh, int orient) {
    double sx = (double)w / (orient >= 5 ? sh : sw);
    double sy = (double)h / (orient >= 5 ? sw : sh);
    return (cover ? sx > sy : sx < sy) ? sx : sy;
}

// libjpeg's default error exit prints to stderr and terminates the process.
// Keep mutable state in the caller's frame so it survives longjmp intact.
typedef struct {
    struct jpeg_decompress_struct c;
    struct jpeg_error_mgr error;
    struct jpeg_progress_mgr progress;
    jmp_buf escape;
    cairo_surface_t *surface;
    int orient;
} Jpeg;

static void jpeg_fail(j_common_ptr c) {
    longjmp(((Jpeg *)c)->escape, 1);
}

static void jpeg_message(j_common_ptr c, int level) {
    if (level < 0) jpeg_fail(c); // Reject warnings, including synthesized EOI.
}

static void jpeg_progress(j_common_ptr c) {
    if (((j_decompress_ptr)c)->input_scan_number > 100) jpeg_fail(c);
}

// jpeg_mem_src provides the whole input. Consume APP1 in place rather than
// asking libjpeg to retain an unbounded list of metadata allocations.
static boolean jpeg_app1(j_decompress_ptr c) {
    struct jpeg_source_mgr *src = c->src;
    const Byte *p = src->next_input_byte;
    if (src->bytes_in_buffer < 2) return FALSE;
    size_t n = word(p, 0);
    if (n < 2 || n > src->bytes_in_buffer) return FALSE;
    if (n >= 8 && !memcmp(p + 2, "Exif\0\0", 6)) ((Jpeg *)c)->orient = orientation(p + 2, n - 2);
    src->next_input_byte += n;
    src->bytes_in_buffer -= n;
    return TRUE;
}

static int read_jpeg(Jpeg *j, const Byte *p, size_t n, int w, int h, int cover) {
    j_decompress_ptr c = &j->c;
    c->err = jpeg_std_error(&j->error);
    c->err->error_exit = jpeg_fail;
    c->err->emit_message = jpeg_message;
    if (setjmp(j->escape)) return 0;
    jpeg_create_decompress(c);
    c->mem->max_memory_to_use = 128000000;
    j->progress.progress_monitor = jpeg_progress;
    c->progress = &j->progress;
    jpeg_mem_src(c, p, n);
    jpeg_set_marker_processor(c, JPEG_APP0 + 1, jpeg_app1);
    if (jpeg_read_header(c, TRUE) != JPEG_HEADER_OK || c->data_precision != 8 ||
        (uint64_t)c->image_width * c->image_height > MAX_PIXELS) return 0;
    if (w == 0) return 1; // Header-only layout query, before any scanline decoding.
    // Reduce at IDCT time. Ask the decoder for the actual size: some JPEGs
    // (e.g. lossless) do not support this optimization and ignore the scale.
    double scale = fit(w, h, cover, c->image_width, c->image_height, j->orient);
    c->scale_num = c->scale_denom = 1;
    while (c->scale_denom < 8 && scale * (2 * c->scale_denom) <= 1) c->scale_denom *= 2;
    int cmyk = c->jpeg_color_space == JCS_CMYK || c->jpeg_color_space == JCS_YCCK;
    c->out_color_space = cmyk ? JCS_CMYK :
        (__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__ ? JCS_EXT_BGRA : JCS_EXT_ARGB);
    if (!jpeg_start_decompress(c) || c->output_components != 4) return 0;
    j->surface = canvas(c->output_width, c->output_height);
    if (!j->surface) return 0;
    while (c->output_scanline < c->output_height) {
        JSAMPROW row = (Byte *)(pixels(j->surface) + c->output_scanline * c->output_width);
        if (jpeg_read_scanlines(c, &row, 1) != 1) return 0;
        // libjpeg cannot convert CMYK directly to BGRA. Adobe stores inverted inks.
        if (cmyk) {
            unsigned invert = c->saw_Adobe_marker ? 0 : 255;
            for (unsigned x = 0; x < c->output_width; x++) {
                const Byte *ink = row + x * 4;
                unsigned k = ink[3] ^ invert;
                unsigned r = ((ink[0] ^ invert) * k + 127) / 255;
                unsigned g = ((ink[1] ^ invert) * k + 127) / 255;
                unsigned b = ((ink[2] ^ invert) * k + 127) / 255;
                ((uint32_t *)row)[x] = 0xff000000u | (r << 16) | (g << 8) | b;
            }
        }
    }
    return jpeg_finish_decompress(c);
}

static cairo_surface_t *jpeg(const Byte *p, size_t n, int w, int h, int cover, int *orient) {
    Jpeg j = {.orient = 1};
    int ok = read_jpeg(&j, p, n, w, h, cover);
    *orient = j.orient;
    jpeg_destroy_decompress(&j.c);
    if (ok) return j.surface;
    if (j.surface) cairo_surface_destroy(j.surface);
    return NULL;
}

static void premultiply(cairo_surface_t *s) {
    uint32_t *dst = pixels(s);
    int count = cairo_image_surface_get_width(s) * cairo_image_surface_get_height(s);
    for (int i = 0; i < count; i++) {
        unsigned a = dst[i] >> 24;
        if (a == 255) continue;
        unsigned r = (((dst[i] >> 16) & 255) * a + 127) / 255;
        unsigned g = (((dst[i] >> 8) & 255) * a + 127) / 255;
        unsigned b = ((dst[i] & 255) * a + 127) / 255;
        dst[i] = (a << 24) | (r << 16) | (g << 8) | b;
    }
}

static int png_orientation(const Byte *p, size_t n) {
    for (size_t i = 8; n - i >= 12;) {
        size_t size = dword(p + i, 0);
        if (size > n - i - 12 || !memcmp(p + i + 4, "IEND", 4)) break;
        if (!memcmp(p + i + 4, "eXIf", 4)) {
            return orientation(p + i + 8, size);
        }
        i += 12 + size;
    }
    return 1;
}

static cairo_surface_t *png(const Byte *p, size_t n, int *orient) {
    png_image image = {.version = PNG_IMAGE_VERSION};
    if (!png_image_begin_read_from_memory(&image, p, n)) return NULL;
    cairo_surface_t *s = canvas(image.width, image.height);
    image.format = __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__ ? PNG_FORMAT_BGRA : PNG_FORMAT_ARGB;
    if (s && !png_image_finish_read(&image, NULL, pixels(s), 0, NULL)) {
        cairo_surface_destroy(s);
        s = NULL;
    }
    png_image_free(&image);
    if (!s) return NULL;
    *orient = png_orientation(p, n);
    premultiply(s);
    return s;
}

static int webp_orientation(WebPDemuxer *d) {
    WebPChunkIterator exif;
    if (WebPDemuxGetChunk(d, "EXIF", 1, &exif)) {
        int orient = orientation(exif.chunk.bytes, exif.chunk.size);
        WebPDemuxReleaseChunkIterator(&exif);
        return orient;
    }
    return 1;
}

// Read dimensions in the same orientation used by xto_picture. Layout must not
// allocate a pixel surface or decompress frames just to choose the grid height.
void xto_picture_size(const Byte *p, size_t n, uint64_t *width, uint64_t *height) {
    *width = *height = 0;
    if (!p || n < 12 || n > MAX_BYTES) return;
    uint32_t w, h;
    int orient = 1;
    if (!memcmp(p, "\xff\xd8\xff", 3)) {
        Jpeg j = {.orient = 1};
        int ok = read_jpeg(&j, p, n, 0, 0, 0);
        w = j.c.image_width;
        h = j.c.image_height;
        orient = j.orient;
        jpeg_destroy_decompress(&j.c);
        if (!ok) return;
    } else if (!png_sig_cmp(p, 0, 8) && n >= 24) {
        w = dword(p + 16, 0);
        h = dword(p + 20, 0);
        orient = png_orientation(p, n);
    } else if (!memcmp(p, "GIF87a", 6) || !memcmp(p, "GIF89a", 6)) {
        w = word(p + 6, 1);
        h = word(p + 8, 1);
    } else if (!memcmp(p, "RIFF", 4) && !memcmp(p + 8, "WEBP", 4)) {
        WebPData data = {p, n};
        WebPDemuxer *d = WebPDemux(&data);
        if (!d) return;
        w = WebPDemuxGetI(d, WEBP_FF_CANVAS_WIDTH);
        h = WebPDemuxGetI(d, WEBP_FF_CANVAS_HEIGHT);
        orient = webp_orientation(d);
        WebPDemuxDelete(d);
    } else return;
    if (!w || !h || (uint64_t)w * h > MAX_PIXELS) return;
    *width = orient >= 5 ? h : w;
    *height = orient >= 5 ? w : h;
}

static cairo_surface_t *webp(const Byte *p, size_t n, int *orient) {
    WebPData data = {p, n};
    WebPDemuxer *d = WebPDemux(&data);
    if (!d) return NULL;
    int w = WebPDemuxGetI(d, WEBP_FF_CANVAS_WIDTH), h = WebPDemuxGetI(d, WEBP_FF_CANVAS_HEIGHT);
    *orient = webp_orientation(d);
    cairo_surface_t *s = NULL;
    WebPIterator f;
    if (WebPDemuxGetFrame(d, 1, &f)) {
        int fw, fh;
        if (WebPGetInfo(f.fragment.bytes, f.fragment.size, &fw, &fh) &&
            f.x_offset >= 0 && f.y_offset >= 0 && fw <= w - f.x_offset && fh <= h - f.y_offset)
            s = canvas(w, h);
        if (s) {
            int start = f.y_offset * w + f.x_offset;
            Byte *dst = (Byte *)(pixels(s) + start);
            size_t room = (w * h - start) * 4;
            const WebPData *src = &f.fragment;
            Byte *decoded = __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
                ? WebPDecodeBGRAInto(src->bytes, src->size, dst, room, w * 4)
                : WebPDecodeARGBInto(src->bytes, src->size, dst, room, w * 4);
            if (decoded) premultiply(s);
            else {
                cairo_surface_destroy(s);
                s = NULL;
            }
        }
        WebPDemuxReleaseIterator(&f);
    }
    WebPDemuxDelete(d);
    return s;
}

typedef struct { const Byte *ptr; size_t left; } Reader;

static int read_gif(GifFileType *gif, Byte *dst, int count) {
    Reader *r = gif->UserData;
    if (count <= 0 || (size_t)count > r->left) return 0;
    memcpy(dst, r->ptr, count);
    r->ptr += count;
    r->left -= count;
    return count;
}

// DGifSlurp would decompress every frame and retain them all in memory.
static int first_gif_frame(GifFileType *g, cairo_surface_t *s) {
    int transparent = NO_TRANSPARENT_COLOR;
    GifRecordType type = UNDEFINED_RECORD_TYPE;
    while (DGifGetRecordType(g, &type) == GIF_OK && type == EXTENSION_RECORD_TYPE) {
        int code;
        Byte *block;
        if (!DGifGetExtension(g, &code, &block)) return 0;
        if (code == GRAPHICS_EXT_FUNC_CODE && block) {
            GraphicsControlBlock control;
            if (!DGifExtensionToGCB(block[0], block + 1, &control)) return 0;
            transparent = control.TransparentColor;
        }
        while (block) if (!DGifGetExtensionNext(g, &block)) return 0;
    }
    if (type != IMAGE_DESC_RECORD_TYPE || !DGifGetImageHeader(g)) return 0;
    GifImageDesc f = g->Image;
    ColorMapObject *map = f.ColorMap ? f.ColorMap : g->SColorMap;
    if (!map || !f.Width || !f.Height || f.Left + f.Width > g->SWidth ||
        f.Top + f.Height > g->SHeight) return 0;
    Byte *row = malloc(f.Width);
    if (!row) return 0;
    static const int start[] = {0, 4, 2, 1}, step[] = {8, 8, 4, 2};
    for (int pass = 0; pass < (f.Interlace ? 4 : 1); pass++) {
        for (int y = start[pass]; y < f.Height; y += f.Interlace ? step[pass] : 1) {
            if (!DGifGetLine(g, row, f.Width)) goto bad;
            uint32_t *dst = pixels(s) + (y + f.Top) * g->SWidth + f.Left;
            for (int x = 0; x < f.Width; x++) {
                if (row[x] == transparent) continue;
                if (row[x] >= map->ColorCount) goto bad;
                GifColorType c = map->Colors[row[x]];
                dst[x] = 0xff000000u | (c.Red << 16) | (c.Green << 8) | c.Blue;
            }
        }
    }
    free(row);
    return 1;
bad:
    free(row);
    return 0;
}

static cairo_surface_t *gif(const Byte *p, size_t n) {
    Reader reader = {p, n};
    GifFileType *g = DGifOpen(&reader, read_gif, NULL);
    if (!g) return NULL;
    cairo_surface_t *s = canvas(g->SWidth, g->SHeight);
    if (s && !first_gif_frame(g, s)) {
        cairo_surface_destroy(s);
        s = NULL;
    }
    DGifCloseFile(g, NULL);
    return s;
}

int xto_picture(cairo_t *cr, const unsigned char *data, size_t len,
                int x, int y, int w, int h, int cover) {
    if (!cr || cairo_status(cr) || !data || len < 12 || len > MAX_BYTES || w <= 0 || h <= 0) return 0;
    int orient = 1;
    cairo_surface_t *s;
    if (!memcmp(data, "\xff\xd8\xff", 3)) {
        s = jpeg(data, len, w, h, cover, &orient);
    } else if (!png_sig_cmp(data, 0, 8)) s = png(data, len, &orient);
    else if (!memcmp(data, "GIF87a", 6) || !memcmp(data, "GIF89a", 6)) s = gif(data, len);
    else if (!memcmp(data, "RIFF", 4) && !memcmp(data + 8, "WEBP", 4)) s = webp(data, len, &orient);
    else return 0;
    if (!s) return 0;
    cairo_surface_mark_dirty(s);

    // Rotate/reflect around the center at paint time (no second raster needed).
    static const cairo_matrix_t transforms[] = {
        {1, 0, 0, 1, 0, 0}, {-1, 0, 0, 1, 0, 0}, {-1, 0, 0, -1, 0, 0}, {1, 0, 0, -1, 0, 0},
        {0, 1, 1, 0, 0, 0}, {0, 1, -1, 0, 0, 0}, {0, -1, -1, 0, 0, 0}, {0, -1, 1, 0, 0, 0},
    };
    int sw = cairo_image_surface_get_width(s), sh = cairo_image_surface_get_height(s);
    double scale = fit(w, h, cover, sw, sh, orient);
#ifdef STB_IMAGE_RESIZE_IMPLEMENTATION
    // Resize before rotation. The decoded pixels are premultiplied, so filter
    // all four channels equally. Keep extreme reductions on Cairo to
    // bound the size of the separable filter's coefficient tables.
    if (!cover && scale < 1.0 && scale >= 1.0 / 64) {
        int rw = sw * scale + 0.5, rh = sh * scale + 0.5;
        cairo_surface_t *small = canvas(rw, rh);
        if (small && stbir_resize(pixels(s), sw, sh, sw * 4, pixels(small), rw, rh, rw * 4,
                                  STBIR_4CHANNEL, STBIR_TYPE_UINT8, STBIR_EDGE_CLAMP, STBIR_FILTER_CATMULLROM)) {
            cairo_surface_destroy(s);
            s = small;
            cairo_surface_mark_dirty(s);
            // Place the resized raster on whole pixels. With odd leftover
            // space a half-pixel translation would filter the image twice.
            x += (w - (orient >= 5 ? rh : rw)) / 2;
            y += (h - (orient >= 5 ? rw : rh)) / 2;
            w = orient >= 5 ? rh : rw;
            h = orient >= 5 ? rw : rh;
            sw = rw;
            sh = rh;
            scale = 1;
        } else if (small) cairo_surface_destroy(small);
    }
#endif
    double dw = cover ? w : scale * (orient >= 5 ? sh : sw);
    double dh = cover ? h : scale * (orient >= 5 ? sw : sh);
    cairo_path_t *path = cairo_copy_path(cr); // cairo_save does not save the current path.
    cairo_save(cr);
    cairo_new_path(cr);
    cairo_translate(cr, x + w * 0.5, y + h * 0.5);
    cairo_rectangle(cr, -dw * 0.5, -dh * 0.5, dw, dh);
    cairo_scale(cr, scale, scale);
    cairo_transform(cr, &transforms[orient - 1]);
    cairo_set_source_surface(cr, s, -sw * 0.5, -sh * 0.5);
    cairo_pattern_set_extend(cairo_get_source(cr), CAIRO_EXTEND_PAD);
    // Retain fine lettering and linework when shrinking attachments.
    if (!cover && scale < 1.0)
        cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BEST);
    cairo_fill(cr);
    cairo_restore(cr);
    cairo_append_path(cr, path);
    cairo_path_destroy(path);
    cairo_surface_destroy(s);
    return !cairo_status(cr);
}
