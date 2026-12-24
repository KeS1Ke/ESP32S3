#include "media_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "title_font8x16.h"
#include "media.h"

#define TITLE_BG (uint16_t)(((0x0C & 0xF8) << 8) | ((0x17 & 0xFC) << 3) | (0x29 >> 3))
/* Audio marquee ink. Distinct from TITLE_BG so the UI can extract an A8 mask. */
#define TITLE_AUDIO_INK ((uint16_t)0)

/* GBK fallback fonts on SD (read-only). Audio titles resolve Japanese glyphs
   first from the embedded Shinonome JP16 table below, then fall back to SD GBK. */
#define GBK_FONT_PATH "/sdcard/SYSTEM/FONT/GBK16.FON"
#define UNIGBK_FONT_PATH "/sdcard/SYSTEM/FONT/UNIGBK.BIN"

/* Entry-point clamp mirroring media.c's buffers (not exported in media_internal.h). */
#define TITLE_MAX_W MEDIA_MAX_W
/* A FAT long filename is at most 239 bytes; cap cells so malformed input stays bounded. */
#define TITLE_CELL_MAX 256

/* Repo Shinonome JP16 font embedded in flash. */
extern const uint8_t _binary_jp16_bin_start[];
extern const uint8_t _binary_jp16_bin_end[];

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* ---- Embedded JP16 font table ---------------------------------------------
   Binary layout:
     [0..3]   "JP16" magic
     [8..9]   uint16 trails (Shift-JIS pair stride, 1..188)
     [10..13] uint32 sjis_count (uint16 entries starting at offset 18)
     [14..17] uint32 glyph_count
     [cursor] sorted uint32 Unicode codepoints (4-byte aligned after sjis table)
     [bits]   glyph_count * 32 bytes (16x16 row-major, MSB-left) */
typedef struct {
    const uint32_t *codes;
    const uint8_t *bits;
    uint32_t count;
    int state; /* 0 = uninitialized, 1 = valid, -1 = rejected */
} jp16_table_t;

static jp16_table_t title_jp;

static void title_jp_init(void)
{
    if (title_jp.state != 0) return;
    const uint8_t *buf = _binary_jp16_bin_start;
    const size_t size = (size_t)(_binary_jp16_bin_end - _binary_jp16_bin_start);
    const uint16_t trails = size >= 18 ? rd16(buf + 8) : 0;
    const uint32_t sjis_count = size >= 18 ? rd32(buf + 10) : 0;
    const uint32_t glyphs = size >= 18 ? rd32(buf + 14) : 0;
    bool ok = size >= 18 && memcmp(buf, "JP16", 4) == 0 && trails >= 1u && trails <= 188u &&
              sjis_count <= (size - 18u) / 2u && sjis_count <= 60u * 188u;
    size_t cursor = 0;
    if (ok) {
        cursor = (18u + (size_t)sjis_count * 2u + 3u) & ~(size_t)3u;
        ok = cursor <= size && glyphs >= 1u && glyphs <= (size - cursor) / 36u;
    }
    if (!ok) {
        title_jp.state = -1;
        ESP_LOGE("s3media_font", "embedded JP16 rejected");
        return;
    }
    title_jp.codes = (const uint32_t *)(buf + cursor);
    title_jp.bits = buf + cursor + (size_t)glyphs * 4u;
    title_jp.count = glyphs;
    title_jp.state = 1;
    ESP_LOGI("s3media_font", "embedded JP16 %u glyphs", (unsigned)glyphs);
}

static const uint8_t *title_jp_glyph(uint32_t code)
{
    title_jp_init();
    if (title_jp.state != 1) return NULL;
    uint32_t lo = 0, hi = title_jp.count;
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2u;
        const uint32_t got = title_jp.codes[mid];
        if (got == code) return title_jp.bits + (size_t)mid * 32u;
        if (got < code) lo = mid + 1u;
        else hi = mid;
    }
    return NULL;
}

/* JP16 carries fullwidth voiced marks but not the halfwidth ones, so map
   halfwidth katakana voiced marks instead of falling back to '?'. */
static uint32_t jp_alias(uint32_t code)
{
    if (code == 0xFF9E) return 0x309B;
    if (code == 0xFF9F) return 0x309C;
    return code;
}

