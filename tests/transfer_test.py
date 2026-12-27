"""End-to-end transfers between beam identities on this PC, over the public HyperDHT network.

python -I tests/transfer_test.py <beam.exe> <empty work folder> [speed-MB]
"""
import ctypes, hashlib, json, os, pathlib, subprocess, sys, threading, time, traceback

BEAM, WORK = pathlib.Path(sys.argv[1]).resolve(), pathlib.Path(sys.argv[2]).resolve()
SPEED_MB = int(sys.argv[3]) if len(sys.argv) > 3 else 512


class Pc:
    def __init__(self, scenario, name):
        self.root = WORK / scenario / name
        self.root.mkdir(parents=True)
        self.name, self.inbox = name, self.root / "inbox"
        self.log = self.root / "receive.log"
        self.receiver = None
        self.run("folder", self.inbox)
        self.code = self.run("code").stdout.strip()

    def args(self, *args):
        return [str(BEAM), "--home", str(self.root / "home"), *map(str, args)]

    def run(self, *args, timeout=60):
        return subprocess.run(self.args(*args), capture_output=True, encoding="utf8", timeout=timeout)

    def receive(self):
        with open(self.log, "ab") as log:
            self.receiver = subprocess.Popen(self.args("receive"), stdout=log, stderr=log)
        self.wait_log("Ready.", 30)

    def text(self):
        return self.log.read_text("utf8") if self.log.exists() else ""

    def wait_log(self, text, timeout):
        end = time.time() + timeout
        while text not in self.text():
            assert time.time() < end and self.receiver.poll() is None, f"no {text!r} in: {self.text()}"
            time.sleep(0.05)

    def kill(self):
        if self.receiver:
            self.receiver.kill()
            self.receiver.wait()


def pcs(scenario, pair=True):
    a, b = Pc(scenario, "a"), Pc(scenario, "b")
    a.run("pair", b.code, "b")
    if pair:
        b.run("pair", a.code, "a")
    return a, b


def make(path, size):
    path.parent.mkdir(parents=True, exist_ok=True)
    with open(path, "wb") as f:
        while size > 0:
            f.write(os.urandom(min(size, 1 << 20)))
            size -= 1 << 20
    return path


def digest(path):
    with open(path, "rb") as f:
        return hashlib.file_digest(f, "blake2b").hexdigest()


def speed():
    a, b = pcs("speed")
    source = make(a.root / "big.bin", SPEED_MB << 20)
    b.receive()
    start = time.time()
    sent = a.run("send", "b", source, timeout=120)
    print(f"speed: {SPEED_MB} MiB, {time.time() - start:.1f} s with connecting\n{sent.stdout}{sent.stderr}")
    assert sent.returncode == 0 and digest(source) == digest(b.inbox / "big.bin")
    b.kill()


def folder():
    a, b = pcs("folder")
    tree = a.root / "photos é"
    sizes = {"empty.txt": 0, "one.txt": 1, "sub/日本.bin": 65536, "sub/deep/x.bin": 65537, "sub/big.bin": 9_000_000}
    for name, size in sizes.items():
        make(tree / name, size)
    b.receive()
    sent = a.run("send", "b", tree)
    assert sent.returncode == 0, sent.stdout + sent.stderr
    for name in sizes:
        got = b.inbox / tree.name / name
        assert digest(got) == digest(tree / name), name
        assert got.stat().st_mtime_ns == (tree / name).stat().st_mtime_ns, name
    again = a.run("send", "b", tree)
    assert again.stdout.count("Already there") == len(sizes), again.stdout
    make(tree / "one.txt", 5)  # A changed file must not overwrite the received one.
    assert a.run("send", "b", tree / "one.txt", tree / "sub").returncode == 0
    make(tree / "one.txt", 6)
    assert a.run("send", "b", tree / "one.txt").returncode == 0
    assert (b.inbox / "one.txt").stat().st_size == 5 and (b.inbox / "one (2).txt").stat().st_size == 6
    assert not (b.inbox / ".beam").exists(), "partial files left"
    with open(b.root / "home" / "config.txt", "a", encoding="utf8") as config:  # As the app does while it runs
        config.write(f"peer-folder {a.code} {b.root / 'only a'}\n")
    assert a.run("send", "b", tree / "one.txt").returncode == 0
    assert (b.root / "only a" / "one.txt").stat().st_size == 6, "not in the folder for this PC"
    b.kill()


def resume():
    a, b = pcs("resume")
    source = make(a.root / "big.bin", 1 << 30)
    b.receive()
    sender = subprocess.Popen(a.args("send", "b", source), stdout=subprocess.PIPE, encoding="utf8")
    end = time.time() + 40
    while not any(p.stat().st_size > 50 << 20 for p in (b.inbox / ".beam").glob("*.part")):
        assert time.time() < end and sender.poll() is None, b.text()
        time.sleep(0.02)
    b.kill()  # The receiver dies; the running sender has to find it again.
    part = next((b.inbox / ".beam").glob("*.part")).stat().st_size
    assert part < source.stat().st_size, "finished before the kill"
    b.receive()
    out = sender.communicate(timeout=120)[0]
    assert sender.returncode == 0 and "continuing at" in out, out
    assert digest(source) == digest(b.inbox / "big.bin")
    print(f"resume: killed at {part >> 20} MiB\n{out}")
    b.kill()


def stranger():
    a, b = pcs("stranger", pair=False)
    source = make(a.root / "x.bin", 1000)
    b.receive()
    sender = subprocess.Popen(a.args("send", "b", source), stdout=subprocess.PIPE, encoding="utf8")
    time.sleep(15)
    assert sender.poll() is None, "gave up or succeeded"
    assert "Connection from" not in b.text() and not b.inbox.exists()
    b.run("pair", a.code, "a")  # Pairing works while beam is running.
    out = sender.communicate(timeout=60)[0]
    assert sender.returncode == 0 and digest(source) == digest(b.inbox / "x.bin"), out
    b.kill()


