#include "instrument.h"
#include "paths.h"
#include "case.h"
#include "patterns.h"
#include "runner.h"
#include "web.h"
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QHostAddress>
#include <QJsonDocument>
#include <QMap>
#include <QMutex>
#include <QRegularExpression>
#include <QSet>
#include <QStringDecoder>
#include <QTcpServer>
#include <QThread>
#include <QUrl>
#include <QUrlQuery>
#include <algorithm>
#include <cmath>
#include <functional>

namespace Fx {

// --- pure helpers -----------------------------------------------------------------------------------------------

namespace Instrument {

namespace {

bool asciiHostChar(QChar c) {
    const ushort u = c.unicode();
    return (u >= 'a' && u <= 'z') || (u >= '0' && u <= '9') || u == '-' || u == '_' || u == ':';
}

// Everything but [a-z0-9-_:] escaped, so a host is matched literally by Python's re
QString reEscape(const QString &s) {
    QString r;
    for (const QChar c : s) {
        if (!asciiHostChar(c)) r += '\\';
        r += c;
    }
    return r;
}

// A table as frida-ls-devices and frida-ps print it: a header line, a line of dashes per column, then rows. The
// dashes give each column's start, which is what lets a name with spaces stay one cell.
QList<QJsonObject> parseTable(const QString &text) {
    const QStringList lines = text.split('\n');
    static const QRegularExpression dashes("^[ \\t-]*--[ \\t-]*$");
    int dash = -1;
    for (int i = 1; i < lines.size() && dash < 0; ++i)
        if (dashes.match(lines[i].section('\r', 0, 0)).hasMatch()) dash = i;
    if (dash < 0) return {};
    const QString d = lines[dash].section('\r', 0, 0);
    QList<int> starts;
    for (int i = 0; i < d.size(); ++i)
        if (d[i] == '-' && (i == 0 || d[i - 1] != '-')) starts << i;
    const auto cells = [&](const QString &line) {
        QStringList c;
        for (int k = 0; k < starts.size(); ++k) {
            const int from = starts[k];
            const int to = k + 1 < starts.size() ? starts[k + 1] : line.size();
            c << (from < line.size() ? line.mid(from, to - from).trimmed() : QString());
        }
        return c;
    };
    // header names have no spaces, but may be right-aligned (PID) and wider than their column
    QStringList headers = lines[dash - 1].section('\r', 0, 0).toLower().split(QRegularExpression("\\s+"), Qt::SkipEmptyParts);
    if (headers.size() != starts.size()) headers = cells(lines[dash - 1].section('\r', 0, 0).toLower());
    QList<QJsonObject> rows;
    for (int i = dash + 1; i < lines.size(); ++i) {
        const QString line = lines[i].section('\r', 0, 0);
        if (line.trimmed().isEmpty()) continue;
        const QStringList c = cells(line);
        QJsonObject row;
        for (int k = 0; k < headers.size() && k < c.size(); ++k) row[headers[k]] = c[k];
        rows << row;
    }
    return rows;
}

// --- a small DER reader, enough for the parts of an X.509 certificate this needs

struct Tlv {
    int tag = -1;
    int pos = 0;   // where the tag is
    int hdr = 0;   // tag and length bytes
    int len = 0;   // content bytes
    int end() const { return pos + hdr + len; }
    int content() const { return pos + hdr; }
};

bool readTlv(const QByteArray &d, int pos, Tlv &t) {
    if (pos < 0 || pos + 2 > d.size()) return false;
    t.pos = pos;
    t.tag = uchar(d[pos]);
    qint64 len = uchar(d[pos + 1]);
    int hdr = 2;
    if (len & 0x80) {
        const int n = int(len & 0x7f);
        if (n == 0 || n > 4 || pos + 2 + n > d.size()) return false;
        len = 0;
        for (int i = 0; i < n; ++i) len = (len << 8) | uchar(d[pos + 2 + i]);
        hdr += n;
    }
    if (pos + hdr + len > d.size()) return false;
    t.hdr = hdr;
    t.len = int(len);
    return true;
}

QList<Tlv> children(const QByteArray &d, const Tlv &parent) {
    QList<Tlv> out;
    int pos = parent.content();
    while (pos < parent.end()) {
        Tlv t;
        if (!readTlv(d, pos, t) || t.end() > parent.end()) throw Error("not a certificate: malformed DER");
        out << t;
        pos = t.end();
    }
    return out;
}

QString oidText(const QByteArray &d, const Tlv &t) {
    const QByteArray b = d.mid(t.content(), t.len);
    static const QHash<QByteArray, QString> known{
        {QByteArray::fromHex("550403"), "CN"}, {QByteArray::fromHex("550406"), "C"}, {QByteArray::fromHex("550407"), "L"},
        {QByteArray::fromHex("550408"), "ST"}, {QByteArray::fromHex("55040a"), "O"}, {QByteArray::fromHex("55040b"), "OU"},
        {QByteArray::fromHex("2a864886f70d010901"), "emailAddress"}};
    if (known.contains(b)) return known[b];
    if (b.isEmpty()) return {};
    QStringList parts{QString::number(uchar(b[0]) / 40), QString::number(uchar(b[0]) % 40)};
    quint64 v = 0;
    for (int i = 1; i < b.size(); ++i) {
        v = (v << 7) | (uchar(b[i]) & 0x7f);
        if (!(uchar(b[i]) & 0x80)) {
            parts << QString::number(v);
            v = 0;
        }
    }
    return parts.join('.');
}

QString stringValue(const QByteArray &d, const Tlv &t) {
    const QByteArray b = d.mid(t.content(), t.len);
    switch (t.tag) {
    case 0x0c: return QString::fromUtf8(b);                                   // UTF8String
    case 0x13: case 0x16: case 0x14: return QString::fromLatin1(b);           // Printable, IA5, T61
    case 0x1e: {                                                              // BMPString (UTF-16BE)
        QString s;
        for (int i = 0; i + 1 < b.size(); i += 2) s += QChar(ushort((uchar(b[i]) << 8) | uchar(b[i + 1])));
        return s;
    }
    default: return "#" + QString::fromLatin1(b.toHex());
    }
}

QString nameText(const QByteArray &d, const Tlv &name) {
    QStringList parts;
    for (const Tlv &set : children(d, name))
        for (const Tlv &atv : children(d, set)) {
            const QList<Tlv> kv = children(d, atv);
            if (kv.size() == 2 && kv[0].tag == 0x06) parts << oidText(d, kv[0]) + "=" + stringValue(d, kv[1]);
        }
    return parts.join(", ");
}

QString timeText(const QByteArray &d, const Tlv &t) {
    QString s = QString::fromLatin1(d.mid(t.content(), t.len));
    if (t.tag == 0x17 && s.size() >= 12) s = (s.left(2).toInt() >= 50 ? "19" : "20") + s;   // UTCTime: two-digit year
    if (s.size() < 14) return s;
    return s.left(4) + "-" + s.mid(4, 2) + "-" + s.mid(6, 2) + "T" + s.mid(8, 2) + ":" + s.mid(10, 2) + ":" + s.mid(12, 2) + "Z";
}

// A JSON value from a flows.jsonl field that may be absent or null
QString text(const QJsonValue &v) { return v.isString() ? v.toString() : QString(); }

QJsonArray harHeaders(const QJsonValue &pairs) {
    QJsonArray out;
    for (const QJsonValue &p : pairs.toArray()) {
        const QJsonArray kv = p.toArray();
        if (kv.size() == 2) out << QJsonObject{{"name", kv[0].toString()}, {"value", kv[1].toString()}};
    }
    return out;
}

// The body of a message as HAR content: text when it decodes as UTF-8, else base64; absent when not stored.
// bodiesDir: "" to inline nothing.
QJsonObject harContent(const QJsonObject &msg, const QString &bodiesDir, qint64 maxBody) {
    const QString sha = msg.contains("decoded_sha256") ? text(msg["decoded_sha256"]) : text(msg["sha256"]);
    const qint64 size = msg.contains("decoded_size") ? qint64(msg["decoded_size"].toDouble()) : qint64(msg["size"].toDouble());
    QJsonObject c{{"size", size}, {"mimeType", msg["content_type"].isString() ? msg["content_type"].toString() : QStringLiteral("x-unknown")}};
    // the name of a body file comes from flows.jsonl: only a SHA-256 names one, so "../" can never reach a file
    // outside bodies/ and put it into the HAR that becomes evidence
    static const QRegularExpression hex64("^[0-9a-f]{64}$");
    if (!hex64.match(sha).hasMatch() || size <= 0) return c;
    c["_sha256"] = sha;
    if (size > maxBody) {
        c["comment"] = "body not inlined (" + QString::number(size) + " bytes): bodies/" + sha;
        return c;
    }
    if (bodiesDir.isEmpty() || QFileInfo(bodiesDir + "/" + sha).isSymLink()) return c;
    QFile f(bodiesDir + "/" + sha);
    if (!f.open(QIODevice::ReadOnly)) return c;
    const QByteArray body = f.readAll();
    QStringDecoder utf8(QStringDecoder::Utf8, QStringDecoder::Flag::Stateless);
    const QString t = utf8.decode(body);
    if (!utf8.hasError()) {
        c["text"] = t;
    } else {
        c["text"] = QString::fromLatin1(body.toBase64());
        c["encoding"] = "base64";
    }
    return c;
}

} // namespace

namespace {

// The scope's hosts as mitmproxy can match them: (kind, host) with kind exact, wildcard (the domain under "*.") or ip.
// CIDR ranges and anything that is not a host go to skipped.
QList<QPair<QString, QString>> hostPatterns(const QStringList &hosts, QStringList *skipped) {
    static const QRegularExpression name("^[a-z0-9_]([a-z0-9_.-]*[a-z0-9_])?$");
    QList<QPair<QString, QString>> out;
    for (const QString &raw : hosts) {
        const QString h = raw.trimmed().toLower();
        if (h.isEmpty()) continue;
        const QHostAddress ip(h);
        QPair<QString, QString> p;
        if (h.contains('/')) p = {};   // a CIDR range: mitmproxy matches names and addresses, not ranges
        else if (!ip.isNull()) p = {"ip", ip.protocol() == QAbstractSocket::IPv6Protocol ? ip.toString().toLower() : h};
        else if (h.startsWith("*.") && name.match(h.mid(2)).hasMatch()) p = {"wildcard", h.mid(2)};
        else if (name.match(h).hasMatch()) p = {"exact", h};
        if (p.first.isEmpty()) {
            if (skipped && !skipped->contains(h)) *skipped << h;
        } else if (!out.contains(p)) {
            out << p;
        }
    }
    return out;
}

} // namespace

QString allowHostsRegex(const QStringList &hosts, QStringList *notIntercepted) {
    QStringList parts;
    for (const auto &[kind, h] : hostPatterns(hosts, notIntercepted))
        parts << (kind == "wildcard" ? "^(?:[^.]+\\.)+" : "^") + reEscape(h) + "(:\\d+)?$";
    return parts.join('|');
}

QStringList builtinScriptNames() {
    QStringList out;
    for (const QString &f : QDir(":/nebula/forensics/frida").entryList({"*.js"}, QDir::Files, QDir::Name)) out << f.chopped(3);
    return out;
}

QString builtinScript(const QString &nameIn) {
    QString n = nameIn.trimmed();
    if (n.contains('/') || n.contains('\\') || n.contains(".."))
        throw Error("not a built-in script name: " + nameIn + " (built-in names have no path; give an existing file path for your own script)");
    if (n.endsWith(".js")) n.chop(3);
    static const QRegularExpression plain("^[a-z0-9][a-z0-9-]*$");
    const QString path = ":/nebula/forensics/frida/" + n + ".js";
    if (!plain.match(n).hasMatch() || !QFile::exists(path))
        throw Error("no built-in script " + nameIn + " (built-in: " + builtinScriptNames().join(", ") + "; or give the path of your own script)");
    return path;
}

QJsonObject scriptHeader(const QString &name, const QString &source) {
    static const QRegularExpression param("^@param\\s+(\\S+)\\s*(.*)$");
    QString description;
    QJsonArray params;
    for (const QString &raw : source.split('\n')) {
        const QString line = raw.trimmed();
        if (!line.startsWith("//")) break;
        const QString t = line.mid(2).trimmed();
        const auto m = param.match(t);
        if (m.hasMatch()) {
            const QString d = m.captured(2).trimmed();
            params << QJsonObject{{"name", m.captured(1)}, {"description", d}, {"required", d.contains("(required)")}};
        } else if (description.isEmpty()) {
            description = t.startsWith(name + ":") ? t.mid(name.size() + 1).trimmed() : t;
        }
    }
    return {{"name", name}, {"description", description}, {"params", params}};
}

QByteArray wrapScript(const QJsonObject &params, const QByteArray &source) {
    QByteArray json = QJsonDocument(params).toJson(QJsonDocument::Compact);
    // U+2028 and U+2029 are fine in JSON strings but ended a line in JavaScript before ES2019
    json.replace("\xe2\x80\xa8", "\\u2028");
    json.replace("\xe2\x80\xa9", "\\u2029");
    return "const NEBULA_PARAMS = " + json + ";\n" + source;
}

QStringList fridaPsArgs(const QString &device, bool apps, bool json) {
    QStringList a{"-D", device};
    if (apps) a << "-a" << "-i";
    if (json) a << "-j";
    return a;
}

QStringList fridaRunArgs(const QString &device, const QString &package, const QString &mode, const QString &script, const QString &log, int fridaMajor) {
    const bool attach = mode == "attach";
    QStringList a{"-D", device, attach ? "-N" : "-f", package, "-l", script, "-o", log};
    if (!attach && fridaMajor > 0 && fridaMajor < 16) a << "--no-pause";
    return a;
}

QStringList fridaTraceArgs(const QString &device, const QString &package, const QString &mode, const QStringList &java,
                           const QStringList &native, const QStringList &modules, const QString &log) {
    QStringList a{"-D", device, mode == "attach" ? "-N" : "-f", package};
    for (const QString &j : java) a << "-j" << j;
    if (!modules.isEmpty() && !native.isEmpty()) {
        for (const QString &m : modules)
            for (const QString &g : native) a << "-i" << m + "!" + g;
    } else if (!modules.isEmpty()) {
        for (const QString &m : modules) a << "-I" << m;
    } else {
        for (const QString &g : native) a << "-i" << g;
    }
    a << "-o" << log;
    return a;
}

QStringList mitmdumpArgs(const QString &listenHost, int port, const QString &mode, const QString &allowHosts) {
    QStringList a{"--listen-host", listenHost, "-p", QString::number(port)};
    if (mode == "observe") {
        a << "--set" << "connection_strategy=lazy";
    } else {
        // eager: mitmproxy has the server's certificate before it answers the client's TLS, and the addon checks it
        a << "--allow-hosts" << allowHosts << "--set" << "connection_strategy=eager";
    }
    // nothing is written by mitmproxy itself (no -w, no hardump): the addon records what it decided to record, and the
    // pane shows only that
    a << "--set" << "dumper_filter=~marked" << "-s" << "nebula_capture.py" << "--set" << "nebula_config=nebula-capture.json";
    return a;
}

QJsonArray parseFridaDevices(const QString &textIn) {
    QJsonArray out;
    for (const QJsonObject &r : parseTable(textIn)) {
        if (r["id"].toString().isEmpty()) continue;
        out << QJsonObject{{"id", r["id"]}, {"type", r["type"].toString()}, {"name", r["name"].toString()}, {"os", r["os"].toString()}};
    }
    return out;
}

QJsonArray parseFridaPs(const QString &textIn) {
    QJsonArray out;
    const QString t = textIn.trimmed();
    if (t.startsWith('[')) {
        for (const QJsonValue &v : QJsonDocument::fromJson(t.toUtf8()).array()) {
            const QJsonObject o = v.toObject();
            QJsonObject p{{"pid", o["pid"].isDouble() && o["pid"].toInt() > 0 ? o["pid"] : QJsonValue()}, {"name", o["name"].toString()}};
            if (o.contains("identifier")) p["identifier"] = o["identifier"].toString();
            out << p;
        }
        return out;
    }
    for (const QJsonObject &r : parseTable(textIn)) {
        bool ok = false;
        const int pid = r["pid"].toString().toInt(&ok);
        QJsonObject p{{"pid", ok && pid > 0 ? QJsonValue(pid) : QJsonValue()}, {"name", r["name"].toString()}};
        if (r.contains("identifier")) p["identifier"] = r["identifier"].toString();
        out << p;
    }
    return out;
}

int majorVersion(const QString &versionText) {
    static const QRegularExpression re("(\\d+)\\.(\\d+)");
    const auto m = re.match(versionText);
    return m.hasMatch() ? m.captured(1).toInt() : -1;
}

QString fridaArch(const QString &abiIn) {
    const QString abi = abiIn.trimmed();
    if (abi == "arm64-v8a") return "arm64";
    if (abi.startsWith("armeabi")) return "arm";
    if (abi == "x86" || abi == "x86_64") return abi;
    return {};
}

QString fridaServerName(const QString &fridaVersion, const QString &abi) {
    static const QRegularExpression re("\\d+\\.\\d+\\.\\d+");
    const QString version = re.match(fridaVersion).captured(0);
    const QString arch = fridaArch(abi);
    if (version.isEmpty() || arch.isEmpty()) return {};
    return "frida-server-" + version + "-android-" + arch;
}

QJsonObject certificateInfo(const QByteArray &input) {
    QByteArray der = input;
    const int begin = input.indexOf("-----BEGIN CERTIFICATE-----");
    if (begin >= 0) {
        const int from = begin + int(qstrlen("-----BEGIN CERTIFICATE-----"));
        const int end = input.indexOf("-----END CERTIFICATE-----", from);
        if (end < 0) throw Error("not a certificate: the PEM block has no END line");
        der = QByteArray::fromBase64(input.mid(from, end - from).simplified().replace(" ", ""));
    }
    Tlv cert;
    if (!readTlv(der, 0, cert) || cert.tag != 0x30) throw Error("not a certificate (expected PEM or DER X.509)");
    der.truncate(cert.end());
    const QList<Tlv> top = children(der, cert);
    if (top.isEmpty() || top[0].tag != 0x30) throw Error("not a certificate: no tbsCertificate");
    const QList<Tlv> tbs = children(der, top[0]);
    const int i = !tbs.isEmpty() && tbs[0].tag == 0xa0 ? 1 : 0;   // [0] version is optional
    if (tbs.size() < i + 6) throw Error("not a certificate: tbsCertificate is too short");
    const Tlv &issuer = tbs[i + 2], &validity = tbs[i + 3], &subject = tbs[i + 4], &spki = tbs[i + 5];
    if (issuer.tag != 0x30 || validity.tag != 0x30 || subject.tag != 0x30 || spki.tag != 0x30) throw Error("not a certificate: unexpected tbsCertificate layout");
    const QList<Tlv> times = children(der, validity);

    // OpenSSL's subject_hash_old: the first four bytes of MD5 over the subject's DER, read little-endian
    const QByteArray md5 = QCryptographicHash::hash(der.mid(subject.pos, subject.end() - subject.pos), QCryptographicHash::Md5);
    const quint32 h = quint32(uchar(md5[0])) | quint32(uchar(md5[1])) << 8 | quint32(uchar(md5[2])) << 16 | quint32(uchar(md5[3])) << 24;
    const QString hashOld = QString("%1").arg(h, 8, 16, QChar('0'));
    const QByteArray spkiSha = QCryptographicHash::hash(der.mid(spki.pos, spki.end() - spki.pos), QCryptographicHash::Sha256);
    return {{"sha256_fingerprint", QString::fromLatin1(QCryptographicHash::hash(der, QCryptographicHash::Sha256).toHex(':').toUpper())},
            {"spki_sha256_base64", QString::fromLatin1(spkiSha.toBase64())},
            {"subject_hash_old", hashOld},
            {"android_name", hashOld + ".0"},
            {"subject", nameText(der, subject)},
            {"issuer", nameText(der, issuer)},
            {"not_before", times.size() == 2 ? timeText(der, times[0]) : QString()},
            {"not_after", times.size() == 2 ? timeText(der, times[1]) : QString()}};
}

QJsonObject harFromFlows(const QByteArray &jsonl, const QString &bodiesDirIn, qint64 maxBody) {
    // a bodies/ that is a link leads out of the capture folder: nothing is inlined from it
    const QString bodiesDir = QFileInfo(bodiesDirIn).isSymLink() ? QString() : bodiesDirIn;
    QStringList order;
    QHash<QString, QJsonObject> byId;
    int n = 0;
    for (const QByteArray &line : jsonl.split('\n')) {
        if (line.trimmed().isEmpty()) continue;
        const QJsonObject r = QJsonDocument::fromJson(line).object();
        if (r.isEmpty() || !r["url"].isString()) continue;
        const QString id = r["id"].isString() ? r["id"].toString() : "line-" + QString::number(++n);
        if (!byId.contains(id)) order << id;
        byId[id] = r;
    }
    QJsonArray entries;
    for (const QString &id : order) {
        const QJsonObject r = byId[id];
        const QJsonObject rq = r["request"].toObject();
        const QJsonObject rs = r["response"].toObject();
        QJsonArray query;
        for (const auto &kv : QUrlQuery(QUrl(r["url"].toString())).queryItems(QUrl::FullyDecoded))
            query << QJsonObject{{"name", kv.first}, {"value", kv.second}};
        QJsonObject request{{"method", r["method"].toString()}, {"url", r["url"].toString()}, {"httpVersion", r["http_version"].toString()},
                            {"headers", harHeaders(rq["headers"])}, {"queryString", query}, {"cookies", QJsonArray()},
                            {"headersSize", -1}, {"bodySize", rq["size"].isDouble() ? rq["size"].toInt() : -1}};
        const QJsonObject reqBody = harContent(rq, bodiesDir, maxBody);
        if (reqBody.contains("text")) {
            QJsonObject post{{"mimeType", reqBody["mimeType"]}, {"text", reqBody["text"]}};
            if (reqBody.contains("encoding")) post["comment"] = "base64";
            request["postData"] = post;
        }
        QJsonObject response;
        if (!rs.isEmpty()) {
            QString redirect;
            for (const QJsonValue &h : rs["headers"].toArray())
                if (h.toArray().size() == 2 && h.toArray()[0].toString().compare("location", Qt::CaseInsensitive) == 0) redirect = h.toArray()[1].toString();
            response = {{"status", rs["status"].toInt()}, {"statusText", text(rs["reason"])}, {"httpVersion", text(rs["http_version"])},
                        {"headers", harHeaders(rs["headers"])}, {"cookies", QJsonArray()}, {"content", harContent(rs, bodiesDir, maxBody)},
                        {"redirectURL", redirect}, {"headersSize", -1}, {"bodySize", rs["size"].isDouble() ? rs["size"].toInt() : -1}};
        } else {
            // the request failed before a response: HAR writers record it with status 0
            response = {{"status", 0}, {"statusText", ""}, {"httpVersion", ""}, {"headers", QJsonArray()}, {"cookies", QJsonArray()},
                        {"content", QJsonObject{{"size", 0}, {"mimeType", "x-unknown"}}}, {"redirectURL", ""}, {"headersSize", -1}, {"bodySize", -1}};
        }
        if (r["error"].isString()) response["_error"] = r["error"];
        const double ms = std::max(0.0, r["duration_ms"].toDouble());
        QJsonObject entry{{"startedDateTime", text(r["time"])}, {"time", ms}, {"request", request}, {"response", response},
                          {"cache", QJsonObject()}, {"timings", QJsonObject{{"send", 0}, {"wait", ms}, {"receive", 0}}}};
        const QString server = text(r["server"]);
        if (!server.isEmpty()) entry["serverIPAddress"] = server.contains('.') ? server.section(':', 0, 0) : server.left(server.lastIndexOf(':'));
        QJsonObject extra{{"id", id}};
        for (const char *k : {"destination", "host_header", "sni", "connect_target", "mismatch", "client", "tls", "websocket"})
            if (!r[k].isNull() && !r[k].isUndefined()) extra[k] = r[k];
        entry["_nebula"] = extra;
        entries << entry;
    }
    return {{"log", QJsonObject{{"version", "1.2"},
                                {"creator", QJsonObject{{"name", "nebula"}, {"version", NEBULA_VERSION}, {"comment", "built from the nebula_capture flows.jsonl"}}},
                                {"pages", QJsonArray()},
                                {"entries", entries}}}};
}

bool credentialMethod(const QString &signature) {
    // the name between the class and the arguments; a constructor ($init, <init>) is named by its class
    const QString path = signature.section('(', 0, 0).trimmed();
    QString name = path.section('.', -1);
    if (name == "$init" || name == "<init>") name = path.section('.', -2, -2);
    if (name.isEmpty()) return false;
    if (Patterns::sensitiveName(name)) return true;
    // what takes a credential without naming one: signing in, PINs and one-time codes
    QString words = name;
    static const QRegularExpression camel("([a-z0-9])([A-Z])");
    words.replace(camel, "\\1_\\2");
    static const QRegularExpression verbs("(?:^|[^a-z])(?:log_?in|log_?on|sign_?in|authenticat[a-z]*|pin|otp|passcode)(?:[^a-z]|$)");
    return verbs.match(words.toLower()).hasMatch();
}

namespace {

// The values a call to a credential method was given or gave back: every string, and the numbers passed directly
// (a PIN); counts inside a description ({array: 16, hex: ...}) stay. In a native trace pointers stay too ({ptr} and
// the "0x..." return values): there they are addresses, while a Java method's "0x..." string is a value like any other.
QJsonValue maskValues(const QJsonValue &v, bool direct, bool native) {
    static const QRegularExpression pointer("^0x[0-9a-fA-F]{1,16}$");
    if (v.isString()) return native && pointer.match(v.toString()).hasMatch() ? v : QJsonValue(Patterns::mask(v.toString()));
    if (v.isDouble()) return direct ? QJsonValue(Patterns::mask(QString::number(v.toDouble(), 'g', 17))) : v;
    if (v.isArray()) {
        QJsonArray out;
        for (const QJsonValue &e : v.toArray()) out << maskValues(e, direct, native);
        return out;
    }
    if (v.isObject()) {
        const QJsonObject o = v.toObject();
        QJsonObject out;
        for (auto it = o.begin(); it != o.end(); ++it) out[it.key()] = native && it.key() == "ptr" ? it.value() : maskValues(it.value(), false, native);
        return out;
    }
    return v;
}

} // namespace

namespace {

// The values of a frida-trace call's arguments, "a, b, c" as its handler wrote them. Java handlers write each
// argument as JSON (JSON.stringify): masked as JSON values. Native handlers write "name=value" or bare values: the
// names stay, pointers stay, every other value is masked; so is anything that cannot be read.
QString maskTraceArgs(const QString &args, bool native) {
    if (args.trimmed().isEmpty()) return args;
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(("[" + args + "]").toUtf8(), &err);
    if (err.error == QJsonParseError::NoError && doc.isArray()) {
        QStringList out;
        for (const QJsonValue &v : doc.array()) {
            const QJsonValue m = maskValues(v, true, native);
            out << QString::fromUtf8(QJsonDocument(QJsonArray{m}).toJson(QJsonDocument::Compact)).mid(1).chopped(1);
        }
        return out.join(", ");
    }
    // split on the commas between arguments, not those inside quotes or brackets
    QStringList parts;
    QString cur;
    int depth = 0;
    QChar quote;
    for (int i = 0; i < args.size(); ++i) {
        const QChar ch = args[i];
        if (!quote.isNull()) {
            cur += ch;
            if (ch == '\\' && i + 1 < args.size()) cur += args[++i];
            else if (ch == quote) quote = QChar();
            continue;
        }
        if (ch == '"' || ch == '\'') quote = ch;
        else if (ch == '(' || ch == '[' || ch == '{') ++depth;
        else if ((ch == ')' || ch == ']' || ch == '}') && depth > 0) --depth;
        if (ch == ',' && depth == 0) {
            parts << cur;
            cur.clear();
            continue;
        }
        cur += ch;
    }
    parts << cur;
    static const QRegularExpression named("^(\\s*[A-Za-z_][A-Za-z0-9_]*\\s*=\\s*)(.*?)(\\s*)$");
    static const QRegularExpression pointer("^0x[0-9a-fA-F]{1,16}$");
    static const QRegularExpression keep("^(null|undefined|true|false|NULL)$");
    for (QString &part : parts) {
        QString lead, value = part, tail;
        const QRegularExpressionMatch m = named.match(part);
        if (m.hasMatch()) {
            lead = m.captured(1);
            value = m.captured(2);
            tail = m.captured(3);
        } else {
            int start = 0;
            while (start < part.size() && part[start].isSpace()) ++start;
            value = part.trimmed();
            lead = part.left(start);
            tail = part.mid(start + value.size());
        }
        if (value.isEmpty() || keep.match(value).hasMatch() || (native && pointer.match(value).hasMatch()) || value.contains(QStringLiteral("chars, fp ")))
            continue;
        QString inner = value;
        const bool quoted = inner.size() >= 2 && (inner.startsWith('"') || inner.startsWith('\'')) && inner.endsWith(inner[0]);
        if (quoted) inner = inner.mid(1, inner.size() - 2);
        const QString masked = Patterns::mask(inner);
        part = lead + (quoted ? QString(value[0]) + masked + value[0] : masked) + tail;
    }
    return parts.join(',');
}

// A line that is a script's JSON object, redacted as redactLogLine says into *out; false when it is no JSON object
bool redactJsonLine(const QByteArray &body, const QByteArray &ending, const QByteArray &line, QByteArray *out, bool *changed) {
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(body, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) return false;
    const QJsonObject o = doc.object();
    // header values come as [name, value] pairs here (observe-http, the capture addon), which redactJson reads
    // like {name, value} objects
    QJsonObject r = Patterns::redactJson(o).toObject();
    const QJsonObject data = o["data"].toObject();
    // trace-java names the method, trace-native the function
    const bool native = !data["method"].isString();
    const QString fn = native ? data["fn"].toString() : data["method"].toString();
    if (o["kind"].toString() == "call" && credentialMethod(fn)) {
        // the clear values, not their redacted form, so each mask carries the fingerprint of what was there
        QJsonObject d = r["data"].toObject();
        for (const char *k : {"args", "ret"})
            if (data.contains(k)) d[k] = maskValues(data[k], true, native);
        r["data"] = d;
    }
    if (r == o) {
        *out = line;
        return true;
    }
    if (changed) *changed = true;
    *out = QJsonDocument(r).toJson(QJsonDocument::Compact) + ending;
    return true;
}

// A return value as frida-trace's handlers write it (JSON.stringify of the value), masked
QString maskTraceValue(const QString &value) {
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(("[" + value + "]").toUtf8(), &err);
    if (err.error == QJsonParseError::NoError && doc.isArray() && doc.array().size() == 1) {
        const QJsonValue m = maskValues(doc.array()[0], true, false);
        return QString::fromUtf8(QJsonDocument(QJsonArray{m}).toJson(QJsonDocument::Compact)).mid(1).chopped(1);
    }
    const QString v = value.trimmed();
    if (v.isEmpty() || v == "undefined" || v == "null" || v.contains(QStringLiteral("chars, fp "))) return value;
    return Patterns::mask(v);
}

} // namespace

QByteArray LogRedactor::line(const QByteArray &lineIn, bool *changed) {
    if (changed) *changed = false;
    QByteArray body = lineIn;
    while (body.endsWith('\n') || body.endsWith('\r')) body.chop(1);
    if (body.trimmed().isEmpty()) return lineIn;
    const QByteArray ending = lineIn.mid(body.size());
    QByteArray asJson;
    if (redactJsonLine(body, ending, lineIn, &asJson, changed)) return asJson;
    const QString text = QString::fromUtf8(body);

    // what frida-trace prints: "  1203 ms  " and "   | " per depth before each event, thread markers between threads
    static const QRegularExpression tid("^\\s*/\\* TID (0x[0-9a-fA-F]+) \\*/\\s*$");
    static const QRegularExpression timed("^(\\s*\\d+ ms  )((?:   \\| )*)(.*)$");
    const QRegularExpressionMatch t = tid.match(text);
    if (t.hasMatch()) {
        m_thread = t.captured(1).toLower();
        return lineIn;
    }
    QString prefix, event = text;
    int depth = -1;   // unknown: the plain form of its -o file
    const QRegularExpressionMatch tm = timed.match(text);
    if (tm.hasMatch()) {
        prefix = tm.captured(1) + tm.captured(2);
        depth = int(tm.captured(2).size() / 5);
        event = tm.captured(3);
    }
    static const QRegularExpression ret("^(<= )(.*)$");
    static const QRegularExpression call("^([A-Za-z_$][\\w$.:<>-]*)\\((.*)\\)(\\s+\\[[^\\]]*\\])?\\s*$");
    QString out = event;
    const QRegularExpressionMatch r = ret.match(event);
    const QRegularExpressionMatch c = r.hasMatch() ? QRegularExpressionMatch() : call.match(event);
    if (r.hasMatch()) {
        bool credential = true;   // a return no call is known for: masked
        if (depth >= 0) {
            QList<QPair<int, bool>> &stack = m_stacks[m_thread];
            for (int i = int(stack.size()) - 1; i >= 0; --i)
                if (stack[i].first == depth) {
                    credential = stack[i].second;
                    stack.erase(stack.begin() + i, stack.end());
                    break;
                }
        } else if (!m_open.isEmpty()) {
            credential = m_open.contains(true);
            m_open.removeLast();
        }
        if (credential) out = r.captured(1) + maskTraceValue(r.captured(2));
    } else if (c.hasMatch()) {
        const QString name = c.captured(1);
        const bool credential = credentialMethod(name + "(");
        if (depth >= 0) {
            QList<QPair<int, bool>> &stack = m_stacks[m_thread];
            while (!stack.isEmpty() && stack.last().first >= depth) stack.removeLast();
            stack << qMakePair(depth, credential);
            if (stack.size() > 256) stack.removeFirst();
        } else {
            m_open << credential;
            // a method without a return value never logs one: the oldest calls are let go
            if (m_open.size() > 64) m_open.removeFirst();
        }
        if (credential) {
            const bool native = !name.contains('.');
            out = name + "(" + maskTraceArgs(c.captured(2), native) + ")" + c.captured(3);
        }
    }
    const QString red = Patterns::redactText(prefix + out);
    if (red == text) return lineIn;
    if (changed) *changed = true;
    return red.toUtf8() + ending;
}

QString fridaPaneState(const QString &textIn, const QString &tool) {
    const QStringList lines = textIn.split('\n');
    static const QRegularExpression prompt("^\\[[^\\]\\n]*\\]-> ?");
    static const QRegularExpression ended(
        "Thank you for using Frida!|^Failed to [a-z ]+:|^Unable to |^Device '[^']*' not found|^Device disconnected|"
        "^Traceback \\(most recent call last\\)|command not found|No such file or directory|terminated by signal|"
        "^Killed\\b|^Segmentation fault|^Aborted\\b|^Terminated\\b|^Error: |^Process (terminated|crashed)|"
        "^Application requested termination|^Connection terminated");
    static const QRegularExpression traceStarted("^Started tracing \\d+ function|^Instrumenting\\.\\.\\.");
    static const QRegularExpression banner("^\\s*\\|\\s*Frida \\d|^\\s*/ _  \\|\\s+Frida|Spawn(ing|ed) `|Attaching\\.\\.\\.");
    int lastOwn = -1, lastEnd = -1;
    for (int i = 0; i < lines.size(); ++i) {
        const QString l = lines[i].trimmed();
        if (l.isEmpty()) continue;
        if (ended.match(l).hasMatch()) lastEnd = i;
        else if ((tool == "frida" && prompt.match(l).hasMatch()) || (tool == "frida-trace" && traceStarted.match(l).hasMatch()) ||
                 banner.match(lines[i]).hasMatch())
            lastOwn = i;
    }
    if (lastEnd >= 0 && lastEnd > lastOwn) return QStringLiteral("ended");
    if (lastOwn < 0) return QStringLiteral("unknown");
    if (tool == "frida") {
        // the REPL redraws its prompt under what it prints: it is the last line while frida runs
        for (int i = int(lines.size()) - 1; i >= 0; --i) {
            const QString l = lines[i].trimmed();
            if (!l.isEmpty()) return prompt.match(l).hasMatch() ? QStringLiteral("running") : QStringLiteral("unknown");
        }
    }
    // frida-trace prints nothing once it traces, nor when Ctrl+C stops it: started is all the text can tell
    return traceStarted.match(lines[lastOwn].trimmed()).hasMatch() ? QStringLiteral("running") : QStringLiteral("unknown");
}

QByteArray redactLogLine(const QByteArray &line, bool *changed) {
    LogRedactor alone;
    return alone.line(line, changed);
}

} // namespace Instrument

// --- methods ----------------------------------------------------------------------------------------------------

namespace {

using namespace Instrument;

// The command as it goes into a record (derived.json, which custody quotes at the seal, README.md, launch.json): one
// line quoted for a POSIX shell, credentials masked. The pane gets the clear argv, quoted for its own shell.
QString recorded(const QStringList &argv) { return commandLine(argv.value(0), argv.mid(1)); }

QByteArray resource(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) throw Error("missing from this build: " + path);
    return f.readAll();
}

// A file of nebula's own in a derived folder. The tool in the pane writes into the same folder, so one of the names
// may already be a link it made: nebula never writes through one, wherever it points.
void refuseLink(const QString &path) {
    if (QFileInfo(path).isSymLink()) throw Refused("refused: " + path + " is a symbolic link, which nebula did not make: it does not write through it");
}

void writeOwn(const QString &path, const QByteArray &data) {
    refuseLink(path);
    writeFile(path, data);
}

// The files a stop step is about to write, checked before it acquires anything: refused then, the step can simply be
// repeated once the link is gone, instead of acquiring the session a second time
void refuseLinks(const QString &dir, const QStringList &names) {
    for (const QString &n : names) refuseLink(dir + "/" + n);
}

void writeJson(const QString &path, const QJsonObject &o) { writeOwn(path, QJsonDocument(o).toJson(QJsonDocument::Indented)); }

// A file a tool wrote into its folder, as nebula reads it: a regular file, not a link to somewhere else
bool ownFile(const QString &path) {
    const QFileInfo fi(path);
    return fi.isFile() && !fi.isSymLink();
}

QString derivedIdOf(const QString &dir) {
    static const QRegularExpression re("^(D-\\d+)");
    return re.match(QFileInfo(dir).fileName()).captured(1);
}

QString versionNumber(const QString &text) {
    static const QRegularExpression re("\\d+(\\.\\d+)+");
    return re.match(text).captured(0);
}

// "local" is this machine's frida device; every other id (adb serials, socket, remote) must be one of the case's devices
void requireFridaDevice(const Case &c, const QString &device) {
    if (device != "local") c.requireDevice(device);
}

// The app, exactly as the scope check read it: requirePackage also refuses what is not a package name, so nothing
// else reaches frida's command line
QString packageParam(const Case &c, const QJsonObject &p) {
    const QString pkg = reqStr(p, "package");
    c.requirePackage(pkg);
    return pkg;
}

QString modeParam(const QJsonObject &p) {
    const QString given = p["mode"].toString().trimmed();
    const QString mode = given.isEmpty() ? QStringLiteral("spawn") : given;
    if (mode != "spawn" && mode != "attach") throw Error("mode is spawn (start the app with the script) or attach (to the running app)");
    return mode;
}

// A whole number (call() has already turned the text of one into a number), or def when it is not given
int intParam(const QJsonObject &p, const QString &key, int def) {
    if (!p.contains(key)) return def;
    const double d = p[key].toDouble();
    if (d != std::trunc(d) || d < -2147483648.0 || d > 2147483647.0) throw Error(key + " is a whole number");
    return int(d);
}

void requireWindow(const Ctx &ctx) {
    if (!ctx.api) throw Error("this step opens a pane, and nebula is not running: start nebula and call it from a pane");
}

// Starts the tool in a pane working in `dir`, an artifact just begun for it, after prepare has written nebula's own
// files there. Until the command is typed nothing has happened, so when prepare or the pane fails the artifact is
// discarded (in custody, its id never given out again). Once it runs, launch.json keeps how it was started.
int startInPane(Ctx &ctx, Case &c, const QStringList &argv, const QString &dir, const QString &direction, const std::function<void()> &prepare) {
    int pane = -1;
    try {
        prepare();
        pane = openPane(ctx, argv, dir, direction);
    } catch (const std::exception &e) {
        try {
            c.discardDerived(dir, ctx.actor);
        } catch (const std::exception &d) {
            const QString msg = QString::fromUtf8(e.what()) + " (" + derivedIdOf(dir) + " stays open: it could not be discarded: " + QString::fromUtf8(d.what()) + ")";
            // a refusal stays one in the record, whatever happened while cleaning up after it
            if (dynamic_cast<const Refused *>(&e)) throw Refused(msg);
            throw Error(msg);
        }
        throw;
    }
    try {
        writeJson(dir + "/launch.json", {{"argv", QJsonArray::fromStringList(Patterns::redactArgv(argv))}, {"command", recorded(argv)},
                                         {"cwd", dir}, {"pane", pane}, {"started", nowUtc()}, {"actor", ctx.actor}});
    } catch (const Error &e) {
        throw Error("pane " + QString::number(pane) + " runs " + QFileInfo(argv.value(0)).fileName() + " in " + derivedIdOf(dir) + ", but " + e.message() +
                    ". Stop it in that pane, then derived.fail id=" + derivedIdOf(dir));
    }
    return pane;
}

bool fridaPsHasJson(const QString &exe) {
    static QHash<QString, bool> cache;
    static QMutex mutex;
    QMutexLocker l(&mutex);
    if (!cache.contains(exe)) {
        RunOptions o;
        o.timeoutMs = 20000;
        const RunResult r = run(exe, {"--help"}, o);
        cache[exe] = (r.out + r.err).contains("--json");
    }
    return cache[exe];
}

QJsonObject paramsObject(const QJsonObject &p) {
    const QJsonValue v = p["params"];
    if (v.isObject()) return v.toObject();
    if (v.isString() && !v.toString().trimmed().isEmpty()) {
        QJsonParseError err;
        const QJsonDocument d = QJsonDocument::fromJson(v.toString().toUtf8(), &err);
        if (err.error != QJsonParseError::NoError || !d.isObject()) throw Error("params must be a JSON object, e.g. {\"pattern\": \"okhttp\"}");
        return d.object();
    }
    if (!v.isUndefined() && !v.isNull() && !(v.isString() && v.toString().trimmed().isEmpty())) throw Error("params must be a JSON object");
    return {};
}

// The parameter of a Frida script that holds a credential, or "": the parameters are written into script.js, a file
// of the case, and the observation scripts take names and patterns, never a secret
QString credentialParam(const QJsonObject &params) {
    for (auto it = params.begin(); it != params.end(); ++it)
        if (Patterns::redactJson(it.value(), it.key()) != it.value()) return it.key();
    return {};
}

// Files of a case that no tool is handed and no method reads for a caller: .nebula/ holds the case's secret key (the
// fingerprints' key) and its run state. It is the case the file is in that counts, whichever case the call works on
// (current, or none), and a link into a .nebula folder counts as being in it. path: absolute.
void refuseCaseInternals(const QString &path, const QString &what, const Case *current = nullptr) {
    const Qt::CaseSensitivity cs = Platform::isWindows ? Qt::CaseInsensitive : Qt::CaseSensitive;
    const auto under = [&](const QString &p, const QString &base) { return !base.isEmpty() && (p.compare(base, cs) == 0 || p.startsWith(base + "/", cs)); };
    // the path as given, and where its links lead when it exists (a file that is not there yet is refused all the same)
    QStringList files{QDir::cleanPath(QFileInfo(path).absoluteFilePath())};
    const QString canonical = QFileInfo(path).canonicalFilePath();
    if (!canonical.isEmpty() && canonical != files[0]) files << canonical;
    for (const QString &file : files) {
        QStringList cases{Case::locate(QFileInfo(file).absolutePath())};
        if (current) cases << current->dir();
        for (const QString &dir : cases) {
            if (dir.isEmpty()) continue;
            const QString internal = QDir::cleanPath(dir + "/.nebula");
            if (under(file, internal) || under(file, QFileInfo(internal).canonicalFilePath()))
                throw Refused("refused: " + what + " " + path + " is in the .nebula folder of the case " + dir +
                              " (its secret key and run state), which no tool is given");
        }
    }
}

// Why a URL would hand a credential to the browser and to the command line typed into its pane: a query value under
// a credential's name, or a value the secret rules find. "" when it carries none.
QString credentialInUrl(const QUrl &u) {
    for (const auto &kv : QUrlQuery(u).queryItems(QUrl::FullyDecoded))
        if (!kv.second.isEmpty() && Patterns::sensitiveName(kv.first)) return "its query parameter " + Patterns::redactText(kv.first.left(60)) + " holds a credential";
    int found = 0;
    Patterns::redact(u.toString(QUrl::FullyDecoded), &found);
    return found ? QStringLiteral("it holds a value that looks like a secret") : QString();
}

// What a client should use to reach the proxy (a wildcard listen address is reached on loopback)
QString proxyAddress(const QString &listen, int port) {
    const QString host = listen == "0.0.0.0" || listen == "::" ? QStringLiteral("127.0.0.1") : listen;
    return (host.contains(':') ? "[" + host + "]" : host) + ":" + QString::number(port);
}

QString mitmCaPath() { return Paths::home() + "/.mitmproxy/mitmproxy-ca-cert.pem"; }

// A URL as an agent may see it: no user info, query or fragment (they can hold tokens), and the rest redacted (a key
// in a path)
QString shownUrl(const QString &url) {
    QUrl u(url);
    u.setUserInfo(QString());
    u.setQuery(QString());
    u.setFragment(QString());
    return Patterns::redactText(u.toString());
}

// Text from a tool's output as one Markdown table cell
QString mdCell(const QString &s) {
    QString t = Patterns::redactText(s).simplified().left(200);
    t.replace('|', "\\|");
    return t;
}

struct FlowStats {
    int flows = 0, errors = 0, websockets = 0, mismatches = 0;
    QMap<QString, int> hosts, methods, statuses, tls;   // hosts: where mitmproxy sent each request
    QJsonArray recent, mismatched;                      // mismatched: the first flows whose Host header or SNI named another host
};

FlowStats flowStats(const QString &file, int recentMax) {
    FlowStats s;
    QFile f(file);
    if (!ownFile(file) || !f.open(QIODevice::ReadOnly)) return s;
    QSet<QString> ids;
    QList<QJsonObject> recent;
    while (!f.atEnd()) {
        const QByteArray line = f.readLine();
        if (line.trimmed().isEmpty()) continue;
        const QJsonObject r = QJsonDocument::fromJson(line).object();
        if (r.isEmpty()) continue;
        const QString id = r["id"].toString();
        if (!id.isEmpty() && ids.contains(id)) continue;   // a WebSocket's end after its upgrade: one flow
        if (!id.isEmpty()) ids.insert(id);
        ++s.flows;
        s.hosts[r["host"].toString()]++;
        s.methods[r["method"].toString()]++;
        const QJsonObject resp = r["response"].toObject();
        s.statuses[resp.isEmpty() ? QStringLiteral("none") : QString::number(resp["status"].toInt() / 100) + "xx"]++;
        if (r["error"].isString()) ++s.errors;
        if (r["websocket"].isObject()) ++s.websockets;
        if (!r["mismatch"].toArray().isEmpty()) {
            ++s.mismatches;
            if (s.mismatched.size() < 20) {
                QJsonObject m{{"destination", r["destination"]}, {"mismatch", r["mismatch"]}};
                for (const char *k : {"host_header", "sni", "connect_target"})
                    if (r[k].isString()) m[k] = Patterns::redactText(r[k].toString().left(300));
                s.mismatched << m;
            }
        }
        const QString tlsVersion = r["tls"].toObject()["server"].toObject()["version"].toString();
        if (!tlsVersion.isEmpty()) s.tls[tlsVersion]++;
        QJsonObject brief{{"time", r["time"]}, {"method", r["method"]}, {"url", shownUrl(r["url"].toString())}, {"status", resp.isEmpty() ? QJsonValue() : resp["status"]}};
        if (r["error"].isString()) brief["error"] = Patterns::redactText(r["error"].toString().left(200));
        recent << brief;
        if (recent.size() > recentMax) recent.removeFirst();
    }
    for (const QJsonObject &o : recent) s.recent << o;
    return s;
}

QJsonObject counts(const QMap<QString, int> &m) {
    QJsonObject o;
    for (auto it = m.begin(); it != m.end(); ++it) o[it.key()] = it.value();
    return o;
}

// Hosts by number of flows, most first, at most max
QJsonArray topHosts(const QMap<QString, int> &hosts, int max) {
    QList<QPair<QString, int>> l;
    for (auto it = hosts.begin(); it != hosts.end(); ++it) l << qMakePair(it.key(), it.value());
    std::stable_sort(l.begin(), l.end(), [](const auto &a, const auto &b) { return a.second > b.second; });
    QJsonArray out;
    for (int i = 0; i < l.size() && i < max; ++i) out << QJsonObject{{"host", l[i].first}, {"flows", l[i].second}};
    return out;
}

// Waits until files a stopped tool wrote stop changing; false when they still change after waitMs
bool settle(const QString &dir, const QStringList &files, int waitMs) {
    QElapsedTimer t;
    t.start();
    QString last;
    int stable = 0;
    for (;;) {
        QString sig;
        for (const QString &f : files) {
            const QFileInfo fi(dir + "/" + f);
            sig += QString::number(fi.exists() ? fi.size() : -1) + "@" + QString::number(fi.exists() ? fi.lastModified().toMSecsSinceEpoch() : 0) + ";";
        }
        stable = sig == last ? stable + 1 : 0;
        last = sig;
        if (stable >= 2) return true;
        if (t.elapsed() >= waitMs) return false;
        QThread::msleep(250);
    }
}

// The small part of another method's result worth showing here
QJsonValue briefResult(const QJsonValue &v) {
    if (!v.isObject()) return v;
    const QJsonObject o = v.toObject();
    if (o.contains("summary")) return o["summary"];
    QJsonObject out;
    for (auto it = o.begin(); it != o.end(); ++it)
        if (it.value().isBool() || it.value().isDouble() || (it.value().isString() && it.value().toString().size() <= 300)) out[it.key()] = it.value();
    return out;
}

QString findBrowser(const QString &wanted, QString *name) {
    const QStringList candidates = wanted.isEmpty() ? QStringList{"chromium", "google-chrome-stable", "google-chrome", "brave", "brave-browser"}
                                                    : QStringList{wanted};
    for (const QString &c : candidates) {
        const QString path = findTool(c);
        if (!path.isEmpty()) {
            *name = c;
            return path;
        }
    }
    throw Error(wanted.isEmpty() ? QStringLiteral("no Chromium-based browser found (chromium, google-chrome-stable, google-chrome, brave). An "
                                                  "agent asks the examiner (through the lead) rather than looking for it elsewhere on this "
                                                  "machine; toolkit_doctor shows what is installed and how to add it")
                                 : "browser not found: " + wanted);
}

QString fridaVersionText() { return versionNumber(toolVersion("frida")); }

// A session recorded in the case's state (frida, frida-trace, proxy, browser) whose derived artifact is still open.
// One that is sealed or failed is over, whatever the state still says (someone closed it with derived.seal or
// derived.fail). A session whose start has claimed it but not opened its pane yet is open, with "starting": true.
QJsonObject openSession(const Case &c, const QString &key) {
    const QJsonObject s = c.state()[key].toObject();
    if (s.isEmpty()) return {};
    try {
        if (c.derivedItem(s["derived"].toString())["status"].toString("open") != "open") return {};
    } catch (const Error &) {
        return {};
    }
    return s;
}

QString sessionPlace(const QJsonObject &s) {
    if (s["starting"].toBool()) return s["derived"].toString() + ", still starting: its pane is not open yet";
    return "pane " + QString::number(s["pane"].toInt()) + ", " + s["derived"].toString();
}

void refuseSecondSession(const Case &c, const QString &key, const QString &how) {
    const QJsonObject s = openSession(c, key);
    if (s.isEmpty()) return;
    if (key == "proxy") throw Error("a proxy is already recording (" + sessionPlace(s) + "): " + how + " first");
    throw Error("a " + key + " session is still open (" + sessionPlace(s) + "): " + how + " first");
}

// Claims the one session of its kind before anything runs. Under the case lock it refuses while one is open (or
// another start has claimed it), begins the derived artifact and records it in the state as starting: of two starts
// at the same time, in one process or two, the second is refused. Returns the artifact's folder.
QString claimSession(Ctx &ctx, Case &c, const QString &key, const QString &kind, const QJsonObject &meta, const QString &how) {
    QString dir;
    c.locked([&] {
        refuseSecondSession(c, key, how);
        dir = c.beginDerived(kind, meta);
        try {
            c.setState(key, QJsonObject{{"derived", derivedIdOf(dir)}, {"dir", dir}, {"kind", kind}, {"starting", true}, {"started", nowUtc()}});
        } catch (const std::exception &) {
            try {
                c.discardDerived(dir, ctx.actor);
            } catch (const std::exception &) {
                // the artifact stays open: derived.fail closes it
            }
            throw;
        }
    });
    return dir;
}

// The claim of a start whose pane did not open (its artifact is discarded), when the state still holds that claim
void releaseSession(Case &c, const QString &key, const QString &id) {
    try {
        c.locked([&] {
            if (c.state()[key].toObject()["derived"].toString() == id) c.setState(key, QJsonValue());
        });
    } catch (const std::exception &) {
        // what stays names a discarded artifact, which openSession does not count
    }
}

// How long a claimed session may take to open its pane before its start counts as lost (the process that started it
// ended in between)
constexpr qint64 kStartingMs = 120 * 1000;

// A stop of a session that is still claimed by its start: refused while the start may still open the pane, else the
// lost start is closed as failed (nothing ran). Returns the result to give back, or {} when the session has a pane.
QJsonObject stopUnstarted(Ctx &ctx, Case &c, const QString &key, const QJsonObject &s, const QString &again) {
    if (!s["starting"].toBool()) return {};
    const QString id = s["derived"].toString();
    const QDateTime since = QDateTime::fromString(s["started"].toString(), Qt::ISODateWithMs);
    if (since.isValid() && since.msecsTo(QDateTime::currentDateTimeUtc()) < kStartingMs)
        throw Error(id + " is still starting (its pane is not open yet): call " + again + " again in a moment");
    const QString why = "the start of " + id + " never opened its pane: " + key + " did not run";
    c.failDerived(c.derivedDir(id), why, {}, ctx.actor);
    c.setState(key, QJsonValue());
    return {{"derived", id}, {"sealed", false}, {"failed", true}, {"reason", why}, {"evidence", QJsonValue()}};
}

// What a session's pane shows of the tool started in it
enum class ToolIs { Running, Ended, Gone, Unknown, Unreachable };

struct PaneLook {
    ToolIs state = ToolIs::Unknown;
    bool sure = false;   // the pane is closed, or the tool's own words say it ended: no second look needed
    QString text;        // the pane's last lines, when they could be read
    QString detail;      // what was seen, for the record and for messages
    // how: "process" (the window's pane.get process: the foreground program), "label" (a window that does not report
    // it: the pane's label and text), "text" (the tool's own words), "pane" (the pane is closed) or "" (not asked)
    QString basis;
};

bool noSuchPane(const Error &e) { return e.message().contains("no such pane"); }

// One look: nebula's window tells the pane's foreground program (its label, when no agent runs there) and its text
PaneLook lookAtPane(Ctx &ctx, int pane, const QString &tool) {
    PaneLook look;
    const QString where = "pane " + QString::number(pane);
    QJsonObject info;
    try {
        info = ctx.callApi("pane.get", {{"pane", pane}}).toObject();
        look.text = ctx.callApi("pane.read", {{"pane", pane}, {"lines", 80}, {"scrollback", true}}).toString();
    } catch (const Error &e) {
        look.state = noSuchPane(e) ? ToolIs::Gone : ToolIs::Unreachable;
        look.sure = noSuchPane(e);
        if (look.sure) look.basis = "pane";
        look.detail = noSuchPane(e) ? where + " is closed, and " + tool + " ended with it" : "nebula's window could not be asked about " + where + " (" + e.message() + ")";
        return look;
    }
    const QString fromText = tool == "mitmdump" ? QString() : fridaPaneState(look.text, tool);
    if (fromText == "ended") {
        look.state = ToolIs::Ended;
        look.sure = true;
        look.basis = "text";
        look.detail = tool + " said in " + where + " that it ended";
        return look;
    }
    // the window's own word for the foreground program, whatever runs: the tool counts as running only when that is
    // the tool. A window that does not report it (older, headless) gives its label, the detected agent or else the
    // same program, and the tool's text decides what the label cannot.
    const bool hasProcess = info.contains("process");
    QString fg = hasProcess ? info.value("process").toString().trimmed().toLower()
                            : (info["agent"].toString().isEmpty() ? info["label"].toString().trimmed().toLower() : QString());
    if (fg.endsWith(".exe")) fg.chop(4);
    look.basis = hasProcess ? "process" : "label";
    const bool interpreter = fg.startsWith("python") || fg == "py" || fg == "node";
    if (hasProcess) {
        if (fg == tool) {
            look.state = ToolIs::Running;
            look.detail = tool + " runs in " + where;
        } else if (fg.isEmpty() || interpreter) {
            // an interpreter may be the tool (a launcher), or not: nothing is typed into it
            look.state = ToolIs::Unknown;
            look.detail = fg.isEmpty() ? "the window reports no foreground program in " + where : where + " runs " + fg + ", which may or may not be " + tool;
        } else {
            look.state = ToolIs::Ended;
            look.detail = where + " runs " + fg + ", not " + tool;
        }
        return look;
    }
    if (fg == tool) {
        look.state = ToolIs::Running;
        look.detail = tool + " runs in " + where;
    } else if (!fg.isEmpty() && !interpreter) {
        look.state = ToolIs::Ended;
        look.detail = where + " runs " + fg + ", not " + tool;
    } else {
        look.state = fromText == "running" ? ToolIs::Running : ToolIs::Unknown;
        look.detail = fromText == "running" ? tool + " runs in " + where + " (from what it shows)" : "nothing in " + where + " says whether " + tool + " runs";
    }
    return look;
}

// The window learns a pane's foreground program a moment late: a reading is believed once two looks a second apart agree
PaneLook settledLook(Ctx &ctx, int pane, const QString &tool) {
    PaneLook a = lookAtPane(ctx, pane, tool);
    for (int i = 0; i < 3; ++i) {
        if (a.sure || a.state == ToolIs::Unreachable) return a;
        QThread::msleep(900);
        PaneLook b = lookAtPane(ctx, pane, tool);
        if (b.state == a.state) return b;
        a = b;
    }
    a.state = ToolIs::Unknown;
    a.detail = "what pane " + QString::number(pane) + " shows of " + tool + " keeps changing";
    return a;
}

// After the tool was told to quit: its end, as soon as two looks agree on it, or the last look after waitMs
PaneLook awaitEnd(Ctx &ctx, int pane, const QString &tool, int waitMs) {
    QElapsedTimer t;
    t.start();
    PaneLook look = lookAtPane(ctx, pane, tool);
    bool endedOnce = false;
    while (!look.sure && look.state != ToolIs::Unreachable) {
        if (look.state == ToolIs::Ended) {
            if (endedOnce) break;
            endedOnce = true;
        } else {
            endedOnce = false;
        }
        if (t.elapsed() >= waitMs && !endedOnce) break;
        QThread::msleep(endedOnce ? 900 : 300);
        look = lookAtPane(ctx, pane, tool);
    }
    return look;
}

struct LogPass {
    int lines = 0, other = 0, masked = 0;
    QMap<QString, int> kinds;
};

// The copy of a session log that agents read, credentials masked (LogRedactor, line by line, so a log of any size is
// never held whole), written as `copy` through a file of its own. The tool's log is only read: it stays as the tool
// wrote it, byte for byte the evidence. Counts the entries on the way.
LogPass writeMaskedCopy(const QString &log, const QString &copy) {
    LogPass pass;
    const QString part = copy + ".part";
    refuseLink(copy);
    refuseLink(part);
    QFile in(log), out(part);
    if (!in.open(QIODevice::ReadOnly)) throw Error("cannot read " + log + ": " + in.errorString());
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) throw Error("cannot write " + part + ": " + out.errorString());
    LogRedactor redactor;
    while (!in.atEnd()) {
        const QByteArray line = in.readLine();
        const QByteArray body = line.trimmed();
        if (!body.isEmpty()) {
            ++pass.lines;
            const QJsonObject o = QJsonDocument::fromJson(body).object();
            if (o.contains("kind")) pass.kinds[o["kind"].toString()]++;
            else ++pass.other;
        }
        bool changed = false;
        const QByteArray kept = redactor.line(line, &changed);
        if (changed) ++pass.masked;
        if (out.write(kept) != kept.size()) {
            out.remove();
            throw Error("cannot write " + part + ": " + out.errorString());
        }
    }
    if (!out.flush()) {
        out.remove();
        throw Error("cannot write " + part + ": " + out.errorString());
    }
    out.close();
    if (QFileInfo::exists(copy) && !QFile::remove(copy)) throw Error("cannot replace " + copy);
    if (!QFile::rename(part, copy)) throw Error("cannot write " + copy + " (" + part + " is left)");
    return pass;
}

