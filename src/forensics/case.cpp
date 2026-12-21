#include "case.h"
#include "platform.h"
#include "fx.h"
#include "patterns.h"
#include <QCryptographicHash>
#include <QDate>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QHostAddress>
#include <QJsonDocument>
#include <QLockFile>
#include <QMap>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSet>
#include <QSysInfo>
#include <QUrl>
#include <QUuid>
#include <algorithm>
#include <cstdio>
#include <optional>

#ifndef NEBULA_VERSION
#define NEBULA_VERSION "dev"
#endif

namespace Fx {

// What the custody log recorded last about the state files, read once and then only as the log grows
struct Case::Index {
    qint64 size = -1;
    QDateTime modified;
    QHash<QString, QString> state;   // file -> SHA-256 its last custody entry recorded
    QJsonObject scopeAfter;          // the scope the last scope.set wrote
    bool hasScope = false;
    QHash<QString, QString> records;          // evidence id -> the record_sha256 its last entry recorded
    QHash<QString, QJsonObject> begun;        // derived id -> its derived.begun entry's details
    QHash<QString, QJsonArray> annotations;   // derived id -> its derived.annotated entries
    QHash<QString, QPair<QString, QString>> sealed;   // derived id -> (record_sha256, manifest_sha256) its seal recorded
};

namespace {

const QString kZeroHash = QString(64, '0');
const QStringList kSeverities{"info", "low", "medium", "high", "critical"};
const QStringList kConfidence{"unstated", "low", "medium", "high"};
const QStringList kStateFiles{"case.json", "scope.json", "findings.json", "tasks.json", "timeline.json"};
// What a review vouches for: a change to any of these after it is a change to what was verified
const QStringList kContentFields{"title", "summary", "severity", "category", "evidence", "steps", "confidence", "hypothesis", "impact", "recommendation"};
const QString kRecord = ".evidence.json";          // safeName() strips leading dots: no original can take this name
const QString kLegacyRecord = "evidence.json";     // format 1
// A case's own folders: what lies in them (a case.json a target planted in an artifact, say) is the case's content
const QStringList kContentDirs{"evidence", "derived", "notes", "reports", ".nebula"};
// What a derived artifact's record says of where it comes from: written when it is begun, never by its tool
const QStringList kLineage{"inputs", "kind", "tool", "tool_version", "command", "created", "begun_by", "begun_session"};

const QRegularExpression &evidenceIdRe() {
    static const QRegularExpression re("^E-\\d+$");
    return re;
}
const QRegularExpression &derivedIdRe() {
    static const QRegularExpression re("^D-\\d+$");
    return re;
}
const QRegularExpression &derivedDirRe() {
    static const QRegularExpression re("^(D-\\d+)-[a-z0-9._-]+$");
    return re;
}
// An Android package name (what the build tools accept): segments that start with a letter, at least two. Case
// matters: com.Example.app and com.example.app are two apps.
const QRegularExpression &packageNameRe() {
    static const QRegularExpression re("^[A-Za-z][A-Za-z0-9_]*(?:\\.[A-Za-z][A-Za-z0-9_]*)+$");
    return re;
}
// A scope entry: a package name, or a prefix of whole segments ending in ".*" (com.example.*)
const QRegularExpression &packagePatternRe() {
    static const QRegularExpression re("^[A-Za-z][A-Za-z0-9_]*(?:\\.[A-Za-z][A-Za-z0-9_]*)*\\.\\*$");
    return re;
}

QByteArray compact(const QJsonObject &o) { return QJsonDocument(o).toJson(QJsonDocument::Compact); }
QByteArray indented(const QJsonObject &o) { return QJsonDocument(o).toJson(QJsonDocument::Indented); }

QByteArray readAll(const QString &path, bool *ok = nullptr) {
    QFile f(path);
    const bool opened = f.open(QIODevice::ReadOnly);
    if (ok) *ok = opened;
    return opened ? f.readAll() : QByteArray();
}

// The last non-empty line of a file, read backwards in chunks so a long log costs little to append to.
QByteArray lastLine(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    const qint64 size = f.size();
    qint64 chunk = 8192;
    for (;;) {
        const qint64 start = std::max<qint64>(0, size - chunk);
        f.seek(start);
        const QByteArray trimmed = f.read(size - start).trimmed();
        const qsizetype nl = trimmed.lastIndexOf('\n');
        if (nl >= 0) return trimmed.mid(nl + 1);
        if (start == 0) return trimmed;
        chunk *= 4;
    }
}

// The last line of an open log, without its line break. false when the file does not end with one: the last
// write was cut short, and that line is not an entry.
bool lastWholeLine(QFile &f, qint64 size, QByteArray *line) {
    f.seek(size - 1);
    if (f.read(1) != "\n") return false;
    qint64 chunk = 8192;
    for (;;) {
        const qint64 start = std::max<qint64>(0, size - 1 - chunk);
        f.seek(start);
        const QByteArray buf = f.read(size - 1 - start);
        const qsizetype nl = buf.lastIndexOf('\n');
        if (nl >= 0 || start == 0) {
            *line = buf.mid(nl + 1);
            return true;
        }
        chunk *= 4;
    }
}

// A line that is a whole custody entry (not necessarily one that chains: verify() checks that)
bool isEntry(const QByteArray &line, QJsonObject *out = nullptr) {
    static const QRegularExpression hashRe("^[0-9a-f]{64}$");
    QJsonParseError pe;
    const QJsonDocument d = QJsonDocument::fromJson(line, &pe);
    if (pe.error != QJsonParseError::NoError || !d.isObject()) return false;
    const QJsonObject e = d.object();
    if (!e["seq"].isDouble() || e["seq"].toInteger() < 1 || !hashRe.match(e["hash"].toString()).hasMatch()) return false;
    if (out) *out = e;
    return true;
}

QStringList lower(const QStringList &l) {
    QStringList out;
    for (QString s : l) {
        s = s.trimmed().toLower();
        if (!s.isEmpty() && !out.contains(s)) out << s;
    }
    return out;
}

QStringList toList(const QJsonValue &v) {
    QStringList out;
    if (v.isArray())
        for (const QJsonValue &x : v.toArray()) out << x.toString();
    else if (v.isString())
        out = v.toString().split(',', Qt::SkipEmptyParts);
    return out;
}

// Free text given as a list (rules of engagement, reproduction steps): each string is one item, never split at its
// commas ("Monday to Friday, 09:00-18:00" is one rule); a string with line breaks is one item per line
QStringList textList(const QJsonValue &v) {
    QStringList out;
    const auto add = [&](const QString &x) {
        for (const QString &line : x.split('\n')) {
            const QString t = line.trimmed();
            if (!t.isEmpty()) out << t;
        }
    };
    if (v.isArray())
        for (const QJsonValue &x : v.toArray()) add(x.toString());
    else if (v.isString())
        add(v.toString());
    return out;
}

bool truthy(const QJsonValue &v) { return v.toBool() || v.toString().trimmed().toLower() == "true"; }

QString actorOf(const QString &actor) {
    const QString a = Case::normalizeActor(actor);
    return a.isEmpty() ? QStringLiteral("examiner") : a;
}

// What an error message may quote of a value a target chose: printable and short
QString shown(const QString &s) {
    QString out;
    for (const QChar ch : s.left(200)) out += (ch.unicode() < 0x20 || ch.unicode() == 0x7f) ? QChar('?') : ch;
    return s.size() > 200 ? out + "…" : out;
}

bool isIp(const QString &h) { return !QHostAddress(h).isNull(); }

// The paths of a case that no acquisition reads: its run state (.nebula/: the lock, the case's secret key, the role
// briefs), and a path inside the case that a link leads outside it (one a decoder left in derived/, say), whose file
// would be read from elsewhere and recorded under the link's name. abs: cleaned, absolute, links not resolved.
void refuseCasePath(const QString &caseDir, const QString &abs, const QString &given) {
    const QString root = QDir(caseDir).canonicalPath();
    const QString canon = QFileInfo(abs).canonicalFilePath();
    if (canon.isEmpty() || root.isEmpty()) return;   // nothing there: the caller says so
    const auto under = [](const QString &p, const QString &base) { return p == base || p.startsWith(base + "/"); };
    if ((under(abs, caseDir) || under(abs, root)) && !under(canon, root))
        throw Refused("refused: " + shown(given) + " is inside the case but a link leads it outside (to " + shown(canon) +
                      "): the case does not read through its own links. If that file is evidence, give its own path");
    if (under(canon, root + "/.nebula"))
        throw Refused("refused: " + shown(given) + " is in .nebula/, the case's own run state (lock, keys, role briefs), not evidence");
}

bool hostMatches(const QString &host, const QString &pattern) {
    if (host.isEmpty() || pattern.isEmpty()) return false;
    if (pattern == host) return true;
    const QHostAddress a(host);
    if (pattern.contains('/')) {   // CIDR
        const QPair<QHostAddress, int> net = QHostAddress::parseSubnet(pattern);
        return !a.isNull() && net.first.protocol() == a.protocol() && a.isInSubnet(net);
    }
    // a wildcard covers names, never addresses ("*.0.0.1" is not 10.0.0.1)
    if (pattern.startsWith("*.")) return a.isNull() && host.endsWith(pattern.mid(1)) && host.size() > pattern.size() - 1;
    const QHostAddress p(pattern);
    return !a.isNull() && !p.isNull() && a.isEqual(p, QHostAddress::StrictConversion);
}

// A scope host pattern in its normal form ("" when it is not one): a CIDR range, *.name, or a host as
// normalizedHost() gives it, so a pattern means the same as the hosts it is compared with.
QString hostPattern(const QString &in) {
    const QString p = in.trimmed().toLower();
    if (p.isEmpty()) return {};
    if (p.contains('/')) {
        const QPair<QHostAddress, int> net = QHostAddress::parseSubnet(p);
        return net.second >= 0 ? p : QString();
    }
    if (p.startsWith("*.")) {
        const QString inner = Case::normalizedHost(p.mid(2));
        return inner.isEmpty() || isIp(inner) || inner != p.mid(2) ? QString() : p;
    }
    // an address in its one normal form ("0:0::1" is "::1"; 010.0.0.1 is no pattern), a name exactly as given
    const QString h = Case::normalizedHost(p);
    return isIp(p) || h == p ? h : QString();
}

// A CIDR range inside one of the scope's ranges
bool rangeInScope(const QString &range, const QStringList &patterns) {
    const QPair<QHostAddress, int> net = QHostAddress::parseSubnet(range);
    if (net.second < 0) return false;
    for (const QString &p : patterns) {
        if (!p.contains('/')) continue;
        const QPair<QHostAddress, int> s = QHostAddress::parseSubnet(p);
        if (s.second >= 0 && net.first.protocol() == s.first.protocol() && net.second >= s.second && net.first.isInSubnet(s)) return true;
    }
    return false;
}

// A scope host pattern (normal form) that covers far more than an engagement names: every address or most of them
// (0.0.0.0/0, ::/0, IPv4 wider than /8, IPv6 wider than /16), or a wildcard over a top-level domain (*.com, and
// *.com.br, *.co.uk and the like)
bool broadHost(const QString &p) {
    if (p == "*" || p == "*.*") return true;
    if (p.contains('/')) {
        const QPair<QHostAddress, int> net = QHostAddress::parseSubnet(p);
        if (net.second < 0) return false;
        return net.first.protocol() == QAbstractSocket::IPv4Protocol ? net.second < 8 : net.second < 16;
    }
    if (!p.startsWith("*.")) return false;
    const QStringList labels = p.mid(2).split('.');
    static const QStringList secondLevel{"ac", "co", "com", "edu", "go", "gob", "gov", "gv", "mil", "ne", "net", "nom", "or", "org"};
    return labels.size() == 1 || (labels.size() == 2 && secondLevel.contains(labels[0]));
}

QStringList broadHosts(const QJsonObject &scope) {
    QStringList out;
    for (const QJsonValue &v : scope["targets"].toObject()["hosts"].toArray())
        if (broadHost(v.toString())) out << v.toString();
    return out;
}

// A date (the whole day in this machine's time zone: start or end of it) or a date and time with its offset.
// The result is in UTC.
bool authTime(const QString &s, bool isEnd, QDateTime *out) {
    static const QRegularExpression dateRe("^\\d{4}-\\d{2}-\\d{2}$");
    if (dateRe.match(s).hasMatch()) {
        const QDate d = QDate::fromString(s, Qt::ISODate);
        if (!d.isValid()) return false;
        *out = (isEnd ? d.endOfDay() : d.startOfDay()).toUTC();
        return true;
    }
    static const QRegularExpression dtRe("^(\\d{4}-\\d{2}-\\d{2})[T ](\\d{2}:\\d{2}(?::\\d{2}(?:\\.\\d{1,3})?)?)(Z|[+-]\\d{2}:?\\d{2})$");
    const QRegularExpressionMatch m = dtRe.match(s);
    if (!m.hasMatch()) return false;
    QString offset = m.captured(3);
    if (offset.size() == 5) offset.insert(3, ':');   // +0300 -> +03:00
    const QString iso = m.captured(1) + "T" + m.captured(2) + offset;
    QDateTime t = QDateTime::fromString(iso, Qt::ISODateWithMs);
    if (!t.isValid()) t = QDateTime::fromString(iso, Qt::ISODate);
    if (!t.isValid()) return false;
    *out = t.toUTC();
    return true;
}

// A time that says which instant it is: a date and time with Z or an offset
bool offsetTime(const QString &s, QDateTime *out) {
    static const QRegularExpression dateOnly("^\\d{4}-\\d{2}-\\d{2}$");
    return !dateOnly.match(s).hasMatch() && authTime(s, false, out);
}

// The scope as stored: validated, trimmed, lowercase hosts in their normal form, packages as given
QJsonObject normalizedScope(const QJsonObject &in) {
    const QJsonObject a = in["authorization"].toObject();
    const QJsonObject t = in["targets"].toObject();
    QJsonObject auth{{"authorized_by", a["authorized_by"].toString().trimmed()}, {"reference", a["reference"].toString().trimmed()},
                     {"granted", a["granted"].toString().trimmed()}, {"expires", a["expires"].toString().trimmed()},
                     {"statement", a["statement"].toString().trimmed()}};
    QDateTime from, until;
    for (const char *k : {"granted", "expires"}) {
        const QString v = auth[k].toString();
        const bool isEnd = QLatin1String(k) == QLatin1String("expires");
        if (!v.isEmpty() && !authTime(v, isEnd, isEnd ? &until : &from))
            throw Error(QString("authorization.%1 must be a date (YYYY-MM-DD), a date and time with its offset (2026-12-17T18:00:00Z, "
                                "2026-12-17T15:00:00-03:00) or empty, not '%2'").arg(k, shown(v)));
    }
    // an authorization that ends before it starts is a typo (or one date changed without the other), never in force
    if (from.isValid() && until.isValid() && until < from)
        throw Error("authorization.expires (" + auth["expires"].toString() + ") is before authorization.granted (" + auth["granted"].toString() +
                    "): an authorization cannot end before it starts. Set both in one change (granted=... expires=...), or leave expires "
                    "empty for no end");
    QStringList hosts;
    for (const QString &h : lower(toList(t["hosts"]))) {
        const QString p = hostPattern(h);
        if (p.isEmpty()) throw Error("not a host, *.domain, IP or CIDR: " + shown(h));
        if (!hosts.contains(p)) hosts << p;
    }
    // Android package names are case-sensitive: kept as given, never lowercased (a scope for com.example.app must not
    // cover com.Example.App, another app). Scopes stored lowercase by older versions still match lowercase packages.
    QStringList packages;
    for (const QString &raw : toList(t["packages"])) {
        const QString p = raw.trimmed();
        if (p.isEmpty() || packages.contains(p)) continue;
        if (!packageNameRe().match(p).hasMatch() && !packagePatternRe().match(p).hasMatch())
            throw Error("not an Android package name or prefix: " + shown(p) + " (segments of letters, digits and _ that start with a letter, at "
                        "least two, as in com.example.app; a prefix ends in .*, as in com.example.*; case matters)");
        packages << p;
    }
    QStringList devices;
    for (const QString &d : toList(t["devices"]))
        if (!d.trimmed().isEmpty() && !devices.contains(d.trimmed())) devices << d.trimmed();
    QJsonObject targets{{"hosts", QJsonArray::fromStringList(hosts)}, {"packages", QJsonArray::fromStringList(packages)},
                        {"devices", QJsonArray::fromStringList(devices)},
                        {"lab_devices", t.contains("lab_devices") ? truthy(t["lab_devices"]) : true}};
    return {{"authorization", auth}, {"targets", targets}, {"rules", QJsonArray::fromStringList(textList(in["rules"]))}};
}

QStringList sortedDirs(const QString &path, const QString &prefix) {
    return QDir(path).entryList({prefix + "*"}, QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
}

// The folders of one kind whose names are exactly an id (E-0001) or an id and a kind (D-0001-routes)
QStringList idDirs(const QString &path, const QRegularExpression &re) {
    QStringList out;
    for (const QString &d : QDir(path).entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden, QDir::Name))
        if (re.match(d).hasMatch()) out << d;
    return out;
}

int idNumber(const QString &id) { return id.section('-', 1, 1).toInt(); }

void sortIds(QStringList &ids) {
    std::sort(ids.begin(), ids.end(), [](const QString &a, const QString &b) { return idNumber(a) < idNumber(b); });
}

QJsonObject findById(const QJsonArray &a, const QString &id, int *index) {
    for (int i = 0; i < a.size(); ++i)
        if (a[i].toObject()["id"].toString() == id) {
            if (index) *index = i;
            return a[i].toObject();
        }
    return {};
}

void makeReadOnly(const QString &path) {
    QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::ReadGroup | QFileDevice::ReadOther);
}

void removeTree(const QString &dir) {
    // originals are read-only; QDir::removeRecursively makes files writable where it has to
    if (!dir.isEmpty()) QDir(dir).removeRecursively();
}

// Removes a folder when it goes out of scope, unless released (dir cleared)
struct TreeGuard {
    QString dir;
    ~TreeGuard() { removeTree(dir); }
};

struct Hasher {
    QCryptographicHash s256{QCryptographicHash::Sha256}, s1{QCryptographicHash::Sha1}, m5{QCryptographicHash::Md5};
    qint64 size = 0;
    void add(const QByteArray &d) { s256.addData(d); s1.addData(d); m5.addData(d); size += d.size(); }
    QJsonObject result() const {
        return {{"sha256", QString::fromLatin1(s256.result().toHex())}, {"sha1", QString::fromLatin1(s1.result().toHex())},
                {"md5", QString::fromLatin1(m5.result().toHex())}, {"size", size}};
    }
};

// A symbolic link (or, on Windows, a junction): never followed by the case's own reads
bool isLink(const QFileInfo &fi) { return fi.isSymbolicLink() || fi.isJunction(); }

// A link's target as stored, so a relative link stays relative and a moved case still verifies
QString linkTarget(const QFileInfo &fi) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
    return fi.readSymLink();
#else
    return fi.symLinkTarget();
#endif
}

// The first path below root on the way to rel (rel itself included) that is a link, dangling ones too, relative to
// root; "" when none is. A component that does not exist ends the walk: nothing below it can.
QString linkBelow(const QString &root, const QString &rel) {
    QString cur = root, sofar;
    for (const QString &part : QDir::cleanPath(rel).split('/', Qt::SkipEmptyParts)) {
        cur += "/" + part;
        sofar += (sofar.isEmpty() ? QString() : QStringLiteral("/")) + part;
        const QFileInfo fi(cur);
        if (isLink(fi)) return sofar;
        if (!fi.exists()) break;
    }
    return {};
}

// Why a write to rel (relative to the case root) is refused when l, it or a folder on its way, is a link
Refused linkRefusal(const QString &root, const QString &l, const QString &rel) {
    return Refused("refused: " + shown(l) + " in the case is a link (to " + shown(linkTarget(QFileInfo(root + "/" + l))) +
                   "), and the case never writes through a link" + (l == QDir::cleanPath(rel) ? QString() : " (it is on the way to " + shown(rel) + ")") +
                   ". Nothing was written. Something replaced a file of the case: case.verify shows it; tell the lead");
}

// Refuses a write to rel (relative to the case root) when it, or a folder on its way, is a link: what the case
// writes would land wherever the link leads (a shell startup file, another case)
void refuseLinks(const QString &root, const QString &rel) {
    const QString l = linkBelow(root, rel);
    if (!l.isEmpty()) throw linkRefusal(root, l, rel);
}

// Writes root/rel whole or not at all, and never through a link. The folders from the case root down to it are opened
// one at a time without following a link (Platform::DirHandle; makeFolders: the missing ones are made the same way),
// the bytes go to a new file made exclusively in that folder (so never through a link, a dangling one included),
// synced, then renamed over the name within it. A link that took the name's place after the caller's check is
// replaced, not followed (QSaveFile would write to its target), and a folder on the way swapped for a link after the
// caller's check (refuseLinks) leads nothing out of the case: the write stays in the folder that was opened. readOnly:
// the file is read-only (an evidence record) from the moment it has its name. On Windows the folders on the way are
// held open instead, so none of them can be moved or swapped for a link until the write is done (see DirHandle).
void writeBytes(const QString &root, const QString &rel, const QByteArray &bytes, bool readOnly = false, bool makeFolders = false) {
    const QString clean = QDir::cleanPath(rel);
    const QString name = clean.section('/', -1);
    const QString folder = clean.contains('/') ? clean.section('/', 0, -2) : QString();
    const QString path = root + "/" + clean;
    Platform::DirHandle d;
    if (!d.open(root, folder, makeFolders)) {
        if (d.status() == Platform::DirHandle::Status::Link) throw linkRefusal(root, d.failedAt(), clean);
        if (d.status() == Platform::DirHandle::Status::NotFolder) throw Refused("refused: " + shown(d.failedAt()) + " in the case is not a folder, so " + shown(clean) + " cannot be written");
        throw Error("cannot write " + path + ": " + d.error());
    }
    const QString tmp = "." + name.left(100) + ".nebula-" + QUuid::createUuid().toString(QUuid::Id128).left(16) + ".tmp";
    if (!d.writeNew(tmp, bytes, readOnly)) throw Error("cannot write " + path + ": " + d.error());
    if (!d.rename(tmp, name)) {
        d.remove(tmp);
        throw Error("cannot write " + path + ": " + d.error());
    }
    d.sync();   // the new name itself survives a power loss (a file system that cannot sync a folder still has the file)
}

