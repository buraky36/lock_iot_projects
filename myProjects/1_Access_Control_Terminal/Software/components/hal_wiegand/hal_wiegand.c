#include "hal_wiegand.h"
#include "hw_config.h"
#include "driver/gpio.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "rom/ets_sys.h"
#include "esp_log.h"
#include <string.h>

static const char *TAG = "HAL_WIEGAND";

// Forward declarations from hal_shift_reg
void hal_shift_reg_set_wiegand_en(bool state);
bool hal_shift_reg_get_wiegand_en(void);

#define MAX_WG_BITS 512
// Standard Wiegand pulses are spaced 1000us-2000us apart with 40-100us LOW width.
// 250us shared D0/D1 lockout blocks rising-edge ringing and inter-wire crosstalk.
#define MIN_WG_PULSE_INTERVAL_US 250
// Stable LOW hold verification inside ISR to reject sub-15us EMI/TXS0102 glitches.
#define WG_MIN_STABLE_LOW_US 15
// Standard Wiegand inter-frame timeout (gap after last bit of card/QR).
#define WG_FRAME_TIMEOUT_US 25000

static portMUX_TYPE wg_spinlock = portMUX_INITIALIZER_UNLOCKED;

static volatile uint8_t wg_data_buf[MAX_WG_BITS / 8] = {0};
static volatile uint16_t wg_bit_count = 0;
static volatile int64_t wg_last_bit_time = 0;

static uint8_t wg_ready_data_buf[MAX_WG_BITS / 8] = {0};
static uint16_t wg_ready_bit_count = 0;
static volatile bool wg_available = false;

// Debug and Diagnostic Counters
static volatile uint32_t s_d0_pulses = 0;
static volatile uint32_t s_d1_pulses = 0;
static volatile int64_t s_last_d0_edge_time = 0;
static volatile int64_t s_last_d1_edge_time = 0;
static volatile int32_t s_last_d0_interval_us = 0;
static volatile int32_t s_min_d0_interval_us = 99999999;
static volatile int32_t s_max_d0_interval_us = 0;
static volatile int32_t s_d0_intervals[16] = {0};
static volatile uint8_t s_d0_interval_head = 0;
static volatile uint16_t s_last_bit_count = 0;
static volatile uint32_t s_last_card_id = 0;

static void IRAM_ATTR wiegand_handle_edge(uint8_t bit_val, gpio_num_t active_pin, gpio_num_t other_pin) {
    // Reject narrow EMI spikes, TXS0102 one-shot ringing, and common-mode dips
    ets_delay_us(WG_MIN_STABLE_LOW_US);
    if (gpio_get_level(active_pin) != 0 || gpio_get_level(other_pin) == 0) {
        return;
    }

    int64_t now = esp_timer_get_time();

    portENTER_CRITICAL_ISR(&wg_spinlock);
    if (bit_val == 0) {
        int32_t delta = (int32_t)(now - s_last_d0_edge_time);
        s_last_d0_edge_time = now;
        if (delta > 0 && delta < 10000000) {
            if (delta < s_min_d0_interval_us) s_min_d0_interval_us = delta;
            if (delta > s_max_d0_interval_us) s_max_d0_interval_us = delta;
            s_last_d0_interval_us = delta;
            s_d0_intervals[s_d0_interval_head & 0x0F] = delta;
            s_d0_interval_head++;
        }
    } else {
        s_last_d1_edge_time = now;
    }

    // Shared D0/D1 pulse-interval gate: D0 and D1 never occur simultaneously or <250us apart
    if ((wg_bit_count > 0 || wg_last_bit_time > 0) &&
        (now - wg_last_bit_time) < MIN_WG_PULSE_INTERVAL_US) {
        portEXIT_CRITICAL_ISR(&wg_spinlock);
        return;
    }

    if (bit_val == 0) {
        s_d0_pulses++;
    } else {
        s_d1_pulses++;
    }

    if (wg_bit_count < MAX_WG_BITS) {
        if (bit_val) {
            wg_data_buf[wg_bit_count / 8] |= (1 << (7 - (wg_bit_count % 8)));
        } else {
            wg_data_buf[wg_bit_count / 8] &= ~(1 << (7 - (wg_bit_count % 8)));
        }
        wg_bit_count++;
    }
    wg_last_bit_time = now;
    portEXIT_CRITICAL_ISR(&wg_spinlock);
}

static void IRAM_ATTR wiegand_d0_isr_handler(void* arg) {
    (void)arg;
    wiegand_handle_edge(0, PIN_WIEGAND_D0, PIN_WIEGAND_D1);
}

