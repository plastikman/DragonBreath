# Panda Breath (ESP32-C3) — NTC ADC→Temperature conversion, fully reversed

> **⚠️ HARDWARE CORRECTION (2026-07-21).** This report's `Vrail = 0.1 V` divider
> constant is **wrong**. On real hardware the ADC pin sits ~1.6 V at ambient, so
> the constant `K` in `Rntc = Rref·V/(K−V)` is the **~3.3 V supply**, not 0.1 V.
> The divider formula and 82/33 kΩ `Rref` strap were correct. Section 3
> records a separate correction to the table indexing. Validated on device: with
> `K = 3.3 V` the chamber NTC read **33.0 °C**, matching the printer's extruder
> thermistors (33.0 °C) exactly. The firmware uses `PB_NTC_VSUPPLY_V = 3.3f`
> (`components/pb_ntc/include/pb_ntc.h`). **The formulas and reproduction configs
> below have been updated to `3.3 V`; the original `0.1 V` DROM finding is retained
> only as a decompile note.**

Target: chamber NTC (GPIO0 / ADC1_CH0) and PTC-element NTC (GPIO1 / ADC1_CH1).
Both channels use the **identical** conversion. All float math is soft-float ROM
libgcc (`__mulsf3`, `__subsf3`, `__divsf3`, `__floatsisf`, `__fixunssfsi`), verified
against `esp32c3.rom.libgcc.ld` with the −8 address correction applied to every
absolute ROM target.

---

## 1. The exact formula

```
V      = ADC pin voltage, in VOLTS   (calibrated: adc_oneshot_read -> adc_cali_raw_to_voltage / 1000)
Rref   = 82.0  (kOhm)   [board variant A, GPIO19 = 0]   OR   33.0 (kOhm) [variant B, GPIO19 = 1]
Vsupply = 3.3  (V)      [stock uses 3300 mV at DROM address 0x3c0e681c]

Rntc_kOhm = Rref * V / (Vsupply - V)         <-- low-side NTC divider, solved for Rntc

temp_C    = table_lookup(Rntc_kOhm)         <-- nearest entry in the R/T table, returns temp
temp_out  = mean of the last <=5 successive temp_C readings   (5-sample moving average)
```

`temp_out` is finally converted to an unsigned byte (`__fixunssfsi`, i.e. truncation)
and stored to `*0x3fc9ca80` (chamber) or `*0x3fc9ca81` (PTC, when mode `*0x3fc9ca78 == 1`).

### Stock 1.0.4 binary cross-check

The first segment's file data starts at `0x20` and loads at `0x3c0e0020`.
The table at `0x3c0e6638` therefore starts at file offset `0x6638`.
Both thermistor paths call the nearest-entry lookup at `0x4200c91a` and
then execute `c.addi a0, 10` at `0x4200ccea` and `0x4200ce68` respectively.
The divider constant at `0x3c0e681c` is 3300.0 as a float.

---

## 2. The divider model

Low-side NTC (thermistor from ADC node to GND, series resistor `Rref` from the rail to
the node), rearranged to give the thermistor resistance:

```
Rntc = Rref * V / (Vrail − V)
```

* `Rref` = **82 kOhm** (or 33 kOhm) — the fixed series resistor, in kOhm. Selected at
  boot by reading **GPIO19** (`fcn.4200cb32` → `gpio_get_level(19)`): level 0 → 82, level 1 → 33.
  This is a hardware-population strap; the 70 °C Panda Breath most likely reads **82 kOhm**
  (confirm empirically: the Rref that yields a sane room-temperature reading is correct).
* `Vsupply` = **3.3 V** (the divider top rail). **⚠️ SUPERSEDED MODEL BELOW:** this
  report originally read the rail as `Vrail = 0.1 V` and explained it with a ~33:1 ADC
  input-scaling theory (pin swings ~0–95 mV). That was **disproven on hardware** (see
  the HARDWARE CORRECTION at the top): the pin sits ~1.6 V at ambient and the operative
  constant is the **3.3 V** supply — there is no 33:1 scaling. Use `Vsupply = 3.3 V`.
  **What matters for reproduction: `V` and `Vsupply` share units (volts) and `V` is the
  actual calibrated pin voltage.**
