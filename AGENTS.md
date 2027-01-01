# beam

Simple P2P file sending between the owner's PCs, and by link to anyone. `README.md` describes it for
users. Read `docs/handoff.md` when a session starts and rewrite it before it ends.

- Keep it as simple as possible (owner). C++ only, no JavaScript runtime, no Tailscale (owner).
- beam runs all day, so its background must cost next to nothing (owner). The app is plain Win32 with no
  interface library and no graphics card (owner). Threads wait on Windows: no polling, no
  timers of our own. The window exists only while it is open. What loads Explorer's libraries (file
  dialogs, shortcuts, opening folders) runs in a second `beam` that ends right after (`shell::run_self`).
  In the background it takes about 6 MB private, 8 threads and 5 wakeups/s. Never run idle tests (owner: a waste of time).
- The window looks like throwtop.dev, not like Windows (owner): near-black, one light from above, square
  edges, dashed places to drop files, Barlow, one orange. Always dark. Colours are at the top of `window.cpp`.
- The network is our copy of hyperdht-cpp in `C:\custom\repos\hyperdht-cpp`: we maintain and fix it
  ourselves (owner), in that repository, with a test. `upstream` is the original; never push to it.
  It is LGPL-3.0. beam carries our changes as `cmake/hyperdht-cpp.patch`, for everybody else and for the
  license: after a commit there, make it again (`git diff --binary <commit in dev.ps1> main`).
  beam's node stays ephemeral (`ephemeral = 2`): otherwise it becomes a full member of the DHT after 20
  minutes and strangers' lookups wake it 70 times a second.
