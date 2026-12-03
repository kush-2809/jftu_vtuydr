# SmartTank IoT Analytics — local first, optional Supabase

## Decision
Use **Supabase Postgres** for historical telemetry and dashboard queries, not motor control.
All pump and safety decisions remain entirely on the ESP32-S3. No remote client
or database query is permitted to bypass pump hardware interlocks.

The old branch `feature/secure-portal-ui` is intentionally preserved. All
changes here are isolated in `feature/iot-supabase-analytics`.

## Working Phase 1 (already implemented in this branch)
- Removed the unfinished AC sensor driver, header, documentation, TFT
  measurement rows and portal System cards; no ACS712 / ZMPT101B code is active.
- `WaterAnalytics` is a short-term local estimator with a 30-second sampling
  period and bounded 24-sample rolling window. It uses least-squares level trends,
  only when at least 5 minutes of valid level change is observed.
- Filling rate is learned **while pump output is ON**. Consumption/discharge is
  learned **while pump output is OFF**. A mode transition or sensor failure
  invalidates the observation window. No fake default flow rates.
- Portal Overview displays estimate to automatic OFF threshold, to automatic
  ON threshold during discharge, and time to empty (for information only).
- All ETA API values are `null` until actual sensor history is sufficient.
- These first-stage estimates live in RAM and are relearned after reboot. They
  do not use historical 10-day cloud observations yet.
- No pump GPIO, timing, threshold, NVS, RTC, or SSR logic was changed.

## Planned Phase 2 — cloud telemetry
1. Set up a separate Supabase project and apply
   `supabase/migrations/202612030001_smarttank_telemetry.sql`.
2. Register each SmartTank device under an owner account.
3. Provide a **server-side** Supabase Edge Function as the ingestion gateway:
   device-specific credentials, TLS, strict timestamp and body validation,
   anti-replay controls, per-device rate limit, and bounded payload sizes.
   Never embed the Supabase `service_role` key in ESP32 flash or portal HTML.
4. ESP32 uploads **one validated sample every 60 seconds**, only when it has
   internet access and a valid NTP timestamp. Failed uploads should never block
   LoRa reception, display or pump safety loops; use a bounded offline queue
   when infrastructure is ready.
5. Record {device, timestamp UTC, level %, litres, pump_on, sensor_valid}. Do not
   store Wi-Fi credentials, administrator password or device MAC unnecessarily.
6. Use the **last 10 days** of valid sample sessions for rate forecasts. Keep
   samples for **60 days** (not 10). The SQL retention function can be scheduled
   daily by Supabase Cron after the project has been created.
7. Supabase's API/database log-retention policy is unrelated to our own
   `smarttank_telemetry` rows. The app-specific 60-day retention is controlled
   by the SQL function, not the pricing-plan log-retention setting.

## Proposed ten-day prediction method
Use complete, trustworthy episodes, not every raw difference:
- Identify uninterrupted filling episodes, where pump_on=true, and discharge
  episodes, where pump_on=false, separating at state transitions, gaps, sensor
  faults, manual calibrations and boot resets.
- For each episode with >=5 minutes and a measurable level/volume change,
  calculate litres/hour = abs(end_litres-start_litres) / elapsed_hours.
- Remove noisy/inconsistent episodes, reject outliers, then take a robust median
  weighted toward more recent days (within the last 10 calendar days).
- Remaining fill time: max(0, OFF threshold - current %) * capacity /100 / fill rate.
- Time to automatic ON threshold: max(0,current % - ON threshold) * capacity /100 / discharge rate.
- Estimated time to empty: current volume / discharge rate.
- Show rate, observations, model date range and a confidence/quality label.
  Return unavailable when no trustworthy episodes exist.
- Accuracy is approximate: filling varies with supply pressure and mains
  interruptions; discharge varies by household demand and time of day.
  We can later segment discharge patterns by hour/day, but 10 days may not
  support strong seasonal or holiday predictions.

## Resource and cost sizing
At one sample per minute, one device produces ~1,440 rows/day and ~86,400
rows over 60 days, before gaps, duplicate detection and retained metadata.
Actual Postgres storage depends on column types and indexes; monitor usage.
For this scope a normal indexed Postgres table is sufficient, with no need
for TimescaleDB or a dedicated MQTT broker at the start.

## Security and availability
- Supabase Free is suitable for a prototype, subject to quotas and Free-project
  pause after inactivity. For a reliable always-on home device, consider paid
  Supabase or a self-hosted local broker/history service.
- Enforce owner/device isolation with RLS. Browser users use authenticated
  sessions; ESP uploads via verified Edge Function (not direct open SQL writes).
- Do not add internet-connected **pump control** as part of this phase.
- When internet is unavailable, retain **local** controller safety and local
  short-term estimates. Historical cloud charts may show stale/unavailable.

## First test checklist (NO AC pump connected)
1. Build and upload the new branch to ESP32-S3, preserving the partition map.
2. Open portal Overview and System; confirm no AC monitoring UI.
3. With valid LoRa data but stable tank level, all ETA fields remain Learning.
4. With observed rising level and SSR only simulated (mains disconnected),
   verify actual samples and nonzero fill rate after >=5 minutes.
5. With observed falling level while pump output is OFF, verify discharge ETA.
6. Disconnect LoRa; estimates become Learning, never fabricated.
7. Reboot; learned rate resets, saved thresholds/mode remain unchanged.
8. The future cloud schema should be validated on a test Supabase project.
   No schema or Edge Function has been deployed yet.

## RTC and AC sensor scope
No RTC code or connections have been added. No ZMPT101B / ACS712 connection
or AC sampling is included in the analytics branch.
