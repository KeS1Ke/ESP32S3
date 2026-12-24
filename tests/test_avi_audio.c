#include <assert.h>
#include <stdlib.h>
#include "esp_heap_caps.h"
#include "video.c"

static bool flush_ok;
static int written;

bool audio_hw_flush_output(void) { return flush_ok; }
void audio_hw_reset_stream(void) {}
void audio_hw_set_active(bool on) { (void)on; }
uint32_t audio_out_fill_ms(void) { return 0; }
int64_t esp_timer_get_time(void) { return 0; }
void vTaskDelay(TickType_t ticks) { (void)ticks; }
bool media_video_wait_pause(video_target_t *target, int64_t *origin)
{
    (void)origin;
    return !*target->stop;
}

bool audio_hw_write(const int16_t *pcm, int frames, int channels, int hz)
{
    assert(pcm && frames == 576 && channels == 1 && hz == 24000);
    written += frames;
    return true;
}

bool jpeg_decode_span(FILE *fp, long end, uint16_t *dst, int w, int h, int *ow, int *oh, bool avg)
{
    (void)fp; (void)end; (void)dst; (void)w; (void)h; (void)ow; (void)oh; (void)avg;
    assert(false);
    return false;
}

void *heap_caps_malloc(size_t n, unsigned caps) { (void)caps; return malloc(n); }
void *heap_caps_calloc(size_t n, size_t size, unsigned caps) { (void)caps; return calloc(n, size); }
void *heap_caps_realloc(void *p, size_t n, unsigned caps) { (void)caps; return realloc(p, n); }
void heap_caps_free(void *p) { free(p); }

int main(void)
{
    /* One final AVI chunk, twelve empty MPEG-2 Layer III frames, 48 kbps at 24 kHz. */
    const uint8_t frame[144] = {0xff, 0xf3, 0x64, 0xc0};
    mp3_stream_t *stream = mp3_stream_video();
    assert(stream);
    int16_t pcm[1152 * 2];
    assert(mp3_stream_feed(stream, frame, sizeof(frame), pcm, 1151, NULL, NULL) == -1);
    assert(mp3_stream_buffered(stream) == 0);
    assert(mp3_stream_feed(stream, frame, 72, pcm, 1152, NULL, NULL) == 0);
    assert(mp3_stream_feed(stream, frame + 72, 72, pcm, 1152, NULL, NULL) == 576);

    const uint8_t header[] = {'0', '1', 'w', 'b', 0xc0, 0x06, 0, 0};
    FILE *fp = fopen("audio.chunk", "wb+");
    assert(fp);
    assert(fwrite(header, 1, sizeof(header), fp) == sizeof(header));
    for (int i = 0; i < 12; ++i) assert(fwrite(frame, 1, sizeof(frame), fp) == sizeof(frame));
    long end = ftell(fp);
    rewind(fp);

    int stop = 0;
    char status[64] = {0};
    video_target_t target = {.stop = &stop, .info = status, .info_len = sizeof(status)};
    avi_info_t info = {.aud_format = 0x0055, .aud_channels = 1};
    video_playback_t playback = {0};
    flush_ok = true;
    play_movi(fp, end, &info, &target, 0, &playback);
    assert(written == 12 * 576);
    assert(mp3_stream_buffered(stream) == 0);

    rewind(fp);
    flush_ok = false;
    written = 0;
    play_movi(fp, end, &info, &target, 0, &playback);
    assert(playback.abort && written == 0);
    assert(strcmp(status, "Audio reset timeout") == 0);
    mp3_stream_video_release();
    fclose(fp);
}
