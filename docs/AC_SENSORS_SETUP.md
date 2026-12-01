# SmartTank AC monitoring — hardware staged, mains disconnected

## Modules identified from user photos
- **Voltage**: ZMPT101B transformer-based AC voltage sensing module (PCB marked `AC_Voltage_LM358_V3`, blue trim potentiometer, screw terminal, pins `VCC OUT GND GND`).
- **Current**: ACS712-compatible Hall-effect AC/DC current sensing breakout (three-pin `VCC OUT GND`, two large conductor terminals). **Current sensitivity/version not confirmed**: ACS712 commonly comes in 5 A / 20 A / 30 A ratings; do not guess from generic board form factor.

## Implemented now
- `AcMonitor.h/.cpp` is the dedicated future sampling interface. It **does not assign pins, read ADC, or switch a relay**.
- `Telemetry.cpp` exposes `NAN` for both unconnected sensors.
- System Info API reports `null` measurement fields and `Not connected` statuses.
- Portal System and TFT Telemetry show the individual sensor names/status. Other diagnostics remain unchanged.
- No user preferences/thresholds, display pins, LoRa connections, SSR controls, factory reset behavior or flash partitions were changed.

## Important hardware limitations
1. On the existing ESP32-S3 board, ADC1 GPIO1–10 are largely used: GPIO1 touch, GPIO2 SSR, GPIO4–6 encoder, GPIO7–10 TFT. The remaining GPIO3 is an **ESP32-S3 strapping pin** and is not an appropriate casual replacement for two independent analog channels. ADC2 GPIO11–20 are committed to TFT/LoRa in this project. Do not change these pin assignments without a complete wiring review.
2. These sensor breakout boards are commonly operated from **5 V** and can produce analog output voltages **higher than 3.3 V**. Never connect their OUT directly to an ESP32 3.3 V ADC until the actual board's entire possible output swing is verified and appropriately conditioned/clamped.
3. An ACS712 output reflects current through its **separate large conductor terminals**, not VCC. The exact sensitivity and offset must be confirmed and calibrated. A 9 W load on 230 V is only ~39 mA nominal, often below the practical accuracy of common ACS712 breakout boards due to noise and resolution.
4. The ZMPT101B module has **mains-voltage terminals**. Bare PCB, trim pot and screw terminals are unsuitable for live touch or uncovered desk tests. Its gain pot must not be used as a substitute for isolation / voltage-limit design.
5. For both channels, calculate true RMS from appropriately sampled, biased AC waveforms using validated calibration; instantaneous `analogRead()` is **not** a real AC voltage/current measurement. Power factor/real power cannot be inferred by multiplying RMS voltage × RMS current.
6. Choose an external multi-channel ADC or energy metering IC (preferably one designed for simultaneous AC channels) and route it on approved spare digital GPIOs after reviewing pins, I2C/SPI bus, sample rate and isolation. Do **not** select new pins blindly.
7. Existing pump protection **must not depend** on these optional measurement modules unless separately designed and tested.

## Acceptance criteria before enabling live reads
- Exact module part-number/range confirmed (especially ACS712 5/20/30A).
- Measurement output safely fits the selected ADC's input limits under all expected conditions.
- Isolation/grounding/wiring reviewed and enclosure/overcurrent protection designed by a qualified person.
- Calibrate zero offsets, AC RMS gain and noise floor using safe test equipment.
- Confirm that missing sensor, overload, disconnected ADC and implausible readings all report `null` / fault rather than fake zero.
- Test first with no mains power and no pump/SSR AC load connected.

**Current firmware deliberately has no live AC measurement driver enabled.** This document is not an instruction to wire mains.
