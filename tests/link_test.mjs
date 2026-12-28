// `beam link` against the real page in headless Chromium: contents, folders, resuming, two people at
// once, and a network that allows no direct connection.
//
//   node tests/link_test.mjs <beam.exe> <empty work folder> [page origin]
//
// Needs playwright-core (npm install playwright-core) next to the work folder or in NODE_PATH, and
// its Chromium (npx playwright-core install chromium-headless-shell),
// or BROWSER=<path of a Chromium>. ONLY=<start of a name>|<another> runs some of the tests.
// OLD=1: beam.exe is 0.1.4 or older. MANY=1 adds a folder of 5,000 files. For example, in build/link-test:
//   npm install playwright-core && mkdir work && node ../../tests/link_test.mjs ../release/beam.exe work
import { spawn } from "node:child_process";
import { createHash, randomBytes } from "node:crypto";
import fs from "node:fs";
import { createRequire } from "node:module";
import path from "node:path";

const beam = path.resolve(process.argv[2]), work = path.resolve(process.argv[3]), origin = process.argv[4] ?? "https://throwtop.dev";
const { chromium } = createRequire(path.join(work, "x.js"))("playwright-core");
const sha = (bytes) => createHash("sha256").update(bytes).digest("hex");
const make = (name, size) => {
  const file = path.join(work, name), bytes = randomBytes(size);
  fs.mkdirSync(path.dirname(file), { recursive: true });
  fs.writeFileSync(file, bytes);
  return sha(bytes);
};
const big = make("big.bin", 150e6);
const tree = { "tree/a.txt": make("tree/a.txt", 100), "tree/sub/b\u00e5.bin": make("tree/sub/b\u00e5.bin", 3e6 + 17), "tree/empty": make("tree/empty", 0) };

const browser = await chromium.launch({ executablePath: process.env.BROWSER, args: ["--disable-features=WebRtcHideLocalIpsWithMdns"] });
const peers = `(() => { const R = RTCPeerConnection; window.pcs = []; window.RTCPeerConnection = class extends R { constructor(c) { super(window.block ? { iceTransportPolicy: "relay" } : c); pcs.push(this); } }; })();`;
const files = `delete window.showDirectoryPicker; delete window.showSaveFilePicker;`;
const folders = `window.showDirectoryPicker = async () => (await navigator.storage.getDirectory()).getDirectoryHandle("picked", { create: true });`;
const shares = [];

function share(...names) { return start([], names); }
function start(options, names) {
  const child = spawn(beam, ["link", ...options, ...names.map((name) => path.join(work, name))]);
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
async function open(link, script) {
  const page = await (await browser.newContext({ acceptDownloads: true })).newPage();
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
  async "the app's link, after beam was killed and started again"() {
    const home = path.join(work, "app home"), begin = (...more) => {
      const child = spawn(beam, ["--home", home, ...more]);
      shares.push(child);
      child.stdout.on("data", (data) => (log += data));
      return child;
    };
    let log = "";
    const small = make("app/a.txt", 10);
    make("app/kept.bin", 200e6);
    const kept = sha(fs.readFileSync(path.join(work, "app/kept.bin")));
    let app = begin("--background");
    await new Promise((resolve) => setTimeout(resolve, 1500));
    begin("--link", path.join(work, "app"));
    for (const end = Date.now() + 15000; !log.includes("https:"); await new Promise((resolve) => setTimeout(resolve, 100))) if (Date.now() > end) throw new Error(`no link: ${log}`);
    const page = await open(log.match(/https:\S+/)[0].replace("https://throwtop.dev", origin), folders);
    await title(page, "2 files");
    await page.click("#download");
    await reach(page, 0.3);
    app.kill();
    await new Promise((resolve) => app.once("exit", resolve));
    make("app/added later.txt", 10);
    const at = await progress(page);
    app = begin("--background");
    await title(page, "Done", 90000);
    same(await saved(page), { "app/a.txt": small, "app/kept.bin": kept }); // Not the file that was added
    return `went on from ${Math.floor(at * 100)}%`;
  },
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
    const shared = share("tree/a.txt"), page = await open(await linkOf(shared), files + "window.block = true;");
    await title(page, "Could not connect directly", 45000);
    await shared.until("could not connect directly");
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
if (origin !== "https://throwtop.dev" || process.env.MANY) tests["5,000 files"] = async () => {
  for (let i = 0; i < 5000; i++) make(`many/a rather long folder name for a test/file number ${i}.txt`, 10);
  const page = await open(await linkOf(share("many")), folders);
  await title(page, "5000 files");
  await page.click("#download");
  await title(page, "Done", 120000);
};

let failed = 0;
const chosen = Object.entries(tests).filter(([name]) => (process.env.ONLY ?? "").split("|").some((start) => name.startsWith(start)));
if (chosen.some(([name]) => name.startsWith("a large file"))) huge = make("huge.bin", HUGE), make("changing too.bin", 0);
await Promise.all(chosen.map(async ([name, test]) => {
  const begin = Date.now();
  try { console.log(`PASSED ${name} (${await test() ?? ""} ${((Date.now() - begin) / 1000).toFixed(0)} s)`); }
  catch (error) { failed++; console.log(`FAILED ${name}: ${error.message}`); }
}));
for (const child of shares) child.kill();
await browser.close();
process.exit(failed ? 1 : 0);
