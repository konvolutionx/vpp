# Writing your first VPP node

This guide builds a small plugin called `pkt_inspect`. It looks at every IPv4
UDP packet arriving on an interface and drops the ones sent to a blocked port.
Along the way you add a graph node, CLI commands, counters and packet traces.

You need basic C and a checkout of this repository. Run all shell commands from
the repository root.

## 1. How VPP moves packets

VPP is a graph of **nodes**. Each node does one job, then hands its packets to
a next node:

```
device input -> ethernet-input -> ip4-input -> [features] -> ip4-lookup -> ip4-rewrite -> tx
                                                   ^
                                              pkt-inspect
```

| Term          | Meaning                                                              |
|---------------|----------------------------------------------------------------------|
| Frame, vector | A batch of up to 256 packets. A node handles a whole frame per call. |
| Buffer        | One packet and its metadata, `vlib_buffer_t`.                        |
| Buffer index  | A `u32` naming a buffer. Frames carry indices, not pointers.         |
| Next index    | A small number that selects which node gets the packet next.         |
| Feature arc   | A place in the graph where nodes can be switched on per interface.   |
| `sw_if_index` | The number VPP uses for an interface.                                |

Our node joins the `ip4-unicast` arc, so it needs no change to VPP itself.

## 2. Create the plugin

```
mkdir src/plugins/pkt_inspect
```

It will hold four files:

| File                 | Purpose                               |
|----------------------|---------------------------------------|
| `CMakeLists.txt`     | Tells the build about the plugin      |
| `pkt_inspect.h`      | Shared state and definitions          |
| `pkt_inspect.c`      | Plugin registration and CLI           |
| `pkt_inspect_node.c` | The graph node, runs for every packet |

### CMakeLists.txt

```cmake
# SPDX-License-Identifier: Apache-2.0

add_vpp_plugin(pkt_inspect
  SOURCES
  pkt_inspect.c
  pkt_inspect_node.c
)
```

This produces `pkt_inspect_plugin.so`.

### pkt_inspect.h

```c
/* SPDX-License-Identifier: Apache-2.0 */

#ifndef __included_pkt_inspect_h__
#define __included_pkt_inspect_h__

#include <vnet/vnet.h>

#define PKT_INSPECT_N_PORTS (1 << 16)

typedef struct
{
  /* Indexed by UDP destination port in host byte order. */
  u8 blocked[PKT_INSPECT_N_PORTS];
} pkt_inspect_main_t;

extern pkt_inspect_main_t pkt_inspect_main;

#endif /* __included_pkt_inspect_h__ */
```

By convention a plugin keeps its state in one global `<name>_main_t`. The CLI
writes to it and the node reads from it.

## 3. Write the node

### pkt_inspect_node.c

