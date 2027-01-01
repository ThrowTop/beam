# beam for other programs

`beam send --json` and `beam link --json` print one JSON object per line on the standard output, in UTF-8, each one at once.
Nothing else is printed. Start `beam.exe` with `CREATE_NO_WINDOW`, read the lines, and end the process to cancel: a send of
the same file later continues where it stopped. Ignore events and fields you do not know.

## beam send --json [--wait] \<name> \<path>...

```
{"event":"connecting","peer":"laptop","problem":"not online"}
{"event":"connected","peer":"laptop"}
{"event":"checking","file":"photos/a.jpg","bytes":123}
{"event":"progress","file":"photos/a.jpg","done":123,"total":456,"files":2,"total_files":5,"speed":789}
{"event":"failed","file":"photos/b.jpg","problem":"..."}
{"event":"finished","sent":4,"skipped":1,"failed":0}
{"event":"error","problem":"..."}
```

- `connecting`: `problem` only after an attempt failed or the connection was lost.
- `checking`: a file continues, and first the PCs compare the `bytes` that arrived before. For tens of GB that takes a minute or more,
  without `progress` meanwhile. It can come twice for a file, once for each PC.
- `progress`: at most about five a second, and one right before `finished`. `done` and `total` are bytes of the whole send, and
  `speed` is bytes per second. `done` is what the other PC confirmed, what it had already, and all of a file that failed, so it
  never goes back and ends at `total`. `files` are those sent or skipped.
- `failed`: one file; the others go on.
- `error` with "not enough disk space" comes before anything is sent, when all of it together does not fit there.
- The last line is `finished` or `error`. After `error` nothing more is sent. A path that does not exist is an `error`, before anything is sent.
- The exit code is 0 only when every file was sent or skipped.
- Without `--wait`, beam gives up after about 30 seconds without a connection. With it, beam keeps trying until the other PC is there.
  In versions after 0.1.5, a send of which something has arrived goes on trying for about 5 minutes without `--wait` too.

## beam link --json \<path>...

```
{"event":"link","url":"https://throwtop.dev/beam/#..."}
{"event":"ready"}
{"event":"reconnecting"}
{"event":"receiver","number":1,"state":"receiving","done":123,"total":456,"speed":789}
{"event":"failed","file":"C:\\photos\\b.jpg","problem":"..."}
{"event":"error","problem":"..."}
```

- The link works from `ready` on. Without a network there is no `ready`, and beam keeps trying.
- `receiver`: everybody who opens the link gets a number. States: `connecting`, `looking` (at the list of files), `receiving`, `done`, `left`,
  `failed` (no direct connection). The same number can come back after `left` or `failed`.
  In versions after 0.1.5, `"relay":true` is there while it goes through the relay, because no direct connection was possible.
- `failed`: a file in a folder that cannot be read and is not in the link. It comes before `link`.
- The link lives as long as the process.
