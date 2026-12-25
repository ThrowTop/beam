# beam

Sends files and folders straight from one of your PCs to another, on any network. No account, no
server, no size limit. Interrupted transfers continue where they stopped.

The PCs find each other by public key on the public [HyperDHT](https://github.com/holepunchto/hyperdht)
network and connect directly by UDP hole punching; everything between them is encrypted. Only PCs
you paired can connect. For everybody else there are links, which open in a browser.

On both PCs, once:

    beam code                      # shows this PC's code
    beam nearby                    # PCs receiving on this network, and their codes
    beam pair <other code> laptop  # allow the other PC and name it

Then:

    beam receive                   # on the PC that receives, leave it running
    beam send laptop C:\photos     # on the PC that sends
    beam link C:\photos            # a download link for anyone, until Ctrl+C

Received files go to `Downloads\beam`; `beam folder <path>` changes that. An existing file is never
overwritten: a different one with the same name arrives as `name (2)`, an identical one is skipped.

Links are pages of <https://throwtop.dev/beam>. The files go directly from this PC to the browser,
encrypted; the page's server only helps the two find each other. Anyone who has the link can download.

Limits: both PCs must be on and online. If both are behind NATs that change ports per destination
(some VPNs and mobile networks) they cannot connect directly, and there is no relay.
