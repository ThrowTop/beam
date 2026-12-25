# beam

Sends files and folders straight from one of your PCs to another, on any network. No account, no
server, no size limit. Interrupted transfers continue where they stopped.

The PCs find each other by public key on the public [HyperDHT](https://github.com/holepunchto/hyperdht)
network and connect directly by UDP hole punching; everything between them is encrypted. Only PCs
you paired can connect. For everybody else there are links, which open in a browser.

Start `beam-app.exe` on both PCs. Once, on the same network: press + on one of them and pick the
other. Both show a number; if it is the same, click Same Number on both. For a PC on another network,
Use a Code instead: enter each PC's code on the other one. Then:

- Drop files or folders on the PC's card, or right-click them in Explorer and pick
  Send to > `<name> (beam)`. In Filey, turn its entries on in Settings.
- To send to somebody without beam, drop the files on "Anyone, with a link" (or Send to > Anyone,
  with a link). The link is copied; whoever opens it downloads straight from this PC, as often and
  by as many people as you like, until you press Stop or quit beam. Their progress is shown.
- If the other PC is off, the transfer waits until it is back, as long as beam keeps running.
- Closing the window leaves beam in the notification area, still receiving. That costs about 6 MB of
  memory and next to no processor time. Its menu has Settings and Quit.
- Settings (the gear, or Ctrl+comma): this PC's name, whether PCs on the local network can find it,
  start at sign-in, the entries in the right-click menus of Explorer (Send to) and
  [Filey](https://github.com/ThrowTop/Filey-releases), notifications when files arrive, and the folder for received files, with another
  one for each PC if you like.

`beam.exe` does the same from a terminal, with the same identity and pairings. Do not run
`beam receive` while `beam-app` runs: they would be one PC announced twice.

    beam code                      # shows this PC's code
    beam nearby                    # PCs with beam open on this network, and their codes
    beam pair <other code> laptop  # allow the other PC and name it
    beam receive                   # receives until closed
    beam send laptop C:\photos
    beam link C:\photos            # a download link for anyone, until Ctrl+C

Received files go to `Downloads\beam`; Settings or `beam folder <path>` changes that. An existing file is never
overwritten: a different one with the same name arrives as `name (2)`, an identical one is skipped.

A link opens the page <https://throwtop.dev/beam>. The files go straight from this PC to the browser,
encrypted, and are never uploaded. Two computers cannot find each other on their own, so a tiny script on
Cloudflare passes a few short messages between them first ("here is how to reach me"). It never gets
the files. Anyone who has the link can download.

While it runs, beam shows this PC's name and code to everybody on the local network. That lets nobody
connect: only paired PCs can. Settings can hide it; the PC then neither finds others nor is found, and
pairs with a code.

Limits: both PCs must be on and online. If both are behind NATs that change ports per destination
(some VPNs and mobile networks) they cannot connect directly, and there is no relay. The same holds for links; the page then says so.
