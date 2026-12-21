// nebula's case plugin for opencode 2 (a V2 server plugin: `export default { id, setup }`).
//
// nebula writes this file into <case>/.opencode/plugins/nebula.js when it installs the case kit, with the command of
// the nebula-fx it was installed by baked into BAKED_FX below (the program, and "fx" when it is nebula itself; the
// environment variable NEBULA_FX, a program path, overrides it). For every session opened in the case folder it:
//
// - registers one native tool per nebula-fx method (namespace "nebula": nebula_task_list, nebula_web_acquire, ...).
//   A call runs `nebula-fx call <method>` with the caller's identity taken from what opencode says about the call
//   (session, agent, message, tool call), never from the environment of a server that may serve other panes;
// - asks the examiner before every live step (permission action nebula_active) and before a change that widens the
//   scope or touches the authorization (nebula_authority), a rule that allows found credentials or leads included;
// - names the opencode process every call comes from (NEBULA_HARNESS_PROCESS: pid and start time), and records a
//   session another opencode process worked on when it goes on in this one (kind session, details.resumed): opencode's
//   shared service resumes a case's interrupted sessions by itself after a crash or a restart;
// - records the agent's own shell commands, fetches, searches, edits and subagents, and the examiner's answers to
//   approvals, in the custody log (activity.record), and blocks direct nebula-fx calls and network or device tools
//   aimed at the target from the shell, and fetches of in-scope hosts (those go through nebula_web_acquire);
// - puts the live case context (team.context) into each session's system prompt, refreshed when the scope or the
//   authorization changes;
// - drops instruction files found above the case folder (an AGENTS.md or CLAUDE.md in a parent folder) from the
//   system prompt: they are not the case's and may hold private context;
// - keeps the case to nebula's tools and opencode's own. The case's opencode.jsonc already denies every MCP server and
//   every other plugin by policy (mcp.use, plugin.use); behind that, this plugin removes any MCP server still configured
//   here, `execute` (Code Mode, which reaches every tool registered for it) and tools in other namespaces (Code Mode's
//   own, MCP servers', other plugins'); refuses and records a call to `execute` or through it by a forensic agent; and
//   takes the Code Mode catalog, MCP servers' instructions and other plugins' context out of forensic agents' system
//   prompts. What still got in (a plugin a broader policy allows) is recorded (kind isolation) and team.status says so;
// - blocks shell commands that read or list paths outside the case under the home folder, or sweep the file system
//   (find /, ls /opt), and records them; the programs the toolkit knows (toolkit.doctor) run by their own path. The
//   command is parsed as the shell reads it (quotes, here-documents, $(...)): patterns, filters and interpreter
//   programs are not paths. A guard against mistakes, not a boundary: a program can still open any file;
// - lets an agent write (edit, write) into an open derived artifact's folder that its own role began, and nowhere else
//   in derived/ (the case's opencode.jsonc asks for derived/*; this answers);
// - keeps a large tool result in the case (.nebula/results/) instead of opencode's data folder, gives the agent its
//   head and where the rest is, and records it (kind result); a shell output opencode cut is copied there too;
// - writes paths in what it records relative to the case (the case folder) or as ~ (the home folder).
//
// It never blocks the server's event loop (no synchronous calls) and never throws from setup: when nebula-fx cannot
// be reached it registers a single tool, nebula_unavailable, that says why, and logs a WARN.
//
// Plain JavaScript with no imports beyond node:*, so it loads in any opencode 2 without a package install.
import { execFile } from "node:child_process";
import { createHash } from "node:crypto";
import { constants as fsc, createReadStream } from "node:fs";
import { chmod, copyFile, lstat, mkdir, readFile, realpath, stat, writeFile } from "node:fs/promises";
import os from "node:os";
import path from "node:path";

const BAKED_FX = [];

const CALL_TIMEOUT_MS = 30 * 60 * 1000; // a decompile or a long trace is one call
const QUICK_TIMEOUT_MS = 60 * 1000; // methods, team.context, activity.record
const MAX_BUFFER = 64 * 1024 * 1024;
const FORENSIC = "forensic/";

// A tool result larger than this stays in the case (.nebula/results/, 0600) and the agent gets its head and where the
// rest is: opencode 2.5.1 cuts a result at 2000 lines or 50 KiB by default and saves the whole of it in its own data
// folder (tool-output/), outside the case. A shell command's output that opencode's shell cut is copied there too.
const RESULT_MAX_BYTES = 50 * 1024;
const RESULT_MAX_LINES = 2000;
const PREVIEW_BYTES = 16 * 1024;
const PREVIEW_LINES = 400;
const PREVIEW_LINE_CHARS = 2000; // a longer line is cut in the head (the whole of it is in the file)
const KEEP_MAX_BYTES = 256 * 1024 * 1024; // a shell output larger than this is not copied

// Methods the plugin does not offer as tools: activity.record is the harness's own record of what it saw the agent
// do (an agent calling it would write that record itself), and case.create, case.list and case.open act on other
// cases than the one this folder is.
const HIDDEN = new Set(["activity.record", "case.create", "case.list", "case.open"]);

// Identity variables removed from the environment of the agent's own shell commands: a command run there is the
// agent's, and must not pass for a call nebula's harness vouched for.
const SHELL_SCRUB = [
  "NEBULA_ROLE",
  "NEBULA_SESSION",
  "NEBULA_PARENT_SESSION",
  "NEBULA_AGENT",
  "NEBULA_HARNESS",
  "NEBULA_APPROVAL",
  "NEBULA_MESSAGE",
  "NEBULA_TOOL_CALL",
  "NEBULA_HARNESS_PROCESS",
];

// Configuration (not identity) that nebula-fx reads and that survives the NEBULA_* clean-up of its environment.
const KEEP_ENV = new Set(["NEBULA_FX_TOOL_DIRS"]);

// Permission actions whose answers are recorded: the ones the case kit makes "ask".
const RECORDED_ASKS = (action) => action.startsWith("nebula_") || action === "websearch" || action === "external_directory";

// Shell commands the agent may not run itself, and what to use instead.
const DEVICE_TOOLS = [
  [/^adb$/, "the nebula_android_* tools (android_shell, android_pull, android_packages, android_logcat, ...)"],
  [/^fastboot$/, "nothing: flashing or unlocking a device is outside the method; ask the lead"],
  [/^frida(-.*)?$/, "nebula_frida_run or nebula_frida_trace (observation scripts), nebula_frida_ps, nebula_frida_server"],
  [/^objection$/, "nebula_frida_run with an observation script (bypass tools are outside the method)"],
  [/^emulator$/, "nebula_emulator_start / nebula_emulator_stop / nebula_emulator_list"],
  [/^qemu-system-.*$/, "nebula_qemu_start"],
];
const NETWORK_TOOLS = [
  [/^(curl|wget|wget2|http|https|httpie|xh|xhs)$/, "nebula_web_acquire (it keeps the response as evidence)"],
  [/^(nc|ncat|netcat|socat|telnet|nmap)$/, "nothing: raw connections and scanners are outside the method; record traffic with nebula_proxy_start or ask the lead"],
  [/^(mitmdump|mitmproxy|mitmweb)$/, "nebula_proxy_start / nebula_proxy_stop (the proxy that records flows into the case)"],
];

// What a forensic agent's system prompt does without: Code Mode's catalog (core/codemode...), MCP servers' own
// instructions (core/mcp-guidance) and context other plugins or API clients attached (api/...). The case's own
// context (this plugin's entry, api/nebula-case) stays.
const OWN_ENTRY = "api/nebula-case";
const foreignEntry = (key) =>
  typeof key === "string" && (key.startsWith("core/codemode") || key === "core/mcp-guidance" || (key.startsWith("api/") && key !== OWN_ENTRY));
// opencode's note on moving a session into a worktree through Code Mode (a system part of its own)
const codeModeNote = (text) => /tools\.opencode\.|`execute`/.test(text);

const warn = (text) => {
  try {
    console.warn(`[nebula] WARN ${text}`);
  } catch {
    // nothing to tell it to
  }
};

// The nebula-fx command: [program, ...leading args]
// The opencode process this plugin runs in, the same for every case folder it serves: its pid and start time (the id
// every call carries, NEBULA_HARNESS_PROCESS, which custody keeps in via.process) and what kind of opencode it is, from
// its command line: the shared service (`opencode serve --service`, which the TUI starts and every client uses unless
// told otherwise), a standalone one (the private `opencode serve --stdio` that `--standalone`, or `opencode run` with no
// service running, starts for one command), another server (`opencode serve`), or unknown.
function processFacts(version) {
  const key = Symbol.for("nebula.case-plugin.process");
  if (!globalThis[key]) {
    const argv = (process.argv ?? []).map(String);
    const mode = argv.includes("--service")
      ? "service"
      : argv.includes("--stdio") || argv.includes("--standalone")
        ? "standalone"
        : argv.includes("serve")
          ? "server"
          : "unknown";
    const started = new Date(Math.round((Date.now() - process.uptime() * 1000) / 1000) * 1000).toISOString().replace(/\.\d+Z$/, "Z");
    globalThis[key] = { id: `${process.pid}@${started}`, pid: process.pid, started, mode };
  }
  return { ...globalThis[key], opencode: version ?? "" };
}
const processWords = (p) =>
  p.mode === "service" ? "the shared service" : p.mode === "standalone" ? "a standalone opencode" : p.mode === "server" ? "an opencode server" : "an opencode process";

const fxCommand = () => (process.env.NEBULA_FX ? [process.env.NEBULA_FX] : Array.isArray(BAKED_FX) && BAKED_FX.length ? BAKED_FX : ["nebula-fx"]);
const fxProgram = () => fxCommand().join(" ");

// The role an opencode agent id plays in the case: forensic/web -> web; any other agent has none.
function roleOf(agent) {
  const a = String(agent ?? "");
  if (!a.startsWith(FORENSIC)) return "";
  const role = a.slice(FORENSIC.length);
  return /^[a-z][a-z0-9-]{0,40}$/.test(role) ? role : "";
}

async function isFile(p) {
  try {
    return (await stat(p)).isFile();
  } catch {
    return false;
  }
}

async function isDir(p) {
  try {
    return (await stat(p)).isDirectory();
  } catch {
    return false;
  }
}

// The case folder: the nearest folder at or above dir that holds case.json, custody.log and .nebula/.
async function findCaseRoot(dir) {
  let cur = path.resolve(String(dir || "."));
  for (let i = 0; i < 64; i++) {
    if ((await isFile(path.join(cur, "case.json"))) && (await isFile(path.join(cur, "custody.log"))) && (await isDir(path.join(cur, ".nebula"))))
      return cur;
    const up = path.dirname(cur);
    if (up === cur) return "";
    cur = up;
  }
  return "";
}

// Runs nebula-fx without a shell: args as an array, the input on stdin. Resolves (never rejects) with what happened.
function runFx(args, { input = "", env, signal, timeout = QUICK_TIMEOUT_MS, cwd } = {}) {
  return new Promise((resolve) => {
    let child;
    try {
      const [program, ...lead] = fxCommand();
      child = execFile(
        program,
        [...lead, ...args],
        { env, cwd, signal, timeout, maxBuffer: MAX_BUFFER, windowsHide: true, encoding: "utf8" },
        (err, stdout, stderr) => resolve({ err, stdout: String(stdout ?? ""), stderr: String(stderr ?? "") }),
      );
    } catch (err) {
      resolve({ err, stdout: "", stderr: "" });
      return;
    }
    child.stdin?.on("error", () => {}); // a program that exits without reading its input
    child.stdin?.end(input);
  });
}

// nebula-fx prints one JSON document: {"ok":true,"result":...} or {"ok":false,"refused":bool,"error":"..."}, also
// when it exits non-zero (3: refused, 1: error, 2: usage).
function parseCall(r) {
  const text = r.stdout.trim();
  for (const candidate of [text, text.split("\n").filter(Boolean).pop() ?? ""]) {
    if (!candidate) continue;
    try {
      const doc = JSON.parse(candidate);
      if (doc && typeof doc === "object" && "ok" in doc) return doc;
    } catch {
      // not JSON: said below
    }
  }
  let why;
  if (r.err?.code === "ENOENT") why = `${fxProgram()} was not found (reinstall the case kit with this nebula, or set NEBULA_FX)`;
  else if (r.err?.name === "AbortError") why = "the call was cancelled";
  else if (r.err?.killed) why = "it did not finish in time";
  else why = r.stderr.trim().split("\n").slice(-3).join(" ") || r.err?.message || "no output";
  return { ok: false, refused: false, error: `nebula-fx did not answer: ${why}` };
}

const nonEmpty = (v) => (Array.isArray(v) ? v.length > 0 : v !== undefined && v !== null && String(v).trim() !== "");
const truthy = (v) => v === true || v === "true" || v === 1 || v === "1";
const listText = (v) => (Array.isArray(v) ? v.join(",") : typeof v === "object" && v !== null ? JSON.stringify(v) : String(v));

