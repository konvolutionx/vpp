# Geo Block plugin

The geo block plugin looks up the source address of client traffic, maps it to
an ISO 3166 country code, and drops packets from denied regions. It runs as a
feature on the `ip4-unicast` and `ip6-unicast` arcs, before the IP lookup.

The plugin does not include a geo database. The operator supplies prefixes
(`prefix -> country`), which can be generated from any GeoIP source.

## Graph nodes

| Node            | Arc           | Position                 |
|-----------------|---------------|--------------------------|
| `geo-block-ip4` | `ip4-unicast` | runs before `ip4-lookup` |
| `geo-block-ip6` | `ip6-unicast` | runs before `ip6-lookup` |

Each node looks up the source address and, for denied countries, sends the
packet to `error-drop`. Other packets continue along the feature arc.

## Geo lookup

Lookup is longest-prefix match on the source address.

- Prefixes are stored in a single VPP bihash keyed on (masked address, prefix
  length, family).
- A lookup masks the source address once per prefix length in use, longest
  first, and returns the first hit.
- Cost scales with the number of distinct prefix lengths in use (at most 33
  for IPv4 and 129 for IPv6), not with the number of prefixes.
- A source that matches no prefix is not counted as a country hit and is
  passed through.

## Deny regions

A country is either denied or allowed. Denied is a per-country flag.

- `geo-block deny <CC>` marks a country as denied.
- `geo-block allow <CC>` clears the flag.
- A country exists once it has a prefix or has been named in a deny or allow
  command.

## Blocking

For a packet whose source matches a denied country:

- the packet is dropped with the error `denied by deny region`
- the drop is counted on the `geo-block-ip4` or `geo-block-ip6` node
- a trace of the packet shows the country and action `drop`

Blocking is per packet and does not create a session or state.

## CLI

```
geo-block add prefix <a.b.c.d/len> country <CC>
geo-block add prefix6 <x::/len> country <CC>
geo-block del prefix <a.b.c.d/len>
geo-block del prefix6 <x::/len>
geo-block deny <CC>
geo-block allow <CC>
geo-block enable interface <name>
geo-block disable interface <name>
show geo-block
show geo-block lookup <a.b.c.d>
show geo-block lookup6 <x::>
```

`show geo-block` prints the number of prefixes and, for each country, its deny
state and the number of packets matched.

## Loading prefixes from a file

Prefixes are loaded with the VPP `exec` command. Each line is one CLI command.

```
geo-block add prefix 1.0.0.0/24 country AU
geo-block add prefix 1.0.4.0/22 country CN
geo-block add prefix6 2001:db8::/32 country NL
geo-block deny CN
```

```
vpp# exec /etc/vpp/geo-prefixes.txt
```

## Counters

- Per country: packets matched, shown by `show geo-block`.
- Per node: `matched` and `no match` node errors, shown by `show errors`.
- Per node: `denied by deny region` node error, shown by `show errors`.

## Threading

CLI changes to prefixes, countries and deny flags run under the worker
barrier, so workers never see a partially updated table. The bihash itself is
safe for concurrent lookups.

## Limitations

- The plugin is experimental.
- The CLI is the only configuration interface. There is no binary API yet.
- IPv4 and IPv6 are matched by separate prefix tables. A prefix never matches
  an address of the other family.
- The lookup tests the source address only. The destination is not checked.
- Large prefix sets allocate from the bihash memory (256 MB, lazily allocated).
