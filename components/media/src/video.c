#include "media_internal.h"
#include "esp_attr.h"

#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "s3media_video";

/* Depth caps for the two self-recursive walks below. The recursion follows nesting the
   file declares, so without a cap a hand-made AVI decides how deep it goes and each
   level costs a frame on a 32 KB stack. One nested LIST is legitimate in both walks
   ("movi" holds "rec " groups, "hdrl" holds one "strl" per stream), so the caps leave
   room past that and nothing produced by a real muxer comes near either limit. */
#define MOVI_MAX_DEPTH 2
#define HDRL_MAX_DEPTH 4

/* Bounds for the per-frame interval. 1000 us is 1000 fps, already far beyond any real
   capture; 200000 us is 5 fps, below which playback is indistinguishable from a stall. */
#define US_FRAME_MIN 1000
#define US_FRAME_MAX 200000

/* Lookahead only: how early a wait may end so a JPEG can start. It is not the
   skip threshold. Requiring the software ring to hold decode+10 ms before every
   frame (59 ms decode -> 69 ms) skipped 5004 of 6574 frames on device; fill_ms
   does not include the I2S DMA ring (~93 ms). */
#define VIDEO_AUDIO_MAX_RESERVE_MS 150
#define VIDEO_AUDIO_MARGIN_MS 10
#define VIDEO_AUDIO_IN_FLIGHT_MS 100
/* Skip a JPEG only when the software ring itself is about to run out. */
#define VIDEO_AUDIO_FLOOR_MS 20

/* Per-file playback clock and cumulative counters passed across recursive
   LIST rec walks so frame totals, consecutive-reject limits, and end status
   stay coherent across interleaved AVI 1.0 groups with no file-scope counters. */
typedef struct {
    int64_t origin;
    int64_t frames;
    int64_t decode_us;
    int shown;
    int rejected;
    int dropped;
    int drop_audio;
    int drop_late;
    int drop_busy;
    int decode_n;
    int64_t decode_total_us;
    bool abort;
} video_playback_t;

typedef struct {
    int us_frame;
    uint32_t compression;
    int aud_format;
    int aud_channels;
    int aud_hz;
    int aud_bits;
} avi_info_t;

static bool read_full(FILE *fp, void *buffer, size_t length)
{
    return fread(buffer, 1, length, fp) == length;
}

static uint32_t read_u32(FILE *fp)
{
    uint8_t bytes[4];
    if (!read_full(fp, bytes, 4)) return 0;
    return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) | ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

/* Where the next chunk starts, or false if the declared size is unusable. Chunk sizes
   come straight from the file and are not to be trusted: one that overshoots the
   enclosing LIST would let the header parser below read stream-format fields from
   outside it, and the span is computed in 64 bits so a 0xFFFFFFFF (whose
   "size + (size & 1)" is zero in 32-bit arithmetic) cannot yield a wrapped offset.

   The bound allows one byte of slack past `end` so the pad byte after an odd-sized
   final chunk still fits. audio_dec.c's wav_open() bounds the same span with no slack,
   because a WAV chunk has to sit inside the RIFF payload it declares. Keep the two in
   step deliberately: unifying them would either reject padded AVI tails or let a WAV
   chunk escape its container. */
static bool chunk_next(FILE *fp, long end, uint32_t size, long *next)
{
    const long body = ftell(fp); /* first payload byte of the chunk just read */
    if (body < 0 || body > end) return false;
    const int64_t span = (int64_t)size + (int64_t)(size & 1);
    if (span - 1 > (int64_t)(end - body)) return false;
    *next = body + (long)span;
    return true;
}

