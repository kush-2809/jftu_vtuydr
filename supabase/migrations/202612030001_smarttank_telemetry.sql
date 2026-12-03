-- SmartTank IoT Phase 1: optional cloud history only.
-- Run manually in a user-owned Supabase project after configuring authentication.
-- DO NOT embed a service_role key in ESP32 firmware.
create table if not exists public.smarttank_devices (
  id uuid primary key default gen_random_uuid(),
  owner_id uuid not null references auth.users(id) on delete cascade,
  display_name text not null default 'SmartTank',
  created_at timestamptz not null default now()
);
create table if not exists public.smarttank_telemetry (
  device_id uuid not null references public.smarttank_devices(id) on delete cascade,
  sampled_at timestamptz not null,
  level_percent numeric(5,2),
  volume_litres numeric(11,2),
  pump_on boolean not null,
  sensor_valid boolean not null,
  source text not null check (source in ('esp32','import')),
  primary key (device_id, sampled_at),
  constraint st_level check (level_percent is null or level_percent between 0 and 100),
  constraint st_volume check (volume_litres is null or volume_litres >= 0),
  constraint st_sensor_consistency check (
    sensor_valid = false or (level_percent is not null and volume_litres is not null)
  )
);
create index if not exists smarttank_telemetry_recent_idx
  on public.smarttank_telemetry (sampled_at);
create index if not exists smarttank_telemetry_by_device_idx
  on public.smarttank_telemetry (device_id, sampled_at desc);

alter table public.smarttank_devices enable row level security;
alter table public.smarttank_telemetry enable row level security;

-- Homeowner can read only their devices and samples via Supabase Auth.
create policy "owner read devices"
  on public.smarttank_devices for select to authenticated
  using (owner_id = (select auth.uid()));
create policy "owner read telemetry"
  on public.smarttank_telemetry for select to authenticated
  using (exists (
    select 1 from public.smarttank_devices d
    where d.id = device_id and d.owner_id = (select auth.uid())
  ));

-- No insert/update/delete client policies: inserts happen through a trusted
-- ingestion Edge Function that validates device credentials and calls
-- Supabase with service_role stored ONLY in server-side secrets.
-- Avoid exposing service_role, device secrets or MQTT credentials in portal JS.

-- Retention function: to be scheduled once per day using Supabase Cron.
create or replace function public.prune_smarttank_history()
returns bigint
language plpgsql
security definer
set search_path = ''
as $$
declare deleted_rows bigint;
begin
  delete from public.smarttank_telemetry
  where sampled_at < now() - interval '60 days';
  get diagnostics deleted_rows = row_count;
  return deleted_rows;
end;
$$;
revoke all on function public.prune_smarttank_history() from public, anon, authenticated;
-- After verifying the function, schedule in the Supabase SQL editor:
-- select cron.schedule(
--   'smarttank-prune-60-days', '0 3 * * *',
--   $$select public.prune_smarttank_history();$$
-- );
-- This is an OPTIONAL setup command, not run by this migration.
