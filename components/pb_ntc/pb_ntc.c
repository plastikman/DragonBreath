// SPDX-License-Identifier: MIT
// See docs/NTC_CONVERSION.md for the full reverse-engineering derivation.
#include "pb_ntc.h"
#include "pb_board.h"

#include <math.h>
#include <stdbool.h>
#include <string.h>
#include <stdatomic.h>
#include "esp_log.h"
#include "nvs.h"
#ifdef CONFIG_PB_DEVBOARD_SAFE
#include "freertos/FreeRTOS.h"
#else
#include "pb_ntc_curve.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#endif

static const char *TAG = "pb_ntc";

// --- Per-channel calibration offset (shared by both backends) ----------------
// Stored as centi-°C, hard-clamped to ±(PB_NTC_OFFSET_MAX_C*100). Written by the
// HTTP task and read by the control task on every sample, so it is atomic. The
// offset is added to both conversions before averaging. Raw-count fault
// thresholds are unaffected — calibration cannot touch the fail-closed logic.
#define PB_NTC_NVS_NS       "app_nvs"
#define PB_NTC_KEY_OFF_CH   "ntc_off_ch"    // i32 centi-°C, chamber
#define PB_NTC_KEY_OFF_PTC  "ntc_off_ptc"   // i32 centi-°C, PTC
#define PB_NTC_KEY_SWAP     "ntc_swap"      // u8 bool, exchange the chamber/PTC JST input channels
// PB_NTC_OFFSET_CENTI_MAX + pb_ntc_clamp_offset_centi() live in pb_ntc.h so the
// loader, the setter and the host test all share one bound / one clamp.

static _Atomic int s_offset_centi[2];       // [PB_NTC_CHAMBER], [PB_NTC_PTC]
static _Atomic bool s_swap_configured;      // requested/persisted choice shown in Settings
static _Atomic bool s_swap_active;          // boot-latched choice used by the sensor read path

static int ntc_source_index(pb_ntc_channel_t ch)
{
    return atomic_load(&s_swap_active) ? 1 - (int)ch : (int)ch;
}

static float ntc_offset_c(pb_ntc_channel_t ch)
{
    if (ch < PB_NTC_CHAMBER || ch > PB_NTC_PTC) return 0.0f;
    return (float)atomic_load(&s_offset_centi[ch]) / 100.0f;
}