// What a live step is aimed at, as the examiner reads it in the approval prompt.
function activeResource(method, params) {
  const parts = [];
  for (const k of ["url", "host", "hosts", "package", "serial", "device", "path", "command", "script", "evidence", "cert", "browser"])
    if (nonEmpty(params[k])) parts.push(`${k}=${listText(params[k])}`);
  return `${method}:${parts.join(" ").slice(0, 400) || "*"}`;
}

// Rules of engagement that widen what the work may do as much as the authorization's own words (nebula refuses them
// to the lead without the examiner's approval): using credentials found in evidence, requesting leads
const AUTHORITY_RULES = [/^credentials found in evidence may be used(?![a-z0-9])/, /^leads may be requested(?![a-z0-9])/];
const authorityRule = (rule) => AUTHORITY_RULES.some((re) => re.test(String(rule).replace(/\s+/g, " ").trim().toLowerCase()));

// The parts of a case.scope (or case.adopt_state) call that widen what the work may reach or touch the
// authorization: those wait for the examiner (nebula_authority). Narrowing (remove_*, add_rules) does not, except a rule
// that lets the team use found credentials or request leads.
function authorityChange(method, p) {
  const why = [];
  if (method === "case.scope") {
    for (const k of ["add_hosts", "add_packages", "add_devices"]) if (nonEmpty(p[k])) why.push(`${k}=${listText(p[k])}`);
    const added = Array.isArray(p.add_rules) ? p.add_rules : p.add_rules !== undefined && p.add_rules !== null ? [p.add_rules] : [];
    // a string is one rule; lines in it are rules of their own
    for (const r of added) if (String(r).split(/\r?\n/).some(authorityRule)) why.push(`add_rules=${String(r)}`);
    for (const k of ["hosts", "packages", "devices", "rules"]) if (p[k] !== undefined) why.push(`${k}=${listText(p[k])}`);
    if (p.lab_devices !== undefined && truthy(p.lab_devices)) why.push("lab_devices=true");
    if (truthy(p.broad)) why.push("broad=true");
    for (const k of ["authorized_by", "reference", "granted", "expires", "statement"]) if (p[k] !== undefined) why.push(`${k}=${listText(p[k])}`);
  } else if (method === "case.adopt_state" && String(p.file ?? "").trim() === "scope.json") {
    why.push(`file=scope.json reason=${listText(p.reason ?? "")}`);
  }
  return why;
}

// ---- scope matching (the same rules as nebula's Case::hostInScope, for the shell and fetch checks) ----

function ipv4(s) {
  const m = /^(\d{1,3})\.(\d{1,3})\.(\d{1,3})\.(\d{1,3})$/.exec(s);
  if (!m) return null;
  const o = m.slice(1).map(Number);
  if (o.some((x) => x > 255)) return null;
  return ((o[0] << 24) >>> 0) + (o[1] << 16) + (o[2] << 8) + o[3];
}

function hostMatches(host, pattern) {
  const h = String(host || "").toLowerCase().replace(/\.$/, "");
  const p = String(pattern || "").toLowerCase();
  if (!h || !p) return false;
  if (h === p) return true;
  if (p.includes("/")) {
    const [base, bits] = p.split("/");
    const a = ipv4(h);
    const b = ipv4(base);
    const n = Number(bits);
    if (a === null || b === null || !(n >= 0 && n <= 32)) return false;
    const mask = n === 0 ? 0 : (~0 << (32 - n)) >>> 0;
    return ((a & mask) >>> 0) === ((b & mask) >>> 0);
  }
  if (p.startsWith("*.")) return ipv4(h) === null && h.endsWith(p.slice(1)) && h.length > p.length - 1;
  return false;
}

const inScope = (host, patterns) => patterns.some((p) => hostMatches(host, p));

