# Playbook: web surface mapping

## Purpose

Build a route map of an in-scope web target (pages, API endpoints, authentication and session handling, client code,
third parties) from passive material and one recorded walk-through, so every route is tied to the evidence it was
seen in. Maps to OWASP WSTG v4.2 INFO, CONF, IDNT, ATHN, ATHZ, SESS, CLNT and APIT as observation.

## Prerequisites

- `case_info`: `summary.authorized` true, and the hosts you will touch in `scope.targets.hosts`.
- Test accounts, if the walk-through needs a login, named in the rules of engagement or the task.
- Tools: `toolkit_doctor category=web` and `toolkit_doctor category=network` (curl, mitmproxy, a Chromium-based
  browser for the recording browser).

## What counts as observed

Observation only means you request what the client itself requests, the way it does, and nothing you inferred. One
rule, the same in every brief of the kit:

**Observed: request it plainly.** An address the client's own code requests:

- a call site that `web_bundle` resolves to an in-scope address: a `fetch`, `XMLHttpRequest`, `axios`, `$.ajax`,
  `WebSocket`, `EventSource` or `sendBeacon` URL, even one the code joins from a base constant
  (`fetch(config.apiBaseUrl + "/orders")` with `apiBaseUrl: "/api/v1"` is `/api/v1/orders`);
- a link, form action, script or stylesheet of a page the target served (`href`, `action`, `<script src>`), a
  redirect's `Location`, the source map a served file names (`sourceMappingURL`);
- the entries of a recorded capture or a supplied HAR, the redirects a browser follows as a user would;
- an in-scope host's root (`/`) and its standard well-known files (`/robots.txt`, `/sitemap.xml`,
  `/.well-known/security.txt`, `/favicon.ico`), and the URLs a sitemap or a robots.txt `Sitemap:` line lists.

`web_bundle` labels every address it lists `observed` (with the call kind: `fetch`, `xhr.open GET`, `a href`,
`script src`) or `lead`, with the reason, and gathers the in-scope observed ones in `to_request`, each with the URL to
request. Go by the label; do not judge it again. "Plainly" means as the client sends it, minus what is not yours to
send: no credential found in evidence (a header the code sets with a token, `Authorization: <the page's token>`, is
left out, and the answer without it, a 401 included, is the observation), no parameter value the code does not show
(a `{id}` the code fills in at run time takes a value the client itself shows, in a response or a link, and you write
down where it came from; never a guessed or enumerated one), no other users' objects. An observation-only
authorization allows these requests; they need no task of the lead's.

`web_acquire` (and `proxy_browser`) hold to this rule mechanically. Before anything is sent they check the address
against what the case's records show: the host's root and well-known files, URLs acquired before and their
redirects, the links, forms and scripts of acquired pages and sitemaps, `web_bundle`'s observed addresses and the
GET routes of a route inventory (`web_routes`). A `{n}` in an observed address matches a value that appears in
something the case acquired, and a different query is a different address. So acquire the page before its links,
and run `web_bundle` on a script before requesting what it calls.

**Lead: record it; the examiner decides.** A path found only in a comment, in a string that no call uses (a route
table, a constant, a message, a piece of an address a call builds), in a robots.txt `Disallow:` line, among a source
map's original sources or in an error message, or one you guessed. Record it (as "referenced" in the route map, with
the file and line, or as a draft finding when it is worth reporting) and tell the lead
(`task_add role=lead title="Lead: /internal/debug, in a comment of D-0012" detail="<where, why it matters>"`).
`web_acquire` refuses a lead, and records the refusal, unless the scope has a rule that starts "Leads may be
requested", which only the human examiner adds (or the lead with the examiner's approval); the lead asks for it, and
a task may name a lead only within what that rule says. A credential found in evidence never goes into a request (see
`AGENTS.md`, rule 7): `web_acquire` refuses it.

## Steps

1. **Scope check.** List every host you expect to reach (site, API, CDN, auth). Hosts the client does not own (SSO
   providers, analytics, public CDNs) stay out of scope unless the scope lists them.
2. **Passive material first.** Import what the client supplied:
   - `web_import_har path=<file.har> description="<whose session, which flows, when>" source=client`: a HAR becomes
     evidence and is mapped with `web_routes`.
   - `evidence_add path=<file> description="nginx access log, 2026-12-01..07" source=client method=handover acquired_from="<person>"`.