```c
/* SPDX-License-Identifier: Apache-2.0 */

#include <vlib/vlib.h>
#include <vnet/vnet.h>
#include <vnet/feature/feature.h>
#include <vnet/ip/ip.h>
#include <vnet/udp/udp_packet.h>
#include <pkt_inspect/pkt_inspect.h>

#define foreach_pkt_inspect_error                                                                  \
  _ (BLOCKED, "blocked UDP port")                                                                  \
  _ (PASSED, "packets passed")

typedef enum
{
#define _(sym, str) PKT_INSPECT_ERROR_##sym,
  foreach_pkt_inspect_error
#undef _
    PKT_INSPECT_N_ERROR,
} pkt_inspect_error_t;

static char *pkt_inspect_error_strings[] = {
#define _(sym, str) str,
  foreach_pkt_inspect_error
#undef _
};

typedef enum
{
  PKT_INSPECT_NEXT_DROP,
  PKT_INSPECT_N_NEXT,
} pkt_inspect_next_t;

typedef struct
{
  ip4_address_t src;
  ip4_address_t dst;
  u8 protocol;
  u8 blocked;
} pkt_inspect_trace_t;

static u8 *
format_pkt_inspect_trace (u8 *s, va_list *args)
{
  CLIB_UNUSED (vlib_main_t * vm) = va_arg (*args, vlib_main_t *);
  CLIB_UNUSED (vlib_node_t * node) = va_arg (*args, vlib_node_t *);
  pkt_inspect_trace_t *t = va_arg (*args, pkt_inspect_trace_t *);

  return format (s, "pkt-inspect: %U -> %U protocol %u action %s", format_ip4_address, &t->src,
		 format_ip4_address, &t->dst, t->protocol, t->blocked ? "drop" : "pass");
}

/* Your inspection logic goes here. Returns 1 to drop the packet. */
static_always_inline u8
pkt_inspect_is_blocked (vlib_buffer_t *b, ip4_header_t *ip)
{
  udp_header_t *udp;

  if (ip->protocol != IP_PROTOCOL_UDP)
    return 0;

  /* Only the first fragment carries the UDP header. */
  if (ip4_get_fragment_offset (ip) != 0)
    return 0;

  if (!vlib_buffer_has_space (b, ip4_header_bytes (ip) + sizeof (*udp)))
    return 0;

  udp = ip4_next_header (ip);
  return pkt_inspect_main.blocked[clib_net_to_host_u16 (udp->dst_port)];
}

VLIB_NODE_FN (pkt_inspect_node)
(vlib_main_t *vm, vlib_node_runtime_t *node, vlib_frame_t *frame)
{
  u32 *from = vlib_frame_vector_args (frame);
  vlib_buffer_t *bufs[VLIB_FRAME_SIZE], **b = bufs;
  u16 nexts[VLIB_FRAME_SIZE], *next = nexts;
  u32 n_left = frame->n_vectors;
  u32 n_passed = 0;

  vlib_get_buffers (vm, from, bufs, n_left);

  while (n_left > 0)
    {
      ip4_header_t *ip = vlib_buffer_get_current (b[0]);
      u8 blocked = pkt_inspect_is_blocked (b[0], ip);

      vnet_feature_next_u16 (next, b[0]);

      if (PREDICT_FALSE (blocked))
	{
	  next[0] = PKT_INSPECT_NEXT_DROP;
	  b[0]->error = node->errors[PKT_INSPECT_ERROR_BLOCKED];
	}
      else
	n_passed++;

      if (PREDICT_FALSE (b[0]->flags & VLIB_BUFFER_IS_TRACED))
	{
	  pkt_inspect_trace_t *t = vlib_add_trace (vm, node, b[0], sizeof (*t));
	  t->src = ip->src_address;
	  t->dst = ip->dst_address;
	  t->protocol = ip->protocol;
	  t->blocked = blocked;
	}

      b += 1;
      next += 1;
      n_left -= 1;
    }

  vlib_buffer_enqueue_to_next (vm, node, from, nexts, frame->n_vectors);
  vlib_node_increment_counter (vm, node->node_index, PKT_INSPECT_ERROR_PASSED, n_passed);

  return frame->n_vectors;
}

VLIB_REGISTER_NODE (pkt_inspect_node) = {
  .name = "pkt-inspect",
  .vector_size = sizeof (u32),
  .format_trace = format_pkt_inspect_trace,
  .type = VLIB_NODE_TYPE_INTERNAL,
  .n_errors = PKT_INSPECT_N_ERROR,
  .error_strings = pkt_inspect_error_strings,
  .n_next_nodes = PKT_INSPECT_N_NEXT,
  .next_nodes = {
    [PKT_INSPECT_NEXT_DROP] = "error-drop",
  },
};

VNET_FEATURE_INIT (pkt_inspect_feature, static) = {
  .arc_name = "ip4-unicast",
  .node_name = "pkt-inspect",
  .runs_before = VNET_FEATURES ("ip4-lookup"),
};
```

What happens for each frame:

1. `vlib_get_buffers` turns the buffer indices into pointers.
2. `vlib_buffer_get_current` points at the IPv4 header, because `ip4-input`
   already ran.
3. `vnet_feature_next_u16` picks the next feature on the arc. Call it for every
   packet, then override the result if you want to drop.
4. `vlib_buffer_enqueue_to_next` sends each packet to its chosen node.

The "errors" are really named counters. Setting `b->error` makes `error-drop`
count the drop, so the node only counts passed packets itself.

## 4. Write the CLI

### pkt_inspect.c

