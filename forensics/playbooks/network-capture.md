# Playbook: network capture and reading

## Purpose

Record and read the traffic of a recording browser or a lab emulator: HTTP(S) content through mitmproxy, everything
else through the emulator's packet capture, and client-supplied captures. Establish which hosts were contacted, over
which protocols and TLS settings, with which data, and what the proxy could not see.

## Prerequisites

- `case_info`: `summary.authorized` true; the hosts and devices in scope.
- Tools: `toolkit_doctor category=network` (mitmproxy, tshark).
- For app traffic, the mobile dynamic examiner's lab emulator (playbook android-dynamic).

## Steps

1. **Choose capture points.** Proxy flows give HTTP content (requests, responses, headers, bodies). A pcap gives
   every packet: DNS, QUIC and UDP, non-HTTP protocols, TLS handshakes of connections that failed under the proxy. Use
   both for app sessions; a proxy alone is usually enough for a browser walk-through.
2. **Client captures.** `evidence_add path=<capture.pcapng> source=client method=handover description="<what, when, where captured>"`;
   a HAR with `web_import_har path=<file.har> source=client`. Ask the client for the hash they computed and compare.
3. **Proxy.** `proxy_start` (mitmdump in a pane with nebula's capture addon, into an open derived artifact; note its
   id; `port=` and `hosts=` when the defaults do not fit). The addon decides by where traffic really goes: TLS is
   decrypted only when the CONNECT target is an in-scope host, the SNI names one (or none) and the server's certificate
   names one; a request is recorded under the host it was sent to, and one whose Host header or SNI named another
   host is marked as a mismatch. Everything else passes through untouched and leaves a line in `unrecorded.jsonl`
   (destination, names given, method, time; never content). `proxy_ca`: record the CA certificate's fingerprint in
   `notes/network/setup.md`.
   - **Whom does the app talk to?** `proxy_start mode=observe` forwards nothing, decrypts nothing and records no
     content: it lists every host the client tries to reach (CONNECT target, SNI, Host header). Use it when the scope
     has no host names yet (`proxy_start` refuses with "nothing to intercept") or before asking for hosts. Adding a
     host to the scope is the lead's decision:
     `task_add role=lead title="Host to record: <host>" detail="<why it matters, the observation's evidence id>"`.