* The table (`Rntc`) is in **kOhm**, so `Rref` must be in **kOhm** (82, not 82000).

The thermistor is a ~100 kOhm NTC (table: 100 kOhm at 25 °C,
doubling roughly every 15 °C — a standard R/T curve). The firmware uses a **lookup
table with nearest-entry selection**, NOT a beta/Steinhart log formula (confirmed: no
`logf/expf/powf/libm` anywhere in the image).

---

## 3. The R/T table (DROM @ 0x3c0e6638, little-endian float32)

Stock 1.0.4 uses all 116 entries with `temp_C = index + 10`. Including the
8-byte ESP image segment header in the address calculation pulled in the end of
the preceding `adc_init` string and its zero padding. Those bytes were mistaken
for two invalid table entries. DragonBreath through v1.1.21 used the first 114
resistances with a 12 °C base, giving a +2 °C bias at the shared entries.

```
temp_C : Rntc(kOhm)
 10:198.7  11:189.4  12:180.7  13:172.4  14:164.5  15:157.0  16:149.9  17:143.2
 18:136.8  19:130.7  20:124.9  21:119.4  22:114.2  23:109.2  24:104.5  25:100.0
 26: 95.7  27: 91.6  28: 87.8  29: 84.1  30: 80.6  31: 77.2  32: 74.0  33: 70.9
 34: 68.0  35: 65.3  36: 62.6  37: 60.1  38: 57.7  39: 55.4  40: 53.2  41: 51.1
 42: 49.1  43: 47.2  44: 45.3  45: 43.6  46: 41.9  47: 40.3  48: 38.8  49: 37.3
 50: 35.9  51: 34.5  52: 33.2  53: 32.0  54: 30.8  55: 29.7  56: 28.6  57: 27.6
 58: 26.6  59: 25.6  60: 24.7  61: 23.8  62: 23.0  63: 22.2  64: 21.4  65: 20.6
 66: 19.9  67: 19.2  68: 18.6  69: 17.9  70: 17.3  71: 16.7  72: 16.2  73: 15.6
 74: 15.1  75: 14.6  76: 14.1  77: 13.6  78: 13.2  79: 12.8  80: 12.4  81: 12.0
 82: 11.6  83: 11.2  84: 10.9  85: 10.5  86: 10.2  87:  9.9  88:  9.6  89:  9.3
 90:  9.0  91:  8.7  92:  8.4  93:  8.2  94:  7.9  95:  7.7  96:  7.4  97:  7.2
 98:  7.0  99:  6.8 100:  6.6 101:  6.4 102:  6.2 103:  6.0 104:  5.9 105:  5.7
106:  5.5 107:  5.4 108:  5.2 109:  5.1 110:  4.9 111:  4.8 112:  4.7 113:  4.5
114:  4.4 115:  4.3 116:  4.2 117:  4.1 118:  3.9 119:  3.8 120:  3.7 121:  3.6
122:  3.5 123:  3.4 124:  3.3 125:  3.2
```

Stock selects the nearest resistance. DragonBreath interpolates between entries.
The stock 1.0.4 divider uses 3300 mV from DROM address `0x3c0e681c`, equivalent
to the 3.3 V formula above.

