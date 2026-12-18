"""nebula_capture: a mitmproxy addon that decides what a nebula case's proxy may see, and records it.

`nebula fx proxy.start` copies this file into the capture's derived folder (so the exact addon that recorded a
capture stays part of its record), writes nebula-capture.json next to it and runs

    mitmdump ... -s nebula_capture.py --set nebula_config=nebula-capture.json

in that folder. The scope is decided here, by where traffic really goes, never by a name the client chooses alone:

- TLS is decrypted only when the address the client asked the proxy to connect to (the CONNECT target) is one of
  the capture's hosts, the name the client sent in its TLS hello (SNI) is one of them or absent, and the server's
  certificate names a host of the scope. The certificate is read before the client's handshake is answered (the
  server's TLS comes first), so a server that is someone else is never decrypted: the client's handshake fails.
  Any other TLS passes through untouched.
- A request is recorded only when the host mitmproxy sends it to is one of the capture's hosts. The Host header and
  the SNI never decide; when they name another host than the destination, the flow says so ("mismatch"). A decrypted
  request for a host outside the scope is not forwarded at all. Plain HTTP to a host outside the scope is forwarded
  untouched and not recorded.
- Every connection or request that is not recorded leaves one line in unrecorded.jsonl: when, the destination, the
  names the client gave (CONNECT target, SNI, Host header), the method, why and what was done. Never a path, a
  header value or a body.

The case's scope.json and case.json are read again every few seconds while the capture runs. A host removed from the
scope stops being intercepted and recorded; once the authorization has ended (or is no longer recorded, or the case
is closed) nothing is decrypted, recorded or forwarded any more. Each change is kept in capture.json
("scope_events", with its time). The capture only narrows while it runs: hosts added to the scope, or a later end of
the authorization, take effect at the next proxy.start.

In mode "observe" (proxy.start mode=observe, for a scope with no hosts yet) nothing is decrypted, recorded or
forwarded: every connection the client asks for is refused before a server is contacted, and unrecorded.jsonl lists
which hosts it tried to reach (CONNECT target, SNI, Host header).

For each recorded flow (a response, an error, or the end of a WebSocket) it appends one JSON line to flows.jsonl and
the flow to flows.mitm (mitmproxy's own format), both flushed at once so a crash or a kill loses at most the flow in
progress, and stores each request and response body once under bodies/<sha256>. capture.json says which addon and
mitmproxy recorded, with which options and hosts, from when to when, and is refreshed while the capture runs.

It never changes a request or a response it lets through, and a failure to describe a flow is recorded as such
instead of disturbing the proxy. Requires mitmproxy 10 or later.
"""

from __future__ import annotations

import datetime
import hashlib
import ipaddress
import json
import logging
import os
import re
import threading
import time

from mitmproxy import ctx, http

try:
    from mitmproxy import io as mitmio
except ImportError:  # pragma: no cover - every mitmproxy this addon supports has it
    mitmio = None

ADDON_VERSION = "2"
LOG = logging.getLogger("nebula_capture")
# how often the case's scope is read again while the capture runs, in seconds
LIVE_EVERY = 2.0
# capture.json is rewritten this often while mitmdump runs, traffic or not ("heartbeat"): nebula tells a mitmdump that
# still runs from one that ended without saying so (killed, its pane closed)
HEARTBEAT_EVERY = 2.0
# destinations counted one by one in capture.json; the rest only in the total
MAX_COUNTED = 1000
# certificate names kept in a line of unrecorded.jsonl
MAX_NAMES = 20


def _iso(ts):
    if not ts:
        return None
    return datetime.datetime.fromtimestamp(ts, tz=datetime.timezone.utc).isoformat(timespec="milliseconds").replace("+00:00", "Z")


def _address(addr):
    if not addr:
        return None
    try:
        host, port = addr[0], addr[1]
    except (IndexError, TypeError):
        return str(addr)
    return _hostport(str(host), port)


def _hostport(host, port):
    if host is None:
        return None
    host = str(host)
    shown = f"[{host}]" if ":" in host and not host.startswith("[") else host
    return f"{shown}:{port}" if port else shown


def _text(value):
    if value is None:
        return None
    if isinstance(value, bytes):
        return value.decode("utf-8", "replace")
    return str(value)


def _name(pairs):
    try:
        return ", ".join(f"{k}={v}" for k, v in pairs)
    except (TypeError, ValueError):
        return None


# --- hosts, as nebula's scope compares them (src/forensics/case.cpp: hostMatches, hostInScope)


def _ip(host):
    try:
        return ipaddress.ip_address(host)
    except ValueError:
        return None