// Replaces a read-only record: the new one is read-only from the start, and the old one stays as it was if the write fails
void rewriteReadOnly(const QString &root, const QString &rel, const QByteArray &bytes) { writeBytes(root, rel, bytes, true); }

// The id folders the case reads from: a link in evidence/ or derived/ is no folder of this case (verify reports it),
// and what it leads to is not read as evidence or as an artifact (nor is anything in a folder that is itself a link)
QStringList ownIdDirs(const QString &path, const QRegularExpression &re) {
    QStringList out;
    if (isLink(QFileInfo(path))) return out;
    for (const QString &d : idDirs(path, re))
        if (!isLink(QFileInfo(path + "/" + d))) out << d;
    return out;
}

// What an artifact holds: regular files (hashed), links (their target, never followed: a tool's output can hold one
// to any file on this machine, ~/.ssh/id_rsa included) and anything else a tool left (a FIFO, a socket, a device:
// named, never opened, since reading one can block or read a device)
struct Entry {
    enum Kind { File, Link, Special };
    Kind kind = File;
    QString rel;
    QString target;   // links
};

// Everything under dir (relative paths, sorted), excluding the artifact's own records. Folders reached through a link
// are not entered. Iterative, so a deeply nested tree from an untrusted archive cannot exhaust the stack.
QList<Entry> entriesUnder(const QString &dir) {
    QList<Entry> out;
    QStringList pending{QString()};
    while (!pending.isEmpty()) {
        const QString rel = pending.takeLast();
        const QDir d(rel.isEmpty() ? dir : dir + "/" + rel);
        for (const QFileInfo &fi : d.entryInfoList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot)) {
            if (rel.isEmpty() && (fi.fileName() == "derived.json" || fi.fileName() == "MANIFEST.sha256")) continue;
            const QString r = rel.isEmpty() ? fi.fileName() : rel + "/" + fi.fileName();
            if (isLink(fi)) out << Entry{Entry::Link, r, linkTarget(fi)};
            else if (fi.isDir()) pending << r;
            else out << Entry{fi.isFile() ? Entry::File : Entry::Special, r, {}};
        }
    }
    std::sort(out.begin(), out.end(), [](const Entry &a, const Entry &b) { return a.rel < b.rel; });
    return out;
}

// A name in a MANIFEST comment line: a JSON string, so quotes, line breaks and " -> " in names stay unambiguous
QByteArray quotedName(const QString &s) { return QJsonDocument(QJsonArray{s}).toJson(QJsonDocument::Compact).mid(1).chopped(1); }

struct Manifest {
    QByteArray text;
    qint64 bytes = 0;
    int files = 0, links = 0;
};

// MANIFEST.sha256: "<sha256>  <path>" for each regular file, the lines sha256sum -c reads (a name with a line break
// escaped the way sha256sum writes it: a leading backslash, and \\, \n, \r in the name); "# link <path> -> <target>"
// for each link and "# special <path>" for anything else, comment lines sha256sum skips. Links and special files are
// in the manifest, so one added, removed or pointed elsewhere changes it, but nothing is read through them.
Manifest manifestOf(const QString &dir) {
    Manifest m;
    for (const Entry &e : entriesUnder(dir)) {
        if (e.kind == Entry::Link) {
            m.text += "# link " + quotedName(e.rel) + " -> " + quotedName(e.target) + "\n";
            ++m.links;
            continue;
        }
        if (e.kind == Entry::Special) {
            m.text += "# special " + quotedName(e.rel) + "\n";
            continue;
        }
        const QString file = dir + "/" + e.rel;
        QFile f(file);
        if (!f.open(QIODevice::ReadOnly)) throw Error("cannot read " + file);
        QCryptographicHash h(QCryptographicHash::Sha256);
        h.addData(&f);
        // made a link while it was listed: what was hashed may not be this artifact's
        if (isLink(QFileInfo(file))) throw Error(file + " became a link while it was hashed: nothing is read through a link; try again");
        m.bytes += f.size();
        ++m.files;
        if (e.rel.contains('\n') || e.rel.contains('\r')) {
            QString n = e.rel;
            n.replace("\\", "\\\\").replace("\n", "\\n").replace("\r", "\\r");
            m.text += "\\" + h.result().toHex() + "  " + n.toUtf8() + "\n";
        } else {
            m.text += h.result().toHex() + "  " + e.rel.toUtf8() + "\n";
        }
    }
    return m;
}

// Names, sizes and times of an artifact's files and the targets of its links: when they are the same before and
// after, so is the manifest
QString snapshotOf(const QString &dir) {
    QString s;
    for (const Entry &e : entriesUnder(dir)) {
        s += QString::number(e.kind) + '\t' + e.rel + '\t';
        if (e.kind == Entry::File) {
            const QFileInfo fi(dir + "/" + e.rel);
            s += QString::number(fi.size()) + '\t' + QString::number(fi.lastModified().toMSecsSinceEpoch());
        } else {
            s += e.target;
        }
        s += '\n';
    }
    return s;
}

QString contentHash(const QJsonObject &f) {
    QJsonObject c;
    for (const QString &k : kContentFields)
        if (f.contains(k)) c[k] = f[k];
    return sha256Hex(compact(c));
}

class LockGuard {
public:
    explicit LockGuard(const std::function<void()> &unlock) : m_unlock(unlock) {}
    ~LockGuard() { m_unlock(); }
private:
    std::function<void()> m_unlock;
};

// What one of the store's own custody entries says: text that people, agents and targets wrote (titles, notes,
// patches, rules, reasons, commands, sources, file names) with credentials masked the way the dispatcher masks a
// call's parameters, fingerprinted under the case's key so a mask matches the call entries of the same case. The
// fields verify() and the index read back (ids, hashes, sizes, counts) stay exactly as they are. The log is
// append-only: what lands in it in clear cannot be taken out again.
QJsonObject loggable(const Case &c, const QJsonObject &details) {
    static const QStringList exact{"id", "sha256", "size", "record_sha256", "manifest_sha256", "state_sha256", "content_sha256",
                                   "files", "bytes", "links", "acquisition", "content_changed", "recorded_sha256", "found_sha256",
                                   "created", "started_seq", "verified", "kept_sha256", "restored"};
    // the case's key and its register of masked values (a value masked before is masked here too)
    const Case::Redaction redaction(c);
    QJsonObject out;
    for (auto it = details.begin(); it != details.end(); ++it)
        out[it.key()] = exact.contains(it.key()) ? it.value() : Patterns::redactJson(it.value(), it.key());
    return out;
}

// What an agent writes into the case's records (a finding and its review, a task, a timeline entry, the case's title
// and conclusion, an evidence item's description, an artifact's summary and annotations): a credential found in
// evidence (the register's found values) or one in a strict key or token format is masked before it is stored
// (Patterns::redactWritten), and the dispatcher tells the caller which (Patterns::WrittenMasks). The rest stays as the
// agent wrote it, its placeholders included; the custody entry of the call masks more (every rule of redactText).
QJsonValue written(const Case &c, const QJsonValue &v) {
    const Case::Redaction redaction(c);
    return Patterns::redactWrittenJson(v, true);
}
QJsonObject written(const Case &c, const QJsonObject &o) { return written(c, QJsonValue(o)).toObject(); }
QString written(const Case &c, const QString &s) { return written(c, QJsonValue(s)).toString(); }

} // namespace

QString sha256Hex(const QByteArray &data) { return QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex()); }

QString nowUtc() { return QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs); }

QString safeName(const QString &name) {
    QString s = QFileInfo(name).fileName();
    static const QRegularExpression bad("[\\x00-\\x1f/\\\\:*?\"<>|]");
    s.replace(bad, "_");
    // spaces and dots at either end, in any order, until none is left: " .evidence.json" must not become the
    // record's own name, and Windows drops trailing dots and spaces, so the name on disk would not be the recorded one
    const auto strip = [](QString x) {
        for (QString before; before != x;) {
            before = x;
            x = x.trimmed();
            while (x.startsWith('.')) x.remove(0, 1);
            while (x.endsWith('.')) x.chop(1);
        }
        return x;
    };
    // file systems count a name's bytes (255 at most), not its characters: 180 CJK characters are 540 bytes. Cut at
    // 200 UTF-8 bytes, between code points, so a surrogate pair is never split.
    s = strip(s);
    if (s.toUtf8().size() > 200) {
        int bytes = 0, end = 0;
        for (int i = 0; i < s.size();) {
            const int len = s.at(i).isHighSurrogate() && i + 1 < s.size() && s.at(i + 1).isLowSurrogate() ? 2 : 1;
            const int add = int(s.mid(i, len).toUtf8().size());
            if (bytes + add > 200) break;
            bytes += add;
            i += len;
            end = i;
        }
        s = strip(s.left(end));
    }
    return s.isEmpty() ? "file" : s;
}

QJsonObject hashFile(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) throw Error("cannot read " + path + ": " + f.errorString());
    Hasher h;
    while (!f.atEnd()) h.add(f.read(1 << 20));
    return h.result();
}

// ---------------------------------------------------------------------------------------------------------------

Case::Case(const QString &dir) : m_dir(QDir::cleanPath(QDir(dir).absolutePath())) {}

QString Case::path(const QString &rel) const { return m_dir + "/" + rel; }

QString Case::id() const { return info()["id"].toString(); }

int Case::format() const {
    if (m_format == 0) m_format = std::max(1, info()["format"].toInt(1));
    return m_format;
}

QString Case::normalizeActor(const QString &actor) { return actor.trimmed().toLower(); }

namespace {
bool isCaseRoot(const QString &dir) { return QFileInfo(dir + "/case.json").isFile() && QFileInfo(dir + "/custody.log").isFile(); }

// The case whose own folders (evidence/, derived/, notes/, reports/, .nebula/) hold dir, at any depth, or ""
QString ownerOf(const QString &dir) {
    QDir d(dir);
    QString below;   // the name of the folder under d on the way to dir
    for (int i = 0; i < 256; ++i) {
        if (kContentDirs.contains(below) && isCaseRoot(d.absolutePath())) return d.absolutePath();
        below = d.dirName();
        if (!d.cdUp()) break;
    }
    return {};
}
} // namespace

QString Case::locate(const QString &start) {
    QDir d(QDir::cleanPath(QDir(start.isEmpty() ? QDir::currentPath() : start).absolutePath()));
    // the innermost case on the way up, unless it lies in another case's own folders: cases never nest, so such a
    // case.json was put there (an archive unpacked into derived/, a target's files) and the case around it is the one
    for (int i = 0; i < 256; ++i) {
        const QString here = d.absolutePath();
        if (isCaseRoot(here) && ownerOf(here).isEmpty()) return here;
        if (!d.cdUp()) break;
    }
    return {};
}

std::shared_ptr<Case> Case::open(const QString &dir) {
    const QString abs = QDir::cleanPath(QDir(dir).absolutePath());
    // exactly the folder named: a case planted in a folder above it must never take its place
    if (!isCaseRoot(abs))
        throw Error("no case in " + abs + ": a case directory holds case.json and custody.log (case=DIR names that directory itself, not a "
                    "folder inside it; create one with case.create)");
    const QString owner = ownerOf(abs);
    if (!owner.isEmpty())
        throw Refused("refused: " + abs + " lies inside the folders of the case in " + owner + ": what is there is that case's content (a "
                      "target's files, an unpacked archive), never a case of its own");
    std::shared_ptr<Case> c(new Case(abs));
    const int format = c->info()["format"].toInt();
    if (format > kFormat) throw Error(QString("the case in %1 has format %2; this nebula reads up to %3").arg(abs).arg(format).arg(kFormat));
    return c;
}

std::shared_ptr<Case> Case::create(const QString &dir, const QJsonObject &infoIn, const QJsonObject &scopeIn, const QString &actorIn) {
    const QString abs = QDir::cleanPath(QDir(dir).absolutePath());
    QDir d(abs);
    if (d.exists() && !d.isEmpty(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden)) throw Error("not empty: " + abs + " (a case needs a new or empty directory)");
    // cases never nest: one inside another would take over the paths and the evidence of the outer one
    if (!Case::locate(QFileInfo(abs).absolutePath()).isEmpty()) throw Refused("refused: cannot create a case inside another case: " + abs);
    if (infoIn["title"].toString().trimmed().isEmpty()) throw Error("a case needs a title");
    const QJsonObject scope = normalizedScope(scopeIn);   // a scope that would be refused fails before anything is made
    const QStringList broad = broadHosts(scope);
    if (!broad.isEmpty() && !truthy(scopeIn["broad"]))
        throw Refused("refused: " + broad.join(", ") + " covers far more than an engagement usually names (most addresses, or a whole "
                      "top-level domain): a scope that broad is set only on purpose (broad=true), and is recorded as broad");
    const QString actor = actorOf(actorIn);
    const bool existed = d.exists();
    static const char *const subs[] = {"evidence", "derived", "notes", "reports", ".nebula"};
    for (const char *sub : subs) {
        // a folder already there as a link (another create racing this one, a planted link) would take the case elsewhere
        if (isLink(QFileInfo(abs + "/" + sub))) throw Refused(QString("refused: %1/%2 is a link: a case is made in a folder of its own").arg(abs, sub));
        if (!QDir().mkpath(abs + "/" + sub)) throw Error("cannot create " + abs + "/" + sub);
    }

    std::shared_ptr<Case> c(new Case(abs));
    c->m_format = kFormat;
    const QDateTime now = QDateTime::currentDateTimeUtc();
    const QString caseId = "CASE-" + now.toString("yyyyMMdd") + "-" + sha256Hex((abs + nowUtc()).toUtf8()).left(6).toUpper();
    QJsonObject info{{"format", kFormat}, {"id", caseId}, {"title", infoIn["title"].toString().trimmed()},
                     {"examiner", infoIn["examiner"].toString(actor)}, {"purpose", infoIn["purpose"].toString()},
                     {"methodology", QJsonArray::fromStringList(toList(infoIn["methodology"]))},
                     {"status", "open"}, {"created", now.toString(Qt::ISODateWithMs)}, {"created_by", actor},
                     {"nebula_version", NEBULA_VERSION},
                     {"host", QJsonObject{{"hostname", QSysInfo::machineHostName()}, {"os", QSysInfo::prettyProductName()},
                                          {"kernel", QSysInfo::kernelVersion()}, {"user", qEnvironmentVariable("USER", qEnvironmentVariable("USERNAME"))}}}};
    bool made = false;
    try {
        c->locked([&] {
            // the emptiness check ran before the lock: another create of the same folder may have won since
            QFile log(c->path("custody.log"));
            if (QFileInfo::exists(c->path("case.json")) || !log.open(QIODevice::WriteOnly | QIODevice::NewOnly))
                throw Error("a case already exists in " + abs + " (made by another call at the same time)");
            log.close();
            made = true;
            // what the lead wrote (made under the case's key, the key file is made here too)
            for (const char *k : {"title", "purpose"}) info[k] = written(*c, info[k]);
            QJsonObject states;
            const auto put = [&](const QString &rel, const QJsonObject &o) {
                const QByteArray bytes = indented(o);
                refuseLinks(abs, rel);
                writeBytes(abs, rel, bytes);
                states[rel] = sha256Hex(bytes);
            };
            put("case.json", info);
            put("findings.json", {{"findings", QJsonArray()}});
            put("tasks.json", {{"tasks", QJsonArray()}});
            put("timeline.json", {{"events", QJsonArray()}});
            c->logUnlocked(actor, "case.created", loggable(*c, {{"case", info}, {"state_sha256", states}}));
            c->setScopeUnlocked(scope, actor, true);
        });
    } catch (...) {
        if (made) {
            // a half-made case would block the next attempt and pass for a case: take back what this call made
            for (const QString &f : kStateFiles) QFile::remove(c->path(f));
            QFile::remove(c->path("custody.log"));
            QFile::remove(c->path(".nebula/secret.key"));   // made for the first entry's masks
            for (const char *sub : subs) QDir().rmdir(abs + "/" + sub);
            if (!existed) QDir().rmdir(abs);
        }
        throw;
    }
    return c;
}

QJsonObject Case::readJson(const QString &rel) const {
    // never through a link: a file of the case that became one is read as missing (case.verify reports it)
    if (!linkBelow(m_dir, rel).isEmpty()) return {};
    QFile f(path(rel));
    if (!f.open(QIODevice::ReadOnly)) return {};
    return QJsonDocument::fromJson(f.readAll()).object();
}

void Case::writeJson(const QString &rel, const QJsonObject &o) const {
    refuseLinks(m_dir, rel);
    writeBytes(m_dir, rel, indented(o));
}

QString Case::linkOnPath(const QString &rel) const { return linkBelow(m_dir, rel); }

void Case::writeOwnFile(const QString &rel, const QByteArray &bytes) const {
    refuseLinks(m_dir, rel);
    // the folders on the way are made and opened one at a time without following a link (writeBytes), so one made or
    // swapped for a link by someone else in between leads nothing out of the case
    writeBytes(m_dir, rel, bytes, false, true);
}

namespace {
// What a state file must hold to match the custody log, or "" when it does: the SHA-256 its last entry recorded, or
// (older cases, scope.json only) the scope the last scope.set wrote
QString stateMismatch(const QString &rel, const QByteArray &bytes, bool exists, const QHash<QString, QString> &recorded, bool hasScope,
                      const QJsonObject &scopeAfter) {
    const QString h = recorded.value(rel);
    if (!h.isEmpty()) return exists && sha256Hex(bytes) == h ? QString() : h;
    if (rel == "scope.json" && hasScope && QJsonDocument::fromJson(bytes).object() != scopeAfter) return "the scope of the last scope.set";
    return {};
}
} // namespace

QJsonObject Case::commitState(const QString &rel, const QJsonObject &doc, const QString &actor, const QString &action, QJsonObject details) {
    // a closed record changes only by being reopened
    if (!(rel == "case.json" && doc["status"].toString() == "open")) refuseWhenClosed(action);
    refuseLinks(m_dir, rel);
    bool existed = false;
    const QByteArray before = readAll(path(rel), &existed);
    // a file changed outside nebula is never carried forward by the next change, which would record the edit as if it
    // had been made through nebula: the mismatch is recorded and the change refused until the lead decides
    {
        const Index idx = index();
        const QString recorded = stateMismatch(rel, before, existed, idx.state, idx.hasScope, idx.scopeAfter);
        if (!recorded.isEmpty()) {
            const QString found = existed ? sha256Hex(before) : QStringLiteral("missing");
            logUnlocked(actor, "state.mismatch", {{"file", rel}, {"recorded_sha256", recorded}, {"found_sha256", found}, {"refused", action}});
            throw Refused("refused: " + rel + " changed outside nebula (its SHA-256 is " + found + ", the custody log recorded " + recorded +
                          "), so nothing is written over it: the change would take the edit into the record. Recorded as state.mismatch; "
                          "ask the lead or the examiner to look at it (case.verify shows it; case.adopt_state is theirs)");
        }
    }
    const QByteArray bytes = indented(doc);
    writeBytes(m_dir, rel, bytes);
    // the file keeps what was written; its entry has credentials masked, and the hash is of the file
    details = loggable(*this, details);
    details["state_sha256"] = QJsonObject{{rel, sha256Hex(bytes)}};
    try {
        return logUnlocked(actor, action, details);
    } catch (...) {
        try {
            if (existed) writeBytes(m_dir, rel, before);
            else QFile::remove(path(rel));
        } catch (const Error &) {
            // the file stays changed without its custody line; verify() reports the mismatch
        }
        throw;
    }
}

void Case::locked(const std::function<void()> &fn) const { lockAndRun(fn, false); }

void Case::lockAndRun(const std::function<void()> &fn, bool patient) const {
    if (m_lockDepth == 0) {
        // the lock (and everything in .nebula/) is the case's own: never taken through a link to somewhere else
        refuseLinks(m_dir, ".nebula/lock");
        QDir().mkpath(path(".nebula"));
        auto lock = std::make_shared<QLockFile>(path(".nebula/lock"));
        lock->setStaleLockTime(60000);
        QElapsedTimer waited;
        waited.start();
        while (!lock->tryLock(20000)) {
            qint64 pid = 0;
            QString host, app;
            lock->getLockInfo(&pid, &host, &app);
            if (lock->error() != QLockFile::LockFailedError)
                throw Error("cannot take the case lock " + path(".nebula/lock") + " (permissions?)");
            if (!patient) throw Error(QString("the case is busy: locked by %1 (pid %2) for more than 20 s").arg(app).arg(pid));
            // what is waiting to be recorded already happened: giving up would lose it
            std::fprintf(stderr, "nebula fx: waiting for the case lock, held by %s (pid %lld), to record a step (%lld s so far)\n",
                         qPrintable(app), static_cast<long long>(pid), static_cast<long long>(waited.elapsed() / 1000));
        }
        m_lock = lock;
    }
    ++m_lockDepth;
    LockGuard g([this] {
        if (--m_lockDepth == 0) {
            m_lock->unlock();
            m_lock.reset();
        }
    });
    fn();
}

QString Case::nextId(const QString &prefix, int width, const QStringList &taken) const {
    int max = 0;
    static const QRegularExpression num("^[A-Z]+-(\\d+)");
    for (const QString &t : taken) {
        const auto m = num.match(t);
        if (m.hasMatch()) max = std::max(max, m.captured(1).toInt());
    }
    return prefix + QString::number(max + 1).rightJustified(width, '0');
}

// --- info and scope ---------------------------------------------------------------------------------------------

QJsonObject Case::info() const { return readJson("case.json"); }

void Case::updateInfo(const QJsonObject &patchIn, const QString &actor, const QString &reason) {
    static const QStringList allowed{"title", "purpose", "status", "examiner", "methodology", "conclusion"};
    const QJsonObject patch = written(*this, patchIn);
    locked([&] {
        QJsonObject i = info();
        QJsonObject changed;
        for (auto it = patch.begin(); it != patch.end(); ++it) {
            if (!allowed.contains(it.key())) throw Error("case.json: cannot change " + it.key() + " (allowed: " + allowed.join(", ") + ")");
            if (it.key() == "status" && it.value().toString() != "open" && it.value().toString() != "closed") throw Error("status is open or closed");
            changed[it.key()] = QJsonObject{{"from", i[it.key()]}, {"to", it.value()}};
            i[it.key()] = it.value();
        }
        if (!reason.trimmed().isEmpty()) changed["reason"] = reason.trimmed();
        // A case closes with nothing left running or unsealed: a capture or session sealed after the close would change
        // the record that was handed over, and its custody log would no longer end at the closing entry
        if (changed["status"].toObject()["to"].toString() == "closed" && changed["status"].toObject()["from"].toString() != "closed") {
            QStringList open;
            for (const QJsonValue &v : derived()) {
                const QJsonObject d = v.toObject();
                if (d["status"].toString("open") == "open") open << d["id"].toString() + " (" + d["kind"].toString() + ")";
            }
            if (!open.isEmpty())
                throw Refused("refused: the case cannot be closed while " + QString::number(open.size()) + " derived artifact(s) are still open: " +
                              open.mid(0, 10).join(", ") + (open.size() > 10 ? ", ..." : "") + ". A capture or session that still runs is "
                              "stopped first (proxy.stop, frida.stop, emulator.stop, native.lldb_stop, closing the browser), other work is "
                              "sealed (derived.seal), or failed with why (derived.fail). Then close the case");
        }
        commitState("case.json", i, actor, "case.updated", changed);
    });
}

