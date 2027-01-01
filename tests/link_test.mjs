// `beam link` against the real page in headless Chromium: contents, folders, resuming, two people at
// once, and a network that allows no direct connection.
//
//   node tests/link_test.mjs <beam.exe> <empty work folder> [page origin]
//   SITE=<checkout of throwtop.github.io> node tests/link_test.mjs <beam.exe> <empty work folder>
//
// With SITE it starts that page and its server on this PC, and tests the relay too. beam.exe then has to be built
// for it: cmake --preset release -B build/links -DCMAKE_RUNTIME_OUTPUT_DIRECTORY=<here>/build/links -DBEAM_TEST_SIGNAL=ON
//
// Needs playwright-core (npm install playwright-core) next to the work folder or in NODE_PATH, and
// its Chromium (npx playwright-core install chromium-headless-shell),
// or BROWSER=<path of a Chromium>. ONLY=<start of a name>|<another> runs some of the tests.
// FULL=1 with SITE: only one download of nearly 1 GB through the relay, with its real limit.
// OLD=1: beam.exe is 0.1.4 or older. MANY=1 adds a folder of 5,000 files. For example, in build/link-test:
//   npm install playwright-core && mkdir work && node ../../tests/link_test.mjs ../release/beam.exe work
import { spawn, spawnSync } from "node:child_process";
import { createHash, randomBytes } from "node:crypto";
import fs from "node:fs";
import { createRequire } from "node:module";
import path from "node:path";

const beam = path.resolve(process.argv[2]), work = path.resolve(process.argv[3]), site = process.env.SITE;
const origin = site ? "http://localhost:5291" : process.argv[4] ?? "https://throwtop.dev";
const { chromium } = createRequire(path.join(work, "x.js"))("playwright-core");
const sha = (bytes) => createHash("sha256").update(bytes).digest("hex");
const make = (name, size) => {
  const file = path.join(work, name), bytes = randomBytes(size);
  fs.mkdirSync(path.dirname(file), { recursive: true });
  fs.writeFileSync(file, bytes);
  return sha(bytes);
};
const big = make("big.bin", 150e6);
const some = make("some.bin", 40e6);
const tree = { "tree/a.txt": make("tree/a.txt", 100), "tree/sub/b\u00e5.bin": make("tree/sub/b\u00e5.bin", 3e6 + 17), "tree/empty": make("tree/empty", 0) };

const browser = await chromium.launch({ executablePath: process.env.BROWSER, args: ["--disable-features=WebRtcHideLocalIpsWithMdns"] });
const peers = `(() => { const R = RTCPeerConnection; window.pcs = []; window.RTCPeerConnection = class extends R { constructor(c) { super(window.block ? { iceTransportPolicy: "relay" } : c); pcs.push(this); } }; })();`;
const files = `delete window.showDirectoryPicker; delete window.showSaveFilePicker;`;
const folders = `window.showDirectoryPicker = async () => (await navigator.storage.getDirectory()).getDirectoryHandle("picked", { create: true });`;
const shares = [];

// Two servers, and a page for each: one as it is, and one whose relay has nothing left.
if (site) {
  const serve = (folder, tool, args, env) => shares.push(spawn(process.execPath, [path.join(site, folder, "node_modules", tool), ...args], { cwd: path.join(site, folder), env: { ...process.env, ...env }, stdio: "ignore" }));
  for (const [number, budget] of [[1, 1e10], [2, 0]]) {
    serve("worker", "wrangler/bin/wrangler.js", ["dev", "--port", `829${number}`, "--inspector-port", "0", "--persist-to", path.join(work, `server ${number}`), "--var", `TEST_RELAY_DAILY:${budget}`, ...(process.env.FULL ? [] : ["--var", "TEST_RELAY_LIMIT:100800000"])]);
    serve("", "vite/bin/vite.js", ["--port", `529${number}`, "--strictPort"], { SIGNAL: `ws://localhost:829${number}` });
  }
  const ready = async (url) => {
    for (const end = Date.now() + 40000; ; await new Promise((resolve) => setTimeout(resolve, 200))) {
      try { await fetch(url); return; } catch { if (Date.now() > end) throw new Error(`nothing at ${url}`); }
    }
  };
  await Promise.all([1, 2].flatMap((number) => [ready(`http://localhost:829${number}`), ready(`http://localhost:529${number}/beam/`)]));
}
const serverOf = (port) => ({ env: { ...process.env, BEAM_TEST_PORT: port } });