void pb_ntc_load_calibration(void)
{
    int32_t ch_centi = 0, ptc_centi = 0;
    uint8_t swap = 0;
    nvs_handle_t h;
    if (nvs_open(PB_NTC_NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        int32_t v;
        if (nvs_get_i32(h, PB_NTC_KEY_OFF_CH,  &v) == ESP_OK) ch_centi  = v;
        if (nvs_get_i32(h, PB_NTC_KEY_OFF_PTC, &v) == ESP_OK) ptc_centi = v;
        (void)nvs_get_u8(h, PB_NTC_KEY_SWAP, &swap);
        nvs_close(h);
    }
    // Clamp on load through the SAME shared clamp as the setter: a corrupt /
    // out-of-range stored value must clamp to ±5 °C, never be applied raw.
    ch_centi  = pb_ntc_clamp_offset_centi((int)ch_centi);
    ptc_centi = pb_ntc_clamp_offset_centi((int)ptc_centi);
    atomic_store(&s_offset_centi[PB_NTC_CHAMBER], (int)ch_centi);
    atomic_store(&s_offset_centi[PB_NTC_PTC],     (int)ptc_centi);
    atomic_store(&s_swap_configured, swap != 0);
    atomic_store(&s_swap_active, swap != 0);
    ESP_LOGI(TAG, "calibration loaded: chamber=%+.2fC ptc=%+.2fC",
             ch_centi / 100.0, ptc_centi / 100.0);
    ESP_LOGI(TAG, "thermistor channel mapping: %s",
             swap ? "swapped" : "normal");
}

bool pb_ntc_get_swap_thermistors(void)
{
    return atomic_load(&s_swap_configured);
}

bool pb_ntc_get_swap_thermistors_active(void)
{
    return atomic_load(&s_swap_active);
}

esp_err_t pb_ntc_set_swap_thermistors(bool swap)
{
    // Persist the requested selection but leave the live ADC mapping unchanged.
    // The control task can therefore never see its sensor identities change
    // while heating; app_main latches the new mapping before starting that task.
    nvs_handle_t h;
    esp_err_t err = nvs_open(PB_NTC_NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_set_u8(h, PB_NTC_KEY_SWAP, swap ? 1 : 0);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    if (err != ESP_OK) return err;
    atomic_store(&s_swap_configured, swap);
    ESP_LOGI(TAG, "thermistor mapping set to %s (reboot required)",
             swap ? "swapped" : "normal");
    return ESP_OK;
}

esp_err_t pb_ntc_set_offset_c(pb_ntc_channel_t ch, float offset_c)
{
    if (ch < PB_NTC_CHAMBER || ch > PB_NTC_PTC) return ESP_ERR_INVALID_ARG;
    float clamped = pb_ntc_clamp_offset_c(offset_c);          // ±5 °C hard bound
    int centi = pb_ntc_clamp_offset_centi((int)lroundf(clamped * 100.0f));

    // Persist FIRST; only update the live RAM offset once the write commits, so a
    // failed save leaves RAM and NVS consistent (both unchanged) and the caller
    // learns the value was NOT saved instead of getting a false success.
    nvs_handle_t h;
    esp_err_t err = nvs_open(PB_NTC_NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "calibration offset ch%d NOT saved: nvs_open %s",
                 (int)ch, esp_err_to_name(err));
        return err;
    }
    err = nvs_set_i32(h, ch == PB_NTC_CHAMBER ? PB_NTC_KEY_OFF_CH
                                              : PB_NTC_KEY_OFF_PTC, centi);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "calibration offset ch%d NOT saved: %s",
                 (int)ch, esp_err_to_name(err));
        return err;
    }
    atomic_store(&s_offset_centi[ch], centi);
    ESP_LOGI(TAG, "calibration offset ch%d set to %+.2f C", (int)ch, (double)clamped);
    return ESP_OK;
}

float pb_ntc_get_offset_c(pb_ntc_channel_t ch) { return ntc_offset_c(ch); }

#ifdef CONFIG_PB_DEVBOARD_SAFE

static portMUX_TYPE s_hil_mux = portMUX_INITIALIZER_UNLOCKED;
static float s_hil_temp[2];
static pb_ntc_status_t s_hil_status[2];
static pb_ntc_status_t s_last_status[2];
static bool s_ready;

void pb_ntc_hil_reset(void)
{
    taskENTER_CRITICAL(&s_hil_mux);
    for (int i = 0; i < 2; ++i) {
        s_hil_temp[i] = 25.0f;
        s_hil_status[i] = PB_NTC_OK;
        s_last_status[i] = PB_NTC_OK;
    }
    taskEXIT_CRITICAL(&s_hil_mux);
}

void pb_ntc_hil_set(pb_ntc_channel_t ch, pb_ntc_status_t status, float temp_c)
{
    if (ch < PB_NTC_CHAMBER || ch > PB_NTC_PTC) return;
    taskENTER_CRITICAL(&s_hil_mux);
    s_hil_status[ch] = status;
    s_hil_temp[ch] = temp_c;
    s_last_status[ch] = status;
    taskEXIT_CRITICAL(&s_hil_mux);
}

esp_err_t pb_ntc_init(void)
{
    pb_ntc_hil_reset();
    s_ready = true;
    ESP_LOGW(TAG, "safe dev-board backend: ADC disabled; temperatures default to nominal");
    return ESP_OK;
}

pb_ntc_status_t pb_ntc_read(pb_ntc_channel_t ch, float *out_c, float *out_protection_c)
{
    if (!s_ready || ch < PB_NTC_CHAMBER || ch > PB_NTC_PTC) {
        if (out_c) *out_c = NAN;
        if (out_protection_c) *out_protection_c = NAN;
        return PB_NTC_UNINIT;
    }
    int source = ntc_source_index(ch);
    taskENTER_CRITICAL(&s_hil_mux);
    pb_ntc_status_t status = s_hil_status[source];
    float temp_c = status == PB_NTC_OK ? s_hil_temp[source] : NAN;
    s_last_status[ch] = status;
    taskEXIT_CRITICAL(&s_hil_mux);
    if (status == PB_NTC_OK) temp_c += ntc_offset_c(ch);   // apply calibration
    if (out_c) *out_c = temp_c;
    if (out_protection_c) *out_protection_c = temp_c;
    return status;
}

