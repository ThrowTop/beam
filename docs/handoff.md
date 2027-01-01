# Handoff

Where beam stands and what comes next. Read it when a session starts and rewrite it before the session
ends: the present only, no history. Updated 2027-01-01.

## Where it stands

- **Between the owner's PCs:** pairing (nearby with a compared number, or with a code that works once), sending files and
  folders, resuming, progress, tray icon, right-click menu. In daily use on the PC and the laptop.
- **Links for anyone:** built in the window and as `beam link`. The page is live. It links
  to the Windows app and says that beam is P2P and shows IP addresses, which the owner accepts. All six checks of `tests/link_test.mjs` passed against the new page.
- **Shared folders:** in the window ("Shared folders": share, copy code, join, switch, sync now, new code, remove) and
  as `beam share` and `beam copy`. One owner, everybody else read-only. The owner's side waits for Windows to report changes.
  Known limits, all accepted for simplicity: a renamed folder is sent again; one reader cannot be removed, only all of
  them with a new code; a file another program holds open is tried again at the next change, sync or reconnect; at most
  32 readers and 500,000 files. Nobody outside has audited it.
- **The network library** no longer answers probes without end. Two PCs that both listen kept each other at full load
  that way, and anybody could start it with one forged packet. v0.1.0 has this fault, v0.1.1 not.
- **Choosing files and folders** works in both cards.
- **The app** is plain Win32 (owner). Idle in the background it takes about 7 MB, 4 to 8 threads
  and at most a few wakeups a second. After the window was opened once, 12 to 16 MB stay. It has fonts for Windows 10,
  seen on Windows 11 only.
- **Drag and drop** anywhere on the window: all cards light up, the nearest one takes the files, and their
  picture stays beside the pointer with "Send to laptop". On Settings it goes to the cards first.
- **Settings** (gear, tray menu): a default receive folder and one per paired PC, this PC's name,
  notifications, start at sign-in, hiding from the local network, and the
  right-click menu. A hidden PC neither searches nor announces itself, and "Add a PC" then opens the code form.
- **In Windows** (owner, 2026-12-26): "In the Start menu" in Settings, or `beam register`, adds beam to the Start menu, its search and the list
  of installed apps. Uninstalling there, or `beam unregister`, quits beam and removes that, the right-click menu and the start at sign-in.
- **Updates:** beam installs new releases itself ("Update automatically" in Settings, `beam update`), while it runs; they count from
  the next start or "Restart beam". Tried from GitHub on
  both of the owner's PCs with v0.1.2. v0.1.3 is one file, so everything older must be replaced by hand.
- **SSH through beam** works from the PC to the laptop: `ssh`, and `scp` of 100 MB both ways with equal hashes, at 4 to 5 MB/s. Connecting
  takes 1 s. `beam ssh-pipe` and `beam allow-ssh`. beam must run on the other PC.
- **For other programs:** `beam send --json [--wait]` and `beam link --json`, for the owner's launcher Glint (`docs/json.md`). Tested with
  killed senders, two sends at once, beside the running app, and without a window. Glint's own side is not in this repository.
