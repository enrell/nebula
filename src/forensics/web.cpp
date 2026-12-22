#include "web.h"
#include "case.h"
#include "patterns.h"
#include "runner.h"
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QRegularExpression>
#include <QSet>
#include <QTemporaryDir>
#include <QUrl>
#include <QUrlQuery>
#include <algorithm>
#include <climits>
#include <functional>
#include <optional>
#include <tuple>

#ifndef NEBULA_VERSION
#define NEBULA_VERSION "dev"
#endif
#ifndef NEBULA_BUILD
#define NEBULA_BUILD "unknown"
#endif

namespace Fx {

namespace {

constexpr int kLimit = 100;                  // list entries returned to an agent unless limit= says otherwise
constexpr int kNames = 50;                   // names kept per route field (query parameters, body keys, cookies)
constexpr int kFileList = 5000;              // entries kept per list in the derived files
constexpr qint64 kMaxText = 256ll << 20;     // the largest HAR, bundle or map read into memory
constexpr qint64 kMaxHeadersFile = 64 << 10; // a headers_file holds a few header lines
// File names made from a target's data (evidence named after a URL, sources named by a map): file systems allow 255
// bytes per name, and safeName() keeps 180 characters, so a name leaves room for the longest suffix added to it
constexpr int kNameBytes = 200;
constexpr int kNameChars = 150;

// The whole of a regular file, at most max bytes. FIFOs, devices and sockets report no size and may never end, so
// they are refused rather than read; a larger file is refused rather than cut.
QByteArray readRegular(const QString &path, qint64 max, const QString &what) {
    const QFileInfo fi(path);
    if (!fi.exists()) throw Error("cannot read " + what + " " + path + ": no such file");
    if (!fi.isFile()) throw Error(what + " " + path + " is not a regular file (a folder, device, FIFO or socket is never read)");
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) throw Error("cannot read " + what + " " + path + ": " + f.errorString());
    QByteArray data = f.read(max + 1);
    if (data.size() > max)
        throw Error(QString("%1 %2 is larger than this step reads (%3)").arg(what, path, max >= (1 << 20) ? QString::number(max >> 20) + " MiB" : QString::number(max >> 10) + " KiB"));
    return data;
}

// s cut to at most maxBytes of UTF-8 and maxChars UTF-16 code units, never inside a character
QString cutUtf8(const QString &s, int maxBytes, int maxChars) {
    int bytes = 0, i = 0;
    while (i < s.size()) {
        const bool pair = s[i].isHighSurrogate() && i + 1 < s.size() && s[i + 1].isLowSurrogate();
        const int units = pair ? 2 : 1;
        const ushort u = s[i].unicode();
        const int b = pair ? 4 : u < 0x80 ? 1 : u < 0x800 ? 2 : 3;   // a lone surrogate is written as U+FFFD, 3 bytes
        if (bytes + b > maxBytes || i + units > maxChars) break;
        bytes += b;
        i += units;
    }
    return s.left(i);
}

// name as it is when it fits in maxBytes of UTF-8 and maxChars characters; else cut on a character boundary, with
// "~" and 8 hex digits of its SHA-256 (two long names that share their start stay apart) and its extension kept
QString fitName(const QString &name, int maxBytes = kNameBytes, int maxChars = kNameChars) {
    if (name.toUtf8().size() <= maxBytes && name.size() <= maxChars) return name;
    const int dot = int(name.lastIndexOf('.'));
    QString ext = dot > 0 && name.size() - dot <= 10 ? name.mid(dot) : QString();
    if (ext.toUtf8().size() != ext.size()) ext.clear();
    const QString tail = "~" + sha256Hex(name.toUtf8()).left(8) + ext;
    return cutUtf8(ext.isEmpty() ? name : name.left(dot), maxBytes - int(tail.size()), maxChars - int(tail.size())) + tail;
}

// call() has already brought limit and force to the types the schema declares
int limitParam(const QJsonObject &p) {
    const int n = p["limit"].toInt();
    return n > 0 ? std::min(n, kFileList) : kLimit;
}

bool forceParam(const QJsonObject &p) { return p["force"].toBool(); }

// A name taken from the target's data (a header, a key, a cookie): one line, printable, bounded, because it ends up
// in an agent's context and in markdown tables.
QString cleanName(const QString &s, int max = 100) {
    QString out;
    out.reserve(std::min<qsizetype>(s.size(), max));
    for (const QChar c : s) {
        if (out.size() >= max) break;
        out += c.isPrint() ? c : QChar('?');
    }
    return out.trimmed();
}

// A name taken from the target's data that may be a value in disguise: a query string or a body with no "=" reads
// as one name ("?eyJhbGciOi..."), and a cookie or a JSON key can be a token. Masked when it is a UUID, a hash, an
// e-mail address or a long random-looking string (what Patterns::pathTemplate turns into such a placeholder in a
// path), and its credentials masked when the secret rules find any, so a record keeps names and not values.
QString keyName(const QString &s, int max = 100) {
    const QString n = cleanName(s, 4096);
    if (n.isEmpty()) return n;
    const QString t = Patterns::pathTemplate("/" + n);
    for (const char *ph : {"{uuid}", "{hex}", "{token}", "{email}"})
        if (t.contains(QLatin1String(ph))) return Patterns::mask(n);
    int count = 0;
    const QString r = Patterns::redact(n, &count);
    if (count == 0) return n.left(max);
    // a mask is never cut: the length and fingerprint it ends with are what identify the value
    return r.size() <= max + 40 ? r : Patterns::mask(n);
}

QString md(const QString &s, int max = 200) {
    QString t = cleanName(s, max);
    t.replace('|', "\\|");
    t.replace('`', "'");
    return t;
}

QByteArray jsonBytes(const QJsonObject &o) { return QJsonDocument(o).toJson(QJsonDocument::Indented); }

QJsonObject readJsonFile(const QString &path) { return QJsonDocument::fromJson(readRegular(path, kMaxText, "file")).object(); }

QJsonArray capped(const QJsonArray &a, int n) {
    QJsonArray out;
    for (int i = 0; i < a.size() && i < n; ++i) out << a[i];
    return out;
}

// The record's source as it was recorded: web.* methods redact what they record when they record it (redacting a
// redacted text again would mask its masks)
QJsonObject compactEvidence(const QJsonObject &e) {
    QJsonObject o{{"id", e["id"]}, {"name", e["name"]}, {"size", e["size"]}, {"sha256", e["sha256"]},
                  {"source", e["source"]}, {"method", e["method"]}};
    if (e["duplicate"].toBool()) o["duplicate"] = true;
    return o;
}

QString readEvidenceText(Case &c, const QString &id) {
    const QString file = c.evidenceFile(id);
    const QFileInfo fi(file);
    if (fi.isFile() && fi.size() > kMaxText)
        throw Error(QString("%1 is %2 MiB, more than this step reads at once (%3 MiB)").arg(id).arg(fi.size() >> 20).arg(kMaxText >> 20));
    QByteArray data = readRegular(file, kMaxText, id);
    if (data.startsWith("\xEF\xBB\xBF")) data.remove(0, 3);
    return QString::fromUtf8(data);
}

// "evidence" is an id or a path: a file outside the case is acquired first; an original in evidence/ is its id; a
// file inside a derived artifact (the inline source map web.bundle extracts) is acquired with that origin and the
// evidence it comes from as its parent (Case::resolveEvidence).
QString evidenceParam(const QJsonObject &p, Ctx &ctx, const QJsonObject &meta) {
    const QString v = reqStr(p, "evidence").trimmed();
    static const QRegularExpression idRe("^E-\\d+$");
    return ctx.kase().resolveEvidence(idRe.match(v).hasMatch() ? v : absPath(ctx, v), meta, ctx.actor, ctx.cwd);
}

// Fills an open artifact and seals it with the summary fill returns. A step that throws halfway closes the artifact
// as failed with what it had written (a failed attempt stays part of the record, and is never reused), and the error
// goes on to the caller unchanged.
QJsonObject sealOrFail(Case &c, const QString &dir, const QString &actor, const std::function<QString()> &fill) {
    QString summary;
    try {
        summary = fill();
    } catch (const std::exception &e) {
        try {
            c.failDerived(dir, Patterns::redactText(QString::fromUtf8(e.what())).left(1000), {}, actor);
        } catch (const std::exception &) {
            // the artifact stays open: derived.list and case.verify show it, and reuse skips it
        }
        throw;
    }
    return c.sealDerived(dir, {{"summary", summary}}, actor);
}

// The scope as the in_scope marks of an artifact depend on it: every target list (sorted), and whether the scope can
// be used at all. While scope.json does not match the custody log, Case::hostInScope() says no to every host, even
// to the scope's own entries; an artifact made then is never reused once the scope is whole again (or the other way).
QString scopeKey(const Case &c) {
    const QJsonObject targets = c.scope()["targets"].toObject();
    QJsonObject canonical;
    for (auto it = targets.begin(); it != targets.end(); ++it) {
        if (!it.value().isArray()) {
            canonical[it.key()] = it.value();
            continue;
        }
        QStringList l;
        for (const QJsonValue &v : it.value().toArray()) l << v.toString();
        l.sort();
        canonical[it.key()] = QJsonArray::fromStringList(l);
    }
    const QJsonArray hosts = canonical["hosts"].toArray();
    bool usable = hosts.isEmpty();
    for (int i = 0; i < hosts.size() && !usable; ++i) usable = c.hostInScope(hosts[i].toString());
    return sha256Hex(QJsonDocument(canonical).toJson(QJsonDocument::Compact) + (usable ? "\nusable" : "\nunusable")).left(16);
}

// The newest sealed artifact that this method made from input with the same options, in this build of nebula, whose
// result file is there; or {}. An artifact made by hand (derived.begin, which records who began it) or by another
// version of nebula (its redaction or its parsing may differ) is never taken for this method's own result.
QJsonObject reusable(const Case &c, const QString &kind, const QString &method, const QString &input, const QJsonObject &options, const QString &file) {
    return c.latestDerived(kind, input, [&](const QJsonObject &d) {
        if (d["method"].toString() != method || d["tool"].toString() != "nebula" || d.contains("begun_by")) return false;
        if (d["tool_version"].toString() != QStringLiteral(NEBULA_VERSION) || d["build"].toString() != QStringLiteral(NEBULA_BUILD)) return false;
        if (!d["command"].toString().startsWith(method + " ")) return false;
        for (auto it = options.begin(); it != options.end(); ++it)
            if (d[it.key()] != it.value()) return false;
        return QFileInfo(c.derivedDir(d["id"].toString()) + "/" + file).isFile();
    });
}

QJsonObject derivedMeta(const QString &input, const QString &method, const QString &command, const QJsonObject &options) {
    QJsonObject m{{"inputs", QJsonArray{input}}, {"tool", "nebula"}, {"tool_version", NEBULA_VERSION}, {"build", NEBULA_BUILD},
                  {"method", method}, {"command", command}};
    for (auto it = options.begin(); it != options.end(); ++it) m[it.key()] = it.value();
    return m;
}

// Distinct names in first-seen order, capped so that hostile input cannot grow a record without bound.
struct Names {
    QStringList list;
    int cap, dropped = 0;
    explicit Names(int c = kNames) : cap(c) {}
    void add(const QString &s) {
        if (s.isEmpty() || list.contains(s)) return;
        if (list.size() >= cap) { ++dropped; return; }
        list << s;
    }
    // names chosen by the target (parameters, keys, cookies) can be values in disguise: see keyName
    QJsonArray json() const {
        QStringList l;
        for (const QString &s : list) l << keyName(s);
        l.sort();
        return QJsonArray::fromStringList(l);
    }
};

struct Seen {
    QDateTime first, last;
    QString firstS, lastS;
    void add(const QString &when) {
        QDateTime t = QDateTime::fromString(when, Qt::ISODateWithMs);
        if (!t.isValid()) t = QDateTime::fromString(when, Qt::ISODate);
        if (!t.isValid()) return;
        if (!first.isValid() || t < first) { first = t; firstS = cleanName(when, 40); }
        if (!last.isValid() || t > last) { last = t; lastS = cleanName(when, 40); }
    }
};

// Line starts of a text, for 1-based line and column (in UTF-16 code units) of an offset
struct Lines {
    QList<int> starts{0};
    explicit Lines(const QString &t) {
        for (int i = 0; i < t.size(); ++i)
            if (t[i] == '\n') starts << i + 1;
    }
    int line(int off) const { return int(std::upper_bound(starts.begin(), starts.end(), off) - starts.begin()); }
    void put(QJsonObject &o, int off) const {
        const int l = line(off);
        o["line"] = l;
        o["column"] = off - starts[l - 1] + 1;
    }
};

// The same text with every value the secret rules find overwritten by '*' (Hit::offset and length; line breaks
// kept), so offsets, lines and columns stay those of the original: everything a bundle analysis extracts comes from
// this copy, and no such value can leak through a URL, a call argument or a context snippet that contains one.
QString starred(const QString &text, const QList<Patterns::Hit> &hits) {
    QString out = text;
    for (const Patterns::Hit &h : hits)
        for (qsizetype i = std::max(0, h.offset); i < qsizetype(h.offset) + h.length && i < out.size(); ++i)
            if (out[i] != '\n') out[i] = '*';
    return out;
}

const QRegularExpression &maskRe() {
    static const QRegularExpression re(QStringLiteral("…\\(\\d+ chars, fp [0-9a-f]{8}\\)"));
    return re;
}

// A value that is a credential by its shape: what the secret rules find, or what Patterns::pathTemplate turns into a
// placeholder for a long random token, a hash, a UUID or an e-mail address (a reset or invite token, a session id, a
// signature, a person). Numbers, dates and words are not.
bool credentialShaped(const QString &raw) {
    if (raw.isEmpty() || raw.contains(maskRe()) || raw == QLatin1String("***")) return false;
    const QString v = QUrl::fromPercentEncoding(raw.toUtf8());
    int found = 0;
    Patterns::redact(v, &found);
    if (found > 0) return true;
    const QString t = Patterns::pathTemplate("/" + QString(v).replace('/', '_'));
    for (const char *ph : {"{uuid}", "{hex}", "{token}", "{email}"})
        if (t.contains(QLatin1String(ph))) return true;
    return false;
}

// A URL parameter whose name says its value is a credential (or a one-time code that works like one)
bool credentialParam(const QString &rawName) {
    const QString name = QUrl::fromPercentEncoding(rawName.toUtf8()).trimmed();
    static const QRegularExpression re("^(?:access_?token|id_?token|refresh_?token|api_?key|apikey|key|token|auth|authorization|sig|signature|"
                                       "session|session_?id|sid|jsessionid|phpsessid|aspsessionid\\w*|sessid|jwt|password|passwd|pwd|pass|secret|"
                                       "client_?secret|code|otp|ticket|saml_?request|saml_?response|assertion|client_?assertion|hmac|nonce_?str|"
                                       "x-amz-signature|x-amz-credential|x-amz-security-token|x-goog-signature|x-goog-credential|"
                                       "key-pair-id|policy)$",
                                       QRegularExpression::CaseInsensitiveOption);
    return re.match(name).hasMatch() || Patterns::sensitiveName(name);
}

// "name=value" parts separated by sep, each value masked when its name or its shape says it is a credential
QString maskParams(const QString &s, QChar sep) {
    QStringList out;
    for (const QString &part : s.split(sep)) {
        const qsizetype eq = part.indexOf('=');
        if (eq < 0) {
            out << (credentialShaped(part) ? Patterns::mask(part) : part);
            continue;
        }
        const QString value = part.mid(eq + 1);
        const bool hide = !value.isEmpty() && !value.contains(maskRe()) && (credentialParam(part.left(eq)) || credentialShaped(value));
        out << (hide ? part.left(eq + 1) + Patterns::mask(value) : part);
    }
    return out.join(sep);
}

// A value a call or a config key holds that reads as an address (absolute, relative or a template that builds one)
bool looksLikeAddress(const QString &v) {
    return v.contains(QLatin1String("://")) || v.startsWith('/') || v.startsWith(QLatin1String("./")) || v.startsWith(QLatin1String("../")) ||
           v.startsWith(QLatin1String("${")) || v.contains('?');
}

} // namespace

// --- shared with the tests ---------------------------------------------------------------------------------------

namespace Web {

QString scrub(const QString &text) { return Patterns::redactText(text); }

QString shownUrl(const QString &url) {
    if (url.isEmpty()) return url;
    QString head, rest = url;
    static const QRegularExpression scheme("^[A-Za-z][A-Za-z0-9+.-]*://");
    if (const auto m = scheme.match(url); m.hasMatch()) {
        const int a = int(m.capturedEnd());
        int e = a;
        while (e < url.size() && url[e] != '/' && url[e] != '?' && url[e] != '#') ++e;
        const QString authority = url.mid(a, e - a);
        const qsizetype at = authority.lastIndexOf('@');
        QString hostPort = authority.mid(at + 1);
        if (hostPort.toUtf8().size() != hostPort.size()) {
            // an internationalized host in its ASCII (xn--) form: what went on the wire, and what a scope entry names
            const qsizetype colon = hostPort.lastIndexOf(':');
            const QByteArray ace = QUrl::toAce(colon >= 0 ? hostPort.left(colon) : hostPort);
            if (!ace.isEmpty()) hostPort = QString::fromLatin1(ace).toLower() + (colon >= 0 ? hostPort.mid(colon) : QString());
        }
        head = url.left(a) + (at >= 0 ? "***@" : "") + hostPort;
        rest = url.mid(e);
    }
    QString query, fragment;
    bool hasQuery = false, hasFragment = false;
    if (const qsizetype h = rest.indexOf('#'); h >= 0) {
        fragment = rest.mid(h + 1);
        rest = rest.left(h);
        hasFragment = true;
    }
    if (const qsizetype q = rest.indexOf('?'); q >= 0) {
        query = rest.mid(q + 1);
        rest = rest.left(q);
        hasQuery = true;
    }
    QStringList segs = rest.split('/');
    for (QString &seg : segs) {
        // ";jsessionid=..." path parameters, and "name=value" segments, are parameters; the rest names a resource
        // unless its shape says it is a token
        const qsizetype semi = seg.indexOf(';');
        QString base = semi >= 0 ? seg.left(semi) : seg;
        const QString params = semi >= 0 ? seg.mid(semi + 1) : QString();
        if (base.contains('=')) base = maskParams(base, ';');
        else if (credentialShaped(base)) base = Patterns::mask(base);
        seg = base + (semi >= 0 ? ";" + maskParams(params, ';') : QString());
    }
    QString out = head + segs.join('/');
    if (hasQuery) out += "?" + maskParams(query, '&');
    if (hasFragment) {
        // "#access_token=...&state=..." (an OAuth answer) holds parameters; "#section-2" and "#/route" do not
        if (fragment.contains('=')) {
            const qsizetype q = fragment.indexOf('?');
            out += "#" + (q >= 0 ? fragment.left(q + 1) + maskParams(fragment.mid(q + 1), '&') : maskParams(fragment, '&'));
        } else {
            out += "#" + (credentialShaped(fragment) ? Patterns::mask(fragment) : fragment);
        }
    }
    // what the secret rules find anywhere else (a key inside a longer segment)
    return Patterns::redact(out);
}

QString sourcePath(const QString &original) {
    QString s = original;
    s.replace('\\', '/');
    // "webpack://", "file://", "http://host" (the host stays as the first folder), and drive letters ("C:")
    static const QRegularExpression scheme("^[A-Za-z][A-Za-z0-9+.-]*:(?://)?");
    for (int i = 0; i < 3; ++i) {
        const auto m = scheme.match(s);
        if (!m.hasMatch()) break;
        s = s.mid(m.capturedLength());
    }
    static const QRegularExpression invalid("[<>:\"|?*\\x00-\\x1f\\x7f]");
    static const QRegularExpression reserved("^(?:con|prn|aux|nul|com[0-9]|lpt[0-9])(?:\\..*)?$", QRegularExpression::CaseInsensitiveOption);
    QStringList out;
    for (QString seg : s.split('/')) {
        seg.replace(invalid, "_");
        seg = seg.trimmed();
        // Windows drops trailing dots and spaces, which would turn "..." or "a." into something else on disk
        while (!seg.isEmpty() && (seg.endsWith('.') || seg.endsWith(' '))) seg.chop(1);
        if (seg.isEmpty()) continue;   // "", ".", ".." and dot-only names all end here
        if (reserved.match(seg).hasMatch()) seg.prepend('_');
        // file systems count a name's bytes: 120 CJK characters are 360 of them
        seg = fitName(seg, kNameBytes, 120);
        out << seg;
    }
    if (out.size() > 32) out = out.mid(out.size() - 32);
    // and a whole path's: the deepest folders are what tells sources apart
    qsizetype bytes = -1;
    for (const QString &s : out) bytes += s.toUtf8().size() + 1;
    while (out.size() > 1 && bytes > 2000) bytes -= out.takeFirst().toUtf8().size() + 1;
    return out.join('/');
}

} // namespace Web