def normal_host(value):
    """A host as the scope stores one: lowercase, no brackets or trailing dot, IDN in its xn-- form, an address in its
    one normal form. "" when there is none."""
    if value is None:
        return ""
    if isinstance(value, bytes):
        value = value.decode("ascii", "replace")
    h = str(value).strip().lower()
    if h.startswith("[") and h.endswith("]"):
        h = h[1:-1]
    h = h.rstrip(".")
    if not h:
        return ""
    ip = _ip(h)
    if ip is not None:
        return str(ip)
    if not h.isascii():
        try:
            h = h.encode("idna").decode("ascii")
        except UnicodeError:
            return ""
    if any(c.isspace() or c in "/\\@%?#" for c in h):
        return ""
    return h


def host_part(authority):
    """The host of "host", "host:port" or "[v6]:port"."""
    if not authority:
        return ""
    a = str(authority).strip()
    if a.startswith("["):
        return normal_host(a[1 : a.find("]")] if "]" in a else a)
    if a.count(":") == 1:
        a = a.split(":", 1)[0]
    return normal_host(a)


def scope_pattern(value):
    """A host pattern of scope.json in the form it is compared in: a CIDR range, *.name, or a host."""
    p = str(value or "").strip().lower()
    if not p:
        return ""
    if "/" in p:
        try:
            ipaddress.ip_network(p, strict=False)
        except ValueError:
            return ""
        return p
    if p.startswith("*."):
        inner = normal_host(p[2:])
        return "*." + inner if inner and _ip(inner) is None else ""
    return normal_host(p)


def host_matches(host, pattern):
    """case.cpp hostMatches: host equals the pattern, is inside its range, or is a name under its wildcard."""
    if not host or not pattern:
        return False
    if host == pattern:
        return True
    a = _ip(host)
    if "/" in pattern:
        try:
            net = ipaddress.ip_network(pattern, strict=False)
        except ValueError:
            return False
        return a is not None and a.version == net.version and a in net
    if pattern.startswith("*."):
        # a wildcard covers names at any depth below it, never addresses
        return a is None and host.endswith(pattern[1:]) and len(host) > len(pattern) - 1
    p = _ip(pattern)
    return a is not None and p is not None and a == p


def scope_covers(patterns, h):
    """case.cpp hostInScope for a host or a pattern of the capture against the scope's patterns."""
    if not h:
        return False
    if h in patterns:
        return True
    if "/" in h:
        try:
            net = ipaddress.ip_network(h, strict=False)
        except ValueError:
            return False
        for p in patterns:
            if "/" not in p:
                continue
            try:
                s = ipaddress.ip_network(p, strict=False)
            except ValueError:
                continue
            if net.version == s.version and net.subnet_of(s):
                return True
        return False
    if h.startswith("*."):
        inner = h[2:]
        return any(p.startswith("*.") and (inner == p[2:] or inner.endswith(p[1:])) for p in patterns)
    return any(host_matches(h, p) for p in patterns)


def in_hosts(host, hosts):
    return any(host_matches(host, p) for p in hosts)


def cert_covers(name, host):
    """Does a certificate name (a DNS name, maybe *.domain) cover host? RFC 6125: a wildcard stands for one label."""
    n = normal_host(name[2:]) if name.startswith("*.") else normal_host(name)
    if not n or not host:
        return False
    if not name.startswith("*."):
        return n == host
    return _ip(host) is None and "." in host and host.split(".", 1)[1] == n


def cert_names(cert):
    """(DNS names, IP addresses) a certificate is for: its subjectAltName, else its common name."""
    dns, ips = [], []
    c = None
    to_crypto = getattr(cert, "to_cryptography", None)
    if callable(to_crypto):
        try:
            c = to_crypto()
        except Exception:  # noqa: BLE001
            c = None
    if c is None:
        c = getattr(cert, "_cert", None)
    if c is not None:
        try:
            from cryptography import x509

            try:
                san = c.extensions.get_extension_for_class(x509.SubjectAlternativeName).value
                dns = [str(n) for n in san.get_values_for_type(x509.DNSName)]
                ips = [str(i) for i in san.get_values_for_type(x509.IPAddress)]
            except x509.ExtensionNotFound:
                pass
            if not dns and not ips:
                dns = [str(a.value) for a in c.subject.get_attributes_for_oid(x509.NameOID.COMMON_NAME)]
            return dns, ips
        except Exception:  # noqa: BLE001 - fall back on what mitmproxy's Cert offers
            dns, ips = [], []
    for n in getattr(cert, "altnames", None) or []:
        value = getattr(n, "value", n)
        (ips if _ip(str(value)) is not None else dns).append(str(value))
    if not dns and not ips and getattr(cert, "cn", None):
        dns = [str(cert.cn)]
    return dns, ips