function share(...names) { return start([], names); }
function start(options, names, port = "8291") {
  const child = spawn(beam, ["link", ...options, ...names.map((name) => path.join(work, name))], serverOf(port));
  shares.push(child);
  const self = { child, log: "" };
  child.stdout.on("data", (data) => (self.log += data));
  child.stderr.on("data", (data) => (self.log += data));
  self.until = async (text, seconds = 30) => {
    for (const end = Date.now() + seconds * 1000; !self.log.includes(text); await new Promise((resolve) => setTimeout(resolve, 50)))
      if (Date.now() > end || child.exitCode !== null) throw new Error(`no "${text}" in: ${self.log}`);
  };
  return self;
}
async function linkOf(shared) {
  await shared.until("Ready.");
  return shared.log.match(/https:\S+/)[0].replace("https://throwtop.dev", origin);
}
const blocked = "window.block = true;";
const phone = { isMobile: true, hasTouch: true, viewport: { width: 390, height: 844 } };
async function open(link, script, options = {}) {
  const page = await (await browser.newContext({ acceptDownloads: true, ...options })).newPage();
  await page.addInitScript(peers + script);
  await page.goto(link);
  return page;
}
const title = (page, text, timeout = 40000) =>
  page.waitForFunction((text) => document.querySelector("#receive-title").textContent.startsWith(text), text, { timeout })
    .catch(async () => { throw new Error(`no "${text}": ${await page.textContent("#receive")}`); });

const progress = (page) => page.evaluate(() => document.querySelector("#receive-progress progress").value);
const reach = (page, value) => page.waitForFunction((value) => document.querySelector("#receive-progress progress").value > value, value, { timeout: 90000 });
const saved = (page) => page.evaluate(async () => {
  const out = {};
  const walk = async (folder, at) => {
    for await (const [name, entry] of folder.entries()) {
      if (entry.kind === "directory") { await walk(entry, `${at}${name}/`); continue; }
      const hash = await crypto.subtle.digest("SHA-256", await (await entry.getFile()).arrayBuffer());
      out[at + name] = [...new Uint8Array(hash)].map((byte) => byte.toString(16).padStart(2, "0")).join("");
    }
  };
  await walk(await (await navigator.storage.getDirectory()).getDirectoryHandle("picked"), "");
  return out;
});
const same = (got, wanted) => {
  const sorted = (object) => JSON.stringify(Object.entries(object).sort());
  if (sorted(got) !== sorted(wanted)) throw new Error(`${sorted(got)} instead of ${sorted(wanted)}`);
};
// The app, killed in the middle of a download.
async function restarted(name, script, size) {
  const home = path.join(work, `${name} home`), begin = (...more) => {
    const child = spawn(beam, ["--home", home, ...more], serverOf("8291"));
    shares.push(child);
    child.stdout.on("data", (data) => (log += data));
    return child;
  };
  let log = "";
  const small = make(`${name}/a.txt`, 10);
  make(`${name}/kept.bin`, size);
  const kept = sha(fs.readFileSync(path.join(work, `${name}/kept.bin`)));
  let app = begin("--background");
  await new Promise((resolve) => setTimeout(resolve, 1500));
  begin("--link", path.join(work, name));
  for (const end = Date.now() + 15000; !log.includes("https:"); await new Promise((resolve) => setTimeout(resolve, 100))) if (Date.now() > end) throw new Error(`no link: ${log}`);
  const page = await open(log.match(/https:\S+/)[0].replace("https://throwtop.dev", origin), folders + script);
  await title(page, "2 files");
  await page.click("#download");
  await reach(page, 0.3);
  app.kill();
  await new Promise((resolve) => app.once("exit", resolve));
  make(`${name}/added later.txt`, 10);
  const at = await progress(page);
  app = begin("--background");
  await title(page, "Done", 90000);
  same(await saved(page), { [`${name}/a.txt`]: small, [`${name}/kept.bin`]: kept }); // Not the file that was added
  return `went on from ${Math.floor(at * 100)}%`;
}
const HUGE = 620e6, PART = 256 * 1024 * 1024;
let huge;