namespace {

// --- HAR route inventory -----------------------------------------------------------------------------------------

using Headers = QList<QPair<QString, QString>>;   // lower-case name, value

Headers harHeaders(const QJsonValue &v) {
    Headers h;
    for (const QJsonValue &x : v.toArray()) {
        const QJsonObject o = x.toObject();
        h << qMakePair(o["name"].toString().trimmed().toLower(), o["value"].toString());
    }
    return h;
}

QString headerValue(const Headers &h, const QString &name) {
    for (const auto &[n, v] : h)
        if (n == name) return v;
    return {};
}

// Headers that carry credentials by convention, besides Authorization and Cookie. Only their names are ever kept.
bool credentialHeader(const QString &lowerName) {
    if (lowerName.startsWith("sec-") || lowerName.startsWith("access-control-") || lowerName == "www-authenticate" || lowerName == "proxy-authenticate")
        return false;
    static const QRegularExpression re("api[-_]?key|apikey|token|secret|session|csrf|xsrf|signature|credential|auth");
    return re.match(lowerName).hasMatch();
}

bool credentialQueryName(const QString &name) {
    static const QRegularExpression re("^(?:access_?token|id_?token|refresh_?token|api_?key|apikey|key|token|auth|authorization|sig|signature|"
                                       "session|session_?id|sid|jwt|password|passwd|pwd|secret|client_?secret|x-amz-signature|"
                                       "x-amz-credential|x-amz-security-token)$",
                                       QRegularExpression::CaseInsensitiveOption);
    return re.match(name).hasMatch();
}

// "Bearer", "Basic", "Digest": the scheme of an Authorization value, never what follows it
QString authScheme(const QString &value) {
    const QString v = value.trimmed();
    const int sp = v.indexOf(' ');
    if (sp <= 0) return "(no scheme)";
    static const QRegularExpression scheme("^[A-Za-z][A-Za-z0-9._-]{0,29}$");
    const QString s = v.left(sp);
    return scheme.match(s).hasMatch() ? s : "(unrecognized)";
}

bool cookieToken(const QString &name) {
    static const QRegularExpression token("^[!#$%&'*+.^_`|~0-9A-Za-z-]{1,100}$");
    return token.match(name).hasMatch();
}

QStringList cookieNames(const QString &header) {
    QStringList out;
    for (const QString &part : header.split(';')) {
        const QString name = part.section('=', 0, 0).trimmed();
        if (part.contains('=') && cookieToken(name)) out << name;
    }
    return out;
}

QString setCookieName(const QString &line) {
    const QString first = line.section(';', 0, 0);
    const QString name = first.section('=', 0, 0).trimmed();
    return first.contains('=') && cookieToken(name) ? name : QString();
}

QString mimeOf(const QString &s) { return cleanName(s.section(';', 0, 0).trimmed().toLower(), 100); }

// A URL's host as it went on the wire: an internationalized name in its ASCII (xn--) form. QUrl::host() by default
// gives the Unicode form for the top-level domains on Qt's list (bücher.de, but xn--bcher-kva.example), which no
// scope entry matches (Case::hostInScope refuses non-ASCII names) and which is not what was sent.
QString wireHost(const QUrl &u) { return u.host(QUrl::FullyEncoded).toLower(); }

QString hostKey(const QUrl &u) {
    QString h = wireHost(u);
    if (h.contains(':')) h = "[" + h + "]";
    const QString scheme = u.scheme().toLower();
    const int def = (scheme == "https" || scheme == "wss") ? 443 : (scheme == "http" || scheme == "ws") ? 80 : -1;
    if (u.port() > 0 && u.port() != def) h += ":" + QString::number(u.port());
    return h;
}

bool hostFilterMatches(const QString &host, QString filter) {
    filter = filter.trimmed().toLower();
    if (filter.contains("://")) filter = hostKey(QUrl(filter));
    else if (filter.toUtf8().size() != filter.size()) {
        // a filter written in Unicode matches the hosts' xn-- form
        const bool wild = filter.startsWith("*.");
        const QString ace = QString::fromLatin1(QUrl::toAce(wild ? filter.mid(2) : filter));
        if (!ace.isEmpty()) filter = (wild ? "*." : "") + ace;
    }
    const QString bare = host.startsWith('[') ? host.mid(1, host.indexOf(']') - 1) : host.section(':', 0, 0);
    if (filter.startsWith("*.")) return bare.endsWith(filter.mid(1));
    return host == filter || bare == filter;
}

struct Op {
    QString type, name;
    int count = 0;
    bool persisted = false;
    Names variables;
};

struct Route {
    QString host, method, path;
    int count = 0, wsUpgrades = 0, wsSent = 0, wsReceived = 0;
    bool websocket = false;
    Names schemes{5}, types{20}, query, bodyTypes{10}, bodyKeys, authSchemes{10}, cookies, authHeaders{20}, queryAuth{20}, setCookies;
    QMap<QString, QList<QJsonObject>> cookieAttrs;   // cookie name -> the distinct attribute sets it was given
    QMap<QString, int> statuses;
    Seen seen;
    QList<Op> ops;
    QList<int> entries;
    int dropped() const {
        return schemes.dropped + types.dropped + query.dropped + bodyTypes.dropped + bodyKeys.dropped + authSchemes.dropped + cookies.dropped +
               authHeaders.dropped + queryAuth.dropped + setCookies.dropped;
    }
};

QString sameSite(const QString &v) {
    const QString l = v.trimmed().toLower();
    if (l == "strict") return "Strict";
    if (l == "lax") return "Lax";
    if (l == "none") return "None";
    return cleanName(v, 20);
}

// What a Set-Cookie line says about its cookie, never its value: the attributes session findings rest on (Secure,
// HttpOnly, SameSite, scope and lifetime; WSTG-SESS-02)
QJsonObject cookieAttributes(const QString &line) {
    QJsonObject o{{"secure", false}, {"httponly", false}};
    const QStringList parts = line.split(';');
    for (int i = 1; i < parts.size(); ++i) {
        const QString a = parts[i].trimmed();
        const QString name = a.section('=', 0, 0).trimmed().toLower();
        const QString value = cleanName(a.section('=', 1).trimmed(), 100);
        if (name == "secure") o["secure"] = true;
        else if (name == "httponly") o["httponly"] = true;
        else if (name == "samesite") o["samesite"] = sameSite(value);
        else if (name == "path") o["path"] = Web::shownUrl(value);
        else if (name == "domain") o["domain"] = value.toLower();
        else if (name == "max-age") o["max_age"] = cleanName(value, 20);
        else if (name == "expires") o["expires"] = true;
        else if (name == "partitioned") o["partitioned"] = true;
    }
    return o;
}

// The same from a HAR cookie object ({name, value, path, domain, expires, httpOnly, secure, sameSite})
QJsonObject harCookieAttributes(const QJsonObject &ck) {
    QJsonObject o{{"secure", ck["secure"].toBool()}, {"httponly", ck["httpOnly"].toBool()}};
    if (!ck["sameSite"].toString().isEmpty()) o["samesite"] = sameSite(ck["sameSite"].toString());
    if (!ck["path"].toString().isEmpty()) o["path"] = Web::shownUrl(cleanName(ck["path"].toString(), 100));
    if (!ck["domain"].toString().isEmpty()) o["domain"] = cleanName(ck["domain"].toString(), 100).toLower();
    if (!ck["expires"].isNull() && !ck["expires"].isUndefined() && !ck["expires"].toString().isEmpty()) o["expires"] = true;
    return o;
}

void addCookieAttributes(Route &r, const QString &name, const QJsonObject &attrs) {
    if (name.isEmpty() || (!r.cookieAttrs.contains(name) && r.cookieAttrs.size() >= kNames)) return;
    QList<QJsonObject> &l = r.cookieAttrs[name];
    if (!l.contains(attrs) && l.size() < 5) l << attrs;
}

// "HttpOnly; SameSite=Lax; Path=/; no Secure"
QString cookieAttributesText(const QJsonObject &a) {
    QStringList l;
    l << (a["secure"].toBool() ? "Secure" : "no Secure") << (a["httponly"].toBool() ? "HttpOnly" : "no HttpOnly");
    l << (a.contains("samesite") ? "SameSite=" + a["samesite"].toString() : QString("no SameSite"));
    if (a.contains("path")) l << "Path=" + a["path"].toString();
    if (a.contains("domain")) l << "Domain=" + a["domain"].toString();
    if (a.contains("max_age")) l << "Max-Age=" + a["max_age"].toString();
    if (a["expires"].toBool()) l << "Expires";
    if (a["partitioned"].toBool()) l << "Partitioned";
    return l.join("; ");
}

struct HostStats {
    int requests = 0;
    QSet<QString> routes;
    Names ips{20}, schemes{5};
    QMap<QString, int> statuses;
    Seen seen;
};

QString graphqlName(const QString &s) {
    static const QRegularExpression ident("^[A-Za-z_][A-Za-z0-9_]{0,99}$");
    if (s.isEmpty()) return "(anonymous)";
    return ident.match(s).hasMatch() ? s : "(invalid name)";
}

// A GraphQL request body ({"query", "operationName", "variables", "extensions"}): the operation's type and name and
// the names of its variables, never their values.
void graphqlOp(const QJsonObject &o, Route &r) {
    const QString query = o["query"].toString();
    QString name = o["operationName"].toString();
    const bool persisted = o["extensions"].toObject().contains("persistedQuery");
    if (query.isEmpty() && name.isEmpty() && !persisted) return;
    // definitions start the document or follow a closing brace; "query" inside a selection ("search(query: $q)") is not one
    static const QRegularExpression def("(?:^|\\})\\s*(query|mutation|subscription)\\b\\s*([A-Za-z_][A-Za-z0-9_]*)?");
    QString type, firstType, firstName;
    for (auto it = def.globalMatch(query); it.hasNext();) {
        const auto m = it.next();
        if (firstType.isEmpty()) { firstType = m.captured(1); firstName = m.captured(2); }
        if (!name.isEmpty() && m.captured(2) == name) { type = m.captured(1); break; }
    }
    if (type.isEmpty()) type = firstType;
    if (name.isEmpty()) name = firstName;
    if (type.isEmpty()) type = query.trimmed().startsWith('{') ? "query" : "unknown";
    name = graphqlName(name);
    Op *op = nullptr;
    for (Op &x : r.ops)
        if (x.type == type && x.name == name) op = &x;
    if (!op) {
        if (r.ops.size() >= kNames) return;
        Op added;
        added.type = type;
        added.name = name;
        r.ops << added;
        op = &r.ops.last();
    }
    ++op->count;
    op->persisted = op->persisted || persisted;
    const QJsonObject vars = o["variables"].toObject();
    for (auto it = vars.begin(); it != vars.end(); ++it) op->variables.add(graphqlName(it.key()));
}

void requestBody(const QJsonObject &post, Route &r) {
    if (post.isEmpty()) return;
    const QString mime = mimeOf(post["mimeType"].toString());
    const QString text = post["text"].toString().trimmed();
    if (text.isEmpty() && post["params"].toArray().isEmpty()) return;
    r.bodyTypes.add(mime.isEmpty() ? "unknown" : mime);
    for (const QJsonValue &v : post["params"].toArray()) r.bodyKeys.add(cleanName(v.toObject()["name"].toString()));
    if (mime.contains("json") || text.startsWith('{') || text.startsWith('[')) {
        const QJsonDocument d = QJsonDocument::fromJson(text.toUtf8());
        if (d.isObject()) {
            for (const QString &k : d.object().keys()) r.bodyKeys.add(cleanName(k));
            graphqlOp(d.object(), r);
        } else if (d.isArray()) {
            // batched requests (GraphQL batches, JSON-RPC): the keys of the first element, every element's operation
            const QJsonArray a = d.array();
            for (int i = 0; i < a.size() && i < 100; ++i) {
                if (!a[i].isObject()) continue;
                if (i == 0)
                    for (const QString &k : a[i].toObject().keys()) r.bodyKeys.add("[]." + cleanName(k));
                graphqlOp(a[i].toObject(), r);
            }
        }
    } else if (mime.contains("x-www-form-urlencoded") && post["params"].toArray().isEmpty()) {
        for (const auto &kv : QUrlQuery(text).queryItems()) r.bodyKeys.add(cleanName(kv.first));
    }
}

QJsonObject statusesJson(const QMap<QString, int> &m) {
    QJsonObject o;
    for (auto it = m.begin(); it != m.end(); ++it) o[it.key()] = it.value();
    return o;
}

QJsonObject routeJson(const Route &r, bool inScope) {
    QJsonObject auth{{"schemes", r.authSchemes.json()}, {"cookies", r.cookies.json()}, {"headers", r.authHeaders.json()}, {"query", r.queryAuth.json()}};
    QJsonArray entries;
    for (const int e : r.entries) entries << e;
    QJsonObject o{{"host", r.host}, {"method", r.method}, {"path", r.path}, {"in_scope", inScope}, {"count", r.count},
                  {"schemes", r.schemes.json()}, {"statuses", statusesJson(r.statuses)}, {"response_types", r.types.json()},
                  {"query_params", r.query.json()}, {"body_types", r.bodyTypes.json()}, {"body_keys", r.bodyKeys.json()},
                  {"auth", auth}, {"sets_cookies", r.setCookies.json()}, {"first_seen", r.seen.firstS}, {"last_seen", r.seen.lastS},
                  {"entries", entries}};
    if (!r.ops.isEmpty()) {
        QJsonArray ops;
        for (const Op &op : r.ops) {
            QJsonObject x{{"type", op.type}, {"name", keyName(op.name)}, {"count", op.count}, {"variables", op.variables.json()}};
            if (op.persisted) x["persisted"] = true;
            ops << x;
        }
        o["graphql"] = ops;
    }
    if (r.websocket) o["websocket"] = QJsonObject{{"upgrades", r.wsUpgrades}, {"sent", r.wsSent}, {"received", r.wsReceived}};
    if (!r.cookieAttrs.isEmpty()) {
        QJsonObject attrs;
        for (auto it = r.cookieAttrs.begin(); it != r.cookieAttrs.end(); ++it) {
            QJsonArray variants;
            for (const QJsonObject &a : it.value()) variants << a;
            attrs[keyName(it.key())] = variants;
        }
        o["set_cookie_attributes"] = attrs;
    }
    if (r.dropped() > 0) o["names_dropped"] = r.dropped();
    return o;
}

QJsonObject harRoutes(const QString &text, const QString &id, const Case &c, const QString &hostFilter) {
    QJsonParseError err;
    const QJsonDocument d = QJsonDocument::fromJson(text.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError)
        throw Error(id + " is not a HAR file: " + err.errorString() + " at byte " + QString::number(err.offset));
    const QJsonObject log = d.object()["log"].toObject();
    if (!log["entries"].isArray()) throw Error(id + " is not a HAR file: it has no log.entries");
    const QJsonArray entries = log["entries"].toArray();
    QMap<QString, Route> routes;
    QMap<QString, HostStats> hosts;
    int skipped = 0, filtered = 0;
    for (int i = 0; i < entries.size(); ++i) {
        const QJsonObject e = entries[i].toObject();
        const QJsonObject req = e["request"].toObject(), resp = e["response"].toObject();
        const QUrl url(req["url"].toString());
        if (!url.isValid() || wireHost(url).isEmpty()) { ++skipped; continue; }
        const QString host = hostKey(url);
        if (!hostFilter.isEmpty() && !hostFilterMatches(host, hostFilter)) { ++filtered; continue; }
        QString method = cleanName(req["method"].toString(), 20).toUpper();
        if (method.isEmpty()) method = "GET";
        QString path = Patterns::pathTemplate(url.path());
        if (path.isEmpty()) path = "/";
        path = Web::scrub(cleanName(path, 300));
        const QString key = host + '\x1f' + method + '\x1f' + path;
        Route &r = routes[key];
        if (r.count == 0) { r.host = host; r.method = method; r.path = path; }
        ++r.count;
        if (r.entries.size() < kNames) r.entries << i;
        r.schemes.add(url.scheme().toLower());
        const QString when = e["startedDateTime"].toString();
        r.seen.add(when);
        const int status = resp["status"].toInt();
        ++r.statuses[QString::number(status)];

        const Headers respHeaders = harHeaders(resp["headers"]);
        QString type = mimeOf(resp["content"].toObject()["mimeType"].toString());
        if (type.isEmpty()) type = mimeOf(headerValue(respHeaders, "content-type"));
        if (!type.isEmpty() && type != "x-unknown") r.types.add(type);

        for (const auto &kv : QUrlQuery(url).queryItems()) {
            const QString n = cleanName(kv.first);
            r.query.add(n);
            if (credentialQueryName(n)) r.queryAuth.add(n);
        }
        for (const auto &[n, v] : harHeaders(req["headers"])) {
            if (n.startsWith(':')) continue;   // HTTP/2 pseudo-headers
            if (n == "authorization") r.authSchemes.add(authScheme(v));
            else if (n == "proxy-authorization") r.authSchemes.add("proxy " + authScheme(v));
            else if (n == "cookie") {
                for (const QString &name : cookieNames(v)) r.cookies.add(name);
            } else if (credentialHeader(n)) r.authHeaders.add(cleanName(n));
        }
        for (const QJsonValue &ck : req["cookies"].toArray()) {
            const QString name = ck.toObject()["name"].toString();
            if (cookieToken(name)) r.cookies.add(name);
        }
        QSet<QString> fromHeaders;
        for (const auto &[n, v] : respHeaders)
            if (n == "set-cookie")
                for (const QString &line : v.split('\n')) {
                    const QString name = setCookieName(line);
                    r.setCookies.add(name);
                    if (name.isEmpty()) continue;
                    fromHeaders.insert(name);
                    addCookieAttributes(r, name, cookieAttributes(line));
                }
        for (const QJsonValue &ck : resp["cookies"].toArray()) {
            const QString name = ck.toObject()["name"].toString();
            if (!cookieToken(name)) continue;
            r.setCookies.add(name);
            // the header line, when the HAR has it, says exactly what the server sent; the object is the HAR tool's reading
            if (!fromHeaders.contains(name)) addCookieAttributes(r, name, harCookieAttributes(ck.toObject()));
        }
        requestBody(req["postData"].toObject(), r);

        const QJsonArray ws = e["_webSocketMessages"].toArray();
        if (status == 101 || !ws.isEmpty() || e["_resourceType"].toString() == "websocket") {
            r.websocket = true;
            if (status == 101) ++r.wsUpgrades;
            for (const QJsonValue &m : ws) {
                const QString t = m.toObject()["type"].toString();
                if (t == "send") ++r.wsSent;
                else if (t == "receive") ++r.wsReceived;
            }
        }

        HostStats &h = hosts[host];
        ++h.requests;
        h.routes.insert(key);
        h.schemes.add(url.scheme().toLower());
        QString ip = e["serverIPAddress"].toString();
        ip.remove('[').remove(']');
        if (!ip.isEmpty()) h.ips.add(cleanName(ip, 60));
        ++h.statuses[QString::number(status)];
        h.seen.add(when);
    }

    QList<const Route *> sorted;
    for (const Route &r : routes) sorted << &r;
    std::sort(sorted.begin(), sorted.end(), [](const Route *a, const Route *b) {
        return std::tie(a->host, a->path, a->method) < std::tie(b->host, b->path, b->method);
    });
    QHash<QString, bool> inScope;
    for (auto it = hosts.begin(); it != hosts.end(); ++it) inScope[it.key()] = c.hostInScope(it.key());
    QJsonArray routeArr;
    int counted = 0, ops = 0, sockets = 0;
    for (const Route *r : sorted) {
        routeArr << routeJson(*r, inScope[r->host]);
        counted += r->count;
        ops += r->ops.size();
        sockets += r->websocket ? 1 : 0;
    }
    QJsonArray hostArr;
    int outOfScope = 0;
    for (auto it = hosts.begin(); it != hosts.end(); ++it) {
        const HostStats &h = it.value();
        hostArr << QJsonObject{{"host", it.key()}, {"requests", h.requests}, {"routes", int(h.routes.size())}, {"in_scope", inScope[it.key()]},
                               {"ips", h.ips.json()}, {"schemes", h.schemes.json()}, {"statuses", statusesJson(h.statuses)},
                               {"first_seen", h.seen.firstS}, {"last_seen", h.seen.lastS}};
        outOfScope += inScope[it.key()] ? 0 : 1;
    }
    const QJsonObject creator = log["creator"].toObject(), browser = log["browser"].toObject();
    QJsonObject har{{"version", cleanName(log["version"].toString(), 20)},
                    {"creator", cleanName(creator["name"].toString() + " " + creator["version"].toString(), 100)}};
    if (!browser.isEmpty()) har["browser"] = cleanName(browser["name"].toString() + " " + browser["version"].toString(), 100);
    return {{"input", id}, {"har", har}, {"host_filter", hostFilter}, {"entries", int(entries.size())},
            {"requests", counted}, {"skipped_without_host", skipped}, {"filtered_out", filtered}, {"out_of_scope_hosts", outOfScope},
            {"graphql_operations", ops}, {"websocket_routes", sockets}, {"hosts", hostArr}, {"routes", routeArr}};
}

QString joined(const QJsonValue &a, const QString &prefix = {}) {
    QStringList l;
    for (const QJsonValue &v : a.toArray()) l << prefix + v.toString();
    return l.join(", ");
}

QByteArray routesMarkdown(const QJsonObject &doc) {
    QString s = "# Route inventory of " + doc["input"].toString() + "\n\n";
    s += QString("%1 entries, %2 requests mapped, %3 routes on %4 hosts (%5 out of scope). Captured by %6. Values of credentials, "
                 "cookies, query parameters and bodies are not recorded here; the HAR (evidence %7) holds them.\n\n")
             .arg(doc["entries"].toInt()).arg(doc["requests"].toInt()).arg(doc["routes"].toArray().size()).arg(doc["hosts"].toArray().size())
             .arg(doc["out_of_scope_hosts"].toInt()).arg(md(doc["har"].toObject()["creator"].toString())).arg(doc["input"].toString());
    if (!doc["host_filter"].toString().isEmpty()) s += "Only host " + md(doc["host_filter"].toString()) + ".\n\n";
    s += "## Hosts\n\n| Host | Scope | Requests | Routes | IPs | First seen | Last seen |\n|---|---|---|---|---|---|---|\n";
    for (const QJsonValue &v : doc["hosts"].toArray()) {
        const QJsonObject h = v.toObject();
        s += QString("| %1 | %2 | %3 | %4 | %5 | %6 | %7 |\n").arg(md(h["host"].toString()), h["in_scope"].toBool() ? "in" : "**out**")
                 .arg(h["requests"].toInt()).arg(h["routes"].toInt()).arg(md(joined(h["ips"])), md(h["first_seen"].toString()), md(h["last_seen"].toString()));
    }
    QString host;
    for (const QJsonValue &v : doc["routes"].toArray()) {
        const QJsonObject r = v.toObject();
        if (r["host"].toString() != host) {
            host = r["host"].toString();
            s += "\n## " + md(host) + (r["in_scope"].toBool() ? "" : " (out of scope)") +
                 "\n\n| Method | Path | Count | Status | Response types | Query | Body | Auth | Notes |\n|---|---|---|---|---|---|---|---|---|\n";
        }
        QStringList status;
        const QJsonObject st = r["statuses"].toObject();
        for (auto it = st.begin(); it != st.end(); ++it) status << it.key() + "×" + QString::number(it.value().toInt());
        const QJsonObject a = r["auth"].toObject();
        QStringList auth;
        for (const QString &part : {joined(a["schemes"]), joined(a["cookies"], "cookie "), joined(a["headers"], "header "), joined(a["query"], "query ")})
            if (!part.isEmpty()) auth << part;
        QStringList notes;
        for (const QJsonValue &op : r["graphql"].toArray()) notes << "GraphQL " + op.toObject()["type"].toString() + " " + op.toObject()["name"].toString();
        if (r.contains("websocket")) {
            const QJsonObject w = r["websocket"].toObject();
            notes << QString("WebSocket (%1 sent, %2 received)").arg(w["sent"].toInt()).arg(w["received"].toInt());
        }
        if (!r["sets_cookies"].toArray().isEmpty()) {
            QStringList set;
            const QJsonObject attrs = r["set_cookie_attributes"].toObject();
            for (const QJsonValue &v : r["sets_cookies"].toArray()) {
                QStringList variants;
                for (const QJsonValue &a : attrs[v.toString()].toArray()) variants << cookieAttributesText(a.toObject());
                set << v.toString() + (variants.isEmpty() ? QString() : " (" + variants.join(" | ") + ")");
            }
            notes << "sets " + set.join(", ");
        }
        QString body = joined(r["body_types"]);
        if (!r["body_keys"].toArray().isEmpty()) body += (body.isEmpty() ? "" : ": ") + joined(r["body_keys"]);
        s += QString("| %1 | `%2` | %3 | %4 | %5 | %6 | %7 | %8 | %9 |\n")
                 .arg(md(r["method"].toString()), md(r["path"].toString(), 300)).arg(r["count"].toInt())
                 .arg(status.join(' '), md(joined(r["response_types"])), md(joined(r["query_params"])), md(body, 300), md(auth.join("; "), 300),
                      md(notes.join("; "), 1000));
    }
    return s.toUtf8();
}

QJsonObject compactRoute(const QJsonObject &r) {
    QJsonObject o{{"host", r["host"]}, {"method", r["method"]}, {"path", r["path"]}, {"count", r["count"]}, {"statuses", r["statuses"]},
                  {"in_scope", r["in_scope"]}};
    const QJsonObject a = r["auth"].toObject();
    QStringList auth;
    for (const QJsonValue &v : a["schemes"].toArray()) auth << v.toString();
    for (const QJsonValue &v : a["cookies"].toArray()) auth << "cookie:" + v.toString();
    for (const QJsonValue &v : a["headers"].toArray()) auth << "header:" + v.toString();
    for (const QJsonValue &v : a["query"].toArray()) auth << "query:" + v.toString();
    if (!auth.isEmpty()) o["auth"] = QJsonArray::fromStringList(auth);
    if (r.contains("graphql")) {
        QStringList ops;
        for (const QJsonValue &op : r["graphql"].toArray()) ops << op.toObject()["type"].toString() + " " + op.toObject()["name"].toString();
        o["graphql"] = QJsonArray::fromStringList(ops);
    }
    if (r.contains("websocket")) o["websocket"] = true;
    return o;
}

QJsonObject routesSummary(const QJsonObject &doc, const QString &derivedId, const QString &dir, int limit) {
    QJsonArray routes = doc["routes"].toArray();
    QList<int> order;
    for (int i = 0; i < routes.size(); ++i) order << i;
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return routes[a].toObject()["count"].toInt() > routes[b].toObject()["count"].toInt(); });
    QJsonArray top;
    for (int i = 0; i < order.size() && i < limit; ++i) top << compactRoute(routes[order[i]].toObject());
    QJsonArray hostsIn = doc["hosts"].toArray();
    QList<int> horder;
    for (int i = 0; i < hostsIn.size(); ++i) horder << i;
    std::stable_sort(horder.begin(), horder.end(), [&](int a, int b) { return hostsIn[a].toObject()["requests"].toInt() > hostsIn[b].toObject()["requests"].toInt(); });
    QJsonArray hosts;
    for (int i = 0; i < horder.size() && i < limit; ++i) {
        const QJsonObject h = hostsIn[horder[i]].toObject();
        hosts << QJsonObject{{"host", h["host"]}, {"requests", h["requests"]}, {"routes", h["routes"]}, {"in_scope", h["in_scope"]}};
    }
    QJsonObject out{{"derived", derivedId}, {"input", doc["input"]}, {"entries", doc["entries"]}, {"requests", doc["requests"]},
                    {"total_routes", int(routes.size())}, {"total_hosts", int(hostsIn.size())}, {"out_of_scope_hosts", doc["out_of_scope_hosts"]},
                    {"graphql_operations", doc["graphql_operations"]}, {"websocket_routes", doc["websocket_routes"]},
                    {"hosts", hosts}, {"routes", top}, {"truncated", std::max(0, int(routes.size()) - limit)}, {"see", dir + "/routes.json"}};
    if (hostsIn.size() > limit) out["hosts_truncated"] = int(hostsIn.size()) - limit;
    if (!doc["host_filter"].toString().isEmpty()) out["host_filter"] = doc["host_filter"];
    return out;
}

