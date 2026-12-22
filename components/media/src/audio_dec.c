#include "media_internal.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_attr.h"

#define MINIMP3_IMPLEMENTATION
#define MINIMP3_NO_SIMD
#define MINIMP3_ONLY_MP3
#include "minimp3.h"

#define DR_FLAC_NO_OGG
#define DR_FLAC_NO_WCHAR
#define DRFLAC_MALLOC(size) heap_caps_malloc((size), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#define DRFLAC_REALLOC(pointer, size) heap_caps_realloc((pointer), (size), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#define DRFLAC_FREE(pointer) heap_caps_free((pointer))
#define DR_FLAC_IMPLEMENTATION
#include "dr_flac.h"

static const char *TAG = "s3media_dec";

/* Lookahead kept buffered for the MP3 decoder, so minimp3 can usually check a frame
   against its successor and is not forced to reset its state (MDCT overlap + QMF)
   at every resync.

   It has to stay above MAX_FREE_FORMAT_FRAME_SIZE (2304) plus the frame header,
   i.e. > 2308, because a failed resync trims the buffer down to exactly 2304 bytes:
   once the low-water mark cleared that value, no further file read followed, and a
   2304-byte window that still parsed nothing froze the track until reboot. Keeping
   the mark clear of the trim size means the next refill always happens and the scan
   window keeps advancing through bad data instead.

   It cannot grow towards the top either: each refill drops up to 2 KB into an 8 KB
   buffer, so the mark has to stay well clear of 6 KB or the next incoming read hits
   the ceiling and the overrun guard starts silently dropping audio. At 2560 the
   buffer swings through the middle of its range, roughly 2.5-4.5 KB, and the read
   cadence is unchanged: one refills after every 2 KB of frames consumed, wherever
   the mark sits. */
#define MP3_LOOKAHEAD 2560

struct mp3_stream {
    mp3dec_t dec;
    uint8_t buf[8192];
    int offset;
    int length;
    bool primed;
    int64_t bytes_consumed; /* compressed bytes actually handed to the decoder */
};

/* Music keeps its own decoder state. The video audio track used to share this
   instance, so starting (or just resetting) a video flushed the music decoder
   mid-track: a resumed song first played up to a buffer of video frames, the
   music bytes already buffered were dropped, and bytes_consumed mixed the two
   streams into a wrong bitrate and total time. Each side now owns one. */
/* Music decoder storage belongs to its open audio_file, including pause/resume. */
/* Video audio track stream: never touched by music playback, see above. */
static mp3_stream_t *video_mp3;

struct audio_file {
    int kind;
    FILE *fp;
    int channels;
    int hz;
    int duration_ms;
    int64_t position_frames;
    int wav_left;
    drflac *flac;
    mp3_stream_t *mp3;
    long mp3_size;
    int mp3_bitrate;
    bool eof;          /* the file was read to the end, as opposed to failing to decode */
    int64_t frames_seen; /* total frames this file ever produced, for diagnostics */
};

static const char *extension_of(const char *path)
{
    const char *dot = strrchr(path, '.');
    return dot ? dot + 1 : "";
}

static bool same_ext(const char *ext, const char *want)
{
    while (*ext && *want) {
        char a = *ext >= 'A' && *ext <= 'Z' ? (char)(*ext + 32) : *ext;
        char b = *want >= 'A' && *want <= 'Z' ? (char)(*want + 32) : *want;
        if (a != b) return false;
        ext++;
        want++;
    }
    return *ext == 0 && *want == 0;
}

static uint32_t read_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* Separate instance for the video audio track, so a video reset or decode can
   never flush buffered music or its byte counter (H-2). */