// Host candidates in one shell word: a URL's host, user@host, host:port, host/path.
function hostsInWord(word) {
  const out = [];
  const w = word.replace(/^['"]+|['"]+$/g, "");
  if (!w || w.startsWith("-")) {
    const eq = w.indexOf("=");
    if (eq > 0) out.push(...hostsInWord(w.slice(eq + 1)));
    return out;
  }
  if (w.includes("://")) {
    try {
      out.push(new URL(w).hostname.replace(/^\[|\]$/g, ""));
    } catch {
      // not a URL
    }
  }
  let rest = w.replace(/^[a-z][a-z0-9+.-]*:\/\//i, "");
  rest = rest.replace(/^[^@/]*@/, "");
  const bracket = /^\[([^\]]+)\]/.exec(rest);
  if (bracket) out.push(bracket[1]);
  else out.push(rest.split(/[/:?#]/)[0]);
  return out.filter(Boolean);
}

// Does the text name a host the scope covers? (names in the text, URLs, user@host, host:port)
function mentionsScopeHost(text, patterns) {
  const words = String(text).split(/[\s,;|&()<>`"'=]+/).filter(Boolean);
  for (const w of words) for (const h of hostsInWord(w)) if (inScope(h, patterns)) return true;
  return false;
}

// ---- the shell command line, parsed far enough to screen it ----
//
// POSIX sh with the bash forms agents write: words with single and double quotes, backslashes and $'...'; $(...),
// `...` and <(...) (their commands are commands of the line too); ${...}, $name and $((...)); the separators ; & && ||
// | |& and newlines, ( ) and { }; redirections (2>/dev/null, &>log, >&2); here-documents (<<EOF, <<-EOF, <<'EOF', whose
// body belongs to their command) and here-strings (<<<). Comments are dropped. It never throws: what it cannot follow
// ends the word or the command.
//
// A command is {words, redirs, heredocs: [{body, quoted}], strings}: redirs are the files of its redirections, strings
// its here-strings. A word is {value, ex, quoted}: value is the word after quote removal ($HOME, ${X} and $(...) as
// written); ex is the same text with every $ and ~ that quotes or a backslash made literal turned into LIT, so that only
// the shell's own expansions look like expansions there; quoted says some part of it was quoted.

const LIT = "\uE000";
const META = new Set([" ", "\t", "\r", "\n", ";", "&", "|", "(", ")", "<", ">"]);
const MAX_NEST = 8;

const newCommand = () => ({ words: [], redirs: [], heredocs: [], strings: [] });

// The index of the ) that closes the ( at `open`, quotes skipped; s.length when there is none.
function skipParens(s, open) {
  let depth = 0;
  for (let j = open; j < s.length; j++) {
    const c = s[j];
    if (c === "\\") j++;
    else if (c === "'") {
      const e = s.indexOf("'", j + 1);
      j = e < 0 ? s.length : e;
    } else if (c === '"') {
      for (j++; j < s.length && s[j] !== '"'; j++) if (s[j] === "\\") j++;
    } else if (c === "(") depth++;
    else if (c === ")" && --depth === 0) return j;
  }
  return s.length;
}

// $..., `...`: appends what it reads to the word and returns where it ends. Commands inside go to out.
function readExpansion(s, j, nest, out, w, add) {
  w.dyn = true;
  if (s[j] === "`") {
    let k = j + 1;
    let inner = "";
    while (k < s.length && s[k] !== "`") {
      if (s[k] === "\\" && k + 1 < s.length && "`\\$".includes(s[k + 1])) {
        inner += s[k + 1];
        k += 2;
      } else inner += s[k++];
    }
    if (nest < MAX_NEST) parseList(inner, 0, false, nest + 1, out);
    w.value += s.slice(j, k + 1);
    w.ex += "`" + LIT + "`";
    return Math.min(k + 1, s.length);
  }
  if (s.startsWith("$((", j)) {
    const end = skipParens(s, j + 1);
    w.value += s.slice(j, end + 1);
    w.ex += "$((" + LIT + "))";
    return Math.min(end + 1, s.length);
  }
  if (s[j + 1] === "(") {
    const end = nest < MAX_NEST ? parseList(s, j + 2, true, nest + 1, out) : skipParens(s, j + 1);
    w.value += s.slice(j, end + 1);
    w.ex += "$(" + LIT + ")";
    return Math.min(end + 1, s.length);
  }
  if (s[j + 1] === "{") {
    let k = j + 2;
    for (let depth = 1; k < s.length; k++) {
      if (s[k] === "{") depth++;
      else if (s[k] === "}" && --depth === 0) break;
    }
    add(s.slice(j, k + 1), false);
    return Math.min(k + 1, s.length);
  }
  const m = /^\$(?:[A-Za-z_][A-Za-z0-9_]*|[0-9@*#?$!-])/.exec(s.slice(j, j + 256));
  if (m) {
    add(m[0], false);
    return j + m[0].length;
  }
  add("$", true);
  return j + 1;
}

// The inside of "...", from j (after the opening quote) to the closing quote (stop) or the end (stop = null: the body
// of an unquoted here-document). Returns where it ends.
function readDouble(s, j, nest, out, w, add, stop = '"') {
  while (j < s.length) {
    const c = s[j];
    if (stop && c === stop) return j + 1;
    if (c === "\\") {
      const n = s[j + 1];
      if (n === "\n") j += 2;
      else if (n !== undefined && '$`"\\'.includes(n)) {
        add(n, true);
        j += 2;
      } else {
        add("\\", true);
        j++;
      }
      continue;
    }
    if (c === "`" || (c === "$" && /[({A-Za-z_0-9@*#?$!-]/.test(s[j + 1] ?? ""))) {
      j = readExpansion(s, j, nest, out, w, add);
      continue;
    }
    add(c, true); // in double quotes ~ is not expanded, and a lone $ is a $
    j++;
  }
  return j;
}

// One word from i: {word, end}.
function readWord(s, i, nest, out) {
  const w = { value: "", ex: "", quoted: false, dyn: false };
  const add = (text, literal) => {
    w.value += text;
    w.ex += literal ? text.replace(/[$~]/g, LIT) : text;
  };
  let j = i;
  while (j < s.length) {
    const c = s[j];
    if (META.has(c)) break;
    if (c === "\\") {
      if (s[j + 1] === "\n") j += 2;
      else if (j + 1 < s.length) {
        add(s[j + 1], true);
        w.quoted = true;
        j += 2;
      } else j++;
      continue;
    }
    if (c === "'") {
      const e = s.indexOf("'", j + 1);
      const stop = e < 0 ? s.length : e;
      add(s.slice(j + 1, stop), true);
      w.quoted = true;
      j = stop + 1;
      continue;
    }
    if (c === "$" && s[j + 1] === "'") {
      let k = j + 2;
      let text = "";
      while (k < s.length && s[k] !== "'") {
        if (s[k] === "\\" && k + 1 < s.length) {
          const e = s[k + 1];
          text += e === "n" ? "\n" : e === "t" ? "\t" : e;
          k += 2;
        } else text += s[k++];
      }
      add(text, true);
      w.quoted = true;
      j = k + 1;
      continue;
    }
    if (c === '"') {
      w.quoted = true;
      j = readDouble(s, j + 1, nest, out, w, add);
      continue;
    }
    if (c === "`" || c === "$") {
      j = readExpansion(s, j, nest, out, w, add);
      continue;
    }
    add(c, false);
    j++;
  }
  return { word: w, end: Math.min(j, s.length) };
}

// The bodies of the here-documents opened on the line that just ended, from i. Returns where the next line starts.
function readHeredocs(s, i, pending, nest, out) {
  while (pending.length) {
    const h = pending.shift();
    const lines = [];
    let j = i;
    while (j < s.length) {
      let nl = s.indexOf("\n", j);
      if (nl < 0) nl = s.length;
      let line = s.slice(j, nl).replace(/\r$/, "");
      if (h.strip) line = line.replace(/^\t+/, "");
      j = nl + 1;
      if (line === h.delim) break;
      lines.push(line);
    }
    i = Math.min(j, s.length);
    const body = lines.join("\n");
    h.cmd.heredocs.push({ body, quoted: h.quoted });
    // an unquoted body is expanded: its $(...) and `...` run
    if (!h.quoted && nest < MAX_NEST) {
      const w = { value: "", ex: "", quoted: false, dyn: false };
      readDouble(body, 0, nest + 1, out, w, () => {}, null);
    }
  }
  return i;
}

// The commands of s from start; stopAtParen: stop at the ) that closes a $( or <( (returns its index).
function parseList(s, start, stopAtParen, nest, out) {
  let i = start;
  let cmd = newCommand();
  let depth = 0; // subshells opened in this list
  let lastEnd = -1; // where the last word ended: an fd number touches its redirection (2>)
  const pending = []; // here-documents whose bodies start on the next line
  const finish = () => {
    if (cmd.words.length || cmd.redirs.length || cmd.strings.length || pending.some((h) => h.cmd === cmd)) out.push(cmd);
    cmd = newCommand();
  };
  const redirect = (at) => {
    let j = at;
    const op = ["<<<", "<<-", "<<", "<>", "<&", "<", "&>>", "&>", ">>", ">|", ">&", ">"].find((o) => s.startsWith(o, j)) ?? s[j];
    j += op.length;
    while (s[j] === " " || s[j] === "\t") j++;
    if (j >= s.length || META.has(s[j])) return j;
    const r = readWord(s, j, nest, out);
    const w = r.word;
    if (op === "<<" || op === "<<-") pending.push({ cmd, delim: w.value, strip: op === "<<-", quoted: w.quoted });
    else if (op === "<<<") cmd.strings.push(w);
    else if (!((op === "<&" || op === ">&") && /^(\d+|-)$/.test(w.value))) cmd.redirs.push(w);
    return r.end;
  };
  while (i < s.length) {
    const c = s[i];
    if (c === " " || c === "\t" || c === "\r") i++;
    else if (c === "\\" && s[i + 1] === "\n") i += 2;
    else if (c === "\n") {
      finish();
      i = readHeredocs(s, i + 1, pending, nest, out);
    } else if (c === "#") {
      while (i < s.length && s[i] !== "\n") i++;
    } else if (c === ";") {
      finish();
      i += s.startsWith(";;&", i) ? 3 : s.startsWith(";;", i) || s.startsWith(";&", i) ? 2 : 1;
    } else if (c === "&" && s[i + 1] === ">") i = redirect(i);
    else if (c === "&" || c === "|") {
      finish();
      i += s[i + 1] === c || (c === "|" && s[i + 1] === "&") ? 2 : 1;
    } else if (c === "(") {
      finish();
      depth++;
      i++;
    } else if (c === ")") {
      finish();
      if (depth > 0) depth--;
      else if (stopAtParen) return i;
      i++;
    } else if ((c === "<" || c === ">") && s[i + 1] === "(") {
      // <(...) and >(...): a command whose output (or input) is a file
      const end = nest < MAX_NEST ? parseList(s, i + 2, true, nest + 1, out) : skipParens(s, i + 1);
      cmd.words.push({ value: "/dev/fd/63", ex: "/dev/fd/63", quoted: false, dyn: true });
      i = Math.min(end + 1, s.length);
      lastEnd = i;
    } else if (c === "<" || c === ">") {
      const prev = cmd.words[cmd.words.length - 1];
      if (lastEnd === i && prev && !prev.quoted && /^\d+$/.test(prev.value)) cmd.words.pop();
      i = redirect(i);
    } else {
      const r = readWord(s, i, nest, out);
      cmd.words.push(r.word);
      i = Math.max(r.end, i + 1);
      lastEnd = i;
    }
  }
  finish();
  return s.length;
}

function parseShell(command) {
  const out = [];
  parseList(String(command ?? ""), 0, false, 0, out);
  return out;
}

// ---- what each word of a command is ----

// Words that open or close a compound command; the words after `for`, `select` and `case` are values, not commands
const RESERVED = new Set(["!", "{", "}", "if", "then", "else", "elif", "fi", "do", "done", "while", "until", "esac", "coproc"]);
const HEADERS = new Set(["for", "select", "case", "function"]);

// Programs that run the next word as a command, and their options that take a value (env -S runs its value)
const WRAPPERS = new Map([
  ["sudo", { v: { "-u": "value", "-g": "value", "-C": "value", "-D": "value", "-h": "value", "-p": "data", "-R": "value", "-r": "data", "-t": "data", "-T": "data", "-U": "value", "--user": "value", "--group": "value", "--chdir": "value", "--host": "value", "--prompt": "data", "--chroot": "value", "--role": "data", "--type": "data", "--command-timeout": "data", "--other-user": "value", "--close-from": "data" } }],
  ["doas", { v: { "-u": "value", "-C": "value" } }],
  ["env", { v: { "-u": "data", "--unset": "data", "-C": "value", "--chdir": "value", "-S": "script", "--split-string": "script" }, assign: true }],
  ["exec", { v: { "-a": "data" } }],
  ["command", {}],
  ["builtin", {}],
  ["nohup", {}],
  ["time", {}],
  ["nice", { v: { "-n": "data", "--adjustment": "data" } }],
  ["ionice", { v: { "-c": "data", "-n": "data", "-p": "data", "-P": "data", "-u": "data", "--class": "data", "--classdata": "data" } }],
  ["stdbuf", { v: { "-i": "data", "-o": "data", "-e": "data", "--input": "data", "--output": "data", "--error": "data" } }],
  ["xargs", { v: { "-I": "data", "-n": "data", "-P": "data", "-d": "data", "-L": "data", "-l": "data", "-s": "data", "-a": "value", "-E": "data", "-e": "data", "--max-args": "data", "--max-procs": "data", "--delimiter": "data", "--max-lines": "data", "--max-chars": "data", "--arg-file": "value", "--eof": "data", "--replace": "data", "--process-slot-var": "data" } }],
  ["unbuffer", {}],
  ["setsid", {}],
  ["timeout", { v: { "-s": "data", "-k": "data", "--signal": "data", "--kill-after": "data" }, positional: 1 }],
]);

// The programs whose words are not all "options, then paths": v maps an option that takes a value (or several) to what
// that value is; first is the role of the first positional word unless an option of `given` came (grep -e, awk -f);
// flags/flagFirst: an option that makes the first positional word something else (bash -c 'script'); ends: an option
// whose value is the program, after which the words are the program's arguments (python -c, node -e); posix: options end
// at the first positional word; script: the first positional word is a script file (then a here-document is input, not
// the program); rest/after: an option after which positional words are values (jq --args); positional: the role of
// every positional word; assignArgs: name=value words are values (awk); sub: an option after which the words are a
// command of their own (fd -x); stdin: what a here-document or here-string given to the program is.
//
// Roles: "target" (a positional word: a path for the checks, and a folder a lister looks through), "value" (a path for
// the checks, never a folder looked through), "data" (a pattern, a filter, a program for a tool that reads no files by
// itself: not looked at), "program" (code for an interpreter: looked at for home-folder paths only), "script" (shell
// code: parsed and screened as commands).
const PROGRAMS = new Map();
const spec = (names, s) => {
  for (const n of names) PROGRAMS.set(n, s);
};
const set = (...a) => new Set(a);
spec(["grep", "egrep", "fgrep", "zgrep", "zegrep", "zfgrep"], {
  v: { "-e": "data", "--regexp": "data", "-f": "value", "--file": "value", "-m": "data", "--max-count": "data", "-A": "data", "-B": "data", "-C": "data", "--after-context": "data", "--before-context": "data", "--context": "data", "-d": "data", "--directories": "data", "-D": "data", "--devices": "data", "--include": "data", "--exclude": "data", "--exclude-dir": "data", "--exclude-from": "value", "--label": "data", "--binary-files": "data", "--group-separator": "data" },
  given: set("-e", "--regexp", "-f", "--file"),
  first: "data",
});
spec(["rg"], {
  v: { "-e": "data", "--regexp": "data", "-f": "value", "--file": "value", "-g": "data", "--glob": "data", "--iglob": "data", "-t": "data", "--type": "data", "-T": "data", "--type-not": "data", "--type-add": "data", "--type-clear": "data", "-m": "data", "--max-count": "data", "-A": "data", "-B": "data", "-C": "data", "--after-context": "data", "--before-context": "data", "--context": "data", "-j": "data", "--threads": "data", "-M": "data", "--max-columns": "data", "-E": "data", "--encoding": "data", "-r": "data", "--replace": "data", "-d": "data", "--max-depth": "data", "--maxdepth": "data", "--max-filesize": "data", "--sort": "data", "--sortr": "data", "--colors": "data", "--color": "data", "--path-separator": "data", "--pre": "value", "--pre-glob": "data", "--ignore-file": "value", "--engine": "data", "--context-separator": "data", "--field-context-separator": "data", "--field-match-separator": "data", "--dfa-size-limit": "data", "--regex-size-limit": "data", "--hyperlink-format": "data", "--generate": "data" },
  given: set("-e", "--regexp", "-f", "--file", "--files", "--type-list"),
  first: "data",
});
spec(["ag"], {
  v: { "-A": "data", "-B": "data", "-C": "data", "--after": "data", "--before": "data", "--context": "data", "-G": "data", "--file-search-regex": "data", "-g": "data", "-m": "data", "--max-count": "data", "--depth": "data", "--ignore": "data", "--ignore-dir": "data", "-p": "value", "--path-to-ignore": "value", "--pager": "data", "--workers": "data" },
  given: set("-g"),
  first: "data",
});
spec(["ack", "ack-grep"], {
  v: { "-A": "data", "-B": "data", "-C": "data", "--after-context": "data", "--before-context": "data", "--context": "data", "-m": "data", "--max-count": "data", "--type": "data", "--ignore-dir": "data", "--ignore-file": "data", "--match": "data", "--output": "data", "--pager": "data", "-g": "data" },
  given: set("--match", "-f", "-g"),
  first: "data",
});
spec(["awk", "gawk", "mawk", "nawk"], {
  v: { "-F": "data", "--field-separator": "data", "-v": "data", "--assign": "data", "-f": "value", "--file": "value", "-e": "data", "--source": "data", "-i": "value", "--include": "value", "-l": "data", "--load": "data", "-E": "value", "--exec": "value" },
  given: set("-f", "--file", "-e", "--source", "-E", "--exec"),
  first: "data",
  assignArgs: true,
});
spec(["sed", "gsed"], {
  v: { "-e": "data", "--expression": "data", "-f": "value", "--file": "value", "-l": "data", "--line-length": "data" },
  given: set("-e", "--expression", "-f", "--file"),
  first: "data",
});
spec(["jq", "gojq", "jaq"], {
  v: { "--arg": ["data", "data"], "--argjson": ["data", "data"], "--slurpfile": ["data", "value"], "--rawfile": ["data", "value"], "--indent": "data", "-L": "value", "--library-path": "value", "-f": "value", "--from-file": "value" },
  given: set("-f", "--from-file"),
  first: "data",
  rest: set("--args", "--jsonargs"),
  after: "data",
});
spec(["yq"], { v: { "-o": "data", "--output-format": "data", "-p": "data", "--input-format": "data", "-I": "data", "--indent": "data" }, first: "data" });
const SHELL_SPEC = { v: { "-o": "data", "-O": "data", "--rcfile": "value", "--init-file": "value" }, flags: set("-c"), flagFirst: "script", posix: true, script: true, stdin: "script" };
spec(["sh", "bash", "dash", "zsh", "ksh", "mksh", "fish", "ash"], SHELL_SPEC);
const PYTHON_SPEC = { v: { "-c": "program", "-m": "data", "-W": "data", "-X": "data", "--check-hash-based-pycs": "data" }, ends: set("-c", "-m"), posix: true, script: true, stdin: "program" };
spec(["python", "python2", "python3", "pypy", "pypy3"], PYTHON_SPEC);
spec(["node", "nodejs", "bun"], {
  v: { "-e": "program", "--eval": "program", "-p": "program", "--print": "program", "-r": "data", "--require": "data", "--import": "data", "--loader": "data", "--experimental-loader": "data", "-C": "data", "--conditions": "data", "--input-type": "data" },
  ends: set("-e", "--eval", "-p", "--print"),
  posix: true,
  script: true,
  stdin: "program",
});
spec(["perl"], { v: { "-e": "program", "-E": "program", "-I": "value", "-M": "data", "-m": "data" }, posix: true, script: true, stdin: "program" });
spec(["ruby"], { v: { "-e": "program", "-r": "data", "-I": "value", "-C": "value" }, posix: true, script: true, stdin: "program" });
spec(["php"], { v: { "-r": "program", "-d": "data", "-c": "value", "-f": "value" }, ends: set("-r"), posix: true, script: true, stdin: "program" });
spec(["rscript", "r", "lua", "luajit", "osascript", "julia"], { v: { "-e": "program", "-l": "data" }, posix: true, script: true, stdin: "program" });
spec(["pwsh", "powershell"], { long1: true, v: { "-c": "program", "-command": "program", "-file": "value", "-f": "value" }, ends: set("-c", "-command"), posix: true, script: true, stdin: "program" });
spec(["eval"], { positional: "script" });
spec(["command", "type", "which", "whereis", "hash"], { positional: "data" });
spec(["tree"], { v: { "-L": "data", "-P": "data", "-I": "data", "-o": "value", "--filelimit": "data", "--charset": "data", "-T": "data", "--sort": "data", "--timefmt": "data" } });
spec(["ls", "dir", "vdir"], { v: { "-I": "data", "--ignore": "data", "-T": "data", "--tabsize": "data", "-w": "data", "--width": "data", "--hide": "data", "--block-size": "data", "--format": "data", "--sort": "data", "--time": "data", "--time-style": "data", "--quoting-style": "data", "--indicator-style": "data" } });
spec(["du"], { v: { "-d": "data", "--max-depth": "data", "-B": "data", "--block-size": "data", "-t": "data", "--threshold": "data", "-X": "value", "--exclude-from": "value", "--exclude": "data", "--time-style": "data", "--files0-from": "value" } });
spec(["eza", "exa", "lsd"], { v: { "-L": "data", "--level": "data", "-I": "data", "--ignore-glob": "data", "-s": "data", "--sort": "data", "-t": "data", "--time": "data", "--depth": "data", "--group-dirs": "data", "--blocks": "data" } });
spec(["locate", "plocate", "mlocate"], { v: { "-d": "value", "--database": "value", "-l": "data", "-n": "data", "--limit": "data" } });
spec(["fd", "fdfind"], {
  v: { "-e": "data", "--extension": "data", "-t": "data", "--type": "data", "-E": "data", "--exclude": "data", "-d": "data", "--max-depth": "data", "--min-depth": "data", "--exact-depth": "data", "-S": "data", "--size": "data", "--changed-within": "data", "--changed-before": "data", "-o": "data", "--owner": "data", "-j": "data", "--threads": "data", "--max-results": "data", "-c": "data", "--color": "data", "--base-directory": "target", "--search-path": "target", "--ignore-file": "value", "--format": "data" },
  first: "data",
  sub: set("-x", "--exec", "-X", "--exec-batch"),
});
spec(["tar", "bsdtar"], {
  v: { "-f": "value", "--file": "value", "-C": "value", "--directory": "value", "-T": "value", "--files-from": "value", "-X": "value", "--exclude-from": "value", "--exclude": "data", "-b": "data", "-H": "data", "--format": "data", "-I": "data", "--use-compress-program": "data", "-N": "data", "--newer": "data", "--transform": "data", "--xform": "data" },
});
spec(["cut"], { v: { "-d": "data", "--delimiter": "data", "-f": "data", "--fields": "data", "-b": "data", "-c": "data", "--output-delimiter": "data" } });
spec(["tr", "expr", "printf", "echo"], { positional: "data" });

// Programs that list or search a tree (or move into one): pointed at a folder outside the case they look through it.
// grep only with -r; rg, ag, ack and fd always recurse.
const LISTERS = new Set(["ls", "dir", "vdir", "exa", "eza", "lsd", "tree", "find", "fd", "fdfind", "du", "locate", "plocate", "mlocate", "rg", "ag", "ack", "ack-grep", "grep", "egrep", "fgrep", "cd", "pushd"]);
// Programs that take a whole tree when given one (archive, copy, change it): given / they take the whole file system
const TREES = new Set(["tar", "bsdtar", "zip", "7z", "7za", "7zz", "rar", "rsync", "cp", "scp", "mv", "rm", "chmod", "chown", "chgrp", "setfacl", "hashdeep", "md5deep", "sha256deep", "exiftool", "clamscan", "yara", "cpio"]);
const SHELLS = new Set(["sh", "bash", "dash", "zsh", "ksh", "mksh", "fish", "ash"]);
// Files any command may name: the null device, the standard streams, the process's own view of itself
const ALWAYS_OK = [/^\/dev\/(null|zero|tty|stdin|stdout|stderr|urandom|random)$/, /^\/dev\/fd\/\d+$/, /^\/proc\/self(\/|$)/];

const commandName = (w) => path.basename(String(w).replace(/^\\/, "")).replace(/\.exe$/i, "").toLowerCase();
const isAssignment = (w) => !w.quoted && /^[A-Za-z_][A-Za-z0-9_]*(\[[^\]]*\])?\+?=/.test(w.value);
const specOf = (name) => PROGRAMS.get(name) ?? (/^python[0-9.]*$/.test(name) ? PYTHON_SPEC : /^(ba|z|k|da)?sh$/.test(name) ? SHELL_SPEC : {});

// The roles of a command's words (index-aligned), the command word's index (-1: none), its name, the scripts and
// programs it carries (sh -c, eval, a here-document fed to a shell or an interpreter) and the commands inside it (find
// -exec, fd -x).
function analyze(cmd) {
  const ws = cmd.words;
  const roles = ws.map(() => "target");
  const a = { index: -1, name: "", roles, scripts: [], programs: [], sub: [], scriptIndex: -1 };
  let i = 0;
  for (;;) {
    if (i >= ws.length) return a;
    const w = ws[i];
    if (!w.quoted && RESERVED.has(w.value)) {
      roles[i++] = "skip";
      continue;
    }
    if (!w.quoted && HEADERS.has(w.value)) {
      roles[i] = "skip";
      for (let k = i + 1; k < ws.length; k++) roles[k] = "value";
      return a;
    }
    if (isAssignment(w)) {
      roles[i++] = "assign";
      continue;
    }
    const name = commandName(w.value);
    const wrap = WRAPPERS.get(name);
    if (!wrap || (name === "command" && /^-[a-zA-Z]*[vV]/.test(ws[i + 1]?.value ?? ""))) break; // command -v x: a lookup
    roles[i++] = "skip";
    let positional = wrap.positional ?? 0;
    while (i < ws.length) {
      const v = ws[i].value;
      if (v === "--") {
        roles[i++] = "skip";
        break;
      }
      if (v.length > 1 && v.startsWith("-")) {
        roles[i] = "option";
        const role = wrap.v?.[v.split("=")[0]];
        if (role && !v.includes("=")) {
          if (i + 1 < ws.length) roles[i + 1] = role;
          if (role === "script" && i + 1 < ws.length) a.scripts.push(ws[i + 1].value);
          i += 2;
        } else i++;
        continue;
      }
      if (wrap.assign && isAssignment(ws[i])) {
        roles[i++] = "assign";
        continue;
      }
      if (positional > 0) {
        roles[i++] = "data";
        positional--;
        continue;
      }
      break;
    }
  }
  a.index = i;
  roles[i] = "command";
  a.name = commandName(ws[i].value);
  const sp = specOf(a.name);
  let optsDone = false;
  let given = false;
  let flagged = false;
  let ended = false;
  let rest = false;
  let pos = 0;
  let scriptGiven = false;
  const queue = []; // the roles of the words an option still takes
  for (let k = i + 1; k < ws.length; k++) {
    if (queue.length) {
      roles[k] = queue.shift();
      continue;
    }
    const v = ws[k].value;
    if (!optsDone && v === "--") {
      roles[k] = "skip";
      optsDone = true;
      continue;
    }
    if (a.name === "find") {
      // find: options (-H -L -P -D x -O3), its starting points, then the expression
      if (pos === 0 && /^-[HLP]$|^-O\d*$/.test(v)) {
        roles[k] = "option";
        continue;
      }
      if (pos === 0 && v === "-D") {
        roles[k] = "option";
        queue.push("data");
        continue;
      }
      if (v.startsWith("-") || v === "!" || v === "(" || v === ")") {
        roles[k] = "data";
        pos = 1;
        if (/^-(exec|execdir|ok|okdir)$/.test(v)) {
          let e = k + 1;
          while (e < ws.length && ws[e].value !== ";" && ws[e].value !== "+") e++;
          a.sub.push({ ...newCommand(), words: ws.slice(k + 1, e) });
          for (let x = k + 1; x <= e && x < ws.length; x++) roles[x] = "skip";
          k = e;
        } else if (/^-(newer|anewer|cnewer|samefile|fprint0?|fls|files0-from)$/.test(v)) queue.push("value");
        else if (v === "-fprintf") queue.push("value", "data");
        else if (/^-[a-z]/.test(v) && !/^-(a|o|and|or|not|true|false|print0?|ls|delete|prune|quit|depth|mount|xdev|empty|executable|readable|writable|nogroup|nouser|follow|daystart|ignore_readdir_race|noleaf|regextype)$/.test(v))
          queue.push("data"); // -name '*.apk', -path '/x/*', -type f, -mtime -2, ...
        continue;
      }
      roles[k] = pos === 0 ? "target" : "data";
      continue;
    }
    if (!optsDone && v.length > 1 && v[0] === "-") {
      roles[k] = "option";
      if (sp.sub?.has(v)) {
        a.sub.push({ ...newCommand(), words: ws.slice(k + 1) });
        for (let x = k + 1; x < ws.length; x++) roles[x] = "skip";
        break;
      }
      const take = (opt, glued) => {
        if (sp.given?.has(opt)) given = true;
        if (sp.flags?.has(opt)) flagged = true;
        if (sp.rest?.has(opt)) rest = true;
        const r = sp.v?.[opt];
        if (!r) return false;
        const list = [].concat(r);
        if (glued) {
          const first = list.shift();
          roles[k] = first === "value" || first === "target" ? "option" : first;
        }
        queue.push(...list);
        if (sp.ends?.has(opt)) {
          ended = true;
          optsDone = true;
        }
        return true;
      };
      if (v.startsWith("--")) {
        const eq = v.indexOf("=");
        take(eq < 0 ? v : v.slice(0, eq), eq >= 0);
      } else if (sp.long1) take(v.toLowerCase(), false);
      else if (sp.v || sp.given || sp.flags) {
        for (let c = 1; c < v.length; c++) if (take("-" + v[c], c + 1 < v.length)) break;
      }
      continue;
    }
    let role = sp.positional ?? "target";
    if (sp.assignArgs && /^[A-Za-z_][A-Za-z0-9_]*=/.test(v)) role = "data";
    else if (pos === 0 && !ended) {
      if (flagged && sp.flagFirst) role = sp.flagFirst; // bash -c 'script'
      else if (sp.first && !given) role = sp.first; // grep's pattern, awk's program, jq's filter
      else if (sp.script && v !== "-") {
        scriptGiven = true; // python work/x.py: a here-document is its input, not its program
        a.scriptIndex = k;
      }
    } else if (rest) role = sp.after ?? "data";
    roles[k] = role;
    pos++;
    if (sp.posix) optsDone = true;
  }
  // what the program words hold
  for (let k = i + 1; k < ws.length; k++) {
    if (roles[k] === "script") a.scripts.push(ws[k].value);
    else if (roles[k] === "program") a.programs.push(ws[k].value);
  }
  if (a.name === "eval")
    a.scripts.splice(
      0,
      a.scripts.length,
      ws
        .slice(i + 1)
        .map((w) => w.value)
        .join(" "),
    );
  // here-documents and here-strings: the script of a shell that reads it from its input, the program of an
  // interpreter that does, data for anything else
  const fed = [...cmd.heredocs.map((h) => h.body), ...cmd.strings.map((w) => w.value)];
  const readsInput = !scriptGiven && !ended && !(flagged && sp.flagFirst);
  if (readsInput && sp.stdin === "script") a.scripts.push(...fed);
  else if (readsInput && sp.stdin === "program") a.programs.push(...fed);
  return a;
}

// Every command of a command line, with its analysis: the line's own, those inside $(...), and those of the scripts it
// runs (sh -c, eval, a here-document fed to a shell, find -exec), three levels deep.
function commandsOf(command, depth = 0) {
  const out = [];
  for (const cmd of parseShell(command)) {
    const a = analyze(cmd);
    out.push({ cmd, a });
    for (const sub of a.sub) out.push({ cmd: sub, a: analyze(sub) });
    if (depth < 3) for (const script of a.scripts) out.push(...commandsOf(script, depth + 1));
  }
  return out;
}

// Why a shell command is blocked (or "" when it is not), and what to use instead: nebula-fx run directly, device
// tools, and network tools aimed at the target. Only command words count: a word in a quoted string, a pattern or a
// here-document body is not a command.
function screenShell(list, patterns) {
  for (const { cmd, a } of list) {
    if (a.index < 0) continue;
    const name = a.name;
    const rest = cmd.words.slice(a.index + 1).map((w) => w.value);
    if (name === "nebula-fx" || (name === "nebula" && rest[0] === "fx"))
      return "nebula-fx is not run from the shell in this case: call the nebula_* tool for that method instead, so the custody log records which agent and session made the call";
    for (const [re, use] of DEVICE_TOOLS)
      if (re.test(name)) return `${name} is not run from the shell in this case: devices and apps are reached through nebula, which records every step. Use ${use}`;
    for (const [re, use] of NETWORK_TOOLS) {
      if (!re.test(name)) continue;
      if (/^mitm/.test(name) && rest.some((v) => v === "-r" || v.startsWith("--rfile"))) continue; // reading a saved capture
      const aimed = /^mitm|^nmap$/.test(name) || mentionsScopeHost(rest.join(" "), patterns);
      if (aimed) return `${name} aimed at the case's target is not run from the shell: use ${use}`;
    }
  }
  return "";
}

// ---- shell commands that look outside the case ----

const within = (p, dir) => p === dir || p.startsWith(dir.endsWith(path.sep) ? dir : dir + path.sep);

// The folders that hold people's own files: the home folder, and the folders homes live in
function privateTrees(home) {
  const out = home && path.resolve(home) !== path.parse(path.resolve(home)).root ? [path.resolve(home)] : [];
  if (path.sep === "/") for (const p of ["/home", "/root", "/Users"]) if (!out.includes(p)) out.push(p);
  return out;
}

// The absolute path a word names (its ex text), or "" when it names none: ~ and $HOME are the home folder; a word with
// a slash or a leading dot is relative to cwd. A bare word (a file name, a value) is in cwd, so never outside it.
function pathOfWord(word, { home, cwd }) {
  let w = String(word);
  if (w.startsWith("-")) {
    const eq = w.indexOf("="); // --file=/x
    if (eq < 0) return "";
    w = w.slice(eq + 1);
  }
  if (!w || w.includes(LIT + "(")) return "";
  if (w === "~" || w.startsWith("~/")) return home ? path.resolve(home, "." + w.slice(1)) : "";
  if (w.startsWith("~")) return home ? path.resolve(path.dirname(home), w.slice(1)) : ""; // ~user
  const v = /^\$(?:\{(\w+)\}|(\w+))(.*)$/.exec(w);
  if (v) {
    const name = v[1] ?? v[2];
    const base = name === "HOME" || name === "USERPROFILE" ? home : /^(XDG_\w+|APPDATA|LOCALAPPDATA)$/.test(name) ? process.env[name] || home : "";
    return base ? path.resolve(base, "." + v[3]) : "";
  }
  if (w.startsWith("$")) return ""; // another variable or a substitution: its value is not known here
  if (path.isAbsolute(w)) return path.resolve(w);
  if (w === "." || w === ".." || w.includes("/") || (path.sep === "\\" && w.includes("\\"))) return path.resolve(cwd, w);
  return "";
}

// Paths in the home folder named inside a text (an interpreter's program, an option's value): the home folder's own
// path, ~ or $HOME, up to the next quote, space or bracket.
function homeMentions(text, home) {
  if (!home) return [];
  // on Windows the home folder is found written either way: C:\Users\me or C:/Users/me
  const spellings = path.sep === "\\" ? [home, home.replace(/\\/g, "/")] : [home];
  const esc = spellings.map((h) => h.replace(/[.*+?^${}()|[\]\\]/g, "\\$&")).join("|");
  const re = new RegExp(`(?:^|[^\\w.~/-])(${esc}|~|\\$\\{?HOME\\}?)(?=$|[/\\s'"\`;,)\\]}])([^\\s'"\`;,)\\]}]*)`, "g");
  const out = [];
  let m;
  while ((m = re.exec(String(text)))) out.push(path.resolve(home, "." + m[2]));
  return out;
}

// Does a shell command look outside the case? {kind: "home" | "sweep", name, word, path} or null. "home": it names a
// path in a home folder that is not in the case (cat ~/.bash_history, ls ~/.config, a script under ~/tools). "sweep": a
// program that lists or searches a tree (ls, find, du, tree, cd, grep -r, rg) is pointed at a folder outside the case
// (find /, ls /opt, ls ..), or a program that takes whole trees (tar, cp, rsync, chmod) is given / itself. The case
// folder, opencode's own temporary folder and the null device are always fine; so is running a program the toolkit
// knows (tools: its paths), by its own path, wherever it is. Patterns, filters and awk or sed programs are not paths,
// and reading a system file (cat /etc/os-release) is not screened.
function screenPaths(list, { root, cwd, home, tmp, tools }) {
  const rootDir = path.resolve(root);
  const allowed = [rootDir, ...(tmp ? [path.resolve(tmp)] : [])];
  const fine = (p) => allowed.some((d) => within(p, d)) || ALWAYS_OK.some((re) => re.test(p.replace(/\\/g, "/")));
  const homeDir = home ? path.resolve(home) : "";
  const privateDirs = privateTrees(homeDir);
  const outside = (p) => p && !fine(p) && privateDirs.some((d) => within(p, d));
  const known = tools ?? new Map();
  let here = path.resolve(cwd || rootDir);
  for (const { cmd, a } of list) {
    const ws = cmd.words;
    const hit = (w, p) => ({ kind: "home", name: a.name, word: w.value, path: p });
    for (let k = 0; k < ws.length; k++) {
      const role = a.roles[k];
      if (role === "data" || role === "script" || role === "skip") continue;
      const w = ws[k];
      if (role === "program") {
        for (const p of homeMentions(w.value, homeDir)) if (outside(p)) return { kind: "home", name: a.name, word: p, path: p };
        continue;
      }
      const assign = role === "assign";
      const text = assign ? w.ex.slice(w.ex.indexOf("=") + 1) : w.ex;
      const p = pathOfWord(text, { home: homeDir, cwd: here });
      if ((k === a.index || k === a.scriptIndex) && p && known.has(p)) continue; // a toolkit program, run by its path
      // a variable's value (f=~/.netrc) is named by itself
      const said = assign ? { value: w.value.slice(w.value.indexOf("=") + 1) } : w;
      if (outside(p)) return hit(said, p);
      for (const q of homeMentions(text, homeDir)) if (outside(q)) return hit(said, q);
    }
    for (const w of cmd.redirs) {
      const p = pathOfWord(w.ex, { home: homeDir, cwd: here });
      if (outside(p)) return hit(w, p);
    }
    for (const program of a.programs) for (const p of homeMentions(program, homeDir)) if (outside(p)) return { kind: "home", name: a.name, word: p, path: p };
    if (a.index < 0) continue;
    const name = a.name;
    const targets = ws.filter((w, k) => k > a.index && a.roles[k] === "target");
    const recursive = !/^[ef]?grep$/.test(name) || ws.some((w, k) => k > a.index && a.roles[k] === "option" && (/^-[A-Za-z]*[rR]/.test(w.value) || /^--(dereference-)?recursive$|^--directories=recurse$/.test(w.value)));
    const lister = LISTERS.has(name) && recursive;
    if ((name === "cd" || name === "pushd") && targets.length === 0 && homeDir && !fine(homeDir)) return { kind: "home", name, word: "~", path: homeDir };
    for (const w of targets) {
      const p = pathOfWord(w.ex, { home: homeDir, cwd: here });
      if (!p || fine(p)) continue;
      if (lister) return { kind: "sweep", name, word: w.value, path: p };
      if (TREES.has(name) && !w.quoted && /^\/\*?$/.test(w.value)) return { kind: "sweep", name, word: w.value, path: p };
    }
    if (name === "cd" && targets.length === 1) {
      // cd work && ls: what follows runs there
      const t = targets[0];
      here = pathOfWord(t.ex, { home: homeDir, cwd: here }) || (t.dyn || t.value === "-" ? here : path.resolve(here, t.ex));
    }
  }
  return null;
}

// The reason told to the agent (and recorded) for a command screenPaths stopped. tools: the toolkit's programs (path ->
// name); one of them in the folder looked at is named, with how to run it.
function outsideReason(found, role, tools) {
  const ask = role && role !== "lead" ? "the lead" : "the examiner";
  const what =
    found.kind === "home"
      ? `${found.word} is outside the case, in a home folder: those files are not the case's`
      : `${found.name} ${found.word} looks through folders outside the case`;
  let known = "";
  for (const [p, name] of tools ?? []) {
    const below = found.path && within(p, found.path) && path.relative(found.path, p).split(path.sep).length <= 4;
    if (below || (found.path && path.dirname(p) === path.dirname(found.path))) {
      known = `. The toolkit already knows ${name} there: run it by the path nebula_toolkit_doctor gives (${p}) with the case's files as its arguments; its folder needs no listing`;
      break;
    }
  }
  return `${what}${known}. Work on the case's own files; for anything from outside the case (a file, a tool, a setting) ask ${ask}, and use nebula_toolkit_doctor to see which tools are installed`;
}

// ---- paths in records, and large results ----

const escapeRe = (t) => t.replace(/[.*+?^${}()|[\]\\]/g, "\\$&");

// A text as the case records it: paths in the case folder relative to it (the folder itself is "."), the home folder
// as ~. Absolute paths name the examiner's machine and account; the case's own are the same from anywhere.
function scrubPaths(text, root, home) {
  let t = String(text);
  const end = "(?=$|[\\s'\"`;:,|&()<>=\\]}])";
  // the rest of a path after the folder; on Windows its separators are written as / (as on every other system), and
  // the folder is found written either way (C:\Users\... or C:/Users/...)
  const rest = "([^\\s'\"`;:,|&()<>=\\]}]*)";
  const windows = path.sep === "\\";
  const slashes = (s) => (windows ? s.replace(/\\/g, "/") : s);
  const either = (p) => (windows ? `(?:${escapeRe(p)}|${escapeRe(p.replace(/\\/g, "/"))})` : escapeRe(p));
  if (root) {
    const r = either(path.resolve(root));
    t = t.replace(new RegExp(r + "[\\\\/]" + rest, "g"), (_, p) => slashes(p)).replace(new RegExp(r + end, "g"), ".");
  }
  if (home) {
    const h = path.resolve(home);
    if (h !== path.parse(h).root) t = t.replace(new RegExp(either(h) + "(?=$|[\\\\/\\s'\"`;:,|&()<>=\\]}])" + rest, "g"), (_, p) => "~" + slashes(p));
  }
  return t;
}

const sizeText = (n) => (n >= 1024 * 1024 ? `${(n / 1024 / 1024).toFixed(1)} MiB` : n >= 1024 ? `${Math.round(n / 1024)} KiB` : `${n} bytes`);

// The head of a long text: whole lines, up to PREVIEW_LINES and PREVIEW_BYTES (the start of the first line when it
// alone is longer). {text, lines, cut}: cut when the last line shown is not whole.
function preview(text) {
  const out = [];
  let bytes = 0;
  let cut = 0;
  for (let line of text.split("\n")) {
    if (out.length >= PREVIEW_LINES) break;
    if (line.length > PREVIEW_LINE_CHARS) {
      line = `${line.slice(0, PREVIEW_LINE_CHARS)} [...]`;
      cut++;
    }
    const b = Buffer.byteLength(line, "utf8") + 1;
    if (bytes + b > PREVIEW_BYTES) break;
    out.push(line);
    bytes += b;
  }
  return { text: out.join("\n"), lines: out.length, cut };
}

async function sha256File(file) {
  const hash = createHash("sha256");
  for await (const chunk of createReadStream(file)) hash.update(chunk);
  return hash.digest("hex");
}

// ---- instruction files above the case folder ----

const BLOCK = "Instructions from: ";

// Is file in a folder above the case root (not in the case, not elsewhere)?
function aboveRoot(file, root) {
  const rootDir = path.resolve(root);
  const dir = path.dirname(path.resolve(String(file).trim()));
  if (dir === rootDir || dir.startsWith(rootDir + path.sep)) return false;
  return rootDir.startsWith(dir.endsWith(path.sep) ? dir : dir + path.sep);
}

// opencode's instruction section: "Instructions from: <file>\n<text>" blocks joined by two blank lines. Drops the
// blocks whose file is in a folder above the case root (opencode loads AGENTS.md and CLAUDE.md from every folder up
// to HOME). Files in the case, and the user's global instruction file, stay.
function filterInstructionSection(section, root) {
  const blocks = section.split(/\n\n\n(?=Instructions from: )/);
  const kept = blocks.filter((b) => {
    const m = /^Instructions from: ([^\n]*)/.exec(b);
    return !m || !aboveRoot(m[1], root);
  });
  return kept.join("\n\n\n");
}

// Applies it to one system part. The section's exact text is in the part's metadata (key core/instructions); without
// it, each block is taken to end at the first two blank lines after its file name.
function stripOutsideInstructions(part, root) {
  if (!part || typeof part.text !== "string" || !part.text.includes(BLOCK)) return;
  const listed = part.metadata?.experimental?.instructions;
  let done = false;
  if (Array.isArray(listed)) {
    for (const entry of listed) {
      if (entry?.key !== "core/instructions" || typeof entry.text !== "string" || !entry.text) continue;
      const filtered = filterInstructionSection(entry.text, root);
      if (filtered !== entry.text && part.text.includes(entry.text)) {
        part.text = part.text.replace(entry.text, () => filtered);
        entry.text = filtered;
      }
      done = part.text.includes(filtered);
    }
  }
  if (done) return;
  part.text = part.text.replace(/Instructions from: ([^\n]*)\n[\s\S]*?(\n\n\n|$)/g, (whole, file) => (aboveRoot(file, root) ? "" : whole));
}

// ---- what is not the case's in a forensic agent's system prompt ----

const cutOnce = (text, piece) => {
  const at = text.indexOf(piece);
  if (at < 0) return text;
  let end = at + piece.length;
  while (text.startsWith("\n", end)) end++;
  return text.slice(0, at) + text.slice(end);
};

// Takes the entries foreignEntry names out of the system parts (their exact text is in the part's metadata), drops
// opencode's Code Mode note, and, for text the entries did not cover, the MCP servers' block and other plugins'
// <context> blocks.
function stripForeign(system) {
  for (let i = system.length - 1; i >= 0; i--) {
    const part = system[i];
    if (!part || typeof part.text !== "string") continue;
    const listed = part.metadata?.experimental?.instructions;
    if (Array.isArray(listed) && listed.length) {
      const kept = listed.filter((entry) => {
        if (!foreignEntry(entry?.key)) return true;
        if (typeof entry.text === "string" && entry.text) part.text = cutOnce(part.text, entry.text);
        return false;
      });
      if (kept.length !== listed.length) part.metadata.experimental.instructions = kept;
    } else if (codeModeNote(part.text)) {
      system.splice(i, 1);
      continue;
    }
    part.text = part.text
      .replace(/<mcp_instructions>[\s\S]*?<\/mcp_instructions>\n*/g, "")
      .replace(/<context key="([^"]*)">[\s\S]*?<\/context>\n*/g, (whole, key) => (`api/${key}` === OWN_ENTRY ? whole : ""));
  }
}

// ---- the plugin ----

export default {
  id: "nebula",
  async setup(ctx) {
    let root = "";
    try {
      root = await findCaseRoot(ctx?.location?.directory);
    } catch (err) {
      warn(`cannot look for the case folder: ${err?.message ?? err}`);
    }
    if (!root) {
      warn(`${ctx?.location?.directory ?? "this folder"} is not inside a nebula case (no case.json, custody.log and .nebula/ above it): the case plugin does nothing here`);
      return;
    }

    const PROCESS = processFacts(ctx?.app?.version);

    // the agent a session runs when opencode does not name one (the case's default_agent)
    let defaultAgent = "";
    try {
      const cfg = await readFile(path.join(root, "opencode.jsonc"), "utf8");
      defaultAgent = /"default_agent"\s*:\s*"([^"]+)"/.exec(cfg)?.[1] ?? "";
    } catch {
      // no case config: no default
    }

    // ---- sessions: parent, agent, and the nebula metadata of the root session (pane, socket) ----
    const sessions = new Map(); // sessionID -> Promise<{parentID, agent, nebula}>
    const agents = new Map(); // sessionID -> the agent seen acting in it
    const getSession = async (sessionID) => {
      try {
        const s = await ctx.session.get({ sessionID });
        return s?.data ?? s ?? null;
      } catch {
        return null;
      }
    };
    const sessionInfo = (sessionID) => {
      if (!sessionID) return Promise.resolve({});
      if (!sessions.has(sessionID)) {
        const p = (async () => {
          const s = await getSession(sessionID);
          if (!s) return {};
          let rootSession = s;
          for (let i = 0; i < 16 && rootSession?.parentID; i++) {
            const up = await getSession(rootSession.parentID);
            if (!up) break;
            rootSession = up;
          }
          const nebula = rootSession?.metadata?.nebula;
          return { parentID: s.parentID ?? "", agent: s.agent ?? "", nebula: nebula && typeof nebula === "object" ? nebula : {} };
        })();
        sessions.set(sessionID, p);
        p.then((v) => {
          if (!v.agent && !v.parentID && Object.keys(v).length === 0) sessions.delete(sessionID); // not found yet: ask again
        });
      }
      return sessions.get(sessionID);
    };
    const agentOf = async (sessionID, hint) => hint || agents.get(sessionID) || (await sessionInfo(sessionID)).agent || defaultAgent;

    // The environment of one nebula-fx call: this process's minus every NEBULA_* variable, plus what opencode says
    // about the caller. ident: {sessionID, agent, messageID, callID, approval}
    const callEnv = async (ident) => {
      const env = {};
      for (const [k, v] of Object.entries(process.env)) if (v !== undefined && (!k.startsWith("NEBULA_") || KEEP_ENV.has(k))) env[k] = v;
      env.NEBULA_CASE = root;
      env.NEBULA_HARNESS = "opencode";
      env.NEBULA_HARNESS_PROCESS = PROCESS.id;
      const info = await sessionInfo(ident.sessionID);
      const agent = ident.agent || (await agentOf(ident.sessionID));
      const role = roleOf(agent);
      if (role) env.NEBULA_ROLE = role;
      if (ident.sessionID) env.NEBULA_SESSION = String(ident.sessionID);
      const parent = ident.parentID || info.parentID;
      if (parent) env.NEBULA_PARENT_SESSION = String(parent);
      if (agent) env.NEBULA_AGENT = String(agent);
      if (ident.messageID) env.NEBULA_MESSAGE = String(ident.messageID);
      if (ident.callID) env.NEBULA_TOOL_CALL = String(ident.callID);
      const pane = info.nebula?.pane;
      if (pane !== undefined && pane !== null && /^\d+$/.test(String(pane))) env.NEBULA_PANE = String(pane);
      if (typeof info.nebula?.socket === "string" && info.nebula.socket) env.NEBULA_SOCKET = info.nebula.socket;
      if (ident.approval) env.NEBULA_APPROVAL = String(ident.approval).slice(0, 200);
      return env;
    };

    const call = async (method, params, ident, { signal, timeout = QUICK_TIMEOUT_MS } = {}) => {
      const env = await callEnv(ident);
      return parseCall(await runFx(["call", method], { input: JSON.stringify(params ?? {}), env, signal, timeout, cwd: root }));
    };

    // ---- a session this process takes over: recorded once, before anything else of it (kind session, resumed) ----
    // The first time this process handles a session, it asks custody for that session's entries: one made by another
    // process (another via.process, or none) means the session was started or worked on elsewhere and goes on here, as
    // when opencode's shared service resumes a case's interrupted sessions by itself after a crash or a restart. That is
    // not refused (the work is the examiner's); it is made visible, and team.status warns about it.
    const sessionChecks = new Map(); // sessionID -> Promise
    const sessionCheck = (sessionID, agentHint) => {
      if (!sessionID) return Promise.resolve();
      if (!sessionChecks.has(sessionID))
        sessionChecks.set(
          sessionID,
          (async () => {
            const doc = await call("case.custody", { session: String(sessionID), last: 100, fields: "details.via" }, {});
            if (!doc.ok) return;
            const entries = Array.isArray(doc.result?.entries) ? doc.result.entries : [];
            const elsewhere = entries.filter((e) => String(e?.details?.via?.process ?? "") !== PROCESS.id);
            if (!elsewhere.length) return;
            const previous = String(elsewhere[elsewhere.length - 1]?.details?.via?.process ?? "");
            const agent = await agentOf(sessionID, agentHint);
            const summary =
              `resumed in another opencode process: ${processWords(PROCESS)} (pid ${PROCESS.pid}, started ${PROCESS.started}${PROCESS.opencode ? `, opencode ${PROCESS.opencode}` : ""}); ` +
              `its earlier steps were made by ${previous ? `process ${previous}` : "a process that did not say which"}`;
            const r = await call(
              "activity.record",
              { kind: "session", summary, details: { resumed: true, process: PROCESS, previous_process: previous, earlier_entries: elsewhere.length } },
              { sessionID, agent },
            );
            if (!r.ok) warn(`recording that session ${sessionID} moved to this process failed: ${r.error}`);
            else warn(`session ${sessionID} was worked on by another opencode process and goes on in this one (${processWords(PROCESS)}): recorded in the case`);
          })().catch((err) => warn(`checking where session ${sessionID} ran before failed: ${err?.message ?? err}`)),
        );
      return sessionChecks.get(sessionID);
    };

    // ---- activity.record: queued, serialized, fire-and-forget ----
    // paths in what is recorded or told: relative to the case, ~ for the home folder (read now: tests move HOME)
    const scrub = (text) => scrubPaths(text, root, os.homedir());
    let chain = Promise.resolve();
    const record = (fields, ident) => {
      const clean = {};
      for (const [k, v] of Object.entries(fields)) {
        if (v === undefined || v === null || v === "") continue;
        clean[k] = typeof v === "string" ? scrub(v).slice(0, 8000) : v;
      }
      chain = chain
        .then(async () => {
          await sessionCheck(ident?.sessionID, ident?.agent);
          const doc = await call("activity.record", clean, ident ?? {});
          if (!doc.ok) warn(`activity.record (${clean.kind}) was not recorded: ${doc.error}`);
        })
        .catch((err) => warn(`activity.record (${clean.kind}) failed: ${err?.message ?? err}`));
      return chain;
    };

    // ---- the scope, for the shell and fetch checks: scope.json, re-read when it changes ----
    let scopeCache = { key: "", hosts: [] };
    const scopeHosts = async () => {
      try {
        const file = path.join(root, "scope.json");
        const st = await stat(file);
        const key = `${st.mtimeMs}:${st.size}`;
        if (key !== scopeCache.key) {
          const doc = JSON.parse(await readFile(file, "utf8"));
          const hosts = doc?.targets?.hosts;
          scopeCache = { key, hosts: Array.isArray(hosts) ? hosts.map((h) => String(h).toLowerCase()) : [] };
        }
      } catch {
        // keep the last scope read
      }
      return scopeCache.hosts;
    };

    // ---- the toolkit's programs (toolkit.doctor, the lookup nebula itself uses), path -> tool: running one of them by
    // its own path is not looking outside the case. Asked again after ten minutes, after one when nebula-fx failed ----
    let toolkit = { at: 0, ok: false, paths: new Map(), pending: null };
    const toolkitPaths = () => {
      if (toolkit.at && Date.now() - toolkit.at < (toolkit.ok ? 10 * 60 * 1000 : 60 * 1000)) return Promise.resolve(toolkit.paths);
      toolkit.pending ??= (async () => {
        const paths = new Map();
        let ok = false;
        try {
          const doc = await call("toolkit.doctor", { versions: false }, {}, { timeout: 20 * 1000 });
          if (doc.ok && Array.isArray(doc.result?.tools)) {
            ok = true;
            for (const t of doc.result.tools) {
              if (!t || !(t.found === true || t.status === "ok") || typeof t.path !== "string" || !path.isAbsolute(t.path)) continue;
              const name = String(t.tool ?? path.basename(t.path));
              paths.set(path.resolve(t.path), name);
              try {
                paths.set(await realpath(t.path), name);
              } catch {
                // gone since: its path is enough
              }
            }
          }
        } catch {
          // no toolkit: nothing is exempt
        }
        toolkit = { at: Date.now(), ok, paths, pending: null };
        return paths;
      })();
      return toolkit.pending;
    };

    // ---- writes in derived/: only into the folder of an open artifact the caller's role began (derived_begin), never its
    // record files, never through a link. The case's opencode.jsonc asks for derived/* (and denies the rest); this
    // answers, from nebula's record of the artifact (derived.get). {ok} or {ok: false, path, reason}; null when the
    // write is not in derived/ ----
    const derivedEdit = async (resources, e) => {
      const base = path.resolve(ctx.location?.directory ?? root);
      const derivedDir = path.join(root, "derived");
      const targets = resources.map((r) => path.resolve(base, String(r)));
      if (!targets.length || !targets.every((t) => within(t, derivedDir))) return null;
      const agent = await agentOf(e.sessionID, e.agent);
      const role = roleOf(agent);
      const ask = role && role !== "lead" ? "the lead" : "the examiner";
      const ident = { sessionID: e.sessionID, agent };
      const records = new Map(); // id -> derived.get
      const exists = async (p) => {
        try {
          await lstat(p);
          return true;
        } catch {
          return false;
        }
      };
      for (const t of targets) {
        const rel = path.relative(root, t).split(path.sep).join("/");
        const no = (why) => ({ ok: false, path: rel, reason: why });
        const parts = path.relative(derivedDir, t).split(path.sep);
        const id = /^(D-\d+)-/.exec(parts[0] ?? "")?.[1];
        if (parts.length < 2 || !id)
          return no(`${rel} is not in an artifact's folder: files in derived/ are written into the folder derived_begin opened (derived/D-0001-<kind>/)`);
        if (parts.length === 2 && (parts[1] === "derived.json" || parts[1] === "MANIFEST.sha256")) return no(`${rel} is the artifact's own record: nebula writes it`);
        if (!records.has(id)) records.set(id, await call("derived.get", { id }, ident));
        const doc = records.get(id);
        if (!doc.ok) return no(`nebula could not say whether ${id} is open (${doc.error})`);
        const d = doc.result && typeof doc.result === "object" ? doc.result : {};
        const folder = path.join(derivedDir, parts[0]);
        if (typeof d.path === "string" && d.path && path.resolve(d.path) !== folder) return no(`${parts[0]} is not the folder of ${id}`);
        const status = String(d.status ?? "open");
        if (status !== "open" || d.failed === true)
          return no(
            `${id} is ${d.failed === true ? "failed" : status}: a sealed or failed artifact never changes. A correction goes beside it (derived_annotate); new output goes into a new artifact (derived_begin)`,
          );
        const by = String(d.begun_by ?? "");
        if (!role || by !== role)
          return no(`${id} was begun by ${by || "someone else"}, not by ${role ? `the ${role} role` : "this agent"}: write only into an artifact you began (derived_begin), and ask ${ask} about this one`);
        const session = typeof d.begun_session === "string" ? d.begun_session : "";
        if (session && e.sessionID && session !== e.sessionID) return no(`${id} was begun in another ${role} session: write only into an artifact this session began (derived_begin)`);
        // no link out of the folder: the folder, and the nearest existing folder on the way to the file, are in it
        const realFolder = await realpath(folder).catch(() => "");
        const realDerived = await realpath(derivedDir).catch(() => "");
        if (!realFolder || !realDerived || !within(realFolder, realDerived)) return no(`${parts[0]} is not a folder of the case (a link?)`);
        let up = path.dirname(t);
        while (up !== folder && within(up, folder) && !(await exists(up))) up = path.dirname(up);
        const realUp = await realpath(up).catch(() => "");
        if (!realUp || !within(realUp, realFolder)) return no(`${rel} leads out of the artifact's folder (a link)`);
        if (await exists(t)) {
          const st = await lstat(t);
          if (st.isSymbolicLink()) return no(`${rel} is a link: it is not written through`);
        }
      }
      return { ok: true };
    };

    // ---- large results: kept in .nebula/results/ (0700; files 0600, never overwritten, never through a link) ----
    const resultsDir = path.join(root, ".nebula", "results");
    const ensureResults = async () => {
      for (const d of [path.join(root, ".nebula"), resultsDir]) {
        try {
          if (!(await lstat(d)).isDirectory()) throw new Error(`${scrub(d)} is not a folder of the case (a link?)`);
        } catch (err) {
          if (err?.code !== "ENOENT") throw err;
          await mkdir(d, { mode: 0o700 });
        }
      }
    };
    let resultCount = 0;
    const resultFile = (tool, id, ext) => {
      const stamp = new Date().toISOString().replace(/[-:]/g, "").replace(/\.\d+Z$/, "Z");
      const clean = (v, n) => String(v).replace(/[^A-Za-z0-9_.-]/g, "_").slice(0, n);
      return path.join(resultsDir, `${stamp}-${clean(tool, 60)}-${clean(id || `n${++resultCount}`, 80)}${ext}`);
    };
    const shown = (rel) => rel.split(path.sep).join("/");

    // A result over the limits: the whole of it into the case, its head and where the rest is to the agent. Within the
    // limits it is marked whole, so that opencode never cuts it either (a lower tool_output limit of the user's would
    // save it in opencode's data folder). A tool that cut its result itself (metadata.truncated set) is left alone,
    // except the shell: the whole output opencode's shell keeps in its data folder is copied into the case, and the
    // result names the copy.
    const keepLarge = async (e, tool, ident) => {
      const r = e.result;
      if (e.status !== "completed" || !r || typeof r !== "object" || !Array.isArray(r.content)) return;
      if (tool === "shell") return keepShellOutput(e, r, ident);
      if (r.metadata?.truncated !== undefined) return;
      const text = r.content
        .filter((c) => c?.type === "text" && typeof c.text === "string")
        .map((c) => c.text)
        .join("\n");
      const bytes = Buffer.byteLength(text, "utf8");
      const lines = text ? text.split("\n").length : 0;
      if (bytes <= RESULT_MAX_BYTES && lines <= RESULT_MAX_LINES) {
        e.result = { ...r, metadata: { ...(r.metadata ?? {}), truncated: false } };
        return;
      }
      await ensureResults();
      let json = false;
      if (/^\s*[[{]/.test(text)) {
        try {
          JSON.parse(text);
          json = true;
        } catch {
          // text
        }
      }
      const file = resultFile(tool, e.id, json ? ".json" : ".txt");
      await writeFile(file, text, { mode: 0o600, flag: "wx" });
      const rel = shown(path.relative(root, file));
      const head = preview(text);
      const narrower = tool.startsWith("nebula_") ? "; a narrower call (a filter, an id, last=N) returns less" : "";
      const note =
        `[nebula: this result is ${sizeText(bytes)} in ${lines} lines, more than a tool result carries; shown: lines 1-${head.lines}${head.cut ? `, long lines cut at ${PREVIEW_LINE_CHARS} characters` : ""}. ` +
        `The whole result is kept in the case at ${rel}: read it with the read tool (offset and limit) or search it with grep${narrower}.]`;
      e.result = {
        ...r,
        content: [{ type: "text", text: `${head.text}\n\n${note}` }, ...r.content.filter((c) => c?.type !== "text")],
        metadata: { ...(r.metadata ?? {}), truncated: true, outputPath: file },
      };
      const sha256 = createHash("sha256").update(text).digest("hex");
      record({ kind: "result", tool, path: rel, summary: `kept a ${sizeText(bytes)} result of ${tool} in the case (${rel})`, details: { bytes, lines, sha256 } }, ident);
    };
    const keepShellOutput = async (e, r, ident) => {
      const full = typeof r.output?.fullOutputPath === "string" ? r.output.fullOutputPath : "";
      if (!full || within(path.resolve(full), root)) return;
      let st;
      try {
        st = await stat(full);
      } catch {
        return;
      }
      if (!st.isFile()) return;
      if (st.size > KEEP_MAX_BYTES) {
        const note = `\n[nebula: this output (${sizeText(st.size)}) is too large to keep in the case: run the command again with its output into a file under work/, and read that]`;
        e.result = { ...r, content: r.content.map((c, i) => (i === r.content.length - 1 && c?.type === "text" ? { ...c, text: c.text + note } : c)) };
        return;
      }
      await ensureResults();
      const file = resultFile("shell", e.id, ".out");
      await copyFile(full, file, fsc.COPYFILE_EXCL);
      await chmod(file, 0o600);
      const rel = shown(path.relative(root, file));
      let named = false;
      const swap = (t) => {
        if (!t.includes(full)) return t;
        named = true;
        return t.split(full).join(rel);
      };
      const content = r.content.map((c) => (c?.type === "text" && typeof c.text === "string" ? { ...c, text: swap(c.text) } : c));
      if (!named) content.push({ type: "text", text: `[nebula: the whole output is kept in the case at ${rel}]` });
      const output = { ...r.output, fullOutputPath: file };
      if (typeof output.output === "string") output.output = swap(output.output);
      e.result = { ...r, content, output };
      record(
        { kind: "result", tool: "shell", path: rel, summary: `kept the ${sizeText(st.size)} output of a shell command in the case (${rel})`, details: { bytes: st.size, sha256: await sha256File(file) } },
        ident,
      );
    };

    // opencode's own copies of tool results (its data folder), which a forensic agent does not read: the case keeps
    // its large results itself
    const toolOutputDir = () => path.join(process.env.XDG_DATA_HOME || path.join(os.homedir(), ".local", "share"), "opencode", "tool-output");

    // ---- the methods ----
    let methods = null;
    let unavailable = "";
    try {
      const r = await runFx(["methods"], { env: await callEnv({}), timeout: QUICK_TIMEOUT_MS, cwd: root });
      let list = null;
      try {
        list = JSON.parse(r.stdout);
      } catch {
        // not a list: parseCall says why
      }
      if (Array.isArray(list) && list.length) methods = list;
      else throw new Error(parseCall(r).error);
    } catch (err) {
      const why = err?.message ?? String(err);
      try {
        const list = JSON.parse(await readFile(path.join(root, ".nebula", "opencode", "methods.json"), "utf8"));
        if (Array.isArray(list) && list.length) {
          methods = list;
          warn(`\`${fxProgram()} methods\` failed (${why}); using the kit's copy of the method list`);
        }
      } catch {
        // said below
      }
      if (!methods) unavailable = `nebula-fx (${fxProgram()}) did not list its methods: ${why}`;
    }

    const schemaFor = (m) => {
      const s = m?.schema && typeof m.schema === "object" ? JSON.parse(JSON.stringify(m.schema)) : {};
      s.type = "object";
      if (s.properties && typeof s.properties === "object") delete s.properties.case; // the case is this folder
      else s.properties = {};
      if (Array.isArray(s.required)) s.required = s.required.filter((k) => k !== "case");
      return s;
    };

    const toolFor = (m) => {
      const method = String(m.name);
      const kind = String(m.kind ?? "read");
      const note =
        kind === "active"
          ? " Active: the examiner approves each call (it reaches a live target), and it needs the authorization in force."
          : kind === "write"
            ? " Records in the case."
            : "";
      return {
        name: method.replace(/\./g, "_"),
        description: `${m.summary ?? method}${note}`,
        input: schemaFor(m),
        options: { namespace: "nebula", codemode: false },
        execute: async (input, context) => {
          const params = input && typeof input === "object" ? { ...input } : {};
          delete params.case;
          await sessionCheck(context?.sessionID, context?.agent);
          const source = { type: "tool", messageID: context?.messageID, id: context?.id };
          const base = { sessionID: context?.sessionID, agent: context?.agent, source };
          if (kind === "active") {
            const resource = activeResource(method, params);
            await ctx.permission.assert({ ...base, action: "nebula_active", resources: [resource], save: [`${method}:*`] });
          }
          let approval = "";
          const widening = authorityChange(method, params);
          if (widening.length) {
            const resource = `${method}:${widening.join(" ")}`.slice(0, 600);
            // "always" covers only this same change, never later ones
            await ctx.permission.assert({ ...base, action: "nebula_authority", resources: [resource], save: [resource] });
            approval = `opencode nebula_authority ${resource}`;
          }
          const ident = { sessionID: context?.sessionID, agent: context?.agent, messageID: context?.messageID, callID: context?.id, approval };
          const doc = await call(method, params, ident, { signal: context?.signal, timeout: CALL_TIMEOUT_MS });
          if (!doc.ok) throw new Error(String(doc.error ?? "nebula-fx failed"));
          if (kind !== "read") afterChange();
          const result = doc.result;
          return { content: [{ type: "text", text: typeof result === "string" ? result : JSON.stringify(result ?? null, null, 2) }] };
        },
      };
    };

    const ownTools = new Set(); // the ids of the tools added below (nebula_<method>)
    try {
      await ctx.tool.transform((editor) => {
        editor.namespace({ name: "nebula", description: "nebula's forensic case tools: every call is recorded in the case's custody log" });
        if (!methods) {
          ownTools.add("nebula_unavailable");
          editor.add({
            name: "unavailable",
            description: "nebula's case tools could not be loaded in this session. Call this to see why.",
            input: { type: "object", properties: {} },
            options: { namespace: "nebula", codemode: false },
            execute: async () => ({
              content: [
                {
                  type: "text",
                  text: `nebula's case tools are not available: ${unavailable}. Tell the examiner; do not work around it from the shell (nebula-fx is not run from there in a case).`,
                },
              ],
            }),
          });
          return;
        }
        for (const m of methods) {
          if (!m?.name || HIDDEN.has(m.name)) continue;
          const tool = toolFor(m);
          ownTools.add(`nebula_${tool.name}`);
          editor.add(tool);
        }
      });
    } catch (err) {
      warn(`registering nebula's tools failed: ${err?.message ?? err}`);
    }
    if (unavailable) warn(`${unavailable}: only nebula_unavailable is registered`);

    // ---- inside the case: nebula's tools and opencode's own native tools, and no MCP server ----
    // The case's opencode.jsonc denies MCP servers and other plugins by policy; a policy in a broader configuration
    // (the user's, the system's, an organization's) outranks it. These transforms replay after every change (an MCP
    // catalog refresh included), so what such a policy lets in is still taken out here. `execute` goes too: through
    // Code Mode it reaches every tool registered for it, whoever registered it.
    const keptOut = new Set(); // MCP servers configured for the case folder (not disabled) that this plugin removed
    const keepTool = (t) => {
      const id = String(t?.id ?? "");
      if (!id || ownTools.has(id)) return true;
      if (id === "execute") return false;
      return !t?.options?.namespace; // opencode's native tools (read, grep, shell, edit, ...) have none
    };
    try {
      await ctx.tool.transform((editor) => {
        for (const t of editor.list()) if (!keepTool(t)) editor.remove(t.id);
      });
    } catch (err) {
      warn(`removing tools that are not the case's failed: ${err?.message ?? err}`);
    }
    try {
      await ctx.mcp.transform((editor) => {
        for (const [name, server] of editor.list()) {
          editor.remove(name);
          if (!server?.disabled) keptOut.add(String(name));
        }
      });
    } catch (err) {
      warn(`removing MCP servers from the case failed: ${err?.message ?? err}`);
    }

    // What opencode runs in the case besides nebula and its own built-ins, recorded once per start (kind isolation):
    // plugins still loaded (their hooks run; their namespaced tools were removed above) and MCP servers still in play, by
    // name, and how many configured servers were kept out, by count only: their names are the user's own setup, not
    // the case's. (Removed by the transform above, a server a broader policy allowed cannot be told from one the
    // policies kept out: neither starts, and opencode lists neither.) team.status and team.context read the latest
    // record.
    const listOf = (r) => (Array.isArray(r) ? r : Array.isArray(r?.data) ? r.data : []);
    let isolation = null;
    const checkIsolation = (ident) =>
      (isolation ??= (async () => {
        const plugins = [];
        try {
          for (const p of listOf(await ctx.plugin.list())) {
            const id = String(p?.id ?? "");
            if (!id || id === "nebula" || p?.source?.type === "builtin" || String(p?.state?.status ?? "active") !== "active") continue;
            plugins.push(id);
          }
        } catch {
          // no plugin list: nothing to say about plugins
        }
        let connected = [];
        try {
          // Mcp.Server {name, status: {status}}: connected, pending and needs_auth are in play; disabled and failed are not
          connected = listOf(await ctx.mcp.list())
            .filter((s) => !["disabled", "failed"].includes(String(s?.status?.status ?? s?.status ?? "")))
            .map((s) => String(s?.name ?? ""))
            .filter(Boolean);
        } catch {
          // no server list
        }
        // the servers configured for the case folder (the user's global ones too): the policies keep them from starting,
        // and the transform above takes them out of the list as well, so they are counted, not warned about
        const said = [];
        if (plugins.length)
          said.push(`plugins ${plugins.join(", ")} are loaded although the case's opencode.jsonc denies them (a policy in a broader configuration allows them): their hooks run in the case`);
        if (connected.length) said.push(`MCP servers ${connected.join(", ")} are connected in the case although its opencode.jsonc denies them`);
        if (said.length) warn(`${said.join("; ")}. team.status shows this to the examiner.`);
        await record(
          {
            kind: "isolation",
            summary: said.length ? said.join("; ") : "opencode in the case: no MCP server and no plugin besides nebula's",
            details: { plugins, mcp_connected: connected, mcp_kept_out: keptOut.size, opencode: ctx?.app?.version, process: PROCESS },
          },
          ident,
        );
      })().catch((err) => warn(`checking what runs in the case failed: ${err?.message ?? err}`)));

    // ---- the case context in the system prompt (instruction entry "nebula-case") ----
    const entries = new Map(); // sessionID -> {role, text}
    let caseStamp = "";
    const stampOf = async () => {
      const parts = [];
      for (const f of ["scope.json", "case.json"]) {
        try {
          const st = await stat(path.join(root, f));
          parts.push(`${st.mtimeMs}:${st.size}`);
        } catch {
          parts.push("-");
        }
      }
      return parts.join("|");
    };
    const putContext = async (sessionID, agentHint) => {
      const agent = await agentOf(sessionID, agentHint);
      const role = roleOf(agent);
      await checkIsolation({ sessionID, agent }); // recorded first, so the context below can say it
      await sessionCheck(sessionID, agent);
      const doc = await call("team.context", role ? { role } : {}, { sessionID, agent });
      let text;
      if (doc.ok) text = typeof doc.result === "string" ? doc.result : String(doc.result?.text ?? JSON.stringify(doc.result));
      else
        text =
          `nebula could not give this case's context (${doc.error}). The case folder is ${root}. Work only through the ` +
          "nebula_* tools, act only on the targets in scope.json, never edit evidence/, derived/ or the case's state files, " +
          "and ask the examiner when unsure.";
      caseStamp = await stampOf();
      const prev = entries.get(sessionID);
      if (prev && prev.text === text && prev.role === role) return;
      entries.set(sessionID, { role, text });
      await ctx.session.instructions.entry.put({ sessionID, key: "nebula-case", value: text });
    };
    const refreshing = new Set();
    const refresh = (sessionID, agentHint) => {
      if (refreshing.has(sessionID)) return;
      refreshing.add(sessionID);
      putContext(sessionID, agentHint)
        .catch((err) => warn(`refreshing the case context failed: ${err?.message ?? err}`))
        .finally(() => refreshing.delete(sessionID));
    };
    // after a recorded change: a scope or authorization change reaches every session's context at its next step
    const afterChange = () => {
      stampOf()
        .then((s) => {
          if (s !== caseStamp) for (const sid of entries.keys()) refresh(sid);
        })
        .catch(() => {});
    };

    const hook = async (what, register) => {
      try {
        await register();
      } catch (err) {
        warn(`the ${what} hook could not be registered: ${err?.message ?? err}`);
      }
    };

    await hook("prompt", () =>
      ctx.session.hook("prompt", async (e) => {
        try {
          await putContext(e.sessionID);
        } catch (err) {
          warn(`putting the case context failed: ${err?.message ?? err}`);
        }
      }),
    );

    // every model call: the system prompt without instruction files above the case folder (and, for a forensic agent,
    // without what is not the case's: Code Mode's catalog, MCP servers' instructions, other plugins' context), and the
    // context of the agent that actually runs (a session opened without an agent name runs the default one)
    const filterSystem = (e) => {
      if (!Array.isArray(e?.system)) return;
      for (const part of e.system) stripOutsideInstructions(part, root);
      if (roleOf(e.agent || agents.get(e.sessionID) || defaultAgent)) stripForeign(e.system);
    };
    await hook("context", () =>
      ctx.session.hook("context", (e) => {
        try {
          filterSystem(e);
          if (e?.sessionID && e.agent) {
            agents.set(e.sessionID, e.agent);
            const had = entries.get(e.sessionID);
            if (had && had.role !== roleOf(e.agent)) refresh(e.sessionID, e.agent);
          }
        } catch (err) {
          warn(`the context hook failed: ${err?.message ?? err}`);
        }
      }),
    );
    await hook("compaction", () =>
      ctx.session.hook("compaction", (e) => {
        try {
          filterSystem(e);
        } catch {
          // compaction goes on
        }
      }),
    );

    // ---- before a tool runs: a shell call's command and folder (the permission check below gets the command cut into
    // pieces, without its folder), and Code Mode refused to forensic agents (the transform above already removed
    // `execute`; this holds if it comes back) ----
    const shellCalls = new Map(); // shell tool call id -> {command, workdir}
    await hook("execute.before", () =>
      ctx.tool.hook("execute.before", async (e) => {
        const tool = String(e?.tool ?? "");
        if (tool === "shell") {
          try {
            if (e.id && typeof e.input?.command === "string") {
              shellCalls.set(e.id, { command: e.input.command, workdir: typeof e.input.workdir === "string" ? e.input.workdir : "" });
              if (shellCalls.size > 256) shellCalls.delete(shellCalls.keys().next().value);
            }
          } catch {
            // the check then takes the pieces, in the session's folder
          }
          return;
        }
        if (tool !== "execute" && e?.codemode !== true) return;
        let agent = "";
        try {
          agent = await agentOf(e.sessionID, e.agent);
        } catch {
          agent = String(e.agent ?? "");
        }
        if (!roleOf(agent)) return;
        const reason =
          tool === "execute"
            ? "execute (Code Mode) is not used in this case: it reaches tools that are not the case's. Call nebula's tools and opencode's own (read, grep, shell, edit) directly"
            : `${tool} is not called through Code Mode in this case: only nebula's tools and opencode's own are the case's`;
        record({ kind: "blocked", tool, reason, summary: `blocked ${tool}` }, { sessionID: e.sessionID, agent, messageID: e.messageID, callID: e.id });
        throw new Error(`Blocked by the case: ${reason}.`);
      }),
    );

    // ---- permission checks: fetches of in-scope hosts; nebula-fx, tools aimed at the target, and looking outside
    // the case from the shell; writes in derived/; reading opencode's own copies of tool results ----
    await hook("evaluate", () =>
      ctx.permission.hook("evaluate", async (e) => {
        try {
          if (!e || e.effect === "deny") return;
          const resources = Array.isArray(e.resources) ? e.resources.map(String) : [];
          let blocked = null;
          if (e.action === "webfetch") {
            const hosts = await scopeHosts();
            const url = resources[0] ?? e.metadata?.url ?? "";
            if (mentionsScopeHost(url, hosts))
              blocked = {
                tool: "webfetch",
                url,
                reason: `${url} is in the case's scope: fetch it with nebula_web_acquire url=${url}, which keeps the response as evidence and records the step`,
              };
          } else if (e.action === "shell") {
            // the whole command as the agent wrote it (opencode checks it in pieces: a; b | c), as the shell reads it
            const sent = shellCalls.get(e.source?.id);
            const command = sent?.command ?? resources.join("\n");
            const list = commandsOf(command);
            let reason = screenShell(list, await scopeHosts());
            if (!reason) {
              const here = ctx.location?.directory ?? root;
              const cwd = path.resolve(here, sent?.workdir || ".");
              const tools = await toolkitPaths();
              const found = screenPaths(list, { root, cwd, home: os.homedir(), tmp: path.join(os.tmpdir(), "opencode"), tools });
              if (found) reason = outsideReason(found, roleOf(await agentOf(e.sessionID, e.agent)), tools);
            }
            if (reason) blocked = { tool: "shell", command, reason };
          } else if (e.action === "edit" && e.effect === "ask") {
            const verdict = await derivedEdit(resources, e);
            if (verdict?.ok) e.effect = "allow";
            else if (verdict) blocked = { tool: "edit", path: verdict.path, reason: verdict.reason };
          } else if (e.action === "external_directory") {
            const own = toolOutputDir();
            const hit = resources.find((r) => within(path.resolve(r.replace(/[\\/]\*$/, "")), own));
            if (hit)
              blocked = {
                tool: "external_directory",
                path: hit,
                reason: `${hit} is opencode's own copy of tool results, outside the case: a large result is kept in the case under .nebula/results/ (the tool result says where); read it there`,
              };
          }
          if (!blocked) return;
          e.effect = "deny";
          e.message = scrub(`Blocked by the case: ${blocked.reason}.`);
          record(
            {
              kind: "blocked",
              tool: blocked.tool,
              url: blocked.url,
              command: blocked.command,
              path: blocked.path,
              reason: blocked.reason,
              summary: `blocked ${blocked.tool}`,
            },
            { sessionID: e.sessionID, agent: e.agent, messageID: e.source?.messageID, callID: e.source?.id },
          );
        } catch (err) {
          warn(`the permission check failed: ${err?.message ?? err}`);
        }
      }),
    );

    // ---- the agent's own shell: no identity variables ----
    await hook("shell", () =>
      ctx.shell.hook("create.before", (e) => {
        try {
          if (e?.env && typeof e.env === "object") for (const k of SHELL_SCRUB) delete e.env[k];
        } catch {
          // the command runs all the same
        }
      }),
    );

    // ---- after a tool ran: a large result stays in the case, and what the agent did with opencode's own tools goes
    // into custody ----
    const permissionError = (err) => /Permission|permission\./.test(JSON.stringify(err ?? ""));
    await hook("execute.after", () =>
      ctx.tool.hook("execute.after", async (e) => {
        const tool = String(e?.tool ?? "");
        const ident = { sessionID: e?.sessionID, agent: e?.agent, messageID: e?.messageID, callID: e?.id };
        try {
          if (tool) await keepLarge(e, tool, ident);
        } catch (err) {
          warn(`keeping a large ${tool} result in the case failed: ${err?.message ?? err}`);
        }
        try {
          if (!tool || tool.startsWith("nebula_")) return; // nebula's tools record themselves
          if (e.status !== "completed" && permissionError(e.error)) return; // never ran: blocked or refused
          const input = e.input && typeof e.input === "object" ? e.input : {};
          const failed = e.status && e.status !== "completed" ? `failed: ${JSON.stringify(e.error ?? "").slice(0, 300)}` : "";
          if (tool === "shell") {
            const exit = e.result?.metadata?.exit ?? e.result?.output?.exitCode;
            const cwd = path.resolve(ctx.location?.directory ?? root, String(input.workdir || "."));
            record({ kind: "shell", command: input.command, exit: typeof exit === "number" ? exit : undefined, cwd, summary: failed || input.description }, ident);
          } else if (tool === "webfetch") record({ kind: "fetch", url: input.url, summary: failed }, ident);
          else if (tool === "websearch") record({ kind: "search", query: input.query, summary: failed }, ident);
          else if (tool === "edit" || tool === "write") record({ kind: tool, path: input.path, summary: failed }, ident);
          else if (tool === "subagent")
            record({ kind: "subagent", agent: input.agent, child_session: e.result?.output?.sessionID, summary: failed || input.description }, ident);
        } catch (err) {
          warn(`recording a ${e?.tool} step failed: ${err?.message ?? err}`);
        }
      }),
    );

    // ---- events: approvals, subagent sessions, the agent of each session, scope changes ----
    const ac = new AbortController();
    const asked = new Map(); // permission request id -> the request
    (async () => {
      const stream = ctx.event.subscribe({
        types: ["permission.asked", "permission.replied", "session.created", "session.step.started"],
        signal: ac.signal,
      });
      for await (const ev of stream) {
        try {
          const d = ev?.data ?? {};
          if (ev.type === "permission.asked") {
            if (RECORDED_ASKS(String(d.action ?? ""))) asked.set(d.id, d);
          } else if (ev.type === "permission.replied") {
            const req = asked.get(d.requestID);
            if (!req) continue;
            asked.delete(d.requestID);
            const reply = String(d.reply ?? "");
            const what = `${req.action} ${(req.resources ?? []).join(", ")}`.trim();
            record(
              { kind: "approval", action: what, reply, tool: req.action, summary: `the examiner answered ${reply} to ${what}` },
              { sessionID: req.sessionID ?? d.sessionID, messageID: req.source?.messageID, callID: req.source?.id },
            );
          } else if (ev.type === "session.created") {
            if (d.agent) agents.set(d.sessionID, d.agent);
            if (!d.parentID) continue;
            // recorded with the new session's own identity (its role, session, parent): the ids land in custody's
            // "via", which nebula never masks, unlike parameters that look like tokens
            record(
              { kind: "session", child_session: d.sessionID, agent: d.agent, summary: `subagent session started from ${d.parentID}` },
              { sessionID: d.sessionID, parentID: d.parentID, agent: d.agent },
            );
          } else if (ev.type === "session.step.started") {
            if (d.sessionID && d.agent) agents.set(d.sessionID, d.agent);
            sessionCheck(d.sessionID, d.agent);
            if (entries.has(d.sessionID) && (await stampOf()) !== caseStamp) refresh(d.sessionID, d.agent);
          }
        } catch (err) {
          warn(`handling ${ev?.type} failed: ${err?.message ?? err}`);
        }
      }
    })().catch((err) => {
      if (!ac.signal.aborted) warn(`the event stream stopped: ${err?.message ?? err}`);
    });

    // teardown: the event stream stops; the custody records already queued are still written, and the promise returned
    // says when (a nebula-fx call is a process working in the case folder, which Windows does not let anyone remove)
    return () => {
      ac.abort();
      return chain.then(() => {});
    };
  },
};