def read_json(raw):
    """The lines of --json, and that they keep their promises."""
    assert raw.endswith(b"\n") and b"\r" not in raw, raw[-200:]
    events = [json.loads(line) for line in raw.decode("utf8").splitlines()]
    progress = [event for event in events if event["event"] == "progress"]
    done = [event["done"] for event in progress]
    assert done == sorted(done) and all(event["done"] <= event["total"] for event in progress), done
    if events[-1]["event"] == "finished":
        assert events[-2] == progress[-1] and done[-1] == progress[-1]["total"], events[-3:]
    return events


def windows_of(pids):
    found = []
    @ctypes.WINFUNCTYPE(ctypes.c_int, ctypes.c_void_p, ctypes.c_void_p)
    def each(window, _):
        pid = ctypes.c_ulong()
        ctypes.windll.user32.GetWindowThreadProcessId(ctypes.c_void_p(window), ctypes.byref(pid))
        if pid.value in pids and ctypes.windll.user32.IsWindowVisible(ctypes.c_void_p(window)):
            found.append(window)
        return 1
    ctypes.windll.user32.EnumWindows(each, None)
    return found


def for_programs():
    a, b = pcs("json")
    def start(*args):
        return subprocess.Popen(a.args(*args), stdout=subprocess.PIPE, stderr=subprocess.PIPE, creationflags=subprocess.CREATE_NO_WINDOW)
    def finish(process, timeout=120):
        out, err = process.communicate(timeout=timeout)
        assert not err, err
        return read_json(out), process.returncode
    for args in (("send", "--json", "nobody", "x"), ("send", "--json", "b", a.root / "missing"), ("send", "--json", "b"),
                 ("link", "--json", a.root / "missing"), ("link", "--json"), ("send", "--json", "b", a.root / "home", a.root / "missing")):
        events, code = finish(start(*args))
        assert code == 1 and [event["event"] for event in events] == ["error"] and events[0]["problem"], (args, events)

    # A PC that is off, for longer than a send without --wait keeps trying.
    big, tree = make(a.root / "big.bin", 1 << 30), a.root / "日本 'é"
    for i in range(300):
        make(tree / f"{i}.txt", i)
    waiting = start("send", "--wait", "--json", "b", tree)
    events, code = finish(start("send", "--json", "b", tree))
    assert code == 1 and events[-1]["event"] == "error" and "problem" not in events[0] and events[1]["problem"], events
    assert waiting.poll() is None, "gave up"
    b.receive()
    events, code = finish(waiting)
    assert code == 0 and events[-1] == {"event": "finished", "sent": 300, "skipped": 0, "failed": 0}, events[-1]
    assert next(event for event in events if event["event"] == "progress")["file"].startswith(tree.name + "/")

    # Ended in the middle, like Glint does it. The next one continues; another one at the same time does not mind.
    sender, first = start("send", "--json", "b", big), []
    while not first or first[-1].get("done", 0) < 50 << 20:
        line = sender.stdout.readline()
        assert line, first
        first.append(json.loads(line))
    assert not windows_of({sender.pid}), "a window"
    sender.kill()  # TerminateProcess
    sender.communicate()
    begin = time.time()
    second = start("send", "--json", "b", tree, big)
    third = start("send", "--json", "b", make(a.root / "other.bin", 200 << 20))
    (events, code), (others, other_code) = finish(second), finish(third)
    assert code == 0 and events[-1] == {"event": "finished", "sent": 1, "skipped": 300, "failed": 0}, events[-1]
    assert other_code == 0 and others[-1]["sent"] == 1, others[-1]
    start_at = next(event["done"] for event in events if event.get("file") == "big.bin")
    assert start_at >= 40 << 20, f"started over at {start_at}"
    count = sum(event["event"] == "progress" for event in events + others)
    assert count <= 12 * (time.time() - begin) + 6, f"{count} progress lines"
    assert digest(big) == digest(b.inbox / "big.bin") and digest(a.root / "other.bin") == digest(b.inbox / "other.bin")
    assert not (b.inbox / ".beam").exists(), "partial files left"
    print(f"json: killed at {first[-1]['done'] >> 20} MiB, continued at {start_at >> 20} MiB")

    # One file fails, the others go on.
    locked = make(a.root / "two" / "a.bin", 5)
    make(a.root / "two" / "b.bin", 5)
    handle = ctypes.windll.kernel32.CreateFileW(str(locked), 0x80000000, 0, None, 3, 0, None)
    events, code = finish(start("send", "--json", "b", a.root / "two"))
    ctypes.windll.kernel32.CloseHandle(handle)
    assert code == 1 and events[-1] == {"event": "finished", "sent": 1, "skipped": 0, "failed": 1}, events
    assert [event["file"] for event in events if event["event"] == "failed"] == ["two/a.bin"], events
    b.kill()


failed = []


def attempt(test):
    start = time.time()
    try:
        test()
        print(f"PASSED {test.__name__} ({time.time() - start:.0f} s)", flush=True)
    except Exception:
        failed.append(test.__name__)
        print(f"FAILED {test.__name__}\n{traceback.format_exc()}", flush=True)


if SPEED_MB:
    attempt(speed)
threads = [threading.Thread(target=attempt, args=(test,)) for test in (folder, resume, stranger, for_programs)]
for thread in threads: thread.start()
for thread in threads: thread.join()
sys.exit(bool(failed))
