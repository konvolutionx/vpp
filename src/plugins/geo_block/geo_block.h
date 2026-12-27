/* SPDX-License-Identifier: Apache-2.0 */

#ifndef __included_geo_block_h__
#define __included_geo_block_h__

#include <vnet/vnet.h>
#include <vppinfra/bihash_24_8.h>
#include <vlib/counter.h>

#define GEO_BLOCK_NO_COUNTRY ((u32) ~0)
#define GEO_BLOCK_HASH_BUCKETS (1 << 16)
#define GEO_BLOCK_HASH_MEMORY (256ULL << 20)

#define foreach_geo_block_error                                                                    \
  _ (DENIED, "denied by deny region")                                                              \
  _ (MATCHED, "source matched a geo prefix")                                                       \
  _ (NO_MATCH, "source matched no geo prefix")

typedef enum
{
#define _(sym, str) GEO_BLOCK_ERROR_##sym,
  foreach_geo_block_error
#undef _
    GEO_BLOCK_N_ERROR,
} geo_block_error_t;

typedef enum
{
  GEO_BLOCK_NEXT_DROP,
  GEO_BLOCK_N_NEXT,
} geo_block_next_t;

typedef struct
{
  char code[3];
  u8 denied;
} geo_block_country_t;

/* Bihash key: masked address, prefix length and family, packed into 24 bytes. */
typedef struct
{
  u8 addr[16];
  u8 plen;
  u8 is_ip6;
  u8 pad[6];
} geo_block_key_t;

typedef struct
{
  clib_bihash_24_8_t prefix_hash;
  /* Number of prefixes per length, per family. */
  u32 plen_refs[2][129];
  /* Lengths with at least one prefix, longest first. */
  u8 *plens[2];
  geo_block_country_t *countries;
  vlib_simple_counter_main_t country_hits;
  u32 n_prefixes;
  vlib_main_t *vlib_main;
  vnet_main_t *vnet_main;
} geo_block_main_t;

extern geo_block_main_t geo_block_main;

static_always_inline void
geo_block_mask_addr (u8 *out, const u8 *in, u8 plen, u8 n_bytes)
{
  int i;

  for (i = 0; i < n_bytes; i++)
    {
      int bits = (int) plen - 8 * i;
      if (bits >= 8)
	out[i] = in[i];
      else if (bits > 0)
	out[i] = in[i] & (u8) (0xff << (8 - bits));
      else
	out[i] = 0;
    }
}

static_always_inline void
geo_block_key_make (clib_bihash_kv_24_8_t *kv, const u8 *addr, u8 is_ip6, u8 plen)
{
  geo_block_key_t key;

  clib_memset (&key, 0, sizeof (key));
  geo_block_mask_addr (key.addr, addr, plen, is_ip6 ? 16 : 4);
  key.plen = plen;
  key.is_ip6 = is_ip6;
  clib_memset (kv, 0, sizeof (*kv));
  clib_memcpy (kv->key, &key, sizeof (key));
}

/* Longest-prefix match: probe each prefix length in use, longest first. */
static_always_inline u32
geo_block_lookup (const u8 *addr, u8 is_ip6)
{
  geo_block_main_t *gbm = &geo_block_main;
  u8 *plens = gbm->plens[is_ip6];
  clib_bihash_kv_24_8_t kv;
  u32 i;

  vec_foreach_index (i, plens)
    {
      geo_block_key_make (&kv, addr, is_ip6, plens[i]);
      if (clib_bihash_search_inline_24_8 (&gbm->prefix_hash, &kv) == 0)
	return (u32) kv.value;
    }
  return GEO_BLOCK_NO_COUNTRY;
}

#endif /* __included_geo_block_h__ */