// The pane's last lines, kept with an artifact that failed (credentials masked): what the tool said is the only
// diagnostic once it has ended
QString keepPaneText(const QString &dir, const PaneLook &look) {
    if (look.text.trimmed().isEmpty()) return {};
    try {
        writeOwn(dir + "/pane.txt", (Patterns::redactText(look.text) + "\n").toUtf8());
        return QStringLiteral("pane.txt");
    } catch (const Error &) {
        return {};
    }
}

// The capture addon's own record (capture.json), {} when there is none
QJsonObject readCapture(const QString &dir) {
    const QString file = dir + "/capture.json";
    if (!ownFile(file)) return {};
    return QJsonDocument::fromJson(readCapped(file, 4 << 20)).object();
}

// Whether the addon still reports in: it rewrites capture.json every few seconds while mitmdump runs ("heartbeat")
bool captureAlive(const QString &dir, const QJsonObject &cap) {
    if (cap.isEmpty() || cap["stopped"].isString()) return false;
    // the addon's own time of its last report; the file's time only for an addon that does not write one
    QDateTime beat = QDateTime::fromString(cap["heartbeat"].toString(), Qt::ISODateWithMs);
    if (!beat.isValid()) beat = QFileInfo(dir + "/capture.json").lastModified().toUTC();
    const qint64 every = qint64(std::clamp(cap["heartbeat_every"].toDouble(2), 0.5, 60.0) * 1000);
    return beat.isValid() && beat.msecsTo(QDateTime::currentDateTimeUtc()) < std::max<qint64>(10000, 4 * every);
}