static void play_movi(FILE *fp, long end, avi_info_t *info, video_target_t *target, int depth,
                      video_playback_t *pb)
{
    mp3_stream_t *mp3 = NULL;
    if (info->aud_format == 0x0055) mp3 = mp3_stream_video();
    /* Reset only when entering the top-level walk: AVI 1.0 allows one LIST rec
       per timestamp, and resetting on every level would flush the video's MP3
       decoder and the resampler mid-stream, clicking and dropping buffered audio.
       The speaker changes hands here, so whatever the music still had queued for
       the DAC is dropped: it belongs to a stream that is no longer playing. */
    if (depth == 0) {
        if (mp3) mp3_stream_reset(mp3);
        if (!audio_hw_flush_output()) {
            pb->abort = true;
            snprintf(target->info, target->info_len, "Audio reset timeout");
            return;
        }
        audio_hw_reset_stream();
        audio_hw_set_active(true);
    }
    while (!pb->abort && ftell(fp) + 8 <= end && media_video_wait_pause(target, &pb->origin)) {
        char id[4];
        if (!read_full(fp, id, 4)) break;
        uint32_t size = read_u32(fp);
        long next;
        if (!chunk_next(fp, end, size, &next)) break;
        if (memcmp(id, "LIST", 4) == 0) {
            char type[4];
            if (read_full(fp, type, 4) && memcmp(type, "rec ", 4) == 0 && depth < MOVI_MAX_DEPTH) {
                play_movi(fp, next, info, target, depth + 1, pb);
            }
            /* Past the cap the group is skipped, not abandoned: falling through to the
               fseek below walks on from `next`, so the rest of this LIST still plays. */
        } else if (id[2] == 'd' && (id[3] == 'c' || id[3] == 'b')) {
            uint8_t magic[2] = {0};
            long start = ftell(fp);
            read_full(fp, magic, 2);
            fseek(fp, start, SEEK_SET);
            bool jpeg = magic[0] == 0xFF && magic[1] == 0xD8;
            bool mjpg = info->compression == 0x47504A4D || info->compression == 0;
            if (jpeg || (mjpg && magic[0] == 0xFF)) {
                const int interval = info->us_frame;
                const int64_t slot = pb->frames++ * interval;
                uint32_t reserve_ms = (uint32_t)((pb->decode_us + 999) / 1000) + VIDEO_AUDIO_MARGIN_MS;
                if (reserve_ms > VIDEO_AUDIO_MAX_RESERVE_MS) reserve_ms = VIDEO_AUDIO_MAX_RESERVE_MS;
                const int64_t lookahead_us = (reserve_ms + VIDEO_AUDIO_IN_FLIGHT_MS) * 1000LL;
                /* Catch-up may skip waits to reach the following audio chunk, but
                   never scan an entire missing/short soundtrack at full speed. */
                while (media_video_wait_pause(target, &pb->origin) &&
                       esp_timer_get_time() + lookahead_us < pb->origin + slot) {
                    vTaskDelay(1);
                }
                if (__atomic_load_n(target->stop, __ATOMIC_ACQUIRE)) break;
                int back = 1 - __atomic_load_n(target->front, __ATOMIC_ACQUIRE);
                int serial = __atomic_load_n(&target->buf_serial[back], __ATOMIC_ACQUIRE);
                /* Protect the displayed buffer and the speaker; obsolete frames
                   consume their timestamp without spending more time decoding. */
                const bool audio_short =
                    info->aud_channels > 0 && audio_out_fill_ms() < VIDEO_AUDIO_FLOOR_MS;
                const bool late = esp_timer_get_time() >= pb->origin + slot + interval;
                const bool busy = serial >= 0 && serial == __atomic_load_n(target->bound, __ATOMIC_ACQUIRE);
                if (audio_short || late || busy) {
                    if (audio_short) ++pb->drop_audio;
                    else if (late) ++pb->drop_late;
                    else ++pb->drop_busy;
                    ++pb->dropped;
                } else {
                    int box_w = __atomic_load_n(target->box_w, __ATOMIC_ACQUIRE);
                    int box_h = __atomic_load_n(target->box_h, __ATOMIC_ACQUIRE);
                    int out_w = 0, out_h = 0;
                    /* average == false: the frame is sampled straight into the display
                       buffer. Accumulating would mean zeroing and then summing a ~1 MB
                       buffer for every one of these frames, which the video's frame
                       interval cannot absorb, and it is also what used to leave the
                       previous still picture's sums on screen. */
                    const int64_t decode_d0 = esp_timer_get_time();
                    bool decoded = jpeg_decode_span(fp, start + (long)size, target->bufs[back], box_w, box_h, &out_w, &out_h, false);
                    /* React immediately to a slow frame, then decay the reserve
                       gradually so a cheap frame does not erase the safety margin. */
                    const int decode_dt = (int)(esp_timer_get_time() - decode_d0);
                    pb->decode_total_us += decode_dt;
                    ++pb->decode_n;
                    pb->decode_us = decode_dt > pb->decode_us ? decode_dt :
                                    (pb->decode_us * 7 + decode_dt) / 8;
                    if (__atomic_load_n(target->stop, __ATOMIC_ACQUIRE)) break;
                    if (decoded) {
                        target->publish(back, out_w, out_h);
                        ++pb->shown;
                        /* Both failure branches below share this counter; a frame that
                           reached the buffer clears it, so only consecutive undecodable
                           frames stop the video (as documented). */
                        pb->rejected = 0;
                        snprintf(target->info, target->info_len, "MJPEG %d frames", pb->shown);
                        target->publish_status();
                    } else if (++pb->rejected > 4) {
                        snprintf(target->info, target->info_len, "Cannot decode video");
                        pb->abort = true;
                        break;
                    }
                }
                /* Do not sleep while the next audio chunk is needed. Re-evaluate
                   the deadline after pause shifts the shared clock, including rec
                   groups. One tick also yields on configurations below 1 kHz. */
                while (media_video_wait_pause(target, &pb->origin) &&
                       esp_timer_get_time() < pb->origin + pb->frames * interval) {
                    if (info->aud_channels > 0 && audio_out_fill_ms() < VIDEO_AUDIO_FLOOR_MS) break;
                    vTaskDelay(1);
                }
            } else if (++pb->rejected > 2) {
                snprintf(target->info, target->info_len, "Unsupported video");
                pb->abort = true;
                break;
            }
        } else if (id[2] == 'w' && id[3] == 'b' && info->aud_channels > 0) {
            uint32_t left = size;
            while (left > 0 && media_video_wait_pause(target, &pb->origin)) {
                /* Off the stack because play_movi recurses: automatic here would reserve
                   ~4 KB in every frame including the recursive ones. The parent is inside
                   the LIST branch while the child runs, so no two frames use these at once.
                   Media-task only and non-reentrant: this static is shared across calls. */
                static EXT_RAM_BSS_ATTR int16_t raw_pcm[1024];
                uint8_t *raw = (uint8_t *)raw_pcm;
                uint32_t take = left > sizeof(raw_pcm) ? sizeof(raw_pcm) : left;
                if (info->aud_format == 1 && info->aud_bits == 16) {
                    int align = info->aud_channels * 2;
                    take -= take % (uint32_t)align;
                    if (take == 0) break;
                }
                if (!read_full(fp, raw, take)) break;
                left -= take;
                if (info->aud_format == 1 && info->aud_bits == 16) {
                    audio_hw_write(raw_pcm, (int)(take / (uint32_t)(info->aud_channels * 2)),
                                   info->aud_channels, info->aud_hz);
                } else if (info->aud_format == 0x0055 && mp3) {
                    /* Same reason as raw[] above: this one alone costs 4.6 KB per frame.
                       Same contract too: media task only, single-threaded, not reentrant. */
                    static EXT_RAM_BSS_ATTR int16_t decoded[MP3_MAX_FRAME_SAMPLES * 2];
                    /* Feed the bytes once, then drain every complete frame.
                       Each successful decode consumes compressed bytes. */
                    int fed = (int)take;
                    const uint8_t *cursor = raw;
                    while (media_video_wait_pause(target, &pb->origin)) {
                        int ch = 0, hz = 0;
                        int frames = mp3_stream_feed(mp3, cursor, fed, decoded, MP3_MAX_FRAME_SAMPLES, &ch, &hz);
                        cursor = NULL;
                        fed = 0;
                        if (frames <= 0) break;
                        audio_hw_write(decoded, frames, ch, hz);
                    }
                }
            }
        }
        if (fseek(fp, next, SEEK_SET) != 0) break;
    }
    if (depth == 0) {
        if (pb->shown > 0 && !pb->abort && !__atomic_load_n(target->stop, __ATOMIC_ACQUIRE)) {
            snprintf(target->info, target->info_len, "Ended, %d frames", pb->shown);
        }
        const int avg_us = pb->decode_n > 0 ? (int)(pb->decode_total_us / pb->decode_n) : 0;
        ESP_LOGI(TAG, "video finished: %d shown, %d dropped (audio %d, late %d, busy %d), decode avg %d us",
                 pb->shown, pb->dropped, pb->drop_audio, pb->drop_late, pb->drop_busy, avg_us);
    }
}