static void IRAM_ATTR wiegand_d1_isr_handler(void* arg) {
    (void)arg;
    wiegand_handle_edge(1, PIN_WIEGAND_D1, PIN_WIEGAND_D0);
}

void hal_wiegand_init(void) {
    ESP_LOGI(TAG, "Initializing Wiegand Controller HAL (D0: GPIO%d, D1: GPIO%d)...", PIN_WIEGAND_D0, PIN_WIEGAND_D1);

    esp_err_t err = gpio_install_isr_service(0);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "Failed to install GPIO ISR service: %s", esp_err_to_name(err));
    } else {
        ESP_LOGI(TAG, "GPIO ISR service ready (%s)", esp_err_to_name(err));
    }
    
    // Enable Level Shifter (U11 TXS0102) via Shift Register U2 QF
    hal_shift_reg_set_wiegand_en(true);
    bool oe_en = hal_shift_reg_get_wiegand_en();
    ESP_LOGI(TAG, "Shift Register WIEGAND_EN state: %s", oe_en ? "ACTIVE (1)" : "INACTIVE (0)");

    // Standard GPIO configuration for input with internal pull-up and falling-edge interrupt
    gpio_config_t io_conf = {
        .pin_bit_mask = (1ULL << PIN_WIEGAND_D0) | (1ULL << PIN_WIEGAND_D1),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_NEGEDGE,
    };
    esp_err_t cfg_err = gpio_config(&io_conf);
    if (cfg_err != ESP_OK) {
        ESP_LOGE(TAG, "gpio_config failed: %s", esp_err_to_name(cfg_err));
    }
    
    memset((void*)wg_data_buf, 0, sizeof(wg_data_buf));
    wg_bit_count = 0;
    wg_available = false;
    
    esp_err_t err_d0 = gpio_isr_handler_add(PIN_WIEGAND_D0, wiegand_d0_isr_handler, NULL);
    esp_err_t err_d1 = gpio_isr_handler_add(PIN_WIEGAND_D1, wiegand_d1_isr_handler, NULL);
    
    int d0_lvl = gpio_get_level(PIN_WIEGAND_D0);
    int d1_lvl = gpio_get_level(PIN_WIEGAND_D1);
    
    ESP_LOGI(TAG, "D0 ISR add: %s, D1 ISR add: %s", esp_err_to_name(err_d0), esp_err_to_name(err_d1));
    ESP_LOGI(TAG, "Wiegand Line Levels -> D0=%d, D1=%d (Normal Idle = 1, 1)", d0_lvl, d1_lvl);
    if (d0_lvl == 0 || d1_lvl == 0) {
        ESP_LOGW(TAG, "WARNING: One or both lines are LOW at boot! Check wiring/pullup/level translator!");
    }
}

// Reverse the 8 bits of a byte (bit 0 <-> bit 7, bit 1 <-> bit 6, etc.)
// Used to decode Wiegand QR streams where characters are sent LSB-first
static inline uint8_t reverse8(uint8_t b) {
    b = ((b & 0xF0) >> 4) | ((b & 0x0F) << 4);
    b = ((b & 0xCC) >> 2) | ((b & 0x33) << 2);
    b = ((b & 0xAA) >> 1) | ((b & 0x55) << 1);
    return b;
}

static bool wiegand_verify_parity(uint64_t raw_bits, uint16_t bit_count) {
    if (bit_count == 26) {
        int even_ones = __builtin_popcountll((raw_bits >> 13) & 0x1FFFULL);
        int odd_ones = __builtin_popcountll(raw_bits & 0x1FFFULL);
        return ((even_ones & 1) == 0) && ((odd_ones & 1) == 1);
    }
    if (bit_count == 34) {
        int even_ones = __builtin_popcountll((raw_bits >> 17) & 0x1FFFFULL);
        int odd_ones = __builtin_popcountll(raw_bits & 0x1FFFFULL);
        return ((even_ones & 1) == 0) && ((odd_ones & 1) == 1);
    }
    return false;
}

static bool wiegand_decode_strict_ascii(char *out_buf, size_t max_out, bool lsb_first) {
    if (!wg_available || wg_ready_bit_count < 16 || (wg_ready_bit_count % 8) != 0) {
        return false;
    }
    size_t byte_len = wg_ready_bit_count / 8;
    if (byte_len == 0 || byte_len >= max_out) {
        return false;
    }

    for (size_t b = 0; b < byte_len; b++) {
        uint8_t byte_val = 0;
        for (int bit = 0; bit < 8; bit++) {
            int bit_idx = (int)b * 8 + bit;
            if (wg_ready_data_buf[bit_idx / 8] & (1 << (7 - (bit_idx % 8)))) {
                byte_val |= (1 << (7 - bit));
            }
        }
        if (lsb_first) {
            byte_val = reverse8(byte_val);
        }
        // Strict 8-bit printable ASCII check (do not mask bit 7 or skip corrupted bytes)
        if (!((byte_val >= 0x20 && byte_val <= 0x7E) ||
              byte_val == '\r' || byte_val == '\n' || byte_val == '\t')) {
            return false;
        }
        out_buf[b] = (char)byte_val;
    }
    out_buf[byte_len] = '\0';
    return true;
}