// What the addon did not record: per destination, how often, the names the client gave for it and why, most first
QJsonArray notRecorded(const QString &file, int max, int *total = nullptr) {
    struct Seen {
        int count = 0;
        QStringList names, reasons, actions;
        QString first, last;
    };
    QHash<QString, Seen> by;
    int all = 0;
    QFile f(file);
    if (ownFile(file) && f.open(QIODevice::ReadOnly)) {
        for (int n = 0; !f.atEnd() && n < 500000; ++n) {
            const QJsonObject r = QJsonDocument::fromJson(f.readLine()).object();
            const QString dest = r["destination"].toString();
            if (dest.isEmpty()) continue;
            ++all;
            Seen &s = by[dest];
            ++s.count;
            for (const char *k : {"connect_target", "sni", "host_header"}) {
                const QString v = Patterns::redactText(r[k].toString().left(200));
                if (!v.isEmpty() && v != dest && !s.names.contains(v) && s.names.size() < 10) s.names << v;
            }
            const QString why = r["reason"].toString().left(200), what = r["action"].toString().left(100);
            if (!why.isEmpty() && !s.reasons.contains(why) && s.reasons.size() < 5) s.reasons << why;
            if (!what.isEmpty() && !s.actions.contains(what) && s.actions.size() < 5) s.actions << what;
            if (s.first.isEmpty()) s.first = r["time"].toString();
            s.last = r["time"].toString();
        }
    }
    QList<QPair<QString, int>> order;
    for (auto it = by.begin(); it != by.end(); ++it) order << qMakePair(it.key(), it.value().count);
    std::sort(order.begin(), order.end(), [](const auto &a, const auto &b) { return a.second != b.second ? a.second > b.second : a.first < b.first; });
    QJsonArray out;
    for (int i = 0; i < order.size() && i < max; ++i) {
        const Seen &s = by[order[i].first];
        out << QJsonObject{{"destination", Patterns::redactText(order[i].first.left(300))}, {"count", s.count}, {"names", QJsonArray::fromStringList(s.names)},
                           {"reasons", QJsonArray::fromStringList(s.reasons)}, {"actions", QJsonArray::fromStringList(s.actions)},
                           {"first", s.first}, {"last", s.last}};
    }
    if (total) *total = all;
    return out;
}

