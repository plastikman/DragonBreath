// SPDX-License-Identifier: MIT
#pragma once

#include <math.h>
#include "pb_ntc.h"

// Median filter for three raw ADC conversions. A single isolated conversion
// spike cannot move the selected sample, while two agreeing hot samples can.
static inline int pb_ntc_median3(int a, int b, int c)
{
    if (a > b) { int t = a; a = b; b = t; }
    if (b > c) { int t = b; b = c; c = t; }
    if (a > b) { int t = a; a = b; b = t; }
    return b;
}

// R/T table, reverse-engineered verbatim from DROM @0x3c0e6638.
// Index i corresponds to temperature (PB_RT_TEMP_BASE + i) degrees C.
// Resistance (kOhm) is monotonically decreasing with temperature.
#define PB_RT_TEMP_BASE   10
static const float PB_RT_R_KOHM[] = {
    198.7f,189.4f,180.7f,172.4f,164.5f,157.0f,149.9f,143.2f,136.8f,130.7f, // 10-19
    124.9f,119.4f,114.2f,109.2f,104.5f,100.0f, 95.7f, 91.6f, 87.8f, 84.1f, // 20-29
     80.6f, 77.2f, 74.0f, 70.9f, 68.0f, 65.3f, 62.6f, 60.1f, 57.7f, 55.4f, // 30-39
     53.2f, 51.1f, 49.1f, 47.2f, 45.3f, 43.6f, 41.9f, 40.3f, 38.8f, 37.3f, // 40-49
     35.9f, 34.5f, 33.2f, 32.0f, 30.8f, 29.7f, 28.6f, 27.6f, 26.6f, 25.6f, // 50-59
     24.7f, 23.8f, 23.0f, 22.2f, 21.4f, 20.6f, 19.9f, 19.2f, 18.6f, 17.9f, // 60-69
     17.3f, 16.7f, 16.2f, 15.6f, 15.1f, 14.6f, 14.1f, 13.6f, 13.2f, 12.8f, // 70-79
     12.4f, 12.0f, 11.6f, 11.2f, 10.9f, 10.5f, 10.2f,  9.9f,  9.6f,  9.3f, // 80-89
      9.0f,  8.7f,  8.4f,  8.2f,  7.9f,  7.7f,  7.4f,  7.2f,  7.0f,  6.8f, // 90-99
      6.6f,  6.4f,  6.2f,  6.0f,  5.9f,  5.7f,  5.5f,  5.4f,  5.2f,  5.1f, // 100-109
      4.9f,  4.8f,  4.7f,  4.5f,  4.4f,  4.3f,  4.2f,  4.1f,  3.9f,  3.8f, // 110-119
      3.7f,  3.6f,  3.5f,  3.4f,  3.3f,  3.2f,                            // 120-125
};
#define PB_RT_N ((int)(sizeof(PB_RT_R_KOHM) / sizeof(PB_RT_R_KOHM[0])))

// The old curve started at 12 C and ended at the 3.4 kOhm entry.
#define PB_RT_PROTECTION_BASE 12
#define PB_RT_PROTECTION_N    (PB_RT_N - 2)

static inline float pb_ntc_interpolate_c(float resistance_kohm, int base, int count)
{
    if (resistance_kohm >= PB_RT_R_KOHM[0]) return (float)base;
    if (resistance_kohm <= PB_RT_R_KOHM[count - 1]) return (float)(base + count - 1);
    for (int i = 0; i < count - 1; i++) {
        float high = PB_RT_R_KOHM[i];
        float low = PB_RT_R_KOHM[i + 1];
        if (resistance_kohm <= high && resistance_kohm >= low)
            return (float)(base + i) + (high - resistance_kohm) / (high - low);
    }
    return NAN;
}

static inline float pb_ntc_resistance_kohm(int rref_kohm, int millivolts)
{
    float v = (float)millivolts / 1000.0f;
    return (float)rref_kohm * v / (PB_NTC_VSUPPLY_V - v);
}

static inline float pb_ntc_corrected_c(float resistance_kohm, float offset_c)
{
    return pb_ntc_interpolate_c(resistance_kohm, PB_RT_TEMP_BASE, PB_RT_N) + offset_c;
}

// Preserve the released resistance thresholds, including saved calibration
// and foldback settings. Use the original arithmetic and clamp endpoints.
static inline float pb_ntc_protection_c(float resistance_kohm, float offset_c)
{
    return pb_ntc_interpolate_c(resistance_kohm, PB_RT_PROTECTION_BASE,
                                PB_RT_PROTECTION_N) + offset_c;
}