uint16_t hal_wiegand_peek_bit_count(void) {
    if (!wg_available) return 0;
    return wg_ready_bit_count;
}

bool hal_wiegand_is_printable_string(void) {
    if (!wg_available || wg_ready_bit_count < 48 || (wg_ready_bit_count % 8) != 0) {
        return false;
    }
    char tmp_buf[(MAX_WG_BITS / 8) + 1];
    return wiegand_decode_strict_ascii(tmp_buf, sizeof(tmp_buf), false) ||
           wiegand_decode_strict_ascii(tmp_buf, sizeof(tmp_buf), true);
}

void hal_wiegand_flush(void) {
    portENTER_CRITICAL(&wg_spinlock);
    wg_available = false;
    wg_ready_bit_count = 0;
    memset(wg_ready_data_buf, 0, sizeof(wg_ready_data_buf));
    portEXIT_CRITICAL(&wg_spinlock);
}

bool hal_wiegand_available(void) {
    int64_t now = esp_timer_get_time();
    bool frame_ready = false;

    portENTER_CRITICAL(&wg_spinlock);
    if (wg_bit_count > 0 && (now - wg_last_bit_time) > WG_FRAME_TIMEOUT_US) {
        // Ignore incomplete fragments / noise bursts (< 24 bits)
        if (wg_bit_count < 24) {
            memset((void*)wg_data_buf, 0, sizeof(wg_data_buf));
            wg_bit_count = 0;
        } else {
            memcpy(wg_ready_data_buf, (const void*)wg_data_buf, sizeof(wg_data_buf));
            wg_ready_bit_count = wg_bit_count;
            memset((void*)wg_data_buf, 0, sizeof(wg_data_buf));
            wg_bit_count = 0;
            wg_available = true;
            frame_ready = true;
        }
    }
    portEXIT_CRITICAL(&wg_spinlock);

    if (frame_ready) {
        s_last_bit_count = wg_ready_bit_count;

        if (wg_ready_bit_count == 26 || wg_ready_bit_count == 34) {
            uint64_t tmp = 0;
            for (int i = 0; i < wg_ready_bit_count; i++) {
                tmp <<= 1;
                if (wg_ready_data_buf[i / 8] & (1 << (7 - (i % 8)))) {
                    tmp |= 1;
                }
            }
            if (!wiegand_verify_parity(tmp, wg_ready_bit_count)) {
                ESP_LOGW(TAG, "Wiegand %d-bit parity FAILED! Raw=0x%09llX (D0=%lu, D1=%lu) -> frame rejected",
                         wg_ready_bit_count, (unsigned long long)tmp,
                         (unsigned long)s_d0_pulses, (unsigned long)s_d1_pulses);
                hal_wiegand_flush();
                return false;
            }
            ESP_LOGI(TAG, "Wiegand %d-bit Packet OK: Raw=0x%09llX (D0=%lu, D1=%lu)",
                     wg_ready_bit_count, (unsigned long long)tmp,
                     (unsigned long)s_d0_pulses, (unsigned long)s_d1_pulses);
        } else if (wg_ready_bit_count >= 48 && (wg_ready_bit_count % 8 == 0) &&
                   hal_wiegand_is_printable_string()) {
            ESP_LOGI(TAG, "Wiegand String Packet OK (Bits: %d, D0=%lu, D1=%lu)",
                     wg_ready_bit_count, (unsigned long)s_d0_pulses, (unsigned long)s_d1_pulses);
        } else {
            ESP_LOGW(TAG, "Wiegand invalid/corrupted frame (Bits: %d, D0=%lu, D1=%lu) -> frame rejected",
                     wg_ready_bit_count, (unsigned long)s_d0_pulses, (unsigned long)s_d1_pulses);
            hal_wiegand_flush();
            return false;
        }
    }

    return wg_available;
}

