#pragma once
#include <stdbool.h>
#include <stddef.h>
#include "resource_guard.h"

typedef struct {
    size_t internal_free;
    size_t internal_largest;
    size_t psram_free;
    size_t psram_largest;
} resource_memory_t;

/* Conservative admission estimates, not a guarantee about third-party allocators.
   MultiNet6 benchmark: ~32 KiB internal + 4100 KiB PSRAM. Include startup headroom. */
#define RESOURCE_VOICE_MIN_INTERNAL_FREE  (72u * 1024u)
#define RESOURCE_REMOTE_MIN_INTERNAL_FREE (32u * 1024u)
#define RESOURCE_MIN_INTERNAL_LARGEST     (8u * 1024u)
#define RESOURCE_VOICE_MIN_PSRAM_FREE     (4608u * 1024u)
#define RESOURCE_VOICE_MIN_PSRAM_LARGEST  (2048u * 1024u)

static inline bool resource_memory_allows(resource_memory_t m, resource_feature_t feature)
{
    switch (feature) {
    case RESOURCE_VOICE:
        return m.internal_free >= RESOURCE_VOICE_MIN_INTERNAL_FREE &&
               m.internal_largest >= RESOURCE_MIN_INTERNAL_LARGEST &&
               m.psram_free >= RESOURCE_VOICE_MIN_PSRAM_FREE &&
               m.psram_largest >= RESOURCE_VOICE_MIN_PSRAM_LARGEST;
    case RESOURCE_REMOTE:
        return m.internal_free >= RESOURCE_REMOTE_MIN_INTERNAL_FREE &&
               m.internal_largest >= RESOURCE_MIN_INTERNAL_LARGEST;
    default:
        return false;
    }
}