QJsonObject runRoutes(const QJsonObject &p, Ctx &ctx) {
    Case &c = ctx.kase();
    const QString id = evidenceParam(p, ctx, {{"method", "HAR import"}});
    const QString host = p["host"].toString().trimmed().toLower();
    const QJsonObject options{{"host_filter", host}, {"scope_key", scopeKey(c)}};
    const int limit = limitParam(p);
    if (!forceParam(p)) {
        const QJsonObject d = reusable(c, "routes", "web.routes", id, options, "routes.json");
        if (!d.isEmpty()) {
            const QString dir = c.derivedDir(d["id"].toString());
            QJsonObject out = routesSummary(readJsonFile(dir + "/routes.json"), d["id"].toString(), dir, limit);
            out["reused"] = true;
            return out;
        }
    }
    const QJsonObject doc = harRoutes(readEvidenceText(c, id), id, c, host);
    const QString dir = c.beginDerived("routes", derivedMeta(id, "web.routes", "web.routes evidence=" + id + (host.isEmpty() ? "" : " host=" + cleanName(host, 300)), options));
    const QJsonObject sealed = sealOrFail(c, dir, ctx.actor, [&] {
        writeFile(dir + "/routes.json", jsonBytes(doc));
        writeFile(dir + "/routes.md", routesMarkdown(doc));
        return QString("%1 routes on %2 hosts from %3 requests in %4").arg(doc["routes"].toArray().size()).arg(doc["hosts"].toArray().size())
            .arg(doc["requests"].toInt()).arg(id);
    });
    return routesSummary(doc, sealed["id"].toString(), dir, limit);
}

// --- acquisition -------------------------------------------------------------------------------------------------

struct HeaderLine {
    QString name, value;
};

// Why a header value cannot go on one header line as given ("" when it can): a line break would start another header
// (or the body), and other control characters are not header text either. Tabs are.
QString headerValueProblem(const QString &v) {
    if (v.contains('\r') || v.contains('\n')) return "holds a line break";
    for (const QChar ch : v)
        if ((ch.unicode() < 0x20 && ch != '\t') || ch.unicode() == 0x7f) return "holds a control character";
    return {};
}

QList<HeaderLine> requestHeaders(const QJsonObject &p, const Ctx &ctx) {
    QStringList lines;
    const QJsonValue v = p["headers"];
    // not strList: a header value may hold commas ("Accept: a, b")
    if (v.isArray()) {
        for (const QJsonValue &x : v.toArray()) lines << x.toString();
    } else if (v.isString()) {
        lines = v.toString().split('\n');
    }
    if (p.contains("headers_file")) lines += QString::fromUtf8(readRegular(absPath(ctx, p["headers_file"].toString()), kMaxHeadersFile, "headers_file")).split('\n');
    static const QRegularExpression name("^[!#$%&'*+.^_`|~0-9A-Za-z-]{1,100}$");
    QList<HeaderLine> out;
    int n = 0;
    for (QString l : lines) {
        ++n;
        if (l.endsWith('\r')) l.chop(1);
        if (l.trimmed().isEmpty()) continue;
        const int colon = l.indexOf(':');
        const QString key = colon > 0 ? l.left(colon).trimmed() : QString();
        const QString val = l.mid(colon + 1).trimmed();
        // the line itself is never echoed: it may hold a credential
        if (!name.match(key).hasMatch()) throw Error(QString("header %1 is not \"Name: value\"").arg(n));
        const QString problem = headerValueProblem(val);
        if (!problem.isEmpty()) throw Error("header " + key + " " + problem);
        // "Name:" makes curl drop its own header of that name and send none: the request would not be what it says
        if (val.isEmpty()) throw Error("header " + key + " has no value: curl would send no " + key + " header at all; give it a value");
        out << HeaderLine{key, val};
    }
    return out;
}

// A request header value fit for the record. The caller chose these headers, so any of them may carry a credential:
// the values of headers known to carry none (Accept, User-Agent, ...) stay, redacted as text, and every other value
// is masked (the rule Patterns::redactJson applies to headers). The common credentials keep their shape: the scheme
// of an Authorization, the names of cookies.
QString recordedRequestHeader(const QString &lowerName, const QString &value) {
    if (lowerName == "authorization" || lowerName == "proxy-authorization") {
        const QString scheme = authScheme(value);
        if (scheme.startsWith('(')) return Patterns::mask(value);
        return scheme + " " + Patterns::mask(value.trimmed().section(' ', 1).trimmed());
    }
    if (lowerName == "cookie") {
        QStringList parts;
        for (const QString &part : value.split(';')) {
            const QString n = part.section('=', 0, 0).trimmed();
            parts << (part.contains('=') && cookieToken(n) ? keyName(n) + "=" + Patterns::mask(part.section('=', 1)) : Patterns::mask(part.trimmed()));
        }
        return parts.join("; ");
    }
    return Patterns::redactJson(QJsonObject{{lowerName, value}}, "headers").toObject()[lowerName].toString();
}

// A response header value fit for the record. What a server says about itself (Server, Location, Content-Security-
// Policy, ...) is what an examiner reads, so values stay, redacted as text, except those of headers that carry
// credentials by name (Set-Cookie keeps its cookie's name and attributes, X-Auth-Token and the like are masked).
QString recordedResponseHeader(const QString &lowerName, const QString &value) {
    if (lowerName == "set-cookie") {
        const QString first = value.section(';', 0, 0);
        const QString attrs = value.section(';', 1);
        const QString n = setCookieName(value);
        return (n.isEmpty() ? Patterns::mask(first) : keyName(n) + "=" + Patterns::mask(first.section('=', 1))) +
               (attrs.isEmpty() ? QString() : ";" + Web::scrub(attrs));
    }
    if (lowerName == "authorization" || lowerName == "proxy-authorization" || credentialHeader(lowerName) || Patterns::sensitiveName(lowerName))
        return Patterns::mask(value);
    return Web::scrub(value);
}

void addHeader(QJsonObject &o, const QString &name, const QString &value) {
    if (!o.contains(name)) { o[name] = value; return; }
    QJsonArray a = o[name].isArray() ? o[name].toArray() : QJsonArray{o[name]};
    a << value;
    o[name] = a;
}

struct ResponseHead {
    QString statusLine;
    QJsonObject headers;   // lower-case name -> value (array when repeated), credentials masked
};

// The last header block that curl -D wrote (an interim 100 Continue or a proxy's CONNECT answer come before it)
ResponseHead parseHead(const QByteArray &data) {
    QString text = QString::fromLatin1(data);   // HTTP header bytes are Latin-1
    text.replace("\r\n", "\n");
    QString last;
    for (const QString &block : text.split("\n\n"))
        if (!block.trimmed().isEmpty()) last = block;
    ResponseHead h;
    const QStringList lines = last.split('\n');
    for (int i = 0; i < lines.size(); ++i) {
        const QString l = lines[i].trimmed();
        if (l.isEmpty()) continue;
        if (i == 0) { h.statusLine = cleanName(l, 200); continue; }
        const int colon = l.indexOf(':');
        if (colon <= 0) continue;
        const QString n = cleanName(l.left(colon).trimmed().toLower());
        addHeader(h.headers, n, recordedResponseHeader(n, cleanName(l.mid(colon + 1).trimmed(), 8000)));
    }
    return h;
}

// '@' in the authority of a URL: user info, a credential or another host in disguise ("http://a.example@b.example/")
bool hasUserInfo(const QString &url) {
    const qsizetype scheme = url.indexOf(QLatin1String("://"));
    const qsizetype a = scheme < 0 ? 0 : scheme + 3;
    qsizetype e = a;
    while (e < url.size() && url[e] != '/' && url[e] != '?' && url[e] != '#') ++e;
    return url.mid(a, e - a).contains('@');
}

// A path segment that is a credential (a reset or invite token, a session id, a JWT, an e-mail address) or that the
// full redaction changes: it names no file, since the evidence record, the file name on disk and the custody log
// would all carry it
bool credentialSegment(const QString &seg) { return !seg.isEmpty() && (Patterns::redactText(seg) != seg || credentialShaped(seg)); }

// The evidence file name for a response: the URL's last path segment without its path parameters (";jsessionid=..."),
// with an extension from the content type when it has none; "response" when the segment is a credential. An answer
// that is not a success is named for what it is ("404 sitemap.xml"): a 404 page is not the sitemap. The name fits
// file systems (kNameBytes, kNameChars) with room for the suffixes of its child evidence.
QString evidenceNameFor(const QUrl &url, const QString &contentType, int status) {
    QString seg = url.path(QUrl::FullyDecoded).section('/', -1).section(';', 0, 0);
    if (credentialSegment(seg)) seg = "response";
    if (seg.isEmpty()) {
        seg = "index.html";
    } else if (!seg.contains('.')) {
        const QString t = contentType.section(';', 0, 0).trimmed().toLower();
        if (t == "text/html") seg += ".html";
        else if (t.contains("json")) seg += ".json";
        else if (t.contains("javascript")) seg += ".js";
        else if (t == "text/css") seg += ".css";
        else if (t.contains("xml")) seg += ".xml";
    }
    QString name = fitName(safeName(seg));
    if (status < 200 || status > 299) name = fitName(QString::number(status) + " " + name);
    return safeName(name);
}

// A proxy the caller names for the request (proxy=): it receives the request, its headers and their credentials, so
// it is a target like any other and must be in scope. Never one from the environment.
struct Proxy {
    QString url;        // "http://127.0.0.1:8080", as curl is given it
    QString hostPort;   // "127.0.0.1:8080"
};

Proxy proxyParam(const QJsonObject &p, const Case &c) {
    QString v = p["proxy"].toString().trimmed();
    if (v.isEmpty()) return {};
    if (!v.contains("://")) v = "http://" + v;
    if (hasUserInfo(v))
        throw Refused("refused: the proxy carries user info ('...@'): the custody log would record it, and a name before '@' is not the host "
                      "that is contacted");
    const QUrl u(v, QUrl::StrictMode);
    const QString scheme = u.scheme().toLower();
    if (!u.isValid() || (scheme != "http" && scheme != "https") || u.port() <= 0 || (!u.path().isEmpty() && u.path() != "/") || u.hasQuery() ||
        u.hasFragment())
        throw Error("proxy is http://host:port or https://host:port (an HTTP proxy in scope, with its port)");
    const QString host = c.requireHost(v);
    const QString h = host.contains(':') ? "[" + host + "]" : host;
    const QString hostPort = h + ":" + QString::number(u.port());
    return {scheme + "://" + hostPort, hostPort};
}

// Environment variables that would send curl's request somewhere else: cleared for every acquisition, on top of
// --noproxy (a proxy is used only when the caller names one, in scope)
const char *const kProxyEnv[] = {"http_proxy", "HTTP_PROXY", "https_proxy", "HTTPS_PROXY", "all_proxy", "ALL_PROXY", "no_proxy", "NO_PROXY"};

// Environment variables that change what curl trusts or where it writes TLS secrets. They stay the examiner's (a lab
// CA is a legitimate choice), and the record says which were set: a CA file by its SHA-256, never by its path.
QJsonObject trustEnvironment() {
    QJsonObject o;
    for (const char *name : {"CURL_CA_BUNDLE", "SSL_CERT_FILE", "SSL_CERT_DIR", "SSLKEYLOGFILE", "CURL_SSL_BACKEND"}) {
        const QString v = qEnvironmentVariable(name);
        if (v.isEmpty()) continue;
        const QFileInfo fi(v);
        if (qstrcmp(name, "CURL_SSL_BACKEND") == 0) {
            o[name] = cleanName(v, 40);
        } else if (qstrcmp(name, "SSLKEYLOGFILE") == 0) {
            o[name] = "set: curl wrote the TLS session keys of this request to a file";
        } else if (fi.isFile() && fi.size() <= (16 << 20)) {
            try {
                o[name] = "file, sha256 " + hashFile(v)["sha256"].toString();
            } catch (const Error &) {
                o[name] = "set, unreadable";
            }
        } else {
            o[name] = fi.isDir() ? "set, a folder" : "set";
        }
    }
    return o;
}

// The request curl sent, as its verbose output shows it ("> " lines): the request line and every header in the order
// sent, curl's own (Host, User-Agent, Accept) included, and none it dropped. The last request block wins (a CONNECT to
// a proxy comes first).
struct SentRequest {
    QString method, target, version;
    QList<HeaderLine> headers;
    bool ok = false;
};

SentRequest sentRequest(const QByteArray &verbose) {
    static const QRegularExpression requestLine("^([A-Z]+) (\\S+) (HTTP/[0-9.]+)$");
    SentRequest last, cur;
    bool in = false;
    const auto close = [&] {
        if (in && cur.method != "CONNECT") last = cur;
        in = false;
    };
    for (QString l : QString::fromLatin1(verbose).split('\n')) {   // header bytes are Latin-1
        while (l.endsWith('\r')) l.chop(1);   // two on Windows, where curl writes its "\r\n" to a text stream
        if (!l.startsWith('>')) {
            close();
            continue;
        }
        const QString text = l.mid(l.startsWith(QLatin1String("> ")) ? 2 : 1);
        if (!in) {
            const auto m = requestLine.match(text);
            if (!m.hasMatch()) continue;
            cur = {m.captured(1), m.captured(2), m.captured(3), {}, true};
            in = true;
            continue;
        }
        if (text.trimmed().isEmpty()) {
            close();
            continue;
        }
        const qsizetype colon = text.indexOf(':');
        if (colon > 0) cur.headers << HeaderLine{cleanName(text.left(colon).trimmed()), cleanName(text.mid(colon + 1).trimmed(), 8000)};
    }
    close();
    return last;
}

// Moves a file curl wrote to the name it is acquired under, in the same temporary folder. The error names the file
// by its name only: the temporary folder is outside the case, and an error message reaches the custody log.
void moveInto(const QString &from, const QString &to, const QString &what) {
    QFile f(from);
    if (!f.rename(to)) throw Error("cannot keep " + what + " as \"" + QFileInfo(to).fileName() + "\": " + f.errorString());
}

// Why curl failed, from its own message (never its verbose output, which holds the request headers)
QString curlFailure(const RunResult &r, const QJsonObject &j, const QByteArray &stderrText) {
    if (!j["errormsg"].toString().isEmpty()) return j["errormsg"].toString();
    if (!r.error.isEmpty()) return r.error;
    if (r.timedOut) return "timed out";
    QStringList said;
    for (const QString &l : QString::fromUtf8(stderrText).split('\n'))
        if (l.startsWith(QLatin1String("curl: "))) said << l.trimmed();
    return said.isEmpty() ? QString("no message") : said.join(' ').left(1000);
}

// A credential found in evidence (a token in a bundle, a key in an APK, a cookie in a capture) is a finding, never a
// key: a request that carries one, in its URL or any header, is refused unless the scope's rules say the team may use
// them (Case::kFoundCredentialsRule). The case's register knows them by fingerprint: the masks of the values the
// examination methods masked.
void refuseFoundCredentials(const Case &c, const QString &url, const QList<HeaderLine> &headers, const QString &userAgent) {
    QStringList where, masks;
    const auto check = [&](const QString &what, const QString &text) {
        const QStringList found = Patterns::foundCredentials(text);
        if (found.isEmpty()) return;
        where << what;
        for (const QString &m : found)
            if (!masks.contains(m)) masks << m;
    };
    check("the URL", url);
    for (const HeaderLine &h : headers) check("the " + h.name + " header", h.value);
    check("user_agent", userAgent);
    if (where.isEmpty() || c.allowsFoundCredentials()) return;
    throw Refused("refused: " + where.join(", ") + " carries a credential found in evidence (" + masks.join(", ") +
                  "). A credential found in evidence is a finding, not a key: record it (finding_add, with where it was found and "
                  "what it would open) and do not use it. Using one is allowed only when the scope's rules say so, with a rule "
                  "that starts \"" + Case::kFoundCredentialsRule + "\", which the examiner sets. Nothing was sent");
}

