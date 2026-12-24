#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Validate the ESP-SR 2.0.1 packed model directory before its unchecked loader.
   Reject erased/truncated metadata. Does not authenticate neural weight data. */
bool voice_model_valid(const uint8_t *data, size_t size);

#ifdef __cplusplus
}
#endif
