# SmartTank — Supabase + remote web portal setup

**Status:** source code prepared, **not deployed, compiled or hardware-tested**. Remote actuation is OFF by default. The ESP32 pump must be tested disconnected from 230 V mains before remote control is armed.

## Step 0 — preserve old work
The original firmware branch `feature/secure-portal-ui` remains untouched.
Use the new branch `feature/iot-supabase-analytics` to test IoT changes.
The existing NVS partition and TFT/LoRa/SSR GPIOs are not changed.

## Step 1 — create your Supabase project
1. Sign in at https://supabase.com/dashboard.
2. Create a new project and note the **Project Ref** from the project URL.
3. From **Connect** or **Project Settings → API Keys**, copy the **Project URL** (`https://PROJECT_REF.supabase.co`) and **publishable key** for the browser. **Never copy the secret/service_role key into the browser or GitHub.**
4. Under **Authentication → Users**, create or invite your own project user (a Supabase dashboard login is NOT automatically a user in this project's Auth system). Confirm email if required.
5. Enable MFA for your account where available, especially before using live remote physical control.

## Step 2 — database migration (Windows PowerShell, repository root)
```powershell
git fetch origin
git switch feature/iot-supabase-analytics
git pull origin feature/iot-supabase-analytics
npx supabase login
npx supabase link --project-ref YOUR_PROJECT_REF
npx supabase db push
```
These commands deploy TWO migrations in order:
- `202612030001_smarttank_telemetry.sql` — 60-day history, owner isolation via RLS
- `202612030002_iot_commands.sql` — expiring commands, private hashed device credential, read-only owner command audits

If this is not an empty/new Supabase project, review migrations in SQL Editor before `db push`. Do not run `db reset --remote` (destructive).

## Step 3 — deploy Edge Function
Choose a browser dashboard domain first (e.g. your published Vercel URL).
The Edge Function is protected by **two independent authentication paths**:
- User: signed-in Supabase Auth bearer JWT checked by `auth.getUser()`, then server-side ownership verified
- ESP32: 256-bit random device token verified against a SHA-256 hash stored privately in Postgres

```powershell
npx supabase secrets set SMARTTANK_WEB_ORIGIN=https://YOUR_REMOTE_WEB_DOMAIN
npx supabase functions deploy smarttank-iot --no-verify-jwt
```
The `--no-verify-jwt` flag is **intentional** here: ESP32 device requests do not use user JWTs. The function itself authenticates EVERY request with either the owner's verified JWT or the device token. Do not remove the manual authentication logic.

Server-only Supabase secret/service_role credentials are read from hosted Edge Function environment; never store these in the firmware. If the project uses new keys only, verify the legacy `SUPABASE_SERVICE_ROLE_KEY` is available to hosted functions before deploying. Refer to official Supabase Secrets documentation if it is unavailable.

## Step 4 — launch the authenticated web portal
```powershell
cd apps/remote
Copy-Item .env.example .env.local
notepad .env.local
npm install
npm run dev
```
Edit `.env.local`:
```
VITE_SUPABASE_URL=https://YOUR_PROJECT_REF.supabase.co
VITE_SUPABASE_PUBLISHABLE_KEY=YOUR_PUBLISHABLE_KEY
```
For localhost testing, set the Edge secret `SMARTTANK_WEB_ORIGIN=http://localhost:5173` and redeploy or update the secret (changes to secrets take effect without redeploy).
For worldwide use, deploy `apps/remote` (Vite static build) to Vercel, Netlify or Cloudflare Pages, using the same **public** environment variables and setting `SMARTTANK_WEB_ORIGIN` to that exact **HTTPS** origin. Configure Supabase Auth **Site URL** and allowed redirect URLs for the published domain. Restrict who can sign up.

This app is a **different, globally hosted dashboard** from `http://smarttank.local`. Do not forward local portal TCP port 80 and do not expose your home router to internet traffic.

## Step 5 — register the device
1. Sign in to the remote portal using the project's Auth account.
2. Select **Register device**. You will see a **Device UUID** and a **64-character device token** exactly once. Copy both privately. The token is never displayed again and is **not** the Supabase service_role key.
3. Keep the remote cloud gate disabled until the physical wiring has been validated.

## Step 6 — add a trusted certificate to your ESP32's existing LittleFS data folder
The ESP32 client **refuses** unverified HTTPS: it never uses `setInsecure()`.
- Identify the **trusted root CA certificate** for `YOUR_PROJECT_REF.supabase.co`, using the TLS certificate chain and an authentic trusted CA source.
- Save that public PEM CA certificate (including `-----BEGIN CERTIFICATE-----`) as `data/cloud_root_ca.pem`.
- Copy **all existing files** (such as `logo.png`, `favicon.png`) into the same `data/` directory before any LittleFS upload. `uploadfs` replaces the filesystem image but does **not** intentionally overwrite NVS when partition layout stays unchanged.
- Do not use the remote website's certificate for a different domain, do not disable verification, and do not commit secrets. Certificate changes may require an updated trust root later.

```powershell
pio run -e esp32-s3-devkitc-1 -t upload
pio run -e esp32-s3-devkitc-1 -t uploadfs
```
A trusted CA is a **public certificate**, not a device secret. If your certificate chain cannot be validated, stay offline and inspect serial logs; never fall back to insecure TLS.

## Step 7 — configure SmartTank locally
With the ESP32 running the new firmware, open the normal local portal:
`http://smarttank.local` → **Configuration** → unlock with your administrator password → **Supabase cloud connection**.
Enter:
- Project URL: `https://YOUR_PROJECT_REF.supabase.co`
- Device ID: UUID from Register
- Device token: 64 hex characters from Register
- Enable outbound telemetry: ON (safe to test with disconnected mains pump)
- Arm timed remote manual start/stop: **OFF until hardware tests pass**

Save. The ESP32 stores credentials in its NVS `iot-cloud` namespace, but the portal never reads the token back. Protect physical flash access. A factory reset that clears other NVS namespaces should eventually also clear `iot-cloud` (migration note below).

## Step 8 — verify data first
- Connect the ESP32 to home Wi-Fi with internet access and valid NTP time.
- Remote dashboard should show Online (approximately 5-second heartbeat) and new water data every 60 seconds.
- If LoRa level data is invalid, the cloud snapshot must report missing level, not a fabricated zero.
- Watch the Supabase table `smarttank_telemetry` and verify timestamps and row-level security.
- The ESP32 should continue working locally with Wi-Fi or Supabase unavailable. Remote pump commands will not execute offline.

## Step 9 — only after low-voltage bench tests
1. Confirm your SSR output is disconnected from AC and the LoRa water sensor has valid current readings.
2. In the global portal, toggle **Enable remote access** (cloud gate).
3. In the local **Configuration** panel, explicitly tick **Arm timed remote manual start/stop**, then save.
4. Issue a **Request manual start** from the authenticated remote dashboard.
5. A queued command is NOT confirmation: wait for status `applied` or `rejected`. It expires after 20 seconds; no delayed replay is permitted.
6. Remote manual runs are capped at 10 minutes and retain local mode, SSR, valid-LoRa, level threshold, no-dry-run and other interlocks.
7. Confirm stop behavior, LoRa loss, timeout, power-cycle disarm, internet loss, and current manual override behavior **before any mains load**.

**No remote automatic scheduling, threshold editing, factory reset, or arbitrary GPIO control** is implemented. Remote STOP applies only to a manual override; automatic filling still follows local policy.

## Step 10 — 60-day retention
In Supabase dashboard enable **Cron** (if necessary), then schedule both SQL functions:
```sql
select cron.schedule('smarttank-prune-history','0 3 * * *',
  'select public.prune_smarttank_history();');
select cron.schedule('smarttank-prune-commands','5 3 * * *',
  'select public.prune_smarttank_commands();');
```
Use this only once after verifying the migration. Current online portal displays recent samples. The **10-day robust historical prediction engine is planned, not deployed**; local 5-minute estimates continue to work.

## Important operational caveats
- Running ESP32 code was **not compiled, flashed or verified on a physical board** by this change.
- `apps/remote` also needs a local npm build and published HTTPS host.
- The TLS CA in LittleFS must match the deployed Supabase hostname's trusted chain.
- No Supabase account or server secrets have been connected to ChatGPT; deployment remains a **user action**.
- The old local portal still supports pump control from local Wi-Fi as previously designed. Do not expose it through router port forwarding.