_DATE = re.compile(r"\d{4}-\d{2}-\d{2}")
_DATETIME = re.compile(r"(\d{4}-\d{2}-\d{2})[T ](\d{2}:\d{2})(?::(\d{2})(?:\.(\d{1,3}))?)?(Z|[+-]\d{2}:?\d{2})")


def auth_end(text):
    """When an authorization whose "expires" is text ends (case.cpp authTime): a date is the whole day in this
    machine's time zone, a date and time carries its offset. A UTC timestamp, None for no end; ValueError when it
    cannot be read."""
    s = str(text or "").strip()
    if not s:
        return None
    if _DATE.fullmatch(s):
        day = datetime.date.fromisoformat(s)
        return datetime.datetime.combine(day, datetime.time(23, 59, 59, 999000)).astimezone().timestamp()
    m = _DATETIME.fullmatch(s)
    if not m:
        raise ValueError("not a date or a date and time with its offset: " + s)
    offset = m.group(5)
    if offset == "Z":
        offset = "+00:00"
    elif ":" not in offset:
        offset = offset[:3] + ":" + offset[3:]
    seconds = m.group(3) or "00"
    fraction = (m.group(4) or "0").ljust(6, "0")
    return datetime.datetime.fromisoformat(f"{m.group(1)}T{m.group(2)}:{seconds}.{fraction}{offset}").timestamp()