- **Shared clipboard** (owner's wish, 2026-12-26; out with v0.1.4): "Share the clipboard" in the right-click menu of a PC's card, on both PCs. Text and
  pictures. The card shows its state. From the PC to the laptop and back: 31 ms for text, 5 s for 10 MB. With its
  connection open, an idle beam takes as much as without: 6 MB, 5 threads, 6 wakeups a second (measured for 45 s).
  An older beam hangs up, and the card then says "not reached".
- **Icon:** the window's light from above, orange on near-black, past the bottom edge, in a fine gradient; picked by the
  owner from nine designs. The tray shows the same sign, drawn by beam. The owner rejected the paper plane (Telegram), radio waves (the volume icon) and a single
  soft gradient (too basic and flat). In the README's pictures the icons were replaced in the pictures.
- **Public:** `ThrowTop/beam`, MIT, with v0.1.5, one file, built on GitHub, not signed.
- **Installed:** v0.1.5 on the PC and the laptop (there it runs from the next start of beam), both in the Start menu. Neither starts beam at sign-in: after a restart SSH to the laptop needs
  somebody to open beam there. The owner has been asked.
- **After sleep:** the laptop slept and woke with beam running, which was idle afterwards: 8 s of processor time
  in 19 minutes.
- **A link between two networks** works: from the PC at home to Safari on an iPhone on 5G, 7 MB/s. The owner
  cancelled it after 16 of 50 MB, and beam noticed.
- The phone in `screenshots/link.webp` is rendered: its status bar and Safari are from a real iPhone, the page from Chromium.
- Speed is about 3 MB/s to the laptop, the same as its downloads. The owner is fine with it.

- **Pairing with a code** (out with v0.1.5): one PC shows 12 letters and digits, the other one's owner types them, the
  first one asks "Allow?". The number for nearby PCs has 16 digits now instead of 12, because an impostor could search for a
  match in some 55 hours. So nearby pairing needs the same version on both PCs: an older beam shows another number, and
  has no window for the new codes. PCs that are paired already are not affected.

- **Very large transfers** (out with v0.1.5):
  - No PC sleeps during a transfer, seen in `powercfg /requests` on the laptop. On battery Windows does it anyway: the laptop went
    off the network 10 minutes after its screen, at 2.8 GB. beam there survived it. No program can prevent that.
  - 75 GB on one PC, sender killed at half: continued there, and Verify said the same. 400 MB to the laptop, beam restarted there
    at half: continued by itself in 17 s.
  - The receiver learns first what is coming, and refuses all of it when it does not fit. Not with an older beam on either side.
  - "Checking the 50 GB that arrived before" in the row while a file continues. With an older beam only its own half shows.
  - "Verify" on a finished row, and `beam verify`: both PCs compare hashes. The other PC needs the new version too, and beam says so.
  - A shared folder goes on in the middle of a file after a restart; a little over 64 MB of it can come again.
- **Links survive a restart of beam** (out with v0.1.5): killed in the middle of a download and started again, the open tab went on by
  itself. One open link costs an idle beam about 4 MB and no CPU worth naming. beam must be started, and does not start at sign-in here.
- **The page** (live since 2026-12-28; the link tests pass against it): a download goes on after the tab was closed ("Continue") and skips what
  is there. Files over 256 MB arrive in parts in a folder `beam-unfinished` and are put together at the end, which takes a while and,
  if there is room, twice the space for a moment. After Cancel the parts stay there. It works with older beams. Their links do not say when
  a file was changed, so only the same link goes on. Without a folder picker (Firefox, Safari) it says first what does not fit.
  Chromium keeps the PC awake by itself while connected, seen with Edge on the laptop; other browsers may not, and the page says so.

## Reliability review (2027-01-01): found, nothing changed yet

Measured with simulated networks on one PC, never on a real mobile network.

1. Slow start: with 3 to 10 ms between two PCs, the first 10 s of a transfer crawl (268 MB in 13.5 s instead of 3.1 s, 3 of 3 runs).
   libudx reads the time from libuv, which is stale after `pump` blocked the loop, so it measures 0 ms. Fix: `uv_update_time(handle->loop)` at the
   start of `on_uv_udp_recv`, through `cmake/HardenUdx.cmake` in hyperdht-cpp.
2. Links at 150 ms and more fall to about 1 MB/s. Fix: `rtc::SetSctpSettings` with a minimum retransmit timeout of 1000 ms and a 4 MB send buffer.
3. The page reacts to a lost connection after 15 s, and its one "hello" can get lost, after which it waits forever. One failed reconnect ends a running
   download. The Worker's 200 messages per receiver last for about 20 reconnects.
4. Sends do not hear of a network change (`hyperdht_on_network_change` tells only folders and clips): 13 s or more until they notice, then up to 15 s of waiting.
5. Each reconnect hashes the part that arrived, on one PC after the other.
6. `holepunch.cpp` ignores that `punch()` was refused (one random punch per 20 s): a dial may then never end. From the code, not reproduced.
7. Cancelling a send looks like a lost connection on the other PC. Unfinished sends are forgotten when beam ends.
8. Nothing says why a transfer was slow or a connection failed: no delay, loss, NAT type or limiting side.
9. Two mobile networks: only IPv6 (large) or a relay helps. The owner has not decided about a relay.

## Not tested

- The page in real Firefox and Safari: only Chromium, with the folder picker taken away. The real folder dialog and its question for permission
  were tried once by hand in Chromium, with 1.6 GB and the browser killed at half; the tests use the browser's private storage instead.
- A power cut during a shared folder's copy: the test only breaks what was not flushed.

- Pairing with a code between two PCs on different networks: tried on one PC only.
- The shared clipboard with the real clipboards of two PCs, after sleep, and its idle use after 25 minutes.
- beam between two PCs on different networks after pairing. Two mobile networks, where it may well fail.
- A finished download in Safari: whether the files reach the Files app. Links in Firefox.
- In the app: the file and folder dialogs, "Received files" and "Show", the start at sign-in
  switch, a notification on screen and a click on it, the menu clicked by hand in the real Filey and Explorer (its test asks Windows for the same menu).
- The window has no screen reader support. Keyboard use works.

## Next

1. A script that tries a build on the laptop: copy, start on its desktop, bring back a picture and the output (offered, not yet answered).
2. beam between two networks: the laptop on a phone's hotspot.
3. Offered, not answered: opening somebody's link in beam instead of a browser, without pairing, for files too large for a browser.

No `beam mcp` (owner, 2026-12-26): agents use `ssh` and `scp`.

## A release

Raise the version in `CMakeLists.txt`, renew the patch if hyperdht-cpp changed, run `dev.ps1 -Task test`, push, then
`gh workflow run release.yml -f notes="..."`: GitHub builds, tests and publishes (`-f publish=false` only builds). A release is only
`beam.exe`; installed copies read its version from the address of the newest one.
Update both PCs as `docs/local.md` says.