```c
/* SPDX-License-Identifier: Apache-2.0 */

#include <vnet/vnet.h>
#include <vnet/plugin/plugin.h>
#include <vnet/feature/feature.h>
#include <vnet/interface/cli_types.h>
#include <vpp/app/version.h>
#include <pkt_inspect/pkt_inspect.h>

pkt_inspect_main_t pkt_inspect_main;

VLIB_PLUGIN_REGISTER () = {
  .version = VPP_BUILD_VER,
  .description = "Packet inspection tutorial",
};

static clib_error_t *
pkt_inspect_block_fn (vlib_main_t *vm, cli_ctx_t *ctx)
{
  pkt_inspect_main.blocked[cli_u64 (ctx, "port", 0)] = 1;
  return 0;
}

static clib_error_t *
pkt_inspect_unblock_fn (vlib_main_t *vm, cli_ctx_t *ctx)
{
  pkt_inspect_main.blocked[cli_u64 (ctx, "port", 0)] = 0;
  return 0;
}

static clib_error_t *
pkt_inspect_interface_fn (vlib_main_t *vm, cli_ctx_t *ctx)
{
  int enable = !cli_flag (ctx, "disable");
  int rv;

  rv = vnet_feature_enable_disable ("ip4-unicast", "pkt-inspect", cli_index (ctx, "interface"),
				    enable, 0, 0);
  if (rv)
    return clib_error_return (0, "feature change failed (rv %d)", rv);
  return 0;
}

static clib_error_t *
pkt_inspect_show_fn (vlib_main_t *vm, cli_ctx_t *ctx)
{
  u32 port;

  vlib_cli_output (vm, "blocked UDP ports:");
  for (port = 0; port < PKT_INSPECT_N_PORTS; port++)
    if (pkt_inspect_main.blocked[port])
      vlib_cli_output (vm, "  %u", port);
  return 0;
}

VLIB_CLI_COMMAND (pkt_inspect_block_command, static) = {
  .path = "pkt-inspect block",
  .short_help = "Drop packets sent to a UDP port",
  .args = CLI_ARGS (CLI_VALUE ("port", cli_type_u32, .max = PKT_INSPECT_N_PORTS - 1,
			       .help = "UDP destination port")),
  .handler = pkt_inspect_block_fn,
};

VLIB_CLI_COMMAND (pkt_inspect_unblock_command, static) = {
  .path = "pkt-inspect unblock",
  .short_help = "Stop dropping packets sent to a UDP port",
  .args = CLI_ARGS (CLI_VALUE ("port", cli_type_u32, .max = PKT_INSPECT_N_PORTS - 1,
			       .help = "UDP destination port")),
  .handler = pkt_inspect_unblock_fn,
};

VLIB_CLI_COMMAND (pkt_inspect_interface_command, static) = {
  .path = "pkt-inspect interface",
  .short_help = "Enable or disable inspection on an interface",
  .args = CLI_ARGS (CLI_VALUE ("interface", cli_type_sw_interface), CLI_FLAG ("disable")),
  .handler = pkt_inspect_interface_fn,
};

VLIB_CLI_COMMAND (pkt_inspect_show_command, static) = {
  .path = "show pkt-inspect",
  .short_help = "Show the blocked UDP ports",
  .handler = pkt_inspect_show_fn,
  .is_mp_safe = 1,
};
```

`.args` declares the arguments. VPP parses and range-checks them, then calls
`.handler`. Tab completion and `?` help come for free.

Many online examples, and the `geo_block` plugin here, use `.function` with
`unformat` instead. That older style still works, but use `.args` and
`.handler` for new commands.

## 5. Build and run

```
make install-dep
touch src/plugins/CMakeLists.txt
make build
```

`make install-dep` is only needed once. The `touch` is needed when you add a
plugin directory, so that CMake looks for new plugins. After that, `make build`
alone picks up your edits.

Stop any VPP that is already running, because both would use the same CLI
socket. Then start the debug build:

```
make run DISABLED_PLUGINS=dpdk
```

Leaving out DPDK keeps VPP away from your real network cards. You get a
`DBGvpp#` prompt. Check that the plugin and node are there:

```
show plugins | grep pkt_inspect
show node pkt-inspect
```

## 6. Test without real traffic

VPP has a built-in packet generator. Save this as `/tmp/pkt-inspect.txt`:

```
create loopback interface
set interface state loop0 up
set interface ip address loop0 192.168.1.1/24

pkt-inspect interface loop0
pkt-inspect block 9999

packet-generator new {
  name blocked
  limit 5
  size 100-100
  interface loop0
  node ip4-input
  data {
    UDP: 192.168.1.10 -> 192.168.2.10
    UDP: 1234 -> 9999
    incrementing 72
  }
}

packet-generator new {
  name allowed
  limit 5
  size 100-100
  interface loop0
  node ip4-input
  data {
    UDP: 192.168.1.10 -> 192.168.2.10
    UDP: 1234 -> 53
    incrementing 72
  }
}

trace add pg-input 10
```

Run it at the `DBGvpp#` prompt:

```
exec /tmp/pkt-inspect.txt
packet-generator enable-stream
show errors
show trace
```

Expect 5 packets counted as `blocked UDP port` and 5 as `packets passed`. In
the trace, blocked packets go from `pkt-inspect` to `error-drop`. The passed
ones continue to `ip4-lookup` and are dropped later, because this setup has no
route to 192.168.2.10. That is expected.

Before another run, use `clear errors` and `clear trace`, then `trace add`
again.

## 7. Add your own logic

Change `pkt_inspect_is_blocked`. Some starting points:

| To match on         | Use                                                                   |
|---------------------|-----------------------------------------------------------------------|
| Source address      | `ip->src_address.as_u32`, in network byte order                       |
| TTL                 | `ip->ttl`                                                             |
| Packet length       | `clib_net_to_host_u16 (ip->length)`                                   |
| TCP ports and flags | `tcp_header_t` from `vnet/tcp/tcp_packet.h`, with `IP_PROTOCOL_TCP`   |
| Receive interface   | `vnet_buffer (b)->sw_if_index[VLIB_RX]`                               |

For example, to also drop packets with a very low TTL, add this at the top of
the function:

```c
  if (ip->ttl < 5)
    return 1;
```

To read the UDP payload, check the length first:

```c
  u32 offset = ip4_header_bytes (ip) + sizeof (udp_header_t);
  u8 *payload = (u8 *) ip + offset;

  if (vlib_buffer_has_space (b, offset + 4) && payload[0] == 0xde && payload[1] == 0xad)
    return 1;
```

### Rules for code that runs per packet

- **Check lengths before reading.** Packets come from the network and may be
  short or malformed.
- **Convert byte order.** Use `clib_net_to_host_u16` and `clib_net_to_host_u32`
  on header fields.
- **Do not block.** No `printf`, file access, locks or memory allocation. Use
  counters and traces to see what is happening.
- **Mind the worker threads.** Several can run your node at once. CLI handlers
  run with workers stopped unless you set `.is_mp_safe = 1`, so only set it on
  commands that just read. Use per-thread data for anything the node writes.

### What this example misses

- IPv6. Register a second node on the `ip6-unicast` arc.
- Later fragments of a blocked packet, which have no UDP header.
- Packets with IP options, which `ip4-input` sends to `ip4-options` instead of
  this arc.
- Data beyond the first buffer of a large packet. It passes packets whose
  headers it cannot read.

## 8. When something goes wrong

| Symptom                      | Check                                                                    |
|------------------------------|--------------------------------------------------------------------------|
| Plugin not in `show plugins` | Run the `touch` from step 5 and rebuild. Look at `show logging`.         |
| Node never runs              | `show interface loop0 features` should list `pkt-inspect`.               |
| Counters stay at zero        | `show runtime` shows which nodes ran. Is the interface up?               |
| Trace is empty               | Run `trace add` before sending. For real NICs, trace their input node.   |
| Crash                        | Run `make debug` to start VPP under gdb, then `run`, and `bt` afterwards. |

## 9. Where to go next

- [geo_block](../src/plugins/geo_block/README.md): the same structure with IPv6
  and a hash table lookup. Start with
  [geo_block_node.c](../src/plugins/geo_block/geo_block_node.c).
- [sample plugin](../src/examples/sample-plugin/sample/node.c): rewrites packets
  and handles two at a time for speed.
- [CLI guide](../docs/developer/corearchitecture/cli.rst): all argument types,
  tables and JSON output.
- [Feature arcs](../docs/developer/corearchitecture/featurearcs.rst) and
  [vlib](../docs/developer/corearchitecture/vlib.rst): how the graph works.