static void parse_header_list(FILE *fp, long end, avi_info_t *info, int depth)
{
    char stream = 0;
    while (ftell(fp) + 8 <= end) {
        char id[4];
        if (!read_full(fp, id, 4)) return;
        uint32_t size = read_u32(fp);
        long next;
        if (!chunk_next(fp, end, size, &next)) return;
        if (memcmp(id, "avih", 4) == 0 && size >= 40) {
            int us = (int)read_u32(fp);
            /* File-controlled, so it decides how long the wait loop in play_movi sleeps:
               at 0x7FFFFFFF that is ~24 days in which no stop or pause command is served.
               Non-positive is left alone rather than written, keeping the 40000 us default
               from video_play_file() (and the .us_frame > 0 fallback there). */
            if (us > 0) {
                info->us_frame = us;
                if (info->us_frame < US_FRAME_MIN) info->us_frame = US_FRAME_MIN;
                if (info->us_frame > US_FRAME_MAX) info->us_frame = US_FRAME_MAX;
            }
            fseek(fp, 28, SEEK_CUR);
            (void)read_u32(fp);
            (void)read_u32(fp);
        } else if (memcmp(id, "LIST", 4) == 0) {
            char type[4];
            if (read_full(fp, type, 4) && memcmp(type, "strl", 4) == 0 && depth < HDRL_MAX_DEPTH) {
                parse_header_list(fp, next, info, depth + 1);
            }
        } else if (memcmp(id, "strh", 4) == 0 && size >= 4) {
            char type[4];
            if (read_full(fp, type, 4)) stream = type[0];
        } else if (memcmp(id, "strf", 4) == 0 && stream == 'v' && size >= 20) {
            uint8_t header[40] = {0};
            uint32_t take = size < sizeof(header) ? size : (uint32_t)sizeof(header);
            read_full(fp, header, take);
            info->compression = (uint32_t)header[16] | ((uint32_t)header[17] << 8) | ((uint32_t)header[18] << 16) |
                                ((uint32_t)header[19] << 24);
        } else if (memcmp(id, "strf", 4) == 0 && stream == 'a' && size >= 16) {
            uint8_t wave[16];
            if (read_full(fp, wave, 16)) {
                info->aud_format = wave[0] | (wave[1] << 8);
                info->aud_channels = wave[2] | (wave[3] << 8);
                info->aud_hz = (int)((uint32_t)wave[4] | ((uint32_t)wave[5] << 8) | ((uint32_t)wave[6] << 16) |
                                     ((uint32_t)wave[7] << 24));
                info->aud_bits = wave[14] | (wave[15] << 8);
            }
        }
        if (fseek(fp, next, SEEK_SET) != 0) return;
    }
}