// The scope as it is now, against what a session was started for (INS-5): the hosts, app or device no longer in it,
// and why the authorization no longer holds, if it does not. {} when nothing changed.
QJsonObject scopeNow(const Case &c, const QStringList &hosts, const QString &package, const QString &device) {
    QJsonArray gone;
    for (const QString &h : hosts)
        if (!c.hostInScope(h)) gone << h;
    if (!package.isEmpty() && !c.packageInScope(package)) gone << "app " + package;
    if (!device.isEmpty() && device != "local" && !c.deviceInScope(device)) gone << "device " + device;
    QJsonObject out;
    if (!gone.isEmpty()) out["no_longer_in_scope"] = gone;
    const QString problem = c.authorizationProblem();
    if (!problem.isEmpty()) out["authorization_problem"] = problem;
    return out;
}

// The same, as words for an evidence description or a summary
QString scopeWords(const QJsonObject &now) {
    QString out;
    QStringList gone;
    for (const QJsonValue &v : now["no_longer_in_scope"].toArray()) gone << v.toString();
    if (!gone.isEmpty()) out += "; no longer in the case's scope at the stop: " + gone.join(", ");
    if (now["authorization_problem"].isString()) out += "; at the stop, " + now["authorization_problem"].toString();
    return out;
}

// The same as a Markdown section ("" when nothing changed)
QString scopeMarkdown(const QJsonObject &now) {
    if (now.isEmpty()) return {};
    QString md = "\n## Scope at the stop\n\n";
    for (const QJsonValue &v : now["no_longer_in_scope"].toArray()) md += "- no longer in the case's scope: " + mdCell(v.toString()) + "\n";
    if (now["authorization_problem"].isString()) md += "- " + mdCell(now["authorization_problem"].toString()) + "\n";
    return md;
}

// A certificate file as proxy.ca and proxy.browser read it: a regular file (never a folder, FIFO, socket or device,
// which could block or never end) of at most 1 MiB. Empty with *exists false when there is none.
QByteArray readCertificateFile(const QString &path, bool *exists) {
    constexpr qint64 kMax = 1 << 20;
    const QFileInfo fi(path);
    *exists = fi.exists();
    if (!*exists) return {};
    if (!fi.isFile()) throw Error(path + " is not a regular file (a folder, FIFO, socket or device): a certificate is read only from a file");
    if (fi.size() > kMax) throw Error(path + " is larger than 1 MiB: not a certificate");
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) throw Error("cannot read " + path + ": " + f.errorString());
    const QByteArray data = f.read(kMax + 1);
    if (data.size() > kMax) throw Error(path + " is larger than 1 MiB: not a certificate");
    return data;
}

} // namespace