QJsonObject Case::scope() const {
    // A scope.json changed outside nebula is never read as the scope: callers that change the scope from what this
    // returns (an older case.scope) would otherwise record the edit as if it had been asked for
    if (!scopeProblem().isEmpty()) {
        const Index idx = index();
        if (idx.hasScope) return idx.scopeAfter;
    }
    return readJson("scope.json");
}

void Case::setScope(const QJsonObject &in, const QString &actor) {
    const QJsonObject s = normalizedScope(in);
    locked([&] { setScopeUnlocked(s, actor, truthy(in["broad"])); });
}

void Case::setScopeUnlocked(const QJsonObject &in, const QString &actor, bool broad) {
    const QJsonObject s = normalizedScope(in);
    const QJsonObject before = scope();
    // a pattern that covers most addresses or a whole top-level domain is never added by accident; one the scope held
    // already needs no second word
    QStringList added;
    const QStringList had = toList(before["targets"].toObject()["hosts"]);
    for (const QString &h : broadHosts(s))
        if (!had.contains(h)) added << h;
    if (!added.isEmpty() && !broad)
        throw Refused("refused: " + added.join(", ") + " covers far more than an engagement usually names (most addresses, or a whole "
                      "top-level domain): a scope that broad is set only on purpose (broad=true), and is recorded as broad");
    QJsonObject details{{"before", before}, {"after", s}};
    if (!broadHosts(s).isEmpty()) details["broad_hosts"] = QJsonArray::fromStringList(broadHosts(s));
    commitState("scope.json", s, actor, "scope.set", details);
}

void Case::patchScope(const QJsonObject &patch, const QString &actorIn, bool approved) {
    static const QStringList auth{"authorized_by", "reference", "granted", "expires", "statement"};
    static const QStringList keys = QStringList{"add_hosts", "remove_hosts", "add_packages", "remove_packages", "add_devices", "remove_devices",
                                                "hosts", "packages", "devices", "lab_devices", "rules", "add_rules", "broad"} + auth;
    for (auto it = patch.begin(); it != patch.end(); ++it)
        if (it.key() != "case" && !keys.contains(it.key())) throw Error("case.scope: no field " + it.key() + " (fields: " + keys.join(", ") + ")");
    // what the work may reach is decided by the people who answer for it: the lead, and for the authorization itself
    // (who allowed it, its reference, dates and words) the examiner, or the lead with the examiner's approval. A
    // refusal names nobody's command: an agent that needs more asks the lead.
    const QString actor = actorOf(actorIn);
    if (actor != "lead" && actor != "examiner")
        throw Refused("refused: the scope is the lead's to change (this call is from " + actor + "). If the work needs more than the scope "
                      "holds, ask the lead to check the authorization");
    bool authChange = false;
    for (const QString &k : auth) authChange |= patch.contains(k);
    const bool mayAuthorize = actor == "examiner" || (actor == "lead" && approved);
    if (authChange && !mayAuthorize)
        throw Refused("refused: the authorization (who allowed the work, its reference, its dates and its words) is recorded by the examiner, "
                      "or by the lead with the examiner's approval: ask the examiner to check the authorization");
    locked([&] {
        // scope() is the file only while it matches the custody log, else the scope the log recorded: an edit made
        // outside nebula is not carried forward. Not the log's copy every time: its free text has credentials masked,
        // and a change to the hosts must not rewrite the rules.
        QJsonObject s = scope();
        QJsonObject a = s["authorization"].toObject();
        for (const QString &k : auth)
            if (patch.contains(k)) a[k] = patch[k].toString();
        QJsonObject t = s["targets"].toObject();
        const auto apply = [&](const QString &key, const std::function<QString(const QString &)> &norm) {
            QStringList l;
            for (const QString &x : toList(patch.contains(key) ? patch[key] : t[key])) l << norm(x);
            for (const QString &x : toList(patch["add_" + key]))
                if (!l.contains(norm(x))) l << norm(x);
            for (const QString &x : toList(patch["remove_" + key])) l.removeAll(norm(x));
            l.removeAll(QString());
            t[key] = QJsonArray::fromStringList(l);
        };
        // an added host that is not a valid pattern stays as given, so setScope names it in its error
        apply("hosts", [](const QString &x) { const QString p = hostPattern(x); return p.isEmpty() ? x.trimmed().toLower() : p; });
        apply("packages", [](const QString &x) { return x.trimmed(); });   // case-sensitive: removed exactly as stored
        apply("devices", [](const QString &x) { return x.trimmed(); });
        if (patch.contains("lab_devices")) t["lab_devices"] = truthy(patch["lab_devices"]);
        // rules are free text: a string is one rule, whatever commas it holds
        const QStringList had = toList(s["rules"]);
        QStringList rules = patch.contains("rules") ? textList(patch["rules"]) : had;
        rules << textList(patch["add_rules"]);
        // a rule that lets the team use credentials found in evidence widens what the work may do as much as the
        // authorization's own words: it is set the same way
        if (!mayAuthorize && std::any_of(rules.begin(), rules.end(), isFoundCredentialsRule) &&
            std::none_of(had.begin(), had.end(), isFoundCredentialsRule))
            throw Refused("refused: a rule that lets the team use credentials found in evidence (\"" + kFoundCredentialsRule +
                          " ...\") is part of the authorization: the examiner records it, or the lead with the examiner's approval. "
                          "Ask the examiner");
        // so is one that lets the team request leads: under an observation-only authorization, probing is the examiner's call
        if (!mayAuthorize && std::any_of(rules.begin(), rules.end(), isLeadsRule) && std::none_of(had.begin(), had.end(), isLeadsRule))
            throw Refused("refused: a rule that lets the team request leads (\"" + kLeadsRule +
                          " ...\", addresses the client was not seen requesting) is part of the authorization: the examiner records it, or "
                          "the lead with the examiner's approval. Ask the examiner, naming the leads and why they matter");
        s["authorization"] = a;
        s["targets"] = t;
        s["rules"] = QJsonArray::fromStringList(rules);
        setScopeUnlocked(s, actor, truthy(patch["broad"]));
    });
}

Case::Index Case::index() const {
    const QFileInfo fi(path("custody.log"));
    const qint64 size = fi.exists() ? fi.size() : -1;
    const QDateTime modified = fi.lastModified();
    if (m_index && m_index->size == size && m_index->modified == modified) return *m_index;
    auto idx = std::make_shared<Index>();
    qint64 from = 0;
    // the log only grows: read what was appended since
    if (m_index && m_index->size > 0 && size > m_index->size) {
        *idx = *m_index;
        from = m_index->size;
    }
    QFile f(path("custody.log"));
    if (f.open(QIODevice::ReadOnly) && f.seek(from)) {
        for (const QByteArray &line : f.read(std::max<qint64>(0, size - from)).split('\n')) {
            // only the entries that can matter are parsed
            if (!line.contains("\"state_sha256\"") && !line.contains("\"scope.set\"") && !line.contains("\"record_sha256\"") &&
                !line.contains("\"derived.annotated\""))
                continue;
            const QJsonObject e = QJsonDocument::fromJson(line).object();
            const QJsonObject d = e["details"].toObject();
            const QString action = e["action"].toString();
            const QJsonObject st = d["state_sha256"].toObject();
            for (auto it = st.begin(); it != st.end(); ++it) idx->state[it.key()] = it.value().toString();
            if (action == "scope.set") {
                idx->scopeAfter = d["after"].toObject();
                idx->hasScope = true;
            } else if (action == "evidence.acquired" || action == "evidence.duplicate") {
                if (d.contains("record_sha256")) idx->records[d["id"].toString()] = d["record_sha256"].toString();
            } else if (action == "derived.begun") {
                idx->begun[d["id"].toString()] = d;
            } else if (action == "derived.sealed") {
                idx->sealed[d["id"].toString()] = {d["record_sha256"].toString(), d["manifest_sha256"].toString()};
            } else if (action == "derived.annotated") {
                QJsonArray &a = idx->annotations[d["id"].toString()];
                a << QJsonObject{{"type", d["type"]}, {"text", d["text"]}, {"by", e["actor"]}, {"time", e["time"]}, {"seq", e["seq"]}};
            }
        }
    }
    idx->size = size;
    idx->modified = modified;
    m_index = idx;
    return *m_index;
}

QString Case::scopeProblem() const {
    if (!linkBelow(m_dir, "scope.json").isEmpty()) return "scope.json is a link, which is not followed: the case has no scope to check targets against";
    bool ok = false;
    const QByteArray bytes = readAll(path("scope.json"), &ok);
    if (!ok) return "scope.json is missing: the case has no scope to check targets against";
    const Index idx = index();
    const QString recorded = idx.state.value("scope.json");
    const QString fix = " (changed outside nebula): ask the lead or the examiner to look at it (case.verify shows it)";
    if (!recorded.isEmpty()) return sha256Hex(bytes) == recorded ? QString() : "scope.json does not match the custody log" + fix;
    // cases made before state hashes: the scope the last scope.set wrote
    if (!idx.hasScope) return "the custody log records no scope (scope.set)";
    return QJsonDocument::fromJson(bytes).object() == idx.scopeAfter ? QString() : "scope.json does not match the custody log" + fix;
}

QString Case::authorizationProblem() const {
    const QString sp = scopeProblem();
    if (!sp.isEmpty()) return sp;
    const QJsonObject a = scope()["authorization"].toObject();
    if (a["authorized_by"].toString().isEmpty()) return "no authorization recorded: set authorization.authorized_by (who allowed the work)";
    if (a["reference"].toString().isEmpty()) return "no authorization reference: set authorization.reference (contract, ticket, written permission)";
    const QDateTime now = QDateTime::currentDateTimeUtc();
    const QString granted = a["granted"].toString().trimmed();
    if (!granted.isEmpty()) {
        QDateTime from;
        if (!authTime(granted, false, &from)) return "authorization.granted is not a date or a date and time with its offset: '" + shown(granted) + "'";
        if (now < from) return "the authorization starts on " + granted + " (not in force yet)";
    }
    const QString exp = a["expires"].toString().trimmed();
    if (!exp.isEmpty()) {
        QDateTime until;
        if (!authTime(exp, true, &until)) return "authorization.expires is not a date or a date and time with its offset: '" + shown(exp) + "'";
        if (now > until) return "the authorization expired on " + exp;
    }
    if (info()["status"].toString() == "closed") return "the case is closed";
    return {};
}

namespace {
// WHATWG parsers drop tabs and line breaks anywhere, trim spaces and control characters at the ends and read '\'
// as '/'; curl and QUrl do not. Any of them makes a host ambiguous, wherever it is.
bool ambiguousChars(const QString &s) {
    for (const QChar ch : s) {
        const char16_t u = ch.unicode();
        if (u <= 0x20 || u == 0x7f || (u >= 0x80 && u <= 0x9f) || ch.isSpace() || u == '\\' || ch.category() == QChar::Other_Format) return true;
    }
    return false;
}
} // namespace

QString Case::normalizedHost(const QString &s) {
    if (s.isEmpty() || ambiguousChars(s)) return {};
    static const QRegularExpression schemeRe("^[A-Za-z][A-Za-z0-9+.-]*://");
    const QRegularExpressionMatch sm = schemeRe.match(s);
    const bool hasScheme = sm.hasMatch();
    const qsizetype start = hasScheme ? sm.capturedLength() : 0;
    qsizetype end = s.size();
    for (qsizetype i = start; i < s.size(); ++i)
        if (s[i] == '/' || s[i] == '?' || s[i] == '#') {
            end = i;
            break;
        }
    // "evil.invalid?.example.com": after a bare host, some read '?' and '#' as part of the host, curl as its end
    if (!hasScheme && end < s.size() && s[end] != '/') return {};
    const QString authority = s.mid(start, end - start);
    // no user info, no percent-encoding, no non-ASCII: one reading only
    static const QRegularExpression authRe("^(?:([A-Za-z0-9._-]+)|\\[([0-9A-Fa-f:.]+)\\])(?::(\\d{1,5}))?$");
    const QRegularExpressionMatch am = authRe.match(authority);
    if (!am.hasMatch()) {
        // a bare IPv6 address, alone
        if (hasScheme || end != s.size()) return {};
        const QHostAddress a(authority);
        if (a.isNull() || a.protocol() != QAbstractSocket::IPv6Protocol || !a.scopeId().isEmpty() || authority.contains('%')) return {};
        return a.toString().toLower();
    }
    if (!am.captured(3).isEmpty()) {
        const int port = am.captured(3).toInt();
        if (port < 1 || port > 65535) return {};
    }
    QString host;
    bool v6 = false;
    if (!am.captured(2).isEmpty()) {
        const QHostAddress a(am.captured(2));
        if (a.isNull() || a.protocol() != QAbstractSocket::IPv6Protocol) return {};
        host = a.toString().toLower();
        v6 = true;
    } else {
        host = am.captured(1).toLower();
        const QStringList labels = host.split('.');
        for (const QString &l : labels)
            if (l.isEmpty()) return {};   // ".x", "x..y", "x."
        // a name whose last label is a number is IPv4 to WHATWG and to inet_aton (0x7f.1, 2130706433, 010.0.0.1):
        // only dotted decimal means the same address to every tool
        static const QRegularExpression numeric("^(?:\\d+|0x[0-9a-f]*)$");
        static const QRegularExpression quad("^(?:(?:25[0-5]|2[0-4]\\d|1\\d\\d|[1-9]?\\d)\\.){3}(?:25[0-5]|2[0-4]\\d|1\\d\\d|[1-9]?\\d)$");
        if (numeric.match(labels.last()).hasMatch() && !quad.match(host).hasMatch()) return {};
    }
    // and QUrl must read the same host from the whole input
    const QUrl url(hasScheme ? s : "http://" + s, QUrl::StrictMode);
    if (!url.isValid() || !url.userInfo().isEmpty()) return {};
    const QString qhost = url.host(QUrl::FullyEncoded).toLower();
    if (v6 ? QHostAddress(qhost) != QHostAddress(host) : qhost != host) return {};
    return host;
}

bool Case::hostInScope(const QString &hostOrUrl) const {
    if (ambiguousChars(hostOrUrl) || !scopeProblem().isEmpty()) return false;
    const QStringList patterns = lower(toList(scope()["targets"].toObject()["hosts"]));
    const QString raw = hostOrUrl.toLower();
    // a scope pattern named as itself (proxy.start hosts=*.example.com, 10.0.0.0/24), or a range inside a range
    const QString asPattern = hostPattern(raw);
    if (!asPattern.isEmpty() && patterns.contains(asPattern)) return true;
    if (asPattern.contains('/')) return rangeInScope(asPattern, patterns);
    if (raw.startsWith("*.")) {
        // a wildcard inside a wildcard of the scope: every name it covers is covered
        const QString inner = hostPattern(raw).mid(2);
        if (inner.isEmpty()) return false;
        for (const QString &p : patterns)
            if (p.startsWith("*.") && (inner == p.mid(2) || inner.endsWith(p.mid(1)))) return true;
        return false;
    }
    const QString h = normalizedHost(hostOrUrl);
    for (const QString &p : patterns)
        if (hostMatches(h, p)) return true;
    return false;
}

bool Case::packageInScope(const QString &package) const {
    // exactly as given: com.Example.app is another app than com.example.app, and " com.example.app" or
    // "com.example.x;y" is no app at all (a prefix entry would otherwise cover it)
    if (!packageNameRe().match(package).hasMatch() || !scopeProblem().isEmpty()) return false;
    for (const QString &s : toList(scope()["targets"].toObject()["packages"])) {
        if (s == package) return true;
        if (s.endsWith(".*") && package.startsWith(s.chopped(1))) return true;
    }
    return false;
}

bool Case::deviceInScope(const QString &serial) const {
    if (!scopeProblem().isEmpty()) return false;
    const QJsonObject t = scope()["targets"].toObject();
    if (toList(t["devices"]).contains(serial)) return true;
    // a local emulator's serial is emulator-<console port>, nothing else: "emulator-lab.example:5555" is a device
    // reached over the network (adb connect), not a lab emulator
    static const QRegularExpression emulatorRe("^emulator-\\d+$");
    return t["lab_devices"].toBool(true) && emulatorRe.match(serial).hasMatch();
}

QString Case::requireHost(const QString &hostOrUrl) const {
    const QString problem = scopeProblem();
    if (!problem.isEmpty()) throw Refused("refused: " + problem);
    const QString h = normalizedHost(hostOrUrl);
    if (hostInScope(hostOrUrl)) return h.isEmpty() ? hostPattern(hostOrUrl) : h;
    if (h.isEmpty())
        throw Refused("out of scope: '" + shown(hostOrUrl.trimmed()) + "' is not a host or URL that every tool reads the same way (no user info, "
                    "backslashes, spaces, percent-encoded or non-ASCII hosts, odd IPv4 forms or a '?' right after a bare host). Give the plain "
                    "host or an http(s) URL; write internationalized names in their xn-- form");
    throw Refused("out of scope: " + h + " is not among the case's authorized hosts. If the work needs it, ask the lead to check the authorization");
}

QUrl Case::requireUrl(const QString &urlIn) const {
    const QString s = urlIn.trimmed();
    static const QRegularExpression httpRe("^https?://", QRegularExpression::CaseInsensitiveOption);
    if (!httpRe.match(s).hasMatch()) throw Refused("not an http:// or https:// URL: '" + shown(s) + "' (other schemes are refused)");
    const QString host = requireHost(s);   // ambiguous input and hosts outside the scope throw here
    QUrl u(s, QUrl::StrictMode);
    if (!u.isValid() || host.isEmpty()) throw Error("not a valid URL: '" + shown(s) + "'");
    u.setScheme(u.scheme().toLower());
    u.setUserInfo(QString());
    u.setFragment(QString());
    u.setHost(host);
    return u;
}

void Case::requirePackage(const QString &package) const {
    const QString problem = scopeProblem();
    if (!problem.isEmpty()) throw Refused("refused: " + problem);
    if (!packageNameRe().match(package).hasMatch())
        throw Refused("out of scope: '" + shown(package) + "' is not an Android package name (segments of letters, digits and _ that start "
                      "with a letter, at least two, as in com.example.app; case matters)");
    if (!packageInScope(package))
        throw Refused("out of scope: the app " + package + " is not among the case's authorized packages. If the work needs it, ask the lead to check the authorization");
}

void Case::requireDevice(const QString &serial) const {
    const QString problem = scopeProblem();
    if (!problem.isEmpty()) throw Refused("refused: " + problem);
    if (!deviceInScope(serial))
        throw Refused("out of scope: device " + shown(serial) + " is not one of the case's devices (only listed devices, and local emulators named "
                      "emulator-<port> while lab devices are allowed). If it is an examiner-controlled device the work needs, ask the lead to check "
                      "the authorization");
}

// --- evidence ---------------------------------------------------------------------------------------------------

QString Case::recordPath(const QString &eid) const {
    const QString dir = path("evidence/" + eid);
    if (format() >= 2 || QFileInfo::exists(dir + "/" + kRecord)) return dir + "/" + kRecord;
    return dir + "/" + kLegacyRecord;
}

QJsonObject Case::storeEvidence(const std::function<QString(const QString &)> &write, const QString &fileName, const QJsonObject &metaIn, const QString &actorIn) {
    const QString actor = actorOf(actorIn);
    QJsonObject meta = metaIn;
    for (const char *k : {"description", "notes"})
        if (meta.contains(k)) meta[k] = written(*this, meta[k]);
    const QString name = safeName(fileName);
    refuseWhenClosed("an acquisition");
    // evidence/ that became a link would take the original (and every later one) out of the case
    refuseLinks(m_dir, "evidence");
    // the copy and its hashes, the slow part, happen before the lock, in a staging folder on the case's own file
    // system so the finished acquisition moves into place with a rename
    const QString staging = path("evidence/.staging-" + QUuid::createUuid().toString(QUuid::WithoutBraces));
    if (!QDir().mkpath(staging)) throw Error("cannot create " + staging);
    TreeGuard cleanup{staging};
    const QString file = staging + "/" + name;
    const QString sourceSha = write(file);
    const QJsonObject h = hashFile(file);   // read back what was written
    if (!sourceSha.isEmpty() && sourceSha != h["sha256"].toString())
        throw Error("the copy of " + fileName + " does not match its source (source sha256 " + sourceSha + ", copy " + h["sha256"].toString() + ")");
    QJsonObject rec;
    // the bytes are already here: wait for the lock rather than lose them
    lockAndRun([&] {
        for (const QJsonValue &v : evidence()) {
            const QJsonObject e = v.toObject();
            if (e["sha256"].toString() != h["sha256"].toString()) continue;
            // the same bytes are already evidence: one original, and the record says it was acquired again
            const QString eid = e["id"].toString();
            const QString rp = recordPath(eid);
            refuseLinks(m_dir, QDir(m_dir).relativeFilePath(rp));
            bool ok = false;
            const QByteArray before = readAll(rp, &ok);
            if (!ok) throw Error("cannot read " + rp);
            // a record edited by hand is not carried forward under a new hash by the next acquisition of its bytes
            const QString recorded = index().records.value(eid);
            if (!recorded.isEmpty() && sha256Hex(before) != recorded) {
                const QString rel = QDir(m_dir).relativeFilePath(rp);
                logUnlocked(actor, "state.mismatch", {{"file", rel}, {"recorded_sha256", recorded}, {"found_sha256", sha256Hex(before)}, {"refused", "evidence.duplicate"}});
                throw Refused("refused: the record of " + eid + " changed outside nebula (its SHA-256 is " + sha256Hex(before) + ", the custody "
                              "log recorded " + recorded + "), so this acquisition of the same bytes is not added to it. Recorded as "
                              "state.mismatch; case.verify shows it; tell the lead");
            }
            QJsonObject updated = QJsonDocument::fromJson(before).object();
            QJsonObject acquisition = meta;
            acquisition["name"] = name;
            acquisition["acquired"] = nowUtc();
            acquisition["acquired_by"] = actor;
            QJsonArray all = updated["acquisitions"].toArray();
            all << acquisition;
            updated["acquisitions"] = all;
            const QByteArray bytes = indented(updated);
            rewriteReadOnly(m_dir, QDir(m_dir).relativeFilePath(rp), bytes);
            QJsonObject logged{{"id", eid}, {"sha256", h["sha256"]}, {"source", meta["source"]}, {"acquisition", int(all.size())}, {"record_sha256", sha256Hex(bytes)}};
            for (const char *k : {"method", "tool", "tool_version", "acquired_from"})
                if (meta.contains(k)) logged[k] = meta[k];
            try {
                logUnlocked(actor, "evidence.duplicate", loggable(*this, logged));
            } catch (...) {
                try {
                    rewriteReadOnly(m_dir, QDir(m_dir).relativeFilePath(rp), before);
                } catch (const Error &) {
                    // verify() reports the record as changed without its custody line
                }
                throw;
            }
            rec = updated;
            rec["duplicate"] = true;
            return;
        }
        const QString eid = nextId("E-", 4, sortedDirs(path("evidence"), "E-"));
        rec = meta;
        rec["id"] = eid;
        rec["name"] = name;
        rec["file"] = "evidence/" + eid + "/" + name;
        for (auto it = h.begin(); it != h.end(); ++it) rec[it.key()] = it.value();
        rec["acquired"] = nowUtc();
        rec["acquired_by"] = actor;
        rec["verified_copy"] = !sourceSha.isEmpty();
        const QByteArray bytes = indented(rec);
        QFile jf(staging + "/" + kRecord);
        if (!jf.open(QIODevice::WriteOnly | QIODevice::NewOnly) || jf.write(bytes) != bytes.size() || !jf.flush())
            throw Error("cannot write " + jf.fileName() + ": " + jf.errorString());
        jf.close();
        makeReadOnly(file);
        makeReadOnly(jf.fileName());
        const QString dir = path("evidence/" + eid);
        if (!QDir().rename(staging, dir)) throw Error("cannot move the acquisition into " + dir);
        cleanup.dir = dir;   // until it is logged, a failure takes it back out
        QJsonObject logged{{"id", eid}, {"name", name}, {"sha256", rec["sha256"]}, {"size", rec["size"]}, {"record_sha256", sha256Hex(bytes)}};
        for (const char *k : {"source", "method", "tool", "tool_version", "acquired_from", "parent"})
            if (rec.contains(k)) logged[k] = rec[k];
        // a name or source can hold a credential (a file saved under its URL); the record keeps it, and vouches for it
        logUnlocked(actor, "evidence.acquired", loggable(*this, logged));
        cleanup.dir.clear();
    }, true);
    return rec;
}