QJsonObject runAcquire(const QJsonObject &p, Ctx &ctx) {
    Case &c = ctx.kase();
    const QString raw = reqStr(p, "url").trimmed();
    if (hasUserInfo(raw))
        throw Refused("refused: the URL carries user info ('...@'). Put credentials in a header (headers_file), not in the URL: the URL is "
                      "written to the custody log, and a name before '@' is not the host that is contacted");
    // The scope check comes first: nothing below runs for a host the authorization does not cover. requireUrl gives
    // back the URL it checked, normalized, and that URL, not the text given, is what curl fetches.
    const QUrl url = c.requireUrl(raw);
    const QString scheme = url.scheme();
    QList<HeaderLine> headers = requestHeaders(p, ctx);
    bool uaHeader = false;
    for (HeaderLine &h : headers) {
        uaHeader = uaHeader || h.name.compare("user-agent", Qt::CaseInsensitive) == 0;
        if (h.name.compare("host", Qt::CaseInsensitive) != 0) continue;
        // a Host header picks another site on the same server: it is a target too, and it is sent as checked
        if (Case::normalizedHost(h.value).isEmpty())
            throw Refused("refused: the Host header is not a plain host[:port] (no patterns, user info, paths or odd address forms)");
        const QString host = c.requireHost(h.value);
        const int port = QUrl("http://" + h.value, QUrl::StrictMode).port();
        h.value = (host.contains(':') ? "[" + host + "]" : host) + (port > 0 ? ":" + QString::number(port) : QString());
    }
    const QString ua = p["user_agent"].toString();
    if (const QString problem = headerValueProblem(ua); !problem.isEmpty()) throw Error("user_agent " + problem);
    refuseFoundCredentials(c, raw, headers, ua);
    // what the request reaches: the URL, on the site a Host header picks
    QUrl effective = url;
    for (const HeaderLine &h : headers)
        if (h.name.compare("host", Qt::CaseInsensitive) == 0) {
            const QUrl hostUrl("http://" + h.value, QUrl::StrictMode);
            effective.setHost(hostUrl.host());
            effective.setPort(hostUrl.port());
        }
    Web::refuseLead(c, effective, "web.acquire");
    // curl sends the header and ignores -A: the record would name a User-Agent that was never sent
    if (!ua.isEmpty() && uaHeader) throw Error("give the User-Agent once: user_agent= or a User-Agent header, not both");
    const Proxy proxy = proxyParam(p, c);
    requireTool("curl");

    QTemporaryDir tmp;
    if (!tmp.isValid()) throw Error("cannot create a temporary folder: " + tmp.errorString());
    // curl writes under curl/, the files to acquire are named under out/: a URL ending in "/body" cannot collide
    QDir(tmp.path()).mkpath("curl");
    QDir(tmp.path()).mkpath("out");
    const QString bodyTmp = tmp.filePath("curl/body"), headTmp = tmp.filePath("curl/head"), reqTmp = tmp.filePath("curl/request-headers");
    const QString errTmp = tmp.filePath("curl/stderr");
    // -q first: ignore ~/.curlrc. --noproxy '*' (and the proxy variables cleared below): the request goes to the host
    // that was checked, never to a proxy the environment names; a proxy is used only when the caller names one in
    // scope. The trust settings curl reads from the environment (CURL_CA_BUNDLE, SSL_CERT_FILE, ...) stay, and are
    // recorded. -g: brackets and braces in the URL are literal, not a pattern that fetches several URLs. -v: what curl
    // really sent, read back for the record; it holds the request's credentials, so stderr goes to a file in the
    // temporary folder, never to memory a crash report or an error message could quote. Headers go through a file, so
    // their values are not in the command line the custody log records.
    QStringList args{"-q", "-sS", "-v", "-g", "--max-time", "60", "--max-filesize", "1073741824", "--proto", "=http,https",
                     "-D", headTmp, "-o", bodyTmp, "-w", "%{json}"};
    if (proxy.url.isEmpty()) args << "--noproxy" << "*";
    else args << "--proxy" << proxy.url << "--noproxy" << "";
    if (!ua.isEmpty()) args << "-A" << ua;
    if (!headers.isEmpty()) {
        QByteArray lines;
        for (const HeaderLine &h : headers) lines += (h.name + ": " + h.value).toUtf8() + "\n";
        writeFile(reqTmp, lines);
        args << "-H" << "@" + reqTmp;
    }
    args << "--url" << url.toString(QUrl::FullyEncoded);
    RunOptions o;
    o.timeoutMs = 90000;
    o.stderrFile = errTmp;
    for (const char *v : kProxyEnv) o.env << QString::fromLatin1(v) + "=";
    const QJsonObject trust = scheme == "https" ? trustEnvironment() : QJsonObject();
    const RunResult r = runTool(ctx, "curl", args, o);
    QFile::remove(reqTmp);
    const QByteArray verbose = readCapped(errTmp, 4 << 20);
    QFile::remove(errTmp);
    const QJsonObject j = QJsonDocument::fromJson(r.out.trimmed()).object();
    // the URL exactly as fetched, with only what looks like a credential masked (a token in the query or the path, a
    // session id); page=2 stays page=2. Custody shows the call with every query value masked.
    const QString shownUrl = Web::shownUrl(url.toString(QUrl::FullyEncoded));
    if (!r.ok())
        throw Error(QString("curl could not fetch the URL (exit %1): %2").arg(QString::number(r.exitCode), Web::scrub(curlFailure(r, j, verbose))));
    if (!QFileInfo::exists(bodyTmp)) writeFile(bodyTmp, {});   // an empty body: curl writes no file
    const ResponseHead head = parseHead(readCapped(headTmp, 1 << 20));

    // what went out: read back from curl, else (an unexpected verbose format) what it was given
    SentRequest sent = sentRequest(verbose);
    QString requestSource = "curl -v";
    if (!sent.ok) {
        requestSource = "parameters";
        QString target = url.toString(QUrl::FullyEncoded | QUrl::RemoveScheme | QUrl::RemoveAuthority | QUrl::RemoveFragment);
        if (target.isEmpty() || target.startsWith('?')) target.prepend('/');
        sent = {"GET", target, "", headers, false};
        if (!ua.isEmpty()) sent.headers << HeaderLine{"User-Agent", ua};
    }
    QJsonObject requestHeadersRec;
    QString userAgent = "(none sent)";
    QByteArray requestText = (sent.method + " " + Web::shownUrl(sent.target) + (sent.version.isEmpty() ? QString() : " " + sent.version)).toUtf8() + "\r\n";
    for (const HeaderLine &h : sent.headers) {
        const QString n = h.name.toLower();
        const QString shown = recordedRequestHeader(n, h.value);
        addHeader(requestHeadersRec, n, shown);
        requestText += (h.name + ": " + shown).toUtf8() + "\r\n";
        if (n == "user-agent") userAgent = shown;
    }
    requestText += "\r\n";

    const int status = j["response_code"].toInt();
    const QString contentType = j["content_type"].toString();
    const QString remoteIp = j["remote_ip"].toString();
    QJsonObject http{{"status", status}, {"status_line", head.statusLine}, {"http_version", j["http_version"]},
                     {"url", shownUrl}, {"final_url", Web::shownUrl(j["url_effective"].toString())},
                     {"content_type", contentType}, {"remote_ip", remoteIp}, {"remote_port", j["remote_port"]},
                     {"size", j["size_download"]}, {"header_size", j["size_header"]},
                     {"timings", QJsonObject{{"namelookup", j["time_namelookup"]}, {"connect", j["time_connect"]}, {"appconnect", j["time_appconnect"]},
                                             {"pretransfer", j["time_pretransfer"]}, {"starttransfer", j["time_starttransfer"]}, {"total", j["time_total"]}}},
                     {"scheme", scheme}, {"proxy_used", j["proxy_used"].toInt() != 0}, {"headers", head.headers},
                     {"request_line", QString::fromUtf8(requestText.left(requestText.indexOf("\r\n")))}, {"request_headers", requestHeadersRec},
                     {"request_from", requestSource}, {"user_agent", userAgent}};
    if (!proxy.url.isEmpty()) http["proxy"] = proxy.url;
    if (scheme == "https") {
        QJsonObject tls{{"verify_result", j["ssl_verify_result"]}, {"verified", j["ssl_verify_result"].toInt(-1) == 0}, {"certificates", j["num_certs"]}};
        if (!trust.isEmpty()) tls["environment"] = trust;
        http["tls"] = tls;
    }
    const QString location = j["redirect_url"].toString();
    if (!location.isEmpty()) http["redirect_url"] = Web::shownUrl(location);

    // Every file of the acquisition is named and in place before the first one becomes evidence: a name the file
    // system refuses, or a failed write, then leaves nothing half acquired.
    const QString name = evidenceNameFor(url, contentType, status);
    const QString bodyFile = tmp.filePath("out/" + name);
    moveInto(bodyTmp, bodyFile, "the response body");
    const QString requestFile = bodyFile + ".request.txt", headFile = bodyFile + ".headers.txt", certFile = bodyFile + ".certs.txt";
    writeFile(requestFile, requestText);
    if (!QFileInfo::exists(headTmp)) writeFile(headTmp, {});
    moveInto(headTmp, headFile, "the response headers");
    const QString certs = j["certs"].toString();
    if (!certs.trimmed().isEmpty()) writeFile(certFile, certs.toUtf8());

    const QString version = toolVersion("curl");
    const QString host = wireHost(url);
    const QString from = proxy.url.isEmpty() ? host + (remoteIp.isEmpty() ? QString() : " (" + remoteIp + ")")
                                             : host + " via proxy " + proxy.hostPort + (remoteIp.isEmpty() ? QString() : " (" + remoteIp + ")");
    QJsonObject meta{{"source", shownUrl}, {"method", "http get (curl)"}, {"tool", "curl"}, {"tool_version", version},
                     {"acquired_from", from}, {"http", http},
                     {"description", p.contains("description") ? Web::scrub(p["description"].toString())
                                                               : QString("Response body of GET %1 (HTTP %2)").arg(shownUrl).arg(status)}};
    const QJsonObject body = c.addEvidenceFile(bodyFile, meta, ctx.actor);
    const QString bodyId = body["id"].toString();
    const auto child = [&](const QString &file, const QString &method, const QString &description, bool withHttp) {
        QJsonObject m{{"source", shownUrl}, {"method", method}, {"tool", "curl"}, {"tool_version", version}, {"acquired_from", from},
                      {"parent", bodyId}, {"description", description}};
        if (withHttp) m["http"] = http;
        return c.addEvidenceFile(file, m, ctx.actor)["id"].toString();
    };
    // the request as sent, this URL's own item even when its response is the same bytes as another URL's (one 404
    // page for every missing file is stored once); credentials in it are masked like every record
    const QString requestEv = child(requestFile, "http get (curl), request as sent",
                                    "The request sent for " + bodyId + " (" + shownUrl + "), credentials masked", true);
    // the exact header bytes are evidence too: they are what the server said, before any parsing
    const QString headEv = child(headFile, "http get (curl), response headers", "Response headers of " + bodyId + " as received", true);
    QJsonObject ev = compactEvidence(body);
    if (body["duplicate"].toBool()) ev["acquired_as"] = name;   // the record keeps the name of the first acquisition
    QJsonObject out{{"evidence", ev}, {"name", name}, {"url", shownUrl}, {"request_evidence", requestEv}, {"headers_evidence", headEv}, {"http", http}};
    if (!certs.trimmed().isEmpty())
        out["certs_evidence"] = child(certFile, "http get (curl), TLS certificate chain", "TLS certificate chain the server presented for " + bodyId, false);
    if (!location.isEmpty()) {
        const bool in = c.hostInScope(url.resolved(QUrl(location)).toString(QUrl::FullyEncoded));
        out["redirect"] = QJsonObject{{"location", Web::shownUrl(location)}, {"in_scope", in},
                                      {"next", in ? "not followed: acquire it with web.acquire if it matters" : "out of scope: not followed"}};
    }
    return out;
}

// --- bundles -----------------------------------------------------------------------------------------------------

// A JavaScript string literal: "...", '...' or `...` (a template, kept with its ${} parts). Possessive, and matched
// only inside a window (literalAt), so an unterminated quote in a 20 MB minified file costs a bounded scan.
const QRegularExpression &literalRe() {
    static const QRegularExpression re(R"re("(?:[^"\\\n]++|\\.)*+"|'(?:[^'\\\n]++|\\.)*+'|`(?:[^`\\]++|\\.)*+`)re");
    return re;
}

QString unquote(const QString &lit) {
    const QString s = lit.mid(1, lit.size() - 2);
    if (!s.contains('\\')) return s;
    QString out;
    for (int i = 0; i < s.size(); ++i) {
        if (s[i] != '\\' || i + 1 >= s.size()) { out += s[i]; continue; }
        const QChar n = s[++i];
        const int digits = n == 'u' ? 4 : n == 'x' ? 2 : 0;
        bool ok = false;
        const ushort code = digits && i + digits < s.size() ? s.mid(i + 1, digits).toUShort(&ok, 16) : 0;
        if (ok) {
            out += QChar(code);
            i += digits;
        } else {
            out += (n == 'n' || n == 'r' || n == 't') ? QChar(' ') : n;
        }
    }
    return out;
}

struct Literal {
    bool ok = false;
    QString text;   // with its quotes
    int end = -1;   // offset after the closing quote
};

Literal literalAt(const QString &t, int pos) {
    const auto m = literalRe().matchView(QStringView(t).mid(pos, 8192), 0, QRegularExpression::NormalMatch, QRegularExpression::AnchorAtOffsetMatchOption);
    if (!m.hasMatch()) return {};
    return {true, m.captured(0), pos + int(m.capturedEnd(0))};
}

struct Arg {
    QString kind;   // literal, url-property, expression, or empty
    QString value;
    int end = -1;
    int start = -1;
};

// The first argument of a call whose "(" ends at pos
Arg readArg(const QString &t, int pos) {
    while (pos < t.size() && t[pos].isSpace()) ++pos;
    Arg a;
    if (pos >= t.size()) return a;
    const Literal lit = literalAt(t, pos);
    if (lit.ok) {
        int q = lit.end;
        while (q < t.size() && t[q].isSpace()) ++q;
        // a literal that more is joined to ("/export?format=" + format) is read as the whole expression
        if (q >= t.size() || t[q] != '+') return {"literal", unquote(lit.text), lit.end, pos};
    } else if (t[pos] == '{') {   // $.ajax({url: "..."}), axios({url: "..."})
        static const QRegularExpression urlKey(R"re((?<![\w$])["']?url["']?\s*:\s*)re");
        const auto k = urlKey.match(t.mid(pos, 600));
        if (k.hasMatch()) {
            const Literal v = literalAt(t, pos + int(k.capturedEnd(0)));
            if (v.ok) return {"url-property", unquote(v.text), v.end, int(v.end - v.text.size())};
        }
    }
    int depth = 0, i = pos;
    for (; i < t.size() && i - pos < 160; ++i) {
        const QChar ch = t[i];
        if (ch == '(' || ch == '[' || ch == '{') ++depth;
        else if (ch == ')' || ch == ']' || ch == '}') {
            if (depth == 0) break;
            --depth;
        } else if (ch == ',' && depth == 0) break;
    }
    return {"expression", t.mid(pos, i - pos).simplified(), i, pos};
}

QString contextAt(const QString &t, int off) { return cleanName(t.mid(std::max(0, off - 40), 160).simplified(), 160); }

struct CallRule {
    const char *api;
    QRegularExpression re;
};

const QList<CallRule> &callRules() {
    static const QList<CallRule> r = {
        {"fetch", QRegularExpression(R"re((?<![\w$])fetch\s*\()re")},
        {"axios", QRegularExpression(R"re((?<![\w$])axios(?:\.(get|post|put|patch|delete|head|options|request))?\s*\()re")},
        {"xhr.open", QRegularExpression(R"re(\.open\s*\()re")},
        {"$", QRegularExpression(R"re((?<![\w$])(?:\$|jQuery)\.(ajax|get|post|getJSON|getScript)\s*\()re")},
        {"WebSocket", QRegularExpression(R"re((?<![\w$])new\s+WebSocket\s*\()re")},
        {"EventSource", QRegularExpression(R"re((?<![\w$])new\s+EventSource\s*\()re")},
        {"sendBeacon", QRegularExpression(R"re((?<![\w$])navigator\.sendBeacon\s*\()re")},
    };
    return r;
}

// A value as a record shows it: an address with only what looks like a credential masked (format=csv stays), any
// other text redacted as text
QString shownValue(const QString &v) { return looksLikeAddress(v) ? Web::shownUrl(v) : Web::scrub(v); }

// String constants of the file that hold an address ("apiBaseUrl: \"/api/v1\"", "API = 'https://...'"), by name: what
// the base of a call's URL resolves against. A name given different values resolves nothing.
using Constants = QHash<QString, QStringList>;