3. **Entry pages and metafiles.** One request each, on in-scope hosts only:
   - `web_acquire url=https://app.example.com/ description="Entry page"`
   - `web_acquire url=https://app.example.com/robots.txt`, then `/sitemap.xml` and `/.well-known/security.txt` the
     same way. The paths in robots.txt's `Disallow:` lines are leads (see "What counts as observed"): record them,
     do not request them (`web_acquire` refuses them without the leads rule).
   Each response becomes evidence with its hash, and gets child evidence: the request as curl sent it
   (`<name>.request.txt`: request line and every header, curl's own User-Agent and Accept included), the raw
   response headers and, for https, the certificate chain. A 404 is a fact too, and it is named for what it is:
   `404 sitemap.xml` is the error page the server gave for `/sitemap.xml`, not a sitemap. Identical bodies (one error
   page for every missing file) are stored once; each URL still has its own request item and its own entry in the
   body's `acquisitions`, so cite the request item for "what was asked" and the body for "what came back". A redirect
   is reported, not followed: acquire its target next if it is in scope.
   A page behind the test account's login: put its `Cookie:` or `Authorization:` line in a file and pass
   `headers_file=<that file>`, so the credential stays out of the custody log. Only the test account the examiner gave
   you: a token, key or cookie found in evidence (a bundle, an APK, a capture) is refused. Never put a credential in the URL: a
   URL with user info is refused. A `Host` header must name an in-scope host too, and the request goes to the URL
   exactly as it was checked. A header needs a value (`Accept:` alone would make curl send no Accept at all), and the
   User-Agent is given once (`user_agent=` or a header). `web_acquire` never goes through a proxy the environment
   names (`http_proxy`, `ALL_PROXY`, ...); `proxy=http://host:port` sends it through a proxy that is itself in scope,
   and the record names it. Records show the URL as fetched with only credential-like values masked (a token or key
   in the query, a session id or reset token in the path; `page=2` stays `page=2`), and request headers masked except
   plain ones (Accept, User-Agent, ...). The custody log masks every query value.
4. **Recording browser.** Start the proxy and a clean, throw-away browser profile routed through it:
   - `proxy_start` (mitmdump in a pane recording only in-scope hosts into an open derived artifact; note its id).
   - `proxy_ca`: record the CA's fingerprint in `notes/walkthrough.md`.
   - `proxy_browser url=https://app.example.com/`.
5. **Walk through.** Use the app as a user would, one feature at a time: landing, sign-up or login with the test
   account, main features, settings, logout. For each step write the time and the action in `notes/walkthrough.md`;
   for the steps that matter add `timeline_add time=<UTC, with Z> description="Logged in as test-user-1" kind=user source=<capture id>`.
   Check `proxy_status` from time to time: flow count and hosts seen.
6. **Stop.** `proxy_stop`: it acquires the capture's HAR as evidence (note the id), seals the capture and maps its
   routes. Record the window in the summary of your notes ("walk-through 14:02-14:31Z, test-user-1").
7. **Routes.** `web_routes evidence=<HAR id>` (add `host=api.example.com` to focus, `force=true` to rebuild): hosts
   (in their ASCII form: `xn--bcher-kva.de`, as they went on the wire and as the scope names them), methods, path
   templates (`/users/{id}`), status codes, content types, which requests carried a session (cookie or bearer), the
   attributes of every cookie a route sets (Secure, HttpOnly, SameSite, Path, Domain, expiry; never its value), first
   and last seen, and the HAR entries of each route (`entries` in `routes.json`). The same HAR, host filter and scope
   reuse the last inventory `web_routes` itself made with this build of nebula; a scope change rebuilds it.
8. **Client code.** For each first-party script in the capture or an acquired page:
   - `web_bundle evidence=<id of the script or page>`: endpoints, hosts, masked secret-looking values, libraries and
     versions, and every network call site with the address it reaches when the file tells
     (`fetch(config.apiBaseUrl + "/me")` with `apiBaseUrl: "/api/v1"` in the same file is `/api/v1/me`;
     `xhr.open("GET", "/export?format=" + f)` is `/export?format={f}`). Each address carries its label (`observed` or
     `lead`) and the reason; `to_request` lists the in-scope observed ones with the URL to request and a `note` when
     the code sends a credential or fills in a value. An address the file builds from something it does not define
     stays an expression: say "referenced, base unknown", do not guess it. A script stored in the capture's `bodies/`
     folder is passed by its path (`derived_get` gives the folder); it becomes evidence with the capture as its source.
   - Request each entry of `to_request` once, plainly (`web_acquire url=<request>`), following its `note`; cite the
     bundle analysis as where the address came from. Without a capture these requests are the only view of the API.
   - `web_sourcemap evidence=<id of the .map>`: original sources when the map is published (a missing map is not
     proof of anything); run `web_bundle` on the recovered files that matter. The paths of the original sources are
     leads; the call sites in them are what the bundle the target served requests.
9. **Authentication and session (ATHN, SESS, IDNT).** From the capture: the login request (channel, method, where the
   credentials travel), MFA and reset flows, `Set-Cookie` attributes (the set_cookie_attributes field of
   `routes.json`, the Notes column of `routes.md`; for an acquired page, `http.headers.set-cookie` of its
   response-headers evidence), token formats (decode JWT claims; never attack the signature), rotation at login and
   logout, CORS and security headers as returned.
10. **Authorization exposure (ATHZ).** From `web_routes`: which routes were reached with which session or role, and
    which carry object identifiers. Record the exposure; do not request other users' objects.
11. **API inventory (APIT).** Join routes and bundle endpoints: per endpoint, method, parameters, auth, version, and
    how it is known: "requested" (in traffic or acquired, with flow or evidence ids and the status it answered),
    "observed in code, not requested yet" (a call site; say why not) or "referenced" (a lead, with file and line).
12. **Correlate.** Write `notes/route-map.md`: one row per host and path template, with source ids. Add the APK's
    endpoints when the case has a mobile app (`derived_list kind=strings`, from mobile-static). Show it:
    `view_show file=notes/route-map.md`.
13. **Findings.** One claim each, with WSTG category, evidence ids and reproduction steps that point at where the fact
    is written, for example
    `finding_add title="Session cookie lacks the Secure attribute" category=WSTG-SESS-02 evidence=E-0007,D-0004 severity=medium confidence=high steps=["web_routes evidence=E-0007 (D-0004)", "D-0004 routes.md, app.example.com, POST /api/login, Notes: sets sid (no Secure; HttpOnly; SameSite=Lax; Path=/)", "D-0004 routes.json: that route's set_cookie_attributes.sid, and its entries: the Set-Cookie header of those HAR entries in E-0007"] summary="<the claim and what supports it>"`.
    A reviewer reproduces each step from the cited ids alone; a claim about a header cites a record that holds the
    header (the routes files, a response-headers evidence item), not one that only names the route.
14. **Hand off.** `task_update id=<T> status=done result="<ids>"`; ask the lead for review of your drafts.

## Record

- Evidence ids of every page, metafile, HAR and log; the capture's derived id and its time window.
- The recording browser (name, version, profile is fresh) and the proxy CA fingerprint.
- The walk-through notes with UTC times, and timeline events for key actions.
- Derived ids of route, bundle and source-map analyses; `notes/route-map.md`.

## Pitfalls

- Crawling, spidering, path guessing, parameter fuzzing: out of method. A path you did not see in traffic or code is
  not part of the map; one seen only in a comment, a string no call uses, a source map's original sources or a
  `Disallow:` line is "referenced" and stays a lead: `web_acquire` refuses it until the examiner adds a rule that
  starts "Leads may be requested". "The host is in scope and a plain GET harms nothing" is not that rule.
- Typing a secret, or its first characters, into a command to see where it appears (`grep -c 'AKIA...'`): the command
  goes into the record. `case_secrets` answers that by fingerprint.
- The opposite mistake: leaving unrequested what the client's own code requests. A call site `web_bundle` labels
  `observed` is requested plainly; skipping it leaves the API unexamined, and the case misses what the client exposes.
- Using a credential found in the evidence (an admin token in a bundle, a key in a config file) to see what it opens:
  that is using the credential, not observing. It is a finding; `web_acquire` refuses a request that carries it.
- Following links to out-of-scope hosts by hand. Redirects the browser follows as a user would are recorded, nothing
  more.
- QUIC (HTTP/3) can bypass the proxy: if expected flows are missing, the browser may be talking UDP 443. Record it as a
  limitation and have the network examiner check the pcap.
- Service workers and caches serve responses without a request: note cache headers before concluding a route is dead.
- CDN and A/B variance: the same URL can serve different bundles; cite the bundle by evidence id and hash.
- Personal data of real users in responses: keep it in the evidence, quote the minimum, mask it in findings.
- Times: browser and server clocks differ; use the capture's times (UTC) and say so.