bool video_play_file(const char *path, video_target_t *target)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        snprintf(target->info, target->info_len, "Cannot open video");
        return false;
    }
    static EXT_RAM_BSS_ATTR char s_avi_io_buf[16 * 1024];
    (void)setvbuf(fp, s_avi_io_buf, _IOFBF, sizeof(s_avi_io_buf));
    char riff[12];
    if (!read_full(fp, riff, 12) || memcmp(riff, "RIFF", 4) != 0 || memcmp(riff + 8, "AVI ", 4) != 0) {
        snprintf(target->info, target->info_len, "Not an AVI file");
        fclose(fp);
        return false;
    }
    /* The real file size becomes the container end for the top-level walk, which had no
       bound at all before. */
    long end = -1;
    if (fseek(fp, 0, SEEK_END) == 0) end = ftell(fp);
    if (end < 12 || fseek(fp, 12, SEEK_SET) != 0) {
        snprintf(target->info, target->info_len, "Not an AVI file");
        fclose(fp);
        return false;
    }
    avi_info_t info = {.us_frame = 40000};
    bool played = false;
    while (!__atomic_load_n(target->stop, __ATOMIC_ACQUIRE)) {
        if (ftell(fp) + 8 > end) break;
        char id[4];
        if (!read_full(fp, id, 4)) break;
        uint32_t size = read_u32(fp);
        long next;
        if (!chunk_next(fp, end, size, &next)) break;
        if (memcmp(id, "LIST", 4) == 0) {
            char type[4];
            if (!read_full(fp, type, 4)) break;
            if (memcmp(type, "hdrl", 4) == 0) parse_header_list(fp, next, &info, 0);
            else if (memcmp(type, "movi", 4) == 0) {
                /* Unsupported audio metadata leaves the video playable without
                   a soundtrack. Check the frame stride before decoding. */
                if (info.aud_channels < 1 || info.aud_channels > 2 ||
                    !media_audio_rate_supported((uint32_t)info.aud_hz) ||
                    !((info.aud_format == 1 && info.aud_bits == 16) || info.aud_format == 0x0055)) {
                    if (info.aud_channels != 0) {
                        ESP_LOGW(TAG, "Unsupported AVI audio fmt=%x channels=%d hz=%d bits=%d; video only",
                                 info.aud_format, info.aud_channels, info.aud_hz, info.aud_bits);
                    }
                    info.aud_channels = 0;
                    info.aud_format = 0;
                }
                snprintf(target->info, target->info_len, "MJPEG");
                video_playback_t pb = {.origin = esp_timer_get_time(), .decode_us = 10000};
                play_movi(fp, next, &info, target, 0, &pb);
                played = !pb.abort;
                break;
            }
        }
        if (fseek(fp, next, SEEK_SET) != 0) break;
    }
    if (played && __atomic_load_n(target->stop, __ATOMIC_ACQUIRE)) {
        audio_hw_set_active(false);
        (void)audio_hw_flush_output();
    }
    fclose(fp);
    mp3_stream_video_release();
    if (!played && target->info[0] == 0) snprintf(target->info, target->info_len, "No video stream");
    ESP_LOGI(TAG, "Video finished: %s", target->info);
    return played;
}