QList<Method> instrumentMethods() {
    QList<Method> m;

    // --- frida ------------------------------------------------------------------------------------------------

    m << Method{"frida.devices",
                "The devices Frida sees (frida-ls-devices): id, type (local, remote, usb), name and OS. Inside a case each says whether it "
                "is in scope (local is this machine; any other id must be one of the case's devices, emulators while lab_devices is on).",
                schema({}), Method::Read, false,
                [](const QJsonObject &, Ctx &ctx) -> QJsonValue {
                    RunOptions o;
                    o.timeoutMs = 60000;
                    const RunResult r = runTool(ctx, "frida-ls-devices", {}, o);
                    if (!r.ok()) throw Error("frida-ls-devices failed: " + Patterns::redactText(r.errText()));
                    const bool inCase = ctx.hasCase();
                    QJsonArray out;
                    for (const QJsonValue &v : parseFridaDevices(QString::fromUtf8(r.out))) {
                        QJsonObject d = v.toObject();
                        if (inCase) d["in_scope"] = d["id"].toString() == "local" || ctx.kase().deviceInScope(d["id"].toString());
                        out << d;
                    }
                    return QJsonObject{{"count", out.size()}, {"devices", out}, {"frida_version", fridaVersionText()}};
                }};

    m << Method{"frida.ps",
                "Apps (default) or processes on a Frida device (frida-ps -D <device> -ai): pid (null when not running), name, identifier, "
                "and whether each is in the case's scope. In-scope apps come first; the list is capped (limit, default 100).",
                schema({{"device", str("Frida device id: an adb serial (emulator-5554) or local")},
                        {"apps", boolean("installed apps with their identifiers (default true); false lists processes")},
                        {"in_scope_only", boolean("only apps in the case's scope")},
                        {"limit", num("most entries to return (default 100)")}},
                       {"device"}),
                Method::Active, true,
                [](const QJsonObject &p, Ctx &ctx) -> QJsonValue {
                    Case &c = ctx.kase();
                    const QString device = reqStr(p, "device");
                    requireFridaDevice(c, device);
                    const QString exe = requireTool("frida-ps");
                    const bool apps = p["apps"].toBool(true);
                    const bool json = fridaPsHasJson(exe);
                    RunOptions o;
                    o.timeoutMs = 60000;
                    const RunResult r = runTool(ctx, "frida-ps", fridaPsArgs(device, apps, json), o);
                    if (!r.ok())
                        throw Error("frida-ps failed: " + Patterns::redactText(r.errText()) + (device == "local" ? QString() : " (is frida-server running on the device? frida.server serial=" + device + ")"));
                    QJsonArray in, out;
                    for (const QJsonValue &v : parseFridaPs(QString::fromUtf8(r.out))) {
                        QJsonObject e = v.toObject();
                        // a process is named after its package, with ":service" for an app's other processes
                        const QString id = e.contains("identifier") ? e["identifier"].toString() : e["name"].toString().section(':', 0, 0);
                        e["in_scope"] = c.packageInScope(id);
                        (e["in_scope"].toBool() ? in : out) << e;
                    }
                    const bool onlyIn = p["in_scope_only"].toBool(false);
                    QJsonArray all = in;
                    if (!onlyIn)
                        for (const QJsonValue &v : out) all << v;
                    const int limit = std::max(1, intParam(p, "limit", 100));
                    QJsonArray shown;
                    for (int i = 0; i < all.size() && i < limit; ++i) shown << all[i];
                    QJsonObject res{{"device", device}, {"kind", apps ? "apps" : "processes"}, {"count", in.size() + out.size()},
                                    {"in_scope", in.size()}, {"items", shown}};
                    if (all.size() > shown.size())
                        res["truncated"] = QString("%1 more not shown: raise limit=, or in_scope_only=true").arg(all.size() - shown.size());
                    return res;
                }};

    m << Method{"frida.server",
                "Prepares frida-server on an examiner-controlled Android device. Without path it only reports what is needed: the local "
                "frida version, the device ABI and the exact build (frida-server-<version>-android-<arch>, from Frida's release page; "
                "nothing is downloaded). With path (that file, unpacked) it pushes it to /data/local/tmp/frida-server, makes it "
                "executable, starts it in the background as root (adb root on emulators, else su 0 when the device has it) and "
                "confirms with frida-ps. start=false only pushes.",
                schema({{"serial", str("adb serial of the device (emulator-5554)")},
                        {"path", str("a frida-server binary you supply, matching the local frida version and the device's architecture")},
                        {"start", boolean("start it after pushing (default true)")}},
                       {"serial"}),
                Method::Active, true,
                [](const QJsonObject &p, Ctx &ctx) -> QJsonValue {
                    Case &c = ctx.kase();
                    const QString serial = reqStr(p, "serial");
                    c.requireDevice(serial);
                    // the file to push is checked with the device, before any tool runs
                    const QString given = p["path"].toString().trimmed();
                    const QString path = given.isEmpty() ? QString() : absPath(ctx, given);
                    if (!path.isEmpty()) {
                        refuseCaseInternals(path, "the file", &c);
                        QFile f(path);
                        if (!f.open(QIODevice::ReadOnly)) throw Error("cannot read " + path);
                        const QByteArray head = f.peek(6);
                        if (head.startsWith(QByteArray::fromHex("fd377a585a00"))) throw Error(path + " is still xz-compressed: unpack it first (xz -d " + QFileInfo(path).fileName() + ")");
                        if (!head.startsWith("\x7f" "ELF")) throw Error(path + " is not an ELF binary, so not a frida-server build");
                    }
                    requireTool("adb");
                    requireTool("frida");
                    const QString version = fridaVersionText();
                    RunOptions quick;
                    quick.timeoutMs = 30000;
                    const auto adb = [&](const QStringList &args, int timeoutMs = 30000) {
                        RunOptions o;
                        o.timeoutMs = timeoutMs;
                        return runTool(ctx, "adb", QStringList{"-s", serial} + args, o);
                    };
                    const RunResult abiRun = adb({"shell", "getprop", "ro.product.cpu.abi"});
                    if (!abiRun.ok()) throw Error("adb cannot reach " + serial + ": " + Patterns::redactText(abiRun.errText()));
                    const QString abi = QString::fromUtf8(abiRun.out).trimmed();
                    const QString expected = fridaServerName(version, abi);
                    QJsonObject out{{"serial", serial}, {"frida_version", version}, {"abi", abi}, {"arch", fridaArch(abi)},
                                    {"server_file", expected}, {"device_path", "/data/local/tmp/frida-server"}};
                    if (!expected.isEmpty()) {
                        out["release_asset"] = expected + ".xz";
                        out["release_page"] = "https://github.com/frida/frida/releases/tag/" + version;
                    }
                    if (path.isEmpty()) {
                        out["next"] = expected.isEmpty()
                                          ? QString("unknown ABI or frida version: pick the frida-server build for this device by hand, then frida.server path=<file>")
                                          : "Get " + expected + ".xz from the release page, compare its SHA-256 with the one published there, unpack it "
                                            "(xz -d), then: frida.server serial=" + serial + " path=<the unpacked file>";
                        return out;
                    }
                    out["server_sha256"] = hashFile(path)["sha256"];
                    if (!expected.isEmpty() && !QFileInfo(path).fileName().startsWith(expected))
                        out["warning"] = "the file name is not " + expected + ": a frida-server of another version or architecture does not work with frida " + version;
                    const RunResult push = adb({"push", path, "/data/local/tmp/frida-server"}, 180000);
                    if (!push.ok()) throw Error("adb push failed: " + Patterns::redactText(push.errText()));
                    const RunResult mode = adb({"shell", "chmod", "755", "/data/local/tmp/frida-server"});
                    if (!mode.ok()) throw Error("chmod on the device failed: " + Patterns::redactText(mode.errText()));
                    out["pushed"] = true;
                    if (!p["start"].toBool(true)) return out;

                    const RunResult running = adb({"shell", "pidof", "frida-server"});
                    const QString pid = QString::fromUtf8(running.out).trimmed();
                    if (running.ok() && !pid.isEmpty()) {
                        out["already_running"] = pid;
                    } else {
                        // emulator images other than google_play let adbd run as root; elsewhere only an existing su helps
                        const bool emulator = serial.startsWith("emulator-") || QString::fromUtf8(adb({"shell", "getprop", "ro.kernel.qemu"}).out).trimmed() == "1";
                        if (emulator) {
                            adb({"root"});
                            adb({"wait-for-device"}, 60000);
                        }
                        QStringList start;
                        if (QString::fromUtf8(adb({"shell", "id", "-u"}).out).trimmed() == "0") {
                            start = {"shell", "/data/local/tmp/frida-server", "-D"};
                            out["started_as"] = emulator ? "root (adb root)" : "root (adbd runs as root)";
                        } else {
                            const RunResult su = adb({"shell", "which", "su"});
                            if (!su.ok() || QString::fromUtf8(su.out).trimmed().isEmpty())
                                throw Error("frida-server needs root on the device, and " + serial + " has none (adb root is refused and there is no su). "
                                            "Use an emulator image that allows adb root (google_apis, not google_play) or a device prepared for testing. "
                                            "The binary was pushed and stays at /data/local/tmp/frida-server.");
                            start = {"shell", "su", "0", "/data/local/tmp/frida-server", "-D"};
                            out["started_as"] = "root (su 0)";
                        }
                        // -D detaches, so adb usually returns once the server runs; when the daemon keeps adb's shell
                        // attached, the planned end is this timeout (the server keeps running), not a failure
                        RunOptions daemon;
                        daemon.timeoutMs = 15000;
                        daemon.timeoutEndsRun = true;
                        const RunResult started = runTool(ctx, "adb", QStringList{"-s", serial} + start, daemon);
                        if (started.stoppedAtTimeout) out["start_note"] = "adb stayed attached to the server's output and was ended after 15 s, as planned";
                        else if (!started.ok()) out["start_output"] = Patterns::redactText(started.errText(500));
                    }
                    bool confirmed = false;
                    int processes = 0;
                    for (int attempt = 0; attempt < 5 && !confirmed; ++attempt) {
                        if (attempt) QThread::msleep(800);
                        const RunResult ps = runTool(ctx, "frida-ps", {"-D", serial}, quick);
                        confirmed = ps.ok();
                        if (confirmed) processes = int(parseFridaPs(QString::fromUtf8(ps.out)).size());
                        else out["confirm_error"] = Patterns::redactText(ps.errText(500));
                    }
                    out["confirmed"] = confirmed;
                    if (confirmed) {
                        out.remove("confirm_error");
                        out["processes"] = processes;
                    }
                    return out;
                }};

    m << Method{"frida.scripts",
                "The built-in observation scripts for frida.run: name, what it does, and its parameters (passed as params={...}). They "
                "only observe (enumerate, trace, log) and print one JSON object per line: {t, kind, data}.",
                schema({}), Method::Read, false,
                [](const QJsonObject &, Ctx &) -> QJsonValue {
                    QJsonArray out;
                    for (const QString &n : builtinScriptNames()) out << scriptHeader(n, QString::fromUtf8(resource(builtinScript(n))));
                    return QJsonObject{{"scripts", out}, {"usage", "frida.run device=<id> package=<app> script=<name> params='{...}'"}};
                }};

    m << Method{"frida.run",
                "Runs a Frida script in an app, in a nebula pane, recording everything: a derived artifact (kind frida) holds the exact "
                "script loaded (script.js, with the parameters as NEBULA_PARAMS), the session log (session.log, one JSON object per "
                "line) and how it was started. script is a built-in name (frida.scripts) or the path of your own. mode spawn starts the "
                "app with the script (default), attach joins the running app. params hold names and patterns, never a credential (they "
                "are written into script.js). When done, call frida.stop (it quits frida in the pane): it acquires session.log as "
                "evidence and writes session.masked.log, a copy with credentials masked, for agents to read.",
                schema({{"device", str("Frida device id: an adb serial (emulator-5554) or local")},
                        {"package", str("the app's package name (in the case's scope)")},
                        {"script", str("built-in script name (frida.scripts) or a script file")},
                        {"mode", str("spawn (default) | attach")},
                        {"params", str("parameters for the script, a JSON object (NEBULA_PARAMS)")}},
                       {"device", "package", "script"}),
                Method::Active, true,
                [](const QJsonObject &p, Ctx &ctx) -> QJsonValue {
                    Case &c = ctx.kase();
                    const QString device = reqStr(p, "device");
                    requireFridaDevice(c, device);
                    const QString package = packageParam(c, p);
                    const QString mode = modeParam(p);
                    const QJsonObject params = paramsObject(p);
                    const QString secretParam = credentialParam(params);
                    if (!secretParam.isEmpty())
                        throw Refused("refused: params." + secretParam + " looks like a credential. The parameters are written into the session's "
                                      "script.js, a file of the case that holds none, and the observation scripts take names and patterns only");
                    refuseSecondSession(c, "frida", "frida.stop");
                    requireWindow(ctx);
                    const QString frida = requireTool("frida");

                    const QString scriptArg = reqStr(p, "script");
                    static const QRegularExpression plainName("^[a-z0-9][a-z0-9-]*(\\.js)?$");
                    QString origin, scriptName;
                    QByteArray source;
                    const QString asFile = absPath(ctx, scriptArg);
                    const bool builtin = plainName.match(scriptArg).hasMatch() && builtinScriptNames().contains(scriptArg.chopped(scriptArg.endsWith(".js") ? 3 : 0));
                    if (!builtin && QFileInfo(asFile).isFile()) {
                        refuseCaseInternals(asFile, "the script", &c);
                        QFile f(asFile);
                        if (!f.open(QIODevice::ReadOnly)) throw Error("cannot read " + asFile);
                        source = f.readAll();
                        scriptName = QFileInfo(asFile).fileName();
                        origin = "file " + asFile;
                    } else {
                        const QString res = builtinScript(scriptArg);   // refuses paths and unknown names
                        source = resource(res);
                        scriptName = QFileInfo(res).completeBaseName();
                        origin = "built-in " + scriptName;
                        for (const QJsonValue &v : scriptHeader(scriptName, QString::fromUtf8(source))["params"].toArray()) {
                            const QJsonObject prm = v.toObject();
                            if (prm["required"].toBool() && !params.contains(prm["name"].toString()))
                                throw Error(scriptName + " needs params." + prm["name"].toString() + ": " + prm["description"].toString());
                        }
                    }

                    const QString version = toolVersion("frida");
                    const QStringList argv = QStringList{frida} + fridaRunArgs(device, package, mode, "script.js", "session.log", majorVersion(version));
                    const QString command = recorded(argv);
                    const QString dir = claimSession(ctx, c, "frida", "frida",
                                                     {{"inputs", QJsonArray()}, {"tool", "frida"}, {"tool_version", version},
                                                      {"command", command}, {"package", package}, {"device", device},
                                                      {"mode", mode}, {"script", origin}, {"script_sha256", sha256Hex(source)},
                                                      {"params", params}},
                                                     "frida.stop");
                    const QString id = derivedIdOf(dir);
                    int pane = -1;
                    try {
                        pane = startInPane(ctx, c, argv, dir, "right", [&] {
                            writeOwn(dir + "/script.js", wrapScript(params, source));
                            writeOwn(dir + "/README.md",
                                     ("# Frida session " + id + "\n\n- app: `" + package + "` on `" + device + "` (" + mode + ")\n- script: " + origin +
                                      " (SHA-256 " + sha256Hex(source) + "), loaded as `script.js` with its parameters\n- parameters: `" +
                                      QString::fromUtf8(QJsonDocument(params).toJson(QJsonDocument::Compact)) + "`\n- command: `" + command +
                                      "`\n- output: `session.log`, one JSON object per line: {t, kind, data}, frida's own output, credentials "
                                      "included. frida.stop acquires it as evidence once frida has quit and writes `session.masked.log`, the "
                                      "copy with credentials masked that agents read.\n")
                                         .toUtf8());
                        });
                    } catch (const std::exception &) {
                        releaseSession(c, "frida", id);
                        throw;
                    }
                    c.setState("frida", QJsonObject{{"pane", pane}, {"derived", id}, {"dir", dir}, {"kind", "frida"}, {"device", device},
                                                    {"package", package}, {"script", scriptName}, {"started", nowUtc()}});
                    return QJsonObject{{"pane", pane}, {"derived", id}, {"dir", dir}, {"script", dir + "/script.js"}, {"log", dir + "/session.log"},
                                       {"mode", mode}, {"finish", "When the observation is done, call frida.stop: it quits frida in pane " + QString::number(pane) +
                                                                      ", acquires session.log as evidence once frida has quit, writes session.masked.log "
                                                                      "(credentials masked) and seals " + id + "."}};
                }};

    m << Method{"frida.trace",
                "Traces Java methods and native functions of an app with frida-trace, in a nebula pane. The handlers it generates "
                "(__handlers__/, log only) and its output (trace.log) go into a derived artifact (kind frida-trace). java takes "
                "class!method globs (com.example.*!*login*), native function globs, modules module names (with native globs, each glob "
                "is limited to those modules). When done, call frida.stop session=frida-trace (it stops frida-trace in the pane): it "
                "acquires trace.log as evidence and writes trace.masked.log, a copy with credentials masked.",
                schema({{"device", str("Frida device id: an adb serial (emulator-5554) or local")},
                        {"package", str("the app's package name (in the case's scope)")},
                        {"java", arr("Java methods as class!method globs, e.g. com.example.*!*login*")},
                        {"native", arr("native function globs, e.g. SSL_*, open*")},
                        {"modules", arr("native modules, e.g. libnative-lib.so")},
                        {"mode", str("spawn (default) | attach")}},
                       {"device", "package"}),
                Method::Active, true,
                [](const QJsonObject &p, Ctx &ctx) -> QJsonValue {
                    Case &c = ctx.kase();
                    const QString device = reqStr(p, "device");
                    requireFridaDevice(c, device);
                    const QString package = packageParam(c, p);
                    const QString mode = modeParam(p);
                    const QStringList java = strList(p, "java"), native = strList(p, "native"), modules = strList(p, "modules");
                    if (java.isEmpty() && native.isEmpty() && modules.isEmpty()) throw Error("nothing to trace: give java, native or modules");
                    for (const QString &j : java)
                        if (!j.contains('!')) throw Error("java patterns are class!method globs, e.g. com.example.*!*login* (got " + j + ")");
                    refuseSecondSession(c, "frida-trace", "frida.stop session=frida-trace");
                    requireWindow(ctx);
                    const QString exe = requireTool("frida-trace");
                    const QString version = toolVersion("frida-trace");
                    const QStringList argv = QStringList{exe} + fridaTraceArgs(device, package, mode, java, native, modules, "trace.log");
                    const QString command = recorded(argv);
                    const QString dir = claimSession(ctx, c, "frida-trace", "frida-trace",
                                                     {{"inputs", QJsonArray()}, {"tool", "frida-trace"}, {"tool_version", version},
                                                      {"command", command}, {"package", package}, {"device", device},
                                                      {"mode", mode}, {"java", QJsonArray::fromStringList(java)},
                                                      {"native", QJsonArray::fromStringList(native)}, {"modules", QJsonArray::fromStringList(modules)}},
                                                     "frida.stop session=frida-trace");
                    const QString id = derivedIdOf(dir);
                    int pane = -1;
                    try {
                        pane = startInPane(ctx, c, argv, dir, "right", [&] {
                            writeOwn(dir + "/README.md", ("# frida-trace session " + id + "\n\n- app: `" + package + "` on `" + device + "` (" + mode +
                                                          ")\n- command: `" + command + "`\n- handlers: `__handlers__/` (generated by frida-trace; they only log)\n"
                                                          "- output: `trace.log`, frida-trace's own output, credentials included. frida.stop acquires it as "
                                                          "evidence once frida-trace has stopped and writes `trace.masked.log`, the copy with credentials "
                                                          "masked that agents read\n").toUtf8());
                        });
                    } catch (const std::exception &) {
                        releaseSession(c, "frida-trace", id);
                        throw;
                    }
                    c.setState("frida-trace", QJsonObject{{"pane", pane}, {"derived", id}, {"dir", dir}, {"kind", "frida-trace"}, {"device", device},
                                                          {"package", package}, {"started", nowUtc()}});
                    return QJsonObject{{"pane", pane}, {"derived", id}, {"dir", dir}, {"log", dir + "/trace.log"}, {"handlers", dir + "/__handlers__"},
                                       {"finish", "When the trace is done, call frida.stop session=frida-trace: it stops frida-trace in pane " + QString::number(pane) +
                                                  " (Ctrl+C), acquires trace.log as evidence once frida-trace has stopped, writes trace.masked.log "
                                                  "(credentials masked) and seals " + id + "."}};
                }};

    m << Method{"frida.stop",
                "Ends a Frida session started by frida.run or frida.trace. It looks at the session's pane first: only while frida runs "
                "there does it type `exit` (frida) or Ctrl+C (frida-trace), never into a shell the tool has left, and it waits until the "
                "tool has ended (wait, default 15 s). Then it acquires the log as the tool wrote it as evidence, writes a copy with "
                "credentials masked (session.masked.log or trace.masked.log: header values, tokens, the arguments and return values of "
                "methods named for credentials such as login or getToken), a summary (entries by kind), and seals the derived "
                "artifact; the result also says when the app, the device or the authorization is no longer in the case's scope. A "
                "session whose tool never wrote its log is closed as failed, with the pane's last lines kept as pane.txt. When the "
                "end cannot be confirmed (the tool still runs, the window cannot be asked) nothing is acquired and the session stays "
                "open; stopped=true says you have seen the tool quit (the pane is still checked when it can be). session is frida "
                "(frida.run) or frida-trace; default: whichever is running.",
                schema({{"session", str("frida | frida-trace (default: the one that is running)")}, {"summary", str("what the session showed, for the record")},
                        {"wait", num("seconds to wait for the tool to end once told to (default 15)")},
                        {"stopped", boolean("you have seen the tool quit in its pane: go on when nebula cannot tell (default false)")}}),
                Method::Write, true,
                [](const QJsonObject &p, Ctx &ctx) -> QJsonValue {
                    Case &c = ctx.kase();
                    QString key = p["session"].toString().trimmed();
                    if (key.isEmpty()) key = openSession(c, "frida").isEmpty() && !openSession(c, "frida-trace").isEmpty() ? "frida-trace" : "frida";
                    if (key != "frida" && key != "frida-trace") throw Error("session is frida or frida-trace");
                    const QJsonObject s = openSession(c, key);
                    if (s.isEmpty()) {
                        c.setState(key, QJsonValue());
                        throw Error("no " + key + " session is open (frida.run or frida.trace start one)");
                    }
                    const QJsonObject unstarted = stopUnstarted(ctx, c, key, s, "frida.stop");
                    if (!unstarted.isEmpty()) return unstarted;
                    const QString id = s["derived"].toString();
                    const QString dir = c.derivedDir(id);
                    const int paneId = s["pane"].toInt();
                    const QString pane = QString::number(paneId);
                    const bool callerSaw = p["stopped"].toBool(false);
                    const int waitMs = std::clamp(intParam(p, "wait", 15), 0, 600) * 1000;
                    QJsonObject out{{"derived", id}, {"pane", s["pane"]}};

                    // the tool is told to quit only while it runs there: `exit` typed into the shell it left would end
                    // the shell, and nebula would close the pane with the tool's last words in it
                    PaneLook look = settledLook(ctx, paneId, key);
                    const bool tell = look.state == ToolIs::Running || (key == "frida-trace" && look.state == ToolIs::Unknown);   // Ctrl+C is harmless at a prompt
                    if (look.basis == "label")
                        out["pane_check"] = "this nebula window does not report a pane's foreground program (pane.get process): whether " + key +
                                            " ran was judged by the pane's label and what it shows";
                    else if (!look.basis.isEmpty())
                        out["pane_check"] = look.basis == "process" ? "the pane's foreground program (pane.get process)"
                                                                    : look.basis == "text" ? "what " + key + " printed in the pane" : "the pane is closed";
                    if (!tell) out["not_sent"] = "nothing was typed into pane " + pane + ": " + look.detail;
                    if (tell) {
                        try {
                            if (key == "frida") ctx.callApi("pane.send_text", {{"pane", paneId}, {"text", "exit"}, {"enter", true}});
                            else ctx.callApi("pane.send_keys", {{"pane", paneId}, {"keys", QJsonArray{"Ctrl+C"}}});
                            out["sent"] = key == "frida" ? "exit" : "Ctrl+C";
                        } catch (const Error &e) {
                            if (!noSuchPane(e))
                                throw Error("could not tell " + key + " in pane " + pane + " to quit (" + e.message() + "): nothing was acquired and " + id +
                                            " stays open. Quit it there, then call frida.stop again.");
                        }
                        look = awaitEnd(ctx, paneId, key, waitMs);
                    }
                    QString how;
                    if (look.state == ToolIs::Ended || look.state == ToolIs::Gone) {
                        how = look.detail;
                    } else if (callerSaw && look.state != ToolIs::Running) {
                        how = "the caller saw it quit (stopped=true); " + look.detail;
                    } else if (look.state == ToolIs::Running) {
                        throw Error(key + " still runs in pane " + pane + (tell ? " after " + QString::number(waitMs / 1000) + " s" : QString()) +
                                    ": nothing was acquired and " + id + " stays open. Quit it there" + (key == "frida" ? " (type exit)" : " (Ctrl+C)") +
                                    ", then call frida.stop again.");
                    } else if (look.state == ToolIs::Unreachable) {
                        throw Error("cannot tell whether " + key + " still runs: " + look.detail + ". Nothing was acquired and " + id + " stays open: "
                                    "quit it in pane " + pane + " yourself, then call frida.stop stopped=true.");
                    } else {
                        throw Error("cannot tell whether " + key + " still runs in pane " + pane + " (" + look.detail + "), so nothing was typed there: "
                                    "nothing was acquired and " + id + " stays open. If it runs, quit it there; then call frida.stop again, "
                                    "with stopped=true once you have seen it quit.");
                    }
                    out["stop"] = how;

                    const QString name = key == "frida" ? QStringLiteral("session.log") : QStringLiteral("trace.log");
                    const QString maskedName = key == "frida" ? QStringLiteral("session.masked.log") : QStringLiteral("trace.masked.log");
                    const QString log = dir + "/" + name;
                    // the tool has ended: its log no longer changes, or something else still writes it
                    if (!settle(dir, {name}, 5000))
                        throw Error(name + " is still being written although " + key + " ended in pane " + pane + ": nothing was acquired and " + id +
                                    " stays open. Find what writes it, then call frida.stop again.");
                    const QJsonObject d = c.derivedItem(id);
                    const QString given = Patterns::redactText(p["summary"].toString().trimmed());
                    const QJsonObject scope = scopeNow(c, {}, d["package"].toString(), d["device"].toString());
                    if (!scope.isEmpty()) out["scope"] = scope;

                    // the tool opens its log when it starts: none means it never ran, which the record keeps as a failure
                    if (!ownFile(log)) {
                        const QString kept = QFileInfo(log).isSymLink() ? QString() : keepPaneText(dir, look);
                        const QString why = QFileInfo(log).isSymLink()
                                                ? name + " is a symbolic link, not the log " + key + " writes: nothing was acquired"
                                                : key + " wrote no " + name + ": it did not start (device unreachable, app not installed, frida-server "
                                                        "not running?)." + (kept.isEmpty() ? QString() : " What its pane showed is kept as " + kept + ".");
                        c.failDerived(dir, why, given.isEmpty() ? QJsonObject() : QJsonObject{{"summary", given}}, ctx.actor);
                        c.setState(key, QJsonValue());
                        out["sealed"] = false;
                        out["failed"] = true;
                        out["reason"] = why;
                        return out;
                    }
                    refuseLinks(dir, {maskedName, maskedName + ".part", "summary.json", "summary.md"});
                    // the log as the tool wrote it is the observation itself: it becomes evidence and stays as it is; the
                    // masked copy next to it is what agents read
                    QString evidenceId;
                    if (QFileInfo(log).size() > 0) {
                        const QString what = key == "frida" ? "script " + d["script"].toString() : QStringLiteral("frida-trace");
                        const QJsonObject meta{{"source", key + " session " + id + " in pane " + pane + ": " + d["package"].toString() + " on " + d["device"].toString()},
                                               {"method", key == "frida" ? "frida observation script output (frida -o)" : "frida-trace output (frida-trace -o)"},
                                               {"tool", key}, {"tool_version", d["tool_version"]},
                                               {"acquired_from", "device " + d["device"].toString() + ", app " + d["package"].toString()},
                                               {"description", QString("%1 of %2 (%3, %4) from %5 to %6%7").arg(name, d["package"].toString(), what, d["mode"].toString(),
                                                                                                             s["started"].toString(), nowUtc(), scopeWords(scope))}};
                        evidenceId = c.addEvidenceFile(log, meta, ctx.actor)["id"].toString();
                    }
                    const LogPass pass = writeMaskedCopy(log, dir + "/" + maskedName);
                    QJsonObject kinds;
                    for (auto it = pass.kinds.begin(); it != pass.kinds.end(); ++it) kinds[mdCell(it.key()).left(100)] = it.value();
                    const QJsonValue ev = evidenceId.isEmpty() ? QJsonValue() : QJsonValue(evidenceId);
                    QJsonObject summary{{"lines", pass.lines}, {"by_kind", kinds}, {"other_lines", pass.other}, {"log", name}, {"masked_log", maskedName},
                                        {"masked_lines", pass.masked}, {"evidence", ev}, {"stop", how}};
                    if (!scope.isEmpty()) summary["scope"] = scope;
                    writeJson(dir + "/summary.json", summary);
                    QString md = "# Summary of " + id + "\n\n" + QString::number(pass.lines) + " lines in `" + name + "`" +
                                 (evidenceId.isEmpty() ? QString(".") : ", acquired as written as evidence " + evidenceId + ". `" + maskedName + "` is the copy "
                                                                            "agents read, with credentials masked in " + QString::number(pass.masked) + " lines.") +
                                 "\n\nStopped: " + mdCell(how) + "\n" + scopeMarkdown(scope) + "\n| kind | entries |\n|---|---|\n";
                    for (auto it = kinds.begin(); it != kinds.end(); ++it) md += "| " + it.key() + " | " + QString::number(it.value().toInt()) + " |\n";
                    if (pass.other) md += "| (not JSON) | " + QString::number(pass.other) + " |\n";
                    writeOwn(dir + "/summary.md", md.toUtf8());
                    const QString defaultSummary = QString("%1 session: %2 log lines").arg(key).arg(pass.lines);
                    c.sealDerived(dir, {{"summary", given.isEmpty() ? defaultSummary : given}, {"evidence_out", ev}}, ctx.actor);
                    c.setState(key, QJsonValue());
                    out["sealed"] = true;
                    out["log"] = dir + "/" + maskedName;
                    out["entries"] = summary;
                    out["evidence"] = ev;
                    return out;
                }};

    // --- proxy ------------------------------------------------------------------------------------------------

    m << Method{"proxy.start",
                "Starts mitmproxy (mitmdump) in a nebula pane with nebula's capture addon, which decides what the proxy may see by "
                "where traffic really goes. mode scope (default): TLS is decrypted only when the CONNECT target is one of the hosts "
                "(default: every host of the scope; CIDR ranges cannot be told to mitmproxy and are listed as not_intercepted), the SNI "
                "names one of them or none, and the server's certificate names a host of the scope; a request is recorded only when "
                "the host it is sent to is one of them, whatever its Host header says (a flow whose Host header or SNI names another "
                "host is marked as a mismatch). TLS to any other host passes through untouched, plain HTTP to another host is "
                "forwarded and not recorded, and each such connection leaves a line in unrecorded.jsonl (destination, names, method, "
                "time; never content). mode observe: nothing is forwarded, decrypted or recorded; unrecorded.jsonl lists every host "
                "the client tried to reach (CONNECT target, SNI, Host header), which answers whom an app talks to without contacting "
                "anyone; it needs the authorization but no hosts. While it runs the addon reads the case's scope again: a host removed "
                "from it is no longer intercepted, and once the authorization ends or the case is closed nothing is decrypted, "
                "recorded or forwarded. Flows go into a derived artifact (kind proxy-capture): flows.jsonl (one line per flow, with "
                "TLS details), bodies/ by SHA-256, flows.mitm, unrecorded.jsonl, capture.json. Point a browser (proxy.browser) or an "
                "emulator (emulator.start proxy=...) at it; proxy.stop acquires the capture as evidence.",
                schema({{"port", num("port to listen on (default 8080)")}, {"listen_host", str("address to listen on (default 127.0.0.1)")},
                        {"hosts", arr("hosts to intercept, each within the scope (default: every host of the scope)")},
                        {"mode", str("scope (default): record the hosts | observe: forward nothing, list the hosts the client tries to reach")}}),
                Method::Active, true,
                [](const QJsonObject &p, Ctx &ctx) -> QJsonValue {
                    Case &c = ctx.kase();
                    const QString modeGiven = p["mode"].toString().trimmed().toLower();
                    const QString mode = modeGiven.isEmpty() ? QStringLiteral("scope") : modeGiven;
                    if (mode != "scope" && mode != "observe") throw Error("mode is scope (record the hosts) or observe (forward nothing, list the hosts tried)");
                    refuseSecondSession(c, "proxy", "proxy.stop");
                    // what is missing on this machine is said before what the scope allows
                    const QString exe = requireTool("mitmdump");
                    QStringList hosts, notIntercepted, intercepted;
                    QString allow;
                    if (mode == "observe") {
                        if (!strList(p, "hosts").isEmpty()) throw Error("observe mode intercepts no host: leave hosts out (mode=scope records hosts)");
                    } else {
                        QStringList asked = strList(p, "hosts");
                        if (asked.isEmpty())
                            for (const QJsonValue &v : c.scope()["targets"].toObject()["hosts"].toArray()) asked << v.toString();
                        // each host as the scope check read it (lowercase, no brackets, or the scope pattern itself): what is
                        // checked is what mitmproxy and the addon are told, so no other reading of the text can widen them
                        static const QRegularExpression cidr("^[0-9a-f:.]+/\\d{1,3}$");
                        for (const QString &h : asked) {
                            const QString checked = c.requireHost(h);
                            // requireHost reads "10.0.0.0/24" as a host and a path and returns 10.0.0.0: a range in scope stays the
                            // range it was given as, which mitmproxy cannot be told (not_intercepted), never its first address
                            const QString value = cidr.match(h.trimmed().toLower()).hasMatch() ? h.trimmed().toLower() : checked;
                            if (!value.isEmpty() && !hosts.contains(value)) hosts << value;
                        }
                        allow = allowHostsRegex(hosts, &notIntercepted);
                        if (allow.isEmpty())
                            throw Refused("refused: nothing to intercept: the scope has no host names or addresses (CIDR ranges cannot be told to "
                                          "mitmproxy). proxy.start mode=observe lists the hosts an app tries to reach without forwarding anything; "
                                          "a host to record must be in the scope first, which is the lead's to decide: tell the lead which "
                                          "host and why (task_add role=lead title=\"Host to record: <host>\" detail=\"<why>\").");
                        for (const QString &h : hosts)
                            if (!notIntercepted.contains(h)) intercepted << h;
                    }
                    const int port = intParam(p, "port", 8080);
                    if (port < 1 || port > 65535) throw Error("port must be 1-65535");
                    const QString listenGiven = p["listen_host"].toString().trimmed();
                    const QString listen = listenGiven.isEmpty() ? QStringLiteral("127.0.0.1") : listenGiven;
                    const QHostAddress listenAddr(listen);
                    if (listenAddr.isNull()) throw Error("listen_host must be an IP address (127.0.0.1, 0.0.0.0, ::1)");
                    requireWindow(ctx);
                    {
                        // a clear error now beats a pane that exits at once
                        QTcpServer probe;
                        if (!probe.listen(listenAddr, quint16(port))) throw Error("cannot listen on " + proxyAddress(listen, port) + ": " + probe.errorString());
                    }
                    const QString version = toolVersion("mitmdump");
                    if (majorVersion(version) >= 0 && majorVersion(version) < 10)
                        throw Error("mitmdump " + versionNumber(version) + " is too old for nebula's capture addon: mitmproxy 10 or later is needed");
                    const QStringList argv = QStringList{exe} + mitmdumpArgs(listen, port, mode, allow);
                    const QString command = recorded(argv);
                    // the addon that decides and records is part of the record, and so is what it is told
                    const QByteArray addon = resource(":/nebula/forensics/mitm/nebula_capture.py");
                    const QJsonObject auth = c.scope()["authorization"].toObject();
                    const QJsonObject config{{"mode", mode}, {"hosts", QJsonArray::fromStringList(intercepted)}, {"scope_file", c.path("scope.json")},
                                             {"case_file", c.path("case.json")}, {"expires_at", auth["expires"].toString()}};
                    const QString dir = claimSession(ctx, c, "proxy", "proxy-capture",
                                                     {{"inputs", QJsonArray()}, {"tool", "mitmdump"}, {"tool_version", version},
                                                      {"command", command}, {"listen", proxyAddress(listen, port)}, {"mode", mode},
                                                      {"allow_hosts", allow}, {"hosts", QJsonArray::fromStringList(intercepted)},
                                                      {"not_intercepted", QJsonArray::fromStringList(notIntercepted)},
                                                      {"addon_sha256", sha256Hex(addon)}},
                                                     "proxy.stop");
                    const QString id = derivedIdOf(dir);
                    const QString address = proxyAddress(listen, port);
                    int pane = -1;
                    try {
                        pane = startInPane(ctx, c, argv, dir, "down", [&] {
                            writeOwn(dir + "/nebula_capture.py", addon);
                            writeJson(dir + "/nebula-capture.json", config);
                            const QString what =
                                mode == "observe"
                                    ? QStringLiteral("- mode: observe. Nothing is forwarded, decrypted or recorded: `unrecorded.jsonl` lists each "
                                                     "connection the client asked for (destination, CONNECT target, SNI, Host header, method, time)")
                                    : "- intercepted and recorded, each request by where it is sent and each TLS connection by its CONNECT target, "
                                      "SNI and server certificate: " + intercepted.join(", ") +
                                          (notIntercepted.isEmpty() ? QString() : "\n- in scope but not interceptable by name: " + notIntercepted.join(", ")) +
                                          "\n- allow-hosts (the outer limit of what mitmproxy may decrypt): `" + allow + "`";
                            writeOwn(dir + "/README.md",
                                     ("# Proxy capture " + id + "\n\n- proxy: `" + address + "` (mitmdump " + versionNumber(version) + ")\n" + what +
                                      "\n- addon: `nebula_capture.py` (SHA-256 " + sha256Hex(addon) + "), told what to do by `nebula-capture.json`. "
                                      "While it runs it reads the case's scope again: a host removed from it is no longer intercepted, and once "
                                      "the authorization ends or the case is closed nothing is decrypted, recorded or forwarded (`capture.json`, "
                                      "scope_events)\n- command: `" + command +
                                      "`\n- files: `flows.jsonl` (one JSON line per recorded flow), `bodies/<sha256>`, `flows.mitm` (mitmproxy's own "
                                      "format, the same flows), `unrecorded.jsonl` (what was not recorded: destination, names, method, time, never "
                                      "content), `capture.json` (addon, versions, options, hosts, start, stop, scope changes). They are the raw "
                                      "capture, credentials included: proxy.stop acquires it as evidence.\n")
                                         .toUtf8());
                        });
                    } catch (const std::exception &) {
                        releaseSession(c, "proxy", id);
                        throw;
                    }
                    c.setState("proxy", QJsonObject{{"pane", pane}, {"port", port}, {"listen_host", listen}, {"proxy", address}, {"derived", id},
                                                    {"dir", dir}, {"started", nowUtc()}, {"mode", mode}, {"allow_hosts", allow}});
                    QJsonObject out{{"pane", pane}, {"derived", id}, {"dir", dir}, {"proxy", "http://" + address}, {"mode", mode},
                                    {"intercepted", QJsonArray::fromStringList(intercepted)}, {"not_intercepted", QJsonArray::fromStringList(notIntercepted)},
                                    {"addon_sha256", sha256Hex(addon)}};
                    if (mode == "scope") out["allow_hosts"] = allow;
                    const QString client = "Android emulator: emulator.start avd=<avd> proxy=" + address + " (inside the emulator the host is 10.0.2.2:" +
                                           QString::number(port) + ")";
                    out["next"] = mode == "observe"
                                      ? QJsonArray{client, "proxy.status lists the hosts the client tried to reach (it gets errors: nothing is forwarded)",
                                                   "proxy.stop ends the observation and acquires the list as evidence"}
                                      : QJsonArray{"browser: proxy.browser url=https://<in-scope host> (a clean profile that trusts only this proxy's CA)",
                                                   client + ", and android.install_ca serial=<emulator> so it trusts the CA (proxy.ca shows it)",
                                                   "proxy.status shows what is recorded and what is not; proxy.stop ends the capture and acquires it as evidence"};
                    if (!listenAddr.isLoopback())
                        out["warning"] = "listening on " + listen + ": other machines on the network can use this proxy while it runs";
                    return out;
                }};

    m << Method{"proxy.status",
                "The recording proxy, if any: mode, address, pane, derived artifact, flows recorded so far (from flows.jsonl), the hosts "
                "they were sent to, flows whose Host header or SNI named another host (mismatches) and the latest flows (URLs without "
                "user info or query strings, credentials masked); what was not recorded (not_recorded: each destination the client "
                "asked for and the addon left alone, with the names it gave and why; in observe mode, every host it tried); whether "
                "the addon still runs and has stopped recording (scope_events: hosts that left the scope, the end of the "
                "authorization); and the hosts no longer in the case's scope now. Without one, the last capture that was sealed.",
                schema({{"recent", num("how many of the latest flows to show (default 10)")}}), Method::Read, true,
                [](const QJsonObject &p, Ctx &ctx) -> QJsonValue {
                    Case &c = ctx.kase();
                    const QJsonObject s = openSession(c, "proxy");
                    if (s.isEmpty()) {
                        QJsonObject out{{"recording", false}};
                        const QJsonObject last = c.latestDerived("proxy-capture", QString());
                        if (!last.isEmpty()) out["last_capture"] = QJsonObject{{"derived", last["id"]}, {"summary", last["summary"]}};
                        return out;
                    }
                    if (s["starting"].toBool()) return QJsonObject{{"recording", false}, {"starting", true}, {"derived", s["derived"]}};
                    // the folder of the artifact the state names, never a path read from the state file
                    const QString dir = c.derivedDir(s["derived"].toString());
                    const QJsonObject d = c.derivedItem(s["derived"].toString());
                    const QJsonObject cap = readCapture(dir);
                    const FlowStats st = flowStats(dir + "/flows.jsonl", std::clamp(intParam(p, "recent", 10), 0, 100));
                    int unrecordedTotal = 0;
                    const QJsonArray skipped = notRecorded(dir + "/unrecorded.jsonl", 20, &unrecordedTotal);
                    const QString mode = s["mode"].toString(d["mode"].toString("scope"));
                    QJsonObject out{{"recording", true}, {"mode", mode}, {"proxy", "http://" + s["proxy"].toString()}, {"pane", s["pane"]},
                                    {"derived", s["derived"]}, {"dir", dir}, {"started", s["started"]}, {"flows", st.flows}, {"errors", st.errors},
                                    {"hosts", topHosts(st.hosts, 20)}, {"status", counts(st.statuses)}, {"recent", st.recent},
                                    {"not_recorded", skipped}, {"not_recorded_total", unrecordedTotal},
                                    {"flows_mitm_bytes", QFileInfo(dir + "/flows.mitm").size()}};
                    if (st.mismatches) {
                        out["mismatches"] = st.mismatches;
                        out["mismatched"] = st.mismatched;
                    }
                    QJsonObject addon{{"running", captureAlive(dir, cap)}};
                    if (cap.isEmpty()) addon["note"] = "no capture.json yet: mitmdump has not loaded the addon (still starting, or it failed: see pane " +
                                                       QString::number(s["pane"].toInt()) + ")";
                    if (cap["stopped"].isString()) addon["stopped"] = cap["stopped"];
                    if (cap["config_error"].isString()) addon["config_error"] = cap["config_error"];
                    const QJsonObject live = cap["live"].toObject();
                    if (live["problem"].isString()) addon["recording_stopped"] = live["problem"];
                    if (!cap["scope_events"].toArray().isEmpty()) addon["scope_events"] = cap["scope_events"];
                    out["addon"] = addon;
                    QStringList hosts;
                    for (const QJsonValue &v : d["hosts"].toArray()) hosts << v.toString();
                    const QJsonObject scope = scopeNow(c, hosts, QString(), QString());
                    if (!scope.isEmpty()) {
                        out["scope"] = scope;
                        out["next"] = "the capture's scope changed since proxy.start: proxy.stop now, and tell the lead";
                    }
                    return out;
                }};

    m << Method{"proxy.stop",
                "Ends the proxy capture: Ctrl+C to mitmdump, then waits (wait, default 20 s) until the addon has confirmed that mitmdump "
                "stopped (capture.json \"stopped\", or its regular report has ceased). Only then does it acquire the capture as evidence "
                "(mode scope: a HAR that nebula builds from the addon's flows.jsonl, each entry with its destination and the names the "
                "client gave; mode observe: unrecorded.jsonl, the connections the client asked for), write a summary (what was not "
                "recorded, mismatches, scope changes while it ran and hosts no longer in the scope now), seal the capture's derived "
                "artifact and map the routes it shows (web.routes on the HAR). When mitmdump's end cannot be confirmed, nothing is "
                "acquired and the capture stays open. A capture in which the addon never started is closed as failed.",
                schema({{"wait", num("seconds to wait for mitmdump to stop (default 20)")}}), Method::Write, true,
                [](const QJsonObject &p, Ctx &ctx) -> QJsonValue {
                    Case &c = ctx.kase();
                    const QJsonObject s = openSession(c, "proxy");
                    if (s.isEmpty()) {
                        c.setState("proxy", QJsonValue());
                        throw Error("no proxy is recording (proxy.start starts one)");
                    }
                    const QJsonObject unstarted = stopUnstarted(ctx, c, "proxy", s, "proxy.stop");
                    if (!unstarted.isEmpty()) return unstarted;
                    const QString id = s["derived"].toString();
                    const QString dir = c.derivedDir(id);
                    const int paneId = s["pane"].toInt();
                    const QString pane = QString::number(paneId);
                    const int waitMs = std::clamp(intParam(p, "wait", 20), 0, 600) * 1000;
                    QJsonObject out{{"derived", id}, {"pane", s["pane"]}};

                    // mitmdump has ended once its addon says so (done() writes "stopped") or no longer reports in; while the
                    // pane still shows mitmdump in the foreground it has not
                    QJsonObject cap = readCapture(dir);
                    QString how, unreachable;
                    bool gone = false;
                    const auto ended = [&]() -> bool {
                        // value(), not []: [] on a QJsonObject that is not const adds the key it looks for
                        cap = readCapture(dir);
                        if (cap.value("stopped").isString()) {
                            how = "mitmdump stopped at " + cap.value("stopped").toString() + " (capture.json)";
                            return true;
                        }
                        if (cap.isEmpty() || captureAlive(dir, cap)) return false;
                        if (!gone && unreachable.isEmpty()) {
                            const PaneLook look = lookAtPane(ctx, paneId, "mitmdump");
                            if (look.state == ToolIs::Running) return false;
                        }
                        how = "mitmdump no longer runs: its addon last reported at " + cap.value("heartbeat").toString(cap.value("started").toString()) +
                              " and never said it stopped";
                        return true;
                    };
                    if (!ended()) {
                        // Ctrl+C goes to mitmdump, not to the shell a pane is left with once it has ended
                        const PaneLook before = lookAtPane(ctx, paneId, "mitmdump");
                        if (before.state == ToolIs::Gone) gone = true;
                        else if (before.state == ToolIs::Unreachable) unreachable = before.detail;
                        else if (before.state != ToolIs::Ended) {
                            try {
                                ctx.callApi("pane.send_keys", {{"pane", paneId}, {"keys", QJsonArray{"Ctrl+C"}}});
                                out["sent"] = "Ctrl+C";
                            } catch (const Error &e) {
                                if (noSuchPane(e)) gone = true;
                                else unreachable = e.message();
                            }
                        }
                        QElapsedTimer t;
                        t.start();
                        while (!ended() && t.elapsed() < waitMs) QThread::msleep(250);
                    }
                    if (how.isEmpty() && !cap.isEmpty())
                        throw Error("mitmdump has not confirmed that it stopped (" +
                                    (captureAlive(dir, cap) ? "its addon still reports in" + (cap.value("heartbeat").isString() ? ", last at " + cap.value("heartbeat").toString() : QString())
                                                            : "its addon went quiet, but pane " + pane + " still runs mitmdump") +
                                    "): nothing was acquired and " + id + " stays open. Stop it in pane " + pane + " (Ctrl+C), then call proxy.stop again." +
                                    (unreachable.isEmpty() ? QString() : " nebula's window could not be reached (" + unreachable + ")."));
                    if (how.isEmpty()) {
                        // no capture.json at all: the addon never loaded (mitmdump did not start, or stopped at once on an error)
                        PaneLook look;
                        if (!gone && unreachable.isEmpty()) look = lookAtPane(ctx, paneId, "mitmdump");
                        if (look.state == ToolIs::Running)
                            throw Error("mitmdump runs in pane " + pane + " but its addon has not written capture.json: nothing was acquired and " + id +
                                        " stays open. Stop it there (Ctrl+C), then call proxy.stop again.");
                        const QString kept = keepPaneText(dir, look);
                        const QString why = "mitmdump never started the capture addon in " + id + " (no capture.json): it did not start or stopped at "
                                            "once (a port in use, an option it refused, the addon failing to load)." +
                                            (kept.isEmpty() ? QString() : " What its pane showed is kept as " + kept + ".");
                        c.failDerived(dir, why, {{"summary", "mitmproxy capture that never recorded"}}, ctx.actor);
                        c.setState("proxy", QJsonValue());
                        out["sealed"] = false;
                        out["failed"] = true;
                        out["reason"] = why;
                        out["evidence"] = QJsonValue();
                        return out;
                    }
                    out["stop"] = how;

                    refuseLinks(dir, {"summary.json", "summary.md"});
                    const QJsonObject d = c.derivedItem(id);
                    const QString mode = d["mode"].toString(s["mode"].toString("scope"));
                    const FlowStats st = flowStats(dir + "/flows.jsonl", 0);
                    int unrecordedTotal = 0;
                    const QJsonArray skipped = notRecorded(dir + "/unrecorded.jsonl", 1000, &unrecordedTotal);
                    QStringList hosts;
                    for (const QJsonValue &v : d["hosts"].toArray()) hosts << v.toString();
                    const QJsonObject scope = scopeNow(c, hosts, QString(), QString());
                    const QJsonArray events = cap["scope_events"].toArray();
                    QString eventWords;
                    for (const QJsonValue &v : events) {
                        const QJsonObject e = v.toObject();
                        QStringList named;
                        for (const QJsonValue &h : e["hosts"].toArray()) named << h.toString();
                        if (e["event"] == "stopped") eventWords += "; recording stopped at " + e["time"].toString() + " (" + e["reason"].toString() + ")";
                        else if (e["event"] == "hosts_left_scope") eventWords += "; " + named.join(", ") + " left the scope at " + e["time"].toString() + " and was not recorded after";
                        else if (e["event"] == "resumed") eventWords += "; recording resumed at " + e["time"].toString();
                        else if (e["event"] == "hosts_back_in_scope") eventWords += "; " + named.join(", ") + " back in the scope at " + e["time"].toString();
                    }
                    const QString period = QString("from %1 to %2").arg(s["started"].toString(), cap["stopped"].toString(nowUtc()));
                    QJsonObject meta{{"source", "mitmdump at http://" + s["proxy"].toString() + ", pane " + pane + ", capture " + id},
                                     {"tool", "mitmdump"}, {"tool_version", d["tool_version"]},
                                     {"acquired_from", "proxy " + s["proxy"].toString() + (mode == "observe" ? QString(" (observe mode)") : " (allow-hosts " + d["allow_hosts"].toString() + ")")}};
                    QString evidenceId, harSource;
                    if (mode == "observe") {
                        meta["method"] = "proxy observation (mitmproxy, observe mode)";
                        meta["description"] = "Connections the client asked the proxy for, observed by mitmproxy in observe mode " + period +
                                              ": destination, CONNECT target, SNI, Host header and method of each. Nothing was forwarded, decrypted "
                                              "or recorded" + eventWords + scopeWords(scope);
                        if (unrecordedTotal > 0 && ownFile(dir + "/unrecorded.jsonl"))
                            evidenceId = c.addEvidenceFile(dir + "/unrecorded.jsonl", meta, ctx.actor)["id"].toString();
                    } else if (st.flows > 0) {
                        harSource = "built by nebula from flows.jsonl";
                        meta["method"] = "proxy capture (mitmproxy)";
                        meta["description"] = "HTTP(S) flows recorded by mitmproxy " + period + " for the hosts it intercepted (" + hosts.join(", ") +
                                              "), each request by the host it was sent to and each TLS connection by its CONNECT target and server "
                                              "certificate; HAR built by nebula from the addon's flows.jsonl" + eventWords + scopeWords(scope);
                        QFile f(dir + "/flows.jsonl");
                        const QByteArray jsonl = ownFile(dir + "/flows.jsonl") && f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
                        const QJsonObject har = harFromFlows(jsonl, dir + "/bodies");
                        evidenceId = c.addEvidenceData(QJsonDocument(har).toJson(QJsonDocument::Indented), "capture.har", meta, ctx.actor)["id"].toString();
                    }
                    const QJsonValue ev = evidenceId.isEmpty() ? QJsonValue() : QJsonValue(evidenceId);
                    QJsonObject summary{{"mode", mode}, {"flows", st.flows}, {"errors", st.errors}, {"websockets", st.websockets}, {"hosts", topHosts(st.hosts, 1000)},
                                        {"methods", counts(st.methods)}, {"status", counts(st.statuses)}, {"tls", counts(st.tls)},
                                        {"mismatches", st.mismatches}, {"mismatched", st.mismatched},
                                        {"not_recorded", skipped}, {"not_recorded_total", unrecordedTotal}, {"scope_events", events},
                                        {"evidence", ev}, {"har", harSource.isEmpty() ? QJsonValue() : QJsonValue(harSource)}, {"stop", how}};
                    if (!scope.isEmpty()) summary["scope"] = scope;
                    writeJson(dir + "/summary.json", summary);
                    QString md = "# Proxy capture " + id + " (" + mode + ")\n\n";
                    if (mode == "observe")
                        md += QString::number(unrecordedTotal) + " connection attempts to " + QString::number(skipped.size()) + " destinations; nothing was forwarded." +
                              (evidenceId.isEmpty() ? QString() : " The list is evidence " + evidenceId + ".") + "\n";
                    else
                        md += QString::number(st.flows) + " flows, " + QString::number(st.errors) + " errors, " + QString::number(st.websockets) + " WebSockets, " +
                              QString::number(st.mismatches) + " with a Host header or SNI naming another host." +
                              (evidenceId.isEmpty() ? QString(" Nothing was recorded.") : " HAR acquired as " + evidenceId + " (" + harSource + ").") +
                              "\n\n| host | flows |\n|---|---|\n";
                    if (mode != "observe")
                        for (const QJsonValue &h : topHosts(st.hosts, 1000)) md += "| " + mdCell(h.toObject()["host"].toString()) + " | " + QString::number(h.toObject()["flows"].toInt()) + " |\n";
                    if (!skipped.isEmpty()) {
                        md += QString(mode == "observe" ? "\n## Hosts the client tried to reach\n\n" : "\n## Not recorded\n\n") +
                              "| destination | names given | count | why | what was done |\n|---|---|---|---|---|\n";
                        for (const QJsonValue &v : skipped) {
                            const QJsonObject o = v.toObject();
                            QStringList names, why, what;
                            for (const QJsonValue &x : o["names"].toArray()) names << x.toString();
                            for (const QJsonValue &x : o["reasons"].toArray()) why << x.toString();
                            for (const QJsonValue &x : o["actions"].toArray()) what << x.toString();
                            md += "| " + mdCell(o["destination"].toString()) + " | " + mdCell(names.join(", ")) + " | " + QString::number(o["count"].toInt()) +
                                  " | " + mdCell(why.join("; ")) + " | " + mdCell(what.join("; ")) + " |\n";
                        }
                    }
                    if (!eventWords.isEmpty()) md += "\n## While it ran\n\n" + mdCell(eventWords.mid(2)).replace("; ", "\n- ").prepend("- ") + "\n";
                    md += scopeMarkdown(scope) + "\nStopped: " + mdCell(how) + "\n";
                    writeOwn(dir + "/summary.md", md.toUtf8());
                    const QString sealSummary =
                        mode == "observe"
                            ? QString("mitmproxy observation: %1 connection attempts to %2 destinations%3").arg(unrecordedTotal).arg(skipped.size())
                                  .arg(evidenceId.isEmpty() ? QString() : ", list acquired as " + evidenceId)
                            : QString("mitmproxy capture: %1 flows from %2 hosts, %3 connections not recorded%4").arg(st.flows).arg(st.hosts.size()).arg(unrecordedTotal)
                                  .arg(evidenceId.isEmpty() ? QString() : ", HAR acquired as " + evidenceId);
                    c.sealDerived(dir, {{"summary", sealSummary}, {"evidence_out", ev}}, ctx.actor);
                    c.setState("proxy", QJsonValue());
                    out["sealed"] = true;
                    out["mode"] = mode;
                    out["flows"] = st.flows;
                    out["hosts"] = topHosts(st.hosts, 20);
                    out["status"] = counts(st.statuses);
                    out["not_recorded"] = QJsonArray::fromVariantList(skipped.toVariantList().mid(0, 20));
                    out["not_recorded_total"] = unrecordedTotal;
                    if (st.mismatches) out["mismatches"] = st.mismatches;
                    if (!events.isEmpty()) out["scope_events"] = events;
                    if (!scope.isEmpty()) out["scope"] = scope;
                    if (st.hosts.size() > 20) out["hosts_truncated"] = QString("%1 more hosts in %2/summary.json").arg(st.hosts.size() - 20).arg(dir);
                    if (evidenceId.isEmpty()) {
                        out["evidence"] = QJsonValue();
                        out["note"] = mode == "observe" ? QStringLiteral("no connection was asked for: was the client pointed at the proxy?")
                                                        : QStringLiteral("no flows were recorded: nothing to acquire (was the client pointed at the proxy, and "
                                                                         "does it trust the CA? not_recorded shows what reached the proxy)");
                    } else {
                        out["evidence"] = evidenceId;
                        out["sha256"] = c.evidenceItem(evidenceId)["sha256"];
                        if (!harSource.isEmpty()) {
                            out["har"] = harSource;
                            try {
                                out["routes"] = Patterns::redactJson(briefResult(Fx::call("web.routes", {{"evidence", evidenceId}}, ctx)));
                            } catch (const Error &e) {
                                out["routes_error"] = Patterns::redactText(e.message().left(500));
                            }
                        }
                    }
                    const QJsonObject browser = openSession(c, "browser");
                    if (!browser.isEmpty())
                        out["browser"] = "the browser profile " + browser["derived"].toString() + " is still open: close the browser (pane " +
                                         QString::number(browser["pane"].toInt()) + "), then derived.seal id=" + browser["derived"].toString() +
                                         " (the profile holds the session's cookies and storage)";
                    return out;
                }};

    m << Method{"proxy.ca",
                "The mitmproxy CA that intercepted TLS is signed with (~/.mitmproxy/mitmproxy-ca-cert.pem): SHA-256 fingerprint, SPKI "
                "SHA-256 (base64, for Chromium's --ignore-certificate-errors-spki-list), and subject_hash_old, which names the file "
                "(<hash>.0) under which an examiner-controlled Android system trusts it. Checked against openssl when installed. path "
                "is read only when it is a regular file of at most 1 MiB.",
                schema({{"path", str("another CA certificate file (default ~/.mitmproxy/mitmproxy-ca-cert.pem)")}}), Method::Read, false,
                [](const QJsonObject &p, Ctx &ctx) -> QJsonValue {
                    const QString given = p["path"].toString().trimmed();
                    const QString path = given.isEmpty() ? mitmCaPath() : absPath(ctx, given);
                    // it reads any file it is pointed at, inside a case or not: never a case's own key, not even to say
                    // that it is no certificate
                    refuseCaseInternals(path, "the certificate", ctx.hasCase() ? &ctx.kase() : nullptr);
                    bool exists = false;
                    const QByteArray pem = readCertificateFile(path, &exists);
                    if (!exists)
                        return QJsonObject{{"exists", false}, {"path", path},
                                           {"note", "mitmproxy creates its CA the first time it runs: start proxy.start once, then ask again"}};
                    QJsonObject info = certificateInfo(pem);
                    info["exists"] = true;
                    info["path"] = path;
                    info["browser_flag"] = "--ignore-certificate-errors-spki-list=" + info["spki_sha256_base64"].toString();
                    info["android"] = "Apps targeting Android 7+ trust user-installed CAs only when their network security config allows "
                                      "it; on an examiner-controlled emulator the CA can be a system CA, /system/etc/security/cacerts/" +
                                      info["android_name"].toString() + ": android.install_ca serial=<emulator> system=true";
                    const QString openssl = findTool("openssl");
                    if (!openssl.isEmpty()) {
                        RunOptions o;
                        o.timeoutMs = 20000;
                        QJsonObject checked;
                        const RunResult h = run(openssl, {"x509", "-in", path, "-noout", "-subject_hash_old"}, o);
                        if (h.ok()) checked["subject_hash_old"] = QString::fromUtf8(h.out).trimmed() == info["subject_hash_old"].toString();
                        const RunResult pub = run(openssl, {"x509", "-in", path, "-noout", "-pubkey"}, o);
                        if (pub.ok()) {
                            RunOptions o2 = o;
                            o2.input = pub.out;
                            const RunResult der = run(openssl, {"pkey", "-pubin", "-outform", "DER"}, o2);
                            if (der.ok())
                                checked["spki_sha256_base64"] = QString::fromLatin1(QCryptographicHash::hash(der.out, QCryptographicHash::Sha256).toBase64()) ==
                                                                info["spki_sha256_base64"].toString();
                        }
                        info["openssl_agrees"] = checked;
                    }
                    return info;
                }};

    m << Method{"proxy.browser",
                "Opens a Chromium-based browser (chromium, google-chrome, brave) in a nebula pane through the recording proxy, with a "
                "clean, throw-away profile kept as a derived artifact (kind browser-profile; no personal data) that trusts only the "
                "proxy's CA key for interception. url, when given, is an http(s) URL whose host is in scope; it is opened as checked "
                "(no user info, no fragment), and a URL that carries a credential (a token in its query) is refused, and so is a lead (an "
                "address the case has not observed the client request or link; see web.acquire) unless a scope rule starts \"Leads may be "
                "requested\".",
                schema({{"url", str("page to open: an http:// or https:// URL whose host is in scope")}, {"browser", str("executable to use (default: the first found)")}}),
                Method::Active, true,
                [](const QJsonObject &p, Ctx &ctx) -> QJsonValue {
                    Case &c = ctx.kase();
                    // what the scope check read is what the browser opens: lowercase scheme and host, no user info (refused),
                    // no fragment (it never reaches the server)
                    QString target;
                    const QString given = p["url"].toString().trimmed();
                    if (!given.isEmpty()) {
                        const QUrl u = c.requireUrl(given);
                        const QString why = credentialInUrl(u);
                        if (!why.isEmpty())
                            throw Refused("refused: the URL carries a credential (" + why + "). It would be typed into the pane's shell and kept in "
                                          "the browser's history: open the page without it and sign in in the browser, where the proxy records it");
                        // the page it opens is a request like web.acquire's: an address the case has observed, or a lead the rules allow
                        Web::refuseLead(c, u, "proxy.browser");
                        target = u.toString(QUrl::FullyEncoded);
                    }
                    const QJsonObject s = openSession(c, "proxy");
                    if (s.isEmpty()) throw Error("no proxy is recording: proxy.start first, so what the browser does is captured");
                    if (s["starting"].toBool() || s["proxy"].toString().isEmpty())
                        throw Error("the proxy is still starting (" + s["derived"].toString() + "): call proxy.browser again once proxy.start has returned");
                    if (s["mode"].toString() == "observe")
                        throw Error("the proxy is in observe mode: it forwards nothing, so a browser through it loads no page. proxy.start mode=scope records hosts");
                    requireWindow(ctx);
                    QString name;
                    const QString exe = findBrowser(p["browser"].toString().trimmed(), &name);
                    RunOptions o;
                    o.timeoutMs = 15000;
                    const RunResult v = run(exe, {"--version"}, o);
                    const QString version = QString::fromUtf8(v.out).trimmed().section('\n', 0, 0);
                    QJsonObject out;
                    QString spki;
                    try {
                        bool exists = false;
                        const QByteArray pem = readCertificateFile(mitmCaPath(), &exists);
                        if (exists) spki = certificateInfo(pem)["spki_sha256_base64"].toString();
                        else out["warning"] = "no mitmproxy CA yet (" + mitmCaPath() + "): HTTPS of in-scope hosts will show certificate errors until mitmdump has created it";
                    } catch (const Error &e) {
                        out["warning"] = "cannot read the mitmproxy CA (" + e.message() + "): HTTPS of in-scope hosts will show certificate errors";
                    }
                    const QString dir = c.beginDerived("browser-profile", {{"inputs", QJsonArray{s["derived"]}}, {"tool", name}, {"tool_version", version},
                                                                           {"proxy", s["proxy"]}, {"url", Patterns::redactText(target)}});
                    const QString id = derivedIdOf(dir);
                    QStringList argv{exe, "--proxy-server=http://" + s["proxy"].toString(), "--user-data-dir=" + dir + "/profile"};
                    if (!spki.isEmpty()) argv << "--ignore-certificate-errors-spki-list=" + spki;
                    // a quiet profile: fewer background requests in the capture
                    argv << "--no-first-run" << "--no-default-browser-check" << "--disable-sync" << "--disable-background-networking"
                         << "--disable-component-update" << "--disable-default-apps" << (target.isEmpty() ? QStringLiteral("about:blank") : target);
                    const int pane = startInPane(ctx, c, argv, dir, "right", [&] {
                        writeOwn(dir + "/README.md", ("# Browser profile " + id + "\n\nA throw-away " + name + " profile (`profile/`) used through the proxy capture " +
                                                      s["derived"].toString() + " at `" + s["proxy"].toString() + "`. Once used, it holds the session's cookies "
                                                      "and storage.\n\n- command: `" + recorded(argv) + "`\n").toUtf8());
                    });
                    c.setState("browser", QJsonObject{{"pane", pane}, {"derived", id}, {"dir", dir}, {"started", nowUtc()}});
                    out["pane"] = pane;
                    out["derived"] = id;
                    out["profile"] = dir + "/profile";
                    out["proxy"] = "http://" + s["proxy"].toString();
                    out["browser"] = name;
                    out["spki"] = spki;
                    out["finish"] = "When done, close the browser, then derived.seal id=" + id + " (the profile holds the session's cookies and storage).";
                    return out;
                }};

    return m;
}

} // namespace Fx
