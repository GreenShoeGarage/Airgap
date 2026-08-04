// AIRGAP browser core test harness.
// AIRGAP :: jstest.js :: v1.4.1
//
// Pulls the protocol core, the self test and the embedded vectors straight
// out of airgap.html and runs them under node. The page has no build step, so
// the only way to know the JavaScript agrees with the Python and the C++ is
// to run the same assertions against the same vectors without a browser in
// the way.
//
// usage: node tools/jstest.js
//
// Copyright (C) 2026 M. B. Parks. Licensed GPL-3.0. See README.md.
"use strict";
const fs = require("fs");
const path = require("path");
const vm = require("vm");

const here = path.dirname(__dirname);
const page = fs.readFileSync(path.join(here, "airgap.html"), "utf8");

function block(id) {
  const re = new RegExp('<script id="' + id + '"[^>]*>\\n([\\s\\S]*?)\\n</script>');
  const m = page.match(re);
  if (!m) throw new Error("no script block called " + id);
  return m[1];
}

const sandbox = { crypto: require("crypto").webcrypto, console: console, Buffer: Buffer };
sandbox.globalThis = sandbox;
vm.createContext(sandbox);
vm.runInContext(block("core"), sandbox, { filename: "airgap.html#core" });
vm.runInContext(block("selftest"), sandbox, { filename: "airgap.html#selftest" });

const vectors = JSON.parse(block("vectors"));
const onDisk = JSON.parse(fs.readFileSync(path.join(here, "tests", "vectors.json"), "utf8"));
if (JSON.stringify(vectors) !== JSON.stringify(onDisk)) {
  console.log("FAIL: the vectors embedded in airgap.html have drifted from");
  console.log("tests/vectors.json. Run tools/embed_vectors.py to put them back.");
  process.exit(1);
}

let firmware = null;
try { firmware = JSON.parse(block("firmware")); } catch (e) { firmware = null; }
if (!firmware || !firmware.base64) {
  console.log("FAIL: airgap.html has no embedded firmware. Run tools/embed_firmware.py.");
  process.exit(1);
}

const r = sandbox.AIRGAP_SELFTEST(vectors, firmware);

// ---------------------------------------------------------------------------
// Boot the interface script against a stub DOM.
//
// This exists because of a bug that shipped: the interface script read its own
// embedded data at startup, and the data blocks sat BELOW it in the file, so
// getElementById returned null and the page died before it drew anything. A
// syntax check cannot catch that. Running the boot path can.
//
// The stub is deliberately strict about two things, because they are the two
// that bit. It only knows the ids that actually appear in the markup, and it
// only knows the ones the parser would have reached by the time the interface
// script runs. Everything else comes back null, exactly as a browser would
// hand it back.
// ---------------------------------------------------------------------------
function bootUi() {
  const uiAt = page.indexOf('<script id="ui">');
  const beforeUi = page.slice(0, uiAt);

  const ids = new Set();
  for (const m of beforeUi.matchAll(/\bid="([A-Za-z0-9_-]+)"/g)) ids.add(m[1]);

  // A real select reports its first option's value, and a real input reports
  // its value attribute. The stub has to do the same or the boot path reads
  // empty strings the browser would never hand it.
  const defaults = new Map();
  for (const m of beforeUi.matchAll(
      /<select[^>]*\bid="([A-Za-z0-9_-]+)"[^>]*>([\s\S]*?)<\/select>/g)) {
    const first = m[2].match(/<option[^>]*value="([^"]*)"/);
    if (first) defaults.set(m[1], first[1]);
  }
  for (const m of beforeUi.matchAll(/<input[^>]*>/g)) {
    const id = m[0].match(/\bid="([A-Za-z0-9_-]+)"/);
    const val = m[0].match(/\bvalue="([^"]*)"/);
    if (id && val) defaults.set(id[1], val[1]);
  }

  const made = new Map();
  function element(id) {
    const el = {
      id: id || "",
      textContent: "",
      innerHTML: "",
      value: "",
      className: "",
      checked: false,
      disabled: false,
      files: [],
      width: 720,
      height: 380,
      style: {},
      dataset: {},
      children: [],
      classList: { add() {}, remove() {}, toggle() {}, contains() { return false; } },
      appendChild(c) { this.children.push(c); return c; },
      removeChild() {},
      setAttribute() {},
      getAttribute() { return null; },
      addEventListener() {},
      removeEventListener() {},
      querySelector() { return element(""); },
      querySelectorAll() { return []; },
      click() {},
      focus() {},
      getContext() {
        return {
          fillRect() {}, strokeRect() {}, beginPath() {}, moveTo() {},
          lineTo() {}, stroke() {}, fill() {}, fillText() {}, clearRect() {},
          set fillStyle(v) {}, set strokeStyle(v) {}, set lineWidth(v) {},
          set font(v) {}
        };
      }
    };
    return el;
  }

  const document = {
    getElementById(id) {
      if (!ids.has(id)) return null;          // the whole point of the stub
      if (!made.has(id)) {
        const el = element(id);
        if (defaults.has(id)) el.value = defaults.get(id);
        if (id === "firmware") el.textContent = block("firmware");
        if (id === "vectors") el.textContent = block("vectors");
        made.set(id, el);
      }
      return made.get(id);
    },
    createElement(tag) { return element(""); },
    addEventListener() {},
    body: element("body")
  };

  let rafCalls = 0;
  const win = {
    AIRGAP: sandbox.AIRGAP,
    AIRGAP_SELFTEST: sandbox.AIRGAP_SELFTEST,
    document: document,
    navigator: {},                            // no Web Serial, as on Firefox
    crypto: require("crypto").webcrypto,
    console: console,
    performance: { now: () => Date.now() },
    atob: (s) => Buffer.from(s, "base64").toString("binary"),
    btoa: (s) => Buffer.from(s, "binary").toString("base64"),
    // Hand back a couple of frames then stop, so the cadence measurement at
    // startup completes instead of spinning.
    requestAnimationFrame(fn) {
      if (++rafCalls > 200) return 0;
      setImmediate(() => fn(rafCalls * 16.667));
      return rafCalls;
    },
    setTimeout: setTimeout,
    setInterval: () => 0,
    clearInterval: () => {},
    getComputedStyle: () => ({ fontFamily: "monospace" }),
    URL: { createObjectURL: () => "blob:stub", revokeObjectURL() {} },
    Blob: function () {},
    FileReader: function () { this.readAsText = function () {}; this.readAsArrayBuffer = function () {}; }
  };
  win.window = win;
  win.globalThis = win;
  win.self = win;

  const ctx = vm.createContext(win);
  vm.runInContext("var window = this; var document = this.document;",
                  ctx, { filename: "airgap.html#stub" });
  vm.runInContext(block("ui"), ctx, { filename: "airgap.html#ui" });
  return new Promise((resolve) => setImmediate(() => setImmediate(resolve)));
}

let uiOk = true;
try {
  bootUi();
} catch (e) {
  uiOk = false;
  console.log("  FAIL ui boot: " + e.message);
}
console.log("airgap.html ui boot: " + (uiOk ? "PASS" : "FAIL"));
for (const f of r.failures) console.log("  " + f);
console.log("airgap.html: " + (r.failures.length ? "FAIL " : "PASS ") +
            r.pass + "/" + r.total);
process.exit((r.failures.length || !uiOk) ? 1 : 0);
