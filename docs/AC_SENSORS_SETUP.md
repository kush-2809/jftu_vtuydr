# SmartTank AC monitoring — hardware staged, mains disconnected

## Modules identified from user photos
- **Voltage**: ZMPT101B transformer-based AC voltage sensing module (PCB marked `AC_Voltage_LM358_V3`, blue trim potentiometer, screw terminal, pins `VCC OUT GND GND`).
- **Current**: **ACS712-30A**, as confirmed by the owner (pins `VCC OUT GND`, separate high-current conductor terminals). Typical sensitivity **66 mV/A** at 5 V supply; final calibration must use the specific sensor.

## Implemented now
- `AcMonitor.h/.cpp` is the dedicated future sampling interface. It **does not assign pins, read ADC, or switch a relay**.
- `Telemetry.cpp` exposes `NAN` for both unconnected sensors.
- System Info API reports `null` measurement fields and `Not connected` statuses.
- Portal System and TFT Telemetry show the individual sensor names/status. Other diagnostics remain unchanged.
- No user preferences/thresholds, display pins, LoRa connections, SSR controls, factory reset behavior or flash partitions were changed.

## Important hardware limitations
1. On the existing ESP32-S3 board, ADC1 GPIO1–10 are largely used: GPIO1 touch, GPIO2 SSR, GPIO4–6 encoder, GPIO7–10 TFT. The remaining GPIO3 is an **ESP32-S3 strapping pin** and is not an appropriate casual replacement for two independent analog channels. ADC2 GPIO11–20 are committed to TFT/LoRa in this project. Do not change these pin assignments without a complete wiring review.
2. These sensor breakout boards are commonly operated from **5 V** and can produce analog output voltages **higher than 3.3 V**. Never connect their OUT directly to an ESP32 3.3 V ADC until the actual board's entire possible output swing is verified and appropriately conditioned/clamped.
3. ACS712-30A output senses current through **separate large conductor terminals**. At 5 V supply its typical zero-current midpoint is ~2.5 V with sensitivity 66 mV/A. A 100 W resistive bulb at 230 V draws ~0.435 A RMS (approximately 29 mV RMS at the sensor output), making noise and ADC resolution important. This calculation is illustrative only; LED or non-resistive loads have different current and power factor.
4. The ZMPT101B module has **mains-voltage terminals**. Bare PCB, trim pot and screw terminals are unsuitable for live touch or uncovered desk tests. Its gain pot must not be used as a substitute for isolation / voltage-limit design.
5. For both channels, calculate true RMS from appropriately sampled, biased AC waveforms using validated calibration; instantaneous `analogRead()` is **not** a real AC voltage/current measurement. Power factor/real power cannot be inferred by multiplying RMS voltage × RMS current.
6. Proposed **future** ADC interface: an ADS1115 breakout operating at **3.3 V**, connected on an **I²C bus using ESP32-S3 GPIO21 (SDA) and GPIO47 (SCL)**, subject to final board-specific checks. Each conditioned sensor output uses its own ADC channel (e.g. A0 for ZMPT101B and A1 for ACS712-30A). This design uses **two ESP GPIO signal pins** (SDA/SCL), not one, plus a **common low-voltage ground** between the isolated sensor adapter, conditioning interface, ADS1115, and ESP32. The external supply must be isolated and regulated. The ADS1115 *cannot* safely accept 5 V sensor output when powered at 3.3 V; use correctly engineered scaling, limits, and calibration. Its sequential samples are suitable only for approximate RMS monitoring at 50 Hz and are **not** a simultaneous-sampling real-power meter.
7. Existing pump protection **must not depend** on these optional measurement modules unless separately designed and tested.

## Acceptance criteria before enabling live reads
- Current-module range confirmed by owner: ACS712-30A (66 mV/A nominal); verify physical chip marking before wiring.
- Measurement output safely fits the selected ADC's input limits under all expected conditions.
- Isolation/grounding/wiring reviewed and enclosure/overcurrent protection designed by a qualified person.
- Calibrate zero offsets, AC RMS gain and noise floor using safe test equipment.
- Confirm that missing sensor, overload, disconnected ADC and implausible readings all report `null` / fault rather than fake zero.
- Test first with no mains power and no pump/SSR AC load connected.

**Current firmware deliberately has no live AC measurement driver enabled.** This document is not an instruction to wire mains.


## RTC added later — planning only, no code or wires
The pictured board is an **HW-111 DS1307-style RTC module** with I²C and coin-cell holder. Its IC top marking should be confirmed before wiring. A DS1307 requires approximately **5 V** power and common RTC modules pull SDA/SCL up to the RTC supply. **Never attach 5 V I²C pull-ups directly to ESP32-S3 GPIOs**. If the RTC is installed on the same I²C bus as a 3.3 V ADC, a proper two-way 3.3V↔5V level shifter is required; verify battery-charge circuitry and cell compatibility before fitting a coin cell. DS3231 at 3.3 V may be a simpler alternative in the future. The SmartTank RTC driver has **not** been implemented.

## Why one OUT wire alone is insufficient
A single sensor signal wire connected to the ESP32 without a shared ground or suitable galvanically isolated receiver has no defined analog reference and will not provide valid measurements. Two independent analog signals also need two ADC inputs, or an external ADC with an I²C/SPI interface. This project will **not** attach 5 V sensor OUT pins directly to ESP32-S3 GPIOs, even during an unpowered-mains bench test.
