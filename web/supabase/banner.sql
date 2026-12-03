-- AC Songlist: banner propio de la pagina de cada canal.
-- Se aplica una vez sobre schema.sql (es seguro volver a ejecutarlo).
--
-- El plugin sube la imagen ya reducida (JPEG en base64, menos de ~560 KB) con
-- publish_banner(); sin imagen, la pagina muestra el banner automatico con el nombre
-- del canal. Al dejar de publicar, el banner se borra junto con la lista.

create table if not exists public.catalog_banner (
  channel    text primary key references public.catalogs(channel) on delete cascade,
  image      text not null,                 -- data:image/jpeg;base64,...
  updated_at timestamptz not null default now()
);

alter table public.catalog_banner enable row level security;
revoke all on public.catalog_banner from anon, authenticated;
grant select on public.catalog_banner to anon, authenticated;
drop policy if exists "lectura publica" on public.catalog_banner;
create policy "lectura publica" on public.catalog_banner for select to anon, authenticated using (true);

create or replace function public.publish_banner(
  p_channel text,
  p_key     text,
  p_image   text default null   -- null o vacio = volver al banner automatico
) returns jsonb
language plpgsql
security definer
set search_path = ''
as $$
declare
  v_existing bytea;
  v_last     timestamptz;
begin
  select key_hash into v_existing from public.catalog_keys where channel = p_channel;
  if not found then
    raise exception 'el canal aun no ha publicado su lista' using errcode = 'P0002';
  end if;
  if p_key is null or v_existing <> sha256(convert_to(p_key, 'UTF8')) then
    raise exception 'este canal ya lo publica otra instalacion' using errcode = '42501';
  end if;
  if coalesce(p_image, '') <> '' and (octet_length(p_image) > 600000
      or p_image !~ '^data:image/(jpeg|png|webp);base64,[A-Za-z0-9+/]+={0,2}$') then
    raise exception 'imagen no valida' using errcode = '22023';
  end if;

  select updated_at into v_last from public.catalog_banner where channel = p_channel;
  if v_last > now() - interval '2 seconds' then
    return jsonb_build_object('status', 'slow');
  end if;

  if coalesce(p_image, '') = '' then
    delete from public.catalog_banner where channel = p_channel;
  else
    insert into public.catalog_banner (channel, image) values (p_channel, p_image)
    on conflict (channel) do update set image = excluded.image, updated_at = now();
  end if;
  -- aviso en tiempo real a las paginas abiertas: vuelven a pedir el banner
  update public.catalogs set updated_at = now() where channel = p_channel;
  return jsonb_build_object('status', 'ok');
end;
$$;

revoke all on function public.publish_banner(text, text, text) from public;
grant execute on function public.publish_banner(text, text, text) to anon, authenticated;