Constants addressConstants(const QString &t) {
    static const QRegularExpression re(R"re((?<![\w$])["']?([A-Za-z_$][\w$]{0,63})["']?\s*[:=]\s*(?=["'`](?:/|https?://|wss?://)))re");
    Constants out;
    int n = 0;
    for (auto it = re.globalMatch(t); it.hasNext() && n < 4 * kFileList; ++n) {
        const auto m = it.next();
        const Literal v = literalAt(t, int(m.capturedEnd(0)));
        if (!v.ok) continue;
        const QString value = unquote(v.text);
        if (value.contains(QLatin1String("${")) || value.size() > 300) continue;
        QStringList &l = out[m.captured(1)];
        if (!l.contains(value) && l.size() < 4) l << value;
    }
    return out;
}

// The last name of a reference ("config.apiBaseUrl" -> "apiBaseUrl", "o?.apiUrl" -> "apiUrl"), "" for anything else
QString refName(const QString &expr) {
    static const QRegularExpression ref(R"re(^\s*[A-Za-z_$][\w$]*(?:\s*\??\.\s*[A-Za-z_$][\w$]*)*\s*$)re");
    if (!ref.match(expr).hasMatch()) return {};
    return expr.section('.', -1).trimmed();
}

QString constantValue(const Constants &k, const QString &name) {
    const auto it = k.constFind(name);
    return !name.isEmpty() && it != k.constEnd() && it->size() == 1 ? it->first() : QString();
}

// A template literal's text with a leading ${reference} replaced by the constant it names (when resolve is set and
// it names one) and every other ${...} by a {name} placeholder; *base: the reference resolved
QString fillTemplate(const QString &tpl, const Constants &k, bool resolve, QString *base) {
    static const QRegularExpression part(R"re(\$\{([^{}]{0,80})\})re");
    QString out;
    qsizetype last = 0;
    for (auto it = part.globalMatch(tpl); it.hasNext();) {
        const auto m = it.next();
        out += tpl.mid(last, m.capturedStart(0) - last);
        const QString name = refName(m.captured(1));
        const QString value = resolve && m.capturedStart(0) == 0 ? constantValue(k, name) : QString();
        if (!value.isEmpty()) {
            out += value;
            if (base) *base = m.captured(1).trimmed();
        } else {
            out += "{" + (name.isEmpty() ? QString("…") : name) + "}";
        }
        last = m.capturedEnd(0);
    }
    return out + tpl.mid(last);
}

// "config.apiBaseUrl + \"/orders/\" + id" with config.apiBaseUrl a constant: "/api/v1/orders/{id}"; "" when its
// first term is neither a literal nor a reference to a constant. "\"/export?format=\" + n": "/export?format={n}".
// *base: the reference the address starts from.
QString resolveConcat(const QString &expr, const Constants &k, QString *base) {
    static const QRegularExpression head(R"re(^\s*([A-Za-z_$][\w$]*(?:\s*\??\.\s*[A-Za-z_$][\w$]*)*)\s*\+\s*)re");
    static const QRegularExpression ref(R"re(\s*([A-Za-z_$][\w$]*(?:\s*\??\.\s*[A-Za-z_$][\w$]*)*))re");
    QString out, headRef;
    int pos = 0;
    while (pos < expr.size() && expr[pos].isSpace()) ++pos;
    if (const Literal first = literalAt(expr, pos); first.ok) {
        out = fillTemplate(unquote(first.text), k, true, base);
        pos = first.end;
        while (pos < expr.size() && expr[pos].isSpace()) ++pos;
        if (pos >= expr.size() || expr[pos] != '+') return out;
        ++pos;
        while (pos < expr.size() && expr[pos].isSpace()) ++pos;
    } else {
        const auto m = head.match(expr);
        if (!m.hasMatch()) return {};
        out = constantValue(k, refName(m.captured(1)));
        if (out.isEmpty()) return {};
        pos = int(m.capturedEnd(0));
        headRef = m.captured(1).trimmed();
    }
    while (pos < expr.size()) {
        const Literal lit = literalAt(expr, pos);
        if (lit.ok) {
            out += fillTemplate(unquote(lit.text), k, false, nullptr);
            pos = lit.end;
        } else if (const auto r = ref.match(expr, pos, QRegularExpression::NormalMatch, QRegularExpression::AnchorAtOffsetMatchOption); r.hasMatch()) {
            out += "{" + refName(r.captured(1)) + "}";
            pos = int(r.capturedEnd(0));
        } else {
            out += "{…}";
            break;
        }
        while (pos < expr.size() && expr[pos].isSpace()) ++pos;
        if (pos >= expr.size() || expr[pos] != '+') break;
        ++pos;
        while (pos < expr.size() && expr[pos].isSpace()) ++pos;
    }
    if (base && !headRef.isEmpty()) *base = headRef;
    return out;
}

bool absoluteAddress(const QString &v) {
    static const QRegularExpression re("^(?:https?|wss?)://", QRegularExpression::CaseInsensitiveOption);
    return re.match(v).hasMatch();
}

// Fills a call's record from the URL it is given: the argument as written, and the address it resolves to when that
// can be told from the file (a constant base, placeholders for what stays unknown). Returns the address the call
// reaches ("" when unknown): a path ("/me") or an absolute URL.
QString callTarget(QJsonObject &o, const Arg &a, const Constants &k) {
    QString target, base;
    if (a.kind == "literal" || a.kind == "url-property") {
        o["arg"] = shownValue(cleanName(a.value, 300));
        if (a.kind == "url-property") o["from"] = "url property";
        target = a.value.contains(QLatin1String("${")) ? fillTemplate(a.value, k, true, &base) : a.value;
    } else if (!a.value.isEmpty()) {
        o["expression"] = Web::scrub(cleanName(a.value, 160));
        target = resolveConcat(a.value, k, &base);
    }
    if (!target.startsWith('/') && !absoluteAddress(target)) return {};
    target = cleanName(target, 300);
    if (target != a.value) o["resolved"] = Web::shownUrl(target);
    if (!base.isEmpty()) o["base"] = cleanName(base, 100);
    return target;
}

struct CallSite {
    int offset;
    QJsonObject record;
    QString target;   // the address it reaches, as written or resolved; "" when unknown
    int argStart = -1, argEnd = -1;   // where its URL argument is written
    int after = -1;                   // where what follows its URL argument starts
};

// What a call sends besides its address, read from what follows it: the request headers it sets (names only: their
// values are the page's, never something to copy) and its credentials mode (fetch's credentials, withCredentials)
void callSends(const QString &t, int from, int to, QJsonObject &o) {
    static const QRegularExpression setHeader(R"re(setRequestHeader\s*\(\s*["'`]([\w-]{1,60})["'`])re");
    static const QRegularExpression headersObj(R"re((?<![\w$])headers\s*:\s*\{([^{}]{0,400})\})re");
    static const QRegularExpression headerKey(R"re((?:^|[{,])\s*["'`]?([\w-]{1,60})["'`]?\s*:)re");
    static const QRegularExpression credentials(R"re((?<![\w$])credentials\s*:\s*["'`](include|same-origin|omit)["'`]|withCredentials\s*[:=]\s*(!0|true))re");
    const QString w = t.mid(from, std::max(0, to - from));
    QStringList names;
    for (auto it = setHeader.globalMatch(w); it.hasNext() && names.size() < 10;) {
        const QString n = it.next().captured(1);
        if (!names.contains(n, Qt::CaseInsensitive)) names << n;
    }
    for (auto it = headersObj.globalMatch(w); it.hasNext();) {
        const QString body = it.next().captured(1);
        for (auto k = headerKey.globalMatch(body); k.hasNext() && names.size() < 10;) {
            const QString n = k.next().captured(1);
            if (!names.contains(n, Qt::CaseInsensitive)) names << n;
        }
    }
    if (!names.isEmpty()) o["sends_headers"] = QJsonArray::fromStringList(names);
    if (const auto m = credentials.match(w); m.hasMatch()) o["credentials"] = m.captured(1).isEmpty() ? QStringLiteral("include") : m.captured(1);
}

// Call sites in offset order (at most what the files keep); *total counts them all, *capped when the count stopped early
QList<CallSite> callSites(const QString &t, const Lines &ln, const Constants &k, int *total, bool *capped) {
    static const QRegularExpression httpMethod("^(?:GET|POST|PUT|PATCH|DELETE|HEAD|OPTIONS)$", QRegularExpression::CaseInsensitiveOption);
    QList<CallSite> found;
    for (const CallRule &rule : callRules()) {
        for (auto it = rule.re.globalMatch(t); it.hasNext() && found.size() < 4 * kFileList;) {
            const auto m = it.next();
            QString api = QString::fromLatin1(rule.api);
            if (api == "axios" && !m.captured(1).isEmpty()) api += "." + m.captured(1);
            if (api == "$") api = "$." + m.captured(1);
            const Arg a = readArg(t, int(m.capturedEnd(0)));
            QJsonObject o{{"api", api}};
            QString target;
            Arg url = a;
            if (api == "xhr.open") {
                // XMLHttpRequest.open(method, url); window.open(url) and other open()s are not requests
                if (a.kind != "literal" || !httpMethod.match(a.value).hasMatch()) continue;
                o["method"] = a.value.toUpper();
                int p = a.end;
                while (p < t.size() && t[p].isSpace()) ++p;
                url = {};
                if (p < t.size() && t[p] == ',') {
                    url = readArg(t, p + 1);
                    target = callTarget(o, url, k);
                }
            } else {
                target = callTarget(o, a, k);
            }
            ln.put(o, int(m.capturedStart(0)));
            o["context"] = Web::scrub(contextAt(t, int(m.capturedStart(0))));
            found << CallSite{int(m.capturedStart(0)), o, target, url.start, url.end, url.end > 0 ? url.end : int(m.capturedEnd(0))};
        }
    }
    *total = int(found.size());
    *capped = found.size() >= 4 * kFileList;
    std::stable_sort(found.begin(), found.end(), [](const CallSite &a, const CallSite &b) { return a.offset < b.offset; });
    if (found.size() > kFileList) found.resize(kFileList);
    // what each call sends, read from what follows it (an XMLHttpRequest sets its headers after open) up to the next
    // call or 400 characters
    for (qsizetype i = 0; i < found.size(); ++i) {
        const int to = int(std::min<qsizetype>({t.size(), qsizetype(found[i].after) + 400, i + 1 < found.size() ? qsizetype(found[i + 1].offset) : t.size()}));
        callSends(t, found[i].after, to, found[i].record);
    }
    return found;
}

QJsonObject graphqlInBundle(const QString &t, const Lines &ln) {
    static const QRegularExpression textOp(R"re(\b(query|mutation|subscription)\s+([A-Za-z_][A-Za-z0-9_]*)\s*(?=\(\s*\$|\{|@))re");
    static const QRegularExpression astOp(R"re(["']?operation["']?\s*:\s*["'](query|mutation|subscription)["']\s*,\s*["']?name["']?\s*:\s*\{\s*)re"
                                          R"re(["']?kind["']?\s*:\s*["']Name["']\s*,\s*["']?value["']?\s*:\s*["']([A-Za-z_][A-Za-z0-9_]*)["'])re");
    static const QRegularExpression fragment(R"re(\bfragment\s+([A-Za-z_][A-Za-z0-9_]*)\s+on\s+([A-Za-z_][A-Za-z0-9_]*))re");
    static const QRegularExpression gqlTag(R"re((?<![\w$])(?:gql|graphql)\s*\)?\s*`)re");
    QMap<QString, QJsonObject> ops;   // "type name" -> first place and count
    QList<QPair<int, QString>> order;
    const auto add = [&](const QString &type, const QString &name, const QString &form, int off) {
        const QString key = type + " " + name;
        if (ops.contains(key)) {
            ops[key]["count"] = ops[key]["count"].toInt() + 1;
            return;
        }
        if (ops.size() >= kFileList) return;
        QJsonObject o{{"type", type}, {"name", name}, {"form", form}, {"count", 1}};
        ln.put(o, off);
        ops[key] = o;
        order << qMakePair(off, key);
    };
    for (auto it = textOp.globalMatch(t); it.hasNext();) {
        const auto m = it.next();
        add(m.captured(1), m.captured(2), "text", int(m.capturedStart(0)));
    }
    for (auto it = astOp.globalMatch(t); it.hasNext();) {
        const auto m = it.next();
        add(m.captured(1), m.captured(2), "ast", int(m.capturedStart(0)));
    }
    std::sort(order.begin(), order.end());
    QJsonArray opArr;
    for (const auto &o : order) opArr << ops[o.second];
    QJsonArray frags, tags;
    QSet<QString> fragSeen;
    for (auto it = fragment.globalMatch(t); it.hasNext() && frags.size() < kFileList;) {
        const auto m = it.next();
        if (fragSeen.contains(m.captured(1))) continue;
        fragSeen.insert(m.captured(1));
        QJsonObject o{{"name", m.captured(1)}, {"on", m.captured(2)}};
        ln.put(o, int(m.capturedStart(0)));
        frags << o;
    }
    int tagCount = 0;
    for (auto it = gqlTag.globalMatch(t); it.hasNext();) {
        const auto m = it.next();
        if (++tagCount > kLimit) continue;
        QJsonObject o;
        ln.put(o, int(m.capturedStart(0)));
        tags << o;
    }
    return {{"operations", opArr}, {"fragments", frags}, {"gql_tags", tagCount}, {"gql_tag_positions", tags}};
}

struct Hint {
    const char *name;
    QRegularExpression re;   // group 1, when present, is a version
};

const QList<Hint> &frameworkHints() {
    static const QList<Hint> h = {
        {"webpack", QRegularExpression(R"re(__webpack_require__|__webpack_modules__|webpackChunk[\w$]*|webpackJsonp[\w$]*)re")},
        {"vite", QRegularExpression(R"re(import\.meta\.env|import\.meta\.hot|/@vite/client|__vite__|vite/modulepreload-polyfill|__VITE_[A-Z_]+)re")},
        {"parcel", QRegularExpression(R"re(parcelRequire[\w$]*)re")},
        {"next.js", QRegularExpression(R"re(__NEXT_DATA__|/_next/static/|/_next/|self\.__next_f|next/dist/)re")},
        {"nuxt", QRegularExpression(R"re(__NUXT__|/_nuxt/|\$nuxt\b)re")},
        {"gatsby", QRegularExpression(R"re(___gatsby|___loader)re")},
        {"remix", QRegularExpression(R"re(__remixContext|__remixManifest)re")},
        {"react", QRegularExpression(R"re(__REACT_DEVTOOLS_GLOBAL_HOOK__|__SECRET_INTERNALS_DO_NOT_USE_OR_YOU_WILL_BE_FIRED|react\.(?:production|development)\.min|)re"
                                     R"re(Symbol\.for\(["']react\.element["']\)|_reactRootContainer|data-reactroot|react-dom)re")},
        {"vue", QRegularExpression(R"re(__VUE__|__VUE_DEVTOOLS_GLOBAL_HOOK__|__vue_app__|__VUE_OPTIONS_API__|Vue\.component|vue\.runtime|data-v-[0-9a-f]{8})re")},
        {"angular", QRegularExpression(R"re(ng-version=["']?(\d+\.\d+\.\d+)|@angular/core|\x{0275}cmp|\x{0275}fac|platformBrowser[\w$]*|_nghost-|_ngcontent-|\bng-app\b)re")},
        {"svelte", QRegularExpression(R"re(__svelte|SvelteComponent|svelte-[a-z0-9]{6})re")},
        {"jquery", QRegularExpression(R"re(jQuery v(\d+\.\d+\.\d+)|jQuery\.fn|\$\.fn\.jquery)re")},
        {"graphql client", QRegularExpression(R"re(ApolloClient|__APOLLO_STATE__|graphql-tag|relay-runtime|\burql\b)re")},
    };
    return h;
}

QJsonArray frameworks(const QString &t, const Lines &ln) {
    QJsonArray out;
    for (const Hint &h : frameworkHints()) {
        int count = 0, first = -1;
        Names tokens{5};
        QString version;
        for (auto it = h.re.globalMatch(t); it.hasNext() && count < 1000;) {
            const auto m = it.next();
            if (first < 0) first = int(m.capturedStart(0));
            ++count;
            tokens.add(cleanName(m.captured(0), 60));
            if (version.isEmpty() && !m.captured(1).isEmpty()) version = m.captured(1);
        }
        if (count == 0) continue;
        QJsonObject o{{"name", h.name}, {"matches", count}, {"tokens", QJsonArray::fromStringList(tokens.list)}};
        if (!version.isEmpty()) o["version"] = version;
        ln.put(o, first);
        out << o;
    }
    return out;
}

QJsonArray configKeys(const QString &t, const Lines &ln) {
    static const QString keys =
        "(?:api|base|backend|server|service|gateway|graphql|gql|ws|socket|websocket|cdn|auth|upload|assets?|static|media|oauth|sso|login|"
        "logout|callback|redirect|public|app|site|proxy|rest|rpc|realtime|events?|analytics|tracking|sentry|firebase|database|storage|search)"
        "[_-]?(?:url|uri|host|hostname|endpoint|domain|origin|base|path|root|server)s?|endpoint|base[_-]?href|dsn|auth[_-]?domain|"
        "project[_-]?id|client[_-]?id|tenant[_-]?id|app[_-]?id|region|storage[_-]?bucket|bucket|messaging[_-]?sender[_-]?id|"
        "measurement[_-]?id|environment|issuer|audience|realm|user[_-]?pool[_-]?id|identity[_-]?pool[_-]?id";
    // a name (with any prefix: NEXT_PUBLIC_API_URL, defaultApiUrl), then ":" or "=", then a literal
    static const QRegularExpression re("(?<![\\w$])[\"']?([A-Za-z0-9_$]*?(?:" + keys + "))[\"']?\\s*[:=]\\s*(?=[\"'`])",
                                       QRegularExpression::CaseInsensitiveOption);
    QJsonArray out;
    QSet<QString> seen;
    for (auto it = re.globalMatch(t); it.hasNext() && out.size() < kFileList;) {
        const auto m = it.next();
        const Literal v = literalAt(t, int(m.capturedEnd(0)));
        if (!v.ok) continue;
        const QString value = shownValue(cleanName(unquote(v.text), 300));
        if (value.isEmpty()) continue;
        const QString key = cleanName(m.captured(1), 100);   // an identifier ending in url, host, endpoint, ...: a name, never a value
        if (seen.contains(key + '\x1f' + value)) continue;
        seen.insert(key + '\x1f' + value);
        QJsonObject o{{"key", key}, {"value", value}};
        ln.put(o, int(m.capturedStart(1)));
        out << o;
    }
    return out;
}

QString attr(const QString &attrs, const QString &name) {
    const QRegularExpression re("(?:^|\\s)" + name + "\\s*=\\s*(?:\"([^\"]*)\"|'([^']*)'|([^\\s\"'>]+))", QRegularExpression::CaseInsensitiveOption);
    const auto m = re.match(attrs);
    if (!m.hasMatch()) return {};
    for (int g = 1; g <= 3; ++g)
        if (m.capturedStart(g) >= 0) return m.captured(g).trimmed();
    return {};
}

QUrl httpBase(const QString &source) {
    const QUrl u(source);
    return (u.scheme() == "http" || u.scheme() == "https") && !wireHost(u).isEmpty() ? u : QUrl();
}

// The <script src> list (and module preloads) and the inline scripts of an HTML page
void htmlScripts(const QString &t, const Lines &ln, QUrl base, const Case &c, QJsonArray &scripts, QJsonArray &inlines) {
    static const QRegularExpression baseRe("<base\\b([^>]{0,4096}+)>", QRegularExpression::CaseInsensitiveOption);
    const auto b = baseRe.match(t);
    if (b.hasMatch() && !attr(b.captured(1), "href").isEmpty()) base = base.resolved(QUrl(attr(b.captured(1), "href")));
    const auto addSrc = [&](const QString &src, const QString &via, const QString &attrs, int off) {
        QJsonObject o{{"src", Web::shownUrl(cleanName(src, 500))}, {"via", via}};
        const QUrl abs = base.isValid() ? base.resolved(QUrl(src)) : QUrl(src);
        if (abs.isValid() && !wireHost(abs).isEmpty()) {
            o["absolute"] = Web::shownUrl(cleanName(abs.toString(QUrl::FullyEncoded), 500));
            o["in_scope"] = c.hostInScope(wireHost(abs));
        }
        const QString type = attr(attrs, "type");
        if (!type.isEmpty()) o["type"] = cleanName(type, 60);
        if (!attr(attrs, "integrity").isEmpty()) o["integrity"] = true;
        ln.put(o, off);
        scripts << o;
    };
    static const QRegularExpression scriptRe("<script\\b([^>]{0,4096}+)>", QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression endRe("</script\\s*>", QRegularExpression::CaseInsensitiveOption);
    // every closing tag, found once: searching from each opening tag again would scan a page of unclosed tags once per tag
    QList<int> ends;
    for (auto it = endRe.globalMatch(t); it.hasNext();) ends << int(it.next().capturedStart(0));
    for (auto it = scriptRe.globalMatch(t); it.hasNext() && scripts.size() + inlines.size() < kFileList;) {
        const auto m = it.next();
        const QString attrs = m.captured(1);
        const QString src = attr(attrs, "src");
        if (!src.isEmpty()) {
            addSrc(src, "script", attrs, int(m.capturedStart(0)));
            continue;
        }
        const int start = int(m.capturedEnd(0));
        const auto e = std::lower_bound(ends.begin(), ends.end(), start);
        const int end = e != ends.end() ? *e : int(t.size());
        QJsonObject o{{"bytes", end - start}};
        const QString type = attr(attrs, "type"), id = attr(attrs, "id");
        if (!type.isEmpty()) o["type"] = cleanName(type, 60);
        if (!id.isEmpty()) o["id"] = cleanName(id, 60);
        ln.put(o, start);
        inlines << o;
    }
    static const QRegularExpression linkRe("<link\\b([^>]{0,4096}+)>", QRegularExpression::CaseInsensitiveOption);
    for (auto it = linkRe.globalMatch(t); it.hasNext() && scripts.size() < kFileList;) {
        const auto m = it.next();
        const QString rel = attr(m.captured(1), "rel").toLower(), as = attr(m.captured(1), "as").toLower(), href = attr(m.captured(1), "href");
        if (href.isEmpty()) continue;
        if (rel.contains("modulepreload") || (rel.contains("preload") && as == "script"))
            addSrc(href, rel.contains("modulepreload") ? "modulepreload" : "preload", m.captured(1), int(m.capturedStart(0)));
    }
    QList<QJsonValue> sorted(scripts.begin(), scripts.end());
    std::stable_sort(sorted.begin(), sorted.end(), [](const QJsonValue &a, const QJsonValue &b) {
        return std::make_pair(a.toObject()["line"].toInt(), a.toObject()["column"].toInt()) < std::make_pair(b.toObject()["line"].toInt(), b.toObject()["column"].toInt());
    });
    scripts = QJsonArray();
    for (const QJsonValue &v : sorted) scripts << v;
}

bool looksLikeHtml(const QString &name, const QString &t) {
    const QString n = name.toLower();
    if (n.endsWith(".html") || n.endsWith(".htm") || n.endsWith(".xhtml")) return true;
    if (n.endsWith(".js") || n.endsWith(".mjs") || n.endsWith(".cjs")) return false;
    const QString head = t.left(2000).trimmed().toLower();
    return head.startsWith("<!doctype html") || head.startsWith("<html") || (head.startsWith('<') && head.contains("<script"));
}

// The address patterns stop at the first character outside ASCII: "https://b" of "https://bücher.de/y". An
// internationalized host or path goes on: the length that covers the whole URL. Bounded (a record keeps 500
// characters of a URL), so a file of URLs that run into each other costs no more than one scan each.
int urlExtent(const QString &t, int offset, int length) {
    int e = offset + length;
    const int limit = int(std::min<qsizetype>(t.size(), qsizetype(offset) + 1000));
    const auto unicodePart = [&](int i) { return t[i].unicode() >= 0x80 && (t[i].isLetterOrNumber() || t[i].isMark()); };
    if (e >= limit || !unicodePart(e)) return length;
    static const QString urlChars = QStringLiteral("._~%!$&'()*+,;=:@/?#[]-");
    while (e < limit && (unicodePart(e) || (t[e].unicode() < 0x80 && (t[e].isLetterOrNumber() || urlChars.contains(t[e]))))) ++e;
    while (e > offset + length && QStringLiteral(".,;:)]}'\"").contains(t[e - 1])) --e;
    return e - offset;
}

// --- observed or lead ---------------------------------------------------------------------------------------------
// One rule, the kit's: an address the client's own code requests (a call site that resolves to it, a link, a script,
// a form, the source map a served file names) is observed, and is requested plainly; a string that no call uses (a
// constant, a route, a comment) is a lead, which web.acquire refuses unless a scope rule allows leads (Web::refuseLead).
// Each address web.bundle lists carries its label and the reason, so no agent has to judge it.

const char *const kObservedRule =
    "observed: the client's own code requests it (a call site that resolves to it, a link, a script or form of the page, the source "
    "map a served file names): request it plainly, with no credential found in evidence and no parameter value the code does not "
    "show; an observation-only authorization allows that. lead: a string that no call requests (a constant, a route, a comment, a "
    "piece of an address): web.acquire refuses it unless a scope rule starting \"Leads may be requested\" allows it, which the "
    "examiner sets: record it and ask the lead. Out-of-scope addresses are recorded, never requested";

// The attribute of an HTML tag that the text at off is the value of ("a href", "script src", "form action"), or ""
QString htmlRef(const QString &t, int off) {
    const int lt = int(t.lastIndexOf('<', off - 1));
    if (lt < 0 || off - lt > 2000 || t.indexOf('>', lt) < off) return {};
    static const QRegularExpression re(R"re(^<([A-Za-z][\w-]{0,20})\b[^<>]*\s(href|src|action|formaction|poster|data)\s*=\s*["']?$)re",
                                       QRegularExpression::CaseInsensitiveOption);
    const auto m = re.match(t.mid(lt, off - lt));
    return m.hasMatch() ? m.captured(1).toLower() + " " + m.captured(2).toLower() : QString();
}

// Whether the text at off is inside a comment: after a // that starts one on its line, or in an unclosed /* */
bool inComment(const QString &t, int off) {
    const int lineStart = int(t.lastIndexOf('\n', off - 1)) + 1;
    const int from = std::max(lineStart, off - 2000);
    for (int i = int(t.indexOf(QLatin1String("//"), from)); i >= 0 && i < off; i = int(t.indexOf(QLatin1String("//"), i + 2)))
        if (i == lineStart || QStringLiteral(" \t;{}()").contains(t[i - 1])) return true;
    const int open = int(t.lastIndexOf(QLatin1String("/*"), off - 1));
    return open >= 0 && off - open < 20000 && t.indexOf(QLatin1String("*/"), open + 2) >= off;
}

// What an observed address needs said before it is requested: the values the code fills in, the credentials it sends
QString requestNote(const QString &target, const QJsonObject &call) {
    QStringList notes;
    static const QRegularExpression ph(R"re(\{([^{}]{1,60})\})re");
    QStringList names;
    for (auto it = ph.globalMatch(target); it.hasNext();) names << it.next().captured(1);
    if (!names.isEmpty())
        notes << "{" + names.join("}, {") + "} " + (names.size() == 1 ? "is a value" : "are values") +
                     " the code fills in at run time: use one the client itself shows (in a response, a link, another call) and say "
                     "where it came from, never a guessed or enumerated one";
    static const QRegularExpression credential("authorization|cookie|token|api[_-]?key|auth|secret|session|password", QRegularExpression::CaseInsensitiveOption);
    QStringList sent;
    for (const QJsonValue &v : call["sends_headers"].toArray())
        if (credential.match(v.toString()).hasMatch()) sent << v.toString();
    if (!sent.isEmpty())
        notes << "the code sends " + sent.join(", ") + " with it: request it without " + (sent.size() == 1 ? "that header" : "those headers") +
                     " (a credential found in evidence is never used; what the server answers without one is the observation)";
    if (call["credentials"].toString() == "include") notes << "the client sends its cookies with it (credentials include); web.acquire sends none of the client's";
    return notes.join("; ");
}

struct BundleResult {
    QJsonObject doc;
    QByteArray inlineMap;   // a source map embedded as a data: URI, written next to bundle.json
};

BundleResult analyzeBundle(const QString &text, const QString &id, const QJsonObject &ev, const Case &c) {
    BundleResult res;
    const QList<Patterns::Hit> secretHits = Patterns::secrets(text, INT_MAX);
    const QString t = starred(text, secretHits);
    const Lines ln(t);
    const bool html = looksLikeHtml(ev["name"].toString(), t);
    int maxLine = 0;
    for (int i = 0; i < ln.starts.size(); ++i) {
        const int end = i + 1 < ln.starts.size() ? ln.starts[i + 1] - 1 : int(t.size());
        maxLine = std::max(maxLine, end - ln.starts[i]);
    }
    const QUrl base = httpBase(ev["source"].toString());

    const QList<Patterns::Hit> addr = Patterns::addresses(t, kFileList);
    QList<QJsonObject> found;
    QSet<QString> seen;
    QMap<QString, int> hostCount;
    const auto countHost = [&](const QString &url) {
        const QString host = wireHost(QUrl(url));
        if (!host.isEmpty()) ++hostCount[host];
    };
    for (const Patterns::Hit &h : addr) {
        QJsonObject o = Patterns::toJson(h);
        o["offset"] = h.offset;   // for the labels below; not kept
        if (h.kind == "url" || h.kind == "endpoint") {
            // from the starred copy, so no value the secret rules find is in it; only what looks like a credential is
            // masked (a key in the query, a token in the path), not every query value
            const QString raw = t.mid(h.offset, h.kind == "url" ? urlExtent(t, h.offset, h.length) : h.length);
            o["value"] = Web::shownUrl(cleanName(raw, 500));
            if (h.kind == "url") countHost(raw);
        } else {
            o["value"] = cleanName(h.value, 500);
            if (h.kind == "ip") ++hostCount[h.value];
        }
        seen.insert(o["kind"].toString() + '\x1f' + o["value"].toString());
        found << o;
    }

    bool callsCapped = false;
    int callsTotal = 0;
    const Constants constants = addressConstants(t);
    QList<CallSite> sites = callSites(t, ln, constants, &callsTotal, &callsCapped);

    // where an address is requested from: the origin of the address the file came from
    const QString origin = base.isValid() ? base.adjusted(QUrl::RemovePath | QUrl::RemoveQuery | QUrl::RemoveFragment | QUrl::RemoveUserInfo)
                                                .toString(QUrl::FullyEncoded)
                                          : QString();
    // the absolute address a target is requested at, and whether its host is in scope (-1: not known)
    const auto place = [&](const QString &target, QString *request) -> int {
        QString abs = target;
        if (target.startsWith("//")) abs = base.isValid() ? base.scheme() + ":" + target : QString();
        else if (target.startsWith('/')) abs = origin.isEmpty() ? QString() : origin + target;
        else if (!absoluteAddress(target)) abs = base.isValid() ? base.resolved(QUrl(target)).toString(QUrl::FullyEncoded) : QString();
        const QString host = abs.isEmpty() ? QString() : wireHost(QUrl(abs));
        if (host.isEmpty()) return -1;
        *request = abs;
        return c.hostInScope(host) ? 1 : 0;
    };
    // labels an observed address (what: "a call site (fetch at 1:40)", "a link of the page (a href)"): in scope with
    // the address to request, or out of it
    const auto observed = [&](QJsonObject &o, const QString &target, const QString &call, const QString &what) {
        o["label"] = "observed";
        o["call"] = call;
        QString request;
        const int in = place(target, &request);
        if (in == 0) {
            o["in_scope"] = false;
            o["reason"] = what + ": the client requests it, but its host is out of the scope: record it, never request it";
            return;
        }
        o["reason"] = what + ": the client requests it, so it is observed and requested plainly";
        if (in == 1) {
            o["in_scope"] = true;
            o["request"] = Web::shownUrl(cleanName(request, 500));
        } else {
            o["reason"] = o["reason"].toString() + " (a relative address: on the in-scope origin that serves this file)";
        }
    };
    QHash<QString, QString> bases;   // an address the code joins call paths to -> the name it has
    for (CallSite &s : sites) {
        QJsonObject &o = s.record;
        const QString call = o["api"].toString() + (o.contains("method") ? " " + o["method"].toString() : QString());
        const QString where = QString("%1:%2").arg(o["line"].toInt()).arg(o["column"].toInt());
        if (s.target.isEmpty()) {
            o["label"] = "observed";
            o["call"] = call;
            o["reason"] = "a call site (" + call + " at " + where + ") whose address the file does not show: nothing to request from here";
        } else {
            observed(o, s.target, call, "a call site (" + call + " at " + where + ")");
            const QString note = requestNote(s.target, o);
            if (!note.isEmpty() && o["in_scope"].toBool(true)) o["request_note"] = note;
        }
        if (o.contains("base")) {
            const QString v = constantValue(constants, refName(o["base"].toString()));
            if (!v.isEmpty()) bases.insert(Web::shownUrl(v), o["base"].toString());
        }
    }
    // the call whose URL argument the text at off is part of
    const auto callAt = [&](int off) -> const CallSite * {
        for (const CallSite &s : sites)
            if (s.argStart >= 0 && off >= s.argStart && off < s.argEnd) return &s;
        return nullptr;
    };
    for (QJsonObject &o : found) {
        const int off = o["offset"].toInt(-1);
        o.remove("offset");
        const QString value = o["value"].toString();
        if (o["kind"].toString() == "ip") {
            o["label"] = "lead";
            o["reason"] = "an address written in the code, which no call requests by itself: a lead";
            continue;
        }
        if (html && off >= 0) {
            const QString ref = htmlRef(t, off);
            if (!ref.isEmpty()) {
                observed(o, value, ref, QString(ref.startsWith("a ") ? "a link of the page" : ref.startsWith("form ") ? "a form of the page" : "loaded by the page") +
                                            " (" + ref + ")");
                continue;
            }
        }
        if (const CallSite *s = off >= 0 ? callAt(off) : nullptr) {
            const QString where = QString("%1:%2").arg(s->record["line"].toInt()).arg(s->record["column"].toInt());
            if (!s->target.isEmpty() && Web::shownUrl(s->target) == value) {
                for (const char *k : {"label", "call", "reason", "in_scope", "request", "request_note"})
                    if (s->record.contains(k)) o[k] = s->record[k];
            } else {
                o["label"] = "lead";
                o["part_of"] = where;
                o["reason"] = "a piece of the address the call at " + where + " builds" +
                              (s->target.isEmpty() ? QString() : " (" + Web::shownUrl(s->target) + ")") + ": that call is what the client requests, not this piece";
            }
            continue;
        }
        o["label"] = "lead";
        if (bases.contains(value)) o["reason"] = "the base the code joins its call paths to (" + bases.value(value) + "): the calls built on it are the addresses";
        else if (off >= 0 && inComment(t, off)) o["reason"] = "in a comment: a lead";
        else o["reason"] = "a string that no call in this file requests (a constant, a client-side route, a message): a lead";
    }
    QJsonArray calls;
    for (const CallSite &s : sites) {
        calls << s.record;
        if (s.target.isEmpty()) continue;
        // what a call reaches is an address of the file even when the address patterns pass it by: a single segment
        // ("/me") or a base joined to a literal (config.apiBaseUrl + "/me")
        const QString kind = absoluteAddress(s.target) ? "url" : "endpoint";
        const QString value = Web::shownUrl(s.target);
        if (seen.contains(kind + '\x1f' + value) || found.size() >= kFileList) continue;
        seen.insert(kind + '\x1f' + value);
        QJsonObject o{{"kind", kind}, {"value", value}, {"line", s.record["line"]}, {"column", s.record["column"]}, {"from", "call " + s.record["api"].toString()}};
        if (s.record.contains("resolved")) o["resolved_from"] = s.record.contains("expression") ? s.record["expression"] : s.record["arg"];
        for (const char *k : {"label", "call", "reason", "in_scope", "request", "request_note"})
            if (s.record.contains(k)) o[k] = s.record[k];
        if (kind == "url") countHost(s.target);
        found << o;
    }
    std::stable_sort(found.begin(), found.end(), [](const QJsonObject &a, const QJsonObject &b) {
        return std::make_pair(a["line"].toInt(), a["column"].toInt()) < std::make_pair(b["line"].toInt(), b["column"].toInt());
    });
    QJsonArray addresses;
    for (const QJsonObject &o : found) addresses << o;
    QJsonArray hosts;
    for (auto it = hostCount.begin(); it != hostCount.end(); ++it)
        hosts << QJsonObject{{"host", it.key()}, {"references", it.value()}, {"in_scope", c.hostInScope(it.key())}};

    QJsonObject sourcemap;
    static const QRegularExpression smRe(R"re([/][/*][#@]\s*sourceMappingURL\s*=\s*([^\s'"*]+))re");
    QRegularExpressionMatch lastSm;
    for (auto it = smRe.globalMatch(t); it.hasNext();) lastSm = it.next();   // the last one wins
    if (lastSm.hasMatch()) {
        // read from the original text: offsets are the same, and a data: URI must not be altered by the redaction
        const QString value = text.mid(lastSm.capturedStart(1), lastSm.capturedLength(1));
        ln.put(sourcemap, int(lastSm.capturedStart(1)));
        if (value.startsWith("data:")) {
            const QString meta = value.mid(5).section(',', 0, 0), payload = value.section(',', 1);
            res.inlineMap = meta.contains(";base64") ? QByteArray::fromBase64(payload.toLatin1()) : QUrl::fromPercentEncoding(payload.toUtf8()).toUtf8();
            sourcemap["inline"] = true;
            sourcemap["url"] = QString("data:%1 (%2 bytes)").arg(cleanName(meta, 80)).arg(res.inlineMap.size());
            sourcemap["file"] = "inline.map";
        } else {
            sourcemap["inline"] = false;
            sourcemap["url"] = Web::shownUrl(cleanName(value, 500));
            const QUrl abs = base.isValid() ? base.resolved(QUrl(value)) : QUrl(value);
            if (abs.isValid() && !wireHost(abs).isEmpty()) {
                sourcemap["absolute"] = Web::shownUrl(cleanName(abs.toString(QUrl::FullyEncoded), 500));
                sourcemap["in_scope"] = c.hostInScope(wireHost(abs));
            }
        }
    }
    // a SourceMap response header (web.acquire records them, already redacted) points to the map as well
    const QJsonObject respHeaders = ev["http"].toObject()["headers"].toObject();
    for (const char *h : {"sourcemap", "x-sourcemap"})
        if (respHeaders.contains(h)) sourcemap["header"] = cleanName(respHeaders[h].toString(), 500);

    QJsonArray scripts, inlines;
    if (html) htmlScripts(t, ln, base, c, scripts, inlines);
    for (qsizetype i = 0; i < scripts.size(); ++i) {
        QJsonObject o = scripts[i].toObject();
        const QString call = o["via"].toString() == "script" ? QStringLiteral("script src") : "link " + o["via"].toString();
        o["label"] = "observed";
        o["call"] = call;
        if (!o.contains("in_scope")) o["reason"] = "the page loads it (" + call + "): observed, so it is requested plainly (relative: on the in-scope origin that serves the page)";
        else if (!o["in_scope"].toBool()) o["reason"] = "the page loads it (" + call + "), but its host is out of the scope: record it, never request it";
        else {
            o["reason"] = "the page loads it (" + call + "): observed, so it is requested plainly";
            o["request"] = o["absolute"];
        }
        scripts[i] = o;
    }
    // the source map a served file names is what a browser's developer tools request; its original sources are leads
    if (!sourcemap.isEmpty()) {
        sourcemap["label"] = "observed";
        if (sourcemap["inline"].toBool()) {
            sourcemap["reason"] = "embedded in the file: extracted, nothing to request";
        } else if (sourcemap.contains("in_scope") && !sourcemap["in_scope"].toBool()) {
            sourcemap["reason"] = "the file names its source map (sourceMappingURL), but its host is out of the scope: record it, never request it";
        } else {
            sourcemap["reason"] = "the file names its source map (sourceMappingURL): what a browser's developer tools request, so it is requested "
                                  "plainly (web.sourcemap then recovers the sources; the paths of the original sources are leads)";
            if (sourcemap["in_scope"].toBool()) sourcemap["request"] = sourcemap["absolute"];
        }
    }
    // what the client requests in scope, once each: the list to work from
    QJsonArray toRequest;
    {
        QList<QJsonObject> rows;
        QSet<QString> seenRequest;
        const auto add = [&](const QJsonObject &o, const QString &call) {
            const QString r = o["request"].toString();
            if (r.isEmpty() || seenRequest.contains(r)) return;
            seenRequest.insert(r);
            QJsonObject row{{"request", r}, {"call", call}, {"line", o["line"]}, {"column", o["column"]}};
            if (o.contains("request_note")) row["note"] = o["request_note"];
            rows << row;
        };
        for (const QJsonObject &o : found) add(o, o["call"].toString());
        for (const QJsonValue &v : scripts) add(v.toObject(), v.toObject()["call"].toString());
        if (sourcemap.contains("request")) add(sourcemap, "sourceMappingURL");
        std::stable_sort(rows.begin(), rows.end(), [](const QJsonObject &a, const QJsonObject &b) {
            return std::make_pair(a["line"].toInt(), a["column"].toInt()) < std::make_pair(b["line"].toInt(), b["column"].toInt());
        });
        for (const QJsonObject &r : rows)
            if (toRequest.size() < kFileList) toRequest << r;
    }

    QJsonArray secrets;
    for (const Patterns::Hit &h : secretHits) {
        if (secrets.size() >= kFileList) break;
        secrets << Patterns::toJson(h);
    }
    res.doc = QJsonObject{{"input", id}, {"name", ev["name"]}, {"sha256", ev["sha256"]}, {"type", html ? "html" : "javascript"},
                          {"size", int(text.size())}, {"lines", int(ln.starts.size())}, {"max_line_length", maxLine},
                          {"minified", maxLine >= 500},
                          {"hosts", hosts}, {"addresses", addresses}, {"addresses_capped", int(addr.size()) >= kFileList},
                          {"secrets", secrets}, {"secrets_total", int(secretHits.size())},
                          {"calls", calls}, {"calls_total", callsTotal}, {"calls_capped", callsCapped},
                          {"graphql", graphqlInBundle(t, ln)}, {"frameworks", frameworks(t, ln)}, {"config", configKeys(t, ln)},
                          {"to_request", toRequest}, {"labels", kObservedRule}};
    if (!sourcemap.isEmpty()) res.doc["sourcemap"] = sourcemap;
    if (html) {
        res.doc["scripts"] = scripts;
        res.doc["inline_scripts"] = inlines;
    }
    // what the page's relative addresses resolve against; its query (masked in the record already) plays no part
    if (base.isValid()) res.doc["base_url"] = Web::shownUrl(base.adjusted(QUrl::RemoveUserInfo | QUrl::RemoveQuery | QUrl::RemoveFragment).toString(QUrl::FullyEncoded));
    return res;
}

QByteArray bundleMarkdown(const QJsonObject &doc) {
    QString s = "# Static analysis of " + doc["input"].toString() + " (" + md(doc["name"].toString()) + ")\n\n";
    s += QString("%1, %2 characters on %3 lines%4. Credential-like values are masked; the evidence holds them.\n\n")
             .arg(doc["type"].toString()).arg(doc["size"].toInt()).arg(doc["lines"].toInt()).arg(doc["minified"].toBool() ? " (minified)" : "");
    const auto pos = [](const QJsonObject &o) { return QString("%1:%2").arg(o["line"].toInt()).arg(o["column"].toInt()); };
    if (doc.contains("sourcemap")) {
        const QJsonObject m = doc["sourcemap"].toObject();
        s += "Source map: `" + md(m["url"].toString(), 500) + "` at " + pos(m) + (m.contains("absolute") ? " → " + md(m["absolute"].toString(), 500) : QString()) +
             (m.contains("file") ? " (extracted to " + m["file"].toString() + ")" : QString()) + "\n\n";
    }
    s += "## Frameworks and bundlers\n\n";
    for (const QJsonValue &v : doc["frameworks"].toArray()) {
        const QJsonObject f = v.toObject();
        s += "- " + f["name"].toString() + (f.contains("version") ? " " + f["version"].toString() : QString()) + ": " +
             QString::number(f["matches"].toInt()) + " matches (" + md(joined(f["tokens"])) + "), first at " + pos(f) + "\n";
    }
    s += "\n## Hosts\n\n| Host | Scope | References |\n|---|---|---|\n";
    for (const QJsonValue &v : doc["hosts"].toArray())
        s += QString("| %1 | %2 | %3 |\n").arg(md(v.toObject()["host"].toString()), v.toObject()["in_scope"].toBool() ? "in" : "**out**").arg(v.toObject()["references"].toInt());
    if (doc.contains("scripts")) {
        s += "\n## Scripts\n\n| Source | Via | Scope | Where |\n|---|---|---|---|\n";
        for (const QJsonValue &v : doc["scripts"].toArray()) {
            const QJsonObject o = v.toObject();
            s += QString("| `%1` | %2 | %3 | %4 |\n").arg(md(o["absolute"].toString(o["src"].toString()), 500), o["via"].toString(),
                                                         o.contains("in_scope") ? (o["in_scope"].toBool() ? "in" : "**out**") : "relative", pos(o));
        }
        s += QString("\n%1 inline scripts.\n").arg(doc["inline_scripts"].toArray().size());
    }
    // the rule first: what the client requests is observed and requested plainly; a string no call uses is a lead
    s += "\n## What the client requests (observed)\n\nThe client's own code requests these (a call site, a link, a script or form of "
         "the page, the source map it names), so they are observed: request them plainly, with no credential found in evidence and no "
         "parameter value the code does not show. An observation-only authorization allows that. Out-of-scope ones are recorded, never "
         "requested. Every other address below is a lead: web.acquire refuses it unless a scope rule starting \"Leads may be requested\" "
         "(the examiner's) allows it; record it and ask the lead.\n\n";
    if (doc["to_request"].toArray().isEmpty()) s += "None in scope in this file.\n";
    else {
        s += "| Request | Call | Where | Note |\n|---|---|---|---|\n";
        for (const QJsonValue &v : doc["to_request"].toArray()) {
            const QJsonObject o = v.toObject();
            s += QString("| `%1` | %2 | %3 | %4 |\n").arg(md(o["request"].toString(), 500), md(o["call"].toString()), pos(o), md(o["note"].toString(), 600));
        }
    }
    s += "\n## Network calls\n\n| API | Method | Argument | Resolves to | Label | Where |\n|---|---|---|---|---|---|\n";
    for (const QJsonValue &v : doc["calls"].toArray()) {
        const QJsonObject o = v.toObject();
        const QString resolved = o.contains("resolved") ? "`" + md(o["resolved"].toString(), 300) + "`" + (o.contains("base") ? " (" + md(o["base"].toString()) + " from the file)" : QString()) : QString();
        const QString label = o.contains("in_scope") && !o["in_scope"].toBool() ? QStringLiteral("observed, **out of scope**") : o["label"].toString();
        s += QString("| %1 | %2 | `%3` | %4 | %5 | %6 |\n").arg(md(o["api"].toString()), md(o["method"].toString()),
                                                               md(o.contains("arg") ? o["arg"].toString() : "(expression) " + o["expression"].toString(), 300), resolved,
                                                               label, pos(o));
    }
    s += "\n## Endpoints and URLs\n\n| Kind | Value | Where | Seen as | Label | Reason |\n|---|---|---|---|---|---|\n";
    for (const QJsonValue &v : doc["addresses"].toArray()) {
        const QJsonObject a = v.toObject();
        s += QString("| %1 | `%2` | %3 | %4 | %5 | %6 |\n").arg(a["kind"].toString(), md(a["value"].toString(), 500), pos(a),
                                                               a.contains("from") ? md(a["from"].toString()) + (a.contains("resolved_from") ? ": `" + md(a["resolved_from"].toString(), 300) + "`" : QString())
                                                                                  : a.contains("call") ? md(a["call"].toString()) : QString("literal"),
                                                               a["label"].toString(), md(a["reason"].toString(), 400));
    }
    const QJsonObject g = doc["graphql"].toObject();
    if (!g["operations"].toArray().isEmpty() || g["gql_tags"].toInt() > 0) {
        s += QString("\n## GraphQL\n\n%1 gql/graphql tags.\n\n").arg(g["gql_tags"].toInt());
        for (const QJsonValue &v : g["operations"].toArray())
            s += "- " + v.toObject()["type"].toString() + " " + v.toObject()["name"].toString() + " (" + v.toObject()["form"].toString() + ", " + pos(v.toObject()) + ")\n";
        for (const QJsonValue &v : g["fragments"].toArray())
            s += "- fragment " + v.toObject()["name"].toString() + " on " + v.toObject()["on"].toString() + " (" + pos(v.toObject()) + ")\n";
    }
    s += "\n## Configuration\n\n| Key | Value | Where |\n|---|---|---|\n";
    for (const QJsonValue &v : doc["config"].toArray())
        s += QString("| %1 | `%2` | %3 |\n").arg(md(v.toObject()["key"].toString()), md(v.toObject()["value"].toString(), 300), pos(v.toObject()));
    s += "\n## Credential-like values (masked)\n\n| Rule | Value | Where |\n|---|---|---|\n";
    for (const QJsonValue &v : doc["secrets"].toArray())
        s += QString("| %1 | %2 | %3 |\n").arg(v.toObject()["rule"].toString(), md(v.toObject()["value"].toString()), pos(v.toObject()));
    return s.toUtf8();
}

QJsonObject bundleSummary(const QJsonObject &doc, const QString &derivedId, const QString &dir, int limit) {
    QJsonObject truncated;
    const auto take = [&](const QString &name, const QJsonArray &a) {
        if (a.size() > limit) truncated[name] = int(a.size()) - limit;
        return capped(a, limit);
    };
    QJsonArray urls, endpoints, ips;
    int observedN = 0, leadsN = 0;
    for (const QJsonValue &v : doc["addresses"].toArray()) {
        const QJsonObject h = v.toObject();
        QJsonObject o{{"value", h["value"]}, {"line", h["line"]}, {"column", h["column"]}};
        for (const char *k : {"label", "call", "reason", "in_scope", "request", "request_note", "part_of"})
            if (h.contains(k)) o[k] = h[k];
        (h["label"].toString() == "observed" ? observedN : leadsN) += 1;
        const QString kind = h["kind"].toString();
        if (kind == "url") urls << o;
        else if (kind == "endpoint") endpoints << o;
        else if (kind == "ip") ips << o;
    }
    // hosts in scope first: they are what the investigation may act on next
    QJsonArray hostsIn = doc["hosts"].toArray(), hostsOrdered;
    for (const bool want : {true, false})
        for (const QJsonValue &v : hostsIn)
            if (v.toObject()["in_scope"].toBool() == want) hostsOrdered << v;
    QJsonArray calls;
    for (const QJsonValue &v : doc["calls"].toArray()) {
        QJsonObject o = v.toObject();
        o.remove("context");
        calls << o;
    }
    QJsonArray secrets;
    for (const QJsonValue &v : doc["secrets"].toArray()) {
        const QJsonObject s = v.toObject();
        secrets << QJsonObject{{"rule", s["rule"]}, {"value", s["value"]}, {"line", s["line"]}, {"column", s["column"]}};
    }
    QJsonObject g = doc["graphql"].toObject();
    int inScope = 0;
    for (const QJsonValue &v : hostsIn) inScope += v.toObject()["in_scope"].toBool() ? 1 : 0;
    QJsonObject counts{{"urls", int(urls.size())}, {"endpoints", int(endpoints.size())}, {"ips", int(ips.size())}, {"hosts", int(hostsIn.size())},
                       {"hosts_in_scope", inScope}, {"secrets", doc["secrets_total"]}, {"calls", doc["calls_total"]},
                       {"graphql_operations", int(g["operations"].toArray().size())}, {"config", int(doc["config"].toArray().size())},
                       {"observed", observedN}, {"leads", leadsN}, {"to_request", int(doc["to_request"].toArray().size())}};
    QJsonObject out{{"derived", derivedId}, {"input", doc["input"]}, {"name", doc["name"]}, {"type", doc["type"]}, {"minified", doc["minified"]},
                    {"counts", counts}, {"to_request", take("to_request", doc["to_request"].toArray())},
                    {"labels", doc["labels"].toString(kObservedRule)},
                    {"hosts", take("hosts", hostsOrdered)}, {"endpoints", take("endpoints", endpoints)}, {"urls", take("urls", urls)},
                    {"calls", take("calls", calls)}, {"secrets", take("secrets", secrets)},
                    {"graphql", QJsonObject{{"operations", take("graphql", g["operations"].toArray())}, {"gql_tags", g["gql_tags"]}}},
                    {"frameworks", doc["frameworks"]}, {"config", take("config", doc["config"].toArray())}};
    if (!ips.isEmpty()) out["ips"] = take("ips", ips);
    if (doc.contains("sourcemap")) out["sourcemap"] = doc["sourcemap"];
    if (doc.contains("scripts")) {
        counts["scripts"] = int(doc["scripts"].toArray().size());
        out["counts"] = counts;
        out["scripts"] = take("scripts", doc["scripts"].toArray());
        out["inline_scripts"] = int(doc["inline_scripts"].toArray().size());
    }
    out["truncated"] = truncated;
    // lists that hit what the files keep: the counts above are then lower bounds
    QJsonArray full;
    if (doc["addresses_capped"].toBool()) full << "addresses";
    if (doc["calls_total"].toInt() > doc["calls"].toArray().size()) full << "calls";
    if (doc["secrets_total"].toInt() > doc["secrets"].toArray().size()) full << "secrets";
    if (!full.isEmpty()) out["capped_in_file"] = full;
    out["see"] = dir + "/bundle.json";
    return out;
}

QJsonObject runBundle(const QJsonObject &p, Ctx &ctx) {
    Case &c = ctx.kase();
    const QString id = evidenceParam(p, ctx, {});
    const QJsonObject options{{"scope_key", scopeKey(c)}};
    const int limit = limitParam(p);
    if (!forceParam(p)) {
        const QJsonObject d = reusable(c, "bundle", "web.bundle", id, options, "bundle.json");
        if (!d.isEmpty()) {
            const QString dir = c.derivedDir(d["id"].toString());
            QJsonObject out = bundleSummary(readJsonFile(dir + "/bundle.json"), d["id"].toString(), dir, limit);
            out["reused"] = true;
            return out;
        }
    }
    const QJsonObject ev = c.evidenceItem(id);
    const BundleResult r = analyzeBundle(readEvidenceText(c, id), id, ev, c);
    const QString dir = c.beginDerived("bundle", derivedMeta(id, "web.bundle", "web.bundle evidence=" + id, options));
    const QJsonObject sealed = sealOrFail(c, dir, ctx.actor, [&] {
        // the inline map is the evidence's own content, decoded: web.sourcemap acquires it from here, with this origin
        if (!r.inlineMap.isEmpty()) writeFile(dir + "/inline.map", r.inlineMap);
        writeFile(dir + "/bundle.json", jsonBytes(r.doc));
        writeFile(dir + "/bundle.md", bundleMarkdown(r.doc));
        const QJsonObject g = r.doc["graphql"].toObject();
        return QString("%1 addresses, %2 call sites, %3 credential-like values, %4 GraphQL operations in %5 (%6)")
            .arg(r.doc["addresses"].toArray().size()).arg(r.doc["calls_total"].toInt()).arg(r.doc["secrets_total"].toInt())
            .arg(g["operations"].toArray().size()).arg(id, r.doc["type"].toString());
    });
    QJsonObject out = bundleSummary(r.doc, sealed["id"].toString(), dir, limit);
    if (!r.inlineMap.isEmpty()) out["inline_map"] = dir + "/inline.map";
    return out;
}

// --- observed or lead: what a request may reach ------------------------------------------------------------------
// A request goes only to an address the case has observed: the root of an in-scope host and its standard well-known
// files, and what the case's own records show the client requesting or linking. The index is made again from those
// records at each request, so it cannot drift from them: acquisitions (every URL acquired, the Location of a redirect,
// the links, forms, scripts and sitemaps of the pages and files acquired) and sealed web.bundle and web.routes artifacts,
// read only while they are as their seal recorded them. Anything else is a lead, requested only when a scope rule
// says so (Case::kLeadsRule).

const QStringList &wellKnownPaths() {
    static const QStringList p{"/robots.txt", "/sitemap.xml", "/.well-known/security.txt", "/favicon.ico"};
    return p;
}

int defaultPort(const QString &scheme) { return scheme == "https" ? 443 : 80; }

// scheme://host:port of a URL, the port always written
QString originOf(const QUrl &u) {
    const QString scheme = u.scheme().toLower();
    QString host = wireHost(u);
    if (host.contains(':')) host = "[" + host + "]";
    return scheme + "://" + host + ":" + QString::number(u.port(defaultPort(scheme)));
}

QString pathOf(const QUrl &u) {
    const QString p = u.path(QUrl::FullyEncoded);
    return p.isEmpty() ? QStringLiteral("/") : p;
}

// An address the client requests or links, as a pattern requests are matched against: the origin exactly, the path with
// each {placeholder} standing for one segment's value, and the query's items (a value as written, or a placeholder);
// anyQuery: any of the names recorded, with any value (a route inventory's query parameters)
struct SeenAddress {
    QString origin;
    QRegularExpression path;
    QList<QPair<QString, QRegularExpression>> query;
    bool anyQuery = false;
    QSet<QString> names;
    QString from;   // what shows the client requesting it: "a link of E-0002", "bundle D-0007 (fetch at 1:322)"
};

const QString kSentinel = QStringLiteral("xnebulaplaceholderx");

// A pattern from an address as a record shows it ("http://h/api/users/{n}?format={f}"); nullopt when it is not an
// absolute http(s) address
std::optional<SeenAddress> seenPattern(const QString &address, const QString &from, bool anyQuery = false, const QStringList &names = {}) {
    static const QRegularExpression ph("\\{[^{}/?&#=]{0,60}\\}");
    QString text = address.trimmed();
    text.replace(ph, kSentinel);
    const QUrl u(text);
    const QString scheme = u.scheme().toLower();
    if (!u.isValid() || (scheme != "http" && scheme != "https") || wireHost(u).isEmpty() || wireHost(u).contains(kSentinel)) return std::nullopt;
    const auto pattern = [](const QString &literal, const QString &one) {
        QString re = QRegularExpression::escape(literal);
        re.replace(kSentinel, one);
        return QRegularExpression("^" + re + "$");
    };
    SeenAddress s;
    s.origin = originOf(u);
    s.path = pattern(pathOf(u), "([^/]+)");
    s.anyQuery = anyQuery;
    for (const QString &n : names) s.names.insert(n);
    if (!anyQuery)
        for (const auto &[n, v] : QUrlQuery(u).queryItems(QUrl::FullyEncoded)) s.query << qMakePair(n, pattern(v, "([^&#]*)"));
    s.from = from;
    return s;
}

// The values a request gave its placeholders, or nullopt when it does not match the pattern
std::optional<QStringList> matchSeen(const SeenAddress &s, const QUrl &u) {
    if (originOf(u) != s.origin) return std::nullopt;
    const auto m = s.path.match(pathOf(u));
    if (!m.hasMatch()) return std::nullopt;
    QStringList values;
    for (int i = 1; i <= m.lastCapturedIndex(); ++i) values << m.captured(i);
    QList<QPair<QString, QString>> items = QUrlQuery(u).queryItems(QUrl::FullyEncoded);
    if (s.anyQuery) {
        for (const auto &[n, v] : items) {
            if (!s.names.contains(n)) return std::nullopt;
            if (!v.isEmpty()) values << v;
        }
        return values;
    }
    if (items.size() != s.query.size()) return std::nullopt;
    QList<bool> used(s.query.size(), false);
    for (const auto &[n, v] : items) {
        bool matched = false;
        for (int k = 0; k < s.query.size() && !matched; ++k) {
            if (used[k] || s.query[k].first != n) continue;
            const auto qm = s.query[k].second.match(v);
            if (!qm.hasMatch()) continue;
            used[k] = matched = true;
            for (int i = 1; i <= qm.lastCapturedIndex(); ++i) values << qm.captured(i);
        }
        if (!matched) return std::nullopt;
    }
    return values;
}

// The addresses an acquired page or file links to: href, src, action and the like in HTML, <loc> in a sitemap, Sitemap:
// lines of a robots.txt (never its Allow or Disallow lines, which name paths, not links)
QStringList linksIn(const QString &text, const QString &name, const QString &contentType) {
    QStringList out;
    const QString type = contentType.toLower(), lower = name.toLower();
    if (type.contains("html") || lower.endsWith(".html") || lower.endsWith(".htm") || looksLikeHtml(name, text.left(4096))) {
        static const QRegularExpression attr(R"re(<[A-Za-z][\w-]{0,20}\b[^<>]*?\s(?:href|src|action|formaction|poster|data)\s*=\s*(?:"([^"]*)"|'([^']*)'|([^\s"'<>`]+)))re",
                                             QRegularExpression::CaseInsensitiveOption);
        for (auto it = attr.globalMatch(text); it.hasNext() && out.size() < 5000;) {
            const auto m = it.next();
            out << (m.capturedLength(1) ? m.captured(1) : m.capturedLength(2) ? m.captured(2) : m.captured(3));
        }
    }
    if (type.contains("xml") || lower.endsWith(".xml")) {
        static const QRegularExpression loc("<loc>\\s*([^<\\s]+)\\s*</loc>", QRegularExpression::CaseInsensitiveOption);
        for (auto it = loc.globalMatch(text); it.hasNext() && out.size() < 5000;) out << it.next().captured(1);
    }
    if (lower == "robots.txt" || lower.endsWith(" robots.txt")) {
        static const QRegularExpression sitemap("^\\s*sitemap\\s*:\\s*(\\S+)", QRegularExpression::CaseInsensitiveOption | QRegularExpression::MultilineOption);
        for (auto it = sitemap.globalMatch(text); it.hasNext() && out.size() < 5000;) out << it.next().captured(1);
    }
    return out;
}

// An original's text when it is text (no NUL in its first 64 KiB), at most max bytes; "" otherwise, or when it cannot
// be read (a damaged evidence folder is case.verify's to report, not a reason to refuse a request)
QString evidenceText(const Case &c, const QString &id, qint64 max) {
    try {
        QFile f(c.evidenceFile(id));
        if (QFileInfo(f.fileName()).isSymLink() || !f.open(QIODevice::ReadOnly)) return {};
        const QByteArray data = f.read(max);
        return data.left(65536).contains('\0') ? QString() : QString::fromUtf8(data);
    } catch (const Error &) {
        return {};
    }
}

struct ObservedIndex {
    QList<SeenAddress> seen;
    QStringList texts;   // what the case acquired, as text: where the values the client shows are looked for
    QStringList problems;   // artifacts not read because they changed since their seal
};

// The index, made from the case's records as they are now
ObservedIndex observedIndex(const Case &c) {
    ObservedIndex idx;
    const auto add = [&](const QString &address, const QString &from) {
        if (const auto s = seenPattern(address, from)) idx.seen << *s;
    };
    qint64 textBytes = 0;
    for (const QJsonValue &v : c.evidence()) {
        const QJsonObject e = v.toObject();
        const QString id = e["id"].toString(), method = e["method"].toString();
        // every acquisition of the same bytes, each under its own URL
        QList<QJsonObject> acquisitions{e};
        for (const QJsonValue &a : e["acquisitions"].toArray()) acquisitions << a.toObject();
        QString text;
        bool read = false;
        for (const QJsonObject &a : acquisitions) {
            if (!a["method"].toString().startsWith(QLatin1String("http get (curl)"))) continue;
            const QJsonObject http = a["http"].toObject();
            const QString url = http["url"].toString(a["source"].toString());
            add(url, "acquired as " + id);
            if (!http["redirect_url"].toString().isEmpty()) add(QUrl(url).resolved(QUrl(http["redirect_url"].toString())).toString(QUrl::FullyEncoded), "the redirect of " + id);
            if (a["method"].toString() != "http get (curl)") continue;   // the request and headers items: no links
            if (!read) {
                read = true;
                const qint64 size = e["size"].toInteger();
                if (size > 0 && size <= (16 << 20) && textBytes + size <= (256 << 20)) {
                    text = evidenceText(c, id, 16 << 20);
                    if (!text.isEmpty()) {
                        textBytes += size;
                        idx.texts << text;
                    }
                }
            }
            if (text.isEmpty() || (http["status"].toInt() >= 300 && http["status"].toInt() < 400)) continue;
            QUrl base(url);
            // a page's <base href> is what its relative links resolve against
            static const QRegularExpression baseTag(R"re(<base\b[^>]*\bhref\s*=\s*["']?([^"'\s>]+))re", QRegularExpression::CaseInsensitiveOption);
            if (const auto b = baseTag.match(text.left(65536)); b.hasMatch()) base = base.resolved(QUrl(b.captured(1)));
            for (const QString &link : linksIn(text, a["name"].toString(e["name"].toString()), http["content_type"].toString())) {
                const QString l = link.trimmed();
                if (l.isEmpty() || l.startsWith('#')) continue;
                const QUrl target = base.resolved(QUrl(l)).adjusted(QUrl::RemoveFragment);
                add(target.toString(QUrl::FullyEncoded), "a link of " + id);
            }
        }
        // other acquired text (an APK's resources, a HAR): values the client shows. Not the request and response headers
        // of an acquisition (dates and sizes are no values a client shows), nor what was sent
        if (!read && !method.startsWith(QLatin1String("http get (curl),"))) {
            const qint64 size = e["size"].toInteger();
            if (size > 0 && size <= (16 << 20) && textBytes + size <= (256 << 20)) {
                const QString other = evidenceText(c, id, 16 << 20);
                if (!other.isEmpty()) {
                    idx.texts << other;
                    textBytes += size;
                }
            }
        }
    }
    for (const QJsonValue &v : c.derived()) {
        const QJsonObject d = v.toObject();
        if (d["status"].toString() != "sealed" || d["failed"].toBool()) continue;
        const QString id = d["id"].toString(), method = d["method"].toString();
        if (method != "web.bundle" && method != "web.routes") continue;
        // what the client requests, as the target served it (a bundle of a file web.acquire fetched) or as a capture
        // recorded it (a HAR imported or built from a proxy capture); a file the team added by hand, or a source
        // recovered from a map, shows no request of the client
        const QString input = d["inputs"].toArray().first().toString();
        QString from;
        try {
            from = input.startsWith("E-") ? c.evidenceItem(input)["method"].toString() : QString();
        } catch (const Error &) {
        }
        if (method == "web.bundle" ? !from.startsWith(QLatin1String("http get (curl)")) : from != "HAR import" && !from.startsWith(QLatin1String("proxy capture")))
            continue;
        QJsonObject doc;
        try {
            doc = QJsonDocument::fromJson(c.sealedFile(id, method == "web.bundle" ? "bundle.json" : "routes.json", kMaxText)).object();
        } catch (const Error &e) {
            idx.problems << e.message();
            continue;
        }
        if (method == "web.bundle") {
            const QString where = "bundle " + id;
            for (const QJsonValue &r : doc["to_request"].toArray())
                add(r.toObject()["request"].toString(), where + " (" + r.toObject()["call"].toString() + ")");
            for (const QJsonValue &a : doc["addresses"].toArray())
                if (a.toObject()["label"].toString() == "observed") add(a.toObject()["request"].toString(), where);
            for (const QJsonValue &s : doc["scripts"].toArray()) add(s.toObject()["request"].toString(), where + " (a script of the page)");
            add(doc["sourcemap"].toObject()["request"].toString(), where + " (sourceMappingURL)");
        } else {
            for (const QJsonValue &r : doc["routes"].toArray()) {
                const QJsonObject o = r.toObject();
                if (o["method"].toString() != "GET") continue;
                QStringList names;
                for (const QJsonValue &n : o["query_params"].toArray()) names << n.toString();
                for (const QJsonValue &sch : o["schemes"].toArray())
                    if (const auto s = seenPattern(sch.toString() + "://" + o["host"].toString() + o["path"].toString(), "route inventory " + id, true, names))
                        idx.seen << *s;
            }
        }
    }
    return idx;
}

// Whether value appears in text as a whole token (not inside a longer word or number)
bool showsToken(const QString &text, const QString &value) {
    const auto word = [](QChar ch) { return ch.isLetterOrNumber() || ch == '_' || ch == '-'; };
    for (qsizetype i = text.indexOf(value); i >= 0; i = text.indexOf(value, i + 1)) {
        const qsizetype end = i + value.size();
        if ((i == 0 || !word(text[i - 1])) && (end >= text.size() || !word(text[end]))) return true;
    }
    return false;
}

// What lets a request reach url (the effective address: with the host of a Host header, when one is sent): "" when it
// is a lead, else why it is observed
QString observedBasisOf(const Case &c, const QUrl &url, QString *leadWhy) {
    const QString path = pathOf(url);
    if (path == "/" && !url.hasQuery()) return QStringLiteral("the root of an in-scope host");
    if (wellKnownPaths().contains(path) && !url.hasQuery()) return QStringLiteral("a standard well-known file of an in-scope host");
    const ObservedIndex idx = observedIndex(c);
    QString unshown;
    for (const SeenAddress &s : idx.seen) {
        const auto values = matchSeen(s, url);
        if (!values) continue;
        QString missing;
        for (const QString &raw : *values) {
            const QString v = QUrl::fromPercentEncoding(raw.toUtf8());
            if (v.isEmpty()) continue;
            if (v == "." || v == ".." || v.contains('/')) {
                missing = raw;
                break;
            }
            if (!std::any_of(idx.texts.cbegin(), idx.texts.cend(), [&](const QString &t) { return showsToken(t, v); })) {
                missing = raw;
                break;
            }
        }
        if (missing.isEmpty()) return s.from;
        unshown = "it fits an address the client requests (" + s.from + "), but the value \"" + Patterns::redactText(missing.left(80)) +
                  "\" in it does not appear in anything the case acquired: a value the client shows is used, never a guessed or enumerated one";
    }
    if (leadWhy) {
        *leadWhy = unshown;
        if (!idx.problems.isEmpty()) *leadWhy += (leadWhy->isEmpty() ? "" : "; ") + QString("not read: ") + idx.problems.join("; ");
    }
    return {};
}

// Refuses a request to an address the case has not observed (a lead), unless a scope rule allows leads
void refuseLeadOf(const Case &c, const QUrl &url, const QString &method) {
    if (c.allowsLeads()) return;
    QString why;
    if (!observedBasisOf(c, url, &why).isEmpty()) return;
    throw Refused("refused: " + Web::shownUrl(url.toString(QUrl::FullyEncoded)) + " is a lead, not an address the case has observed" +
                  (why.isEmpty() ? QString() : " (" + why + ")") + ". Nothing was sent. Requesting leads is allowed only when a scope "
                  "rule starts \"" + Case::kLeadsRule + "\", which the examiner sets: record the lead (a finding or the task's result) "
                  "and ask the lead, who asks the examiner. " + method + " requests what the client was seen requesting or linking "
                  "(web.bundle's observed addresses and to_request, the links, forms, scripts and redirects of acquired pages and "
                  "sitemaps, a route inventory), an in-scope host's root and its well-known files (robots.txt, sitemap.xml, "
                  "/.well-known/security.txt, favicon.ico); a path from robots.txt, a comment, a string in code or a guess is a lead");
}

// --- source maps -------------------------------------------------------------------------------------------------

struct MapSource {
    QString original, resolved;
    QJsonValue content;
    int section = -1;
};

void collectSources(const QJsonObject &map, int section, QList<MapSource> &out, QJsonArray &external, int depth) {
    if (map.contains("sections")) {
        if (depth > 2) throw Error("source map sections nest too deep");
        const QJsonArray secs = map["sections"].toArray();
        for (int i = 0; i < secs.size(); ++i) {
            const QJsonObject s = secs[i].toObject();
            if (s["map"].isObject()) collectSources(s["map"].toObject(), section >= 0 ? section : i, out, external, depth + 1);
            else if (s.contains("url")) external << QJsonObject{{"section", i}, {"url", Web::scrub(cleanName(s["url"].toString(), 500))}};
        }
        return;
    }
    const QJsonArray sources = map["sources"].toArray();
    const QJsonArray contents = map["sourcesContent"].toArray();
    const QString root = map["sourceRoot"].toString();
    for (int i = 0; i < sources.size(); ++i) {
        const QString src = sources[i].toString();
        QString resolved = src;
        if (!root.isEmpty() && !src.contains("://")) resolved = root + (root.endsWith('/') ? "" : "/") + src;
        out << MapSource{src, resolved, i < contents.size() ? contents[i] : QJsonValue(), section};
    }
}

bool insideDir(const QString &path, const QString &root) { return path == root || path.startsWith(root + "/"); }

// The paths written so far (case-insensitive, because Windows and macOS file systems are) and, for each name that was
// taken, the next "~N" suffix to try: a map that names thousands of sources alike costs one probe each, not one per
// earlier twin
struct Taken {
    QSet<QString> paths;
    QHash<QString, int> next;
};

// A free relative path for rel, "" when even the suffixes run out
QString uniquePath(const QString &rel, Taken &taken, const QString &root) {
    const auto isFree = [&](const QString &r) { return !taken.paths.contains(r.toLower()) && !QFileInfo::exists(root + "/" + r); };
    if (isFree(rel)) return rel;
    const QString dir = rel.contains('/') ? rel.section('/', 0, -2) + "/" : QString();
    const QString name = rel.section('/', -1);
    const int dot = name.lastIndexOf('.');
    const QString stem = dot > 0 ? name.left(dot) : name, ext = dot > 0 ? name.mid(dot) : QString();
    int &n = taken.next[(dir + stem + QChar(0x1f) + ext).toLower()];
    n = std::max(n, 2);
    for (int tries = 0; tries < 1000; ++tries) {
        const QString cand = dir + stem + "~" + QString::number(n++) + ext;
        if (isFree(cand)) return cand;
    }
    return {};
}

// Writes one source under root; returns the relative path, or "" with why in *problem
QString writeSource(const QString &root, QString rel, const QByteArray &data, Taken &taken, QString *problem) {
    rel = uniquePath(rel, taken, root);
    if (rel.isEmpty()) { *problem = "no free name for it (too many sources with the same name)"; return {}; }
    const QString full = QDir::cleanPath(root + "/" + rel);
    if (!insideDir(full, root) || full == root) { *problem = "the path leaves sources/"; return {}; }
    const QString parent = QFileInfo(full).absolutePath();
    if (!QDir().mkpath(parent)) { *problem = "cannot create its folder (a file has the same name)"; return {}; }
    if (!insideDir(QDir(parent).canonicalPath(), root)) { *problem = "its folder resolves outside sources/"; return {}; }
    QFile f(full);
    // NewOnly: never through an existing file or link
    if (!f.open(QIODevice::WriteOnly | QIODevice::NewOnly) || f.write(data) != data.size()) { *problem = "cannot write: " + f.errorString(); return {}; }
    f.close();
    if (!insideDir(QFileInfo(full).canonicalFilePath(), root)) {
        QFile::remove(full);
        *problem = "it resolves outside sources/";
        return {};
    }
    taken.paths.insert(rel.toLower());
    return rel;
}

bool appSource(const QString &rel) {
    return !rel.startsWith("node_modules/") && !rel.contains("/node_modules/") && !rel.startsWith("webpack/") && !rel.startsWith("(webpack)");
}

QByteArray sourcemapMarkdown(const QJsonObject &doc) {
    QString s = "# Sources recovered from " + doc["input"].toString() + "\n\n";
    s += QString("Map for `%1`: %2 sources, %3 written under sources/, %4 without content, %5 refused, %6 external sections.\n\n")
             .arg(md(doc["file"].toString())).arg(doc["sources"].toArray().size()).arg(doc["written"].toInt()).arg(doc["without_content"].toInt())
             .arg(doc["refused"].toArray().size()).arg(doc["external_sections"].toArray().size());
    s += "| Path | Original | Size | SHA-256 |\n|---|---|---|---|\n";
    for (const QJsonValue &v : doc["sources"].toArray()) {
        const QJsonObject e = v.toObject();
        const QString path = e.contains("path") ? "`" + md(e["path"].toString(), 300) + "`" : (e["had_content"].toBool() ? "(refused)" : "(no content)");
        s += QString("| %1 | %2 | %3 | %4 |\n").arg(path, md(e["original"].toString(), 300)).arg(e["size"].toInt()).arg(e["sha256"].toString().left(16));
    }
    for (const QJsonValue &v : doc["refused"].toArray())
        s += "\nRefused: " + md(v.toObject()["original"].toString(), 300) + ": " + v.toObject()["reason"].toString() + "\n";
    return s.toUtf8();
}

QJsonObject sourcemapSummary(const QJsonObject &doc, const QString &derivedId, const QString &dir, int limit) {
    QMap<QString, int> top;
    QJsonArray app, lib;
    int appCount = 0;
    for (const QJsonValue &v : doc["sources"].toArray()) {
        const QString rel = v.toObject()["path"].toString();
        if (rel.isEmpty()) continue;
        ++top[rel.contains('/') ? rel.section('/', 0, 0) + "/" : rel];
        if (appSource(rel)) {
            ++appCount;
            app << rel;
        } else {
            lib << rel;
        }
    }
    QJsonObject topDirs;
    QList<QPair<int, QString>> byCount;
    for (auto it = top.begin(); it != top.end(); ++it) byCount << qMakePair(-it.value(), it.key());
    std::sort(byCount.begin(), byCount.end());
    for (int i = 0; i < byCount.size() && i < 30; ++i) topDirs[byCount[i].second] = -byCount[i].first;
    QJsonArray paths = app;
    for (const QJsonValue &v : lib) paths << v;
    QJsonArray refused;
    for (const QJsonValue &v : capped(doc["refused"].toArray(), limit)) refused << v;
    return {{"derived", derivedId}, {"input", doc["input"]}, {"file", doc["file"]}, {"sources", int(doc["sources"].toArray().size())},
            {"written", doc["written"]}, {"without_content", doc["without_content"]}, {"refused", refused}, {"bytes", doc["bytes"]},
            {"external_sections", capped(doc["external_sections"].toArray(), limit)}, {"app_sources", appCount}, {"top_dirs", topDirs},
            {"paths", capped(paths, limit)}, {"truncated", std::max(0, int(paths.size()) - limit)}, {"dir", dir + "/sources"},
            {"see", dir + "/sources.json"}};
}

QJsonObject runSourcemap(const QJsonObject &p, Ctx &ctx) {
    Case &c = ctx.kase();
    const QString id = evidenceParam(p, ctx, {});
    const int limit = limitParam(p);
    if (!forceParam(p)) {
        const QJsonObject d = reusable(c, "sourcemap", "web.sourcemap", id, {}, "sources.json");
        if (!d.isEmpty()) {
            const QString dir = c.derivedDir(d["id"].toString());
            QJsonObject out = sourcemapSummary(readJsonFile(dir + "/sources.json"), d["id"].toString(), dir, limit);
            out["reused"] = true;
            return out;
        }
    }
    QString text = readEvidenceText(c, id);
    if (text.startsWith(")]}")) text = text.section('\n', 1);   // the XSSI guard the spec allows in front of a map
    QJsonParseError err;
    const QJsonDocument d = QJsonDocument::fromJson(text.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError || !d.isObject())
        throw Error(id + " is not a source map: " + (err.error != QJsonParseError::NoError ? err.errorString() + " at byte " + QString::number(err.offset) : "not a JSON object"));
    const QJsonObject map = d.object();
    if (!map.contains("sources") && !map.contains("sections")) throw Error(id + " is not a source map: it has neither sources nor sections");
    QList<MapSource> sources;
    QJsonArray external;
    collectSources(map, -1, sources, external, 0);

    const QString dir = c.beginDerived("sourcemap", derivedMeta(id, "web.sourcemap", "web.sourcemap evidence=" + id, {}));
    QJsonObject doc;
    const QJsonObject sealed = sealOrFail(c, dir, ctx.actor, [&] {
        QDir().mkpath(dir + "/sources");
        const QString root = QDir(dir + "/sources").canonicalPath();
        if (root.isEmpty()) throw Error("cannot create " + dir + "/sources");
        Taken taken;
        QJsonArray entries, refused;
        int written = 0, without = 0;
        qint64 bytes = 0;
        for (int i = 0; i < sources.size(); ++i) {
            const MapSource &s = sources[i];
            // the names are the map's: a URL among them keeps no query value or credential in the records, or in the
            // file name made from it (the files hold the sources themselves, the evidence's own content)
            const QString original = Web::scrub(cleanName(s.original, 500));
            QJsonObject e{{"index", i}, {"original", original}, {"had_content", s.content.isString()}};
            if (s.section >= 0) e["section"] = s.section;
            if (!s.content.isString()) {
                ++without;
                entries << e;
                continue;
            }
            const QByteArray data = s.content.toString().toUtf8();
            QString rel = Web::sourcePath(Web::scrub(s.resolved));
            if (rel.isEmpty()) rel = "source-" + QString::number(i);
            QString problem;
            QString got = writeSource(root, rel, data, taken, &problem);
            if (got.isEmpty() && problem.startsWith("cannot create its folder")) {
                // "a" is a file and "a/b.js" needs it as a folder: keep the source, flat, under a folder of its own
                problem.clear();
                got = writeSource(root, "_conflicts/" + QString::number(i) + "-" + rel.section('/', -1), data, taken, &problem);
            }
            if (got.isEmpty()) {
                refused << QJsonObject{{"index", i}, {"original", original}, {"reason", problem}};
                e["refused"] = problem;
            } else {
                e["path"] = got;
                e["size"] = int(data.size());
                e["sha256"] = sha256Hex(data);
                ++written;
                bytes += data.size();
            }
            entries << e;
        }
        doc = QJsonObject{{"input", id}, {"file", Web::scrub(cleanName(map["file"].toString(), 300))}, {"version", map["version"]},
                          {"sections", int(map["sections"].toArray().size())}, {"sources", entries}, {"written", written},
                          {"without_content", without}, {"refused", refused}, {"external_sections", external}, {"bytes", bytes}};
        writeFile(dir + "/sources.json", jsonBytes(doc));
        writeFile(dir + "/sourcemap.md", sourcemapMarkdown(doc));
        return QString("%1 sources recovered from %2 (%3 without content, %4 refused)").arg(written).arg(id).arg(without).arg(refused.size());
    });
    return sourcemapSummary(doc, sealed["id"].toString(), dir, limit);
}

} // namespace

QList<Method> webMethods() {
    QList<Method> m;
    m << Method{"web.import_har",
                "Imports a HAR capture (DevTools export, mitmproxy, Burp, ZAP) as evidence (method \"HAR import\", the HAR's creator "
                "recorded as the tool), then maps it with web.routes. Returns the evidence record and the route summary.",
                schema({{"path", str("the HAR file")}, {"source", str("where it came from (default: its path)")},
                        {"description", str("what it captures: whose session, which flows, when")},
                        {"limit", num("routes and hosts returned, default 100")}},
                       {"path"}),
                Method::Write, true,
                [](const QJsonObject &p, Ctx &ctx) -> QJsonValue {
                    Case &c = ctx.kase();
                    const QString path = absPath(ctx, reqStr(p, "path"));
                    // check before acquiring, so a wrong file does not become evidence of the case; a device or a pipe is
                    // not a capture (and /dev/zero never ends)
                    QByteArray data = readRegular(path, kMaxText, "the HAR file");
                    if (data.startsWith("\xEF\xBB\xBF")) data.remove(0, 3);
                    const QJsonObject log = QJsonDocument::fromJson(data).object()["log"].toObject();
                    if (!log["entries"].isArray()) throw Error(path + " is not a HAR file (no log.entries)");
                    const QJsonObject creator = log["creator"].toObject();
                    QJsonObject meta{{"method", "HAR import"}, {"tool", cleanName(creator["name"].toString(), 100)},
                                     {"tool_version", cleanName(creator["version"].toString(), 60)}};
                    // both go into the evidence record and its custody entry: a URL among them keeps no credential
                    if (p.contains("source")) meta["source"] = shownValue(p["source"].toString());
                    meta["description"] = Web::scrub(p["description"].toString(QString("HAR capture, %1 entries").arg(log["entries"].toArray().size())));
                    // an original already in evidence/ is that evidence; a HAR in a derived artifact keeps its origin
                    const QJsonObject ev = c.evidenceItem(c.resolveEvidence(path, meta, ctx.actor, ctx.cwd));
                    QJsonObject params{{"evidence", ev["id"]}};
                    if (p.contains("limit")) params["limit"] = p["limit"];
                    QJsonObject out = call("web.routes", params, ctx).toObject();
                    out["evidence"] = compactEvidence(ev);
                    return out;
                }};
    m << Method{"web.routes",
                "Route inventory of a HAR (evidence id or path): for each host, method and path template (/users/{id}) the request count, "
                "status codes, response types, query parameter names, request body types and top-level JSON keys, authentication by name "
                "only (Authorization scheme, cookie names, API-key headers; never values), first and last seen, GraphQL operations and "
                "WebSocket upgrades, the attributes of every cookie a route sets (Secure, HttpOnly, SameSite, Path, Domain, expiry), each "
                "marked in or out of scope (hosts in their ASCII form, xn--), plus a per-host summary. Names that are values in disguise "
                "(a token sent as a bare query string or body, a JWT as a JSON key) are masked. Writes routes.json and routes.md (derived "
                "kind routes) and returns the busiest routes. The same HAR, host filter and scope reuse the last inventory web.routes "
                "sealed with this version of nebula unless force=true.",
                schema({{"evidence", str("HAR evidence id (E-0001) or path")}, {"host", str("only this host (or *.example.com)")},
                        {"limit", num("routes and hosts returned, default 100 (the files hold all)")}, {"force", boolean("rebuild even if done before")}},
                       {"evidence"}),
                Method::Write, true, [](const QJsonObject &p, Ctx &ctx) -> QJsonValue { return runRoutes(p, ctx); }};
    m << Method{"web.acquire",
                "Fetches one URL with curl (GET, 60 s, redirects not followed, never through a proxy the environment names) and keeps "
                "the response body as evidence (method \"http get (curl)\"), with the request as curl sent it, the raw response headers "
                "and, for https, the certificate chain as child evidence. A response that is not a success is named for what it is "
                "(\"404 sitemap.xml\"), and every URL keeps its own request item even when its body is the same as another's. Records "
                "status, the URL fetched, final URL, content type, remote IP, the request line and headers curl sent (its own "
                "User-Agent included), response headers, size, timings and the TLS verification result. The URL's host, a Host header "
                "and a proxy, if given, must be in scope; what curl fetches is the URL as checked (lowercase scheme and host, ASCII "
                "host, no fragment), and a URL with user info is refused. A redirect's Location is reported, not followed: acquire it "
                "next if it is in scope. Records show URLs as fetched with only credential-like values masked (a token in the query or "
                "the path, a session id; page=2 stays) and request headers masked except plain ones (Accept, User-Agent, ...); the "
                "custody log masks every query value. Pass credentials with headers_file so they stay out of the custody log too. "
                "A request that carries a credential found in evidence (by a scanner: a token in a bundle, a key in an APK), in the "
                "URL, a header or headers_file, is refused unless a rule of the scope starts \"Credentials found in evidence may be used\". "
                "A request goes only to an address the case has observed: an in-scope host's root and its well-known files (robots.txt, "
                "sitemap.xml, /.well-known/security.txt, favicon.ico), a URL acquired before or its redirect, a link, form or script of "
                "an acquired page or sitemap, web.bundle's observed addresses (to_request) and the GET routes of a route inventory "
                "({n} in them: a value something acquired shows). Anything else (a path from robots.txt, a comment, a string in code, a "
                "guess) is a lead, refused unless a rule of the scope starts \"Leads may be requested\".",
                schema({{"url", str("http:// or https:// URL to fetch (in scope, no user info)")},
                        {"headers", arr("request headers, \"Name: value\" with a value (a Host header must be in scope too)")},
                        {"headers_file", str("file with one \"Name: value\" per line (for credentials: its contents are not logged)")},
                        {"user_agent", str("User-Agent to send (default: curl's own); not together with a User-Agent header")},
                        {"proxy", str("http://host:port of an HTTP proxy to send the request through (in scope, recorded); by default none")},
                        {"description", str("what is being acquired and why")}},
                       {"url"}),
                Method::Active, true, [](const QJsonObject &p, Ctx &ctx) -> QJsonValue { return runAcquire(p, ctx); }};
    m << Method{"web.bundle",
                "Static analysis of a JavaScript bundle or an HTML page (evidence id or path), minified files included: URLs, API paths, "
                "hosts (ASCII form) and IPs with line and column (only credential-like values masked), credential-like values (masked, "
                "with a fingerprint that is the same for the same value across the case), network call sites (fetch, axios, "
                "XMLHttpRequest.open, $.ajax, WebSocket, EventSource, sendBeacon) with their URL argument and, when the file tells, "
                "the address it resolves to (config.apiBaseUrl + \"/me\" with apiBaseUrl a constant; every call's address is listed "
                "among the endpoints, \"/me\" included), GraphQL operations "
                "and gql tags, the sourceMappingURL (an inline map is extracted to inline.map), bundler and framework hints (webpack, "
                "Vite, Next.js, Nuxt, React, Vue, Angular, ...) and config-like keys (apiUrl, baseURL, endpoint, ...). For HTML also the "
                "<script src> list and the inline scripts. Hosts are marked in or out of scope. Every address carries a label and the "
                "reason: observed (the client's own code requests it: a call site that resolves to it, a link, form or script of the "
                "page, the source map the file names; with the call kind) or lead (a string no call uses, a comment, a piece of an "
                "address a call builds). to_request lists the in-scope observed addresses with the URL to request plainly and a note "
                "when the code sends a credential or fills in a value; web.acquire refuses a lead unless a scope rule allows leads. Writes bundle.json "
                "and bundle.md (kind bundle).",
                schema({{"evidence", str("evidence id or path of a .js file or an HTML page")}, {"limit", num("entries returned per list, default 100")},
                        {"force", boolean("analyse again even if done before")}},
                       {"evidence"}),
                Method::Write, true, [](const QJsonObject &p, Ctx &ctx) -> QJsonValue { return runBundle(p, ctx); }};
    m << Method{"web.sourcemap",
                "Recovers original sources from a source map (v3, index maps with sections included): every sourcesContent entry is "
                "written under sources/ in a derived artifact (kind sourcemap) with a sanitized relative path (webpack://, file:// and "
                "every '..' dropped; nothing can land outside sources/). sources.json lists path, original name, size, SHA-256 and "
                "whether content was present. Returns counts, top folders and the application paths first. Run web.bundle on recovered "
                "files for their endpoints and secrets.",
                schema({{"evidence", str("evidence id or path of the .map file")}, {"limit", num("paths returned, default 100")},
                        {"force", boolean("recover again even if done before")}},
                       {"evidence"}),
                Method::Write, true, [](const QJsonObject &p, Ctx &ctx) -> QJsonValue { return runSourcemap(p, ctx); }};
    return m;
}

namespace Web {

QString observedBasis(const Case &c, const QUrl &url) { return observedBasisOf(c, url, nullptr); }

void refuseLead(const Case &c, const QUrl &url, const QString &method) { refuseLeadOf(c, url, method); }

} // namespace Web

} // namespace Fx