const tests = {
  async "one file, continued after a lost connection"() {
    const shared = share("big.bin"), page = await open(await linkOf(shared), files);
    await title(page, "1 file");
    const waiting = page.waitForEvent("download", { timeout: 90000 }), begin = Date.now();
    await page.click("#download");
    const value = () => page.evaluate(() => document.querySelector("#receive-progress progress").value);
    await page.waitForFunction(() => document.querySelector("#receive-progress progress").value > 0.2, null, { timeout: 60000 });
    await page.evaluate(() => pcs.at(-1).close());
    await title(page, "Downloading");
    const at = await value();
    await (await waiting).saveAs(path.join(work, "out.bin"));
    if (sha(fs.readFileSync(path.join(work, "out.bin"))) !== big) throw new Error("wrong content");
    if (at < 0.15) throw new Error("started over");
    await title(page, "Done");
    await shared.until("has everything");
    return `${(150 / ((Date.now() - begin) / 1000)).toFixed(0)} MB/s with the interruption`;
  },
  async "a folder"() {
    const page = await open(await linkOf(share("tree")), folders);
    await title(page, "3 files");
    await page.click("#download");
    await title(page, "Done");
    same(await saved(page), tree);

    // The same files again, from a new link: only what is not there any more, or was changed there.
    const shared = share("tree");
    await page.evaluate(async () => {
      const folder = await (await (await navigator.storage.getDirectory()).getDirectoryHandle("picked")).getDirectoryHandle("tree");
      await folder.removeEntry("empty");
      const stream = await (await folder.getFileHandle("a.txt")).createWritable();
      await stream.write("mine");
      await stream.close();
    });
    await page.goto(await linkOf(shared));
    await title(page, "3 files");
    if (await page.textContent("#download") !== "Download all") throw new Error("another link goes on by itself");
    await page.click("#download");
    await title(page, "Done");
    const { "tree/a.txt": a, ...others } = tree;
    if (process.env.OLD) return; // It does not tell when a file was changed, so all of them come again.
    same(await saved(page), { ...others, "tree/a.txt": sha("mine"), "tree/a (2).txt": a });
  },
  async "a large file in a folder, after the tab was closed"() {
    const small = { "tree/a.txt": tree["tree/a.txt"], "tree/sub/b\u00e5.bin": tree["tree/sub/b\u00e5.bin"], "tree/empty": tree["tree/empty"] };
    const link = await linkOf(share("tree", "huge.bin", "changing too.bin"));
    let page = await open(link, folders);
    await title(page, "5 files");
    await page.click("#download");
    await reach(page, 0.6);
    await page.evaluate(() => { window.onbeforeunload = null; });
    const context = page.context();
    page = await context.newPage(); // The first tab goes away without a goodbye.
    await context.pages()[0].close({ runBeforeUnload: false });
    // The first time, there is no room for the parts and the whole file.
    await page.addInitScript(peers + folders + `{
      const write = FileSystemWritableFileStream.prototype.write;
      window.full = 0;
      FileSystemWritableFileStream.prototype.write = function (data) {
        if (data instanceof File && !window.full++) return Promise.reject(new DOMException("full", "QuotaExceededError"));
        return write.call(this, data);
      };
    }`);
    await page.goto(link);
    await title(page, "5 files");
    if (await page.textContent("#download") !== "Continue") throw new Error("it does not offer to go on");
    await page.click("#download");
    await title(page, "Downloading");
    await reach(page, 0.01);
    const at = await progress(page);
    await title(page, "Done", 90000);
    if (at < PART / (HUGE + 4e6)) throw new Error(`started over at ${at}`);
    if (!(await page.evaluate(() => window.full))) throw new Error("the parts were never put together");
    same(await saved(page), { ...small, "huge.bin": huge, "changing too.bin": sha("") });
    return `continued at ${Math.floor(at * 100)}%`;
  },
  async "a large file as a download, after a reload"() {
    const link = await linkOf(share("huge.bin")), page = await open(link, files);
    await title(page, "1 file");
    await page.click("#download");
    await reach(page, 0.6);
    page.on("dialog", (dialog) => dialog.accept());
    await page.reload();
    await title(page, "1 file");
    if (await page.textContent("#download") !== "Continue") throw new Error("it does not offer to go on");
    const waiting = page.waitForEvent("download", { timeout: 90000 });
    await page.click("#download");
    await reach(page, 0.01);
    const at = await progress(page);
    await (await waiting).saveAs(path.join(work, "huge out.bin"));
    if (sha(fs.readFileSync(path.join(work, "huge out.bin"))) !== huge) throw new Error("wrong content");
    if (at < PART / HUGE) throw new Error(`started over at ${at}`);
    await title(page, "Done");
    return `continued at ${Math.floor(at * 100)}%`;
  },
  async "page to page, with files added meanwhile"() {
    const sender = await open(`${origin}/beam/`, "");
    await sender.setInputFiles("#files", path.join(work, "big.bin"));
    await sender.waitForFunction(() => document.querySelector("#share-state").textContent.startsWith("Waiting"), null, { timeout: 20000 });
    const page = await open(await sender.inputValue("#link"), folders + "delete window.showSaveFilePicker; window.showSaveFilePicker = async () => (await (await navigator.storage.getDirectory()).getDirectoryHandle('picked', { create: true })).getFileHandle('one.bin', { create: true });");
    await title(page, "1 file");
    await page.click("#download");
    await reach(page, 0.2);
    await sender.setInputFiles("#files", path.join(work, "tree/a.txt"));
    await title(page, "Done");
    same(await saved(page), { "one.bin": big });
  },
  async "the app's link, after beam was killed and started again"() { return restarted("app", "", 200e6); },
  async "a download that is too large says so first"() {
    const page = await open(await linkOf(share("big.bin", "tree")), files + "navigator.storage.estimate = async () => ({ quota: 3e7, usage: 1e7 });");
    await title(page, "4 files");
    await page.waitForFunction(() => document.querySelector("#receive-hint").textContent.includes("one by one") && document.querySelector("#receive-hint").textContent.includes("room for 20.0 MB only"), null, { timeout: 5000 });
  },
  async "two people at once, then the link ends"() {
    const shared = share("tree/a.txt", "tree/sub/b\u00e5.bin"), link = await linkOf(shared);
    const pages = await Promise.all([open(link, files), open(link, files)]);
    await Promise.all(pages.map(async (page) => {
      await title(page, "2 files");
      await page.click("#download");
      await title(page, "Done");
    }));
    const late = await open(link, files);
    await title(late, "2 files");
    shared.child.kill();
    // Killed, it cannot say goodbye: the page notices by itself.
    await title(late, "The sender is not there", 60000);
  },
  async "no direct connection"() {
    // A server without a relay does not speak of one.
    const shared = share("tree/a.txt"), page = await open(await linkOf(shared), files + blocked + `{ const parse = JSON.parse; JSON.parse = (text) => { const value = parse(text); if (value.host) delete value.relay; return value; }; }`);
    await title(page, "Could not connect directly", 60000);
    await shared.until("could not connect directly");
    await page.click("#receive-details summary");
    await page.waitForFunction(() => /server .* answers.*This browser can be reached on: nothing.*The sender can be reached on: .*its own network/s.test(document.querySelector("#receive-details ul").textContent), null, { timeout: 5000 });
    await page.evaluate(() => { window.block = false; });
    await page.click("#retry");
    await title(page, "1 file");
  },
  async "--json"() {
    const shared = start(["--json"], ["big.bin", "tree"]);
    await shared.until('{"event":"ready"}');
    const events = () => shared.log.split("\n").filter(Boolean).map((line) => JSON.parse(line));
    const [first, second] = events();
    if (first.event !== "link" || second.event !== "ready") throw new Error(shared.log);
    const link = first.url.replace("https://throwtop.dev", origin), page = await open(link, folders);
    await title(page, "4 files");
    const visitor = await open(link, folders);
    await title(visitor, "4 files");
    await visitor.close();
    await page.click("#download");
    await title(page, "Done", 120000);
    await shared.until('"state":"done"');
    await shared.until('"number":2,"state":"left"', 60);
    const mine = events().filter((event) => event.number === 1), total = 150e6 + 3e6 + 117;
    const states = mine.map((event) => event.state).filter((state, i, all) => state !== all[i - 1]).join();
    if (states !== "connecting,looking,receiving,done") throw new Error(states);
    const moving = mine.filter((event) => event.state === "receiving"), last = mine.at(-1);
    if (!moving.some((event) => event.done > 0 && event.done < total && event.total === total && event.speed > 0)) throw new Error(JSON.stringify(moving));
    if (last.done !== total || last.total !== total) throw new Error(JSON.stringify(last));
    return `${moving.length} progress lines`;
  },
  async "a file that changed is reported"() {
    make("changing.bin", 1000);
    const page = await open(await linkOf(share("changing.bin", "tree/a.txt")), files);
    await title(page, "2 files");
    make("changing.bin", 2000);
    await page.click("#download");
    await title(page, "Done, but not everything");
  },
};
// Changes the page's traffic with the server. `change` gets each relayed message, and a function that passes one on.
const between = (direction, change) => `{
  const change = ${change}, Socket = WebSocket;
  window.count = 0;
  window.sockets = [];
  window.WebSocket = class extends Socket {
    constructor(...args) { super(...args); sockets.push(this); }
    set onmessage(f) { super.onmessage = (event) => ${direction === "in"} && event.data instanceof ArrayBuffer ? change(event.data, (data) => f({ data })) : f(event); }
    send(data) { ${direction === "out"} && typeof data !== "string" ? change(data, (data) => super.send(data)) : super.send(data); }
  };
}`;
if (site && !process.env.OLD) Object.assign(tests, {
  async "relay: a folder without a direct way"() {
    const shared = share("tree", "some.bin"), page = await open(await linkOf(shared), folders + blocked), begin = Date.now();
    await title(page, "4 files", 60000);
    const waited = Date.now() - begin;
    if (!(await page.textContent("#receive-detail")).includes("goes through a relay, encrypted")) throw new Error(await page.textContent("#receive"));
    await shared.until("looking at the files, through the relay");
    const clicked = Date.now();
    await page.click("#download");
    await title(page, "Done", 60000);
    same(await saved(page), { ...tree, "some.bin": some });
    await shared.until("has everything");
    return `after ${(waited / 1000).toFixed(0)} s, ${(43 / ((Date.now() - clicked) / 1000)).toFixed(0)} MB/s`;
  },
  async "relay: 3,000 small files"() {
    for (let i = 0; i < 3000; i++) make(`small/${i}.txt`, 500);
    const page = await open(await linkOf(share("small")), folders + blocked);
    await title(page, "3000 files", 60000);
    await page.click("#download");
    await title(page, "Done", 60000);
  },
  async "relay: too large"() {
    const page = await open(await linkOf(share("big.bin")), files + blocked);
    await title(page, "1 file", 60000);
    const text = await page.textContent("#receive-detail");
    if (!text.includes("no direct way") || !text.includes("only takes up to 90.0 MB") || await page.isVisible("#download")) throw new Error(text);
    await page.evaluate(() => { window.block = false; });
    await page.click("#retry");
    await page.waitForFunction(() => document.querySelector("#receive-detail").textContent.includes("straight from the sender"), null, { timeout: 20000 });
  },
  async "relay: a large download loses its direct way"() {
    const page = await open(await linkOf(share("big.bin")), folders + "window.showSaveFilePicker = async () => (await (await navigator.storage.getDirectory()).getDirectoryHandle('picked', { create: true })).getFileHandle('one.bin', { create: true });");
    await title(page, "1 file");
    await page.click("#download");
    await reach(page, 0.1);
    await page.evaluate(() => { window.block = true; pcs.at(-1).close(); });
    await page.waitForFunction(() => document.querySelector("#receive-detail").textContent.includes("only takes up to 90"), null, { timeout: 60000 });
    await page.evaluate(() => { window.block = false; });
    await title(page, "Done", 60000); // It keeps trying.
    same(await saved(page), { "one.bin": big });
  },
  async "relay: nothing left today"() {
    const shared = start([], ["tree/a.txt"], "8292"), page = await open((await linkOf(shared)).replace("5291", "5292"), files + blocked);
    await title(page, "Could not connect directly", 60000);
    const text = await page.textContent("#receive-detail");
    if (!text.includes("has passed on all it may today")) throw new Error(text);
    await page.evaluate(() => { window.block = false; });
    await page.click("#retry");
    await title(page, "1 file"); // The server still introduces both sides.
  },
  async "relay: page to page"() {
    const sender = await open(`${origin}/beam/`, "");
    await sender.setInputFiles("#files", [path.join(work, "some.bin"), path.join(work, "tree/a.txt")]);
    await sender.waitForFunction(() => document.querySelector("#share-state").textContent.startsWith("Waiting"), null, { timeout: 20000 });
    const page = await open(await sender.inputValue("#link"), folders + blocked);
    await title(page, "2 files", 60000);
    await page.click("#download");
    await title(page, "Done", 60000);
    same(await saved(page), { "some.bin": some, "a.txt": tree["tree/a.txt"] });
    await sender.waitForFunction(() => document.querySelector("#guests").textContent.includes("Has everything"), null, { timeout: 5000 });
  },
  async "relay: two phones, and the sender's page sleeps in between"() {
    // A phone stops a page that is not on screen. Its connections end without a word, and it only notices when it is back.
    const sleepy = `{ const Socket = WebSocket; window.shared = []; window.locks = 0;
      navigator.share = async (what) => { shared.push(what.url); };
      Object.defineProperty(navigator, "wakeLock", { value: { request: async () => { locks++; return { release() {}, released: false }; } } });
      window.WebSocket = class extends Socket {
        set onmessage(f) { super.onmessage = (event) => { if (!this.dead && !(this.dead = window.asleep)) f(event); }; }
        set onclose(f) { super.onclose = (event) => { if (!this.dead) f(event); }; }
        send(data) { if (!this.dead && !(this.dead = window.asleep)) super.send(data); }
      }; }`;
    const sender = await open(`${origin}/beam/`, blocked + sleepy, phone);
    await sender.setInputFiles("#files", [path.join(work, "some.bin"), path.join(work, "tree/a.txt")]);
    await sender.waitForFunction(() => document.querySelector("#share-state").textContent.startsWith("Waiting"), null, { timeout: 20000 });
    await sender.tap("#send-link");
    const [link] = await sender.evaluate(() => shared);
    if (!(await sender.evaluate(() => locks))) throw new Error("the screen can lock while it waits");
    const sleep = () => sender.evaluate(() => { window.asleep = true; });
    const wake = () => sender.evaluate(() => { window.asleep = false; document.dispatchEvent(new Event("visibilitychange")); });
    await sleep(); // The link is pasted into another app.
    const page = await open(link, folders + blocked, phone);
    await title(page, "The sender is not there", 40000);
    await wake();
    const woken = Date.now();
    await title(page, "2 files", 40000);
    const waited = (Date.now() - woken) / 1000;
    await page.tap("#download");
    await reach(page, 0.3);
    await sleep();
    await title(page, "Connection lost", 150000).catch(() => {}); // It notices by itself, or when the sender is back.
    const at = await progress(page), again = Date.now();
    await wake();
    await title(page, "Done", 40000);
    same(await saved(page), { "some.bin": some, "a.txt": tree["tree/a.txt"] });
    return `ready ${waited.toFixed(0)} s after the sender was back, went on from ${Math.floor(at * 100)}% and was done ${((Date.now() - again) / 1000).toFixed(0)} s after the second time,`;
  },
  async "relay: browsers without WebRTC"() {
    const without = "delete window.RTCPeerConnection;";
    const times = await Promise.all([[without, ""], ["", without], [without, without]].map(async ([mine, theirs]) => {
      const sender = await open(`${origin}/beam/`, mine);
      await sender.setInputFiles("#files", path.join(work, "tree/a.txt"));
      await sender.waitForFunction(() => document.querySelector("#share-state").textContent.startsWith("Waiting"), null, { timeout: 20000 });
      const page = await open(await sender.inputValue("#link"), folders + "delete window.showSaveFilePicker; window.showSaveFilePicker = async () => (await (await navigator.storage.getDirectory()).getDirectoryHandle('picked', { create: true })).getFileHandle('one.bin', { create: true });" + theirs), begin = Date.now();
      await title(page, "1 file", 20000);
      const took = (Date.now() - begin) / 1000;
      await page.click("#download");
      await title(page, "Done");
      same(await saved(page), { "one.bin": tree["tree/a.txt"] });
      return took.toFixed(1);
    }));
    return `connected after ${times.join(", ")} s,`;
  },
  async "relay: changed, repeated, missing and swapped messages"() {
    const at = "if (++count !== 60) return pass(data);";
    const ways = {
      changed: ["in", `(data, pass) => { ${at} new Uint8Array(data)[50] ^= 1; pass(data); }`],
      repeated: ["in", `(data, pass) => { pass(data); ${at.replace("return pass(data)", "return")} pass(data); }`],
      missing: ["in", `(data, pass) => { ${at} }`],
      swapped: ["in", `(data, pass) => { if (++count === 60) { window.held = data; return; } pass(data); if (count === 61) pass(held); }`],
      "changed answer": ["out", `(data, pass) => { ${at.replace("60", "10")} data[10] ^= 1; pass(data); }`],
      "changed count": ["out", `(data, pass) => { ${at.replace("60", "10")} data[0] ^= 1; pass(data); }`],
      "line cut": ["in", `(data, pass) => { ${at} sockets.at(-1).close(); }`],
    };
    await Promise.all(Object.entries(ways).map(async ([name, [direction, change]]) => {
      const page = await open(await linkOf(share("some.bin", "tree/a.txt")), folders + blocked + between(direction, change));
      let refused = "";
      page.on("console", (message) => { if (message.text().includes("the relay ended")) refused += message.text(); });
      await title(page, "2 files", 60000);
      await page.click("#download");
      await title(page, "Connection lost", 30000).catch((error) => { throw new Error(`${name}: ${error.message}`); });
      const kept = await progress(page);
      await title(page, "Done", 60000).catch((error) => { throw new Error(`${name}: ${error.message}`); });
      same(await saved(page), { "some.bin": some, "a.txt": tree["tree/a.txt"] });
      if (kept < 0.05) throw new Error(`${name}: started over`);
      if (direction === "in" && name !== "line cut" && !refused) throw new Error(`${name}: not noticed by the page`);
    }));
  },
  async "relay: beam killed and started again"() { return restarted("relayed", blocked, 60e6); },
  async "relay: somebody with the link who breaks the rules"() {
    const shared = share("some.bin"), link = await linkOf(shared);
    const text = new TextEncoder(), code = Buffer.from(link.split("#")[1], "base64url");
    const secret = await crypto.subtle.importKey("raw", code, "HKDF", false, ["deriveBits", "deriveKey"]);
    const derive = (info, salt = new Uint8Array()) => ({ name: "HKDF", hash: "SHA-256", salt, info: text.encode(info) });
    const aes = (info, salt) => crypto.subtle.deriveKey(derive(info, salt), secret, { name: "AES-GCM", length: 256 }, false, ["encrypt", "decrypt"]);
    const room = Buffer.from(await crypto.subtle.deriveBits(derive("beam room"), secret, 128)).toString("base64url"), sealing = await aes("beam signal");
    // Opens a relay, sends these records, and says whether beam ended it.
    const attack = async (...records) => {
      const socket = new WebSocket(`ws://localhost:8291/beam/signal/${room}`);
      socket.binaryType = "arraybuffer";
      const data = [], waiting = [];
      let got = 0;
      socket.onmessage = (event) => typeof event.data !== "string" ? void (got += event.data.byteLength) : (data.push(JSON.parse(event.data)), waiting.shift()?.());
      const next = async () => {
        while (!data.length) await new Promise((resolve, reject) => { waiting.push(resolve); setTimeout(reject, 8000, new Error("beam did not end it")); });
        const message = data.shift();
        if (!message.data) return message;
        const bytes = Buffer.from(message.data, "base64url");
        return JSON.parse(Buffer.from(await crypto.subtle.decrypt({ name: "AES-GCM", iv: bytes.subarray(0, 12), additionalData: text.encode("host") }, sealing, bytes.subarray(12))));
      };
      const say = async (value) => {
        const iv = crypto.getRandomValues(new Uint8Array(12));
        const sealed = await crypto.subtle.encrypt({ name: "AES-GCM", iv, additionalData: text.encode("guest") }, sealing, text.encode(JSON.stringify(value)));
        socket.send(JSON.stringify({ data: Buffer.concat([iv, Buffer.from(sealed)]).toString("base64url") }));
      };
      await next();
      socket.send(JSON.stringify({ relay: "open" }));
      await next();
      await say({ relay: "short" }); // Ignored
      const mine = crypto.getRandomValues(new Uint8Array(32));
      await say({ relay: Buffer.from(mine).toString("base64url") });
      const key = await aes("beam relay guest", Buffer.concat([Buffer.from((await next()).relay, "base64url"), mine]));
      let number = 0;
      for (const record of [[], ...records]) {
        const iv = Buffer.alloc(12), clear = Buffer.alloc(4);
        iv.writeUInt32BE(record.number ?? number++, 8);
        clear.writeUInt32LE(got);
        socket.send(Buffer.concat([clear, Buffer.from(await crypto.subtle.encrypt({ name: "AES-GCM", iv, additionalData: clear }, key, Buffer.from(record)))]));
        for (const end = Date.now() + 5000; !got && Date.now() < end;) await new Promise((resolve) => setTimeout(resolve, 10));
      }
      const answer = await next();
      socket.close();
      if (answer.relay !== false) throw new Error(`beam answered ${JSON.stringify(answer)}`);
    };
    const say = (value) => { const bytes = text.encode(typeof value === "string" ? value : JSON.stringify(value)), head = Buffer.alloc(5); head.writeUInt32LE(bytes.length, 1); return [...head, ...bytes]; };
    const attacks = {
      "binary from a receiver": [[1, 1, 0, 0, 0, 7]],
      "an unknown kind": [[9, 0, 0, 0, 0]],
      "longer than the message": [[0, 255, 255, 255, 255, 1]],
      "cut in the head": [[0, 1]],
      "files that are not there": [say({ from: 0, to: 5, offset: 0 })],
      "backwards": [say({ from: 1, to: 1, offset: 0 })],
      "past the end": [say({ from: 0, to: 1, offset: 1e15 })],
      "a bad index": [say({ get: [-1] })],
      "a number used twice": [Object.assign([...say("no json"), ...say([1]), ...say({ ack: "x" }), ...say({ ack: 1e300 }), ...say({ done: 1 })], {}), Object.assign([], { number: 1 })],
      "two in one, the first ends it": [[...say({ from: 9, to: 10 }), ...say({ from: 0, to: 1, offset: 0 })]],
    };
    for (const [name, records] of Object.entries(attacks)) await attack(...records).catch((error) => { throw new Error(`${name}: ${error.message}`); });
    if (shared.child.exitCode !== null) throw new Error("beam ended");
    const page = await open(link, files);
    await title(page, "1 file");
    return `${Object.keys(attacks).length} ways`;
  },
});
if (origin !== "https://throwtop.dev" || process.env.MANY) tests["5,000 files"] = async () => {
  for (let i = 0; i < 5000; i++) make(`many/a rather long folder name for a test/file number ${i}.txt`, 10);
  const page = await open(await linkOf(share("many")), folders);
  await title(page, "5000 files");
  await page.click("#download");
  await title(page, "Done", 120000);
};