- `src/`: `node` (connections and the transfer protocol, on its own thread), `folders` (shared folders: watching,
  serving and copying), `folder_files` (their names, lists and moves on disk), `wire` (reading and writing messages),
  `tunnel` (carries `ssh` to a paired PC), `invite` (pairing with a code), `clips` (the shared clipboard's connections), `clip_image` (its pictures),
  `background` (work on a thread that ends right after), `awake` (no sleep during a transfer), `files` (disk and names from the other PC), `config` (identity, pairings, settings), `transfers` (events to one row per
  transfer), `report` (the lines of `--json`), `journal` (`log.txt` in the settings: how transfers went, without names of files), `discovery` (PCs on the local network, through Windows' mDNS service), `web_link`
  (links for browsers, over WebRTC), `update` (new releases from GitHub), `main` (command line). `src/app/` is the app: `main` (start, tray menu,
  helper modes), `model` (main-thread state and the node), `window` (pages, drawn by `canvas` with GDI),
  `drop` (files dragged onto it), `tray` (icon, menus, notifications), `menus` (the right-click
  menu), `clipboard` (Windows' clipboard, on a thread that exists only while it is shared), `install` (Start menu, list of installed apps), `shell` (the rest of Windows).
- The right-click menu has one item, "Beam", that opens into the paired PCs and a link (owner). It is registry entries only, so
  nothing of beam runs inside Explorer; Filey shows it as part of the system's menu. Windows starts `beam --verb` for a click.
  Clicks on entries with a long key name do nothing, without an error. In a test it is only on `*.beam-test` files; take it out
  after a window test (`HKCU\Software\Classes\SystemFileAssociations\.beam-test`). In Filey's `Actions.conf` only the lines
  between beam's two comments, from 0.1.0, are beam's: `remove_old_filey` takes them out. Never touch the others.
- One program, `beam.exe`, is the app and the command line, and a release is only that file (owner). It is a console program; its manifest keeps
  Windows 11 24H2 and later from opening a console. Whatever it starts of itself is `DETACHED_PROCESS`. The licenses are in it
  (`assets/licenses.txt`; `tools/licenses.ps1` makes it again after a library changes).
- beam stays where its file is (no installer). `beam --unregister` takes everything of beam out of Windows, and is
  what the list of installed apps starts: whatever new thing beam puts into Windows must go there too.
- Updates (owner): from the GitHub releases, optional, on by default. beam looks when it starts and when its window opens, at most once a day,
  in a second `beam` (`--update`): no timer. No signature (owner: overkill), only https. An old `beam` that still runs starts the new one as its helper, so the helper
  modes and the requests between two `beam` (`shell::Request`) must keep working with the version before.
- The icon is the window's light: orange, falling from the top edge of a near-black tile past its bottom, in a fine
  gradient from a hot middle to a clear edge (owner).
  `assets/icon.png` is it at 256 px, `assets/beam.ico` at all sizes; replace both together. They are drawn with an
  AppleUIKit icon composer, as in the owner's other apps; no icon tools in this repository (owner). `draw_sign`
  in `tray.cpp` draws the tray's.
- A click on the icon in the notification area minimizes a window that can be seen, and otherwise shows it (owner).
- Test the window with `--home <test folder>`: it then opens on the second monitor without taking the
  front, Windows is left alone, and links and notifications are printed. Click with posted messages (`WM_LBUTTONDOWN`/`UP`, client
  coordinates) and capture with `tools/test-window.ps1`. Never use the owner's mouse, keyboard or main monitor.
- After a change to `drop`, drag onto a test window with `beam-drag` (`tests/drag.cpp`, its own CMake
  target): a real drag from another process, without the mouse. Its picture appears for a moment beside the
  owner's pointer, so run it rarely. The whole window takes files; the nearest card gets them (owner: it
  must always show that it reacts).
- Windows keeps a DNS lookup running, on its own threads, until it is cancelled, and announces a PC twice,
  1.4 s apart: a goodbye between the two is lost. On a name conflict it registers `<name>(1)` and does not
  clean that up when the process ends, so `discovery` uses a fresh instance suffix each time and deregisters
  the instance Windows returns. Its test checks all three.
- Nothing discovery finds is trusted: a PC is paired only after its owner compared the number, on
  each side separately. Only a PC in the discovery list, or one that used this PC's code, can make the pairing question appear.
- Pairing with a code (owner): only one PC's owner types the other's code, and the other one gets a question. A code works
  once and only while its page is open; without it nobody gets a connection. `beam code` and `beam pair` still use the long
  code, on both PCs, for PCs without a window.
- The wire format is at the top of `src/node.cpp`; raise `kVersion` when it changes, unless older versions keep working, as with the
  plan and Verify: then try it against an older `beam.exe`. Shared folders have their own at the
  top of `src/folders.cpp`, with a version of their own.
- An unfinished send of the app is a file in `sends` in the settings, until it ends; then it goes on after a restart. Sends of the command line are not kept.
- A received part counts after a restart only as far as its `.safe` note, like in shared folders. Without a restart nothing is read again:
  both PCs keep the hash while the bytes pass.
- Shared folders (owner): one PC owns a folder, everybody else has a read-only copy; no scanning, very simple. A reader can
  only ask for "number n of your list", never for a path. Keep it so: no message from a reader carries a name or data.
- After a restart, a part of a shared folder's file counts only as far as its `.safe` note says: that much was flushed to the drive. A
  reader cannot ask the owner for a hash.
- In shared folders only a transfer of some size keeps a PC awake (`kStayAwake`): small changes all day must not.
- What another PC sends is hostile until proven otherwise. Read it only with `Reader` (`wire.h`), take names only through
  `name_key`, and open or move files only through `open_inside` and `put_in_place`. Sizes and counts have limits. No raw
  owning pointers except for libuv's own handles, no pointer arithmetic, no view that outlives a callback. A change here
  runs `dev.ps1 -Task fuzz` too (AddressSanitizer, a fuzzer, hostile PCs) and gets a test with a PC that misbehaves.
- beam has no remote access of its own (owner: that would need years of security work): `tunnel` only carries the bytes of an `ssh`
  program to port 22 of a paired PC's own SSH server, if that PC allowed it for this one. No commands, no other port or host.
- The shared clipboard (owner): between paired PCs, and only while both have switched it on for each other. Nothing copied leaves this PC
  before the other one has said yes, and what a program marks as private (password managers) never does. Text and pictures only,
  nothing is kept for a PC that is off, and nothing of it is written to disk or printed. It has no timer.
  Tests never touch the owner's clipboard: `beam-clipboard-test` uses a window station of its own, and `--home` leaves Windows' alone.
  `beam-clipboard-test far` on the laptop and `near` here measure the real way.
- `hyperdht_stream_pause` does not hold the sender back, and ends the stream after a while. Whatever is slower than the
  network needs its own count of taken bytes, as in `tunnel`.
- Never use libuv's thread pool (`uv_queue_work`, `uv_fs_*` with a callback): its threads never end and take 32 MB.
- A link made in the window works again after a restart, until Stop: `links\<number>.txt` in the settings has exactly the files it was made
  for, never what is in their folder by now. Its secret comes from the number and this PC's identity. `beam link` ends with Ctrl+C.
- The other end of a link is the page in `C:\custom\code\site\throwtop.github.io` (throwtop.dev/beam),
  and its signalling a free Cloudflare Worker, `beam-signal`. Work on beam may change the page in `beam/` there
  (owner), by that repository's `AGENTS.md` and `SITE.md`; when beam changes, check that the page still says the truth. Installed copies of beam outlive a page
  version: a change to their messages must keep working with the other side's old version.
- The relay (owner): only for links, only where no direct connection is possible, only downloads of up to 1 GB, and it must never be able to cost
  money, whoever abuses it. So it is in `beam-signal`, on Cloudflare's free plan, which stops with an error and never bills, and the
  Worker itself keeps to hard limits (the head of its `signal.js` has the arithmetic). Never TURN, a paid plan, or anything else that
  is billed by use. `beam.exe` built with `BEAM_TEST_SIGNAL` uses a server on this PC; never release one.
- WebRTC is libdatachannel 0.25.0 (MPL-2.0) with Mbed TLS 3.6.8, static, from `C:\custom\repos`;
  `cmake/mbedtls_config.h` has its settings.
- After a change to `web_link`, run `tests/link_test.mjs` with `SITE` (its head says how: it starts the page and the Worker on this PC, and only then tests the relay; `build/link-test` has
  playwright-core), also with an older `beam.exe` (`OLD=1`). To try a page that is not live: run `vite` in the site with
  `SIGNAL=wss://throwtop.dev`, and give its address as the last argument. Browser and beam are on
  one PC there, so it does not show that two networks connect.
- `--json` is for the owner's launcher Glint, which starts the installed `beam.exe`. `docs/json.md` is the promise: add to it, never change or
  remove. Its progress counts `FileArrived` (confirmed by the other PC), not `FileProgress`. In that mode nothing else may be printed.
- `beam.exe` has no `--version`: a word it does not know opens the app, with the owner's settings, and moves every entry in Windows to that file. Read
  the version from the file's properties.
- `rogue_test` is a paired PC that breaks the rules of a transfer. In a test, make a huge file with `fsutil` (sparse, then `seteof`): Python's
  `truncate` writes zeros and fills the drive.
- Build and test through `dev.ps1`. The transfer test uses the public DHT, on one PC only: it does
  not show that hole punching works between two networks.
- The owner's PCs run a copy in `%LOCALAPPDATA%\Programs\beam`. After a change, quit beam there,
  copy the program over it and start it again (`docs/local.md`); both PCs need the same `kVersion`.
- beam must work without a Windows Firewall rule. On one network the receiving side opens its own
  firewall first (`open_firewall_to_lan_client` in hyperdht-cpp's `server.cpp`).
- Keep owner guidance here or in `docs/`, never in an agent's own memory.
- Commit messages carry no co-author line and no mention of an AI tool (owner).
- Commit locally; push only when the owner asks. Before a push or a release, even one that was asked for, build locally and let the owner
  try that build first (owner). `origin` is `ThrowTop/beam` on GitHub: public, MIT, with the
  releases (owner). Nothing private goes in; notes about the owner's own PCs belong in `docs/local.md`, which git ignores.
- `README.md` is for users, in the style of `keetv2-releases` (owner). Its pictures show made-up names and files
  only, never the owner's. A claim about CPU or memory is measured first. Releases are built on GitHub only (owner): `.github/workflows/release.yml`.