QJsonObject Case::addEvidenceFile(const QString &src, const QJsonObject &metaIn, const QString &actor) {
    const QFileInfo fi(src);
    if (!fi.isFile()) throw Error("not a file: " + src);
    refuseCasePath(m_dir, QDir::cleanPath(fi.absoluteFilePath()), src);
    QJsonObject meta = metaIn;
    if (!meta.contains("source")) meta["source"] = "file " + fi.absoluteFilePath();
    if (!meta.contains("method")) meta["method"] = "copy";
    meta["source_mtime"] = fi.lastModified().toUTC().toString(Qt::ISODate);
    return storeEvidence([&](const QString &dst) {
        QFile in(fi.absoluteFilePath());
        if (!in.open(QIODevice::ReadOnly)) throw Error("cannot read " + src + ": " + in.errorString());
        QFile out(dst);
        if (!out.open(QIODevice::WriteOnly)) throw Error("cannot write " + dst + ": " + out.errorString());
        QCryptographicHash h(QCryptographicHash::Sha256);
        while (!in.atEnd()) {
            const QByteArray chunk = in.read(1 << 20);
            h.addData(chunk);
            if (out.write(chunk) != chunk.size()) throw Error("cannot write " + dst + ": " + out.errorString());
        }
        if (!out.flush()) throw Error("cannot write " + dst + ": " + out.errorString());
        out.close();
        return QString::fromLatin1(h.result().toHex());
    }, fi.fileName(), meta, actor);
}

QJsonObject Case::addEvidenceData(const QByteArray &data, const QString &fileName, const QJsonObject &meta, const QString &actor) {
    return storeEvidence([&](const QString &dst) {
        QFile out(dst);
        if (!out.open(QIODevice::WriteOnly) || out.write(data) != data.size() || !out.flush()) throw Error("cannot write " + dst);
        out.close();
        return sha256Hex(data);
    }, fileName, meta, actor);
}

QJsonArray Case::evidence() const {
    QJsonArray out;
    for (const QString &d : ownIdDirs(path("evidence"), evidenceIdRe())) {
        QFile f(recordPath(d));
        if (!isLink(QFileInfo(f.fileName())) && f.open(QIODevice::ReadOnly)) out << QJsonDocument::fromJson(f.readAll()).object();
    }
    return out;
}

QJsonObject Case::evidenceItem(const QString &id) const {
    // exactly an id: nothing in it may name another folder or match several
    if (!evidenceIdRe().match(id).hasMatch()) throw Error("no evidence " + shown(id) + " in this case (ids look like E-0001; evidence.list shows them)");
    // an evidence folder or record is never a link: reading through one would take another file for the record
    if (isLink(QFileInfo(path("evidence/" + id))) || isLink(QFileInfo(recordPath(id))))
        throw Error("evidence/" + id + " or its record was replaced by a link, which is not followed (case.verify)");
    QFile f(recordPath(id));
    if (!f.open(QIODevice::ReadOnly)) throw Error("no evidence " + id + " in this case (evidence.list shows them)");
    const QJsonObject rec = QJsonDocument::fromJson(f.readAll()).object();
    if (rec["id"].toString() != id) throw Error("the record in evidence/" + id + " names " + shown(rec["id"].toString()) + ": it was edited (case.verify)");
    return rec;
}

QString Case::evidenceFile(const QString &id) const {
    // from the name, never from a path in the record: a record cannot point outside its folder
    const QString name = evidenceItem(id)["name"].toString();
    if (name.isEmpty() || safeName(name) != name) throw Error("the record of " + id + " has no valid file name: it was edited (case.verify)");
    // tools are handed this path: a link here would have them read a file outside the case as the original
    const QString file = path("evidence/" + id + "/" + name);
    if (isLink(QFileInfo(file))) throw Error("the original of " + id + " was replaced by a link, which is not followed (case.verify)");
    return file;
}

QJsonObject Case::transferEvidence(const QString &id, const QJsonObject &h, const QString &actor) {
    const QString from = h["from"].toString().trimmed(), to = h["to"].toString().trimmed(), reason = h["reason"].toString().trimmed();
    if (from.isEmpty() || to.isEmpty() || reason.isEmpty()) throw Error("a handover names who gave it (from), who received it (to) and why (reason)");
    refuseWhenClosed("a handover");
    const QJsonObject rec = evidenceItem(id);
    const QString file = evidenceFile(id);
    // the hash is checked at the handover itself: what changes hands is shown to be what was acquired
    const QString now = hashFile(file)["sha256"].toString();
    if (now != rec["sha256"].toString()) {
        // the dispatcher records the refusal, with both hashes
        throw Refused("refused: the original of " + id + " no longer matches its recorded SHA-256 (" + rec["sha256"].toString() + ", now " + now +
                      "): a changed original is not handed over as evidence. case.verify shows it; tell the lead");
    }
    QJsonObject logged{{"id", id}, {"sha256", now}, {"verified", true}, {"from", from}, {"to", to}, {"reason", reason}};
    for (const char *k : {"method", "location", "reference"})
        if (!h[k].toString().trimmed().isEmpty()) logged[k] = h[k].toString().trimmed();
    QJsonObject e;
    lockAndRun([&] { e = logUnlocked(actor, "evidence.transferred", loggable(*this, logged)); }, true);
    QJsonObject out = e["details"].toObject();
    out["seq"] = e["seq"];
    out["time"] = e["time"];
    return out;
}

QString Case::resolveEvidence(const QString &idOrPath, const QJsonObject &metaIn, const QString &actor, const QString &baseDir) {
    if (evidenceIdRe().match(idOrPath).hasMatch()) {
        evidenceItem(idOrPath);
        return idOrPath;
    }
    const QString abs = QDir::cleanPath(QFileInfo(idOrPath).isRelative() ? QDir(baseDir.isEmpty() ? QDir::currentPath() : baseDir).absoluteFilePath(idOrPath)
                                                                          : idOrPath);
    const QFileInfo fi(abs);
    if (idOrPath.trimmed().isEmpty() || !fi.exists()) throw Error("not an evidence id or an existing file: " + idOrPath);
    refuseCasePath(m_dir, abs, idOrPath);
    const QString canon = fi.canonicalFilePath();
    const QString root = QDir(m_dir).canonicalPath();
    const auto inside = [&](const QString &sub) -> QString {
        const QString d = root + "/" + sub;
        return canon.startsWith(d + "/") ? canon.mid(d.size() + 1) : QString();
    };
    const QString inEvidence = inside("evidence");
    if (!inEvidence.isEmpty()) {
        const QString eid = inEvidence.section('/', 0, 0);
        if (evidenceIdRe().match(eid).hasMatch() && QFileInfo(evidenceFile(eid)).canonicalFilePath() == canon) return eid;
        throw Refused("refused: " + shown(idOrPath) + " is inside evidence/ but is not an original (records and anything else there are the "
                      "case's own): give the evidence id (E-0001)");
    }
    QJsonObject meta = metaIn;
    const QString inDerived = inside("derived");
    const QRegularExpressionMatch dm = derivedDirRe().match(inDerived.section('/', 0, 0));
    const QString rel = inDerived.section('/', 1);
    if (dm.hasMatch() && (rel == "derived.json" || rel == "MANIFEST.sha256"))
        throw Refused("refused: " + shown(idOrPath) + " is the record of " + dm.captured(1) + ", not something a tool made: cite the artifact by "
                      "its id (" + dm.captured(1) + ")");
    if (dm.hasMatch() && !rel.isEmpty()) {
        const QString did = dm.captured(1);
        QJsonObject d;
        try {
            d = derivedItem(did);
        } catch (const Error &) {
            // a folder that is not a recorded artifact: acquired as a plain file, its path says where it was
        }
        if (!d.isEmpty()) {
            meta["source"] = "derived " + did + ": " + rel;
            meta["method"] = "copy from a derived artifact";
            // the original it all comes from, through artifacts made from artifacts
            QStringList queue{did}, seen;
            QString parent;
            while (!queue.isEmpty() && parent.isEmpty() && seen.size() < 32) {
                const QString cur = queue.takeFirst();
                if (seen.contains(cur)) continue;
                seen << cur;
                QJsonObject item;
                try {
                    item = derivedItem(cur);
                } catch (const Error &) {
                    continue;
                }
                for (const QString &in : toList(item["inputs"])) {
                    if (evidenceIdRe().match(in).hasMatch()) {
                        parent = in;
                        break;
                    }
                    if (derivedIdRe().match(in).hasMatch()) queue << in;
                }
            }
            if (!parent.isEmpty()) meta["parent"] = parent;
            else meta.remove("parent");
        }
    }
    return addEvidenceFile(abs, meta, actor)["id"].toString();
}

// --- derived ----------------------------------------------------------------------------------------------------

void Case::setCaller(const QString &actor) { m_caller = normalizeActor(actor); }

QString Case::beginDerived(const QString &kind, const QJsonObject &metaIn) {
    const QJsonObject meta = written(*this, metaIn);
    QString dir;
    locked([&] {
        refuseWhenClosed("a new derived artifact");
        refuseLinks(m_dir, "derived");
        // ids of discarded artifacts stay taken: custody entries already name them
        const QStringList taken = sortedDirs(path("derived"), "D-") + toList(state()["discarded_derived"]);
        const QString did = nextId("D-", 4, taken);
        QString k = safeName(kind).toLower();
        k.replace(QRegularExpression("[^a-z0-9._-]"), "-");
        const QString rel = "derived/" + did + "-" + k;
        refuseLinks(m_dir, rel);
        dir = path(rel);
        QJsonObject rec = meta;
        rec["id"] = did;
        rec["kind"] = k;
        rec["status"] = "open";
        rec["created"] = nowUtc();
        const QByteArray bytes = indented(rec);
        try {
            // the artifact's folder is made with its record, never through a link (writeBytes)
            writeBytes(m_dir, rel + "/derived.json", bytes, false, true);
            // where it comes from, kept out of the tool's reach: derived.json is in the folder the tool writes into, so
            // the seal takes the lineage from this entry, not from whatever the file says by then
            QJsonObject logged{{"id", did}, {"record_sha256", sha256Hex(bytes)}};
            for (const QString &f : kLineage)
                if (rec.contains(f)) logged[f] = rec[f];
            const QString by = !meta["begun_by"].toString().trimmed().isEmpty() ? meta["begun_by"].toString() : m_caller;
            logUnlocked(by.isEmpty() ? QStringLiteral("examiner") : by, "derived.begun", loggable(*this, logged));
        } catch (...) {
            // taken back by path: never through a folder that became a link meanwhile
            if (linkBelow(m_dir, rel).isEmpty()) removeTree(dir);
            throw;
        }
    });
    return dir;
}

QString Case::derivedIdOfDir(const QString &dirIn, QString *clean) const {
    const QString abs = QDir::cleanPath(QDir(dirIn).absolutePath());
    const QFileInfo fi(abs);
    if (!fi.exists() && !isLink(fi)) throw Error("not a derived artifact folder of this case: " + dirIn + " does not exist (derived.list shows them)");
    const QRegularExpressionMatch m = derivedDirRe().match(fi.fileName());
    const QString parent = QFileInfo(fi.path()).canonicalFilePath();
    // a folder elsewhere, or a link in derived/ to one, would have the case seal (and hash) what is not its own
    if (!m.hasMatch() || !fi.isDir() || isLink(fi) || parent.isEmpty() || parent != QDir(path("derived")).canonicalPath())
        throw Refused("refused: not a derived artifact folder of this case: " + dirIn + (isLink(fi) ? QStringLiteral(" (a link, not followed)") : QString()));
    // derived/ itself a link would pass the check above (both sides lead to the same place): never written through
    refuseLinks(m_dir, "derived/" + fi.fileName());
    // the folder as the case names it, whatever path led to it
    if (clean) *clean = path("derived/" + fi.fileName());
    return m.captured(1);
}

QJsonObject Case::closeDerived(const QString &dirIn, const QJsonObject &metaIn, const QString &actorIn, const QString &status, const QString &whyIn) {
    const QString actor = actorOf(actorIn);
    const QJsonObject meta = written(*this, metaIn);
    const QString why = written(*this, whyIn);
    refuseWhenClosed(status == "failed" ? QStringLiteral("closing an artifact as failed") : QStringLiteral("sealing an artifact"));
    QString dir;
    const QString did = derivedIdOfDir(dirIn, &dir);
    // the manifest, the slow part, is made before the lock; under it, only again if files changed in between
    const QString before = snapshotOf(dir);
    Manifest manifest = manifestOf(dir);
    QJsonObject rec;
    lockAndRun([&] {
        // the record is a file nebula writes; a link there would be read as the record and replaced by the seal
        if (isLink(QFileInfo(dir + "/derived.json")) || isLink(QFileInfo(dir + "/MANIFEST.sha256")))
            throw Error(did + ": derived.json or MANIFEST.sha256 is a link, which is not followed (a tool wrote over the artifact's records)");
        bool ok = false;
        const QByteArray oldRecord = readAll(dir + "/derived.json", &ok);
        if (!ok) throw Error("not a derived artifact folder: " + dir);
        rec = QJsonDocument::fromJson(oldRecord).object();
        if (rec["id"].toString() != did) throw Error(dir + "/derived.json names " + shown(rec["id"].toString()) + ", not " + did);
        const QString current = rec["status"].toString("open");
        // one seal: a second one would make whatever changed in between the new reference
        if (current != "open") throw Error(did + " is already " + current + " (an artifact is sealed once)");
        if (snapshotOf(dir) != before) manifest = manifestOf(dir);
        // derived.json sits in the folder its tool writes into: where the artifact comes from (inputs, tool, command, ...)
        // is what derived.begun recorded, never what the file says by now. A rewritten lineage is put back and named.
        QStringList edited;
        const QJsonObject begun = index().begun.value(did);
        if (!begun.isEmpty() && sha256Hex(oldRecord) != begun["record_sha256"].toString()) {
            for (const QString &f : kLineage) {
                const bool had = begun.contains(f);
                // the entry holds free text with credentials masked: the file's value is compared masked the same way
                if (had == rec.contains(f) && (!had || loggable(*this, {{f, rec[f]}})[f] == begun[f])) continue;
                edited << f;
                if (had) rec[f] = begun[f];
                else rec.remove(f);
            }
        }
        rec.remove("record_edited");
        static const QStringList computed{"id", "status", "sealed", "created_by", "files", "bytes", "links", "manifest_sha256", "dir", "record_edited"};
        for (auto it = meta.begin(); it != meta.end(); ++it)
            if (!computed.contains(it.key())) rec[it.key()] = it.value();
        if (!edited.isEmpty()) rec["record_edited"] = QJsonArray::fromStringList(edited);
        rec["status"] = status;
        rec["sealed"] = nowUtc();
        rec["created_by"] = actor;
        rec["files"] = manifest.files;
        rec["bytes"] = manifest.bytes;
        rec.remove("links");
        if (manifest.links) rec["links"] = manifest.links;
        rec["manifest_sha256"] = sha256Hex(manifest.text);
        rec["dir"] = QDir(m_dir).relativeFilePath(dir);
        if (status == "failed") {
            rec["failed"] = true;
            rec["reason"] = why;
        }
        const QByteArray bytes = indented(rec);
        const QString rel = QDir(m_dir).relativeFilePath(dir);
        writeBytes(m_dir, rel + "/MANIFEST.sha256", manifest.text);
        try {
            writeBytes(m_dir, rel + "/derived.json", bytes);
            QJsonObject logged{{"id", did}, {"kind", rec["kind"]}, {"files", manifest.files}, {"manifest_sha256", rec["manifest_sha256"]}, {"record_sha256", sha256Hex(bytes)}};
            if (manifest.links) logged["links"] = manifest.links;
            for (const char *k : {"inputs", "tool", "tool_version", "command"})
                if (rec.contains(k)) logged[k] = rec[k];
            // what the tool wrote over in derived.json, put back from derived.begun
            if (!edited.isEmpty()) logged["record_edited"] = QJsonArray::fromStringList(edited);
            if (status == "failed") logged["reason"] = why.left(1000);
            // the record keeps the command and the reason as given; the log masks what they hold of credentials
            logUnlocked(actor, status == "failed" ? "derived.failed" : "derived.sealed", loggable(*this, logged));
        } catch (...) {
            try {
                writeBytes(m_dir, rel + "/derived.json", oldRecord);
            } catch (const Error &) {
                // verify() reports a record that the custody log does not account for
            }
            if (linkBelow(m_dir, rel + "/MANIFEST.sha256").isEmpty()) QFile::remove(dir + "/MANIFEST.sha256");
            throw;
        }
    }, true);
    return rec;
}

QJsonObject Case::sealDerived(const QString &dir, const QJsonObject &meta, const QString &actor) { return closeDerived(dir, meta, actor, "sealed", {}); }

void Case::failDerived(const QString &dir, const QString &why, const QJsonObject &meta, const QString &actor) {
    closeDerived(dir, meta, actor, "failed", why.trimmed().isEmpty() ? QStringLiteral("failed") : why);
}

void Case::discardDerived(const QString &dirIn, const QString &actor) {
    refuseWhenClosed("discarding an artifact");
    QString dir;
    const QString did = derivedIdOfDir(dirIn, &dir);
    locked([&] {
        const QJsonObject rec = QJsonDocument::fromJson(readAll(dir + "/derived.json")).object();
        if (rec["id"].toString() != did) throw Error("not a derived artifact folder: " + dir);
        const QString st = rec["status"].toString("open");
        if (st != "open") throw Error(did + " is " + st + ": only an open artifact can be discarded (a sealed or failed one is part of the record)");
        const Manifest manifest = manifestOf(dir);
        // out of sight in one step, so the folder is never half removed while its custody line is written
        const QString gone = path("derived/.discarded-" + QUuid::createUuid().toString(QUuid::WithoutBraces));
        if (!QDir().rename(dir, gone)) throw Error("cannot remove " + dir + " (a tool still has it open?)");
        try {
            QStringList ids = toList(state()["discarded_derived"]);
            if (!ids.contains(did)) ids << did;
            setState("discarded_derived", QJsonArray::fromStringList(ids));
            logUnlocked(actor, "derived.discarded", loggable(*this, {{"id", did}, {"kind", rec["kind"]}, {"files", manifest.files}, {"bytes", manifest.bytes},
                                                                     {"manifest_sha256", sha256Hex(manifest.text)}}));
        } catch (...) {
            QDir().rename(gone, dir);
            throw;
        }
        removeTree(gone);
    });
}

// An open artifact's record sits in the folder its tool writes into: who began it, and in which harness session, is
// what derived.begun recorded (a harness lets only them write there), never what the file says by now. The seal puts
// the whole lineage back the same way.
QJsonObject Case::asBegun(QJsonObject rec, const QJsonObject &begun) const {
    if (begun.isEmpty() || rec["status"].toString("open") != "open") return rec;
    for (const char *f : {"begun_by", "begun_session"}) {
        const bool had = begun.contains(f);
        if (had == rec.contains(f) && (!had || loggable(*this, {{f, rec[f]}})[f] == begun[f])) continue;
        if (had) rec[f] = begun[f];
        else rec.remove(f);
    }
    return rec;
}

QJsonArray Case::derived() const {
    QJsonArray out;
    const Index idx = index();
    for (const QString &d : ownIdDirs(path("derived"), derivedDirRe())) {
        QFile f(path("derived/" + d + "/derived.json"));
        if (!isLink(QFileInfo(f.fileName())) && f.open(QIODevice::ReadOnly)) {
            const QString id = derivedDirRe().match(d).captured(1);
            QJsonObject rec = asBegun(QJsonDocument::fromJson(f.readAll()).object(), idx.begun.value(id));
            if (idx.annotations.contains(id)) rec["annotations"] = idx.annotations.value(id);
            out << rec;
        }
    }
    return out;
}

