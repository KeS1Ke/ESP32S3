#include "media_internal.h"

#include <limits.h>
#include <stdio.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "tjpgd.h"
#include "pngle.h"

static const char *TAG = "s3media_pic";
static const uint16_t BACK = (uint16_t)(((0x0C & 0xF8) << 8) | ((0x17 & 0xFC) << 3) | (0x29 >> 3));

/* Round each channel to its 5/6/5 field instead of masking the low bits off:
   truncation biases every channel low, which on a smooth gradient (sky, skin,
   water) shows up as banding and a duller picture than the same image in the
   built-in RGB565 assets, which are generated with rounding. */
static uint16_t pack_rgb(uint8_t r, uint8_t g, uint8_t b)
{
    return (uint16_t)((((uint32_t)r * 31U + 127U) / 255U) << 11 | (((uint32_t)g * 63U + 127U) / 255U) << 5 |
                      (((uint32_t)b * 31U + 127U) / 255U));
}

/* tjpgd JD_FORMAT=1 stores B,G,R in an RGB565-shaped word. Expanding each field
   with <<3/<<2 and running it back through pack_rgb() is what jpeg_write() does
   one pixel at a time. These tables are that function for a whole row: 31 maps
   to 30 and 63 maps to 62, same as the divisions, not a bare bit swap. */
static uint8_t bgr_lut5[32];
static uint8_t bgr_lut6[64];

static void bgr_lut_init(void)
{
    if (bgr_lut5[1] != 0) return;
    for (int i = 0; i < 32; ++i) bgr_lut5[i] = (uint8_t)((((uint32_t)(i << 3) * 31U) + 127U) / 255U);
    for (int i = 0; i < 64; ++i) bgr_lut6[i] = (uint8_t)((((uint32_t)(i << 2) * 63U) + 127U) / 255U);
}

static inline uint16_t bgr565_to_rgb565(uint16_t packed)
{
    return (uint16_t)((bgr_lut5[packed & 31] << 11) | (bgr_lut6[(packed >> 5) & 63] << 5) | bgr_lut5[packed >> 11]);
}

/* 4x4 ordered dither. The panel has 5 bits for red and blue and 6 for green, so
   a flat gradient (these illustrations are mostly sky, water and skin) quantises
   into bands that are plainly visible on a 2 inch screen. Offsetting each pixel
   by up to one output LSB in a fixed pattern trades the bands for a fine texture
   the eye integrates away. */
static const uint8_t dither4[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};

static inline uint16_t pack_rgb_dithered(int r, int g, int b, int x, int y)
{
    const int d = dither4[y & 3][x & 3]; /* 0..15, one output LSB is 16/16 */
    const uint32_t dr = (uint32_t)r * 31U + (uint32_t)d * 255U / 496U;
    const uint32_t dg = (uint32_t)g * 63U + (uint32_t)d * 255U / 1008U;
    const uint32_t db = (uint32_t)b * 31U + (uint32_t)d * 255U / 496U;
    return (uint16_t)((dr / 255U) << 11 | (dg / 255U) << 5 | (db / 255U));
}

/* Area-average downscale. The decoders hand us one source pixel (or decoded
   block) at a time, and writing it straight into the destination makes the last
   source pixel of a block win: at 1672x941 -> 182x102 that is a 9x9 block per
   output pixel, which is nearest-neighbour sampling with a random phase, and it
   turns fine detail into noise and moire. Summing the block and dividing once at
   the end is what a downscale is supposed to look like. The buffers are sized
   for the requested box and reused across decodes. */
static uint32_t *acc_rgb; /* acc_w*acc_h*3 channel sums */
static uint16_t *acc_cnt; /* acc_w*acc_h sample counts */
static int acc_cap_w, acc_cap_h;
static int acc_w, acc_h;
/* Whether the decode in progress accumulates. decode_begin_fit() sets it once
   per decode and it gates both the summing in put_source_pixel() and the flush:
   a frame that never accumulated must not be rewritten from the sums, and video
   frames decode with it clear so their buffer is written directly. */
static bool acc_on;

/* Non-interlaced PNG downscales visit destination rows in order. Keep the hot
   row in internal RAM instead of doing four PSRAM read/modify/writes per source
   pixel. Flush its exact sums/counts to the existing accumulator on row changes;
   rounding, alpha handling and the final dither stay identical. Other formats,
   Adam7 and upscales keep the general accumulator path. */
typedef struct {
    uint32_t rgb[MEDIA_MAX_W * 3];
    uint16_t count[MEDIA_MAX_W];
} acc_row_t;

static acc_row_t *acc_row;
static bool acc_row_on;
static int acc_row_y = -1;

static void acc_row_flush(void)
{
    if (acc_row_y < 0) return;
    memcpy(acc_rgb + (size_t)acc_row_y * acc_w * 3, acc_row->rgb, (size_t)acc_w * 3 * sizeof(uint32_t));
    memcpy(acc_cnt + (size_t)acc_row_y * acc_w, acc_row->count, (size_t)acc_w * sizeof(uint16_t));
    acc_row_y = -1;
}