class NebulaCapture:
    def __init__(self):
        self.lock = threading.Lock()
        self.dir = ""
        self.mode = "scope"
        self.hosts = []  # what proxy.start was told to intercept: scope patterns as the scope check read them
        self.scope_file = ""
        self.case_file = ""
        self.expires_at = None  # when the authorization ended as proxy.start read it, a UTC timestamp
        self.config_error = None
        self.out = None  # flows.jsonl
        self.unrec = None  # unrecorded.jsonl
        self.mitm = None  # flows.mitm
        self.writer = None
        self.flows = 0
        self.unrecorded = 0
        self.not_recorded = {}  # destination -> lines in unrecorded.jsonl
        self.stored = set()
        self.started = None
        self.live = {"hosts": [], "problem": "not configured yet"}
        self.live_at = 0.0
        self.events = []  # changes of the scope seen while running, with their time
        self.tunnels = {}  # client connection id -> CONNECT target "host:port"
        self.wanted = {}  # client connection id -> the in-scope name a decrypted connection is for
        self.meta_at = 0.0
        self.beat = None

    def load(self, loader):
        loader.add_option("nebula_dir", str, ".", "Folder of the case's derived artifact that receives the capture.")
        loader.add_option(
            "nebula_config", str, "", "nebula-capture.json in nebula_dir: mode, hosts, the case's scope and case files, end of the authorization."
        )
        loader.add_option("nebula_max_body", int, 64 * 1024 * 1024, "Bodies larger than this many bytes are hashed but not stored.")

    def configure(self, updated):
        if "nebula_dir" not in updated and "nebula_config" not in updated:
            return
        with self.lock:
            self._close()
            if not ctx.options.nebula_dir:
                return
            self.dir = os.path.abspath(os.path.expanduser(ctx.options.nebula_dir))
            self._read_config()
            os.makedirs(os.path.join(self.dir, "bodies"), exist_ok=True)
            self.out = open(os.path.join(self.dir, "flows.jsonl"), "a", encoding="utf-8")
            self.unrec = open(os.path.join(self.dir, "unrecorded.jsonl"), "a", encoding="utf-8")
            if mitmio is not None:
                self.mitm = open(os.path.join(self.dir, "flows.mitm"), "ab")
                self.writer = mitmio.FlowWriter(self.mitm)
            self.started = time.time()
        self.live_at = 0.0
        self._live()
        with self.lock:
            self._write_meta(stopped=None)
        if self.config_error:
            LOG.warning("nebula: %s: nothing is intercepted, recorded or forwarded", self.config_error)
        elif self.mode == "observe":
            LOG.info("nebula: observe mode: nothing is decrypted, recorded or forwarded; attempted hosts go to unrecorded.jsonl")
        else:
            LOG.info("nebula: intercepting and recording only %s", ", ".join(self.hosts) or "nothing")

    def _read_config(self):
        self.mode, self.hosts, self.scope_file, self.case_file, self.expires_at = "scope", [], "", "", None
        self.config_error = None
        name = ctx.options.nebula_config
        if not name:
            self.config_error = "no nebula_config given"
            return
        path = name if os.path.isabs(name) else os.path.join(self.dir, name)
        try:
            with open(path, encoding="utf-8") as f:
                conf = json.load(f)
            if not isinstance(conf, dict):
                raise ValueError("not a JSON object")
            mode = conf.get("mode", "scope")
            if mode not in ("scope", "observe"):
                raise ValueError("unknown mode " + repr(mode))
            hosts = [scope_pattern(h) for h in conf.get("hosts", []) if isinstance(h, str)]
            self.hosts = [h for h in hosts if h] if mode == "scope" else []
            self.mode = mode
            self.scope_file = str(conf.get("scope_file") or "")
            self.case_file = str(conf.get("case_file") or "")
            expires = str(conf.get("expires_at") or "")
            self.expires_at = auth_end(expires) if expires else None
            if not self.scope_file:
                raise ValueError("no scope_file")
        except (OSError, ValueError) as e:
            self.config_error = f"the capture's configuration {name} cannot be used ({e})"
            self.mode, self.hosts = "scope", []

    # --- the scope as it is now

    @staticmethod
    def _read_json(path):
        with open(path, encoding="utf-8") as f:
            return json.load(f)

    def _live(self):
        """The hosts that may be intercepted now and why nothing may be ("problem"), read again every LIVE_EVERY s."""
        now = time.time()
        if self.live_at and now - self.live_at < LIVE_EVERY:
            return self.live
        self.live_at = now
        problem = self.config_error
        hosts = []
        if problem is None:
            try:
                scope = self._read_json(self.scope_file)
                if not isinstance(scope, dict):
                    raise ValueError("not a JSON object")
            except (OSError, ValueError) as e:
                problem = f"the case's scope cannot be read ({type(e).__name__})"
            else:
                targets = scope.get("targets") if isinstance(scope.get("targets"), dict) else {}
                listed = [scope_pattern(h) for h in targets.get("hosts", []) if isinstance(h, str)]
                listed = [p for p in listed if p]
                hosts = [h for h in self.hosts if scope_covers(listed, h)]
                auth = scope.get("authorization") if isinstance(scope.get("authorization"), dict) else {}
                # nebula itself judges whether an authorization is complete (proxy.start refused without one); here
                # only its removal and its end count, so a change in how it is written can never widen anything
                if not any(str(v).strip() for v in auth.values() if v is not None):
                    problem = "the case's scope no longer records an authorization"
                else:
                    try:
                        end = auth_end(auth.get("expires"))
                    except ValueError:
                        end, problem = None, "the end of the authorization in the case's scope cannot be read"
                    ends = [t for t in (end, self.expires_at) if t is not None]
                    if problem is None and ends and now > min(ends):
                        problem = "the authorization ended at " + _iso(min(ends))
            if problem is None and self.case_file:
                try:
                    case = self._read_json(self.case_file)
                except (OSError, ValueError) as e:
                    problem = f"the case's case.json cannot be read ({type(e).__name__})"
                else:
                    if isinstance(case, dict) and case.get("status") == "closed":
                        problem = "the case is closed"
        if problem is not None:
            hosts = []
        before = self.live
        self.live = {"hosts": hosts, "problem": problem}
        self._note_change(before, self.live, now)
        return self.live

    def _note_change(self, before, now_state, now):
        first = not self.events and before.get("problem") == "not configured yet"
        old_hosts = self.hosts if first else before["hosts"]
        old_problem = None if first else before["problem"]
        changes = []
        left = [h for h in old_hosts if h not in now_state["hosts"]]
        back = [h for h in now_state["hosts"] if h not in old_hosts]
        if now_state["problem"] != old_problem:
            if now_state["problem"]:
                changes.append({"event": "stopped", "reason": now_state["problem"]})
            else:
                changes.append({"event": "resumed", "hosts": now_state["hosts"]})
        elif left:
            changes.append({"event": "hosts_left_scope", "hosts": left})
        elif back:
            changes.append({"event": "hosts_back_in_scope", "hosts": back})
        if self.mode == "observe" and not now_state["problem"]:
            changes = [c for c in changes if c["event"] not in ("hosts_left_scope", "hosts_back_in_scope")]
        for c in changes:
            c["time"] = _iso(now)
            self.events.append(c)
            if c["event"] == "stopped":
                LOG.warning("nebula: %s: from now on nothing is decrypted, recorded or forwarded", c["reason"])
            elif c["event"] == "hosts_left_scope":
                LOG.warning("nebula: no longer in the case's scope, no longer intercepted or recorded: %s", ", ".join(c["hosts"]))
            else:
                LOG.info("nebula: %s", c["event"])
        if changes and self.dir:
            with self.lock:
                self._write_meta(stopped=None)

    # --- hooks: decisions, before anything reaches a server or is decrypted

    def client_disconnected(self, client):
        cid = getattr(client, "id", None)
        self.tunnels.pop(cid, None)
        self.wanted.pop(cid, None)

    def http_connect(self, flow):
        target = _hostport(normal_host(flow.request.host) or flow.request.host, flow.request.port)
        self.tunnels[flow.client_conn.id] = target
        live = self._live()
        if self.mode == "observe":
            self._unrecorded(flow.client_conn, "connect", target, connect_target=target, method="CONNECT",
                             reason="observe mode", action="no connection opened")
        elif live["problem"]:
            flow.response = http.Response.make(502, f"nebula: {live['problem']}: nothing is forwarded\n".encode(), {"Content-Type": "text/plain"})
            self._unrecorded(flow.client_conn, "connect", target, connect_target=target, method="CONNECT",
                             reason=live["problem"], action="refused")
        elif not in_hosts(normal_host(flow.request.host), live["hosts"]):
            # TLS through it passes through untouched unless its own checks below find it in scope
            self._unrecorded(flow.client_conn, "connect", target, connect_target=target, method="CONNECT",
                             reason="destination outside the capture's hosts", action="tunnel, not decrypted")

    def tls_clienthello(self, data):
        client = data.context.client
        server = data.context.server
        address = server.address or (None, None)
        dest = normal_host(address[0])
        destination = _hostport(dest or address[0], address[1])
        sni = normal_host(data.client_hello.sni) if data.client_hello.sni else ""
        target = self.tunnels.get(client.id)
        if self.mode == "observe":
            # passed on unread, and server_connect refuses the connection that would need: nothing is decrypted or sent
            data.ignore_connection = True
            self._unrecorded(client, "tls", destination, connect_target=target, sni=sni, reason="observe mode", action="no connection opened")
            return
        live = self._live()
        if live["problem"]:
            # refused in tls_start_client: passing it through would forward it
            return
        hosts = live["hosts"]
        if not in_hosts(dest, hosts):
            data.ignore_connection = True
            self._unrecorded(client, "tls", destination, connect_target=target, sni=sni,
                             reason="destination outside the capture's hosts" + (" (the SNI names one)" if sni and in_hosts(sni, hosts) else ""),
                             action="passed through, not decrypted")
            return
        if sni and not in_hosts(sni, hosts):
            data.ignore_connection = True
            self._unrecorded(client, "tls", destination, connect_target=target, sni=sni,
                             reason="the SNI names a host outside the capture's hosts", action="passed through, not decrypted")
            return
        self.wanted[client.id] = sni or dest

    def tls_start_client(self, tls_start):
        client = tls_start.context.client
        server = tls_start.context.server
        address = server.address or (None, None)
        destination = _hostport(normal_host(address[0]) or address[0], address[1])
        sni = normal_host(client.sni) if getattr(client, "sni", None) else ""
        target = self.tunnels.get(client.id)
        live = self._live()
        if self.mode == "observe" or live["problem"]:
            self._refuse_tls(tls_start)
            self._unrecorded(client, "tls", destination, connect_target=target, sni=sni,
                             reason=live["problem"] or "observe mode", action="refused, not decrypted")
            return
        wanted = self.wanted.get(client.id) or normal_host(address[0])
        ok, why, names = self._certificate_in_scope(server, wanted, live["hosts"])
        if not ok:
            self._refuse_tls(tls_start)
            self._unrecorded(client, "tls", destination, connect_target=target, sni=sni, reason=why, action="refused, not decrypted",
                             certificate=names)

    @staticmethod
    def _refuse_tls(tls_start):
        # a TLS context with no certificate: the client's handshake fails before a byte of it is decrypted, and
        # mitmproxy's own context (made next, by tlsconfig) is never made for it
        from OpenSSL import SSL

        conn = SSL.Connection(SSL.Context(SSL.TLS_METHOD))
        conn.set_accept_state()
        tls_start.ssl_conn = conn

    @staticmethod
    def _certificate_in_scope(server, wanted, hosts):
        certs = list(getattr(server, "certificate_list", None) or [])
        if not certs:
            return False, "the server's certificate could not be checked (TLS with the server failed or was not made first)", []
        dns, ips = cert_names(certs[0])
        names = (dns + ips)[:MAX_NAMES]
        if wanted and (any(cert_covers(n, wanted) for n in dns) or any(normal_host(i) == wanted for i in ips)):
            return True, None, names
        if any(in_hosts(normal_host(n), hosts) for n in dns if not n.startswith("*.")) or any(in_hosts(normal_host(i), hosts) for i in ips):
            return True, None, names
        # an address of the scope, reached without a name: the address decides, whatever its certificate says
        if wanted and _ip(wanted) is not None and in_hosts(wanted, hosts):
            return True, None, names
        return False, "the server's certificate names no host of the capture (" + ", ".join(names) + ")", names

    def server_connect(self, data):
        address = data.server.address or (None, None)
        dest = normal_host(address[0])
        destination = _hostport(dest or address[0], address[1])
        if self.mode == "observe":
            data.server.error = "nebula observe mode: no connection to a server is opened"
            return
        live = self._live()
        if live["problem"]:
            data.server.error = f"nebula: {live['problem']}: nothing is forwarded"
            self._unrecorded(data.client, "connect", destination, connect_target=self.tunnels.get(data.client.id),
                             reason=live["problem"], action="refused")
        elif getattr(data.client, "tls_established", False) and not in_hosts(dest, live["hosts"]):
            data.server.error = "nebula: decrypted traffic is never sent to a host outside the capture's hosts"
            self._unrecorded(data.client, "connect", destination, connect_target=self.tunnels.get(data.client.id),
                             reason="decrypted traffic for a host outside the capture's hosts", action="refused")

    def requestheaders(self, flow):
        req = flow.request
        dest = normal_host(req.host)
        destination = _hostport(dest or req.host, req.port)
        names = self._names(flow)
        live = self._live()
        meta = {"decision": "skip"}
        flow.metadata["nebula"] = meta
        if self.mode == "observe":
            meta["decision"] = "observe"
            self._unrecorded(flow.client_conn, "http", destination, method=req.method, scheme=req.scheme,
                             reason="observe mode", action="not forwarded", **names)
            return
        if live["problem"]:
            self._kill(flow)
            self._unrecorded(flow.client_conn, "http", destination, method=req.method, scheme=req.scheme,
                             reason=live["problem"], action="not forwarded", **names)
            return
        if not in_hosts(dest, live["hosts"]):
            decrypted = getattr(flow.client_conn, "tls_established", False)
            if decrypted:
                self._kill(flow)
            self._unrecorded(flow.client_conn, "http", destination, method=req.method, scheme=req.scheme,
                             reason="destination outside the capture's hosts",
                             action="not forwarded (decrypted)" if decrypted else "forwarded, not recorded", **names)
            return
        meta["decision"] = "record"
        # what mitmdump shows in its pane: the recorded flows only (dumper_filter=~marked)
        flow.marked = "nebula"

    def request(self, flow):
        meta = flow.metadata.get("nebula") or {}
        if meta.get("decision") == "observe" and flow.response is None:
            flow.response = http.Response.make(502, b"nebula observe mode: nothing is forwarded\n", {"Content-Type": "text/plain"})

    @staticmethod
    def _kill(flow):
        try:
            if flow.killable:
                flow.kill()
        except Exception:  # noqa: BLE001 - a flow that cannot be killed any more is past this point
            pass

    def _names(self, flow):
        """The names the client gave for a request, as far as they are not its destination."""
        req = flow.request
        out = {}
        header = getattr(req, "host_header", None)
        if header:
            out["host_header"] = str(header)
        sni = getattr(flow.client_conn, "sni", None)
        if sni:
            out["sni"] = normal_host(sni)
        target = self.tunnels.get(flow.client_conn.id)
        if target:
            out["connect_target"] = target
        return out

    # --- recording

    def response(self, flow):
        self._record(flow, "response")

    def error(self, flow):
        self._record(flow, "error")

    def websocket_end(self, flow):
        self._record(flow, "websocket_end")

    def running(self):
        # mitmproxy runs this inside its event loop once the proxy is up: from now on the scope is read again and
        # capture.json rewritten every HEARTBEAT_EVERY s, so a change of the scope is noted when it happens, not at the
        # next flow, and the heartbeat shows that mitmdump still runs
        import asyncio

        try:
            self.beat = asyncio.get_running_loop().create_task(self._heartbeat())
        except RuntimeError:  # pragma: no cover - mitmproxy always calls running() in its loop
            self.beat = None

    async def _heartbeat(self):
        import asyncio

        while True:
            await asyncio.sleep(HEARTBEAT_EVERY)
            try:
                self._live()
                with self.lock:
                    self._write_meta(stopped=None)
            except Exception as e:  # noqa: BLE001 - a failed beat must not stop the proxy
                LOG.warning("nebula: capture.json not refreshed: %r", e)

    def done(self):
        if self.beat is not None:
            self.beat.cancel()
            self.beat = None
        with self.lock:
            if self.dir:
                self._write_meta(stopped=time.time())
            self._close()

    def _record(self, flow, event):
        if self.out is None:
            return
        meta = flow.metadata.get("nebula") or {}
        if meta.get("decision") != "record":
            return
        server = flow.server_conn
        if getattr(server, "tls_established", False):
            ok, why, names = self._certificate_in_scope(server, normal_host(flow.request.host), self.hosts)
            if not ok:
                if not meta.get("noted"):
                    meta["noted"] = True
                    self._unrecorded(flow.client_conn, "http", _hostport(normal_host(flow.request.host), flow.request.port),
                                     method=flow.request.method, scheme=flow.request.scheme, reason=why,
                                     action="forwarded, not recorded", certificate=names, **self._names(flow))
                return
        try:
            rec = self._describe(flow, event)
        except Exception as e:  # noqa: BLE001 - whatever goes wrong here must not reach the proxy
            rec = {"id": getattr(flow, "id", None), "event": event, "addon_error": repr(e)}
        line = json.dumps(rec, ensure_ascii=False, separators=(",", ":"))
        with self.lock:
            if self.out is None:
                return
            self.out.write(line + "\n")
            self.out.flush()
            if self.writer is not None:
                try:
                    self.writer.add(flow)
                    self.mitm.flush()
                except Exception as e:  # noqa: BLE001
                    LOG.warning("nebula: flow %s not written to flows.mitm: %r", getattr(flow, "id", "?"), e)
            self.flows += 1
            self._maybe_meta()

    def _unrecorded(self, client, kind, destination, *, reason, action, connect_target=None, sni=None, host_header=None,
                    method=None, scheme=None, certificate=None):
        rec = {"time": _iso(time.time()), "conn": getattr(client, "id", None), "kind": kind, "destination": destination}
        for key, value in (("connect_target", connect_target), ("sni", sni), ("host_header", host_header), ("method", method),
                           ("scheme", scheme), ("certificate", certificate)):
            if value:
                rec[key] = value
        dest_host = host_part(destination)
        mismatch = [k for k in ("connect_target", "sni", "host_header") if rec.get(k) and host_part(rec[k]) != dest_host]
        if mismatch:
            rec["mismatch"] = mismatch
        rec["reason"] = reason
        rec["action"] = action
        line = json.dumps(rec, ensure_ascii=False, separators=(",", ":"))
        if self.mode == "observe":
            LOG.info("nebula: observed %s %s%s%s", kind, destination,
                     f" sni={rec['sni']}" if rec.get("sni") else "", f" host={rec['host_header']}" if rec.get("host_header") else "")
        with self.lock:
            self.unrecorded += 1
            key = destination or "?"
            if key in self.not_recorded or len(self.not_recorded) < MAX_COUNTED:
                self.not_recorded[key] = self.not_recorded.get(key, 0) + 1
            if self.unrec is not None:
                self.unrec.write(line + "\n")
                self.unrec.flush()
            self._maybe_meta()

    def _describe(self, flow, event):
        req = flow.request
        resp = flow.response
        end = (resp.timestamp_end if resp is not None else None) or req.timestamp_end or time.time()
        dest = normal_host(req.host) or req.host
        rec = {
            "id": flow.id,
            "event": event,
            "time": _iso(req.timestamp_start),
            "time_end": _iso(end),
            "duration_ms": round((end - req.timestamp_start) * 1000, 3) if req.timestamp_start else None,
            "client": _address(getattr(flow.client_conn, "peername", None)),
            "server": _address(getattr(flow.server_conn, "peername", None)),
            # where the request went: the host and port mitmproxy sent it to, never the Host header's word for it
            "destination": _hostport(dest, req.port),
            "method": req.method,
            "url": req.url,
            "scheme": req.scheme,
            "host": dest,
            "port": req.port,
            "path": req.path,
            "http_version": req.http_version,
            "request": self._message(req),
            "response": None,
            "error": None,
            "tls": self._tls(flow),
            "websocket": None,
        }
        names = self._names(flow)
        rec.update(names)
        mismatch = [k for k in ("host_header", "sni", "connect_target") if names.get(k) and host_part(names[k]) != dest]
        if mismatch:
            rec["mismatch"] = mismatch
        if resp is not None:
            r = self._message(resp)
            r["status"] = resp.status_code
            r["reason"] = resp.reason
            r["http_version"] = resp.http_version
            rec["response"] = r
        if flow.error is not None:
            rec["error"] = flow.error.msg
        if getattr(flow, "websocket", None) is not None:
            rec["websocket"] = self._websocket(flow.websocket)
        return rec

    def _message(self, m):
        out = {
            "headers": [[k, v] for k, v in m.headers.items(multi=True)],
            "content_type": m.headers.get("content-type"),
        }
        raw = m.raw_content
        if raw is None:
            # streamed: mitmproxy passed the body on without keeping it
            out["size"] = None
            out["body"] = "not kept (streamed)"
            return out
        out["size"] = len(raw)
        out["sha256"] = self._store(raw)
        encoding = m.headers.get("content-encoding")
        if encoding and raw:
            try:
                decoded = m.get_content(strict=True)
            except ValueError:
                decoded = None
            if decoded is not None and decoded != raw:
                out["content_encoding"] = encoding
                out["decoded_size"] = len(decoded)
                out["decoded_sha256"] = self._store(decoded)
        return out

    def _store(self, data):
        digest = hashlib.sha256(data).hexdigest()
        if not data or len(data) > ctx.options.nebula_max_body or digest in self.stored:
            return digest
        path = os.path.join(self.dir, "bodies", digest)
        if not os.path.exists(path):
            part = path + ".part"
            with open(part, "wb") as f:
                f.write(data)
            os.replace(part, path)
        self.stored.add(digest)
        return digest

    def _tls(self, flow):
        out = {}
        client = flow.client_conn
        if getattr(client, "tls_established", False):
            out["client"] = {
                "sni": client.sni,
                "version": client.tls_version,
                "cipher": getattr(client, "cipher", None),
                "alpn": _text(client.alpn),
            }
        server = flow.server_conn
        if getattr(server, "tls_established", False):
            srv = {
                "sni": server.sni,
                "version": server.tls_version,
                "cipher": getattr(server, "cipher", None),
                "alpn": _text(server.alpn),
            }
            chain = list(getattr(server, "certificate_list", None) or [])
            if chain:
                cert = chain[0]
                dns, ips = cert_names(cert)
                srv["certificate"] = {
                    "sha256": cert.fingerprint().hex(),
                    "subject": _name(cert.subject),
                    "issuer": _name(cert.issuer),
                    "names": (dns + ips)[:MAX_NAMES],
                    "not_before": cert.notbefore.isoformat(),
                    "not_after": cert.notafter.isoformat(),
                    "serial": str(cert.serial),
                }
                srv["chain_length"] = len(chain)
            out["server"] = srv
        return out or None

    @staticmethod
    def _websocket(ws):
        from_client = [m for m in ws.messages if m.from_client]
        from_server = [m for m in ws.messages if not m.from_client]
        return {
            "messages_from_client": len(from_client),
            "messages_from_server": len(from_server),
            "bytes_from_client": sum(len(m.content) for m in from_client),
            "bytes_from_server": sum(len(m.content) for m in from_server),
            "close_code": ws.close_code,
            "closed_by_client": ws.closed_by_client,
        }

    # --- the capture's own record

    def _maybe_meta(self):
        # called with the lock held; capture.json is refreshed at most once a second while traffic flows
        now = time.time()
        if now - self.meta_at >= 1.0:
            self._write_meta(stopped=None)

    def _write_meta(self, stopped):
        if not self.dir:
            return
        self.meta_at = time.time()
        try:
            from mitmproxy import version

            mitmproxy_version = version.VERSION
        except ImportError:
            mitmproxy_version = None
        counted = sorted(self.not_recorded.items(), key=lambda kv: -kv[1])
        meta = {
            "addon": "nebula_capture",
            "addon_version": ADDON_VERSION,
            "mitmproxy_version": mitmproxy_version,
            "pid": os.getpid(),
            "mode": self.mode,
            "started": _iso(self.started),
            "stopped": _iso(stopped),
            "heartbeat": _iso(self.meta_at),
            "heartbeat_every": HEARTBEAT_EVERY,
            "flows": self.flows,
            "unrecorded": self.unrecorded,
            "not_recorded": dict(counted),
            "hosts": self.hosts,
            "live": {"hosts": self.live["hosts"], "problem": self.live["problem"], "checked": _iso(self.live_at)},
            "scope_events": self.events,
            "config_error": self.config_error,
            "options": {
                "listen_host": getattr(ctx.options, "listen_host", None),
                "listen_port": getattr(ctx.options, "listen_port", None),
                "allow_hosts": list(getattr(ctx.options, "allow_hosts", []) or []),
                "connection_strategy": getattr(ctx.options, "connection_strategy", None),
                "dumper_filter": getattr(ctx.options, "dumper_filter", None),
            },
        }
        path = os.path.join(self.dir, "capture.json")
        try:
            with open(path + ".part", "w", encoding="utf-8") as f:
                json.dump(meta, f, indent=2)
            os.replace(path + ".part", path)
        except OSError as e:
            LOG.warning("nebula: capture.json not written: %r", e)

    def _close(self):
        for name in ("out", "unrec", "mitm"):
            f = getattr(self, name)
            if f is not None:
                f.close()
                setattr(self, name, None)
        self.writer = None


addons = [NebulaCapture()]
