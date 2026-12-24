#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Physical keys (schematic p.5/p.10): K0 = SW2/GPIO0 active-low,
   K1 = SW3/AW9523 P0_0 active-low, K2 = SW4/AW9523 P0_1 active-high. */
typedef enum {
    BOARD_KEY_K0 = 0,
    BOARD_KEY_K1 = 1,
    BOARD_KEY_K2 = 2,
} board_key_t;

#define BOARD_KEY_COUNT 3
#define BOARD_KEY_MASK(k) (1u << (unsigned)(k))

/* Debounced held mask (bit set = pressed). */
uint32_t board_keys_level(void);
/* Call from the UI loop (~10–100 ms). Returns newly pressed edges after debounce.
   Also latches falling edges for board_keys_released(). */
uint32_t board_keys_poll(void);
/* Falling edges latched by board_keys_poll() (accumulated until cleared on read). */
uint32_t board_keys_released(void);

#ifdef __cplusplus
}
#endif