QJsonObject Case::derivedItem(const QString &id) const {
    if (derivedIdRe().match(id).hasMatch())
        for (const QString &d : ownIdDirs(path("derived"), derivedDirRe()))
            if (derivedDirRe().match(d).captured(1) == id) {
                QFile f(path("derived/" + d + "/derived.json"));
                if (!isLink(QFileInfo(f.fileName())) && f.open(QIODevice::ReadOnly)) {
                    const Index idx = index();
                    QJsonObject rec = asBegun(QJsonDocument::fromJson(f.readAll()).object(), idx.begun.value(id));
                    if (idx.annotations.contains(id)) rec["annotations"] = idx.annotations.value(id);
                    return rec;
                }
            }
    throw Error("no derived artifact " + shown(id) + " in this case (ids look like D-0001; derived.list shows them)");
}

QJsonObject Case::annotateDerived(const QString &id, const QString &typeIn, const QString &textIn, const QString &actor) {
    const QString type = typeIn.trimmed().isEmpty() ? QStringLiteral("annotation") : typeIn.trimmed().toLower();
    if (type != "annotation" && type != "correction") throw Error("type is annotation or correction");
    const QString text = written(*this, textIn.trimmed());
    if (text.isEmpty()) throw Error("an annotation needs its text");
    if (text.size() > 4000) throw Error("an annotation is at most 4000 characters (put longer text in notes/ and cite it)");
    QJsonObject e;
    locked([&] {
        refuseWhenClosed("an annotation");
        const QJsonObject d = derivedItem(id);
        const QString st = d["status"].toString("open");
        // an open artifact is still being written: what it says is set by its seal (summary=)
        if (st == "open") throw Error(id + " is still open: say what it holds when it is sealed (derived.seal summary=...); annotations are for sealed and failed artifacts");
        e = logUnlocked(actor, "derived.annotated", loggable(*this, {{"id", id}, {"type", type}, {"text", text}}));
    });
    return {{"id", id}, {"type", type}, {"seq", e["seq"]}, {"time", e["time"]}, {"annotations", derivedItem(id)["annotations"]}};
}

QString Case::derivedDir(const QString &id) const {
    if (derivedIdRe().match(id).hasMatch())
        for (const QString &d : ownIdDirs(path("derived"), derivedDirRe()))
            if (derivedDirRe().match(d).captured(1) == id) return path("derived/" + d);
    throw Error("no derived artifact " + shown(id) + " in this case");
}

QJsonObject Case::latestDerived(const QString &kind, const QString &input) const { return latestDerived(kind, input, nullptr); }

QJsonObject Case::latestDerived(const QString &kind, const QString &input, const std::function<bool(const QJsonObject &)> &matches) const {
    QJsonObject best;
    int newest = -1;
    for (const QJsonValue &v : derived()) {
        const QJsonObject d = v.toObject();
        if (d["status"].toString() != "sealed" || d["failed"].toBool() || d["kind"].toString() != kind) continue;
        if (!input.isEmpty() && !toList(d["inputs"]).contains(input)) continue;
        if (matches && !matches(d)) continue;
        // by number, not by folder name: D-10000 sorts before D-9999 as text
        const int n = idNumber(d["id"].toString());
        if (n > newest) {
            best = d;
            newest = n;
        }
    }
    return best;
}

// --- custody ----------------------------------------------------------------------------------------------------

QJsonObject Case::log(const QString &actor, const QString &action, const QJsonObject &details) {
    QJsonObject e;
    lockAndRun([&] { e = logUnlocked(actor, action, details); }, true);
    return e;
}

const QString Case::kAfterCloseFile = QStringLiteral(".nebula/after-close.log");
const QString Case::kResultsDir = QStringLiteral(".nebula/results");

void Case::refuseWhenClosed(const QString &what) const {
    if (m_recordAfterClose || readJson("case.json")["status"].toString() != "closed") return;
    throw Refused("refused: the case is closed, and a closed case takes no more steps (" + what + " would change it). If the work must go "
                  "on, ask the lead: reopening a case is theirs, with a reason");
}

QJsonArray Case::afterClose(int last) const {
    QJsonArray out;
    QFile f(path(kAfterCloseFile));
    if (isLink(QFileInfo(f.fileName())) || !f.open(QIODevice::ReadOnly)) return out;
    QList<QByteArray> lines = f.readAll().split('\n');
    lines.removeAll(QByteArray());
    const int from = last > 0 ? std::max(0, int(lines.size()) - last) : 0;
    for (int i = from; i < lines.size(); ++i) out << QJsonDocument::fromJson(lines[i]).object();
    return out;
}

QJsonObject Case::appendAfterClose(const QString &actor, const QString &action, const QJsonObject &details) {
    if (!linkBelow(m_dir, kAfterCloseFile).isEmpty())
        throw Refused("refused: " + kAfterCloseFile + " (the closed case's post-closure journal) or a folder on its way is a link, and nothing is "
                      "recorded through a link: tell the lead");
    const QString file = path(kAfterCloseFile);
    QJsonObject last, anchor;
    {
        QFile f(file);
        if (f.exists()) {
            if (!f.open(QIODevice::ReadOnly)) throw Error("cannot read the post-closure journal: " + f.errorString());
            const qint64 size = f.size();
            QByteArray tail;
            if (size > 0 && (!lastWholeLine(f, size, &tail) || !isEntry(tail, &last)))
                throw Error("the post-closure journal (" + kAfterCloseFile + ") ends in an incomplete or damaged entry: nothing was appended");
        }
    }
    if (last.isEmpty()) {
        // the first entry hangs off the closing entry: the custody log's last one
        anchor = QJsonDocument::fromJson(lastLine(path("custody.log"))).object();
        if (anchor["hash"].toString().isEmpty()) throw Error("the custody log has no entry to hang the post-closure journal from");
    }
    QJsonObject e{{"seq", last.isEmpty() ? 1 : last["seq"].toInteger() + 1}, {"time", nowUtc()}, {"actor", actorOf(actor)}, {"action", action},
                  {"details", details}, {"closed_seq", last.isEmpty() ? anchor["seq"].toInteger() : last["closed_seq"].toInteger()},
                  {"prev", last.isEmpty() ? anchor["hash"].toString() : last["hash"].toString()}};
    e["hash"] = sha256Hex(compact(e));
    QFile f(file);
    if (!f.open(QIODevice::Append)) throw Error("cannot append to the post-closure journal: " + f.errorString());
    const qint64 before = f.size();
    const QByteArray line = compact(e) + '\n';
    if (f.write(line) != line.size() || !Platform::syncFile(f)) {
        f.resize(before);
        throw Error("cannot append to the post-closure journal: " + f.errorString());
    }
    return e;
}

QJsonObject Case::logUnlocked(const QString &actor, const QString &action, const QJsonObject &detailsIn) {
    // what the step masked is on file before its entry is: another agent's next record masks it too
    keepRegister();
    // a closed case: its custody log ends at the closing entry (see kAfterCloseFile)
    const QString statusTo = detailsIn["status"].toObject()["to"].toString();
    if (!m_recordAfterClose && readJson("case.json")["status"].toString() == "closed" && !(action == "case.updated" && statusTo == "closed"))
        return appendAfterClose(actor, action, detailsIn);
    QJsonObject details = detailsIn;
    // reopening seals the journal into the log: its entries and SHA-256, and where it is kept
    QString journalFrom, journalTo;
    if (action == "case.updated" && statusTo == "open" && QFileInfo::exists(path(kAfterCloseFile)) && linkBelow(m_dir, kAfterCloseFile).isEmpty()) {
        const QByteArray bytes = readAll(path(kAfterCloseFile));
        const QJsonObject first = QJsonDocument::fromJson(bytes.left(bytes.indexOf('\n'))).object();
        const qint64 closedSeq = first["closed_seq"].toInteger();
        QString rel = QString(".nebula/after-close-%1.log").arg(closedSeq);
        for (int k = 2; QFileInfo::exists(path(rel)); ++k) rel = QString(".nebula/after-close-%1-%2.log").arg(closedSeq).arg(k);
        details["after_close"] = QJsonObject{{"file", rel}, {"entries", int(bytes.count('\n'))}, {"sha256", sha256Hex(bytes)}, {"closed_seq", closedSeq}};
        if (!QFile::rename(path(kAfterCloseFile), path(rel))) throw Error("cannot keep the post-closure journal as " + rel);
        journalFrom = path(rel);
        journalTo = path(kAfterCloseFile);
    }
    try {
        return appendCustody(actor, action, details);
    } catch (...) {
        if (!journalFrom.isEmpty()) QFile::rename(journalFrom, journalTo);   // the reopening did not happen: the journal stays current
        throw;
    }
}

QJsonObject Case::appendCustody(const QString &actor, const QString &action, const QJsonObject &details) {
    const QString logPath = path("custody.log");
    // an append through a link would chain the case's entries into a file somewhere else
    if (!linkBelow(m_dir, "custody.log").isEmpty())
        throw Refused("refused: custody.log is a link (to " + shown(linkTarget(QFileInfo(logPath))) + "), and nothing is recorded through a link. "
                      "Something replaced the case's log: tell the lead");
    QJsonObject last;
    {
        QFile f(logPath);
        // a missing log is never started again from nothing: that would be a new chain
        if (!f.exists()) throw Error("the custody log is missing: " + logPath + " (nothing is recorded without it)");
        if (!f.open(QIODevice::ReadOnly)) throw Error("cannot read the custody log: " + f.errorString());
        const qint64 size = f.size();
        QByteArray tail;
        if (size > 0 && (!lastWholeLine(f, size, &tail) || !isEntry(tail, &last)))
            throw Error("the custody log ends in an incomplete or damaged entry (an interrupted write): nothing was appended, so the chain "
                        "is not started again. case.repair moves the damaged bytes into .nebula/ and records that");
    }
    QJsonObject e{{"seq", last.isEmpty() ? 1 : last["seq"].toInteger() + 1}, {"time", nowUtc()}, {"actor", actorOf(actor)},
                  {"action", action}, {"details", details}, {"prev", last.isEmpty() ? kZeroHash : last["hash"].toString()}};
    e["hash"] = sha256Hex(compact(e));
    QFile f(logPath);
    if (!f.open(QIODevice::Append)) throw Error("cannot append to the custody log: " + f.errorString());
    const qint64 before = f.size();
    const QByteArray line = compact(e) + '\n';
    // synced, not only flushed: a custody entry that was reported as written must survive a power loss
    if (f.write(line) != line.size() || !Platform::syncFile(f)) {
        const QString why = f.errorString().isEmpty() ? QStringLiteral("the system refused to sync it to disk") : f.errorString();
        // a partial line would be a damaged tail that blocks every later entry: cut it back off
        f.resize(before);
        throw Error("cannot append to the custody log: " + why);
    }
    f.close();
    return e;
}

QJsonObject Case::repairCustody(const QString &actor) {
    QJsonObject out{{"repaired", false}};
    refuseLinks(m_dir, "custody.log");
    locked([&] {
        bool ok = false;
        const QByteArray all = readAll(path("custody.log"), &ok);
        if (!ok) throw Error("cannot read the custody log");
        // keep everything up to the end of the last line that is a whole entry
        qsizetype end = all.size();
        if (!all.isEmpty() && !all.endsWith('\n')) end = all.lastIndexOf('\n') + 1;   // an incomplete last line
        while (end > 0) {
            const qsizetype from = end >= 2 ? all.lastIndexOf('\n', end - 2) + 1 : 0;
            if (isEntry(all.mid(from, end - 1 - from))) break;
            end = from;
        }
        if (end == all.size()) return;
        if (end == 0) throw Error("the custody log holds no whole entry to chain to: restore it from a copy");
        const QByteArray removed = all.mid(end);
        const QString saved = ".nebula/custody-damaged-" + QDateTime::currentDateTimeUtc().toString("yyyyMMdd'T'HHmmss'Z'") + "-" +
                              QUuid::createUuid().toString(QUuid::Id128).left(8) + ".bin";
        QFile keep(path(saved));
        if (!keep.open(QIODevice::WriteOnly | QIODevice::NewOnly) || keep.write(removed) != removed.size() || !keep.flush())
            throw Error("cannot save the damaged bytes to " + path(saved) + ": " + keep.errorString());
        keep.close();
        QFile log(path("custody.log"));
        if (!log.open(QIODevice::ReadWrite) || !log.resize(end)) throw Error("cannot cut the custody log back: " + log.errorString());
        log.close();
        logUnlocked(actor, "custody.repaired", {{"removed_bytes", int(removed.size())}, {"removed_sha256", sha256Hex(removed)}, {"saved_to", saved}});
        out = {{"repaired", true}, {"removed_bytes", int(removed.size())}, {"removed_sha256", sha256Hex(removed)}, {"saved_to", saved}};
    });
    return out;
}

QJsonArray Case::custody(int last) const {
    QFile f(path("custody.log"));
    QJsonArray out;
    if (!f.open(QIODevice::ReadOnly)) return out;
    QList<QByteArray> lines = f.readAll().split('\n');
    lines.removeAll(QByteArray());
    const int from = last > 0 ? std::max(0, int(lines.size()) - last) : 0;
    for (int i = from; i < lines.size(); ++i) out << QJsonDocument::fromJson(lines[i]).object();
    return out;
}

QString Case::custodyHead() const { return QJsonDocument::fromJson(lastLine(path("custody.log"))).object()["hash"].toString(); }

namespace {
// A JSON string starting at s[pos] (a name in a MANIFEST comment line); pos moves past it
bool takeJsonString(const QByteArray &s, qsizetype &pos, QString *out) {
    if (pos >= s.size() || s[pos] != '"') return false;
    qsizetype e = pos + 1;
    for (; e < s.size() && s[e] != '"'; ++e)
        if (s[e] == '\\') ++e;
    if (e >= s.size()) return false;
    const QJsonDocument d = QJsonDocument::fromJson("[" + s.mid(pos, e - pos + 1) + "]");
    if (!d.isArray() || d.array().size() != 1 || !d.array()[0].isString()) return false;
    *out = d.array()[0].toString();
    pos = e + 1;
    return true;
}

// What a MANIFEST.sha256 lists: path -> "sha:<hash>", "link:<target>" or "special"
QMap<QString, QString> parseManifest(const QByteArray &text) {
    QMap<QString, QString> out;
    for (QByteArray line : text.split('\n')) {
        if (line.isEmpty()) continue;
        QString name, target;
        qsizetype pos = 0;
        if (line.startsWith("# link ")) {
            line = line.mid(7);
            if (takeJsonString(line, pos, &name) && line.mid(pos, 4) == " -> " && (pos += 4, takeJsonString(line, pos, &target))) out[name] = "link:" + target;
            continue;
        }
        if (line.startsWith("# special ")) {
            line = line.mid(10);
            if (takeJsonString(line, pos, &name)) out[name] = "special";
            continue;
        }
        if (line.startsWith('#')) continue;
        const bool escaped = line.startsWith('\\');
        if (escaped) line = line.mid(1);
        if (line.size() < 67 || line.mid(64, 2) != "  ") continue;
        const QString raw = QString::fromUtf8(line.mid(66));
        if (escaped) {
            for (qsizetype i = 0; i < raw.size(); ++i) {
                if (raw[i] == '\\' && i + 1 < raw.size()) {
                    const QChar c = raw[++i];
                    name += c == 'n' ? QChar('\n') : c == 'r' ? QChar('\r') : c;
                } else {
                    name += raw[i];
                }
            }
        } else {
            name = raw;
        }
        out[name] = "sha:" + QString::fromLatin1(line.left(64));
    }
    return out;
}

// How an artifact's folder differs from its manifest, naming the files: added, removed, changed (with hash, the
// files' contents too; without, only names, kinds and link targets). "" when it does not. Throws Error when a file
// cannot be read.
QString manifestDiff(const QString &dir, const QByteArray &recorded, bool hash) {
    QMap<QString, QString> was = parseManifest(recorded), now;
    if (hash) {
        const QByteArray text = manifestOf(dir).text;
        if (text == recorded) return {};
        now = parseManifest(text);
    } else {
        for (const Entry &e : entriesUnder(dir))
            now[e.rel] = e.kind == Entry::Link ? "link:" + e.target : e.kind == Entry::Special ? QStringLiteral("special") : QStringLiteral("file");
        for (auto it = was.begin(); it != was.end(); ++it)
            if (it.value().startsWith("sha:")) it.value() = "file";
    }
    QStringList added, removed, changed;
    for (auto it = now.begin(); it != now.end(); ++it) {
        if (!was.contains(it.key())) added << it.key();
        else if (was[it.key()] != it.value()) changed << it.key();
    }
    for (auto it = was.begin(); it != was.end(); ++it)
        if (!now.contains(it.key())) removed << it.key();
    const auto names = [](const QStringList &l) {
        QStringList shownNames;
        for (const QString &n : l.mid(0, 10)) shownNames << shown(n);
        return shownNames.join(", ") + (l.size() > 10 ? QString(" and %1 more").arg(l.size() - 10) : QString());
    };
    QStringList parts;
    if (!added.isEmpty()) parts << "added " + names(added);
    if (!removed.isEmpty()) parts << "removed " + names(removed);
    if (!changed.isEmpty()) parts << "changed " + names(changed);
    if (parts.isEmpty() && hash) parts << "the manifest it makes now differs";
    return parts.join("; ");
}
} // namespace

namespace {
// The kit files that decide what the case's agents may do and which code their harness runs (permissions, tools,
// MCP servers, the case plugin, the agent definitions and the method list the plugin offers), as opposed to the
// instructions they read (AGENTS.md, the briefs, the playbooks)
bool securityKitFile(const QString &f) {
    return f == "opencode.jsonc" || f == "opencode.json" || f == ".mcp.json" || f == ".gemini/settings.json" ||
           f == ".nebula/opencode/methods.json" || f.startsWith(".opencode/plugins/") || f.startsWith(".opencode/agents/") ||
           f.startsWith(".claude/agents/");
}

// A kit file named in a custody entry, as a path inside the case: never absolute, never above the case root
bool kitPath(const QString &f) {
    return !f.isEmpty() && !QDir::isAbsolutePath(f) && QDir::cleanPath(f) == f && !f.startsWith("..") && !f.contains('\\') && !f.contains(':');
}
} // namespace

