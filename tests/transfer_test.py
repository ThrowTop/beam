"""End-to-end transfers between beam identities on this PC, over the public HyperDHT network.

python -I tests/transfer_test.py <beam.exe> <empty work folder> [speed-MB] [test]...
"""
import ctypes, hashlib, json, os, pathlib, shutil, socket, subprocess, sys, threading, time, traceback
from ipaddress import ip_address, ip_network

BEAM, WORK = pathlib.Path(sys.argv[1]).resolve(), pathlib.Path(sys.argv[2]).resolve()
SPEED_MB = int(sys.argv[3]) if len(sys.argv) > 3 else 512


everybody = []


class Pc:
    def __init__(self, scenario, name):
        self.root = WORK / scenario / name
        self.root.mkdir(parents=True)
        self.name, self.inbox = name, self.root / "inbox"
        self.log = self.root / "receive.log"
        self.receiver, self.app, self.thread = None, None, threading.get_ident()
        everybody.append(self)
        self.beam = BEAM
        self.run("folder", self.inbox)
        self.code = self.run("code").stdout.strip()

    def args(self, *args):
        return [str(self.beam), "--home", str(self.root / "home"), *map(str, args)]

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
        for process in (self.receiver, self.app):
            if process:
                process.kill()
                process.wait()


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
    assert sender.returncode == 0 and "continuing at" in out and out.count("Checking what arrived before of big.bin") == 1, out
    assert "Checking what arrived before of big.bin" in b.text(), b.text()
    assert digest(source) == digest(b.inbox / "big.bin")
    print(f"resume: killed at {part >> 20} MiB\n{out}")
    b.kill()


def sparse(path, size):
    """A file that takes no space."""
    path.parent.mkdir(parents=True, exist_ok=True)
    path.touch()
    subprocess.run(["fsutil", "sparse", "setflag", str(path)], check=True, capture_output=True)
    # Not truncate(): Python writes zeros up to there, which fills the drive.
    subprocess.run(["fsutil", "file", "seteof", str(path), str(size)], check=True, capture_output=True)
    return path


def full():
    a, b = pcs("full")
    free = shutil.disk_usage(WORK).free
    small, huge = make(a.root / "all" / "a small one.bin", 1000), sparse(a.root / "all" / "huge.bin", free + (20 << 30))
    b.receive()
    begin = time.time()
    sent = a.run("send", "b", a.root / "all")
    assert sent.returncode == 1 and "not enough disk space: " in sent.stdout and sent.stdout.count("Connecting") == 1, sent.stdout
    assert "not enough disk space: " in b.text() and not (b.inbox / "all").exists(), b.text()
    # What is there already needs no space.
    there = sparse(b.inbox / "all" / "huge.bin", huge.stat().st_size)
    os.utime(there, ns=(huge.stat().st_mtime_ns,) * 2)
    sent = a.run("send", "b", a.root / "all")
    assert sent.returncode == 0 and digest(small) == digest(b.inbox / "all" / small.name), sent.stdout
    b.kill()


def verify():
    a, b = pcs("verify")
    tree = a.root / "photos é"
    for name, size in {"empty.txt": 0, "sub/日本.bin": 65537, "sub/big.bin": 90_000_000, "same length.bin": 5000, "gone.txt": 5, "edited.txt": 5}.items():
        make(tree / name, size)
    b.receive()
    make(b.inbox / tree.name / "empty.txt", 3)  # So that it arrives as "empty (2).txt".
    assert a.run("send", "b", tree).returncode == 0 and (b.inbox / tree.name / "empty (2).txt").exists()
    good = a.run("verify", "b", tree)
    assert good.returncode == 0 and good.stdout.count("The same: ") == 6 and "Failed" not in good.stdout, good.stdout
    there = b.inbox / tree.name
    changed = there / "same length.bin"
    times = (changed.stat().st_mtime_ns,) * 2
    with open(changed, "r+b") as f:  # As a bad drive does it: neither the size nor the time shows it.
        f.seek(4000)
        byte = f.read(1)[0]
        f.seek(4000)
        f.write(bytes([byte ^ 1]))
    os.utime(changed, ns=times)
    (there / "gone.txt").unlink()
    (there / "edited.txt").write_text("other")
    bad = a.run("verify", "b", tree)
    assert bad.returncode == 1 and bad.stdout.count("The same: ") == 3, bad.stdout
    for name, reason in {"same length.bin": "its contents are different there", "gone.txt": "it is not there", "edited.txt": "it was changed there or here"}.items():
        assert f"{name}: {reason}" in bad.stdout, bad.stdout
    assert "Failed" not in b.text(), b.text()
    b.kill()