pb_ntc_status_t pb_ntc_last_status(pb_ntc_channel_t ch)
{
    if (ch < PB_NTC_CHAMBER || ch > PB_NTC_PTC) return PB_NTC_UNINIT;
    taskENTER_CRITICAL(&s_hil_mux);
    pb_ntc_status_t status = s_last_status[ch];
    taskEXIT_CRITICAL(&s_hil_mux);
    return status;
}

float pb_ntc_smoothed_c(pb_ntc_channel_t ch)
{
    if (!s_ready || ch < PB_NTC_CHAMBER || ch > PB_NTC_PTC) return NAN;
    int source = ntc_source_index(ch);
    taskENTER_CRITICAL(&s_hil_mux);
    float temp_c = s_hil_status[source] == PB_NTC_OK ? s_hil_temp[source] : NAN;
    taskEXIT_CRITICAL(&s_hil_mux);
    if (isfinite(temp_c)) temp_c += ntc_offset_c(ch);   // apply calibration
    return temp_c;
}

float pb_ntc_smoothed_protection_c(pb_ntc_channel_t ch)
{
    return pb_ntc_smoothed_c(ch);
}

// The dev-board HIL profile has no Rref strap (temperatures are injected, not
// divider-derived). Report the nominal V1.0.1 reference so callers that read it
// (e.g. the heater foldback per-Rref thresholds) link and get a sane value. This
// also fixes an undefined-reference link error in the HIL build.
int pb_ntc_rref_kohm(void) { return 82; }

#else

// Low-side NTC divider supply K in Rntc = Rref*V/(K-V) = the ~3.3 V rail.
// (The RE report's 0.1 V was wrong; on hardware the pin sits ~1.6 V at ambient.)
// HW check 2026-07-21: reads ~33 C while the room is 25-26 C, which is correct —
// the chamber had been running at 65 C <1 h earlier, so residual heat in the
// enclosure/heater mass keeps the sensor above room air (sensor != room temp).
// So the standard 3.3 V rail is the right constant, no fudge factor. TODO: for a
// rigorous absolute check, compare against a probe co-located with the NTC at a
// steady drying temp.
// PB_NTC_VSUPPLY_V and the raw-count fault thresholds now live in pb_ntc.h so the
// pure pb_ntc_classify() helper and this read path share one definition.
#define PB_AVG_WINDOW     5

static adc_oneshot_unit_handle_t s_adc;
static adc_cali_handle_t s_cali[2];
static int s_rref_kohm;
static bool s_ready;

// moving-average state per channel
static float s_win[2][PB_AVG_WINDOW];
static float s_protection_win[2][PB_AVG_WINDOW];
static int   s_win_cnt[2];
static int   s_win_idx[2];
static pb_ntc_status_t s_last_status[2] = { PB_NTC_UNINIT, PB_NTC_UNINIT };

static const adc_channel_t s_chan[2] = { PB_ADC_CH_CHAMBER, PB_ADC_CH_PTC };

static void push_average(pb_ntc_channel_t ch, float temp_c, float protection_c)
{
    s_win[ch][s_win_idx[ch]] = temp_c;
    s_protection_win[ch][s_win_idx[ch]] = protection_c;
    s_win_idx[ch] = (s_win_idx[ch] + 1) % PB_AVG_WINDOW;
    if (s_win_cnt[ch] < PB_AVG_WINDOW) s_win_cnt[ch]++;
}