if (process.env.FULL) {
  for (const name of Object.keys(tests)) delete tests[name];
  tests["relay: nearly 1 GB"] = async () => {
    const all = { "full/a.bin": make("full/a.bin", 950e6), "full/b.bin": make("full/b.bin", 40e6) };
    const page = await open(await linkOf(share("full")), folders + blocked);
    await title(page, "2 files", 60000);
    const begin = Date.now();
    await page.click("#download");
    await title(page, "Done", 200000);
    const seconds = (Date.now() - begin) / 1000;
    same(await saved(page), all);
    return `${(990 / seconds).toFixed(0)} MB/s`;
  };
}

let failed = 0;
const chosen = Object.entries(tests).filter(([name]) => (process.env.ONLY ?? "").split("|").some((start) => name.startsWith(start)));
if (chosen.some(([name]) => name.startsWith("a large file"))) huge = make("huge.bin", HUGE), make("changing too.bin", 0);
await Promise.all(chosen.map(async ([name, test]) => {
  const begin = Date.now();
  try { console.log(`PASSED ${name} (${await test() ?? ""} ${((Date.now() - begin) / 1000).toFixed(0)} s)`); }
  catch (error) { failed++; console.log(`FAILED ${name}: ${error.message}`); }
}));
// wrangler has a process of its own, which outlives it.
for (const child of shares) if (child.spawnfile === process.execPath) spawnSync("taskkill", ["/T", "/F", "/PID", String(child.pid)]); else child.kill();
await browser.close();
process.exit(failed ? 1 : 0);