def app_restart():
    """The app ends in the middle of a send, and while the other PC is off: both sends go on when it starts again."""
    a, b = pcs("app")
    big, tree = make(a.root / "big.bin", 1 << 30), a.root / "photos é"
    make(tree / "sub" / "one.bin", 70_000)
    gone = make(a.root / "gone.bin", 5)
    saved = a.root / "home" / "sends"
    def app(*args):
        return subprocess.Popen(a.args(*args), stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    def start():
        a.app = app("--background")
        time.sleep(2)
    def wait(what, timeout=60):
        end = time.time() + timeout
        while not what():
            assert time.time() < end, b.text()
            time.sleep(0.02)
    b.receive()
    start()
    app("--send", "b", big).wait(10)
    wait(lambda: any(p.stat().st_size > 100 << 20 for p in (b.inbox / ".beam").glob("*.part")))
    a.kill()
    b.kill()
    assert len(list(saved.iterdir())) == 1 and not (b.inbox / "big.bin").exists(), "finished before the kill"
    start()
    app("--send", "b", tree, gone).wait(10)
    wait(lambda: len(list(saved.glob("*.txt"))) == 2)  # Not the ".new" that is still being written
    a.kill()
    gone.unlink()
    start()
    b.receive()
    wait(lambda: not list(saved.iterdir()), 90)
    a.kill()
    assert digest(big) == digest(b.inbox / "big.bin") and "continuing at" in b.text(), b.text()
    assert digest(tree / "sub" / "one.bin") == digest(b.inbox / tree.name / "sub" / "one.bin") and not (b.inbox / "gone.bin").exists()
    b.kill()


def power_cut():
    """The receiver's drive lost what was not flushed yet: the length of the file is right, its end is not."""
    a, b = pcs("power")
    source = make(a.root / "big.bin", 1 << 30)
    b.receive()
    sender = subprocess.Popen(a.args("send", "b", source), stdout=subprocess.PIPE, encoding="utf8")
    # A slow drive, as GitHub's, takes a while until the first note.
    while not (any(p.stat().st_size > 200 << 20 for p in (b.inbox / ".beam").glob("*.part")) and list((b.inbox / ".beam").glob("*.safe"))):
        assert sender.poll() is None, b.text()
        time.sleep(0.02)
    b.kill()
    part, note = next((b.inbox / ".beam").glob("*.part")), next((b.inbox / ".beam").glob("*.safe"))
    safe, size = int(note.read_text("utf8").split()[0]), part.stat().st_size
    assert 64 << 20 <= safe < size < source.stat().st_size, (safe, size)
    with open(part, "r+b") as f:
        f.seek(safe)
        f.write(bytes(size - safe))
    b.receive()
    out = sender.communicate(timeout=120)[0]
    begins = [line for line in b.text().splitlines() if "continuing at" in line]
    assert sender.returncode == 0 and digest(source) == digest(b.inbox / "big.bin"), out
    assert len(begins) == 1 and f"continuing at {safe / 1e6:.1f} MB" in begins[0], (safe, begins)
    assert not (b.inbox / ".beam").exists(), "partial files left"
    b.kill()


def with_older(new_sends):
    """beam 0.1.5 on one side: many small files and a lost connection."""
    a, b = pcs("old-receives" if new_sends else "old-sends")
    (b if new_sends else a).beam = pathlib.Path(os.environ["OLD"])
    tree = a.root / "many"
    for i in range(400):
        make(tree / f"{i}.bin", i * 37)
    big = make(a.root / "big.bin", 600 << 20)
    b.receive()
    sent = a.run("send", "b", tree)
    assert sent.returncode == 0 and sent.stdout.count("Done: ") == 400, sent.stdout[-2000:]
    assert all(digest(tree / f"{i}.bin") == digest(b.inbox / "many" / f"{i}.bin") for i in range(400))
    sender = subprocess.Popen(a.args("send", "b", big), stdout=subprocess.PIPE, encoding="utf8")
    while not any(p.stat().st_size > 50 << 20 for p in (b.inbox / ".beam").glob("*.part")):
        assert sender.poll() is None, b.text()
        time.sleep(0.02)
    b.kill()
    b.receive()
    out = sender.communicate(timeout=120)[0]
    assert sender.returncode == 0 and "continuing at" in out and digest(big) == digest(b.inbox / "big.bin"), out
    assert not (b.inbox / ".beam").exists(), "partial files left"
    b.kill()


def older_receives(): with_older(True)
def older_sends(): with_older(False)


def diagnose():
    a, b = pcs("diagnose")
    source = make(a.root / "secret name.bin", 100 << 20)
    begin = time.time()
    off = a.run("diagnose", "b")
    assert off.returncode == 1 and "b: no connection: not online." in off.stdout and time.time() - begin < 40, off.stdout
    b.receive()
    on = a.run("diagnose", "b")
    # With Tailscale running, two PCs on one machine reach each other at its 100.64.0.0/10 address.
    tailscale = any(ip_address(ip) in ip_network("100.64.0.0/10") for ip in socket.gethostbyname_ex(socket.gethostname())[2])
    assert on.returncode == 0 and "b: connected in " in on.stdout and (tailscale or ", on this network, " in on.stdout), on.stdout
    assert "Finding other PCs: works" in on.stdout and "This network: " in on.stdout and "The last transfers" not in on.stdout, on.stdout
    sent = a.run("send", "b", source)
    assert sent.returncode == 0 and "Connection: " in sent.stdout and " sent again; the " in sent.stdout, sent.stdout
    print(f"diagnose, off: {off.stdout}on: {on.stdout}{sent.stdout}")
    after = a.run("diagnose").stdout
    assert ": sent, " in after.splitlines()[-1] and "b: " in after.splitlines()[-1] and "secret" not in after, after
    log = b.root / "home" / "log.txt"
    assert ": received, " in log.read_text("utf8") and "secret" not in log.read_text("utf8")
    log.write_text("an old line\n" * 10000, "utf8")  # It does not grow for ever.
    assert a.run("send", "b", make(a.root / "two.bin", 5 << 20)).returncode == 0
    end = time.time() + 10
    while True:
        try:
            if ": received, " in log.read_text("utf8"): break
        except PermissionError: pass  # beam is replacing it right now.
        assert time.time() < end, "no line"
        time.sleep(0.1)
    assert 30_000 < log.stat().st_size < 34_000 and log.read_text("utf8").startswith("an old line"), log.stat().st_size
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
    start_at = next(event["done"] for event in events if event["event"] == "progress" and event["file"] == "big.bin")
    assert [event for event in events if event["event"] == "checking"][0]["file"] == "big.bin", events[:5]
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
        try:
            test()
        finally:  # A test that failed leaves its PCs running.
            for pc in everybody:
                if pc.thread == threading.get_ident(): pc.kill()
        print(f"PASSED {test.__name__} ({time.time() - start:.0f} s)", flush=True)
    except Exception:
        failed.append(test.__name__)
        print(f"FAILED {test.__name__}\n{traceback.format_exc()}", flush=True)


tests = [folder, resume, full, verify, stranger, for_programs, app_restart, power_cut, diagnose]
if "OLD" in os.environ:  # The path of beam.exe 0.1.5
    tests += [older_receives, older_sends]
if len(sys.argv) > 4:  # Only these
    tests = [test for test in tests if test.__name__ in sys.argv[4:]]
if SPEED_MB:
    attempt(speed)
threads = [threading.Thread(target=attempt, args=(test,)) for test in tests]
for thread in threads: thread.start()
for thread in threads: thread.join()
sys.exit(bool(failed))