esp_err_t pb_ntc_init(void)
{
    s_rref_kohm = pb_board_rref_kohm();

    adc_oneshot_unit_init_cfg_t unit_cfg = { .unit_id = PB_ADC_UNIT };
    esp_err_t err = adc_oneshot_new_unit(&unit_cfg, &s_adc);
    if (err != ESP_OK) return err;

    // 12dB atten matches the stock config; curve-fitting is available on the C3.
    adc_oneshot_chan_cfg_t chan_cfg = {
        .atten = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_12,
    };
    for (int i = 0; i < 2; i++) {
        err = adc_oneshot_config_channel(s_adc, s_chan[i], &chan_cfg);
        if (err != ESP_OK) return err;

        adc_cali_curve_fitting_config_t cali_cfg = {
            .unit_id = PB_ADC_UNIT,
            .chan = s_chan[i],
            .atten = ADC_ATTEN_DB_12,
            .bitwidth = ADC_BITWIDTH_12,
        };
        err = adc_cali_create_scheme_curve_fitting(&cali_cfg, &s_cali[i]);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "cali init failed on ch%d: %s", i, esp_err_to_name(err));
            return err;
        }
        s_win_cnt[i] = 0;
        s_win_idx[i] = 0;
    }
    s_ready = true;
    ESP_LOGI(TAG, "init ok (Rref=%d kOhm, Vsupply=%.2f V)", s_rref_kohm, PB_NTC_VSUPPLY_V);
    return ESP_OK;
}

// The divider reference resistor resolved at init (82 or 33 kOhm). Exposed for
// diagnostics: a board whose GPIO19 strap floats comes up at the fail-safe default,
// and seeing this value confirms which branch was selected. 0 before pb_ntc_init().
int pb_ntc_rref_kohm(void) { return s_rref_kohm; }

pb_ntc_status_t pb_ntc_read(pb_ntc_channel_t ch, float *out_c, float *out_protection_c)
{
    if (ch < PB_NTC_CHAMBER || ch > PB_NTC_PTC) {
        if (out_c) *out_c = NAN;
        if (out_protection_c) *out_protection_c = NAN;
        return PB_NTC_UNINIT;
    }
    int source = ntc_source_index(ch);
    pb_ntc_status_t st = PB_NTC_UNINIT;
    float t = NAN;
    float protection_c = NAN;

    do {
        if (!s_ready) { st = PB_NTC_UNINIT; break; }
        int raw = 0;
        if (ch == PB_NTC_PTC) {
            int samples[3];
            bool samples_ok = true;
            for (size_t i = 0; i < sizeof samples / sizeof samples[0]; i++) {
                if (adc_oneshot_read(s_adc, s_chan[source], &samples[i]) != ESP_OK) {
                    samples_ok = false;
                    break;
                }
            }
            if (!samples_ok) { st = PB_NTC_UNINIT; break; }
            raw = pb_ntc_median3(samples[0], samples[1], samples[2]);
        } else if (adc_oneshot_read(s_adc, s_chan[source], &raw) != ESP_OK) {
            st = PB_NTC_UNINIT;
            break;
        }
        int mv = 0;
        if (adc_cali_raw_to_voltage(s_cali[source], raw, &mv) != ESP_OK) { st = PB_NTC_UNINIT; break; }
        float v = (float)mv / 1000.0f;               // volts at the pin
        st = pb_ntc_classify(raw, v);                // shared open/short/rail ladder
        if (st != PB_NTC_OK) break;
        float r_kohm = pb_ntc_resistance_kohm(s_rref_kohm, mv);
        float offset_c = ntc_offset_c(ch);
        t = pb_ntc_corrected_c(r_kohm, offset_c);
        protection_c = pb_ntc_protection_c(r_kohm, offset_c);
        push_average(ch, t, protection_c);
        st = PB_NTC_OK;
    } while (0);

    s_last_status[ch] = st;
    if (out_c) *out_c = t;
    if (out_protection_c) *out_protection_c = protection_c;
    return st;
}

pb_ntc_status_t pb_ntc_last_status(pb_ntc_channel_t ch) { return s_last_status[ch]; }

static float average_window(pb_ntc_channel_t ch, const float window[2][PB_AVG_WINDOW])
{
    if (!s_ready || ch < PB_NTC_CHAMBER || ch > PB_NTC_PTC || s_win_cnt[ch] == 0) return NAN;
    float sum = 0.0f;
    for (int i = 0; i < s_win_cnt[ch]; i++) sum += window[ch][i];
    return sum / (float)s_win_cnt[ch];
}

float pb_ntc_smoothed_c(pb_ntc_channel_t ch)
{
    return average_window(ch, s_win);
}

float pb_ntc_smoothed_protection_c(pb_ntc_channel_t ch)
{
    return average_window(ch, s_protection_win);
}

#endif
