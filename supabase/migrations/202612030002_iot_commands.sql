-- SmartTank authenticated remote-control queue and device provisioning.
-- Remote START is NOT automatically enabled; the ESP32 must also locally arm it.
-- Apply AFTER 202612030001_smarttank_telemetry.sql.
alter table public.smarttank_devices
  add column if not exists last_seen_at timestamptz;
alter table public.smarttank_devices
  add column if not exists remote_armed boolean not null default false;
alter table public.smarttank_devices
  add column if not exists pump_on boolean not null default false,
  add column if not exists manual_running boolean not null default false,
  add column if not exists manual_remaining_seconds integer not null default 0,
  add column if not exists current_level_percent numeric(5,2);

create table if not exists public.smarttank_device_secrets (
  device_id uuid primary key references public.smarttank_devices(id) on delete cascade,
  token_hash text not null unique,
  remote_requested_enabled boolean not null default false,
  created_at timestamptz not null default now()
);
alter table public.smarttank_device_secrets enable row level security;
-- NO browser SELECT/INSERT/UPDATE/DELETE policies for secrets.

create table if not exists public.smarttank_commands (
  id uuid primary key default gen_random_uuid(),
  device_id uuid not null references public.smarttank_devices(id) on delete cascade,
  requested_by uuid not null references auth.users(id),
  action text not null check (action in ('manual_start','manual_stop')),
  status text not null default 'pending'
    check (status in ('pending','delivered','applied','rejected','expired')),
  created_at timestamptz not null default now(),
  expires_at timestamptz not null,
  delivered_at timestamptz,
  completed_at timestamptz,
  response text,
  check (expires_at <= created_at + interval '30 seconds')
);
create index if not exists smarttank_pending_idx
  on public.smarttank_commands (device_id, created_at)
  where status = 'pending';
create index if not exists smarttank_commands_expiry_idx
  on public.smarttank_commands (expires_at);
alter table public.smarttank_commands enable row level security;

create policy "owner read own commands"
on public.smarttank_commands for select to authenticated
using (exists (
  select 1 from public.smarttank_devices d
  where d.id = device_id and d.owner_id = (select auth.uid())
));
-- All command creation and state transitions go through authenticated Edge
-- Functions with a server-side secret key; never direct browser insert policies.

-- Atomic claim; can only be invoked by the Edge Function's secret-key client.
create or replace function public.smarttank_claim_command(p_device_id uuid)
returns table (
  command_id uuid,
  command_action text,
  command_expires_at timestamptz
)
language plpgsql security definer set search_path = ''
as $$
begin
  update public.smarttank_commands
  set status='expired', completed_at=now(), response='Command TTL elapsed'
  where device_id=p_device_id and status in ('pending','delivered')
    and expires_at <= now();

  return query
  with chosen as (
    select c.id from public.smarttank_commands c
    where c.device_id=p_device_id and c.status='pending'
      and c.expires_at>now()
    order by c.created_at asc limit 1
    for update skip locked
  )
  update public.smarttank_commands c
  set status='delivered', delivered_at=now()
  from chosen
  where c.id=chosen.id
  returning c.id, c.action, c.expires_at;
end;
$$;

revoke all on function public.smarttank_claim_command(uuid)
from public, anon, authenticated;
grant execute on function public.smarttank_claim_command(uuid) to service_role;

-- Retain short-lived command audit for at most 60 days as well.
create or replace function public.prune_smarttank_commands()
returns bigint
language plpgsql security definer set search_path = ''
as $$
declare n bigint;
begin
  delete from public.smarttank_commands
  where created_at < now() - interval '60 days';
  get diagnostics n = row_count;
  return n;
end;
$$;
revoke all on function public.prune_smarttank_commands()
from public, anon, authenticated;