4. **Point the client at it.**
   - Browser: `proxy_browser url=https://app.example.com/` (a fresh profile that trusts the proxy's CA).
   - Lab emulator: started with `proxy=127.0.0.1:8080`, then `android_install_ca serial=emulator-5554`.
5. **Packet capture on the emulator.** Start the lab emulator with its packet capture:
   `emulator_start avd=case-lab proxy=127.0.0.1:8080 tcpdump=true`. It captures only the emulator's traffic, not the
   examiner's host.
6. **During the session.** `timeline_add` for start and end. `proxy_status`: flows and hosts recorded, `not_recorded`
   (each destination the addon left alone, with the names the client gave and why), `mismatches`, whether the addon
   still runs (`addon.running`) and `scope_events`. The addon reads the case's scope again while it runs: a host the
   lead removes is no longer intercepted, and once the authorization ends or the case is closed nothing is decrypted,
   recorded or forwarded. When `proxy_status` shows `scope` (a host no longer in scope, an authorization problem),
   stop the capture and tell the lead. A host outside the scope in `not_recorded` is reported to the lead, never
   contacted by you.
7. **Stop.** `proxy_stop` presses Ctrl+C in mitmdump's pane and waits until the addon confirms that mitmdump stopped.
   Only then does it acquire the capture as evidence: in scope mode a HAR that nebula builds from the addon's
   `flows.jsonl` (each entry's `_nebula` holds its destination, Host header, SNI and mismatch), in observe mode
   `unrecorded.jsonl`. It also writes the summary (not recorded, mismatches, "While it ran", "Scope at the stop"),
   seals the capture and maps the HAR's routes. When the end cannot be confirmed, nothing is acquired and the capture
   stays open: stop mitmdump in its pane, then call `proxy_stop` again. A capture whose addon never started is closed
   as failed, with the pane's last lines in `pane.txt`.
   `emulator_stop serial=emulator-5554` acquires the pcap as evidence once the emulator has exited (so the file is
   complete) and seals its capture folder. `derived_list` shows anything still open.
8. **Flows to routes.** `web_routes evidence=<HAR id>`: hosts, methods, path templates, status codes, auth.
9. **Read the pcap with tshark**, read-only on the evidence, into a derived artifact that records the reading:
   - `evidence_get id=<pcap id>` gives the pcap's path.
   - `derived_begin kind=tshark inputs=<pcap id> tool=tshark tool_version="<first line of tshark --version>" command="<the tshark commands below, in order>"`
     returns the artifact's id and folder. Write every output into that folder, one file per command.
   - Conversations: `tshark -r <pcap> -q -z conv,tcp` and `-z conv,udp`.
   - Protocol hierarchy: `tshark -r <pcap> -q -z io,phs`.
   - DNS: `tshark -r <pcap> -Y dns.flags.response==1 -T fields -e frame.time_epoch -e dns.qry.name -e dns.a -e dns.aaaa`.
   - TLS client hellos (SNI, offered versions): `tshark -r <pcap> -Y tls.handshake.type==1 -T fields -e frame.number -e ip.dst -e tls.handshake.extensions_server_name -e tls.handshake.extensions.supported_version`.
   - Cleartext HTTP: `tshark -r <pcap> -Y http.request -T fields -e frame.number -e ip.dst -e http.host -e http.request.method -e http.request.uri`.
   - QUIC: `tshark -r <pcap> -Y quic -q -z conv,udp`.
   - Close it: `derived_seal id=<D> summary="<what the outputs show>"`, which records a SHA-256 manifest of the
     outputs; when tshark failed, `derived_fail id=<D> reason="<the error>"` and begin a new one.
   Cite frame numbers in findings; they are stable for a given file.
10. **Correlate.** Join DNS answers, IPs, SNI, proxy hosts and the endpoints from bundles and APK code in
    `notes/hosts.md` (host, IPs, protocol, first and last seen, in scope, source ids). Traffic seen in the pcap but not
    in the proxy is either non-HTTP, QUIC, or refused under the proxy (pinning): say which, from evidence.
11. **Findings.** For example: cleartext requests (`MASVS-NETWORK-1`, frame numbers), data sent to a third party
    (`MASVS-PRIVACY`, flow ids and the field), pinning present for host X (a fact, `MASVS-NETWORK-2`), TLS versions
    offered. Each cites the pcap's evidence id and the sealed tshark artifact. Close your task with the ids.

## Record

- Proxy CA fingerprint; mitmproxy and tshark versions; the proxy's mode and the SHA-256 of its addon (in the capture's
  derived record); capture time windows in UTC.
- What the proxy did not record (`not_recorded` in the capture's summary) and any scope change while it ran.
- Evidence ids of the proxy's HAR, the emulator's pcap and client captures, with the client's hash comparison; the
  derived id of the proxy capture.
- The sealed tshark artifacts: their commands, tshark version and inputs are in their records, their outputs in
  their manifests; `notes/hosts.md`.

## Pitfalls

- Capturing the examiner's whole host: it records unrelated traffic and personal data. Capture the lab only.
- Pinning: connections fail under the proxy. Record it; never bypass it. The pcap still shows the handshake metadata.
- QUIC and HTTP/3 bypass an HTTP proxy. Check UDP 443 in the pcap before saying a host was not contacted.
- Editing a capture (filtering in place, re-saving): never. Filter into new files in a derived artifact.
- Encrypted payloads cannot be read without keys: report metadata (hosts, sizes, timing) and say so.
- The capture folder (`flows.jsonl`, `bodies/`, `flows.mitm`) and the HAR evidence hold the traffic in clear, cookies
  and tokens included. Quote from the masked views (`proxy_status`, `web_routes`) and mask any value you copy by hand.
  `unrecorded.jsonl` and `capture.json` hold names and times only.
- A Host header or SNI is what the client claimed, not where the request went: a flow is filed under its destination,
  and `mismatch` says when the two differ. Report both, from the HAR's `_nebula` fields.
- Traffic to a host after it left the scope is not in the HAR; `not_recorded` and the "While it ran" section say from
  when.
- Clock skew between emulator and host: use one clock per timeline and note the offset.
