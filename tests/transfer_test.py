"""End-to-end transfers between beam identities on this PC, over the public HyperDHT network.

python -I tests/transfer_test.py <beam.exe> <empty work folder> [speed-MB]
"""
import hashlib, os, pathlib, subprocess, sys, threading, time, traceback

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
threads = [threading.Thread(target=attempt, args=(test,)) for test in (folder, resume, stranger)]
for thread in threads: thread.start()
for thread in threads: thread.join()
sys.exit(bool(failed))
