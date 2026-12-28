# C for VPP developers

This guide covers the C you need to read and write VPP code: pointers,
ownership, the VPP data structures, packet buffers and the functions you will
use most. To build a plugin step by step, read
[Writing your first VPP node](README.md) first.

- [1. VPP C at a glance](#1-vpp-c-at-a-glance)
- [2. Pointers](#2-pointers)
- [3. Smart pointers, and what VPP does instead](#3-smart-pointers-and-what-vpp-does-instead)
- [4. Data structures](#4-data-structures)
- [5. Strings, format and errors](#5-strings-format-and-errors)
- [6. Buffers](#6-buffers)
- [7. Reading and writing packet headers](#7-reading-and-writing-packet-headers)
- [8. Threads](#8-threads)
- [9. Process nodes](#9-process-nodes)
- [10. Writing fast code](#10-writing-fast-code)
- [11. Common mistakes](#11-common-mistakes)
- [12. Tools that find bugs](#12-tools-that-find-bugs)
- [13. Cheat sheet](#13-cheat-sheet)

## 1. VPP C at a glance

VPP does not use much of the standard C library. It has its own, `vppinfra`.

| Layer      | Directory      | Gives you                                            |
|------------|----------------|------------------------------------------------------|
| `vppinfra` | `src/vppinfra` | Types, vectors, pools, hashes, strings, memory       |
| `vlib`     | `src/vlib`     | Graph nodes, buffers, threads, CLI, counters         |
| `vnet`     | `src/vnet`     | Interfaces, Ethernet, IP, TCP, features, routing     |
| plugins    | `src/plugins`  | Everything optional, including your code             |

### Types

| Type                      | Meaning                                                    |
|---------------------------|------------------------------------------------------------|
| `u8`, `u16`, `u32`, `u64` | Unsigned integers                                          |
| `i8`, `i16`, `i32`, `i64` | Signed integers                                            |
| `uword`, `word`           | Integer as wide as a pointer                               |
| `f64`                     | `double`, used for time in seconds                         |
| `~0`                      | All bits set. By convention, "no index" or "invalid"       |

### Use the VPP version

| Instead of         | Use                                             |
|--------------------|-------------------------------------------------|
| `malloc`, `free`   | `vec_*`, `pool_*`, or `clib_mem_alloc`, `clib_mem_free` |
| `memcpy`, `memset` | `clib_memcpy_fast`, `clib_memset`               |
| `sprintf`          | `format`                                        |
| `printf`           | `vlib_cli_output` in CLI code, `clib_warning` for debugging |
| `ntohs`, `htonl`   | `clib_net_to_host_u16`, `clib_host_to_net_u32`  |
| `assert`           | `ASSERT`, active in debug builds only           |

VPP memory comes from its own heap. Never pass it to libc `free`, and never
pass `malloc` memory to `clib_mem_free`.

### Patterns you will see everywhere

**One global struct per module.**

```c
typedef struct
{
  my_session_t *sessions;
  vlib_combined_counter_main_t counters;
} my_main_t;

my_main_t my_main;
```

**X-macros**, which build an enum and its strings from one list:

```c
#define foreach_my_error                                                       \
  _ (TOO_SHORT, "packet too short")                                            \
  _ (NO_SESSION, "no session")

typedef enum
{
#define _(sym, str) MY_ERROR_##sym,
  foreach_my_error
#undef _
    MY_N_ERROR,
} my_error_t;
```

**Registration macros.** `VLIB_REGISTER_NODE`, `VLIB_CLI_COMMAND` and
`VLIB_INIT_FUNCTION` add your code to a list before `main` runs. That is why
nothing seems to call your init function.

## 2. Pointers

A pointer holds the address of something.

```c
u32 x = 10;
u32 *p = &x;	/* p holds the address of x */
*p = 20;	/* x is now 20 */
```

| Syntax   | Meaning                                                      |
|----------|--------------------------------------------------------------|
| `&x`     | Address of `x`                                               |
| `*p`     | The value `p` points at                                      |
| `p->f`   | Field `f` of the struct `p` points at, same as `(*p).f`      |
| `p[i]`   | The `i`th element after `p`, same as `*(p + i)`              |
| `p + 1`  | Next **element**, not next byte                              |
| `q - p`  | Number of **elements** between two pointers in the same array |
| `0`      | Null: points at nothing. Reading through it crashes          |

VPP uses `q - p` constantly, to turn an element pointer into an index:

```c
u32 index = s - sm->sessions;
```

### Letting a function change your variable

C passes copies. To let a function change a variable, pass its address.

```c
static void
set_ttl (u8 *ttl)
{
  *ttl = 64;
}

u8 ttl = 1;
set_ttl (&ttl);		/* ttl is now 64 */
```

If the variable is itself a pointer, pass a pointer to the pointer. You need
this for vectors, because growing one can change its address:

```c
static void
make_list (u32 **result)
{
  vec_add1 (*result, 7);
}

u32 *list = 0;
make_list (&list);
```

### Casts and `void *`

`void *` is an address with no type. Cast it, or assign it to a typed pointer,
before using it. This is how packet headers are read:

```c
ip4_header_t *ip = vlib_buffer_get_current (b);
```

Nothing checks that an IPv4 header is really there. That is your job.

VPP does arithmetic on `void *` in units of one byte, which is a GCC and Clang
extension. In your own code, cast to `u8 *` to make it obvious.

### `const`

`const u8 *p` promises not to change what `p` points at. Use it for inputs.

### Function pointers

```c
typedef u32 (hash_fn_t) (u32 key);

static u32
times_two (u32 key)
{
  return key * 2;
}

hash_fn_t *fn = times_two;
fn (4);			/* 8 */
```

Node functions, CLI handlers and `format_*` functions are all called this way.

### When a pointer stops being valid

A pointer does not know whether its target still exists. In VPP, watch for:

| Pointer to                 | Stops being valid when                        |
|----------------------------|-----------------------------------------------|
| A local variable           | The function returns                          |
| A vector or pool element   | The vector or pool **grows** or is freed      |
| A pool element             | It is returned with `pool_put`                |
| A buffer                   | You free it or enqueue it to another node     |

The second row is the most common VPP bug. **Keep the index and look up the
pointer again when you need it.**

```c
/* Wrong: the second pool_get may move the pool, so a is stale. */
pool_get (pool, a);
pool_get (pool, b);
a->id = 1;

/* Right */
pool_get (pool, a);
ai = a - pool;
pool_get (pool, b);
a = pool_elt_at_index (pool, ai);
a->id = 1;
```

## 3. Smart pointers, and what VPP does instead

C has no smart pointers. They are a C++ feature, where the compiler runs
cleanup code for you. In C you decide who owns each piece of memory and free it
yourself. VPP has a convention for each case:

| C++               | Meaning                          | VPP                                         |
|-------------------|----------------------------------|---------------------------------------------|
| `unique_ptr`      | One owner, freed automatically   | One owner, `__clib_vec_auto_free` for local vectors |
| `shared_ptr`      | Freed when the last user leaves  | Pool index plus a reference count           |
| `weak_ptr`        | May be gone, check first         | Index plus a generation number              |
| `T &` or `T *`    | Borrowed, not yours to free      | A plain pointer, used briefly               |

### One owner

Decide who frees the memory, and say so if it is not obvious. When local
memory has to be freed on several return paths, use one exit point:

```c
  clib_error_t *err = 0;
  u8 *name = 0;

  if (!unformat (input, "%s", &name))
    {
      err = clib_error_return (0, "expected a name");
      goto done;
    }
  /* ... */

done:
  vec_free (name);
  return err;
```

### Automatic cleanup

`__clib_vec_auto_free` frees a local vector on every path out of its scope. It
is the closest thing to `unique_ptr`:

```c
static clib_error_t *
check_name (char *name)
{
  u8 *s __clib_vec_auto_free = 0;

  s = format (s, "%s-suffix", name);
  if (vec_len (s) > 16)
    return clib_error_return (0, "name too long: %v", s);
  return 0;
}
```

- Always initialize the variable, or it frees a random address.
- Never return it or store it anywhere. It is freed when the function ends.
- It is for vectors only. A pool needs `pool_free`, a hash needs `hash_free`.

### Shared ownership: reference counts

Users hold an **index** and take a lock on the object. "Lock" here means
"count me as a user", not a mutex. The last unlock frees it.

```c
typedef struct
{
  u32 refcnt;
  u32 generation;
  u8 *name;
} session_t;

typedef struct
{
  session_t *sessions;
  u32 next_generation;
} session_main_t;

static session_main_t session_main;

static u32
session_create (char *name)
{
  session_main_t *sm = &session_main;
  session_t *s;

  pool_get_zero (sm->sessions, s);
  s->refcnt = 1;
  s->generation = ++sm->next_generation;
  s->name = format (0, "%s", name);
  return s - sm->sessions;
}

static void
session_lock (u32 si)
{
  session_t *s = pool_elt_at_index (session_main.sessions, si);
  s->refcnt++;
}

static void
session_unlock (u32 si)
{
  session_main_t *sm = &session_main;
  session_t *s = pool_elt_at_index (sm->sessions, si);

  ASSERT (s->refcnt > 0);
  if (--s->refcnt == 0)
    {
      vec_free (s->name);
      pool_put (sm->sessions, s);
    }
}
```

The rules are the same as for `shared_ptr`, but you apply them by hand:

- Every lock needs exactly one unlock. A missing one leaks. An extra one frees
  an object somebody still uses.
- When replacing one reference with another, lock the new one **before**
  unlocking the old one. They may be the same object.
- Two objects that lock each other are never freed.
- This count is not atomic, so change it from the main thread only.

VPP routing code works this way. See `load_balance_lock` and
`load_balance_unlock` in
[load_balance.c](../src/vnet/dpo/load_balance.c), and `fib_node_lock` in
[fib_node.c](../src/vnet/fib/fib_node.c). Packet buffers have a count too, see
[section 6](#sharing-buffers).

### Weak references: index plus generation

Pools reuse slots. If you keep index 5 while session 5 is deleted and a new one
created, index 5 is valid again but means something else. A generation number
detects that:

```c
typedef struct
{
  u32 index;
  u32 generation;
} session_handle_t;

static session_t *
session_get_if_valid (session_handle_t h)
{
  session_main_t *sm = &session_main;
  session_t *s;

  if (pool_is_free_index (sm->sessions, h.index))
    return 0;
  s = pool_elt_at_index (sm->sessions, h.index);
  return s->generation == h.generation ? s : 0;
}
```

Use this for timers, events, and anything else that may arrive late.

## 4. Data structures

### Which one to use

| You need                                      | Use           |
|-----------------------------------------------|---------------|
| A growing array                               | `vec`         |
| Objects created and deleted, with stable indices | `pool`     |
| Key lookup on the main thread                 | `hash`        |
| Key lookup from worker threads                | `bihash`      |
| A set of small integers                       | `clib_bitmap` |
| Longest-prefix match on IP addresses          | The FIB, in `src/vnet/fib` |

### Vectors

A vector is a plain pointer to the first element. Its length is stored just
before that element. A null pointer is a valid empty vector, so there is no
"create" step.

```c
u32 *v = 0;		/* must start as 0 */
u32 *e, i;

vec_add1 (v, 10);
vec_add1 (v, 20);

vec_foreach (e, v)	/* e points at each element */
  sum += *e;

vec_foreach_index (i, v)
  sum += v[i];

vec_free (v);		/* also sets v to 0 */
```

| Macro                     | Does                                                 |
|---------------------------|------------------------------------------------------|
| `vec_len (v)`             | Number of elements, 0 if `v` is null                 |
| `vec_add1 (v, e)`         | Append one element                                   |
| `vec_add2 (v, p, n)`      | Append `n` elements and point `p` at the first       |
| `vec_add (v, e, n)`       | Append `n` elements copied from `e`                  |
| `vec_validate (v, i)`     | Make index `i` usable. New elements are zero         |
| `vec_elt_at_index (v, i)` | Pointer to element `i`, bounds-checked in debug builds |
| `vec_reset_length (v)`    | Set length to 0 but keep the memory                  |
| `vec_del1 (v, i)`         | Delete `i` by moving the last element into its place. Changes the order |
| `vec_dup (v)`             | Copy                                                 |
| `vec_free (v)`            | Free and set to 0                                    |

These are macros that assign to `v`. In a function that receives `u32 *v` as a
parameter, `vec_add1 (v, x)` updates only the local copy. Take `u32 **v`.

### Pools

A pool is a vector with a free list. Use it for sessions, tunnels, rules, or
anything else that comes and goes. An element keeps its index until it is freed.

```c
session_t *s;
u32 si;

pool_get_zero (sm->sessions, s);	/* allocate, zeroed */
si = s - sm->sessions;			/* keep this, not s */

s = pool_elt_at_index (sm->sessions, si);

pool_foreach (s, sm->sessions)		/* only elements in use */
  n++;

pool_put (sm->sessions, s);		/* free one element */
pool_free (sm->sessions);		/* free the whole pool */
```

| Macro                        | Does                                            |
|------------------------------|-------------------------------------------------|
| `pool_get (p, e)`            | Allocate. Contents are **not** cleared          |
| `pool_get_zero (p, e)`       | Allocate and clear                              |
| `pool_put_index (p, i)`      | Free by index                                   |
| `pool_elts (p)`              | Elements in use. `vec_len (p)` includes free ones |
| `pool_is_free_index (p, i)`  | True if `i` is free or out of range             |
| `pool_foreach_index (i, p)`  | Loop over indices in use                        |

Do not use `vec_foreach` or `vec_free` on a pool. Do not get or put elements
inside `pool_foreach`. Collect the indices in a vector first, or use
`pool_flush` to remove everything.

### Hash: main thread

Maps a `uword` to a `uword`. The value is usually a pool index.

```c
uword *h = hash_create (0, sizeof (uword));
uword *p;

hash_set (h, key, si);

p = hash_get (h, key);	/* pointer to the value, or 0 if not found */
if (p)
  si = p[0];

hash_unset (h, key);
hash_free (h);
```

For struct keys use `hash_create_mem` with `hash_set_mem` and `hash_get_mem`.
For C strings use `hash_create_string`. Both store **your pointer**, not a copy
of the key, so the key must live as long as the entry. Never use a local
variable as the key. `hash_set_mem_alloc` makes a copy for you, and
`hash_unset_mem_free` frees it.

### Bihash: worker threads

A hash with fixed key and value sizes. Workers can search it without a lock
while another thread adds entries. The name gives the sizes in bytes: `16_8` is
a 16-byte key and an 8-byte value.

```c
#include <vppinfra/bihash_16_8.h>
#include <vppinfra/bihash_template.c>	/* in one .c file only */

clib_bihash_16_8_t table;
clib_bihash_kv_16_8_t kv = {};

clib_bihash_init_16_8 (&table, "flows", 1024 /* buckets */, 64 << 20 /* bytes */);

kv.key[0] = k0;
kv.key[1] = k1;
kv.value = si;
clib_bihash_add_del_16_8 (&table, &kv, 1 /* is_add */);

if (clib_bihash_search_inline_16_8 (&table, &kv) == 0)	/* 0 means found */
  si = kv.value;
```

- Search returns **0 when found**, the opposite of `hash_get`.
- Zero the key first. Stray bytes in padding make equal keys look different.
- Sizes include `8_8`, `16_8`, `24_8`, `40_8` and `48_8`. Use the smallest that
  fits.

[geo_block.h](../src/plugins/geo_block/geo_block.h) is a complete example with
`24_8`.

### Bitmaps

```c
uword *bm = 0;
uword i;

bm = clib_bitmap_set (bm, 200, 1);	/* assign the result, it may move */
if (clib_bitmap_get (bm, 200))
  ;
clib_bitmap_foreach (i, bm)
  sum += i;
clib_bitmap_free (bm);
```

## 5. Strings, format and errors

VPP strings are usually `u8 *` vectors. They have a length and **no terminating
zero**, so `strlen` and `%s` do not work on them.

```c
u8 *s = 0;

s = format (s, "port %u", port);	/* appends, always assign the result */
s = format (s, " name %v", name_vec);
vec_free (s);

s = format (0, "%s%c", "eth0", 0);	/* add a zero for C functions */
```

| Format         | Argument                                                   |
|----------------|------------------------------------------------------------|
| `%s`           | C string, with a terminating zero                          |
| `%v`           | `u8 *` vector, without one                                 |
| `%u`, `%d`, `%x` | 32-bit integer                                           |
| `%lu`, `%lx`   | 64-bit integer                                             |
| `%wd`, `%wx`   | `uword`                                                    |
| `%U`           | A format function followed by its arguments                 |

`%U` is how VPP prints its own types:

```c
format (s, "%U", format_ip4_address, &ip->src_address);
format (s, "%U", format_vnet_sw_if_index_name, vnet_get_main (), sw_if_index);
```

Write one for each of your own types:

```c
static u8 *
format_flow (u8 *s, va_list *args)
{
  flow_t *f = va_arg (*args, flow_t *);
  return format (s, "flow %u port %u", f->id, f->port);
}
```

### Errors

`clib_error_t *` is 0 for success, or an error the caller must handle.

```c
return clib_error_return (0, "bad port %u", port);

err = do_something ();
if (err)
  return err;			/* pass it up, or */
clib_error_report (err);	/* print and free it, or */
clib_error_free (err);		/* ignore it */
```

`ASSERT` is for bugs in the code, not for bad input. It does nothing in release
builds, so never use it to validate a packet or put needed work inside it.

## 6. Buffers

A `vlib_buffer_t` is one packet, or one piece of a large packet. The metadata
and the packet bytes sit together in memory:

```
+-----------------+-----------------+----------------+----------------------+
| vlib_buffer_t   | opaque2, trace  | pre_data       | data                 |
| first 64 bytes  | next 64 bytes   | 128 bytes      | 2048 bytes           |
+-----------------+-----------------+----------------+----------------------+
                                    ^ headroom for   ^ b->data
                                      new headers
```

The headroom and data sizes are the defaults. Both can be configured.

| Field            | Meaning                                                       |
|------------------|---------------------------------------------------------------|
| `current_data`   | Offset from `data` to the current header. Can be negative     |
| `current_length` | Bytes from there to the end of this buffer                    |
| `flags`          | `VLIB_BUFFER_IS_TRACED`, `VLIB_BUFFER_NEXT_PRESENT` and others |
| `next_buffer`    | Next buffer index, valid only with `NEXT_PRESENT`             |
| `error`          | Reason for a drop, counted by `error-drop`                    |
| `ref_count`      | Number of users of this buffer                                |
| `opaque`         | Metadata used by `vnet`, read with `vnet_buffer (b)`          |
| `opaque2`        | More metadata, read with `vnet_buffer2 (b)`                   |

### Index and pointer

Frames carry 32-bit buffer **indices**, which are half the size of pointers.

```c
vlib_buffer_t *b = vlib_get_buffer (vm, bi);
u32 bi = vlib_get_buffer_index (vm, b);
vlib_get_buffers (vm, from, bufs, n_left);	/* many at once, faster */
```

### Moving through a packet

Each node leaves `current_data` at the header the next node should read.

```c
void *h = vlib_buffer_get_current (b);		/* current header */
vlib_buffer_advance (b, sizeof (ethernet_header_t));	/* skip a header */
vlib_buffer_advance (b, -(word) sizeof (ethernet_header_t));	/* go back */
```

To add a header, move back into the headroom and write it. Packet data is not
copied:

```c
ethernet_header_t *eth = vlib_buffer_push_uninit (b, sizeof (*eth));
clib_memset (eth, 0, sizeof (*eth));
eth->type = clib_host_to_net_u16 (ETHERNET_TYPE_IP4);
```

| Function                             | Does                                       |
|--------------------------------------|--------------------------------------------|
| `vlib_buffer_get_current (b)`        | Pointer to the current header              |
| `vlib_buffer_advance (b, n)`         | Move forward, or back if `n` is negative   |
| `vlib_buffer_has_space (b, n)`       | True if `n` bytes are readable in this buffer |
| `vlib_buffer_push_uninit (b, n)`     | Add `n` bytes at the front                 |
| `vlib_buffer_put_uninit (b, n)`      | Add `n` bytes at the end. Does **not** check for room |
| `vlib_buffer_get_tail (b)`           | Pointer just past the data                 |
| `vlib_buffer_length_in_chain (vm, b)` | Length of the whole packet                |

### Chained buffers

A packet too big for one buffer is a linked list. `current_length` covers the
first buffer only.

```c
while (b)
  {
    n_bytes += b->current_length;
    b = vlib_get_next_buffer (vm, b);	/* 0 at the end */
  }
```

`vlib_buffer_chain_linearize (vm, b)` packs the data into as few buffers as
possible. It copies, so avoid it on the fast path.

### Allocating and freeing

Most nodes never do this. They receive buffers and pass them on. If you create
packets:

```c
int
make_packet (vlib_main_t *vm, u8 *payload, u16 len, u32 *result)
{
  vlib_buffer_t *b;
  u32 bi;

  if (len > vlib_buffer_get_default_data_size (vm))
    return -1;
  if (vlib_buffer_alloc (vm, &bi, 1) != 1)
    return -1;

  b = vlib_get_buffer (vm, bi);
  clib_memcpy_fast (vlib_buffer_put_uninit (b, len), payload, len);
  *result = bi;
  return 0;
}
```

`vlib_buffer_alloc` can return **fewer** buffers than you asked for. Always
check, and free any you got but cannot use.

Each buffer has exactly one owner. A node must do one of these for every buffer
it receives:

- enqueue it to a next node, which then owns it
- free it with `vlib_buffer_free (vm, &bi, 1)`
- keep it, and enqueue or free it later

Doing none of these leaks the buffer. When buffers run out, packets stop. Doing
two of them corrupts another packet. To drop a packet, send it to `error-drop`
instead of freeing it, so the drop is counted.

### Sharing buffers

`vlib_buffer_clone` makes several packets that share one copy of the payload,
for example for multicast. Each has its own head buffer, and the shared buffers
have `ref_count` above 1. `vlib_buffer_free` returns a shared buffer to the pool
only when its last user frees it.

Never write to a buffer whose `ref_count` is above 1. Other packets are using
it. For a private copy use `vlib_buffer_copy`, which returns 0 if there are no
free buffers.

### Metadata from other nodes

```c
u32 rx = vnet_buffer (b)->sw_if_index[VLIB_RX];
u32 tx = vnet_buffer (b)->sw_if_index[VLIB_TX];
```

To pass your own data between your nodes, overlay the unused part of `opaque`:

```c
typedef struct
{
  u32 session_index;
  u16 l4_port;
} my_buffer_opaque_t;

STATIC_ASSERT (sizeof (my_buffer_opaque_t) <= VNET_BUFFER_OPAQUE_SIZE, "opaque too big");

#define my_buffer(b) ((my_buffer_opaque_t *) vnet_buffer_get_opaque (b))

my_buffer (b)->session_index = si;
```

That space is a union shared with IP, L2, TCP and others. Your data survives
only until a node that uses it runs, so do not expect it to last through
`ip4-lookup`.

## 7. Reading and writing packet headers

Check the length **before** you read, every time. Packets come from the
network, and this is where security bugs come from.

```c
int
parse_udp (vlib_buffer_t *b, u16 *dst_port)
{
  ip4_header_t *ip = vlib_buffer_get_current (b);
  udp_header_t *udp;

  if (!vlib_buffer_has_space (b, sizeof (*ip)))
    return -1;
  if (ip->protocol != IP_PROTOCOL_UDP || ip4_get_fragment_offset (ip) != 0)
    return -1;
  if (!vlib_buffer_has_space (b, ip4_header_bytes (ip) + sizeof (*udp)))
    return -1;

  udp = ip4_next_header (ip);
  *dst_port = clib_net_to_host_u16 (udp->dst_port);
  return 0;
}
```

- **Byte order.** Header fields are big-endian. Convert when reading and when
  writing. To compare with a constant, convert the constant:
  `udp->dst_port == clib_host_to_net_u16 (53)`.
- **Alignment.** To read an integer at any address, use
  `clib_mem_unaligned (ptr, u32)`.
- **Checksums.** If you change an IPv4 header, update its checksum, for example
  with `ip->checksum = ip4_header_checksum (ip)`. Changing addresses or ports
  also affects the TCP or UDP checksum.
- **Lengths in packets are claims.** Check them against the buffer before you
  trust them.

| Header   | Struct              | Include                       |
|----------|---------------------|-------------------------------|
| Ethernet | `ethernet_header_t` | `vnet/ethernet/ethernet.h`    |
| IPv4     | `ip4_header_t`      | `vnet/ip/ip.h`                |
| IPv6     | `ip6_header_t`      | `vnet/ip/ip.h`                |
| UDP      | `udp_header_t`      | `vnet/udp/udp_packet.h`       |
| TCP      | `tcp_header_t`      | `vnet/tcp/tcp_packet.h`       |

## 8. Threads

The main thread, index 0, runs the CLI, the API and process nodes. Worker
threads forward packets. Without workers, the main thread does both.

### Per-thread data

The best lock is none. Give each thread its own copy, on its own cache line:

```c
typedef struct
{
  CLIB_CACHE_LINE_ALIGN_MARK (cacheline0);
  u64 n_seen;
  u32 *scratch;
} my_per_thread_t;

static clib_error_t *
my_init (vlib_main_t *vm)
{
  my_main_t *mm = &my_main;

  /* Highest index is the number of workers, because main is thread 0. */
  vec_validate_aligned (mm->per_thread, vlib_num_workers (), CLIB_CACHE_LINE_BYTES);
  return 0;
}

VLIB_INIT_FUNCTION (my_init);
```

In the node:

```c
my_per_thread_t *pt = vec_elt_at_index (mm->per_thread, vm->thread_index);
pt->n_seen++;
```

Do not size this with `vlib_get_n_threads ()` in an init function. Workers have
not started yet, so the count is too small.

VPP counters are already per thread:

```c
vlib_validate_combined_counter (&mm->counters, index);	/* when creating the object */
vlib_increment_combined_counter (&mm->counters, vm->thread_index, index, 1, n_bytes);
```

### Changing data that workers read

The **barrier** stops all workers while you make a change:

```c
vlib_worker_thread_barrier_sync (vm);
/* workers are stopped, change anything */
vlib_worker_thread_barrier_release (vm);
```

- CLI and API handlers already run under the barrier, unless they are marked
  `is_mp_safe`. Process nodes do not.
- Traffic stops while you hold it. Prepare everything first and keep it short.
- Call it from the main thread only.

Growing a pool or vector moves it, which breaks any worker reading it. If you
are not already under the barrier, take it only when needed:

```c
int need_barrier = pool_get_will_expand (mm->sessions);

if (need_barrier)
  vlib_worker_thread_barrier_sync (vm);
pool_get_zero (mm->sessions, s);
if (need_barrier)
  vlib_worker_thread_barrier_release (vm);
```

### Other tools

| Tool                                      | Use for                                 |
|-------------------------------------------|-----------------------------------------|
| `clib_atomic_fetch_add` and others        | A single shared number                  |
| `clib_spinlock_t`                         | Very short sections, rarely contended   |
| Handoff, `vlib_buffer_enqueue_to_thread`  | Sending a flow to the thread that owns it |

Never use a mutex or anything that sleeps in a packet node.

## 9. Process nodes

A process node is a background task on the main thread, used for timers and
slow work. It runs until it waits, then lets other work continue.

```c
#define MY_EVENT_FLUSH 1

static uword
my_process (vlib_main_t *vm, vlib_node_runtime_t *rt, vlib_frame_t *f)
{
  uword event_type, *event_data = 0;

  while (1)
    {
      vlib_process_wait_for_event_or_clock (vm, 10.0);
      event_type = vlib_process_get_events (vm, &event_data);

      if (event_type == MY_EVENT_FLUSH)
	clib_warning ("flush requested");
      else if (event_type == ~0)
	clib_warning ("10 second timer");

      vec_reset_length (event_data);
    }
  return 0;
}

VLIB_REGISTER_NODE (my_process_node) = {
  .function = my_process,
  .type = VLIB_NODE_TYPE_PROCESS,
  .name = "my-process",
};
```

Wake it from any thread:

```c
vlib_process_signal_event_mt (vm, my_process_node.index, MY_EVENT_FLUSH, 0);
```

- Other code runs while you wait. Do not keep pool pointers across a wait. Look
  them up again by index.
- Never wait while holding the barrier.
- A long loop without a wait freezes the CLI and API. Call
  `vlib_process_suspend (vm, 1e-3)` now and then.
- Use `vlib_time_now (vm)` for the time in seconds.

## 10. Writing fast code

Get it correct first, then measure with `show runtime`.

- **Work on whole frames.** Do setup once per frame, not once per packet.
- **Do not allocate per packet.** Use arrays on the stack, or a per-thread
  vector cleared with `vec_reset_length`.
- **Count locally.** Add to a local variable in the loop and update the counter
  once at the end.
- **Mark rare branches** with `PREDICT_FALSE`, such as errors and tracing.
- **Use `static_always_inline`** for small helpers called for every packet.
- **Prefetch.** Ask the CPU to load the next packets while you work on these:

```c
while (n_left >= 4)
  {
    vlib_prefetch_buffer_header (b[2], LOAD);
    vlib_prefetch_buffer_header (b[3], LOAD);
    CLIB_PREFETCH (b[2]->data, CLIB_CACHE_LINE_BYTES, LOAD);
    CLIB_PREFETCH (b[3]->data, CLIB_CACHE_LINE_BYTES, LOAD);

    /* process b[0] and b[1] */

    b += 2;
    n_left -= 2;
  }

while (n_left > 0)
  {
    /* process b[0] */
    b += 1;
    n_left -= 1;
  }
```

## 11. Common mistakes

| Mistake                                        | Result                          | Instead                            |
|------------------------------------------------|---------------------------------|------------------------------------|
| Using an element pointer after a pool or vector grew | Reads or corrupts freed memory | Keep the index             |
| `u32 *v;` without `= 0`                        | Crash in the first `vec_add1`   | `u32 *v = 0;`                      |
| `format (s, ...)` without assigning the result | Lost text, or a bad pointer     | `s = format (s, ...)`              |
| `%s` with a vector                             | Reads past the end              | `%v`                               |
| `vec_free` on a pool                           | Leaks the free list             | `pool_free`                        |
| Local variable as a `hash_set_mem` key         | Lookups fail or crash later     | A key that lives as long as the entry |
| Not zeroing a bihash key                       | Lookups fail at random          | Start with `kv = {}`               |
| Testing bihash search as "true if found"       | Logic is reversed               | Compare with `== 0`                |
| Reading a header without a length check        | Security bug                    | `vlib_buffer_has_space`            |
| Forgetting byte order                          | Port 53 looks like 13568        | `clib_net_to_host_u16`             |
| Using a buffer after enqueueing or freeing it  | Corrupts another packet         | Finish with it first               |
| Ignoring the result of `vlib_buffer_alloc`     | Uses an invalid index           | Check the count                    |
| Growing a pool while workers read it           | Rare crashes under load         | Take the barrier                   |

## 12. Tools that find bugs

**The compiler.** VPP has a Clang plugin that checks for VPP-specific mistakes,
including stale pool pointers, leaked vectors and `%s` with a vector. It runs
during `make build` when Clang and its development headers are installed. Errors
look like this:

```
error: [clang-vpp:stale] a is used after pool_get on line 13 may have moved pool
```

It does not catch everything, so a clean build is not proof. The checks are
described in [clang_vpp_plugin.rst](../src/clang-vpp-plugin/clang_vpp_plugin.rst).

**Debug builds.** `make build` turns on `ASSERT` and bounds checks.
`make build-release` turns them off. Develop with the first.

**AddressSanitizer** finds use after free and out-of-bounds access:

```
make rebuild VPP_EXTRA_CMAKE_ARGS=-DVPP_ENABLE_SANITIZE_ADDR=ON
```

**gdb.** Run `make debug`, then `run`. After a crash, use `bt`.

**The VPP CLI:**

| Command           | Shows                                               |
|-------------------|-----------------------------------------------------|
| `show errors`     | Drop reasons and node counters                      |
| `show trace`      | The path of each traced packet                      |
| `show runtime`    | Calls, packets and clocks for each node             |
| `show buffers`    | Free and used buffers. A steady fall means a leak   |
| `show memory`     | Heap use                                            |
| `show threads`    | Main and worker threads                             |

**Style.** `make checkstyle` checks the formatting, and `make fixstyle` corrects
it.

## 13. Cheat sheet

```c
/* vector */
u32 *v = 0;
vec_add1 (v, x);
vec_len (v);
vec_foreach (e, v) { }
vec_free (v);

/* pool */
pool_get_zero (pool, e);
index = e - pool;
e = pool_elt_at_index (pool, index);
pool_foreach (e, pool) { }
pool_put (pool, e);

/* hash: pointer to the value, or 0 */
p = hash_get (h, key);

/* bihash: 0 means found */
rv = clib_bihash_search_inline_16_8 (&table, &kv);

/* buffer */
b = vlib_get_buffer (vm, bi);
h = vlib_buffer_get_current (b);
vlib_buffer_has_space (b, n);
vlib_buffer_advance (b, n);
vnet_buffer (b)->sw_if_index[VLIB_RX];

/* bytes */
clib_net_to_host_u16 (x);
clib_host_to_net_u32 (x);

/* text and errors */
s = format (s, "%U", format_ip4_address, &addr);
return clib_error_return (0, "reason %u", x);

/* threads */
vm->thread_index;
vlib_worker_thread_barrier_sync (vm);
vlib_worker_thread_barrier_release (vm);
```

### Good code to read next

- [geo_block_node.c](../src/plugins/geo_block/geo_block_node.c): a complete
  small node.
- [vec.h](../src/vppinfra/vec.h) and [pool.h](../src/vppinfra/pool.h): the
  comments explain each macro.
- [buffer.h](../src/vlib/buffer.h) and
  [buffer_funcs.h](../src/vlib/buffer_funcs.h): all the buffer functions.
- [Buffer metadata](../docs/developer/corearchitecture/buffer_metadata.rst),
  [bihash](../docs/developer/corearchitecture/bihash.rst) and
  [multi-threading](../docs/developer/corearchitecture/multi_thread.rst): the
  official documentation.
