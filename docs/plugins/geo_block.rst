.. _geo_block_plugin_doc:

================
Geo Block Plugin
================

Overview
________

The geo block plugin looks up the source address of client traffic, maps it to
an ISO 3166 country code, and drops packets from denied regions. It is a feature
on the ``ip4-unicast`` and ``ip6-unicast`` arcs, so it runs before the IP lookup.

The plugin does not ship a geo database. The operator provides the prefixes,
which can be generated from any GeoIP source.

Features
________

-  Longest-prefix match from source IPv4 and IPv6 address to country code
-  Deny list of countries; denied source traffic is dropped
-  Per-interface enable, so only the selected inputs are checked
-  Packet counters per country and node error counters
-  CLI configuration and prefix loading from a file with ``exec``

Graph nodes
___________

.. list-table::
   :header-rows: 1

   * - Node
     - Arc
     - Position
   * - ``geo-block-ip4``
     - ``ip4-unicast``
     - before ``ip4-lookup``
   * - ``geo-block-ip6``
     - ``ip6-unicast``
     - before ``ip6-lookup``

Geo lookup
__________

The source address is matched against the prefix table by longest-prefix match.
The table is a single bihash keyed on the masked address, prefix length and
family. A lookup probes each prefix length in use, longest first, and returns
the first hit.

Cost depends on the number of distinct prefix lengths in use, which is at most
33 for IPv4 and 129 for IPv6. It does not depend on the number of prefixes.

Source addresses without a matching prefix are passed through and counted as
``no match``.

Deny regions
____________

A country has a ``denied`` flag. Marking a country denied affects every packet
whose source matches one of its prefixes.

-  ``geo-block deny <CC>`` sets the flag.
-  ``geo-block allow <CC>`` clears it.

A country is created the first time it appears in a prefix or in a deny or
allow command.

Blocking
________

A packet whose source is in a denied country is sent to ``error-drop`` with the
error ``denied by deny region``. Blocking is per packet and creates no session
or state. Allowed traffic continues to the IP lookup unchanged.

Configuration
_____________

The plugin is named ``geo_block_plugin.so``; its CLI commands use the
``geo-block`` prefix. If your ``startup.conf`` disables plugins by default,
enable it in the ``plugins`` section:

.. code-block:: console

   plugins {
     plugin geo_block_plugin.so enable
   }

Connect to the running VPP CLI with ``vppctl`` (or enter the commands at the
interactive ``vpp#`` prompt). Use ``show interface`` to find the interface
where source traffic enters VPP. The plugin does not include a GeoIP database:
first obtain or generate the IPv4 and/or IPv6 network prefixes and their
two-letter country codes from a GeoIP source.

For example, add prefixes, deny a country, and enable inspection on the
ingress interface:

.. code-block:: console

   $ sudo vppctl show interface
   $ sudo vppctl geo-block add prefix 1.0.4.0/22 country CN
   $ sudo vppctl geo-block add prefix6 2001:db8::/32 country NL
   $ sudo vppctl geo-block deny CN
   $ sudo vppctl geo-block enable interface GigabitEthernet0/8/0
   $ sudo vppctl show geo-block
   $ sudo vppctl show geo-block lookup 1.0.4.10

The prefixes above are examples only; replace them with the prefixes from
your GeoIP source and replace the interface with the actual ingress interface.
Enabling the feature checks both IPv4 and IPv6 traffic on that interface.
Traffic without a matching prefix is passed through. A matching prefix is
dropped only when its country is denied.

At the ``vpp#`` prompt, the same configuration is:

.. code-block:: console

   vpp# geo-block add prefix 1.0.4.0/22 country CN
   vpp# geo-block add prefix6 2001:db8::/32 country NL
   vpp# geo-block deny CN
   vpp# geo-block enable interface GigabitEthernet0/8/0

Remove a prefix or lift a deny:

.. code-block:: console

   vpp# geo-block del prefix 1.0.4.0/22
   vpp# geo-block allow CN

Load a prefix file with the ``exec`` command. Each line is one CLI command:

.. code-block:: console

   geo-block add prefix 1.0.0.0/24 country AU
   geo-block add prefix 1.0.4.0/22 country CN
   geo-block deny CN

.. code-block:: console

   vpp# exec /etc/vpp/geo-prefixes.txt

To apply the commands automatically at startup, put them in a CLI command
file and set ``startup-config`` in ``startup.conf``. Include the interface
enable command in the file if the feature should be enabled after each restart:

.. code-block:: console

   # /etc/vpp/geo-block.conf
   geo-block add prefix 1.0.4.0/22 country CN
   geo-block add prefix6 2001:db8::/32 country NL
   geo-block deny CN
   geo-block enable interface GigabitEthernet0/8/0

.. code-block:: console

   # /etc/vpp/startup.conf
   startup-config /etc/vpp/geo-block.conf

The startup command file is run as VPP CLI input. Ensure the interface name
exists when VPP executes that file.

Lookup and status
_________________

.. code-block:: console

   vpp# show geo-block
   vpp# show geo-block lookup 1.0.4.10
   vpp# show geo-block lookup6 2001:db8::1

``show geo-block`` prints the prefix count and, for each country, its deny state
and the packets matched.

Counters and tracing
____________________

-  Per country: packets matched, shown by ``show geo-block``.
-  Per node: ``matched`` and ``no match`` node errors, shown by ``show errors``.
-  Per node: ``denied by deny region`` node error, shown by ``show errors``.
-  Packet trace shows the country, the action (``drop`` or ``allow``) and the
   next node.

Threading
_________

Changes to prefixes, countries and deny flags are made under the worker barrier,
so workers never see a partly updated table. The prefix table is safe for
concurrent lookups.

Limitations
___________

-  The plugin is experimental.
-  Configuration is through the CLI only. There is no binary API yet.
-  IPv4 and IPv6 use separate prefix tables.
-  Only the source address is checked.
-  Prefix storage is up to 256 MB, allocated on demand.
