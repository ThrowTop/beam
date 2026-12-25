# beam

Simple P2P file sending between the owner's PCs. `README.md` describes it for users.

- Keep it as simple as possible (owner). C++ only, no JavaScript runtime, no Tailscale (owner).
- The network is our copy of hyperdht-cpp in `C:\custom\repos\hyperdht-cpp`: we maintain and fix it
  ourselves (owner), in that repository, with a test. `upstream` is the original; never push to it.
  It is LGPL-3.0 and linked statically: publish beam's source, or switch to the DLL, before giving
  beam to others.
- `src/`: `node` (connections and the transfer protocol, on its own thread), `files` (disk and
  names from the other PC), `config` (identity, pairings), `transfers` (events to one row per transfer),
  `discovery` (PCs on the local network, through Windows' mDNS service), `web_link`
  (links for browsers, over WebRTC), `main` (command line).
- The wire format is at the top of `src/node.cpp`; raise `kVersion` when it changes.
- Build and test through `dev.ps1`. The transfer test uses the public DHT, on one PC only: it does
  not show that hole punching works between two networks.
- Commit locally; push only when the owner asks.