/* ---- SD-backed GBK fallback font ------------------------------------------ */
static FILE *gbk_font;
static FILE *unicode_map;
static uint8_t *unicode_map_cache;
/* Pairs in the Unicode -> GBK half of UNIGBK.BIN; 0 until the table opens. */
static long gbk_pairs;
/* ensure_fonts() runs per uncached non-JP glyph, so missing fonts are logged once
   and fopen() retries are throttled to a 2 s backoff. */
static bool gbk_missing_logged;
static bool unigbk_missing_logged;
static int64_t gbk_fail_us;
static int64_t unigbk_fail_us;

/* GBK16.FON stores 190 low-byte columns per high-byte row (high: 0x81..0xFE,
   low: 0x40..0x7E and 0x80..0xFE, skipping 0x7F), 32 bytes per 16x16 glyph. */
static int gbk_offset(uint8_t high, uint8_t low)
{
    if (high < 0x81 || low < 0x40 || low == 0x7F || low == 0xFF) return -1;
    const unsigned column = low < 0x7F ? (unsigned)(low - 0x40) : (unsigned)(low - 0x41);
    const unsigned row = (unsigned)(high - 0x81);
    return (int)((190U * row + column) * 32U);
}

static void ensure_fonts(void)
{
    /* Wait until SD is mounted so boot titles prepared before mount do not log
       spurious missing-font errors or arm the 2 s backoff. */
    if (!media_sd_ready()) return;
    const int64_t now = esp_timer_get_time();
    if (!gbk_font && (!gbk_fail_us || now - gbk_fail_us >= 2000000)) {
        gbk_font = fopen(GBK_FONT_PATH, "rb");
        if (gbk_font) {
            gbk_fail_us = 0;
        } else {
            gbk_fail_us = now;
            if (!gbk_missing_logged) {
                gbk_missing_logged = true;
                ESP_LOGE("s3media_font", "%s missing: CJK glyphs absent from JP16 fall back to '?'", GBK_FONT_PATH);
            }
        }
    }
    if (!gbk_font || unicode_map || unicode_map_cache) return;
    if (unigbk_fail_us && now - unigbk_fail_us < 2000000) return;
    unicode_map = fopen(UNIGBK_FONT_PATH, "rb");
    if (!unicode_map) {
        unigbk_fail_us = now;
        if (!unigbk_missing_logged) {
            unigbk_missing_logged = true;
            ESP_LOGE("s3media_font", "%s missing: no Unicode to GBK mapping, fallback CJK draws '?'",
                     UNIGBK_FONT_PATH);
        }
        return;
    }
    unigbk_fail_us = 0;
    /* UNIGBK.BIN is FatFS cc936.c's table dump: the first half maps Unicode to
       GBK as 4-byte {unicode, gbk} pairs sorted by Unicode, the second half is
       the reverse map. Only the forward half is used here (size / 8 records). */
    long size = -1;
    if (fseek(unicode_map, 0, SEEK_END) == 0) size = ftell(unicode_map);
    if (size < 8 || size > 65536L * 8 || (size % 8) != 0) {
        fclose(unicode_map);
        unicode_map = NULL;
        unigbk_fail_us = now;
        return;
    }
    gbk_pairs = size / 8;
    const size_t bytes = (size_t)size / 2;
    uint8_t *cache = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (cache && fseek(unicode_map, 0, SEEK_SET) == 0 && fread(cache, 1, bytes, unicode_map) == bytes) {
        unicode_map_cache = cache;
        fclose(unicode_map);
        unicode_map = NULL;
    } else {
        /* File-backed lookup remains available on fragmented PSRAM. */
        heap_caps_free(cache);
    }
}

/* Binary search the sorted {unicode, gbk} forward table. */
static bool unicode_to_gbk(uint32_t code, uint8_t *high, uint8_t *low)
{
    if ((!unicode_map && !unicode_map_cache) || gbk_pairs <= 0 || code < 128 || code > 0xFFFF) return false;
    long lo = 0;
    long hi = gbk_pairs - 1;
    uint8_t read_entry[4];
    while (lo <= hi) {
        const long mid = lo + (hi - lo) / 2;
        const uint8_t *entry;
        if (unicode_map_cache) {
            entry = unicode_map_cache + mid * 4;
        } else {
            if (fseek(unicode_map, mid * 4, SEEK_SET) != 0 ||
                fread(read_entry, 1, sizeof(read_entry), unicode_map) != sizeof(read_entry)) return false;
            entry = read_entry;
        }
        const uint16_t uni = rd16(entry);
        if (uni == code) {
            const uint16_t gbk = rd16(entry + 2);
            if (gbk < 0x8140) return false;
            *high = (uint8_t)(gbk >> 8);
            *low = (uint8_t)(gbk & 0xFF);
            return true;
        }
        if (uni < code) lo = mid + 1;
        else hi = mid - 1;
    }
    return false;
}