QJsonObject Case::verify(bool hashFiles, const QString &expectHead) const {
    // what the verified part of the chain says the case holds
    struct Ev {
        QString name, sha256, record;
        qint64 size = -1;
        int seq = 0;
    };
    struct Dv {
        QString event, manifest, record;
        int seq = 0;
    };
    // What is re-hashed once the lock is released: originals and the files of sealed and failed artifacts, which no
    // step changes, so the slow part holds up no agent that is recording a step
    struct EvRehash {
        qsizetype index;
        QString file, sha256;
    };
    struct DvRehash {
        qsizetype index;
        QString dir, event;
        QByteArray manifest;
    };
    // a tool result the harness kept in the case (.nebula/results/, see kResultsDir), as its activity entry recorded it
    struct Kept {
        QString path, tool, sha256, journal;
        qint64 bytes = -1, seq = 0;
    };
    struct KeptRehash {
        qsizetype index;
        QString file, sha256;
    };
    bool allOk = true;
    QJsonObject chain;
    QJsonArray notes, ev, dv, sv, fv, kitDrift, warnings, journals, kept;
    QList<KeptRehash> keptRehash;
    QMap<int, QJsonObject> started;   // "started" entries of active steps that no outcome entry refers to (yet)
    QList<EvRehash> evRehash;
    QList<DvRehash> dvRehash;
    bool snapshotTaken = false;

    // Everything a step changes (the custody log, the state files, evidence and artifact records, the case's folders,
    // the kit) is read in one go under the case lock, where no step can be recorded: a step that lands while the check
    // runs is either wholly in what it checks or wholly out of it. Read outside the lock, a state file written just after
    // the log was read looked "changed outside nebula" (a false failure the record then keeps).
    const auto snapshot = [&] {
        allOk = true;
        chain = {{"ok", true}};
        notes = ev = dv = sv = fv = kitDrift = warnings = journals = kept = QJsonArray();
        keptRehash.clear();
        QMap<QString, Kept> keptx;   // by path: a file there is written once, so its last record is the one that counts
        // the harness's record of a large tool result it kept in the case: activity.record kind=result, with the file's
        // path and its SHA-256 (in custody, or in a post-closure journal)
        const auto collectKept = [&](const QJsonObject &e, qint64 seq, const QString &journal) {
            if (e["action"].toString() != "activity.record") return;
            const QJsonObject d = e["details"].toObject();
            const QJsonObject a = d["params"].toObject();
            if (d["outcome"].toString() != "ok" || a["kind"].toString().toLower() != "result" || a["path"].toString().isEmpty()) return;
            const QJsonObject x = a["details"].toObject();
            keptx[a["path"].toString()] = Kept{a["path"].toString(), a["tool"].toString(), x["sha256"].toString().toLower(), journal,
                                               x["bytes"].isDouble() ? qint64(x["bytes"].toDouble()) : -1, seq};
        };
        QHash<qint64, QString> seqHash;   // the hash of each verified entry, by seq
        QList<QJsonObject> sealedJournals;   // what reopening entries recorded of a post-closure journal
        started.clear();
        evRehash.clear();
        dvRehash.clear();
        QMap<QString, Ev> evx;
        QMap<QString, Dv> dvx;
        QHash<QString, QPair<QString, int>> statex;
        QMap<QString, QPair<QString, int>> kitx;   // kit file -> the SHA-256 and entry of the last kit.installed that wrote it
        QJsonObject scopeAfter;
        bool hasScope = false;
        const auto collect = [&](const QJsonObject &e, int n) {
            const QString action = e["action"].toString();
            const QJsonObject d = e["details"].toObject();
            if (d["outcome"].toString() == "started") started[n] = QJsonObject{{"seq", n}, {"method", action}, {"actor", e["actor"]}, {"time", e["time"]}};
            else if (d["started_seq"].isDouble()) started.remove(d["started_seq"].toInt());
            const QJsonObject st = d["state_sha256"].toObject();
            for (auto it = st.begin(); it != st.end(); ++it) statex[it.key()] = {it.value().toString(), n};
            const QString id = d["id"].toString();
            if (action == "scope.set") {
                scopeAfter = d["after"].toObject();
                hasScope = true;
            } else if (action == "evidence.acquired") {
                evx[id] = {d["name"].toString(), d["sha256"].toString(), d["record_sha256"].toString(), d.contains("size") ? d["size"].toInteger() : -1, n};
            } else if (action == "evidence.duplicate" && d.contains("record_sha256") && evx.contains(id)) {
                evx[id].record = d["record_sha256"].toString();
            } else if (action == "derived.sealed" || action == "derived.failed") {
                dvx[id] = {action.mid(8), d["manifest_sha256"].toString(), d["record_sha256"].toString(), n};
            } else if (action == "derived.discarded") {
                dvx[id] = {"discarded", {}, {}, n};
            } else if (action == "kit.installed") {
                for (const QJsonValue &v : d["files"].toArray()) {
                    const QString f = v.toObject()["file"].toString();
                    if (kitPath(f)) kitx[f] = {v.toObject()["sha256"].toString(), n};
                }
                for (const QJsonValue &v : d["removed"].toArray()) kitx.remove(v.toObject()["file"].toString());
            }
        };

        // the chain: every entry hashes to its own hash, points at the previous one and is exactly as nebula wrote it
        {
            bool ok = false;
            const QFileInfo logInfo(path("custody.log"));
            const bool logLinked = isLink(logInfo);
            const QByteArray all = logLinked ? QByteArray() : readAll(path("custody.log"), &ok);
            if (logLinked) {
                chain = {{"ok", false}, {"problem", "custody.log is a link (to " + shown(linkTarget(logInfo)) + "), which is not followed"}};
            } else if (!ok) {
                chain = {{"ok", false}, {"problem", "custody.log is missing"}};
            } else {
                QString prev = kZeroHash;
                int n = 0;
                bool headFound = false;
                for (const QByteArray &raw : all.split('\n')) {
                    if (raw.trimmed().isEmpty()) continue;
                    ++n;
                    QJsonParseError pe;
                    const QJsonDocument doc = QJsonDocument::fromJson(raw, &pe);
                    const QJsonObject e = doc.object();
                    QString problem;
                    if (pe.error != QJsonParseError::NoError || !doc.isObject()) problem = "entry is not JSON";
                    else if (e["seq"].toInteger() != n) problem = QString("sequence number %1 where %2 was expected").arg(e["seq"].toInteger()).arg(n);
                    else if (e["prev"].toString() != prev) problem = "does not chain to the previous entry";
                    else {
                        QJsonObject body = e;
                        const QString h = body.take("hash").toString();
                        if (sha256Hex(compact(body)) != h) problem = "content does not match its hash (edited after it was written)";
                        // a repeated key parses to the last value, so the hash still matches: the bytes must too
                        else if (compact(e) != raw) problem = "not in the form nebula writes it (edited: a key repeated, reordered or respaced)";
                        prev = h;
                        if (h == expectHead) headFound = true;
                    }
                    if (!problem.isEmpty()) {
                        chain = {{"ok", false}, {"entries", n}, {"broken_at", n}, {"problem", QString("entry %1: %2").arg(n).arg(problem)}};
                        break;
                    }
                    seqHash[n] = prev;
                    collectKept(e, n, {});
                    if (e["action"].toString() == "case.updated" && e["details"].toObject()["after_close"].isObject())
                        sealedJournals << e["details"].toObject()["after_close"].toObject();
                    collect(e, n);
                }
                if (chain["ok"].toBool()) {
                    chain = {{"ok", true}, {"entries", n}, {"head", prev}};
                    if (!all.isEmpty() && !all.endsWith('\n'))
                        chain = {{"ok", false}, {"entries", n}, {"head", prev}, {"problem", "the log does not end with a line break (an interrupted write): appends are refused until case.repair"}};
                }
                if (!expectHead.isEmpty()) {
                    chain["expected_head_found"] = headFound;
                    if (!headFound && chain["ok"].toBool())
                        chain = {{"ok", false}, {"entries", n}, {"head", prev}, {"expected_head_found", false},
                                 {"problem", "the expected head " + shown(expectHead) + " is not in this log (a wrong head, one from another case, or the "
                                             "log was cut or rewritten)"}};
                }
            }
        }
        allOk &= chain["ok"].toBool();

        // post-closure journals (see kAfterCloseFile): the current one hangs off a custody entry by its hash and chains
        // on its own; one a reopening sealed is as that entry recorded it
        {
            const auto checkJournal = [&](const QString &rel, const QJsonObject &sealed) {
                QJsonObject r{{"file", rel}, {"ok", true}};
                const QFileInfo fi(path(rel));
                bool readable = false;
                const QByteArray bytes = isLink(fi) ? QByteArray() : readAll(path(rel), &readable);
                QString problem;
                int n = 0;
                if (isLink(fi)) problem = "is a link (to " + shown(linkTarget(fi)) + "), which is not followed";
                else if (!readable) problem = sealed.isEmpty() ? QStringLiteral("cannot be read") : QString("is missing (the reopening entry recorded it)");
                else if (!sealed.isEmpty() && sha256Hex(bytes) != sealed["sha256"].toString())
                    problem = "changed after the reopening sealed it: its SHA-256 is " + sha256Hex(bytes) + ", the custody log recorded " + sealed["sha256"].toString();
                else {
                    QString prev;
                    for (const QByteArray &raw : bytes.split('\n')) {
                        if (raw.trimmed().isEmpty()) continue;
                        ++n;
                        const QJsonObject e = QJsonDocument::fromJson(raw).object();
                        QJsonObject body = e;
                        const QString h = body.take("hash").toString();
                        if (n == 1) {
                            const qint64 anchor = e["closed_seq"].toInteger();
                            if (!seqHash.contains(anchor)) problem = QString("entry 1 hangs off custody entry %1, which is not in the verified log").arg(anchor);
                            else prev = seqHash[anchor];
                        }
                        if (problem.isEmpty() && e["seq"].toInteger() != n) problem = QString("entry %1: sequence number %2").arg(n).arg(e["seq"].toInteger());
                        if (problem.isEmpty() && e["prev"].toString() != prev) problem = QString("entry %1 does not chain to the one before it").arg(n);
                        if (problem.isEmpty() && (sha256Hex(compact(body)) != h || compact(e) != raw))
                            problem = QString("entry %1 was edited after it was written").arg(n);
                        if (!problem.isEmpty()) break;
                        prev = h;
                        collectKept(e, n, rel);
                    }
                    if (problem.isEmpty() && !bytes.isEmpty() && !bytes.endsWith('\n')) problem = "does not end with a line break (an interrupted write)";
                }
                r["entries"] = n;
                if (!problem.isEmpty()) {
                    r["ok"] = false;
                    r["problem"] = problem;
                    allOk = false;
                }
                journals << r;
            };
            if (chain["ok"].toBool()) {
                for (const QJsonObject &j : std::as_const(sealedJournals)) checkJournal(j["file"].toString(), j);
                if (QFileInfo::exists(path(kAfterCloseFile)) || isLink(QFileInfo(path(kAfterCloseFile)))) checkJournal(kAfterCloseFile, {});
            }
        }

        // tool results the harness kept in .nebula/results/ (each written once, never replaced): there, not a link, and
        // as the harness recorded them (the SHA-256 after the lock; without hashing, the size)
        for (const Kept &k : std::as_const(keptx)) {
            QJsonObject r{{"path", k.path}, {"tool", k.tool}, {"seq", k.seq}, {"ok", true}};
            if (!k.journal.isEmpty()) r["journal"] = k.journal;
            if (k.bytes >= 0) r["bytes"] = double(k.bytes);
            if (!k.sha256.isEmpty()) r["sha256"] = k.sha256;
            const QString clean = QDir::cleanPath(k.path);
            if (QDir::isAbsolutePath(k.path) || clean != k.path || !clean.startsWith(kResultsDir + "/") || clean.split('/').contains("..")) {
                notes << QString("activity entry %1%2 names a kept result outside %3/ (%4): not checked")
                             .arg(k.seq)
                             .arg(k.journal.isEmpty() ? QString() : " of " + k.journal, kResultsDir, shown(k.path));
                continue;
            }
            const QString link = linkBelow(m_dir, k.path);
            const QFileInfo fi(path(k.path));
            QString problem;
            if (!link.isEmpty()) problem = (link == k.path ? QStringLiteral("is a link") : link + " is a link") + ", which is not followed";
            else if (!fi.exists()) problem = "is missing (the harness recorded keeping it)";
            else if (!fi.isFile()) problem = "is not a regular file";
            else if (k.sha256.isEmpty()) r["note"] = "no SHA-256 recorded: only that it is there was checked";
            else if (!hashFiles && k.bytes >= 0 && fi.size() != k.bytes)
                problem = QString("changed: %1 bytes, the harness recorded %2").arg(fi.size()).arg(k.bytes);
            else if (hashFiles) keptRehash << KeptRehash{kept.size(), path(k.path), k.sha256};
            if (!problem.isEmpty()) {
                r["ok"] = false;
                r["problem"] = problem;
                allOk = false;
            }
            kept << r;
        }

        // evidence: every folder, and every acquisition the log records
        // the case's own folders are never links: what one leads to is not read as the case's
        const auto linkedFolder = [&](const QString &f) { return isLink(QFileInfo(path(f))); };
        {
            QStringList ids = linkedFolder("evidence") ? QStringList() : idDirs(path("evidence"), evidenceIdRe());
            const QStringList onDisk = ids;
            for (const QString &d : QDir(path("evidence")).entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden))
                if (d.startsWith(".staging-")) notes << "evidence/" + d + " is left from an acquisition that did not finish (not evidence; it can be removed)";
            for (auto it = evx.begin(); it != evx.end(); ++it)
                if (!ids.contains(it.key())) ids << it.key();
            sortIds(ids);
            // nothing is read through a link: a folder, record or original that became one is reported as it is
            const auto linked = [](const QString &what, const QFileInfo &fi) {
                return what + " is a link (to " + shown(linkTarget(fi)) + "), which is not followed";
            };
            // "" when the evidence holds up as far as it can be checked without reading the original; *original: the
            // file to re-hash then
            const auto evidenceProblem = [&](const QString &id, QString *original) -> QString {
                if (!onDisk.contains(id)) return QString("acquired (custody entry %1) but its folder is missing").arg(evx[id].seq);
                const QFileInfo folder(path("evidence/" + id));
                if (isLink(folder)) return linked("its folder", folder);
                bool readable = false;
                const QString rp = recordPath(id);
                if (isLink(QFileInfo(rp))) return linked("its record", QFileInfo(rp));
                const QByteArray recBytes = readAll(rp, &readable);
                const QJsonObject rec = QJsonDocument::fromJson(recBytes).object();
                if (!readable || rec.isEmpty()) return "its record (" + QFileInfo(rp).fileName() + ") is missing or unreadable";
                if (!evx.contains(id)) return "not in the custody log: no evidence.acquired entry for it";
                const Ev &x = evx[id];
                const QString name = rec["name"].toString();
                if (rec["id"].toString() != id) return "its record names " + rec["id"].toString();
                // the log holds a name with its credentials masked; such a name is vouched for by the record's own hash, below
                if (name != x.name && (x.record.isEmpty() || Patterns::redactText(name) == name))
                    return "its record says the original is " + name + ", the custody log " + x.name;
                if (rec["sha256"].toString() != x.sha256) return "its record's sha256 is not the one in the custody log (" + x.sha256 + ")";
                if (x.size >= 0 && rec["size"].toInteger() != x.size) return QString("its record's size is not the one in the custody log (%1)").arg(x.size);
                if (!x.record.isEmpty() && sha256Hex(recBytes) != x.record) return "its record changed after it was written";
                if (name.isEmpty() || safeName(name) != name) return "its record names no valid file for the original";
                const QFileInfo file(path("evidence/" + id + "/" + name));
                if (isLink(file)) return linked("the original", file);
                if (!file.isFile()) return "the original is missing";
                QStringList extra = QDir(folder.filePath()).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
                extra.removeAll(name);
                extra.removeAll(QFileInfo(rp).fileName());
                if (!extra.isEmpty()) return "unexpected files next to the original: " + extra.join(", ");
                *original = file.filePath();
                return {};
            };
            for (const QString &id : ids) {
                QString original;
                const QString problem = evidenceProblem(id, &original);
                QJsonObject r{{"id", id}, {"ok", problem.isEmpty()}};
                if (!problem.isEmpty()) r["problem"] = problem;
                else if (hashFiles) evRehash << EvRehash{ev.size(), original, evx[id].sha256};
                allOk &= problem.isEmpty();
                ev << r;
            }
        }

        // derived: every folder, and every artifact the log records as sealed, failed or discarded
        {
            QHash<QString, QString> dirOf;
            if (!linkedFolder("derived"))
                for (const QString &d : idDirs(path("derived"), derivedDirRe())) dirOf[derivedDirRe().match(d).captured(1)] = d;
            for (const QString &d : QDir(path("derived")).entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden))
                if (d.startsWith(".discarded-")) notes << "derived/" + d + " is left from a discard that did not finish (it can be removed)";
            QStringList ids = dirOf.keys();
            for (auto it = dvx.begin(); it != dvx.end(); ++it)
                if (!ids.contains(it.key())) ids << it.key();
            sortIds(ids);
            for (const QString &id : ids) {
                QString problem, note;
                const bool logged = dvx.contains(id);
                const Dv x = dvx.value(id);
                const QString dir = dirOf.contains(id) ? path("derived/" + dirOf[id]) : QString();
                const QFileInfo folder(dir), recInfo(dir + "/derived.json"), manInfo(dir + "/MANIFEST.sha256");
                QByteArray recorded;
                if (!dirOf.contains(id)) {
                    if (x.event == "discarded") continue;
                    problem = QString("%1 (custody entry %2) but its folder is missing").arg(x.event).arg(x.seq);
                } else if (isLink(folder) || isLink(recInfo) || isLink(manInfo)) {
                    // what an artifact holds is read where it is, never through a link to somewhere else
                    const QFileInfo &l = isLink(folder) ? folder : isLink(recInfo) ? recInfo : manInfo;
                    problem = (isLink(folder) ? QStringLiteral("its folder") : l.fileName()) + " is a link (to " + shown(linkTarget(l)) + "), which is not followed";
                } else {
                    const QByteArray recBytes = readAll(dir + "/derived.json");
                    const QJsonObject rec = QJsonDocument::fromJson(recBytes).object();
                    const QString st = rec["status"].toString("open");
                    if (rec["id"].toString() != id) problem = "derived.json is missing, unreadable or names another id";
                    else if (!logged) {
                        if (st == "open") note = "not sealed (still being written, or its tool failed)";
                        else problem = "its record says " + st + ", but the custody log has no derived." + st + " entry for it";
                    } else if (x.event == "discarded") {
                        problem = QString("discarded (custody entry %1), but its folder is there").arg(x.seq);
                    } else if (st != x.event) {
                        problem = QString("the custody log has it %1 (entry %2), its record says %3").arg(x.event).arg(x.seq).arg(st);
                    } else if (rec["manifest_sha256"].toString() != x.manifest) {
                        problem = "its manifest_sha256 is not the one in the custody log (" + x.manifest + ")";
                    } else if (!x.record.isEmpty() && sha256Hex(recBytes) != x.record) {
                        problem = "derived.json changed after it was " + x.event;
                    } else {
                        recorded = readAll(dir + "/MANIFEST.sha256");
                        if (sha256Hex(recorded) != x.manifest) problem = "MANIFEST.sha256 changed since it was sealed";
                    }
                }
                QJsonObject r{{"id", id}, {"ok", problem.isEmpty()}};
                if (!problem.isEmpty()) r["problem"] = problem;
                if (!note.isEmpty()) r["note"] = note;
                // its files against the manifest (by name, and with hashFiles by content) after the lock: a sealed or
                // failed artifact's files never change in a step
                if (problem.isEmpty() && note.isEmpty() && logged) dvRehash << DvRehash{dv.size(), dir, x.event, recorded};
                allOk &= problem.isEmpty();
                dv << r;
            }
        }

        // the state files against the hash their last custody entry recorded
        for (const QString &f : kContentDirs) {
            if (!linkedFolder(f)) continue;
            sv << QJsonObject{{"file", f + "/"}, {"ok", false},
                              {"problem", "is a link (to " + shown(linkTarget(QFileInfo(path(f)))) + "), which is not followed: a folder of the case is never a link"}};
            allOk = false;
        }
        for (const QString &file : kStateFiles) {
            QJsonObject r{{"file", file}, {"ok", true}};
            if (isLink(QFileInfo(path(file)))) {
                // never read through: a state file is one nebula writes in the case
                r = {{"file", file}, {"ok", false}, {"problem", "is a link (to " + shown(linkTarget(QFileInfo(path(file)))) + "), which is not followed"}};
                allOk = false;
                sv << r;
                continue;
            }
            bool exists = false;
            const QByteArray bytes = readAll(path(file), &exists);
            if (statex.contains(file)) {
                const auto x = statex[file];
                if (!exists) r = {{"file", file}, {"ok", false}, {"problem", "missing"}};
                else if (sha256Hex(bytes) != x.first)
                    r = {{"file", file}, {"ok", false}, {"problem", QString("changed outside nebula: its SHA-256 is %1, custody entry %2 recorded %3").arg(sha256Hex(bytes)).arg(x.second).arg(x.first)}};
            } else if (file == "scope.json" && hasScope) {
                if (QJsonDocument::fromJson(bytes).object() != scopeAfter) r = {{"file", file}, {"ok", false}, {"problem", "does not match the scope the last scope.set recorded"}};
            } else {
                r["note"] = "no SHA-256 recorded for it (made before nebula recorded them)";
            }
            allOk &= r["ok"].toBool();
            sv << r;
        }

        // verified findings whose basis changed after the review
        for (const QJsonValue &v : readJson("findings.json")["findings"].toArray()) {
            const QJsonObject f = v.toObject();
            if (f["status"].toString() != "verified") continue;
            const QString stale = staleReview(f);
            QJsonObject r{{"id", f["id"]}, {"ok", stale.isEmpty()}};
            if (!stale.isEmpty()) r["problem"] = "review stale: " + stale;
            allOk &= stale.isEmpty();
            fv << r;
        }

        // The kit against what kit.installed wrote. A drift is reported, and does not make the check fail: the kit is how
        // the agents were set up, not part of the record this check vouches for (the evidence, the artifacts, the log and
        // the state files), and the examiner may change it on purpose (tighten a permission), with no step to take such a
        // change into the record. A failure would stay in the record's integrity history for good. What a changed
        // permission file or plugin let an agent do is in the custody log; the drift says which file to read it against.
        for (auto it = kitx.begin(); it != kitx.end(); ++it) {
            const QString &file = it.key();
            QJsonObject r{{"file", file}, {"recorded_sha256", it.value().first}, {"installed_seq", it.value().second},
                          {"security", securityKitFile(file)}};
            const QString link = linkBelow(m_dir, file);
            bool exists = false;
            const QByteArray bytes = link.isEmpty() ? readAll(path(file), &exists) : QByteArray();
            if (!link.isEmpty()) {
                r["problem"] = "link";
                r["detail"] = (link == file ? QStringLiteral("it is a link") : link + " is a link") + ", which is not followed";
            } else if (!exists) {
                r["problem"] = "missing";
            } else if (sha256Hex(bytes) != it.value().first) {
                r["problem"] = "changed";
                r["found_sha256"] = sha256Hex(bytes);
            } else {
                continue;
            }
            kitDrift << r;
        }
        if (!kitDrift.isEmpty()) {
            QStringList security, other;
            for (const QJsonValue &v : kitDrift)
                (v.toObject()["security"].toBool() ? security : other) << v.toObject()["file"].toString() + " (" + v.toObject()["problem"].toString() + ")";
            if (!security.isEmpty())
                warnings << "the case kit changed since kit.installed in files that set what the agents may do or which code their harness runs: " +
                                security.join(", ") + ". Agents may have worked with other permissions or tools than the case set up: compare the "
                                "files with what nebula installs, read the custody log of the time since, and put them back if the change was not "
                                "the examiner's";
            if (!other.isEmpty())
                warnings << "the case kit's instructions changed since kit.installed: " + other.join(", ") +
                                ". Agents may have followed other instructions than the case set up";
        }
        snapshotTaken = true;
    };
    QString lockProblem;
    try {
        lockAndRun(snapshot, true);
    } catch (const Error &e) {
        if (snapshotTaken) throw;
        lockProblem = e.message();
    }
    // a case on read-only media (or whose .nebula/ cannot hold the lock) is still checked, without the lock: no step can
    // be recorded where the lock cannot be taken either
    if (!snapshotTaken) {
        snapshot();
        notes << "checked without the case lock (" + lockProblem + "): a step recorded while it ran may show as a problem";
    }

    // the slow part, after the lock: the originals and the artifacts' files the snapshot vouched for
    for (const EvRehash &r : std::as_const(evRehash)) {
        QString problem;
        try {
            const QString actual = hashFile(r.file)["sha256"].toString();
            if (actual != r.sha256) problem = "sha256 changed: recorded " + r.sha256 + ", now " + actual;
        } catch (const Error &err) {
            problem = err.message();
        }
        if (problem.isEmpty()) continue;
        QJsonObject o = ev[r.index].toObject();
        o["ok"] = false;
        o["problem"] = problem;
        ev[r.index] = o;
        allOk = false;
    }
    for (const KeptRehash &r : std::as_const(keptRehash)) {
        QString problem;
        try {
            const QString actual = hashFile(r.file)["sha256"].toString();
            if (actual != r.sha256) problem = "changed since the harness kept it: its SHA-256 is " + actual + ", the record says " + r.sha256;
        } catch (const Error &err) {
            problem = err.message();
        }
        if (problem.isEmpty()) continue;
        QJsonObject o = kept[r.index].toObject();
        o["ok"] = false;
        o["problem"] = problem;
        kept[r.index] = o;
        allOk = false;
    }
    for (const DvRehash &r : std::as_const(dvRehash)) {
        // without hashing too: a file added to or removed from a sealed artifact shows by its name
        QString problem;
        try {
            const QString diff = manifestDiff(r.dir, r.manifest, hashFiles);
            if (!diff.isEmpty()) problem = "files or links changed, appeared or disappeared since it was " + r.event + " (compare with MANIFEST.sha256): " + diff;
        } catch (const Error &err) {
            problem = err.message();
        }
        if (problem.isEmpty()) continue;
        QJsonObject o = dv[r.index].toObject();
        o["ok"] = false;
        o["problem"] = problem;
        dv[r.index] = o;
        allOk = false;
    }

    // every problem in one list, each naming what it is about (the custody entry of the check lists them)
    QJsonArray problems;
    if (!chain["ok"].toBool()) problems << "custody chain: " + chain["problem"].toString();
    const auto addProblems = [&](const QJsonArray &a, const QString &what, const QString &key) {
        for (const QJsonValue &v : a)
            if (!v.toObject()["ok"].toBool(true)) problems << what + " " + v.toObject()[key].toString() + ": " + v.toObject()["problem"].toString();
    };
    addProblems(ev, "evidence", "id");
    addProblems(dv, "derived", "id");
    addProblems(sv, "state", "file");
    addProblems(fv, "finding", "id");
    addProblems(journals, "post-closure journal", "file");
    addProblems(kept, "kept result", "path");
    QJsonArray unfinished;
    for (const QJsonObject &u : std::as_const(started)) unfinished << u;
    QJsonObject out{{"ok", allOk}, {"chain", chain}, {"evidence", ev}, {"derived", dv}, {"state", sv}, {"findings", fv}, {"problems", problems},
                    {"unfinished", unfinished}, {"notes", notes}, {"kit_drift", kitDrift}, {"warnings", warnings}, {"checked", nowUtc()},
                    {"hashed_files", hashFiles}};
    if (!journals.isEmpty()) out["after_close"] = journals;
    if (!kept.isEmpty()) out["results"] = kept;
    return out;
}

