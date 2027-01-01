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
  The owner's side shows, for each reader, the file it is sending, how far it is and how fast (owner asked, 2027-01-01); both show the time left, from an average of about 25 s (`speed.h`), as do sends; the copy shows a bar and the
  speed. How much a reader still needs is not shown there: only the reader knows, and it can only ask for files. In 0.1.6, not released yet.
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
- **Installed:** 0.1.6 (not released yet) on the PC in `%LOCALAPPDATA%\Programs\beam`, starting at sign-in; v0.1.5 on the laptop, which does not start beam at sign-in: after a restart SSH to it
  needs somebody to open beam there.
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

## Reliability (2027-01-01): version 0.1.6, built, tested and on the owner's PC; not released, nothing deployed or pushed

Commits after v0.1.5 in beam, hyperdht-cpp and the site. Measured with simulated networks on one PC, never on a real mobile network.

- **A short loss of the network hung a transfer for good** (libudx): a packet that Windows refused at once was never sent again. 0.2 s were enough.
  Now it goes on by itself, also after 6 s. v0.1.5 has this fault.
- **Slow start** with 3 to 10 ms between two PCs is gone: 268 MB in 3.1 s instead of 13.5 s. Packets can be larger than 1200 bytes: up to 27 % faster
  where the processor is the limit.
- **A dial always ends** (90 s at most), and two networks that both hide their ports are named as the reason.
- **Sends** go on at once after a network change, without reading again what arrived, in the same row on the other PC; a cancel shows there within a
  second. Unfinished sends of the app go on after a restart. After a power cut only what is surely on the drive counts. 200 small files at 100 ms: 21 s instead of 41 s.
- **Why was it slow:** a line for each connection in `log.txt` of the settings and on the command line, and `beam diagnose [name]`.
- **Links** at 200 ms: 10 MB/s instead of 2.7. With 0.1 % loss they stay at about 1 to 2 MB/s. The library's HighSpeed mode (`congestionControlModule = 1`) was
  often 4 to 8 times faster there, but 37 % slower on a clean fast line, so it is not used.
- **The page** notices a lost connection after 3 s, keeps trying during a download, and has "Details" that say how or why not it is connected.
- **The relay** for links (owner, 2027-01-01: only if it can never cost money): downloads of up to 1 GB, 10 GB a day for everybody together, where no direct way exists, after about 17 s of trying, or at once when a browser has no WebRTC. At most
  17 % of the free plan's requests a day, whatever somebody does. Somebody who opens connections all day can still use up the free plan: then links do not work until
  midnight UTC, but nothing is billed.
- **Two phones** (owner: the case the relay is for): the sender's page comes back at once when it is seen again, keeps the screen on while it waits, and has
  "Send link" (the phone's own menu). Tested with Chromium as two phones, and with WebKit as an iPhone, which has no WebRTC on Windows: relay only.
- All mixes work: 0.1.5 with the new page, the new beam with the page that is live, 0.1.5 and the new beam with each other.

`README.md` does not name the relay until it is live: put the lines back from commit e3c896a ("Good to know") together with the Worker.

To bring it out, in this order: the owner tries 0.1.6 on the PC; looks in the Cloudflare dashboard that the Workers plan is Free and Argo Smart
Routing is off; then the Worker (`bun run deploy` in `worker/`), the site, hyperdht-cpp stays local (beam carries the patch), and a release of beam.

Two PCs of the owner that are both on mobile networks still cannot connect, if both hide their ports. A link of up to 1 GB is the way around it. IPv6 would
help more, but the DHT only knows IPv4: a large change.

## Not tested

- All of "Reliability" between two real PCs, on a real mobile network, and the relay at Cloudflare itself (only with `wrangler dev` here).

- The page in real Firefox and Safari: only Chromium, with the folder picker taken away. The real folder dialog and its question for permission
  were tried once by hand in Chromium, with 1.6 GB and the browser killed at half; the tests use the browser's private storage instead.
- A power cut during a shared folder's copy: the test only breaks what was not flushed.

- Pairing with a code between two PCs on different networks: tried on one PC only.
- The shared clipboard with the real clipboards of two PCs, and after sleep.
- beam between two PCs on different networks after pairing. Two mobile networks, where it may well fail.
- A finished download in Safari: whether the files reach the Files app. Links in Firefox.
- In the app: the file and folder dialogs, "Received files" and "Show", the start at sign-in
  switch, a notification on screen and a click on it, the menu clicked by hand in the real Filey and Explorer (its test asks Windows for the same menu).
- The window has no screen reader support. Keyboard use works.

## Next

1. A script that tries a build on the laptop: copy, start on its desktop, bring back a picture and the output (offered, not yet answered).
2. beam between two networks: the laptop on a phone's hotspot, with `beam diagnose` on both; switch it from Wi-Fi to the hotspot in the middle of a send.
3. Offered, not answered: opening somebody's link in beam instead of a browser, without pairing, for files too large for a browser.

No `beam mcp` (owner, 2026-12-26): agents use `ssh` and `scp`.

## A release

Raise the version in `CMakeLists.txt`, renew the patch if hyperdht-cpp changed, run `dev.ps1 -Task test`, push, then
`gh workflow run release.yml -f notes="..."`: GitHub builds, tests and publishes (`-f publish=false` does not publish, `-f test=false` skips the tests). A release is only
`beam.exe`; installed copies read its version from the address of the newest one.
Update both PCs as `docs/local.md` says.