static bool gbk_read(uint8_t high, uint8_t low, uint8_t *glyph)
{
    const int offset = gbk_offset(high, low);
    if (offset < 0 || !gbk_font) return false;
    if (fseek(gbk_font, offset, SEEK_SET) != 0) return false;
    return fread(glyph, 1, 32, gbk_font) == 32;
}

/* Transpose GBK16.FON column-major 16x16 bitmap (2 bytes per column, top=MSB)
   into row-major 16x16 bitmap (2 bytes per row, left=MSB) used by draw_glyph(). */
static void gbk_columns_to_rows(const uint8_t *src, uint8_t *dst)
{
    memset(dst, 0, 32);
    for (int col = 0; col < 16; ++col) {
        for (int row = 0; row < 16; ++row) {
            if (src[2 * col + row / 8] & (0x80u >> (row % 8))) {
                dst[2 * row + col / 8] |= (uint8_t)(0x80u >> (col % 8));
            }
        }
    }
}

/* ---- UTF-8 & raster helpers ----------------------------------------------- */
static bool decode_utf8(const uint8_t **cursor, const uint8_t *end, uint32_t *code)
{
    if (*cursor >= end) return false;
    const uint8_t *p = *cursor;
    const uint8_t lead = *p;
    if (lead < 0x80) {
        *code = lead;
        *cursor = p + 1;
        return true;
    }
    const int need = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : lead >= 0xC0 ? 2 : 0;
    if (!need || (size_t)(end - p) < (size_t)need) return false;
    uint32_t value = lead & (need == 2 ? 0x1F : need == 3 ? 0x0F : 0x07);
    for (int i = 1; i < need; ++i) {
        if ((p[i] & 0xC0) != 0x80) return false;
        value = (value << 6) | (p[i] & 0x3F);
    }
    *code = value;
    *cursor = p + need;
    return true;
}

/* FatFS file names use UTF-8; replace malformed bytes with '?' so the rest stays visible. */
static uint32_t title_next(const uint8_t **cursor, const uint8_t *end)
{
    uint32_t code;
    if (decode_utf8(cursor, end, &code)) return code;
    ++*cursor;
    return '?';
}

/* A glyph is 16 rows, MSB-left. Clip its rectangle once before drawing. */
static void draw_glyph(uint16_t *dst, int width, int height, int x, int y,
                       const uint8_t *glyph, int glyph_width, uint16_t color)
{
    const int left = x < 0 ? -x : 0;
    const int top = y < 0 ? -y : 0;
    const int right = width - x < glyph_width ? width - x : glyph_width;
    const int bottom = height - y < 16 ? height - y : 16;
    if (left >= right || top >= bottom) return;
    const int stride = glyph_width / 8;
    for (int row = top; row < bottom; ++row) {
        const uint8_t *bits = glyph + row * stride;
        uint16_t *out = dst + (y + row) * width + (x + left);
        for (int col = left; col < right; ++col) {
            if (bits[col / 8] & (0x80u >> (col % 8))) out[col - left] = color;
        }
    }
}

static int bitmap_ink_columns(const uint8_t *glyph)
{
    int max_col = -1;
    for (int row = 0; row < 16; ++row) {
        const uint16_t bits = (uint16_t)((glyph[row * 2] << 8) | glyph[row * 2 + 1]);
        for (int col = 15; col > max_col; --col) {
            if (bits & (uint16_t)(0x8000u >> col)) {
                max_col = col;
                break;
            }
        }
    }
    return max_col + 1;
}

/* Half-width katakana (U+FF61..U+FF9F) is nominally 8 px wide; other CJK glyphs are 16 px. */
static int nominal_cjk_width(uint32_t code)
{
    if (code >= 0xFF61u && code <= 0xFF9Fu) return 8;
    return 16;
}

/* ---- Scrolling Audio title line -------------------------------------------
   A name is pre-decoded once into one cell per code point, then rendered a
   viewport at a time at horizontal offset >= 0. Repaints never touch the SD card. */
enum { TITLE_CELL_ASCII, TITLE_CELL_BITS };

