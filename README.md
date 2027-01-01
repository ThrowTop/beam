<div align="center">

<img src="assets/icon.png" width="112" alt="beam icon">

# beam

**Drop files on it and they arrive on your other PC. Or on anyone's, with a link.**

No cloud. No account. No size limit. Open source.

[![Latest release](https://img.shields.io/github/v/release/ThrowTop/beam?style=for-the-badge&label=latest&color=ff5c2e)](../../releases/latest)
[![Downloads](https://img.shields.io/github/downloads/ThrowTop/beam/total?style=for-the-badge&color=30a14e)](../../releases)
[![Windows 10 | 11](https://img.shields.io/badge/Windows-10%20%7C%2011%20x64-6e7681?style=for-the-badge)](#install)
[![Released](https://img.shields.io/github/release-date/ThrowTop/beam?style=for-the-badge&label=released&color=6e7681)](../../releases/latest)

<a href="../../releases/latest/download/beam.exe"><img src="https://img.shields.io/badge/Download_for_Windows-ff5c2e?style=for-the-badge&logo=windows&logoColor=white" height="44" alt="Download for Windows"></a>

<br><br>

<img src="screenshots/drag.gif" width="900" alt="A folder dragged onto the laptop's card, which starts sending, then four files dragged onto the link card, which makes a download link">

</div>

## Why

<table>
<tr>
<td width="50%" valign="top">

### Straight to the other PC
Files go directly from one PC to the other, encrypted, on the same Wi-Fi or across the internet. Nothing is uploaded anywhere.

</td>
<td width="50%" valign="top">

### A link for everyone else
Drop files on "Anyone, with a link" and paste the link in a chat. It opens in a browser, with nothing to install.

</td>
</tr>
<tr>
<td valign="top">

### It picks up where it stopped
Connection lost in the middle of 80 GB? It continues from there. PC off? beam keeps trying until it is back. A PC that is plugged in stays awake until it is done.

</td>
<td valign="top">

### Only your PCs
You pair two PCs once, by comparing a number on both screens or with a code that works a single time. Nobody else can send you anything.

</td>
</tr>
<tr>
<td valign="top">

### Tiny
One file of 6 MB. Native C++ and plain Win32, drawn without the graphics card. No Electron, no runtime.

</td>
<td valign="top">

### Never overwrites
A different file with the same name arrives as `name (2)`. The same file is skipped.

</td>
</tr>
<tr>
<td colspan="2" valign="top">

### Shared folders
Share a folder and give its code to a friend, or use it on your own other PC. They get a copy that follows yours, and they cannot change your files.

</td>
</tr>
</table>

## Runs all day, costs nothing

<div align="center">
<img src="assets/idle.svg" width="760" alt="Idle in the background, beam uses 7 MB of memory and 0.05% of one core, LocalSend 159 MB and 0.68%">
</div>

beam sits in the notification area so that files can arrive at any time, so waiting has to be free. It
does not poll and sets no timers of its own: Windows wakes it when something happens.

<sub>Both measured at the same time over two minutes on a Ryzen 7 7800X3D, running in the background with no transfer: beam 0.1.0 after 22 minutes, LocalSend 1.18.2 after several hours. Memory is private memory. Once you have opened its window, beam keeps 12 to 16 MB.</sub>

## Right-click, send

Right-click files or folders and open **Beam**: your PCs are in it, and **Anyone, with a link**. On Windows 11
it is under **Show more options**. [Filey](https://github.com/ThrowTop/Filey-releases) has it in its menu too.

## Send to anyone

The other person opens the link on any computer or phone and downloads straight from your PC. You see
how far they are. The link works while beam runs, until you press Stop, also after a restart. It gives
only the files you shared, not what you add to their folder later.

<div align="center">
<img src="screenshots/link.webp" width="900" alt="beam showing a link being downloaded, next to the page on a phone">
</div>

No Windows? [throwtop.dev/beam](https://throwtop.dev/beam) sends files from one browser to another in the same way.

In Chrome and Edge on a computer, a large download goes on where it stopped even after the tab was closed: open the link again and
press **Continue**. Other browsers can be too small for very large files; the page then says so first.

## Check that it arrived whole

Press **Verify** next to a finished transfer. Both PCs read the files again and compare them, so it also finds what was changed,
deleted or damaged since. For large files that takes a while.

## Share a folder

1. Under **Shared folders**, press **Share a folder**, then **Copy code**, and send the code to whoever should have it.
2. They press **Join one**, paste the code and choose where the copy goes.

What you add, change or delete follows within seconds while both PCs are on. Nothing comes back: your folder is only
read. If somebody edits a file in their copy and yours changes later, their version is kept as `name (my copy)`. Files you
delete go to their Recycle Bin.

<div align="center">
<img src="screenshots/folders.png" width="560" alt="beam with two PCs, a shared folder that one PC is connected to, and an up-to-date copy of somebody else's">
</div>

The switch next to a folder pauses it, and **Sync now** compares everything again. Everybody with the code can read the
folder. **New code** makes the old one useless, for all of them at once.

## One clipboard for your PCs

Copy on one PC, paste on the other: text and screenshots, straight from PC to PC and encrypted.

Right-click the other PC's card and choose **Share the clipboard**, then do the same on that PC. It only works while both have it on,
and either side can switch it off at any time. The card says whether it works.

- What a password manager marks as private is not sent. If yours does not do that, a copied password goes to your other PC too.
- Formatting is not sent, only the text. For files, drop them on the card.
- A PC that is off does not get later what you copied meanwhile.

## Your way

Choose where files from each PC go, hide this PC from the local network, start with Windows, add beam to the Start menu, or leave the
right-click menu as it was.

<div align="center">
<img src="screenshots/settings.png" width="560" alt="beam's settings">
</div>

Prefer a terminal? `beam.exe` is also a command:

```
beam send laptop C:\photos     # to your own PC
beam verify laptop C:\photos   # compare what you sent with what is there now
beam link C:\photos            # a download link for anyone, until Ctrl+C
beam nearby                    # PCs with beam open on this network
beam receive                   # receive without the app; not while the app runs
beam share C:\photos           # a code for a read-only copy that follows the folder, until Ctrl+C
beam copy <code> D:\photos     # keep such a copy, until Ctrl+C
beam register                  # into the Start menu and Windows' list of apps
beam update                    # get the newest version
beam unregister                # quit the app and take everything of beam out of Windows
```

`beam send --wait` keeps trying while the other PC is off. Other programs can use `beam send --json` and `beam link --json`:
[how](docs/json.md).

## SSH to your other PC

A terminal on your other PC, without opening a port or a VPN: beam carries the connection of the `ssh` that comes with
Windows. beam itself runs no commands. The other PC's own SSH server decides who may log in.

1. The other PC needs an SSH server: **Settings → System → Optional features → OpenSSH Server**. Set up a login with a key there.
   beam connects from the PC itself, so the server can listen on `127.0.0.1` only and stay closed to the network.
2. There, allow this PC: `beam allow-ssh my-pc on`, or right-click its card, **Let it use SSH here**.
3. On this PC, add to `.ssh\config` in your user folder:

```
Host laptop
    User me
    ProxyCommand "C:/path/to/beam.exe" ssh-pipe laptop
```

Then `ssh laptop`, `scp` and `sftp` work as usual, as long as beam runs on the other PC.

## Install

1. Download `beam.exe` from the [latest release](../../releases/latest) and put it where it can stay.
2. Start it on both PCs. No administrator rights needed.
3. Press **+** on one PC, pick the other, and check that both show the same number. Is the other PC on
   another network? Choose **Use a code**, type the code one PC shows on the other one, and press **Allow** on the first.

Files arrive in `Downloads\beam` until you choose another folder.

To find beam by searching, turn on **In the Start menu** in its Settings. Windows' list of installed apps can then uninstall it:
that ends beam and removes its entries. Its file and your settings stay until you delete them.

beam keeps itself up to date: when it starts or you open its window, at most once a day, it looks here for a new release. A new
version is used from beam's next start. Turn it off with **Update automatically** in its Settings.

beam is not signed yet, so Windows may show "Windows protected your PC": **More info**, then **Run anyway**.

Windows 10 or 11, x64. Before Windows 11 24H2, a black window can flash up for a moment when beam starts.

## Good to know

- Both PCs have to be on. There is no server that keeps your files in between.
- Between your PCs, beam connects directly or not at all. Some VPNs, mobile and company networks do not allow that:
  `beam diagnose laptop` says what yours does, and why the last transfers were as fast as they were.
- A link connects directly too. Only where no direct way exists, a download of up to 90 MB goes through a relay on Cloudflare. It is
  encrypted from end to end: Cloudflare sees IP addresses, times and sizes, but never names or contents. The relay has a small
  allowance for each day.
- As with anything peer-to-peer, the two sides can see each other's IP address.
- Two computers cannot find each other on their own. Your PCs use the public
  [HyperDHT](https://github.com/holepunchto/hyperdht) network for that, links a tiny script on Cloudflare
  that passes a few short messages. Neither can read your files.
- While it runs, beam shows this PC's name and code to the local network. Only paired PCs can connect, and
  Settings can hide it.

## Build it

Needs Windows, PowerShell 7, LLVM (Clang), the Windows SDK, CMake 4.3, Ninja and Git, and Python for the tests.

```powershell
./dev.ps1 -Task deps   # once: gets the libraries
./dev.ps1              # build/release/beam.exe
./dev.ps1 -Task test
./dev.ps1 -Task fuzz   # memory errors and broken messages
```

## License

[MIT](LICENSE). The libraries keep their own licenses, which are in [licenses.txt](assets/licenses.txt) and in the program: `beam licenses`. The
connections are made by [hyperdht-cpp](https://github.com/jjacke13/hyperdht-cpp) (LGPL-3.0) with
[our changes](cmake/hyperdht-cpp.patch).
