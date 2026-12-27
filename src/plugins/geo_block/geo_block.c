/* SPDX-License-Identifier: Apache-2.0 */

#include <geo_block/geo_block.h>
#include <vnet/plugin/plugin.h>
#include <vpp/app/version.h>
#include <vnet/feature/feature.h>
#include <vnet/interface_funcs.h>
#include <vnet/ip/format.h>
#include <vppinfra/bihash_template.c>

geo_block_main_t geo_block_main;

static clib_error_t *
geo_block_init (vlib_main_t *vm)
{
  geo_block_main_t *gbm = &geo_block_main;

  gbm->vlib_main = vm;
  gbm->vnet_main = vnet_get_main ();
  clib_bihash_init_24_8 (&gbm->prefix_hash, "geo-block prefixes", GEO_BLOCK_HASH_BUCKETS,
			 GEO_BLOCK_HASH_MEMORY);
  return 0;
}

VLIB_INIT_FUNCTION (geo_block_init);

VLIB_PLUGIN_REGISTER () = {
  .version = VPP_BUILD_VER,
  .description = "Geo block: source address region filter",
};

/* Rebuild the longest-first list of prefix lengths. Called under the worker barrier. */
static void
geo_block_plens_rebuild (u8 is_ip6)
{
  geo_block_main_t *gbm = &geo_block_main;
  u8 *plens = 0, *old;
  int p;

  for (p = is_ip6 ? 128 : 32; p >= 0; p--)
    if (gbm->plen_refs[is_ip6][p])
      vec_add1 (plens, (u8) p);

  old = gbm->plens[is_ip6];
  gbm->plens[is_ip6] = plens;
  vec_free (old);
}

/* Return the index of the country code, creating it if needed. Barrier must be held. */
static u32
geo_block_country_index (const u8 *cc)
{
  geo_block_main_t *gbm = &geo_block_main;
  geo_block_country_t *c;
  u32 i;

  vec_foreach_index (i, gbm->countries)
    if (memcmp (gbm->countries[i].code, cc, 2) == 0)
      return i;

  vec_add2 (gbm->countries, c, 1);
  i = c - gbm->countries;
  clib_memcpy (c->code, cc, 2);
  c->code[2] = 0;
  c->denied = 0;
  vlib_validate_simple_counter (&gbm->country_hits, i);
  return i;
}

static clib_error_t *
geo_block_cc_check (u8 *cc)
{
  int i;

  if (vec_len (cc) != 2)
    return clib_error_return (0, "country code must be 2 letters");

  for (i = 0; i < 2; i++)
    {
      if (cc[i] >= 'a' && cc[i] <= 'z')
	cc[i] -= 'a' - 'A';
      if (cc[i] < 'A' || cc[i] > 'Z')
	return clib_error_return (0, "country code must be 2 letters");
    }
  return 0;
}

/* Barrier must be held. */
static clib_error_t *
geo_block_prefix_add (const u8 *addr, u8 is_ip6, u8 plen, u32 country)
{
  geo_block_main_t *gbm = &geo_block_main;
  clib_bihash_kv_24_8_t kv;
  int exists;

  geo_block_key_make (&kv, addr, is_ip6, plen);
  exists = clib_bihash_search_inline_24_8 (&gbm->prefix_hash, &kv) == 0;
  kv.value = country;
  if (clib_bihash_add_del_24_8 (&gbm->prefix_hash, &kv, 1 /* add */))
    return clib_error_return (0, "failed to add prefix");

  if (!exists)
    {
      gbm->n_prefixes++;
      gbm->plen_refs[is_ip6][plen]++;
      geo_block_plens_rebuild (is_ip6);
    }
  return 0;
}

/* Barrier must be held. */
static clib_error_t *
geo_block_prefix_del (const u8 *addr, u8 is_ip6, u8 plen)
{
  geo_block_main_t *gbm = &geo_block_main;
  clib_bihash_kv_24_8_t kv;

  geo_block_key_make (&kv, addr, is_ip6, plen);
  if (clib_bihash_search_inline_24_8 (&gbm->prefix_hash, &kv))
    return clib_error_return (0, "prefix not found");

  clib_bihash_add_del_24_8 (&gbm->prefix_hash, &kv, 0 /* del */);
  gbm->n_prefixes--;
  gbm->plen_refs[is_ip6][plen]--;
  geo_block_plens_rebuild (is_ip6);
  return 0;
}

