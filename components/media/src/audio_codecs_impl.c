#include "esp_heap_caps.h"

/* Isolate single-header third-party codec implementations in their own
   translation unit so audio_dec.c keeps full compiler warnings enabled. */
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
