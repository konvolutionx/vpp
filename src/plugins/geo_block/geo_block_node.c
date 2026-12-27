/* SPDX-License-Identifier: Apache-2.0 */

#include <vlib/vlib.h>
#include <vnet/vnet.h>
#include <vnet/feature/feature.h>
#include <vnet/ip/ip4.h>
#include <vnet/ip/ip6.h>
#include <geo_block/geo_block.h>

typedef struct
{
  u32 country;
  u8 denied;
  u16 next_index;
} geo_block_trace_t;

static u8 *
format_geo_block_trace (u8 *s, va_list *args)
{
  CLIB_UNUSED (vlib_main_t * vm) = va_arg (*args, vlib_main_t *);
  CLIB_UNUSED (vlib_node_t * node) = va_arg (*args, vlib_node_t *);
  geo_block_trace_t *t = va_arg (*args, geo_block_trace_t *);
  geo_block_main_t *gbm = &geo_block_main;

  if (t->country == GEO_BLOCK_NO_COUNTRY)
    return format (s, "geo-block: no match, next %u", t->next_index);
  return format (s, "geo-block: country %s action %s next %u", gbm->countries[t->country].code,
		 t->denied ? "drop" : "allow", t->next_index);
}

static char *geo_block_error_strings[] = {
#define _(sym, str) str,
  foreach_geo_block_error
#undef _
};

static_always_inline u32
geo_block_lookup_src (vlib_buffer_t *b0, u8 is_ip6)
{
  const u8 *src;

  if (is_ip6)
    src = ((ip6_header_t *) vlib_buffer_get_current (b0))->src_address.as_u8;
  else
    src = (const u8 *) &((ip4_header_t *) vlib_buffer_get_current (b0))->src_address;
  return geo_block_lookup (src, is_ip6);
}

static_always_inline uword
geo_block_node_inline (vlib_main_t *vm, vlib_node_runtime_t *node, vlib_frame_t *frame, u8 is_ip6)
{
  geo_block_main_t *gbm = &geo_block_main;
  u32 *from = vlib_frame_vector_args (frame);
  vlib_buffer_t *bufs[VLIB_FRAME_SIZE], **b = bufs;
  u16 nexts[VLIB_FRAME_SIZE], *next = nexts;
  u32 n_left = frame->n_vectors;
  u32 n_matched = 0, n_no_match = 0;

  vlib_get_buffers (vm, from, bufs, n_left);

  while (n_left > 0)
    {
      u16 next0;
      u32 country;
      u8 denied = 0;

      vnet_feature_next_u16 (&next0, b[0]);
      country = geo_block_lookup_src (b[0], is_ip6);

      if (country == GEO_BLOCK_NO_COUNTRY)
	n_no_match++;
      else
	{
	  n_matched++;
	  vlib_increment_simple_counter (&gbm->country_hits, vm->thread_index, country, 1);
	  if (PREDICT_FALSE (gbm->countries[country].denied))
	    {
	      denied = 1;
	      next0 = GEO_BLOCK_NEXT_DROP;
	      b[0]->error = node->errors[GEO_BLOCK_ERROR_DENIED];
	    }
	}

      if (PREDICT_FALSE (b[0]->flags & VLIB_BUFFER_IS_TRACED))
	{
	  geo_block_trace_t *t = vlib_add_trace (vm, node, b[0], sizeof (*t));
	  t->country = country;
	  t->denied = denied;
	  t->next_index = next0;
	}

      next[0] = next0;
      b += 1;
      next += 1;
      n_left -= 1;
    }

  vlib_buffer_enqueue_to_next (vm, node, from, nexts, frame->n_vectors);

  vlib_node_increment_counter (vm, node->node_index, GEO_BLOCK_ERROR_MATCHED, n_matched);
  vlib_node_increment_counter (vm, node->node_index, GEO_BLOCK_ERROR_NO_MATCH, n_no_match);

  return frame->n_vectors;
}

VLIB_NODE_FN (geo_block_ip4_node)
(vlib_main_t *vm, vlib_node_runtime_t *node, vlib_frame_t *frame)
{
  return geo_block_node_inline (vm, node, frame, 0);
}

VLIB_NODE_FN (geo_block_ip6_node)
(vlib_main_t *vm, vlib_node_runtime_t *node, vlib_frame_t *frame)
{
  return geo_block_node_inline (vm, node, frame, 1);
}

VLIB_REGISTER_NODE (geo_block_ip4_node) = {
  .name = "geo-block-ip4",
  .vector_size = sizeof (u32),
  .format_trace = format_geo_block_trace,
  .type = VLIB_NODE_TYPE_INTERNAL,
  .n_errors = GEO_BLOCK_N_ERROR,
  .error_strings = geo_block_error_strings,
  .n_next_nodes = GEO_BLOCK_N_NEXT,
  .next_nodes = {
    [GEO_BLOCK_NEXT_DROP] = "error-drop",
  },
};

VLIB_REGISTER_NODE (geo_block_ip6_node) = {
  .name = "geo-block-ip6",
  .vector_size = sizeof (u32),
  .format_trace = format_geo_block_trace,
  .type = VLIB_NODE_TYPE_INTERNAL,
  .n_errors = GEO_BLOCK_N_ERROR,
  .error_strings = geo_block_error_strings,
  .n_next_nodes = GEO_BLOCK_N_NEXT,
  .next_nodes = {
    [GEO_BLOCK_NEXT_DROP] = "error-drop",
  },
};

VNET_FEATURE_INIT (geo_block_ip4_feature, static) = {
  .arc_name = "ip4-unicast",
  .node_name = "geo-block-ip4",
  .runs_before = VNET_FEATURES ("ip4-lookup"),
};

VNET_FEATURE_INIT (geo_block_ip6_feature, static) = {
  .arc_name = "ip6-unicast",
  .node_name = "geo-block-ip6",
  .runs_before = VNET_FEATURES ("ip6-lookup"),
};