typedef struct {
    /* 8 px for ASCII, fallback '?', and halfwidth kana whose ink fits; 16 px otherwise. */
    uint16_t advance;
    uint8_t kind;
    /* ASCII stores 16 row bytes (8x16, MSB-left); BITS stores 32 bytes (16x16, MSB-left). */
    uint8_t bits[32];
} title_cell_t;

struct title_line {
    int count;
    int width;
    title_cell_t cells[];
};

title_line_t *text_title_prepare(const char *utf8)
{
    if (!utf8 || !utf8[0]) return NULL;
    const uint8_t *cursor = (const uint8_t *)utf8;
    const uint8_t *end = cursor + strlen(utf8);

    /* Count cells first so the allocation matches this name without touching SD. */
    int count = 0;
    for (const uint8_t *walk = cursor; walk < end && count < TITLE_CELL_MAX;) {
        const uint32_t code = title_next(&walk, end);
        if (code != 0xFEFF) ++count;
    }
    if (count <= 0) return NULL;

    title_line_t *line = heap_caps_malloc(sizeof(*line) + (size_t)count * sizeof(title_cell_t),
                                          MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!line) return NULL;
    line->count = 0;
    line->width = 0;

    while (cursor < end && line->count < count) {
        const uint32_t code = title_next(&cursor, end);
        if (code == 0xFEFF) continue;
        title_cell_t *cell = &line->cells[line->count];
        memset(cell, 0, sizeof(*cell));
        if (code < 128) {
            cell->kind = TITLE_CELL_ASCII;
            cell->advance = 8;
            memcpy(cell->bits, title_font8x16[code], 16);
            line->width += cell->advance;
            ++line->count;
            continue;
        }
        uint8_t glyph[32] = {0};
        bool got = false;
        const uint8_t *jp = title_jp_glyph(jp_alias(code));
        if (jp) {
            memcpy(glyph, jp, 32);
            got = true;
        } else {
            uint8_t raw[32];
            uint8_t high = 0, low = 0;
            ensure_fonts();
            if (unicode_to_gbk(code, &high, &low) && gbk_read(high, low, raw)) {
                gbk_columns_to_rows(raw, glyph);
                got = true;
            }
        }
        if (got) {
            cell->kind = TITLE_CELL_BITS;
            memcpy(cell->bits, glyph, 32);
            /* Keep 16 px advance if a halfwidth glyph's ink extends past column 7. */
            const int nominal = nominal_cjk_width(code);
            const int ink = bitmap_ink_columns(glyph);
            cell->advance = (uint16_t)(ink > nominal ? 16 : nominal);
        } else {
            cell->kind = TITLE_CELL_ASCII;
            cell->advance = 8;
            memcpy(cell->bits, title_font8x16['?'], 16);
        }
        line->width += cell->advance;
        ++line->count;
    }
    if (line->count <= 0) {
        heap_caps_free(line);
        return NULL;
    }
    return line;
}

void text_title_free(title_line_t *line)
{
    if (line) heap_caps_free(line);
}

int text_title_width(const title_line_t *line) { return line ? line->width : 0; }

void text_title_render(const title_line_t *line, uint16_t *dst, int width, int height, int offset)
{
    if (!dst || width < 1 || height < 1) return;
    if (width > TITLE_MAX_W) width = TITLE_MAX_W;
    if (height > TEXT_TITLE_LINE_H) height = TEXT_TITLE_LINE_H;
    for (int i = 0; i < width * height; ++i) dst[i] = TITLE_BG;
    if (!line) return;
    if (offset < 0) offset = 0;
    /* Skip cells left of the viewport; cells straddling either edge are clipped in draw_glyph(). */
    int pen = -offset;
    for (int i = 0; i < line->count; ++i) {
        const title_cell_t *cell = &line->cells[i];
        if (pen >= width) break;
        if (pen + (int)cell->advance > 0) {
            draw_glyph(dst, width, height, pen, 0, cell->bits,
                       cell->kind == TITLE_CELL_ASCII ? 8 : 16, TITLE_AUDIO_INK);
        }
        pen += (int)cell->advance;
    }
}

/* Media task only. Prepared audio title lines own their glyph copies. */
void text_release_resources(void)
{
    if (gbk_font) fclose(gbk_font);
    if (unicode_map) fclose(unicode_map);
    heap_caps_free(unicode_map_cache);
    unicode_map_cache = NULL;
    gbk_font = unicode_map = NULL;
    gbk_pairs = 0;
    gbk_fail_us = unigbk_fail_us = 0;
    gbk_missing_logged = unigbk_missing_logged = false;
}
