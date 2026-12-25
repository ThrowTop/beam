# Handoff

Where beam stands and what comes next. Read it when a session starts and rewrite it before the session
ends: the present only, no history. Updated 2026-12-25.

## Where it stands

- **Between the owner's PCs:** pairing (nearby with a compared number, or by code), sending files and
  folders, resuming, progress, tray icon, Send to menu. In daily use on the PC and the laptop.
- **Links for anyone:** built in the window and as `beam link`. The page is live. It links
  to the Windows app and says that beam is P2P and shows IP addresses, which the owner accepts. All six checks of `tests/link_test.mjs` passed against the new page.
- **Choosing files and folders** works in both cards.
- **The app** is plain Win32 (owner). Idle in the background it takes about 7 MB, 4 to 8 threads
  and at most a few wakeups a second. After the window was opened once, 12 to 16 MB stay. It has fonts for Windows 10,
  seen on Windows 11 only.
- **Drag and drop** anywhere on the window: all cards light up, the nearest one takes the files, and their
  picture stays beside the pointer with "Send to laptop". On Settings it goes to the cards first.
- **Settings** (gear, tray menu): a default receive folder and one per paired PC, this PC's name,
  notifications, start at sign-in, hiding from the local network, and entries in Explorer's Send to and in
  Filey's menus. The Filey entries are lines in its `Actions.conf`, set and removed by the switch. A
  hidden PC neither searches nor announces itself, and "Add a PC" then opens the code form.
- **Icon:** the spotlight, picked by the owner; the tray shows the same sign, drawn by beam. The owner
  rejected the paper plane (Telegram) and radio waves (the volume icon), and wants icons
  plain: one shape, one soft gradient, no glow or effects.
- **Public:** `ThrowTop/beam-releases` has the README and v0.1.0, not signed. beam does not update itself.
- **Installed:** the PC runs v0.1.0, with the Filey entries on. The laptop still has the build before it (same
  protocol, but 70 wakeups a second after 20 minutes): it was asleep, update it.
- **After sleep:** the laptop slept and woke with beam running, which was idle afterwards: 8 s of processor time
  in 19 minutes.
- Speed is about 3 MB/s to the laptop, the same as its downloads. The owner is fine with it.

## Not tested

- A link, or beam itself after the first pairing, between two different networks. Suggest that the owner
  opens a link on a phone with Wi-Fi off.
- Links in Firefox and Safari.
- In the app: the file and folder dialogs, "Received files" and "Show", pairing by code, the start at sign-in
  switch, a notification on screen and a click on it, the entries clicked in the real Filey and Explorer.
- The window has no screen reader support. Keyboard use works.

## Next

1. **For agents** (owner, 2026-12-25): `--json`, status and progress in `beam.exe`, then a small `beam mcp`
   server over stdin and stdout, in C++. `beam send` works beside a running `beam-app`; `beam receive` does not.
2. Before beam's source goes public: a license, private paths in the docs and `CMakeLists.txt`.

## A release

Raise the version in `CMakeLists.txt`, commit hyperdht-cpp, run `dev.ps1 -Task test` and `tools/package.ps1`, then
`gh release create v<version> build/package/beam-<version>-*.zip -R ThrowTop/beam-releases`.

## Updating the owner's PCs

1. Check that no transfer runs (`beam-app` uses no CPU for 2 s), stop it, and copy `beam.exe` and
   `beam-app.exe` from `build/release` to `%LOCALAPPDATA%\Programs\beam`. The files stay locked for up to
   3 s after it ends: retry. Start `beam-app.exe --background`.
2. Laptop: put both programs in a folder, `beam send laptop <folder>`, then have an agent there do step 1
   and compare SHA-256. In T3 Code the laptop is the linked environment `book2pro`; its thread "Pair
   laptop with PC and test beam transfer" does such jobs (`t3_thread_send`). When it does not answer, the
   laptop is asleep: ask the owner to wake it.