uint32_t hal_wiegand_read(uint8_t *bits) {
    if (!wg_available) return 0;

    if (wg_ready_bit_count != 26 && wg_ready_bit_count != 34) {
        ESP_LOGW(TAG, "Rejected Wiegand ID read for invalid bit length (%d bits)", wg_ready_bit_count);
        hal_wiegand_flush();
        if (bits) *bits = 0;
        return 0;
    }

    uint64_t tmp = 0;
    for (int i = 0; i < wg_ready_bit_count; i++) {
        tmp <<= 1;
        if (wg_ready_data_buf[i / 8] & (1 << (7 - (i % 8)))) {
            tmp |= 1;
        }
    }

    if (!wiegand_verify_parity(tmp, wg_ready_bit_count)) {
        ESP_LOGW(TAG, "Rejected Wiegand ID read: parity mismatch (%d bits)", wg_ready_bit_count);
        hal_wiegand_flush();
        if (bits) *bits = 0;
        return 0;
    }

    uint32_t card_id = (wg_ready_bit_count == 26)
                           ? (uint32_t)((tmp >> 1) & 0xFFFFFFULL)
                           : (uint32_t)((tmp >> 1) & 0xFFFFFFFFULL);

    if (bits) *bits = (uint8_t)wg_ready_bit_count;
    wg_available = false;
    s_last_card_id = card_id;

    ESP_LOGI(TAG, "Wiegand Read: Card ID = %lu (Bits: %d)", (unsigned long)card_id, wg_ready_bit_count);

    return card_id;
}

bool hal_wiegand_read_string(char *out_str, size_t max_len, uint16_t *bit_len_out) {
    if (!wg_available || out_str == NULL || max_len == 0) return false;

    if (bit_len_out) *bit_len_out = wg_ready_bit_count;

    char cand[2][(MAX_WG_BITS / 8) + 1];
    bool valid[2] = {
        wiegand_decode_strict_ascii(cand[0], sizeof(cand[0]), true),  // LSB-first
        wiegand_decode_strict_ascii(cand[1], sizeof(cand[1]), false)  // MSB-first
    };

    int chosen = -1;
    int best_score = -1;
    for (int i = 0; i < 2; i++) {
        if (!valid[i]) continue;
        size_t len = strlen(cand[i]);
        while (len > 0 && (cand[i][len - 1] == '\r' || cand[i][len - 1] == '\n' || cand[i][len - 1] == ' ')) {
            cand[i][--len] = '\0';
        }
        int score = (int)len;
        if (len >= 3 && strcmp(cand[i] + len - 3, ",QR") == 0) {
            score += 1000;
        }
        if (score > best_score) {
            best_score = score;
            chosen = i;
        }
    }

    wg_available = false;
    if (chosen < 0 || strlen(cand[chosen]) == 0) {
        out_str[0] = '\0';
        return false;
    }

    strncpy(out_str, cand[chosen], max_len - 1);
    out_str[max_len - 1] = '\0';
    return true;
}

// Diagnostic getters
uint32_t hal_wiegand_get_d0_pulses(void) {
    return s_d0_pulses;
}

uint32_t hal_wiegand_get_d1_pulses(void) {
    return s_d1_pulses;
}

int32_t hal_wiegand_get_last_d0_interval(void) {
    return s_last_d0_interval_us;
}

int32_t hal_wiegand_get_min_d0_interval(void) {
    return (s_min_d0_interval_us == 99999999) ? 0 : s_min_d0_interval_us;
}

int32_t hal_wiegand_get_max_d0_interval(void) {
    return s_max_d0_interval_us;
}

void hal_wiegand_print_intervals(void) {
    printf("Last 16 D0 intervals (us): [");
    uint8_t h = s_d0_interval_head;
    for (int i = 0; i < 16; i++) {
        uint8_t idx = (h - 16 + i) & 0x0F;
        printf("%ld%s", (long)s_d0_intervals[idx], (i < 15) ? ", " : "");
    }
    printf("]\n");
}

uint16_t hal_wiegand_get_current_bits(void) {
    return wg_bit_count;
}

uint16_t hal_wiegand_get_last_bit_count(void) {
    return s_last_bit_count;
}

uint32_t hal_wiegand_get_last_card_id(void) {
    return s_last_card_id;
}

void hal_wiegand_reset_debug_counters(void) {
    portENTER_CRITICAL(&wg_spinlock);
    s_d0_pulses = 0;
    s_d1_pulses = 0;
    s_last_d0_edge_time = 0;
    s_last_d1_edge_time = 0;
    s_last_d0_interval_us = 0;
    s_min_d0_interval_us = 99999999;
    s_max_d0_interval_us = 0;
    s_d0_interval_head = 0;
    memset((void*)s_d0_intervals, 0, sizeof(s_d0_intervals));
    s_last_bit_count = 0;
    s_last_card_id = 0;
    wg_bit_count = 0;
    memset((void*)wg_data_buf, 0, sizeof(wg_data_buf));
    portEXIT_CRITICAL(&wg_spinlock);
}
