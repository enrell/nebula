#pragma once
#include "fx.h"
#include <QUrl>

// Route and surface mapping of web applications from what was captured or acquired: HAR route inventories, single
// GET acquisitions, static analysis of JavaScript bundles and HTML pages, and source code recovered from source maps.
// The methods are declared in webMethods() (fx.h); what is here is shared with the tests.
namespace Fx::Web {

// The relative path under sources/ that a source map entry is written to: schemes ("webpack://", "file://") and
// leading slashes are dropped, "." and ".." segments removed, characters Windows cannot store replaced, reserved
// device names prefixed. Never absolute and never above its folder. Each segment fits a file system (at most 200
// UTF-8 bytes, shortened with a hash suffix) and the whole path stays under 2000 bytes. Empty when nothing usable is left.
QString sourcePath(const QString &original);

// A URL as an evidence record shows it: exactly as written, with only what looks like a credential masked. That is
// user info, the value of a query, fragment or path parameter whose name says it holds one (token, key, sig, sid,
// jsessionid, code, X-Amz-*, ...) or whose value the secret rules find or is shaped like a token, and a path segment
// that is a token, a long hex or UUID value or an e-mail address (a reset or invite link). Harmless values stay:
// page=2 is page=2. An internationalized host is shown in its ASCII (xn--) form, the one that went on the wire.
QString shownUrl(const QString &url);

// A string fit for a record (Patterns::redactText): values after names that say they hold a credential, URL user
// info and every URL query value, and whatever the secret rules find, replaced by their masks. Apply it once, to the
// raw value: a mask that follows "name=" would be masked again.
QString scrub(const QString &text);

// Why a request to url reaches an address the case has observed ("the root of an in-scope host", "a link of E-0002",
// "bundle D-0007 (fetch)"), or "" when the address is a lead. Observed: the root (/) and the standard well-known files
// (robots.txt, sitemap.xml, /.well-known/security.txt, favicon.ico) of a host, on any port, and what the case's own
// records show the client requesting or linking, made again from them at each call: every URL acquired with
// web.acquire and the Location of a redirect it got; the links, forms, scripts and other references of the acquired
// HTML pages (resolved against the page's URL and its <base href>), the <loc> entries of acquired sitemaps and the
// Sitemap: lines of an acquired robots.txt (never its Allow or Disallow lines); the observed addresses of sealed
// web.bundle artifacts made from a file web.acquire fetched (to_request, addresses labelled observed, the page's
// scripts, the source map) and the GET routes of sealed web.routes artifacts made from an imported HAR or a proxy
// capture, each read only while the artifact is as its seal recorded it (Case::sealedFile). A
// {placeholder} in an address (/api/v1/users/{n}, a route's {id}) matches one path segment or query value whose
// value appears, as a whole token, in the text of something the case acquired; a route's query takes any of the
// parameters it was seen with. The scope check is the caller's: this says nothing of whether the host is in scope.
QString observedBasis(const Case &c, const QUrl &url);
// Throws Refused, saying why and how to proceed, when url is a lead and no scope rule allows leads
// (Case::kLeadsRule). method names the caller in the message.
void refuseLead(const Case &c, const QUrl &url, const QString &method);

} // namespace Fx::Web