static clib_error_t *
geo_block_cli_prefix (vlib_main_t *vm, unformat_input_t *input, int is_add)
{
  u8 addr[16], is_ip6 = 0, have_prefix = 0;
  u8 *cc = 0;
  u32 plen = 0, max, country = GEO_BLOCK_NO_COUNTRY;
  clib_error_t *err = 0;

  clib_memset (addr, 0, sizeof (addr));

  while (unformat_check_input (input) != UNFORMAT_END_OF_INPUT)
    {
      if (unformat (input, "prefix %U/%u", unformat_ip4_address, addr, &plen))
	is_ip6 = 0, have_prefix = 1;
      else if (unformat (input, "prefix6 %U/%u", unformat_ip6_address, addr, &plen))
	is_ip6 = 1, have_prefix = 1;
      else if (is_add && unformat (input, "country %s", &cc))
	;
      else
	{
	  vec_free (cc);
	  return clib_error_return (0, "unknown input '%U'", format_unformat_error, input);
	}
    }

  max = is_ip6 ? 128 : 32;
  if (!have_prefix || plen > max)
    {
      vec_free (cc);
      return clib_error_return (0, "expected prefix <a.b.c.d/len> or prefix6 <x::/len>");
    }

  if (is_add)
    {
      if (!cc)
	return clib_error_return (0, "expected country <CC>");
      err = geo_block_cc_check (cc);
      if (err)
	{
	  vec_free (cc);
	  return err;
	}
    }

  vlib_worker_thread_barrier_sync (vm);
  if (is_add)
    {
      country = geo_block_country_index (cc);
      err = geo_block_prefix_add (addr, is_ip6, (u8) plen, country);
    }
  else
    err = geo_block_prefix_del (addr, is_ip6, (u8) plen);
  vlib_worker_thread_barrier_release (vm);

  vec_free (cc);
  return err;
}

static clib_error_t *
geo_block_add_command_fn (vlib_main_t *vm, unformat_input_t *input, vlib_cli_command_t *cmd)
{
  return geo_block_cli_prefix (vm, input, 1);
}

static clib_error_t *
geo_block_del_command_fn (vlib_main_t *vm, unformat_input_t *input, vlib_cli_command_t *cmd)
{
  return geo_block_cli_prefix (vm, input, 0);
}

static clib_error_t *
geo_block_set_denied (vlib_main_t *vm, unformat_input_t *input, u8 denied)
{
  geo_block_main_t *gbm = &geo_block_main;
  clib_error_t *err = 0;
  u8 *cc = 0;

  if (!unformat (input, "%s", &cc))
    return clib_error_return (0, "expected country <CC>");

  err = geo_block_cc_check (cc);
  if (!err)
    {
      vlib_worker_thread_barrier_sync (vm);
      gbm->countries[geo_block_country_index (cc)].denied = denied;
      vlib_worker_thread_barrier_release (vm);
    }
  vec_free (cc);
  return err;
}

static clib_error_t *
geo_block_deny_cmd_fn (vlib_main_t *vm, unformat_input_t *input, vlib_cli_command_t *cmd)
{
  return geo_block_set_denied (vm, input, 1);
}

static clib_error_t *
geo_block_allow_cmd_fn (vlib_main_t *vm, unformat_input_t *input, vlib_cli_command_t *cmd)
{
  return geo_block_set_denied (vm, input, 0);
}

static clib_error_t *
geo_block_interface_cmd_fn (vlib_main_t *vm, unformat_input_t *input, int enable)
{
  vnet_main_t *vnm = vnet_get_main ();
  u32 sw_if_index = ~0;
  int rv;

  if (!unformat (input, "interface %U", unformat_vnet_sw_interface, vnm, &sw_if_index))
    return clib_error_return (0, "expected interface <name>");

  rv = vnet_feature_enable_disable ("ip4-unicast", "geo-block-ip4", sw_if_index, enable, 0, 0);
  if (!rv)
    rv = vnet_feature_enable_disable ("ip6-unicast", "geo-block-ip6", sw_if_index, enable, 0, 0);
  if (rv)
    return clib_error_return (0, "feature change failed (rv %d)", rv);
  return 0;
}