static void acc_row_begin(void)
{
    if (!acc_on || acc_w > MEDIA_MAX_W) return;
    if (!acc_row) acc_row = heap_caps_malloc(sizeof(*acc_row), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    acc_row_on = acc_row != NULL; /* allocation failure keeps the original path */
}

static bool acc_alloc(int box_w, int box_h)
{
    if (box_w < 1) box_w = 1;
    if (box_h < 1) box_h = 1;
    if (acc_rgb && acc_cnt && acc_cap_w >= box_w && acc_cap_h >= box_h) return true;
    /* Both buffers are swapped in together. Releasing the old pair first left
       acc_rgb non-NULL with acc_cnt NULL when the second allocation failed, and
       the next acc_reset() then walked a NULL count buffer; a failed attempt now
       leaves the previous pair, and its capacity, exactly as it was. */
    uint32_t *rgb = heap_caps_malloc((size_t)box_w * box_h * 3 * sizeof(uint32_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    uint16_t *cnt = NULL;
    if (rgb) cnt = heap_caps_malloc((size_t)box_w * box_h * sizeof(uint16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!rgb || !cnt) {
        heap_caps_free(rgb);
        heap_caps_free(cnt);
        return false;
    }
    heap_caps_free(acc_rgb);
    heap_caps_free(acc_cnt);
    acc_rgb = rgb;
    acc_cnt = cnt;
    acc_cap_w = box_w;
    acc_cap_h = box_h;
    return true;
}

/* False, without touching either buffer, unless both of them cover w x h: a box
   larger than the last allocation has no room to accumulate into, and zeroing
   acc_rgb out to the new size would run past the end of the smaller buffer. */
static bool acc_reset(int w, int h)
{
    if (!acc_rgb || !acc_cnt || w > acc_cap_w || h > acc_cap_h) return false;
    acc_w = w;
    acc_h = h;
    memset(acc_rgb, 0, (size_t)w * h * 3 * sizeof(uint32_t));
    memset(acc_cnt, 0, (size_t)w * h * sizeof(uint16_t));
    return true;
}

/* One destination cell is fed by every source pixel that maps into it. The sum
   saturates instead of wrapping: a 4G-pixel source is not a thing, but a wrap
   would silently invert the picture rather than look like a bug in the counter. */
static void acc_flush(uint16_t *dst, int w, int h)
{
    acc_row_flush();
    for (int y = 0; y < h; ++y) {
        const uint32_t *srow = acc_rgb + (size_t)y * w * 3;
        const uint16_t *crow = acc_cnt + (size_t)y * w;
        uint16_t *drow = dst + (size_t)y * w;
        for (int x = 0; x < w; ++x) {
            const uint16_t n = crow[x];
            if (n == 0) {
                drow[x] = BACK;
                continue;
            }
            drow[x] = pack_rgb_dithered((int)(srow[x * 3] / n), (int)(srow[x * 3 + 1] / n), (int)(srow[x * 3 + 2] / n), x, y);
        }
    }
}

/* Feed one source pixel into every destination cell it covers. With no
   accumulator for this frame (never requested, or acc_reset() refused) this
   degrades to the old last-sample-wins behaviour rather than failing the decode.
   acc_on is only set after resetting both accumulation buffers to the
   destination dimensions. */
static void put_source_pixel(uint16_t *dst, int dst_w, int dst_h, int x0, int y0, int x1, int y1, int r, int g, int b)
{
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > dst_w) x1 = dst_w;
    if (y1 > dst_h) y1 = dst_h;
    if (x1 <= x0 || y1 <= y0) return;
    if (acc_on) {
        for (int y = y0; y < y1; ++y) {
            uint32_t *srow = acc_rgb + ((size_t)y * acc_w + x0) * 3;
            uint16_t *crow = acc_cnt + (size_t)y * acc_w + x0;
            for (int x = 0; x < x1 - x0; ++x, srow += 3) {
                srow[0] += (uint32_t)r;
                srow[1] += (uint32_t)g;
                srow[2] += (uint32_t)b;
                if (crow[x] != 0xFFFF) crow[x]++;
            }
        }
        return;
    }
    const uint16_t color = pack_rgb((uint8_t)r, (uint8_t)g, (uint8_t)b);
    for (int y = y0; y < y1; ++y) {
        uint16_t *row = dst + (size_t)y * dst_w;
        for (int x = x0; x < x1; ++x) row[x] = color;
    }
}

/* Progress is published for the Gallery status line. Throttled to 4 Hz: the
   string it feeds costs a label relayout on the UI task, so it must never cost
   more than the decode it describes. */
#define DECODE_PROGRESS_INTERVAL_US 250000
static int64_t last_progress_us;

static void report_progress(long done, long total)
{
    if (total <= 0) return;
    int64_t now = esp_timer_get_time();
    if (now - last_progress_us < DECODE_PROGRESS_INTERVAL_US) return;
    last_progress_us = now;
    if (done < 0) done = 0;
    media_decode_progress((int)(done * 100 / total));
}

static void fit_box(int src_w, int src_h, int box_w, int box_h, int *out_w, int *out_h)
{
    if (src_w < 1) src_w = 1;
    if (src_h < 1) src_h = 1;
    if (box_w < 1) box_w = 1;
    if (box_h < 1) box_h = 1;
    if (box_w > MEDIA_MAX_W) box_w = MEDIA_MAX_W;
    if (box_h > MEDIA_MAX_H) box_h = MEDIA_MAX_H;
    uint32_t sx = (uint32_t)box_w * 256U / (uint32_t)src_w;
    uint32_t sy = (uint32_t)box_h * 256U / (uint32_t)src_h;
    uint32_t scale = sx < sy ? sx : sy;
    int w = (int)((uint32_t)src_w * scale / 256U);
    int h = (int)((uint32_t)src_h * scale / 256U);
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    if (w > box_w) w = box_w;
    if (h > box_h) h = box_h;
    *out_w = w;
    *out_h = h;
}

/* Source-to-destination scale maps, rebuilt for each decode.
   Both decoders hand the resampler one source pixel (or one decoded block) at a
   time, and turning a source coordinate into the destination cells it covers is
   two divisions per axis -- six million run-time divisions for a 1672x941
   picture, each of which is a multi-cycle instruction on this core. The maps
   hold exactly what those divisions computed: map_x[x] == x * dst_w / src_w, for
   every source coordinate including the one past the last, which is how the
   half-open destination span [x0, x1) is spelled. */
static int16_t *map_x;
static int16_t *map_y;
static int map_x_cap, map_y_cap;

static int16_t *map_axis(int16_t **table, int *cap, int src, int dst)
{
    if (*cap < src + 1) {
        heap_caps_free(*table);
        *table = heap_caps_malloc((size_t)(src + 1) * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        *cap = *table ? src + 1 : 0;
        if (!*table) return NULL;
    }
    for (int i = 0; i <= src; ++i) (*table)[i] = (int16_t)((uint32_t)i * (uint32_t)dst / (uint32_t)src);
    return *table;
}

static bool map_build(int src_w, int src_h, int dst_w, int dst_h)
{
    return map_axis(&map_x, &map_x_cap, src_w, dst_w) != NULL && map_axis(&map_y, &map_y_cap, src_h, dst_h) != NULL;
}

static void fill_rect(uint16_t *dst, int dst_w, int dst_h, int x0, int y0, int x1, int y1, uint16_t color)
{
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > dst_w) x1 = dst_w;
    if (y1 > dst_h) y1 = dst_h;
    for (int y = y0; y < y1; ++y) {
        uint16_t *row = dst + y * dst_w;
        for (int x = x0; x < x1; ++x) row[x] = color;
    }
}

/* Start a decode that fits the picture into the box. With the accumulator
   enabled the destination is written in one pass by acc_flush(), so only the
   fallback path has to lay the background down up front. acc_reset() decides,
   not the mere presence of the buffers: when it cannot cover the frame this
   decode samples straight into the destination instead. */
static void decode_begin_fit(uint16_t *dst, int out_w, int out_h, bool average, bool fill)
{
    /* Cancelled decodes can leave a partial row. Discard it before resetting
       the accumulator for the next picture or video frame. */
    acc_row_on = false;
    acc_row_y = -1;
    acc_on = average && acc_reset(out_w, out_h);
    /* A 1:1 video frame overwrites every pixel, and a failed decode is not
       published, so the black fill would be a second full-frame PSRAM write. */
    if (!acc_on && fill) fill_rect(dst, out_w, out_h, 0, 0, out_w, out_h, BACK);
}

static bool same_ext(const char *ext, const char *want)
{
    while (*ext && *want) {
        char a = *ext >= 'A' && *ext <= 'Z' ? (char)(*ext + 32) : *ext;
        char b = *want >= 'A' && *want <= 'Z' ? (char)(*want + 32) : *want;
        if (a != b) return false;
        ++ext;
        ++want;
    }
    return *ext == 0 && *want == 0;
}

typedef struct {
    FILE *fp;
    long pos;
    long end_pos;
    uint16_t *dst;
    int dst_w;
    int dst_h;
    int map_w;
    int map_h;
    int ticks;
    bool abort;
} jpeg_job_t;

static uint8_t *pool;
static JDEC *jpeg_dec;
static uint8_t *jpeg_pool(void)
{
    if (!pool) pool = heap_caps_malloc(32 * 1024, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!pool) pool = heap_caps_malloc(32 * 1024, MALLOC_CAP_8BIT);
    if (!jpeg_dec) jpeg_dec = heap_caps_malloc(sizeof(*jpeg_dec), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!jpeg_dec) jpeg_dec = heap_caps_malloc(sizeof(*jpeg_dec), MALLOC_CAP_8BIT);
    return (pool && jpeg_dec) ? pool : NULL;
}

static size_t jpeg_read(JDEC *decoder, uint8_t *buffer, size_t length)
{
    jpeg_job_t *job = decoder->device;
    if (job->pos < 0 || job->pos >= job->end_pos) return 0;
    if ((long)length > job->end_pos - job->pos) length = (size_t)(job->end_pos - job->pos);
    /* tjpgd drops a segment it has no use for by asking the input function to
       "remove data from the stream": it passes a NULL buffer (see the default
       case of its segment switch). Handing that straight to fread aborted the
       media task on any JPEG carrying EXIF, ICC or a comment segment -- which is
       nearly every camera or phone photo. */
    if (buffer == NULL) {
        if (fseek(job->fp, (long)length, SEEK_CUR) != 0) return 0;
        job->pos += (long)length;
        return length;
    }
    const size_t got = fread(buffer, 1, length, job->fp);
    job->pos += (long)got;
    return got;
}

static int jpeg_write(JDEC *decoder, void *bitmap, JRECT *rect)
{
    jpeg_job_t *job = decoder->device;
    if ((++job->ticks & 15) == 0) {
        report_progress(job->pos >= 0 ? job->pos : 0, job->end_pos);
        media_idle_slice();
        if (media_should_yield()) job->abort = true;
    }
    if (job->abort || job->map_w < 1 || job->map_h < 1) return 0;
    const uint16_t *pixels = bitmap;
    const int width = rect->right - rect->left + 1;
    /* JRECT is inclusive. Clip each MCU once before indexing the buffers and
       scale maps. This also handles odd source dimensions at 1/2 and 1/4. */
    const int left = rect->left;
    const int top = rect->top;
    const int right = rect->right < job->map_w ? rect->right + 1 : job->map_w;
    const int bottom = rect->bottom < job->map_h ? rect->bottom + 1 : job->map_h;
    if (left >= right || top >= bottom) return 1;
    if (!acc_on && job->dst_w == job->map_w && job->dst_h == job->map_h) {
        for (int y = top; y < bottom; ++y) {
            const uint16_t *src = pixels + (size_t)(y - top) * width;
            uint16_t *row = job->dst + (size_t)y * job->dst_w + left;
            for (int x = 0; x < right - left; ++x) row[x] = bgr565_to_rgb565(src[x]);
        }
        return 1;
    }
    /* Video half-resolution: each decoded pixel covers a 2x2 on the screen. */
    if (!acc_on && job->dst_w == job->map_w * 2 && job->dst_h == job->map_h * 2) {
        const int span = right - left;
        for (int y = top; y < bottom; ++y) {
            const uint16_t *src = pixels + (size_t)(y - top) * width;
            uint32_t *d0 = (uint32_t *)(job->dst + (size_t)(y * 2) * job->dst_w + left * 2);
            uint32_t *d1 = (uint32_t *)((uint16_t *)d0 + job->dst_w);
            for (int x = 0; x < span; ++x) {
                const uint32_t color = bgr565_to_rgb565(src[x]);
                const uint32_t pair = color | (color << 16);
                d0[x] = pair;
                d1[x] = pair;
            }
        }
        return 1;
    }
    for (int sy = top; sy < bottom; ++sy) {
        int y0 = map_y[sy];
        int y1 = map_y[sy + 1];
        if (y1 <= y0) y1 = y0 + 1;
        for (int sx = left; sx < right; ++sx) {
            int x0 = map_x[sx];
            int x1 = map_x[sx + 1];
            if (x1 <= x0) x1 = x0 + 1;
            /* tjpgd's JD_FORMAT=1 output is BGR565 -- its converter stores the
               channels as B,G,R and the packer then reads them into the R,G,B
               fields (verified with solid-colour JPEGs). Everything else in this
               firmware, the panel included, is real RGB565. */
            const uint16_t packed = pixels[(sy - top) * width + sx - left];
            put_source_pixel(job->dst, job->dst_w, job->dst_h, x0, y0, x1, y1, (packed & 0x1F) << 3,
                             ((packed >> 5) & 0x3F) << 2, (packed >> 11) << 3);
        }
    }
    return 1;
}

/* average == false decodes the frame straight into dst: video passes false so its
   buffer is written directly and the module-level accumulator is left alone. */
bool jpeg_decode_span(FILE *fp, long end_pos, uint16_t *dst, int box_w, int box_h, int *out_w, int *out_h, bool average)
{
    uint8_t *pool = jpeg_pool();
    if (!pool || !fp || !dst) return false;
    const long start_pos = ftell(fp);
    jpeg_job_t job = {.fp = fp, .pos = start_pos >= 0 ? start_pos : 0, .end_pos = end_pos, .dst = dst};
    JDEC *decoder = jpeg_dec;
    memset(decoder, 0, sizeof(*decoder));
    JRESULT result = jd_prepare(decoder, jpeg_read, pool, 32 * 1024, &job);
    if (result != JDR_OK || decoder->width == 0 || decoder->height == 0) return false;
    /* Same source-size gate as BMP: map_x/map_y are sized to the (scaled) source,
       and a multi-megapixel header would still allocate before the scale loop. */
    if (decoder->width > MEDIA_SRC_MAX || decoder->height > MEDIA_SRC_MAX) return false;
    uint8_t scale = 0;
    /* 1/8 (scale == 3) is off limits: tjpgd skips the YCbCr->RGB conversion for
       that ratio (jd_mcu_output guards it with "not for 1/8 scaling") and packs
       its untouched work buffer instead, which comes out as garbage -- measured
       on the host with solid red/green/blue JPEGs: red decoded as green, green as
       cyan. 1/4 is still a 16x cut in decoded pixels, and JPEG is cheap here. */
    while (scale < 2 && ((decoder->width >> scale) > box_w * 2 || (decoder->height >> scale) > box_h * 2)) scale++;
    /* Full-frame tjpgd measured 58 ms here, past a 40 ms slot, and this chip has
       no JPEG hardware. Video frames that already fill the screen decode at 1/2
       and are pixel-doubled. Stills stay full resolution. */
    if (!average && scale == 0 && decoder->width >= box_w && decoder->height >= box_h &&
        decoder->width >= 2 && decoder->height >= 2)
        scale = 1;
    job.map_w = decoder->width >> scale;
    job.map_h = decoder->height >> scale;
    if (job.map_w < 1) job.map_w = 1;
    if (job.map_h < 1) job.map_h = 1;
    fit_box(job.map_w, job.map_h, box_w, box_h, &job.dst_w, &job.dst_h);
    const bool direct = !average && job.dst_w == job.map_w && job.dst_h == job.map_h;
    const bool doubled = !average && job.dst_w == job.map_w * 2 && job.dst_h == job.map_h * 2;
    if (direct || doubled) bgr_lut_init();
    if (!direct && !doubled && !map_build(job.map_w, job.map_h, job.dst_w, job.dst_h)) return false;
    decode_begin_fit(dst, job.dst_w, job.dst_h, average, !(direct || doubled));
    result = jd_decomp(decoder, jpeg_write, scale);
    if (job.abort || result != JDR_OK) return false;
    /* Only a frame that really accumulated is written from the sums. With
       average == false (video) the pixels are already in dst, and flushing here
       would stamp the previous still picture's sums, and its BGR channel swap,
       over the video frame. */
    if (acc_on) acc_flush(dst, job.dst_w, job.dst_h);
    *out_w = job.dst_w;
    *out_h = job.dst_h;
    return true;
}

/* pngle's draw callback fires once per pixel, so it cannot yield every N pixels:
   one media_idle_slice() with no audio playing is vTaskDelay(1) and, at
   FREERTOS_HZ=100, a full 10 ms. At one slice per 256 px a 320x240 PNG would
   sleep ~3 s (1080p ~80 s), while audio only needs a refill every ~26 ms and the
   I2S DMA ring absorbs that jitter. Gate the slice on elapsed time instead, and
   keep polling the cheap atomic yield request on every tick so a stop or view
   command still aborts within a few hundred pixels. */
#define PNG_SLICE_INTERVAL_US 20000

typedef struct {
    uint16_t *dst;
    int box_w;
    int box_h;
    int src_w;
    int src_h;
    int out_w;
    int out_h;
    int ticks;
    int64_t last_slice_us;
    /* File position/size, so both the feed loop and the per-pixel callback can
       report how far the decode has got without an ftell per pixel. */
    long done_bytes;
    long total_bytes;
    bool abort;
    bool done;
    bool nomem;
    bool oversized;
    bool interlaced;
} png_job_t;

static void png_init(pngle_t *pngle, uint32_t width, uint32_t height)
{
    png_job_t *job = pngle_get_user_data(pngle);
    job->src_w = (int)width;
    job->src_h = (int)height;
    /* Same source-size gate as BMP/JPEG: refuse before map_x/map_y allocate. */
    if (width < 1 || height < 1 || width > MEDIA_SRC_MAX || height > MEDIA_SRC_MAX) {
        job->oversized = true;
        job->abort = true;
        return;
    }
    fit_box(job->src_w, job->src_h, job->box_w, job->box_h, &job->out_w, &job->out_h);
    if (!map_build(job->src_w, job->src_h, job->out_w, job->out_h)) {
        /* Nothing to draw into: the decode fails below rather than running the
           whole inflate for a picture that cannot be resampled. */
        job->nomem = true;
        job->abort = true;
        return;
    }
    decode_begin_fit(job->dst, job->out_w, job->out_h, true, true);
    if (!job->interlaced && job->src_w >= job->out_w && job->src_h >= job->out_h) acc_row_begin();
}

/* pngle fires this after the IEND chunk's CRC verifies, so a truncated or corrupt
   file never reaches it. */
static void png_done(pngle_t *pngle)
{
    png_job_t *job = pngle_get_user_data(pngle);
    job->done = true;
}

static void png_draw(pngle_t *pngle, uint32_t x, uint32_t y, uint32_t w, uint32_t h, const uint8_t rgba[4])
{
    png_job_t *job = pngle_get_user_data(pngle);
    if ((++job->ticks & 255) == 0) {
        int64_t now = esp_timer_get_time();
        if (now - job->last_slice_us >= PNG_SLICE_INTERVAL_US) {
            job->last_slice_us = now;
            report_progress(job->done_bytes, job->total_bytes);
            media_idle_slice();
        }
        if (media_should_yield()) job->abort = true;
    }
    if (job->abort || job->src_w < 1 || job->src_h < 1 || rgba[3] < 128) return;
    if (acc_row_on) {
        /* Non-interlaced shrinking maps each source pixel to exactly one output
           cell. Avoid the general span/clipping path and its two end maps. */
        const int dy = map_y[y];
        if (acc_row_y != dy) {
            acc_row_flush();
            acc_row_y = dy;
            memset(acc_row, 0, sizeof(*acc_row));
        }
        const int dx = map_x[x];
        uint32_t *sum = &acc_row->rgb[dx * 3];
        sum[0] += rgba[0];
        sum[1] += rgba[1];
        sum[2] += rgba[2];
        if (acc_row->count[dx] != 0xFFFF) acc_row->count[dx]++;
        return;
    }
    uint32_t x1 = x + (w ? w : 1);
    uint32_t y1 = y + (h ? h : 1);
    int dx0 = map_x[x];
    int dx1 = map_x[x1];
    int dy0 = map_y[y];
    int dy1 = map_y[y1];
    if (dx1 <= dx0) dx1 = dx0 + 1;
    if (dy1 <= dy0) dy1 = dy0 + 1;
    put_source_pixel(job->dst, job->out_w, job->out_h, dx0, dy0, dx1, dy1, rgba[0], rgba[1], rgba[2]);
}

static bool decode_png(FILE *fp, long file_len, uint16_t *dst, int box_w, int box_h, int *out_w, int *out_h,
                       char *info, size_t info_len)
{
    /* pngle allocates its scanline while parsing IHDR, before png_init runs at
       IDAT. Validate the mandatory first chunk before handing it to pngle. Its
       normal parser still checks CRCs and rejects duplicate IHDR chunks. */
    static const uint8_t signature[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    static const uint8_t ihdr_header[8] = {0, 0, 0, 13, 'I', 'H', 'D', 'R'};
    uint8_t header[33];
    long start = ftell(fp);
    if (start < 0 || fread(header, 1, sizeof(header), fp) != sizeof(header)) {
        snprintf(info, info_len, "PNG truncated");
        return false;
    }
    if (memcmp(header, signature, sizeof(signature)) != 0 ||
        memcmp(header + 8, ihdr_header, sizeof(ihdr_header)) != 0) {
        snprintf(info, info_len, "PNG invalid header");
        return false;
    }
    uint32_t width = (uint32_t)header[16] << 24 | (uint32_t)header[17] << 16 |
                     (uint32_t)header[18] << 8 | header[19];
    uint32_t height = (uint32_t)header[20] << 24 | (uint32_t)header[21] << 16 |
                      (uint32_t)header[22] << 8 | header[23];
    if (width < 1 || height < 1 || width > MEDIA_SRC_MAX || height > MEDIA_SRC_MAX) {
        snprintf(info, info_len, "PNG too large");
        return false;
    }
    if (fseek(fp, start, SEEK_SET) != 0) {
        snprintf(info, info_len, "PNG cannot seek");
        return false;
    }
    pngle_t *pngle = pngle_new();
    if (!pngle) {
        snprintf(info, info_len, "No memory");
        return false;
    }
    png_job_t job = {.dst = dst, .box_w = box_w, .box_h = box_h, .total_bytes = file_len,
                     .interlaced = header[28] != 0};
    pngle_set_user_data(pngle, &job);
    pngle_set_init_callback(pngle, png_init);
    pngle_set_draw_callback(pngle, png_draw);
    pngle_set_done_callback(pngle, png_done);
    uint8_t buffer[4096];
    int remain = 0;
    bool ok = true;
    while (!job.abort) {
        int read = (int)fread(buffer + remain, 1, sizeof(buffer) - (size_t)remain, fp);
        if (read < 0) read = 0;
        if (read == 0 && remain == 0) break;
        int fed = pngle_feed(pngle, buffer, (size_t)(remain + read));
        if (fed < 0) {
            ok = false;
            break;
        }
        job.done_bytes += read;
        remain = remain + read - fed;
        if (remain > 0 && fed > 0) memmove(buffer, buffer + fed, (size_t)remain);
        if (fed == 0 && remain + read >= (int)sizeof(buffer)) {
            ok = false;
            break;
        }
        if (read == 0 && fed == 0) break;
        int64_t now = esp_timer_get_time();
        if (now - job.last_slice_us >= PNG_SLICE_INTERVAL_US) {
            job.last_slice_us = now;
            report_progress(job.done_bytes, job.total_bytes);
            media_idle_slice();
        }
        if (media_should_yield()) job.abort = true;
    }
    if (job.abort) ok = false;
    if (ok && job.done && job.out_w > 0) {
        *out_w = job.out_w;
        *out_h = job.out_h;
        snprintf(info, info_len, "PNG %dx%d", job.src_w, job.src_h);
    } else if (job.oversized) {
        snprintf(info, info_len, "PNG too large");
    } else if (job.nomem) {
        snprintf(info, info_len, "No memory");
    } else if (!ok) {
        /* pngle's own reason is the only thing the user can act on: a CRC
           mismatch means the copy on the card is damaged, "Insufficient memory"
           points at the decoder, and both were previously reported as the
           unhelpful "Cannot decode". */
        snprintf(info, info_len, "PNG: %s", pngle_error(pngle));
    } else {
        /* EOF without the IEND chunk: a truncated file, not a decode error. */
        snprintf(info, info_len, "PNG truncated");
    }
    pngle_destroy(pngle);
    /* EOF alone only means the feed loop ran out of file. Require the IEND chunk
       the done callback saw, so a truncated PNG that got past IHDR fails. */
    return ok && job.done && job.out_w > 0;
}

static bool decode_bmp(FILE *fp, uint16_t *dst, int box_w, int box_h, int *out_w, int *out_h, char *info, size_t info_len)
{
    uint8_t header[54];
    if (fread(header, 1, 54, fp) != 54 || header[0] != 'B' || header[1] != 'M') return false;
    uint32_t pixel_off = (uint32_t)header[10] | ((uint32_t)header[11] << 8) | ((uint32_t)header[12] << 16) | ((uint32_t)header[13] << 24);
    int32_t width = (int32_t)((uint32_t)header[18] | ((uint32_t)header[19] << 8) | ((uint32_t)header[20] << 16) | ((uint32_t)header[21] << 24));
    int32_t height = (int32_t)((uint32_t)header[22] | ((uint32_t)header[23] << 8) | ((uint32_t)header[24] << 16) | ((uint32_t)header[25] << 24));
    uint16_t bits = (uint16_t)(header[28] | (header[29] << 8));
    uint32_t compression = (uint32_t)header[30] | ((uint32_t)header[31] << 8) | ((uint32_t)header[32] << 16) | ((uint32_t)header[33] << 24);
    bool bottom_up = height > 0;
    if (height == INT32_MIN) return false; /* -INT32_MIN is signed-overflow UB */
    if (height < 0) height = -height;
    if (width < 1 || height < 1 || width > MEDIA_SRC_MAX || height > MEDIA_SRC_MAX || compression != 0) return false;
    if (bits != 16 && bits != 24 && bits != 32) return false;
    /* The pixel-offset field is a free-running uint32 from the file. The seek target
       is computed in 64 bits and checked against the real file length and LONG_MAX
       before the long cast, so a huge offset cannot overflow the signed addition. */
    if (fseek(fp, 0, SEEK_END) != 0) return false;
    long file_len = ftell(fp);
    if (file_len < 0) return false;
    int dst_w = 0, dst_h = 0;
    fit_box(width, height, box_w, box_h, &dst_w, &dst_h);
    decode_begin_fit(dst, dst_w, dst_h, true, true);
    int row_bytes = ((width * bits + 31) / 32) * 4;
    uint8_t *row = heap_caps_malloc((size_t)row_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!row) return false;
    for (int y = 0; y < dst_h; ++y) {
        if ((y & 7) == 0) {
            report_progress(y, dst_h);
            media_idle_slice();
            if (media_should_yield()) {
                heap_caps_free(row);
                return false;
            }
        }
        int source_y = y * height / dst_h;
        if (bottom_up) source_y = height - 1 - source_y;
        int64_t off = (int64_t)pixel_off + (int64_t)source_y * row_bytes;
        if (off > (int64_t)file_len || off > (int64_t)LONG_MAX) {
            heap_caps_free(row);
            return false;
        }
        if (fseek(fp, (long)off, SEEK_SET) != 0 ||
            fread(row, 1, (size_t)row_bytes, fp) != (size_t)row_bytes) {
            heap_caps_free(row);
            return false;
        }
        for (int x = 0; x < dst_w; ++x) {
            /* BMP picks one source row and column per output pixel rather than
               averaging a block; it still goes through the accumulator so the
               destination is finalised (and dithered) in one place. */
            int source_x = x * width / dst_w;
            int r = 0, g = 0, b = 0;
            if (bits == 24) {
                const uint8_t *p = row + source_x * 3;
                r = p[2];
                g = p[1];
                b = p[0];
            } else if (bits == 32) {
                const uint8_t *p = row + source_x * 4;
                r = p[2];
                g = p[1];
                b = p[0];
            } else {
                /* BI_RGB 16bpp is RGB555, not the native RGB565 layout: expand the
                   5:5:5 fields back to 8 bits per channel. */
                uint16_t packed = (uint16_t)(row[source_x * 2] | (row[source_x * 2 + 1] << 8));
                r = (int)(((packed >> 10) & 31) * 255U / 31U);
                g = (int)(((packed >> 5) & 31) * 255U / 31U);
                b = (int)((packed & 31) * 255U / 31U);
            }
            put_source_pixel(dst, dst_w, dst_h, x, y, x + 1, y + 1, r, g, b);
        }
    }
    heap_caps_free(row);
    *out_w = dst_w;
    *out_h = dst_h;
    snprintf(info, info_len, "BMP %ldx%ld", (long)width, (long)height);
    return true;
}

bool image_decode_file(const char *path, uint16_t *dst, int box_w, int box_h, int *out_w, int *out_h,
                       char *info, size_t info_len)
{
    const char *dot = strrchr(path, '.');
    const char *ext = dot ? dot + 1 : "";
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        snprintf(info, info_len, "Cannot open");
        return false;
    }
    static EXT_RAM_BSS_ATTR char s_pic_io_buf[16 * 1024];
    (void)setvbuf(fp, s_pic_io_buf, _IOFBF, sizeof(s_pic_io_buf));
    /* Needed for the progress percentage, and worth logging on failure: a file
       that is far shorter than the copy on the PC is why "the gallery cannot
       read it" in the first place. */
    long file_len = 0;
    if (fseek(fp, 0, SEEK_END) == 0) file_len = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    last_progress_us = 0;
    /* Sized for the requested box (the fitted picture is never larger), reused
       across decodes, and simply skipped if PSRAM will not give it to us. Still
       pictures ask for averaging; a frame whose allocation failed drops to
       direct sampling instead of running into buffers that cannot hold it. */
    bool average = true;
    if (!acc_alloc(box_w, box_h)) {
        ESP_LOGW(TAG, "downscale accumulator unavailable; sampling without averaging");
        average = false;
    }
    int64_t started = esp_timer_get_time();
    bool ok = false;
    if (same_ext(ext, "png")) ok = decode_png(fp, file_len, dst, box_w, box_h, out_w, out_h, info, info_len);
    else if (same_ext(ext, "jpg") || same_ext(ext, "jpeg")) {
        ok = file_len > 0 && jpeg_decode_span(fp, file_len, dst, box_w, box_h, out_w, out_h, average);
        if (ok) snprintf(info, info_len, "JPEG %dx%d", *out_w, *out_h);
        else snprintf(info, info_len, "JPEG decode failed");
    } else if (same_ext(ext, "bmp")) ok = decode_bmp(fp, dst, box_w, box_h, out_w, out_h, info, info_len);
    else snprintf(info, info_len, "Unsupported picture");
    /* PNG and BMP only accumulate; the destination is written here, once, from
       the finished sums. JPEG already flushes inside jpeg_decode_span(). The condition is this
       frame's accumulator state: a failed re-allocation leaves acc_rgb
       non-NULL, and the previous picture's sums must not land on this one. */
    if (ok && acc_on && !same_ext(ext, "jpg") && !same_ext(ext, "jpeg")) acc_flush(dst, *out_w, *out_h);
    if (!ok && info[0] == 0) snprintf(info, info_len, "Cannot decode");
    fclose(fp);
    int elapsed_ms = (int)((esp_timer_get_time() - started) / 1000);
    if (!ok) {
        /* The reason travels with the file name: without it "Picture decode
           failed" cannot tell an unsupported file from a damaged one from a
           decode that a button press interrupted. */
        ESP_LOGW(TAG, "Picture decode failed: %s (%s, %ld bytes, %d ms)", path, info, file_len, elapsed_ms);
    } else {
        ESP_LOGI(TAG, "Picture %s: %s -> %dx%d, %ld bytes, %d ms", path, info, *out_w, *out_h, file_len, elapsed_ms);
    }
    return ok;
}

void image_release_resources(void)
{
    heap_caps_free(acc_rgb); acc_rgb = NULL;
    heap_caps_free(acc_cnt); acc_cnt = NULL;
    heap_caps_free(acc_row); acc_row = NULL;
    heap_caps_free(map_x); map_x = NULL;
    heap_caps_free(map_y); map_y = NULL;
    heap_caps_free(pool); pool = NULL;
    heap_caps_free(jpeg_dec); jpeg_dec = NULL;
    acc_cap_w = acc_cap_h = acc_w = acc_h = 0;
    map_x_cap = map_y_cap = 0;
    acc_on = acc_row_on = false;
    acc_row_y = -1;
}