// --- findings ---------------------------------------------------------------------------------------------------

namespace {
void checkRefs(const Case &c, const QJsonArray &refs) {
    for (const QJsonValue &v : refs) {
        const QString r = v.toString();
        if (r.startsWith("E-")) c.evidenceItem(r);
        else if (r.startsWith("D-")) c.derivedItem(r);
        else throw Error("evidence references are evidence (E-0001) or derived (D-0001) ids, not " + shown(r));
    }
}
void checkFindingFields(const QJsonObject &f) {
    if (f.contains("severity") && !kSeverities.contains(f["severity"].toString())) throw Error("severity is one of " + kSeverities.join(", "));
    if (f.contains("confidence") && !kConfidence.contains(f["confidence"].toString())) throw Error("confidence is one of " + kConfidence.join(", "));
}
// Who wrote a finding: its author and everyone whose update changed its content (findings older than this list:
// the author)
QStringList editorsOf(const QJsonObject &f) {
    QStringList l;
    for (const QString &e : toList(f["editors"])) l << Case::normalizeActor(e);
    const QString author = Case::normalizeActor(f["author"].toString());
    if (!author.isEmpty() && !l.contains(author)) l << author;
    return l;
}
QStringList editorPanesOf(const QJsonObject &f) {
    QStringList l = toList(f["editor_panes"]);
    if (!f["pane"].toString().isEmpty() && !l.contains(f["pane"].toString())) l << f["pane"].toString();
    l.removeAll(QString());
    return l;
}
} // namespace

QString Case::staleReview(const QJsonObject &f) const {
    if (f["status"].toString() != "verified") return {};
    QJsonObject review;
    const QJsonArray reviews = f["reviews"].toArray();
    for (qsizetype i = reviews.size() - 1; i >= 0 && review.isEmpty(); --i)
        if (reviews[i].toObject()["verdict"].toString() == "verified") review = reviews[i].toObject();
    if (!review.contains("content_sha256")) return {};   // reviewed before nebula recorded what a review saw
    if (contentHash(f) != review["content_sha256"].toString()) return "the finding changed after it was verified";
    for (const QJsonValue &v : review["cited"].toArray()) {
        const QJsonObject was = v.toObject();
        const QString id = was["id"].toString();
        try {
            if (id.startsWith("E-")) {
                if (evidenceItem(id)["sha256"].toString() != was["sha256"].toString()) return id + " is not what the review saw";
            } else {
                const QJsonObject d = derivedItem(id);
                if (d["status"].toString() != was["status"].toString() || d["manifest_sha256"].toString() != was["manifest_sha256"].toString())
                    return id + " is not what the review saw";
            }
        } catch (const Error &) {
            return id + " is no longer in the case";
        }
    }
    return {};
}

QJsonObject Case::addFinding(const QJsonObject &inRaw, const QString &actorIn, const QString &paneIn, const QString &sessionIn) {
    const QJsonObject in = written(*this, inRaw);
    if (in["title"].toString().trimmed().isEmpty()) throw Error("a finding needs a title");
    checkFindingFields(in);
    const QString actor = actorOf(actorIn);
    const QString pane = paneIn.trimmed();
    const QString session = sessionIn.trimmed();
    QJsonObject f;
    locked([&] {
        QJsonObject doc = readJson("findings.json");
        QJsonArray all = doc["findings"].toArray();
        QStringList ids;
        for (const QJsonValue &v : all) ids << v.toObject()["id"].toString();
        const QJsonArray refs = QJsonArray::fromStringList(toList(in["evidence"]));
        checkRefs(*this, refs);
        f = {{"id", nextId("F-", 3, ids)}, {"title", in["title"].toString().trimmed()}, {"summary", in["summary"].toString()},
             {"severity", in["severity"].toString("info")}, {"category", in["category"].toString()}, {"evidence", refs},
             // no confidence is made up for a finding that states none
             {"steps", QJsonArray::fromStringList(textList(in["steps"]))},
             {"confidence", in["confidence"].toString().isEmpty() ? QStringLiteral("unstated") : in["confidence"].toString()},
             {"hypothesis", in["hypothesis"].toString()}, {"impact", in["impact"].toString()}, {"recommendation", in["recommendation"].toString()},
             {"status", "draft"}, {"author", actor}, {"editors", QJsonArray{actor}}, {"created", nowUtc()}, {"reviews", QJsonArray()}};
        if (!pane.isEmpty()) {
            f["pane"] = pane;
            f["editor_panes"] = QJsonArray{pane};
        }
        if (!session.isEmpty()) {
            f["session"] = session;
            f["editor_sessions"] = QJsonArray{session};
        }
        all << f;
        doc["findings"] = all;
        QJsonObject logged{{"id", f["id"]}, {"title", f["title"]}, {"severity", f["severity"]}, {"evidence", refs}};
        if (!pane.isEmpty()) logged["pane"] = pane;
        if (!session.isEmpty()) logged["session"] = session;
        commitState("findings.json", doc, actor, "finding.added", logged);
    });
    return f;
}

QJsonObject Case::updateFinding(const QString &id, const QJsonObject &patchIn, const QString &actorIn, const QString &paneIn, const QString &sessionIn) {
    static const QStringList allowed{"title", "summary", "severity", "category", "evidence", "steps", "confidence", "hypothesis", "impact", "recommendation", "status"};
    const QJsonObject patch = written(*this, patchIn);
    checkFindingFields(patch);
    const QString actor = actorOf(actorIn);
    const QString pane = paneIn.trimmed();
    const QString session = sessionIn.trimmed();
    QJsonObject f;
    locked([&] {
        QJsonObject doc = readJson("findings.json");
        QJsonArray all = doc["findings"].toArray();
        int i = -1;
        f = findById(all, id, &i);
        if (i < 0) throw Error("no finding " + shown(id));
        bool contentChanged = false;
        for (auto it = patch.begin(); it != patch.end(); ++it) {
            if (!allowed.contains(it.key())) throw Error("a finding has no field " + it.key() + " (fields: " + allowed.join(", ") + ")");
            if (it.key() == "status") {
                const QString s = it.value().toString();
                // a verdict set here would pass the review gate by
                if (s == "verified" || s == "refuted" || s == "needs-work")
                    throw Refused("refused: status changes to draft or withdrawn here; verified, refuted and needs-work come from finding.review by a reviewer");
                if (s != "draft" && s != "withdrawn") throw Error("status is draft or withdrawn here (verified, refuted and needs-work come from finding.review)");
                f["status"] = s;
                continue;
            }
            QJsonValue v = it.value();
            if (it.key() == "evidence") v = QJsonArray::fromStringList(toList(v));
            if (it.key() == "steps") v = QJsonArray::fromStringList(textList(v));   // free text: never split at commas
            if (it.key() == "evidence") checkRefs(*this, v.toArray());
            if (f[it.key()] != v) contentChanged = true;
            f[it.key()] = v;
        }
        if (contentChanged) {
            // whoever changes what a finding says is one of its writers, and cannot be the one who checks it
            QStringList editors = editorsOf(f);
            if (!editors.contains(actor)) editors << actor;
            f["editors"] = QJsonArray::fromStringList(editors);
            if (!pane.isEmpty()) {
                QStringList panes = toList(f["editor_panes"]);
                if (!panes.contains(pane)) panes << pane;
                f["editor_panes"] = QJsonArray::fromStringList(panes);
            }
            if (!session.isEmpty()) {
                QStringList sessions = toList(f["editor_sessions"]);
                if (!sessions.contains(session)) sessions << session;
                f["editor_sessions"] = QJsonArray::fromStringList(sessions);
            }
        }
        // a reviewed finding that changes must be reviewed again: back among the drafts the reviewer lists, reworked
        // after needs-work too
        const QString was = f["status"].toString();
        if (contentChanged && (was == "verified" || was == "refuted" || was == "needs-work")) f["status"] = "draft";
        f["updated"] = nowUtc();
        all[i] = f;
        doc["findings"] = all;
        QJsonObject logged{{"id", id}, {"patch", patch}, {"status", f["status"]}, {"content_changed", contentChanged}};
        if (!pane.isEmpty()) logged["pane"] = pane;
        if (!session.isEmpty()) logged["session"] = session;
        commitState("findings.json", doc, actor, "finding.updated", logged);
    });
    return f;
}

QJsonObject Case::reviewFinding(const QString &id, const QString &verdict, const QString &notesIn, const QString &actorIn, const QString &paneIn,
                                const QString &sessionIn, const QString &parentSessionIn) {
    const QString notes = written(*this, notesIn);
    if (verdict != "verified" && verdict != "refuted" && verdict != "needs-work") throw Error("verdict is verified, refuted or needs-work");
    if (notes.trimmed().isEmpty()) throw Error("a review says why: notes are required (what you checked and how)");
    const QString actor = actorOf(actorIn);
    const QString pane = paneIn.trimmed();
    const QString session = sessionIn.trimmed(), parentSession = parentSessionIn.trimmed();
    QJsonObject f;
    locked([&] {
        QJsonObject doc = readJson("findings.json");
        QJsonArray all = doc["findings"].toArray();
        int i = -1;
        f = findById(all, id, &i);
        if (i < 0) throw Error("no finding " + shown(id));
        if (f["status"].toString() == "withdrawn")
            throw Error(id + " is withdrawn: its author sets it back to draft (finding.update status=draft) before it is reviewed");
        // the review gate: a refusal by the case's rules, recorded as such
        if (editorsOf(f).contains(actor))
            throw Refused("refused: a finding is reviewed by someone other than its author and the others who changed it (" + actor +
                          " wrote it): ask the reviewer role to check it");
        if (!pane.isEmpty() && editorPanesOf(f).contains(pane))
            throw Refused("refused: a finding is reviewed by someone other than its author: this call comes from pane " + pane + ", where it was written");
        // the harness's sessions: the one that wrote it, under any role name, and one that session started (an author
        // launching its own reviewer) are not independent
        const QStringList sessions = toList(f["editor_sessions"]);
        if (!session.isEmpty() && sessions.contains(session))
            throw Refused("refused: a finding is reviewed by someone other than its author: this call comes from the session that wrote it (" +
                          shown(session) + ")");
        if (!parentSession.isEmpty() && sessions.contains(parentSession))
            throw Refused("refused: a finding is reviewed by someone other than its author: this call comes from a session started by the one "
                          "that wrote it (" + shown(parentSession) + "). Ask the lead to have the reviewer check it");
        const QJsonArray refs = f["evidence"].toArray();
        if (verdict == "verified" && refs.isEmpty()) throw Error("a finding without evidence references cannot be verified");
        checkRefs(*this, refs);
        // what the review saw, so a later change to any of it shows
        QJsonArray cited;
        for (const QJsonValue &v : refs) {
            const QString r = v.toString();
            if (r.startsWith("E-")) {
                cited << QJsonObject{{"id", r}, {"sha256", evidenceItem(r)["sha256"]}};
            } else {
                const QJsonObject d = derivedItem(r);
                if (verdict == "verified" && (d["status"].toString() != "sealed" || d["failed"].toBool()))
                    throw Error(r + " is " + (d["failed"].toBool() ? QStringLiteral("failed") : d["status"].toString("open")) +
                                ": a finding is verified on sealed artifacts only (derived.seal it first), or it could change after the review");
                cited << QJsonObject{{"id", r}, {"status", d["status"]}, {"manifest_sha256", d["manifest_sha256"]}};
            }
        }
        QJsonObject review{{"reviewer", actor}, {"verdict", verdict}, {"notes", notes}, {"time", nowUtc()},
                           {"content_sha256", contentHash(f)}, {"cited", cited}};
        if (!pane.isEmpty()) review["pane"] = pane;
        if (!session.isEmpty()) review["session"] = session;
        QJsonArray reviews = f["reviews"].toArray();
        reviews << review;
        f["reviews"] = reviews;
        f["status"] = verdict;
        all[i] = f;
        doc["findings"] = all;
        QJsonObject logged{{"id", id}, {"verdict", verdict}, {"notes", notes}, {"content_sha256", review["content_sha256"]}};
        if (!pane.isEmpty()) logged["pane"] = pane;
        if (!session.isEmpty()) logged["session"] = session;
        commitState("findings.json", doc, actor, "finding.reviewed", logged);
        // the review tasks that name the finding follow (the reviewer keeps no books of its own); the review stands
        // whatever happens to that bookkeeping
        try {
            const QJsonArray updated = markReviewTasks(id, verdict, actor);
            if (!updated.isEmpty()) f["tasks_updated"] = updated;
        } catch (const std::exception &e) {
            f["tasks_problem"] = QString("the review is recorded, but the review tasks that name it were not updated: ") + e.what();
        }
    });
    return f;
}

QJsonArray Case::markReviewTasks(const QString &findingId, const QString &verdict, const QString &actor) {
    QJsonObject doc = readJson("tasks.json");
    QJsonArray all = doc["tasks"].toArray();
    QJsonArray updated;
    QList<QJsonObject> changes;
    for (qsizetype i = 0; i < all.size(); ++i) {
        QJsonObject t = all[i].toObject();
        const QString status = t["status"].toString();
        if (t["role"].toString().trimmed().toLower() != "reviewer" || status == "done" || status == "dropped") continue;
        const QStringList listed = toList(t["findings"]);
        if (!listed.contains(findingId)) continue;
        QJsonArray reviewed;
        QStringList have;
        for (const QJsonValue &v : t["reviewed"].toArray())
            if (v.toObject()["id"].toString() != findingId) {
                reviewed << v;
                have << v.toObject()["id"].toString();
            }
        reviewed << QJsonObject{{"id", findingId}, {"verdict", verdict}};
        have << findingId;
        t["reviewed"] = reviewed;
        QJsonObject details{{"id", t["id"]}, {"reviewed_by", findingId}, {"verdict", verdict}};
        bool all_ = true;
        for (const QString &fid : listed) all_ = all_ && have.contains(fid);
        if (all_) {
            QStringList result;
            for (const QString &fid : listed)
                for (const QJsonValue &v : reviewed)
                    if (v.toObject()["id"].toString() == fid) result << fid + " " + v.toObject()["verdict"].toString();
            t["status"] = "done";
            t["done_by"] = actor;
            t["result"] = result.join(", ");
            details["status"] = "done";
        }
        t["updated"] = nowUtc();
        all[i] = t;
        updated << t["id"];
        changes << details;
    }
    if (updated.isEmpty()) return updated;
    doc["tasks"] = all;
    // one state write; one entry for each task it changed, the first carrying the file's hash
    commitState("tasks.json", doc, actor, "task.updated", changes.first());
    for (qsizetype i = 1; i < changes.size(); ++i) logUnlocked(actor, "task.updated", loggable(*this, changes[i]));
    return updated;
}

QJsonArray Case::findings() const {
    QJsonArray out;
    for (const QJsonValue &v : readJson("findings.json")["findings"].toArray()) {
        QJsonObject f = v.toObject();
        const QString stale = staleReview(f);
        if (!stale.isEmpty()) {
            f["review_stale"] = true;
            f["review_stale_reason"] = stale;
        }
        out << f;
    }
    return out;
}

// --- tasks ------------------------------------------------------------------------------------------------------

QJsonObject Case::addTask(const QJsonObject &inRaw, const QString &actorIn) {
    const QJsonObject in = written(*this, inRaw);
    if (in["title"].toString().trimmed().isEmpty()) throw Error("a task needs a title");
    const QString actor = actorOf(actorIn);
    QJsonObject t;
    locked([&] {
        QJsonObject doc = readJson("tasks.json");
        QJsonArray all = doc["tasks"].toArray();
        QStringList ids;
        for (const QJsonValue &v : all) ids << v.toObject()["id"].toString();
        for (const QString &dep : toList(in["depends"]))
            if (!ids.contains(dep)) throw Error("depends on an unknown task: " + shown(dep));
        t = {{"id", nextId("T-", 3, ids)}, {"title", in["title"].toString().trimmed()}, {"role", in["role"].toString()},
             {"detail", in["detail"].toString()}, {"depends", QJsonArray::fromStringList(toList(in["depends"]))},
             {"status", "open"}, {"created_by", actor}, {"created", nowUtc()}};
        QJsonObject logged{{"id", t["id"]}, {"title", t["title"]}, {"role", t["role"]}};
        if (in.contains("findings")) {
            t["findings"] = QJsonArray::fromStringList(taskFindings(in["findings"]));
            logged["findings"] = t["findings"];
        }
        all << t;
        doc["tasks"] = all;
        commitState("tasks.json", doc, actor, "task.added", logged);
    });
    return t;
}

QJsonObject Case::updateTask(const QString &id, const QJsonObject &patchIn, const QString &actorIn) {
    static const QStringList allowed{"status", "result", "role", "detail", "title", "notes", "force", "reason", "findings"};
    const QJsonObject patch = written(*this, patchIn);
    static const QStringList statuses{"open", "claimed", "blocked", "done", "dropped"};
    const QString actor = actorOf(actorIn);
    const bool force = truthy(patch["force"]);
    // overriding the board (another's claim, the order of dependencies) is the lead's call
    if (force && actor != "lead" && actor != "examiner")
        throw Refused("refused: force=true is the lead's (or the examiner's), and this call is from " + actor + ": ask the lead");
    QJsonObject t;
    locked([&] {
        QJsonObject doc = readJson("tasks.json");
        QJsonArray all = doc["tasks"].toArray();
        int i = -1;
        t = findById(all, id, &i);
        if (i < 0) throw Error("no task " + shown(id));
        const QString to = patch["status"].toString();
        for (auto it = patch.begin(); it != patch.end(); ++it) {
            if (!allowed.contains(it.key())) throw Error("a task has no field " + it.key() + " (fields: " + allowed.join(", ") + ")");
            if (it.key() == "status" && !statuses.contains(it.value().toString())) throw Error("status is one of " + statuses.join(", "));
        }
        if (to == "dropped" && patch["reason"].toString().trimmed().isEmpty()) throw Error("a dropped task says why: reason= is required");
        QJsonObject details{{"id", id}, {"patch", patch}};
        // a claim is exclusive: while someone holds a task (claimed, or blocked by them), nobody else changes it, its
        // status or anything it says, unless the lead takes it over (recorded)
        const QString holder = normalizeActor(t["claimed_by"].toString());
        const QString current = t["status"].toString();
        if (!holder.isEmpty() && holder != actor && (current == "claimed" || current == "blocked")) {
            if (!force) {
                // the lead (or the examiner) is the one who decides that: told how, not sent to ask itself
                if (actor == "lead" || actor == "examiner")
                    throw Refused("refused: " + id + " is " + current + " by " + holder + ": it is " + holder + "'s. As the " + actor +
                                  " you can take it with force=true (recorded, with whom it was taken from)");
                throw Refused("refused: " + id + " is " + current + " by " + holder + ", so it is theirs to change. Ask the lead if it should change hands");
            }
            details["taken_over_from"] = holder;
        }
        // the board's order: nothing is claimed or finished before what it depends on is done
        if ((to == "claimed" || to == "done") && !force) {
            QStringList waiting;
            for (const QString &dep : toList(t["depends"])) {
                const QJsonObject d = findById(all, dep, nullptr);
                if (d["status"].toString() != "done") waiting << dep + " (" + d["status"].toString("missing") + ")";
            }
            if (!waiting.isEmpty()) throw Error(id + " depends on " + waiting.join(", ") + ", not done yet (ask the lead if it should go ahead anyway)");
        }
        for (auto it = patch.begin(); it != patch.end(); ++it)
            if (it.key() != "force") t[it.key()] = it.value();
        if (patch.contains("findings")) t["findings"] = QJsonArray::fromStringList(taskFindings(patch["findings"]));
        if (to == "claimed") t["claimed_by"] = actor;
        // whoever is stuck on a task holds it, like a claim, until it is done, dropped or back on the board
        if (to == "blocked" && (holder.isEmpty() || force)) t["claimed_by"] = actor;
        if (to == "open") t.remove("claimed_by");   // back on the board: nobody's
        if (to == "done") t["done_by"] = actor;
        if (to == "dropped") {
            t["dropped_by"] = actor;
            details["reason"] = patch["reason"].toString().trimmed();
        }
        t["updated"] = nowUtc();
        all[i] = t;
        doc["tasks"] = all;
        commitState("tasks.json", doc, actor, "task.updated", details);
    });
    return t;
}

QJsonArray Case::tasks() const { return readJson("tasks.json")["tasks"].toArray(); }

QStringList Case::taskFindings(const QJsonValue &v) const {
    QStringList ids, known;
    for (const QJsonValue &f : readJson("findings.json")["findings"].toArray()) known << f.toObject()["id"].toString();
    for (const QString &raw : toList(v)) {
        const QString id = raw.trimmed();
        if (id.isEmpty() || ids.contains(id)) continue;
        if (!known.contains(id)) throw Error("findings= names " + shown(id) + ", which is no finding of this case (finding_list shows them)");
        ids << id;
    }
    return ids;
}

// --- timeline ---------------------------------------------------------------------------------------------------