static clib_error_t *
geo_block_enable_command_fn (vlib_main_t *vm, unformat_input_t *input, vlib_cli_command_t *cmd)
{
  return geo_block_interface_cmd_fn (vm, input, 1);
}

static clib_error_t *
geo_block_disable_command_fn (vlib_main_t *vm, unformat_input_t *input, vlib_cli_command_t *cmd)
{
  return geo_block_interface_cmd_fn (vm, input, 0);
}

static void
geo_block_show_lookup (vlib_main_t *vm, const u8 *addr, u8 is_ip6)
{
  geo_block_main_t *gbm = &geo_block_main;
  u32 country = geo_block_lookup (addr, is_ip6);

  if (country == GEO_BLOCK_NO_COUNTRY)
    {
      vlib_cli_output (vm, "no geo prefix match");
      return;
    }
  vlib_cli_output (vm, "country %s denied %s", gbm->countries[country].code,
		   gbm->countries[country].denied ? "yes" : "no");
}

static clib_error_t *
geo_block_show_command_fn (vlib_main_t *vm, unformat_input_t *input, vlib_cli_command_t *cmd)
{
  geo_block_main_t *gbm = &geo_block_main;
  u8 addr[16];
  u32 i;

  clib_memset (addr, 0, sizeof (addr));

  if (unformat (input, "lookup %U", unformat_ip4_address, addr))
    {
      geo_block_show_lookup (vm, addr, 0);
      return 0;
    }
  if (unformat (input, "lookup6 %U", unformat_ip6_address, addr))
    {
      geo_block_show_lookup (vm, addr, 1);
      return 0;
    }

  vlib_cli_output (vm, "prefixes: %u", gbm->n_prefixes);
  vlib_cli_output (vm, "%-8s %-8s %s", "country", "denied", "packets");
  vec_foreach_index (i, gbm->countries)
    vlib_cli_output (vm, "%-8s %-8s %llu", gbm->countries[i].code,
		     gbm->countries[i].denied ? "yes" : "no",
		     (unsigned long long) vlib_get_simple_counter (&gbm->country_hits, i));
  return 0;
}

VLIB_CLI_COMMAND (geo_block_add_command, static) = {
  .path = "geo-block add",
  .short_help = "geo-block add prefix <a.b.c.d/len> | prefix6 <x::/len> country <CC>",
  .function = geo_block_add_command_fn,
};

VLIB_CLI_COMMAND (geo_block_del_command, static) = {
  .path = "geo-block del",
  .short_help = "geo-block del prefix <a.b.c.d/len> | prefix6 <x::/len>",
  .function = geo_block_del_command_fn,
};

VLIB_CLI_COMMAND (geo_block_deny_command, static) = {
  .path = "geo-block deny",
  .short_help = "geo-block deny <CC>",
  .function = geo_block_deny_cmd_fn,
};

VLIB_CLI_COMMAND (geo_block_allow_command, static) = {
  .path = "geo-block allow",
  .short_help = "geo-block allow <CC>",
  .function = geo_block_allow_cmd_fn,
};

VLIB_CLI_COMMAND (geo_block_enable_command, static) = {
  .path = "geo-block enable",
  .short_help = "geo-block enable interface <name>",
  .function = geo_block_enable_command_fn,
};

VLIB_CLI_COMMAND (geo_block_disable_command, static) = {
  .path = "geo-block disable",
  .short_help = "geo-block disable interface <name>",
  .function = geo_block_disable_command_fn,
};

VLIB_CLI_COMMAND (geo_block_show_command, static) = {
  .path = "show geo-block",
  .short_help = "show geo-block [lookup <a.b.c.d> | lookup6 <x::>]",
  .function = geo_block_show_command_fn,
};