On production boards, the corrected table feeds telemetry and local chamber
regulation. Heater trips, foldback, and cooldown airflow retain the released
conversion so they act at the same input after the table correction. Both paths
apply the saved calibration offset. See [issue #132](https://github.com/plastikman/DragonBreath/issues/132).

---

## 4. `*0x3fc9ca7c` and the input units

* `*0x3fc9ca7c` = **Rref** (the series resistor coefficient), an integer written once at
  boot in `fcn.4200cb32`: `82` if `gpio_get_level(19)==0`, else `33`. It is NOT a Vref or
  an ADC count.
* `*0x3fc9ca82` = raw-range fault flag from `fcn.4200ca8e`: raw>0xFFD → 2 (open/over-range),
  raw>0x14 → 0 (ok), else → 1 (short/under-range).
* `*0x3fc9ca88` = adc_oneshot handle, `*0x3fc9ca90` = adc_cali (curve-fit) handle,
  `*0x3fc9ca78` = mode (1 ⇒ PTC channel → stores to ca81).

**Units:** Stock uses calibrated millivolts for both the ADC reading and the
3300 mV divider constant. DragonBreath and the ESPHome examples below use
volts for both values.

---

## 5. Example inputs (Rref = 82 kΩ, supply = 3.3 V)

| ADC voltage | Thermistor resistance | Corrected temperature |
| --- | --- | --- |
| 1.813 V | ≈100 kΩ | ≈25 °C |
| 0.575 V | ≈17.3 kΩ | ≈70 °C |
| 0.214 V | ≈5.7 kΩ | ≈105 °C |

## 6. ESPHome config

### 6a. Recommended — one `adc` + a `lambda` that reproduces the firmware math exactly

Reads the pin voltage in volts, applies `Rntc = Rref*V/(3.3−V)`, then linear-interpolates
the firmware R/T table. Duplicate the block for GPIO1 (PTC). Set `RREF` to 82.0 or 33.0 to
match your board's GPIO19 strap.

```yaml
sensor:
  # ---------- CHAMBER NTC (GPIO0 / ADC1_CH0) ----------
  - platform: adc
    pin: GPIO0
    name: "Chamber ADC volts"
    id: chamber_adc_v
    attenuation: 12db         # full range for the 3.3 V divider
    update_interval: 1s
    internal: true            # raw voltage is intermediate

  - platform: template
    name: "Chamber Temperature"
    id: chamber_temp
    unit_of_measurement: "°C"
    accuracy_decimals: 1
    update_interval: 1s
    lambda: |-
      const float RREF    = 82.0f;   // kOhm  (82 if GPIO19=0, else 33)
      const float VSUPPLY = 3.3f;    // V  (divider top rail — see HARDWARE CORRECTION)
      float v = id(chamber_adc_v).state;               // volts at the pin
      if (isnan(v) || v <= 0.0f || v >= VSUPPLY) return NAN;
      float R = RREF * v / (VSUPPLY - v);              // Rntc in kOhm
      // firmware R/T table {temp_C, R_kOhm}, R decreasing with temp
      static const float RT[][2] = {
        {10,198.7f},{11,189.4f},{12,180.7f},{13,172.4f},{14,164.5f},{15,157.0f},
        {16,149.9f},{17,143.2f},{18,136.8f},{19,130.7f},{20,124.9f},{21,119.4f},
        {22,114.2f},{23,109.2f},{24,104.5f},{25,100.0f},{26,95.7f},{27,91.6f},
        {28,87.8f},{29,84.1f},{30,80.6f},{31,77.2f},{32,74.0f},{33,70.9f},
        {34,68.0f},{35,65.3f},{36,62.6f},{37,60.1f},{38,57.7f},{39,55.4f},
        {40,53.2f},{41,51.1f},{42,49.1f},{43,47.2f},{44,45.3f},{45,43.6f},
        {46,41.9f},{47,40.3f},{48,38.8f},{49,37.3f},{50,35.9f},{51,34.5f},
        {52,33.2f},{53,32.0f},{54,30.8f},{55,29.7f},{56,28.6f},{57,27.6f},
        {58,26.6f},{59,25.6f},{60,24.7f},{61,23.8f},{62,23.0f},{63,22.2f},
        {64,21.4f},{65,20.6f},{66,19.9f},{67,19.2f},{68,18.6f},{69,17.9f},
        {70,17.3f},{71,16.7f},{72,16.2f},{73,15.6f},{74,15.1f},{75,14.6f},
        {76,14.1f},{77,13.6f},{78,13.2f},{79,12.8f},{80,12.4f},{81,12.0f},
        {82,11.6f},{83,11.2f},{84,10.9f},{85,10.5f},{86,10.2f},{87,9.9f},
        {88,9.6f},{89,9.3f},{90,9.0f},{91,8.7f},{92,8.4f},{93,8.2f},
        {94,7.9f},{95,7.7f},{96,7.4f},{97,7.2f},{98,7.0f},{99,6.8f},
        {100,6.6f},{101,6.4f},{102,6.2f},{103,6.0f},{104,5.9f},{105,5.7f},
        {106,5.5f},{107,5.4f},{108,5.2f},{109,5.1f},{110,4.9f},{111,4.8f},
        {112,4.7f},{113,4.5f},{114,4.4f},{115,4.3f},{116,4.2f},{117,4.1f},
        {118,3.9f},{119,3.8f},{120,3.7f},{121,3.6f},{122,3.5f},{123,3.4f},
        {124,3.3f},{125,3.2f},
      };
      const int N = sizeof(RT)/sizeof(RT[0]);
      if (R >= RT[0][1])       return RT[0][0];         // clamp cold end (10 C)
      if (R <= RT[N-1][1])     return RT[N-1][0];       // clamp hot end  (125 C)
      for (int i = 0; i < N-1; i++) {
        float rhi = RT[i][1], rlo = RT[i+1][1];         // rhi > rlo
        if (R <= rhi && R >= rlo) {
          float f = (rhi - R) / (rhi - rlo);            // linear interp (0..1)
          return RT[i][0] + f * (RT[i+1][0] - RT[i][0]);
        }
      }
      return NAN;
    filters:
      - sliding_window_moving_average:      # mirrors the firmware 5-sample mean
          window_size: 5
          send_every: 1
```

For the **PTC channel**, copy both sensors with `pin: GPIO1`, ids `ptc_adc_v` /
`ptc_temp`, and reference `id(ptc_adc_v)` in the lambda. Same `RREF`, same table.

For **bit-exact** parity with the firmware (nearest-entry, integer °C) replace the
interpolation loop with a nearest-neighbour pick and `return roundf(...)`; the interpolated
version above is smoother and within <1 °C of the firmware everywhere.

### 6b. Alternative — stock `adc` + `resistance` + `ntc` platforms

`resistance` in **DOWNSTREAM** mode computes exactly `R = resistor * V/(reference_voltage − V)`,
which is the firmware formula. Then `ntc` fits a Steinhart-Hart curve through table points.
This is cleaner but approximates the table (still <~0.5 °C error since the table is itself a
smooth NTC curve).

```yaml
sensor:
  - platform: adc
    pin: GPIO0
    id: chamber_adc_v
    attenuation: 12db
    update_interval: 1s
    internal: true

  - platform: resistance
    sensor: chamber_adc_v
    id: chamber_ntc_r
    configuration: DOWNSTREAM
    resistor: 82kOhm            # = Rref  (33kOhm for GPIO19=1 boards)
    reference_voltage: 3.3V     # = Vsupply (see HARDWARE CORRECTION; NOT 0.1V)
    internal: true
    # NOTE: the ADC source above must use full-range attenuation (e.g. attenuation:
    # 12db) — the real pin sits ~1.6 V at ambient, not the ~0.1 V the superseded
    # 33:1-scaling model assumed. Cross-check against the firmware (components/pb_ntc).

  - platform: ntc
    sensor: chamber_ntc_r
    name: "Chamber Temperature"
    unit_of_measurement: "°C"
    calibration:
      - 100.0kOhm -> 25°C       # table idx15
      - 17.3kOhm  -> 70°C       # table idx60
      - 5.7kOhm   -> 105°C      # table idx95
    filters:
      - sliding_window_moving_average: { window_size: 5, send_every: 1 }
```
(Repeat for GPIO1/PTC with its own `resistance` + `ntc` pair.)

---

## 7. Confidence & unresolved items

**High confidence:**
* Formula `Rntc = Rref * V / (Vrail − V)`, `Vrail = 3.3 V`, table + nearest lookup,
  `temp = index + 10`, 5-sample moving average, and byte truncation.
* Full 116-entry R/T table extracted verbatim from DROM.
* `Rref` ∈ {82, 33} kOhm chosen by GPIO19 at boot.
* Both chamber and PTC channels use identical math.

**Ambiguities / to verify on hardware:**
1. **Which Rref (82 vs 33)** applies to *this* board — read GPIO19, or pick the value that
   makes room temperature read ~20–25 °C. 82 kOhm is the more likely default.
2. **ADC attenuation / calibration match.** The firmware relies on ESP-IDF curve-fit
   calibration; ESPHome must read the same pin with calibration enabled so its volts equal
   the firmware's calibrated voltage. Use full-range attenuation and check the
   reading against a known resistance before relying on it.