QJsonObject Case::addEvent(const QJsonObject &inRaw, const QString &actorIn) {
    const QJsonObject in = written(*this, inRaw);
    const QString time = in["time"].toString().trimmed();
    QDateTime t;
    // without an offset Qt reads the time in this machine's zone: the same log line would land on different instants
    if (!offsetTime(time, &t))
        throw Error("time must be ISO 8601 with a date, a time and its offset (2026-12-17T14:03:00Z, 2026-12-17T11:03:00-03:00), not '" + shown(time) +
                    "': without an offset the time depends on the machine that reads it");
    if (in["description"].toString().trimmed().isEmpty()) throw Error("an event needs a description");
    const QString actor = actorOf(actorIn);
    // one source, or several: a list, or ids separated by commas
    QStringList sources;
    for (const QString &x : toList(in["source"]))
        if (!x.trimmed().isEmpty() && !sources.contains(x.trimmed())) sources << x.trimmed();
    const QString src = sources.join(", ");
    QJsonObject e;
    locked([&] {
        checkRefs(*this, QJsonArray::fromStringList(sources));
        QJsonObject doc = readJson("timeline.json");
        QJsonArray all = doc["events"].toArray();
        QStringList ids;
        for (const QJsonValue &v : all) ids << v.toObject()["id"].toString();
        e = {{"id", nextId("V-", 4, ids)}, {"time", time}, {"utc", t.toString(Qt::ISODateWithMs)}, {"description", in["description"].toString()},
             {"source", src}, {"kind", in["kind"].toString()}, {"added_by", actor}};
        if (sources.size() > 1) e["sources"] = QJsonArray::fromStringList(sources);
        all << e;
        doc["events"] = all;
        commitState("timeline.json", doc, actor, "timeline.added", {{"id", e["id"]}, {"time", e["utc"]}, {"source", src}});
    });
    return e;
}

QJsonArray Case::timeline() const {
    QJsonArray a = readJson("timeline.json")["events"].toArray();
    QList<QJsonObject> l;
    for (const QJsonValue &v : a) l << v.toObject();
    std::stable_sort(l.begin(), l.end(), [](const QJsonObject &x, const QJsonObject &y) { return x["utc"].toString() < y["utc"].toString(); });
    QJsonArray out;
    for (const QJsonObject &o : l) out << o;
    return out;
}

// --- state, key and summary -------------------------------------------------------------------------------------

QJsonObject Case::state() const { return readJson(".nebula/state.json"); }

void Case::setState(const QString &key, const QJsonValue &value) {
    locked([&] {
        QJsonObject s = state();
        if (value.isNull() || value.isUndefined()) s.remove(key);
        else s[key] = value;
        writeJson(".nebula/state.json", s);   // refuses a link
    });
}

QByteArray Case::secretKey() const {
    const QString file = path(".nebula/secret.key");
    const auto read = [&]() -> QByteArray {
        // a key read through a link could be one chosen elsewhere, making the case's fingerprints guessable
        if (!linkBelow(m_dir, ".nebula/secret.key").isEmpty()) throw Refused("refused: .nebula/secret.key is a link, which is not followed: tell the lead");
        QFile f(file);
        if (!f.open(QIODevice::ReadOnly)) return {};
        const QByteArray k = f.read(64);
        return k.size() == 32 ? k : QByteArray();
    };
    QByteArray key = read();
    if (!key.isEmpty()) return key;
    locked([&] {
        key = read();
        if (!key.isEmpty()) return;
        quint32 words[8];
        QRandomGenerator::system()->fillRange(words);
        const QByteArray fresh(reinterpret_cast<const char *>(words), sizeof words);
        // made owner-only from the start, and moved into place whole
        const QString tmp = file + ".new";
        QFile::remove(tmp);
        QFile f(tmp);
        if (!f.open(QIODevice::WriteOnly | QIODevice::NewOnly, QFileDevice::ReadOwner | QFileDevice::WriteOwner) || f.write(fresh) != fresh.size() || !f.flush())
            throw Error("cannot write " + tmp + ": " + f.errorString());
        f.close();
        QFile::remove(file);   // one cut short by a crash
        if (!QFile::rename(tmp, file)) throw Error("cannot write " + file);
        key = fresh;
    });
    return key;
}

// --- the register of masked values ------------------------------------------------------------------------------

namespace {
constexpr qint64 kMaxRegister = 64 << 20;   // about two million entries
} // namespace

struct Case::Redaction::Shared {
    Patterns::Register reg;
    int depth = 0;
};

namespace {
// The register file's entries, added to reg; never read through a link (one leading elsewhere could make the case
// mask what another file says)
void readRegisterFile(const QString &dir, Patterns::Register &reg) {
    if (!linkBelow(dir, ".nebula/register").isEmpty()) return;
    QFile f(dir + "/.nebula/register");
    if (f.size() > kMaxRegister || !f.open(QIODevice::ReadOnly)) return;
    reg.read(f.readAll());
}

// Appends what reg added since the last call to the register file, in whole lines (O_APPEND: agents in other
// processes append theirs to the same file); never through a link
void keepRegisterFile(const QString &dir, Patterns::Register &reg) noexcept {
    try {
        const QByteArray lines = reg.takeAdded();
        if (lines.isEmpty() || !linkBelow(dir, ".nebula/register").isEmpty()) return;
        QDir().mkpath(dir + "/.nebula");
        QFile f(dir + "/.nebula/register");
        if (!f.open(QIODevice::WriteOnly | QIODevice::Append, QFileDevice::ReadOwner | QFileDevice::WriteOwner)) return;
        f.write(lines);
        f.close();
    } catch (...) {
        // the masks in the records stand; only later records lose the extra masking of these values
    }
}
} // namespace

void Case::keepRegister() const noexcept {
    if (m_redaction) keepRegisterFile(m_dir, m_redaction->reg);
}

Case::Redaction::Redaction(const Case &c) {
    if (!c.m_redaction) c.m_redaction = std::make_shared<Shared>();
    m_shared = c.m_redaction;
    m_dir = c.m_dir;
    if (m_shared->depth++ > 0) return;   // the outer one is in force on this thread
    QByteArray key;
    try {
        key = c.secretKey();
    } catch (const std::exception &) {
        // masked all the same, under this process's key: only the fingerprints no longer match other entries
    }
    if (key.isEmpty()) return;
    readRegisterFile(m_dir, m_shared->reg);
    m_keys = std::make_unique<Patterns::KeyScope>(key, &m_shared->reg);
}

Case::Redaction::~Redaction() {
    if (m_keys) keepRegisterFile(m_dir, m_shared->reg);
    m_keys.reset();
    --m_shared->depth;
}

const QString Case::kFoundCredentialsRule = QStringLiteral("Credentials found in evidence may be used");

bool Case::isFoundCredentialsRule(const QString &rule) {
    const QString r = rule.simplified().toLower(), words = kFoundCredentialsRule.toLower();
    return r.startsWith(words) && (r.size() == words.size() || !r[words.size()].isLetterOrNumber());
}

bool Case::allowsFoundCredentials() const {
    for (const QJsonValue &v : scope()["rules"].toArray())
        if (isFoundCredentialsRule(v.toString())) return true;
    return false;
}

const QString Case::kLeadsRule = QStringLiteral("Leads may be requested");

bool Case::isLeadsRule(const QString &rule) {
    const QString r = rule.simplified().toLower(), words = kLeadsRule.toLower();
    return r.startsWith(words) && (r.size() == words.size() || !r[words.size()].isLetterOrNumber());
}

bool Case::allowsLeads() const {
    for (const QJsonValue &v : scope()["rules"].toArray())
        if (isLeadsRule(v.toString())) return true;
    return false;
}

QByteArray Case::sealedFile(const QString &id, const QString &rel, qint64 max) const {
    const QString dir = derivedDir(id);
    const QString base = QDir(m_dir).relativeFilePath(dir);
    for (const QString &r : {base, base + "/derived.json", base + "/MANIFEST.sha256", base + "/" + rel})
        if (const QString l = linkBelow(m_dir, r); !l.isEmpty()) throw Error(shown(l) + " is a link, which is not followed");
    const Index idx = index();
    const auto it = idx.sealed.constFind(id);
    if (it == idx.sealed.constEnd()) throw Error(id + " is not sealed (the custody log has no derived.sealed entry for it)");
    if (sha256Hex(readAll(dir + "/derived.json")) != it->first) throw Error(id + "'s derived.json changed since it was sealed");
    const QByteArray manifest = readAll(dir + "/MANIFEST.sha256");
    if (sha256Hex(manifest) != it->second) throw Error(id + "'s MANIFEST.sha256 changed since it was sealed");
    const QString line = parseManifest(manifest).value(rel);
    if (!line.startsWith("sha:")) throw Error(shown(rel) + " is not a file of " + id + "'s manifest");
    const QFileInfo fi(dir + "/" + rel);
    if (!fi.isFile() || fi.size() > max) throw Error(shown(rel) + " of " + id + " is not a regular file of at most " + QString::number(max) + " bytes");
    const QByteArray data = readAll(dir + "/" + rel);
    if (sha256Hex(data) != line.mid(4)) throw Error(shown(rel) + " of " + id + " changed since it was sealed");
    return data;
}

QJsonObject Case::secretPlaces(bool all) const {
    const Patterns::Register *reg = Patterns::registerInForce();
    constexpr int kShown = 200;                      // places listed; the count goes on
    constexpr qint64 kFileMax = 32 << 20, kTotalMax = 512 << 20;
    QJsonArray places, skipped;
    QHash<QString, QJsonObject> values;              // fingerprint -> {fp, length, found, places}
    QStringList valueOrder;
    int total = 0, files = 0;
    qint64 bytes = 0;
    const auto rel = [&](const QString &abs) { return QDir(m_dir).relativeFilePath(abs); };
    const auto add = [&](QJsonObject place, const Patterns::RegisterHit &h) {
        const bool found = reg->lookup(h.fingerprint, h.valueLength) == 2;
        place["fp"] = h.fingerprint.left(8);
        place["length"] = h.valueLength;
        place["match"] = h.prefix ? QStringLiteral("prefix") : QStringLiteral("value");
        if (all) place["found"] = found;
        ++total;
        if (places.size() < kShown) places << place;
        const QString key = h.fingerprint + '/' + QString::number(h.valueLength);
        if (!values.contains(key)) {
            values[key] = QJsonObject{{"fp", h.fingerprint.left(8)}, {"length", h.valueLength}, {"found", found}, {"places", 0}};
            valueOrder << key;
        }
        values[key]["places"] = values[key]["places"].toInt() + 1;
    };
    // a file's bytes, once it is known to be one the check reads: below the case, no link on the way, a regular file,
    // not too large, text
    const auto readText = [&](const QString &abs, QString *text) {
        const QString r = rel(abs);
        const QFileInfo fi(abs);
        if (!linkBelow(m_dir, r).isEmpty()) {
            skipped << QJsonObject{{"file", r}, {"why", "a link, which is not followed"}};
            return false;
        }
        if (!fi.isFile()) return false;
        if (fi.size() > kFileMax || bytes + fi.size() > kTotalMax) {
            skipped << QJsonObject{{"file", r}, {"why", QString("too large to read here (%1 bytes)").arg(fi.size())}};
            return false;
        }
        bool ok = false;
        const QByteArray data = readAll(abs, &ok);
        if (!ok) {
            skipped << QJsonObject{{"file", r}, {"why", "cannot be read"}};
            return false;
        }
        if (data.left(65536).contains('\0')) return false;   // not text: a tool's binary output
        ++files;
        bytes += data.size();
        *text = QString::fromUtf8(data);
        return true;
    };
    // a text file: places by line (and seq, for a log of entries)
    const auto textFile = [&](const QString &abs, bool entries) {
        QString text;
        if (!readText(abs, &text)) return;
        const QList<Patterns::RegisterHit> hits = Patterns::registeredIn(text, !all);
        int line = 1, pos = 0;
        for (const Patterns::RegisterHit &h : hits) {
            for (; pos < h.offset; ++pos)
                if (text[pos] == '\n') ++line;
            QJsonObject place{{"file", rel(abs)}, {"line", line}};
            if (entries) {
                // an entry's own seq is near the end of its line: ..."prev":"<hash>","seq":12,"time":"..."}
                static const QRegularExpression seq("\"seq\":(\\d+),\"time\":\"[^\"]*\"\\}\\s*$");
                qsizetype end = text.indexOf('\n', h.offset);
                if (end < 0) end = text.size();
                const auto m = seq.matchView(QStringView(text).mid(std::max<qsizetype>(0, end - 120), std::min<qsizetype>(end, 120)));
                if (m.hasMatch()) place["seq"] = m.captured(1).toInt();
            }
            add(place, h);
        }
    };
    // a JSON file: places by field (array items named by their id when they have one)
    const auto jsonFile = [&](const QString &abs) {
        QString text;
        if (!readText(abs, &text)) return;
        const QJsonDocument doc = QJsonDocument::fromJson(text.toUtf8());
        if (doc.isNull()) {
            // not JSON (edited by hand?): read as text
            for (const Patterns::RegisterHit &h : Patterns::registeredIn(text, !all)) add(QJsonObject{{"file", rel(abs)}, {"field", "(the file, which is not JSON)"}}, h);
            return;
        }
        std::function<void(const QJsonValue &, const QString &)> walk = [&](const QJsonValue &v, const QString &path) {
            if (v.isString()) {
                for (const Patterns::RegisterHit &h : Patterns::registeredIn(v.toString(), !all)) add(QJsonObject{{"file", rel(abs)}, {"field", path}}, h);
            } else if (v.isArray()) {
                const QJsonArray a = v.toArray();
                for (int i = 0; i < a.size(); ++i) {
                    const QString id = a[i].toObject()["id"].toString();
                    walk(a[i], path + (path.isEmpty() ? "" : ".") + (id.isEmpty() || id.size() > 40 ? QString::number(i) : id));
                }
            } else if (v.isObject()) {
                const QJsonObject o = v.toObject();
                for (auto it = o.begin(); it != o.end(); ++it) {
                    for (const Patterns::RegisterHit &h : Patterns::registeredIn(it.key(), !all))
                        add(QJsonObject{{"file", rel(abs)}, {"field", path + (path.isEmpty() ? "" : ".") + "(a key)"}}, h);
                    walk(it.value(), path + (path.isEmpty() ? "" : ".") + it.key());
                }
            }
        };
        walk(doc.isArray() ? QJsonValue(doc.array()) : QJsonValue(doc.object()), QString());
    };
    const auto tree = [&](const QString &dirRel, const std::function<void(const QString &)> &fn) {
        if (!linkBelow(m_dir, dirRel).isEmpty()) {
            skipped << QJsonObject{{"file", dirRel + "/"}, {"why", "a link, which is not followed"}};
            return;
        }
        QStringList found;
        // no link is followed: a link inside the folder is listed by its own name and skipped by readText
        for (QDirIterator it(path(dirRel), QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot, QDirIterator::Subdirectories); it.hasNext();) found << it.next();
        found.sort();
        for (const QString &f : found) fn(f);
    };

    QJsonObject out;
    if (!reg || reg->isEmpty()) {
        out["register"] = QJsonObject{{"values", 0}, {"found", 0}, {"prefixes", 0}};
    } else {
        out["register"] = QJsonObject{{"values", int(reg->size())}, {"found", int(reg->foundCount())}, {"prefixes", int(reg->prefixCount())}};
        for (const QString &f : kStateFiles) jsonFile(path(f));
        for (const char *d : {"notes", "work", "reports"})
            tree(d, [&](const QString &f) { f.endsWith(".json") ? jsonFile(f) : textFile(f, false); });
        // derived: each artifact's record, and what the team wrote into the artifacts it began itself (derived.begin);
        // what tools made from evidence holds its values by nature
        QSet<QString> byHand;
        for (const QJsonValue &v : custody(0)) {
            const QJsonObject e = v.toObject(), d = e["details"].toObject();
            if (e["action"].toString() == "derived.begin" && d["outcome"].toString() == "ok") byHand.insert(d["result"].toObject()["id"].toString());
        }
        if (linkBelow(m_dir, "derived").isEmpty())
            for (const QString &d : idDirs(path("derived"), derivedDirRe())) {
                const QString id = derivedDirRe().match(d).captured(1);
                jsonFile(path("derived/" + d + "/derived.json"));
                if (byHand.contains(id))
                    tree("derived/" + d, [&](const QString &f) {
                        const QString name = QFileInfo(f).fileName();
                        if (QFileInfo(f).absolutePath() == path("derived/" + d) && (name == "derived.json" || name == "MANIFEST.sha256")) return;
                        f.endsWith(".json") ? jsonFile(f) : textFile(f, false);
                    });
            }
        textFile(path("custody.log"), true);
        if (linkBelow(m_dir, ".nebula").isEmpty())
            for (const QString &j : QDir(path(".nebula")).entryList({"after-close*.log"}, QDir::Files | QDir::Hidden, QDir::Name)) textFile(path(".nebula/" + j), true);
    }
    QJsonArray valueList;
    for (const QString &k : valueOrder) valueList << values[k];
    out["places"] = places;
    out["places_total"] = total;
    out["truncated"] = total > places.size();
    out["values"] = valueList;
    out["clean"] = total == 0;
    out["checked"] = QJsonObject{{"files", files}, {"bytes", bytes}};
    if (!skipped.isEmpty()) out["skipped"] = skipped;
    out["note"] = !reg || reg->isEmpty()
                      ? QStringLiteral("the case's register is empty: no credential has been found in evidence yet, so there is nothing to look for")
                      : total == 0 ? QStringLiteral("no credential found in evidence appears in clear in the state files, notes/, work/, reports/, the "
                                                    "derived records, the artifacts begun by hand, the custody log or the post-closure journals")
                                   : QString("%1 place(s) hold a credential found in evidence (or a prefix of one) in clear. Each is named by the value's "
                                             "fingerprint and length, as nebula's masks show it: never type the value, or part of it, to look for it. "
                                             "Text you wrote: change it to the mask. A place in the custody log is what a step recorded before nebula "
                                             "knew the value: tell the lead, it cannot be changed")
                                         .arg(total);
    return out;
}

QJsonObject Case::adoptState(const QString &file, const QString &reasonIn, const QString &actor) {
    if (!kStateFiles.contains(file)) throw Error("case.adopt_state takes one of the state files: " + kStateFiles.join(", "));
    const QString reason = reasonIn.trimmed();
    if (reason.isEmpty()) throw Error("say why the file is taken into the record: reason= is required");
    QJsonObject out;
    locked([&] {
        refuseWhenClosed("adopting a state file");
        refuseLinks(m_dir, file);
        bool exists = false;
        const QByteArray found = readAll(path(file), &exists);
        const Index idx = index();
        const QString recorded = stateMismatch(file, found, exists, idx.state, idx.hasScope, idx.scopeAfter);
        if (recorded.isEmpty()) throw Error(file + " matches the custody log: there is nothing to adopt");
        const bool scopeFile = file == "scope.json";
        if (!exists && !scopeFile) throw Error(file + " is missing: put it back from a copy (case.verify names the SHA-256 it must have)");
        if (scopeFile && !idx.hasScope) throw Error("the custody log records no scope to put back");
        const QString foundHash = exists ? sha256Hex(found) : QStringLiteral("missing");
        QJsonObject details{{"file", file}, {"reason", reason}, {"recorded_sha256", recorded}, {"found_sha256", foundHash}};
        // the version found is kept, whatever happens to the file next
        QString kept;
        if (exists) {
            kept = ".nebula/adopted/" + QDateTime::currentDateTimeUtc().toString("yyyyMMdd'T'HHmmsszzz'Z'") + "-" + file;
            refuseLinks(m_dir, ".nebula/adopted");
            if (!QDir().mkpath(path(".nebula/adopted"))) throw Error("cannot create " + path(".nebula/adopted"));
            QFile k(path(kept));
            if (!k.open(QIODevice::WriteOnly | QIODevice::NewOnly) || k.write(found) != found.size() || !k.flush())
                throw Error("cannot keep a copy in " + path(kept) + ": " + k.errorString());
            k.close();
            makeReadOnly(path(kept));
            details["kept"] = kept;
            details["kept_sha256"] = foundHash;
        }
        // the scope is never taken from a file edited outside nebula: the one the custody log recorded is put back
        QByteArray now = found;
        if (scopeFile) {
            now = indented(idx.scopeAfter);
            writeBytes(m_dir, file, now);
        }
        details["restored"] = scopeFile;
        details["state_sha256"] = QJsonObject{{file, sha256Hex(now)}};
        try {
            logUnlocked(actor, "state.adopted", loggable(*this, details));
        } catch (...) {
            if (scopeFile) {
                try {
                    if (exists) writeBytes(m_dir, file, found);
                } catch (const Error &) {
                }
            }
            throw;
        }
        out = details;
        out.remove("state_sha256");
    });
    return out;
}

QJsonObject Case::summary() const {
    QJsonObject byStatus, bySeverity, tasksBy;
    for (const QJsonValue &v : readJson("findings.json")["findings"].toArray()) {
        const QJsonObject f = v.toObject();
        byStatus[f["status"].toString()] = byStatus[f["status"].toString()].toInt() + 1;
        if (f["status"].toString() != "refuted" && f["status"].toString() != "withdrawn")
            bySeverity[f["severity"].toString()] = bySeverity[f["severity"].toString()].toInt() + 1;
    }
    for (const QJsonValue &v : tasks()) tasksBy[v.toObject()["status"].toString()] = tasksBy[v.toObject()["status"].toString()].toInt() + 1;
    QFile f(path("custody.log"));
    int entries = 0;
    if (f.open(QIODevice::ReadOnly)) entries = int(f.readAll().count('\n'));
    const QString authProblem = authorizationProblem();
    QJsonObject out{{"evidence", evidence().size()}, {"derived", derived().size()}, {"findings", byStatus}, {"severity", bySeverity},
                    {"tasks", tasksBy}, {"events", readJson("timeline.json")["events"].toArray().size()}, {"custody_entries", entries},
                    {"custody_head", custodyHead()}, {"authorized", authProblem.isEmpty()}, {"authorization_problem", authProblem}};
    // a closed case: where its record ends, and what was recorded apart since (see kAfterCloseFile)
    if (readJson("case.json")["status"].toString() == "closed") {
        const QJsonObject head = QJsonDocument::fromJson(lastLine(path("custody.log"))).object();
        QJsonObject closed{{"custody_ends_at", QJsonObject{{"seq", head["seq"]}, {"hash", head["hash"]}}}};
        const QJsonArray after = afterClose();
        closed["after_close_entries"] = after.size();
        if (!after.isEmpty()) {
            const QJsonObject l = after.last().toObject();
            closed["after_close_last"] = QJsonObject{{"seq", l["seq"]}, {"time", l["time"]}, {"actor", l["actor"]}, {"action", l["action"]},
                                                     {"outcome", l["details"].toObject()["outcome"]}};
        }
        closed["note"] = "the case is closed: its custody log ends at custody_ends_at, the head to quote; what still ran since is in the "
                         "post-closure journal (" + kAfterCloseFile + ", case.custody after_close=true), apart from the closed record";
        out["closed"] = closed;
    }
    return out;
}

} // namespace Fx
