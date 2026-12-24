#include "board.h"
#include "board_internal.h"

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "s3media_keys";

/* KEY_K0 = SW2 on GPIO0 (strapping, active-low, board 4.7k pull-up). After boot
   we only ever read it as an input — never drive it, or download/boot mode breaks.
   Schematic p.5/p.10: SW3/KEY_K1 is P0_0, pulled up
   through R51 and pressed low. SW4/KEY_K2 is P0_1, pulled DOWN through R29
   and pressed HIGH from VBAT_IN through R28. Its power-key circuit has the
   opposite polarity; treating both AW keys as active-low invents a held K2. */
#define BOARD_KEY_GPIO_K0 GPIO_NUM_0
#define BOARD_KEY_AW_K1_BIT (1U << 0) /* P0_0 */
#define BOARD_KEY_AW_K2_BIT (1U << 1) /* P0_1 */
#define BOARD_KEY_DEBOUNCE_US 30000   /* 30 ms stable before accepting an edge */

static bool s_ready;
static uint32_t s_stable;      /* debounced pressed mask */
static uint32_t s_raw_candidate;
static uint32_t s_release_edges; /* falling edges latched by poll */
static int64_t s_changed_us[BOARD_KEY_COUNT]; /* each key debounces independently */

static uint32_t sample_raw(uint32_t *valid)
{
    uint32_t mask = 0;
    *valid = BOARD_KEY_MASK(BOARD_KEY_K0);
    /* Active-low: pressed when the pin reads 0. */
    if (gpio_get_level(BOARD_KEY_GPIO_K0) == 0) mask |= BOARD_KEY_MASK(BOARD_KEY_K0);

    uint8_t p0_in = 0xff;
    if (board_aw9523_read(BOARD_AW9523_REG_IN_P0, &p0_in) == ESP_OK) {
        *valid |= BOARD_KEY_MASK(BOARD_KEY_K1) | BOARD_KEY_MASK(BOARD_KEY_K2);
        if ((p0_in & BOARD_KEY_AW_K1_BIT) == 0) mask |= BOARD_KEY_MASK(BOARD_KEY_K1);
        if ((p0_in & BOARD_KEY_AW_K2_BIT) != 0) mask |= BOARD_KEY_MASK(BOARD_KEY_K2);
    }
    return mask;
}

void board_keys_init(void)
{
    /* Input only, pull-up kept (board already has 4.7k; internal pull-up is a
       belt-and-suspenders so a floating strap does not look pressed). */
    const gpio_config_t k0 = {
        .pin_bit_mask = 1ULL << BOARD_KEY_GPIO_K0,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&k0));

    /* P0_0 / P0_1 → GPIO mode, input, interrupt off (we poll; leaving INT enabled
       would yank ESP_INT/GPIO42 every key press — see docs/器件.md b3). Hold the
       same I2C lock pattern as board_io / audio_out. Do not touch P0_5 (PA_CTRL). */
    const uint8_t key_bits = (uint8_t)(BOARD_KEY_AW_K1_BIT | BOARD_KEY_AW_K2_BIT);
    esp_err_t err = board_aw9523_rmw(BOARD_AW9523_REG_LED_P0, key_bits, 0);     /* LED mode → GPIO */
    if (err == ESP_OK) err = board_aw9523_rmw(BOARD_AW9523_REG_CFG_P0, key_bits, 0); /* cfg → input */
    if (err == ESP_OK) err = board_aw9523_rmw(BOARD_AW9523_REG_INT_P0, key_bits, 0); /* INT disable */
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "AW9523 key pins not configured (%s); K1/K2 unavailable", esp_err_to_name(err));
    }

    uint32_t valid;
    s_stable = sample_raw(&valid);
    s_raw_candidate = s_stable;
    s_release_edges = 0;
    for (int key = 0; key < BOARD_KEY_COUNT; ++key) {
        s_changed_us[key] = esp_timer_get_time();
    }
    s_ready = true;
    ESP_LOGI(TAG, "Keys ready: K0=GPIO0 low, K1=AW9523 P0_0 low, K2=AW9523 P0_1 high; pressed=0x%x",
             (unsigned)s_stable);
}

uint32_t board_keys_level(void)
{
    return s_stable;
}

uint32_t board_keys_poll(void)
{
    if (!s_ready) return 0;

    uint32_t valid;
    const uint32_t raw = sample_raw(&valid);
    const int64_t now = esp_timer_get_time();
    const uint32_t prev = s_stable;
    for (int key = 0; key < BOARD_KEY_COUNT; ++key) {
        const uint32_t bit = BOARD_KEY_MASK(key);
        if (!(valid & bit)) {
            /* An unavailable sample proves neither press nor release. Discard
               pending debounce time, keep the accepted state, and let K0 work. */
            s_raw_candidate = (s_raw_candidate & ~bit) | (s_stable & bit);
            s_changed_us[key] = now;
        } else if ((raw ^ s_raw_candidate) & bit) {
            s_raw_candidate = (s_raw_candidate & ~bit) | (raw & bit);
            s_changed_us[key] = now;
        } else if (now - s_changed_us[key] >= BOARD_KEY_DEBOUNCE_US) {
            s_stable = (s_stable & ~bit) | (raw & bit);
        }
    }
    /* Latch falling edges for board_keys_released(); OR so a skipped read still sees them. */
    s_release_edges |= (uint32_t)(prev & ~s_stable);
    return (uint32_t)(s_stable & ~prev); /* rising edges = newly pressed */
}

uint32_t board_keys_released(void)
{
    const uint32_t edges = s_release_edges;
    s_release_edges = 0;
    return edges;
}