mp3_stream_t *mp3_stream_video(void)
{
    if (!video_mp3) video_mp3 = heap_caps_calloc(1, sizeof(*video_mp3), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return video_mp3;
}
void mp3_stream_video_release(void)
{
    heap_caps_free(video_mp3); video_mp3 = NULL;
}

/* Bytes currently held for the decoder. */
int mp3_stream_buffered(mp3_stream_t *stream) { return stream ? stream->length : 0; }

/* Compressed bytes handed to the decoder since the last reset. Paired with the
   decoded frame count this gives the real bitrate, which the file size alone
   cannot: the file is only fully consumed once playback reaches the end. */
int64_t mp3_stream_bytes_consumed(mp3_stream_t *stream) { return stream ? stream->bytes_consumed : 0; }

void mp3_stream_reset(mp3_stream_t *stream)
{
    if (!stream) return;
    mp3dec_init(&stream->dec);
    stream->offset = stream->length = 0;
    stream->primed = true;
    stream->bytes_consumed = 0;
}

int mp3_stream_feed(mp3_stream_t *stream, const uint8_t *data, int length, int16_t *pcm, int max_frames,
                    int *channels, int *sample_hz)
{
    if (!stream || !pcm || max_frames <= 0) return -1;
    if (!stream->primed) mp3_stream_reset(stream);
    if (data && length > 0) {
        const int capacity = (int)sizeof(stream->buf);
        if (length > capacity - stream->length) {
            int keep = stream->length > 2048 ? 2048 : stream->length;
            /* Keeping only the tail drops compressed audio mid-stream, so it must
               never pass unnoticed. */
            ESP_LOGW(TAG, "mp3 buffer overrun: dropping %d bytes", stream->length - keep);
            stream->offset += stream->length - keep;
            stream->length = keep;
        }
        int room = capacity - stream->length;
        if (length > room) length = room;
        if (stream->offset + stream->length + length > capacity) {
            memmove(stream->buf, stream->buf + stream->offset, stream->length);
            stream->offset = 0;
        }
        memcpy(stream->buf + stream->offset + stream->length, data, length);
        stream->length += length;
    }
    int produced = 0;
    // minimp3 keeps a ~16 KB scratch frame on the caller stack. This buffer stays off that stack.
    static EXT_RAM_BSS_ATTR int16_t decoded[MINIMP3_MAX_SAMPLES_PER_FRAME];
    for (int guard = 0; guard < 6 && produced < max_frames && stream->length > 0; ++guard) {
        mp3dec_frame_info_t info = {0};
        int samples = mp3dec_decode_frame(&stream->dec, stream->buf + stream->offset,
                                          stream->length, decoded, &info);
        if (samples > 0 && info.channels >= 1 && info.frame_bytes > 0) {
            int used = info.frame_bytes;
            if (used > stream->length) used = stream->length;
            stream->offset += used;
            stream->length -= used;
            stream->bytes_consumed += used;
            int copy = samples;
            if (produced + copy > max_frames) copy = max_frames - produced;
            int ch = info.channels > 2 ? 2 : info.channels;
            for (int i = 0; i < copy; ++i) {
                pcm[(produced + i) * ch] = decoded[i * info.channels];
                if (ch > 1) pcm[(produced + i) * ch + 1] = decoded[i * info.channels + 1];
            }
            produced += copy;
            if (channels) *channels = ch;
            if (sample_hz) *sample_hz = info.hz;
            continue;
        }
        /* No frame this round. When minimp3 finds nothing it reports frame_bytes as
           the whole buffer, and consuming that would throw away a partial frame
           sitting at the end of the data; keep it so the next call can complete it.
           Only drop the front once the buffer is larger than any possible frame, so
           unparseable data still cannot stall the decoder forever. */
        if (info.frame_bytes > 0 && info.frame_bytes < stream->length) {
            stream->offset += info.frame_bytes;
            stream->length -= info.frame_bytes;
        }
        if (stream->length > MAX_FREE_FORMAT_FRAME_SIZE) {
            int keep = MAX_FREE_FORMAT_FRAME_SIZE;
            ESP_LOGW(TAG, "mp3 resync: dropping %d unparseable bytes", stream->length - keep);
            stream->offset += stream->length - keep;
            stream->length = keep;
        }
        break;
    }
    if (stream->length == 0) stream->offset = 0;
    return produced;
}

/* Millisecond values are computed in 64 bits from file-controlled fields, so the
   final cast to int is the one place an overflow could turn into a negative
   number the UI would render as a huge time. Clamp every one of them. */
static int ms_clamp(int64_t value)
{
    if (value < 0) return 0;
    if (value > INT_MAX) return INT_MAX;
    return (int)value;
}

static bool wav_open(audio_file_t *file)
{
    uint8_t header[12];
    if (fread(header, 1, 12, file->fp) != 12 || memcmp(header, "RIFF", 4) != 0 || memcmp(header + 8, "WAVE", 4) != 0) {
        return false;
    }
    /* RIFF carries the payload length in its own header, so the chunk walk can be
       bounded by it. Without that bound the only limit was end-of-file, and a declared
       size was taken on faith: 0xFFFFFFFF makes "size + (size & 1)" wrap to zero in
       uint32, and a size larger than the file lets the walk leave the container. The
       walk still always advances -- it consumes the 8-byte chunk header every round --
       so this is about staying inside the declared RIFF, not about liveness. */
    const uint32_t riff = read_le32(header + 4);
    if (riff < 4 || riff > 0x7FFFFFF0u) return false;
    const long end = (long)riff + 8; /* one past the last byte the RIFF header claims */
    while (1) {
        uint8_t chunk[8];
        if (fread(chunk, 1, 8, file->fp) != 8) return false;
        const long body = ftell(file->fp); /* first payload byte of this chunk */
        if (body < 0 || body > end) return false;
        const uint32_t size = read_le32(chunk + 4);
        const int64_t span = (int64_t)size + (int64_t)(size & 1);
        if (span > (int64_t)(end - body)) return false; /* claims to run past the container */
        const long next = body + (long)span;
        if (memcmp(chunk, "fmt ", 4) == 0) {
            uint8_t fmt[16] = {0};
            uint32_t take = size < 16 ? size : 16;
            if (fread(fmt, 1, take, file->fp) != take) return false;
            uint16_t format = (uint16_t)(fmt[0] | (fmt[1] << 8));
            file->channels = fmt[2] | (fmt[3] << 8);
            uint32_t declared_hz = read_le32(fmt + 4);
            int bits = fmt[14] | (fmt[15] << 8);
            if (format != 1 || bits != 16 || file->channels < 1 || file->channels > 2) return false;
            if (!media_audio_rate_supported(declared_hz)) {
                ESP_LOGW(TAG, "unsupported WAV sample rate %lu Hz", (unsigned long)declared_hz);
                return false;
            }
            file->hz = (int)declared_hz;
        } else if (memcmp(chunk, "data", 4) == 0) {
            /* "data" is allowed to precede "fmt ", in which case nothing is known
               about the frame layout yet and both divisions below are by zero. */
            if (file->channels < 1 || file->hz <= 0) return false;
            file->wav_left = size > 0x7FFFFFFFu ? 0x7FFFFFFF : (int)size;
            const int frame_bytes = file->channels * 2;
            const int frames = file->wav_left / frame_bytes;
            file->duration_ms = ms_clamp((int64_t)frames * 1000 / file->hz);
            return true;
        }
        if (fseek(file->fp, next, SEEK_SET) != 0) return false;
    }
}

/* minimp3 has no ID3 support and only looks for a sync word inside the buffer it
   is handed. A tag larger than the scan window would hide the first frame, so
   step over the tag here. Returns the offset the audio data starts at. */
static long mp3_skip_id3(FILE *fp)
{
    uint8_t header[10];
    if (fseek(fp, 0, SEEK_SET) != 0) return 0;
    if (fread(header, 1, sizeof(header), fp) != sizeof(header)) {
        fseek(fp, 0, SEEK_SET);
        return 0;
    }
    if (memcmp(header, "ID3", 3) != 0) {
        fseek(fp, 0, SEEK_SET);
        return 0;
    }
    /* The size field is four syncsafe bytes, seven bits each, and counts
       everything after the 10-byte header except an optional footer. */
    long size = ((long)(header[6] & 0x7F) << 21) | ((long)(header[7] & 0x7F) << 14) |
                ((long)(header[8] & 0x7F) << 7) | (long)(header[9] & 0x7F);
    long start = 10 + size + ((header[5] & 0x10) ? 10 : 0);
    if (fseek(fp, start, SEEK_SET) != 0) {
        fseek(fp, 0, SEEK_SET);
        return 0;
    }
    return start;
}

audio_file_t *audio_file_open(const char *path)
{
    const char *ext = extension_of(path);
    audio_file_t *file = heap_caps_calloc(1, sizeof(*file), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!file) file = heap_caps_calloc(1, sizeof(*file), MALLOC_CAP_8BIT);
    if (!file) return NULL;
    if (same_ext(ext, "flac")) {
        file->kind = 3;
        file->flac = drflac_open_file(path, NULL);
        if (!file->flac || file->flac->channels < 1 || file->flac->channels > 2) {
            audio_file_close(file);
            return NULL;
        }
        if (!media_audio_rate_supported(file->flac->sampleRate)) {
            ESP_LOGW(TAG, "unsupported FLAC sample rate %lu Hz", (unsigned long)file->flac->sampleRate);
            audio_file_close(file);
            return NULL;
        }
        file->channels = (int)file->flac->channels;
        file->hz = (int)file->flac->sampleRate;
        if (file->flac->totalPCMFrameCount > 0) {
            file->duration_ms = ms_clamp((int64_t)(file->flac->totalPCMFrameCount * 1000 / file->hz));
        }
        return file;
    }
    file->fp = fopen(path, "rb");
    if (!file->fp) {
        heap_caps_free(file);
        return NULL;
    }
    if (same_ext(ext, "wav")) {
        file->kind = 1;
        if (!wav_open(file)) {
            audio_file_close(file);
            return NULL;
        }
        return file;
    }
    if (same_ext(ext, "mp3")) {
        file->kind = 2;
        file->mp3 = heap_caps_calloc(1, sizeof(*file->mp3), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!file->mp3) { audio_file_close(file); return NULL; }
        mp3_stream_reset(file->mp3);
        long size = -1;
        if (fseek(file->fp, 0, SEEK_END) == 0) size = ftell(file->fp);
        const long start = mp3_skip_id3(file->fp);
        /* Only the audio payload counts towards the bitrate estimate. */
        if (size > start) file->mp3_size = size - start;
        /* Read one frame to learn the bitrate, so the duration is right before
           playback starts rather than only after. Passing pcm == NULL makes minimp3
           fill in the frame info and return early, without synthesising audio. */
        uint8_t head[2048] = {0};
        int head_bytes = (int)fread(head, 1, sizeof(head), file->fp);
        if (head_bytes > 0) {
            mp3dec_frame_info_t info = {0};
            int samples = mp3dec_decode_frame(&file->mp3->dec, head, head_bytes, NULL, &info);
            if (samples > 0) {
                if (info.bitrate_kbps > 0) file->mp3_bitrate = info.bitrate_kbps;
                /* Take the rate from this frame too, so position and duration are
                   right before the first pull rather than only after it. A file
                   that changes rate later is corrected on the first decoded frame. */
                if (info.hz > 0) file->hz = info.hz;
            }
            ESP_LOGI(TAG, "mp3 %s: size=%ld audio_start=%ld first=%02x%02x%02x%02x bitrate=%dkbps", path, size, start,
                     head[0], head[1], head[2], head[3], file->mp3_bitrate);
        } else {
            ESP_LOGW(TAG, "mp3 %s: size=%ld audio_start=%ld probe read failed", path, size, start);
        }
        /* The probe found no frame (bad data, or a tag that ate the scan window),
           so hz is still 0 and both position and duration would sit at 0:00.
           Start from the output default; the first decoded frame corrects it. */
        if (file->hz <= 0) file->hz = MEDIA_OUT_HZ;
        /* Rewind so playback starts from the first frame, not from the probe. */
        mp3_stream_reset(file->mp3);
        fseek(file->fp, start, SEEK_SET);
        return file;
    }
    ESP_LOGW(TAG, "Unsupported audio type: %s", ext);
    audio_file_close(file);
    return NULL;
}

void audio_file_close(audio_file_t *file)
{
    if (!file) return;
    if (file->fp) fclose(file->fp);
    if (file->flac) drflac_close(file->flac);
    heap_caps_free(file->mp3);
    heap_caps_free(file);
}

int audio_file_duration_ms(audio_file_t *file)
{
    if (!file) return 0;
    if (file->kind == 2) {
        /* Not cached: the bitrate is refined as playback proceeds, and a stale
           first estimate would keep showing the wrong total. */
        if (file->mp3_bitrate > 0 && file->mp3_size > 0) {
            return ms_clamp((int64_t)file->mp3_size * 8 / file->mp3_bitrate);
        }
        return 0;
    }
    return file->duration_ms;
}

int audio_file_position_ms(audio_file_t *file)
{
    if (!file || file->hz <= 0) return 0;
    return ms_clamp(file->position_frames * 1000 / file->hz);
}

/* True only once the file has actually been read to its end. A pull that returns
   0 without this being set means the decoder gave up, not that the track ended. */
bool audio_file_finished(audio_file_t *file) { return file && file->eof; }

int audio_file_pull(audio_file_t *file, int16_t *dst, int max_frames, int *channels, int *sample_hz)
{
    if (!file || !dst || max_frames <= 0) return -1;
    if (file->kind == 1) {
        int frame_bytes = file->channels * 2;
        int frames = max_frames;
        if (frames * frame_bytes > file->wav_left) frames = file->wav_left / frame_bytes;
        if (frames <= 0) {
            file->eof = true;
            return 0;
        }
        size_t got = fread(dst, frame_bytes, frames, file->fp);
        /* Less than asked for only happens at the end of the bytes that are really
           there -- a truncated file, or a card that stopped answering. Either way
           this is the track being over, not a decoder failure, so it has to be
           flagged before reporting zero frames or the playlist stops dead. A file
           that ends exactly on a frame boundary reads the full `frames` and is
           caught by the check above instead. Whatever did arrive is still played. */
        if (got < (size_t)frames) {
            file->eof = true;
            ESP_LOGW(TAG, "wav short read: got %u of %d frames%s", (unsigned)got, frames,
                     ferror(file->fp) ? " (read error)" : "");
        }
        file->wav_left -= (int)got * frame_bytes;
        file->position_frames += (int64_t)got;
        if (channels) *channels = file->channels;
        if (sample_hz) *sample_hz = file->hz;
        return (int)got;
    }
    if (file->kind == 3) {
        int ch = file->channels;
        drflac_uint64 got = drflac_read_pcm_frames_s16(file->flac, (drflac_uint64)max_frames, dst);
        file->position_frames += (int64_t)got;
        file->frames_seen += (int64_t)got;
        if (got == 0) file->eof = true;
        if (channels) *channels = ch;
        if (sample_hz) *sample_hz = file->hz;
        return (int)got;
    }
    /* Keep the decoder fed, but never let the stream run dry of lookahead. minimp3
       validates each frame against the one after it and, when it cannot, wipes its
       entire decoder state (MDCT overlap + QMF) before rescanning. That reset is
       audible as a click, so top the buffer up to a low-water mark before decoding
       instead of waiting until nothing is left. Reading 2048 bytes whenever the
       buffer drops below MP3_LOOKAHEAD also keeps it far from the 8 KB cap. */
    int ch = 0, hz = 0;
    int frames = 0;
    for (int attempt = 0; attempt < 8; ++attempt) {
        if (mp3_stream_buffered(file->mp3) < MP3_LOOKAHEAD) {
            uint8_t incoming[2048];
            int bytes = (int)fread(incoming, 1, sizeof(incoming), file->fp);
            if (bytes > 0) {
                frames = mp3_stream_feed(file->mp3, incoming, bytes, dst, max_frames, &ch, &hz);
            } else {
                file->eof = true;
                /* Drain anything still buffered before reporting the end. */
                frames = mp3_stream_feed(file->mp3, NULL, 0, dst, max_frames, &ch, &hz);
                if (frames <= 0) {
                    ESP_LOGI(TAG, "mp3 eof: frames_seen=%lld", (long long)file->frames_seen);
                    return 0;
                }
            }
        } else {
            frames = mp3_stream_feed(file->mp3, NULL, 0, dst, max_frames, &ch, &hz);
        }
        if (frames > 0) break;
    }
    if (frames <= 0) {
        /* Ran out of scan budget without reaching EOF: the decoder is stuck, which
           is not the same thing as the track being over. */
        ESP_LOGW(TAG, "mp3 stall: frames_seen=%lld", (long long)file->frames_seen);
        return 0;
    }
    if (ch > 0) file->channels = ch;
    if (hz > 0) file->hz = hz;
    file->position_frames += frames;
    file->frames_seen += frames;
    /* Refine the bitrate from what has actually been decoded: bytes consumed over
       samples produced. Using the whole file size here would divide the entire
       track by a fraction of a second and always overshoot. Computed in one
       expression so the millisecond conversion cannot truncate first. */
    int64_t consumed = mp3_stream_bytes_consumed(file->mp3);
    if (consumed > 0 && file->position_frames > 0 && file->hz > 0) {
        int kbps = (int)(consumed * 8 * file->hz / (file->position_frames * 1000));
        if (kbps >= 8 && kbps <= 640) file->mp3_bitrate = kbps;
    }
    if (channels) *channels = file->channels;
    if (sample_hz) *sample_hz = file->hz;
    return frames;
}
