#include "report.h"
#include "paths.h"
#include "case.h"
#include "fx.h"
#include "patterns.h"
#include "platform.h"
#include "runner.h"
#include "views/viewengine.h"
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QMap>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>

#ifndef NEBULA_VERSION
#define NEBULA_VERSION "dev"
#endif
// The exact source this binary was built from (git describe, "-dirty" for a tree with changes): ISO/IEC 27041 asks a
// report to identify the tools that made it, and a version number alone does not.
#ifndef NEBULA_BUILD
#define NEBULA_BUILD "unknown"
#endif

namespace Fx {

// --- escaping ---------------------------------------------------------------------------------------------------

namespace Report {

QString clean(const QString &s) {
    QString out;
    out.reserve(s.size());
    for (qsizetype i = 0; i < s.size(); ++i) {
        const QChar c = s[i];
        const char16_t u = c.unicode();
        if (u == '\r') {
            if (i + 1 < s.size() && s[i + 1] == '\n') continue;
            out += '\n';
        } else if (u == '\n' || u == '\t') {
            out += c;
        } else if (c.isHighSurrogate() && i + 1 < s.size() && s[i + 1].isLowSurrogate()) {
            out += c;
            out += s[++i];
        } else if (u < 0x20 || (u >= 0x7f && u <= 0x9f) || (u >= 0x202a && u <= 0x202e) || (u >= 0x2066 && u <= 0x2069) ||
                   u == 0xfeff || u == 0xfffe || u == 0xffff || c.isSurrogate()) {
            // invisible controls, and bidi overrides that would let a title reorder what the reader sees
            out += QChar(0xfffd);
        } else {
            out += c;
        }
    }
    return out;
}

namespace {

// How many fields the document being rendered cut (each says so where it is cut; the count goes into the answer)
thread_local int t_cuts = 0;

constexpr char16_t kEllipsis = 0x2026;

// The part of one of nebula's masks from its ellipsis on: "…(20 chars, fp 3f2a9c1b)", also as people copy it, without
// the fingerprint or with a longer one
const QRegularExpression &maskTail() {
    static const QRegularExpression re(QStringLiteral(u"…\\((\\d{1,9}) chars(?:, fp [0-9a-f]{1,16})?\\)"));
    return re;
}

// The same cut short at the very end of a text by a length limit: "…(20 chars, fp 3f…", "…(2"
const QRegularExpression &cutMaskTail() {
    static const QRegularExpression re(QStringLiteral(u"…\\((\\d{1,9})?[ ,a-z0-9]{0,24}…?\\z"));
    return re;
}

// How many leading characters a mask shows of a value of n characters (Patterns::mask)
qsizetype leadLength(qsizetype n) { return n >= 20 ? 4 : n >= 12 ? 2 : n >= 8 ? 1 : 0; }

struct MaskToken {
    qsizetype start, tail, end;   // the lead, the ellipsis, one past the end
    qsizetype n;                  // the length it states; -1 when the cut took it
};

// The masks in a text, each with the leading characters it shows (as many as its length says, never across
// whitespace or into the mask before it)
QList<MaskToken> maskTokens(const QString &s) {
    QList<MaskToken> out;
    if (!s.contains(QChar(kEllipsis))) return out;
    qsizetype previousEnd = 0;
    const auto add = [&](qsizetype tail, qsizetype end, qsizetype n) {
        const qsizetype want = n < 0 ? 4 : leadLength(n);
        qsizetype lead = 0;
        while (lead < want && tail - lead - 1 >= previousEnd && !s[tail - lead - 1].isSpace() && s[tail - lead - 1] != QChar(kEllipsis)) ++lead;
        out << MaskToken{tail - lead, tail, end, n};
        previousEnd = end;
    };
    for (auto it = maskTail().globalMatch(s); it.hasNext();) {
        const auto m = it.next();
        if (m.capturedStart() < previousEnd) continue;
        add(m.capturedStart(), m.capturedEnd(), m.captured(1).toLongLong());
    }
    const auto m = cutMaskTail().match(s, previousEnd);
    if (m.hasMatch()) {
        // "…(2" may be the start of "…(20 chars": a length the cut reached the end of is not known
        const bool whole = m.capturedLength(1) > 0 && m.capturedEnd(1) < m.capturedEnd() && s[m.capturedEnd(1)] == ' ';
        add(m.capturedStart(), m.capturedEnd(), whole ? m.captured(1).toLongLong() : -1);
    }
    return out;
}

// Masks protected from being masked again: each one's tail becomes a mask in the exact form Patterns writes (which
// redaction leaves as it is, its lead included), with a fingerprint that names it; restore() puts the original back.
// A record is redacted where it is written (custody, tool output) and again here, and what reaches the report is
// often cut short by a length limit: masking such a mask again would print a wrong length and the fingerprint of
// the mask, which matches nothing.
class Masks {
public:
    QString protect(const QString &s) {
        const QList<MaskToken> tokens = maskTokens(s);
        if (tokens.isEmpty()) return s;
        QString out;
        qsizetype pos = 0;
        for (const MaskToken &t : tokens) {
            const qsizetype lead = t.tail - t.start;
            // the length must give this lead, or the placeholder would not be read as a mask with it (a lead of 3 is
            // taken as 2: the character before stays text, as it was)
            const qsizetype n = t.n >= 0 && leadLength(t.n) == lead ? t.n : lead >= 4 ? 20 : lead >= 2 ? 12 : lead == 1 ? 8 : 1;
            const QString placeholder = QString(QChar(kEllipsis)) + QString("(%1 chars, fp %2)").arg(n).arg(QString::number(m_next++, 16).rightJustified(8, '0').right(8));
            out += QStringView(s).mid(pos, t.tail - pos);
            out += placeholder;
            m_tails.insert(placeholder, s.mid(t.tail, t.end - t.tail));
            pos = t.end;
        }
        out += QStringView(s).mid(pos);
        return out;
    }
    QString restore(const QString &s) const {
        if (m_tails.isEmpty() || !s.contains(QChar(kEllipsis))) return s;
        QString out;
        qsizetype pos = 0;
        for (auto it = maskTail().globalMatch(s); it.hasNext();) {
            const auto m = it.next();
            const auto found = m_tails.constFind(m.captured(0));
            if (found == m_tails.cend()) continue;
            out += QStringView(s).mid(pos, m.capturedStart() - pos);
            out += *found;
            pos = m.capturedEnd();
        }
        out += QStringView(s).mid(pos);
        return out;
    }
    QJsonValue protect(const QJsonValue &v) { return walk(v, [this](const QString &s) { return protect(s); }); }
    QJsonValue restore(const QJsonValue &v) const { return walk(v, [this](const QString &s) { return restore(s); }); }
    bool any() const { return !m_tails.isEmpty(); }

private:
    template <typename F> static QJsonValue walk(const QJsonValue &v, const F &f) {
        if (v.isString()) return f(v.toString());
        if (v.isArray()) {
            QJsonArray a;
            for (const QJsonValue &x : v.toArray()) a << walk(x, f);
            return a;
        }
        if (v.isObject()) {
            QJsonObject o = v.toObject();
            for (auto it = o.begin(); it != o.end(); ++it) it.value() = walk(it.value(), f);
            return o;
        }
        return v;
    }
    QHash<QString, QString> m_tails;
    quint32 m_next = QRandomGenerator::global()->generate();
};

QString cut(const QString &s, int maxChars) {
    if (maxChars <= 0 || s.size() <= maxChars) return s;
    const QString kept = leftOf(s, maxChars);
    ++t_cuts;
    return kept + QString(" … [%1 more characters in the report's JSON]").arg(s.size() - kept.size());
}

// Backslash escapes of ASCII punctuation are always literal in CommonMark, so escaping more than needed is harmless
// and escaping less is not. These characters start inline syntax: code, emphasis, links and images (with the [ of
// a citation), autolinks, headings, tables, strikethrough, TeX math ($), entities, and the escape itself.
QString escapeLine(const QString &line) {
    static const QString special = QStringLiteral("\\`*_[]<>#|~$&");
    QString out;
    out.reserve(line.size() + 8);
    for (const QChar c : line) {
        if (special.contains(c)) out += '\\';
        out += c;
    }
    // syntax that only counts at the start of a line: list items, thematic breaks, setext underlines, ordered lists
    static const QRegularExpression ordered("^(\\d{1,9})([.)])");
    if (out.startsWith('-') || out.startsWith('+') || out.startsWith('=')) {
        out.prepend('\\');
    } else {
        const QRegularExpressionMatch m = ordered.match(out);
        if (m.hasMatch()) out = m.captured(1) + '\\' + m.captured(2) + out.mid(m.capturedEnd());
    }
    return out;
}

} // namespace

QString leftOf(const QString &s, qsizetype n) {
    if (s.size() <= n) return s;
    if (n < 0) n = 0;
    for (const MaskToken &t : maskTokens(s)) {
        if (t.start >= n) break;
        if (n < t.end) {
            n = t.start;
            break;
        }
    }
    if (n > 0 && s[n - 1].isHighSurrogate()) --n;
    return s.left(n);
}

// One line of plain text for a table cell (not Markdown): cleaned, whitespace collapsed, cut with an ellipsis
QString clip(const QString &text, int maxChars) {
    const QString s = clean(text).simplified();
    if (s.size() <= maxChars) return s;
    ++t_cuts;
    return leftOf(s, maxChars) + " …";
}

QString mdInline(const QString &text, int maxChars) { return escapeLine(cut(clean(text).simplified(), maxChars)); }

QString mdBlock(const QString &text, int maxChars) {
    QStringList out;
    bool blank = true;
    for (QString line : cut(clean(text), maxChars).split('\n')) {
        while (!line.isEmpty() && line.back().isSpace()) line.chop(1);
        if (line.isEmpty()) {
            if (!blank) out << QString();
            blank = true;
            continue;
        }
        // indentation stays visible as no-break spaces, which never make an indented code block
        QString indent;
        qsizetype lead = 0;
        for (; lead < line.size() && (line[lead] == ' ' || line[lead] == '\t'); ++lead) indent += QString(line[lead] == '\t' ? 4 : 1, QChar(0xa0));
        out << indent + escapeLine(line.mid(lead));
        blank = false;
    }
    while (!out.isEmpty() && out.last().isEmpty()) out.removeLast();
    // the writer's line breaks are kept: a backslash at the end of a line is a hard break
    for (qsizetype i = 0; i + 1 < out.size(); ++i)
        if (!out[i].isEmpty() && !out[i + 1].isEmpty()) out[i] += '\\';
    return out.join('\n');
}

QString yamlString(const QString &text) {
    const QByteArray j = QJsonDocument(QJsonArray{clean(text)}).toJson(QJsonDocument::Compact);
    return QString::fromUtf8(j.mid(1, j.size() - 2));
}

QString scrub(const QString &text) {
    Masks masks;
    const QString protectedText = masks.protect(text);
    return masks.restore(Patterns::redactText(protectedText));
}

QJsonValue scrubJson(const QJsonValue &value) {
    Masks masks;
    const QJsonValue protectedValue = masks.protect(value);
    const QJsonValue redacted = Patterns::redactJson(protectedValue);
    return masks.any() ? masks.restore(redacted) : redacted;
}

QString scrubWritten(const QString &text) {
    Patterns::WrittenMasks own;   // report.build says where it masked as rewritten, not as what the caller wrote
    Masks masks;
    const QString protectedText = masks.protect(text);
    const QString out = masks.restore(Patterns::redactWritten(protectedText));
    own.discard();
    return out;
}

QJsonValue scrubWrittenJson(const QJsonValue &value) {
    Patterns::WrittenMasks own;
    Masks masks;
    const QJsonValue protectedValue = masks.protect(value);
    const QJsonValue redacted = Patterns::redactWrittenJson(protectedValue);
    own.discard();
    return masks.any() ? masks.restore(redacted) : redacted;
}

QString shortPaths(const QString &text, const QString &caseRoot) {
    if (text.isEmpty() || (!text.contains('/') && !text.contains('\\'))) return text;
    QString out = text;
    // the case folder (as given and as the file system names it), then this user's home, then any home folder
    QStringList roots;
    for (const QString &r : {caseRoot, QDir(caseRoot).canonicalPath()}) {
        const QString c = QDir::cleanPath(r);
        if (c.size() > 1 && !roots.contains(c)) roots << c;
    }
    for (const QString &root : std::as_const(roots)) {
        const QString r = QRegularExpression::escape(root);
        out.replace(QRegularExpression("(?<![\\w.~-])" + r + "/(?=[^\\s'\"`])"), QString());   // a path inside it
        out.replace(QRegularExpression("(?<![\\w.~-])" + r + "/?(?![\\w.-])"), QStringLiteral("."));   // the folder itself
    }
    QStringList homes;
    for (const QString &h : {Paths::home(), qEnvironmentVariable("HOME"), QDir(Paths::home()).canonicalPath()}) {
        const QString c = QDir::cleanPath(h);
        if (c.size() > 1 && c != "/" && !homes.contains(c)) homes << c;
    }
    for (const QString &home : std::as_const(homes))
        out.replace(QRegularExpression("(?<![\\w.~-])" + QRegularExpression::escape(home) + "(?=/|[^\\w.-]|$)"), QStringLiteral("~"));
    static const QRegularExpression anyHome("(?<![\\w.~-])(?:/home/|/Users/|/var/home/)[^/\\s'\"`:;,]{1,64}(?=/|[\\s'\"`:;,)\\]]|$)");
    out.replace(anyHome, QStringLiteral("~"));
    static const QRegularExpression winHome("(?i)(?<![\\w.~-])[A-Z]:[\\\\/]Users[\\\\/][^\\\\/\\s'\"`:;,]{1,64}(?=[\\\\/]|[\\s'\"`:;,)\\]]|$)");
    out.replace(winHome, QStringLiteral("~"));
    return out;
}

QJsonValue shortPathsJson(const QJsonValue &value, const QString &caseRoot) {
    if (value.isString()) return shortPaths(value.toString(), caseRoot);
    if (value.isArray()) {
        QJsonArray a;
        for (const QJsonValue &x : value.toArray()) a << shortPathsJson(x, caseRoot);
        return a;
    }
    if (value.isObject()) {
        QJsonObject o = value.toObject();
        for (auto it = o.begin(); it != o.end(); ++it) it.value() = shortPathsJson(it.value(), caseRoot);
        return o;
    }
    return value;
}

bool isLink(const QString &path) {
    const QFileInfo fi(path);
    return fi.isSymLink() || fi.isJunction();
}

QString linkOnTheWay(const QString &root, const QString &path) {
    QString walk = root;
    for (const QString &part : QDir(root).relativeFilePath(path).split('/', Qt::SkipEmptyParts)) {
        walk += '/' + part;
        if (isLink(walk)) return QDir(root).relativeFilePath(walk);
    }
    return {};
}

namespace {

// A DirHandle's failure as the report's: a link or something else in the way is Refused, any other failure an Error
[[noreturn]] void throwFor(const Platform::DirHandle &d) {
    using S = Platform::DirHandle::Status;
    if (d.status() == S::Link || d.status() == S::NotFolder || d.status() == S::Outside) throw Refused(d.error());
    throw Error(d.error());
}

} // namespace

void makeFolders(const QString &root, const QString &folder) {
    // made and opened one at a time without following a link (DirHandle): a link met on the way, made meanwhile or
    // dangling, stops the walk before anything is made past it
    Platform::DirHandle d;
    if (!d.open(root, QDir(root).relativeFilePath(folder), true)) throwFor(d);
}

QString partName(const QString &path) {
    const QFileInfo fi(path);
    return fi.absolutePath() + "/." + fi.fileName() + "." + QString::number(QRandomGenerator::system()->generate64(), 16) + ".part";
}

namespace {

// The folder of path, opened as it is (the callers checked the way to it), for the names in it
void openFolderOf(Platform::DirHandle &d, const QString &path) {
    if (!d.open(QFileInfo(path).absolutePath(), {}, false)) throwFor(d);
}

} // namespace

void writeNew(const QString &path, const QByteArray &data) {
    Platform::DirHandle d;
    openFolderOf(d, path);
    // exclusive (O_CREAT|O_EXCL|O_NOFOLLOW, CREATE_NEW on Windows): it fails on anything at the name, a link to nowhere
    // included, where a rename or QSaveFile would write to wherever a link there points
    if (!d.writeNew(QFileInfo(path).fileName(), data)) throw Error(d.error());
}

void commitNew(const QString &from, const QString &to) {
    if (QFileInfo(from).absolutePath() != QFileInfo(to).absolutePath()) throw Error("cannot create " + to + ": " + from + " is not in its folder");
    Platform::DirHandle d;
    openFolderOf(d, to);
    // a hard link fails on any name that is taken, a link to nowhere included, and never follows one: the file appears
    // under its name whole, or not at all (without hard links: moved there when the name is free)
    if (!d.moveNew(QFileInfo(from).fileName(), QFileInfo(to).fileName())) throw Error(d.error());
}

void commitReplace(const QString &from, const QString &to) {
    if (QFileInfo(from).absolutePath() != QFileInfo(to).absolutePath()) throw Error("cannot write " + to + ": " + from + " is not in its folder");
    Platform::DirHandle d;
    openFolderOf(d, to);
    // rename(2), MoveFileEx: one step, and a link at the name is what gets replaced
    if (!d.rename(QFileInfo(from).fileName(), QFileInfo(to).fileName())) throw Error(d.error());
}

namespace {

std::function<void(const QString &)> &testHook() {
    static std::function<void(const QString &)> hook;
    return hook;
}

void hook(const QString &stage) {
    if (testHook()) testHook()(stage);
}

} // namespace

void setTestHook(const std::function<void(const QString &stage)> &h) { testHook() = h; }

} // namespace Report

namespace {

using Report::clip;
using Report::mdBlock;
using Report::mdInline;
using Report::yamlString;

// --- the document -----------------------------------------------------------------------------------------------

// The checker refuses documents with more than 200 blocks (each component, and each run of Markdown between two
// components, is one) or over 1 MiB, so the builder counts blocks and the report falls back to Markdown tables
// once the budget runs low.
constexpr int kMaxBlocks = 200;
constexpr int kMaxBytes = 1000 * 1000;

class Doc {
public:
    void front(const QString &title) { m_out += "---\ntitle: " + yamlString(title.simplified()) + "\n---\n\n"; }
    void md(const QString &s) {
        if (s.trimmed().isEmpty()) return;
        if (!m_inText) {
            ++m_blocks;
            m_inText = true;
        }
        m_out += s;
        m_out += s.endsWith("\n\n") ? "" : s.endsWith('\n') ? "\n" : "\n\n";
    }
    // name: "nebula:table", "mermaid". Bodies are built here, and none of their lines starts with a backtick.
    void component(const QString &name, const QString &body) {
        m_out += "```" + name + "\n" + body;
        if (!body.endsWith('\n')) m_out += '\n';
        m_out += "```\n\n";
        ++m_blocks;
        m_inText = false;
    }
    bool room(int reserve) const { return m_blocks + reserve < kMaxBlocks; }
    int blocks() const { return m_blocks; }
    const QString &source() const { return m_out; }

private:
    QString m_out;
    int m_blocks = 0;
    bool m_inText = false;
};

QString json(const QJsonArray &a) { return QString::fromUtf8(QJsonDocument(a).toJson(QJsonDocument::Compact)); }

// The longest table cell of the document being rendered (Limits::cell; 0: no limit). Any cell may hold text a case
// record carries, and the whole document must stay within the checker's limits.
thread_local int t_cellCap = 0;

QString cellText(const QString &s) {
    const QString c = Report::clean(s);
    if (t_cellCap <= 0 || c.size() <= t_cellCap) return c;
    ++Report::t_cuts;
    return Report::leftOf(c, t_cellCap) + " …";
}

QJsonArray cleanRow(const QJsonArray &row) {
    QJsonArray out;
    for (const QJsonValue &v : row) {
        if (v.isDouble()) out << v;
        else if (v.isBool()) out << (v.toBool() ? "yes" : "no");
        else if (v.isString()) out << cellText(v.toString());
        else if (v.isNull() || v.isUndefined()) out << QString();
        else out << cellText(QString::fromUtf8(QJsonDocument::fromVariant(v.toVariant()).toJson(QJsonDocument::Compact)));
    }
    return out;
}

// {label: "x", value: 3}: keys are ours, values quoted or numbers
QString flowMap(const QList<QPair<QString, QJsonValue>> &fields) {
    QStringList parts;
    for (const auto &[k, v] : fields) {
        if (v.isUndefined() || v.isNull()) continue;
        parts << k + ": " + (v.isDouble() ? QString::number(v.toDouble(), 'g', 15) : yamlString(v.toString()));
    }
    return "{" + parts.join(", ") + "}";
}

QString tableBody(const QString &title, const QStringList &columns, const QList<QJsonArray> &rows) {
    QString b;
    if (!title.isEmpty()) b += "title: " + yamlString(title) + "\n";
    b += "columns: " + json(QJsonArray::fromStringList(columns)) + "\n";
    b += "rows:\n";
    for (const QJsonArray &r : rows) b += "  - " + json(cleanRow(r)) + "\n";
    return b;
}

QString mdTable(const QStringList &columns, const QList<QJsonArray> &rows) {
    QString t = "|";
    for (const QString &c : columns) t += " " + mdInline(c) + " |";
    t += "\n|";
    for (qsizetype i = 0; i < columns.size(); ++i) t += "---|";
    t += "\n";
    for (const QJsonArray &r : rows) {
        t += "|";
        for (const QJsonValue &v : cleanRow(r)) {
            const QString cell = v.isDouble() ? QString::number(v.toDouble(), 'g', 15) : mdInline(v.toString(), 300);
            t += " " + (cell.isEmpty() ? QStringLiteral(" ") : cell) + " |";
        }
        t += "\n";
    }
    return t;
}

QString callout(const QString &tone, const QString &title, const QString &markdown) {
    return "tone: " + tone + "\ntitle: " + yamlString(title) + "\ntext: " + yamlString(markdown) + "\n";
}

// Mermaid labels: the diagram's grammar is checked only when it is drawn, so labels keep to characters that can
// never be syntax there. Node ids are the diagram's own (n0, n1, ...), never text from a record.
QString mermaidLabel(const QString &s) {
    QString out;
    for (const QChar c : s) out += (c.isLetterOrNumber() && c.unicode() < 0x80) || c == ' ' || c == '.' || c == '_' || c == '-' ? c : QChar(' ');
    out = out.simplified();
    return out.size() > 40 ? out.left(39) + "_" : out;
}

// An evidence or derived id and nothing else: anchored, so a trailing line break is not an id
const QRegularExpression &itemId() {
    static const QRegularExpression re(QRegularExpression::anchoredPattern("[ED]-\\d{1,9}"));
    return re;
}

// --- what the report is made of -----------------------------------------------------------------------------------

// How much of the record the document shows; the JSON twin keeps all of it. Each round of shrinking makes the text
// shorter and the tables smaller, and the last ones leave whole findings to the twin, so the document always fits
// the checker's limits whatever the case holds.
struct Limits {
    int text = 4000;      // characters of one free-text field (statements, hypotheses, the conclusion)
    int note = 1500;      // characters of a review note, a reproduction step, a rule, an annotation
    int title = 300;      // characters of a title
    int rows = 400;       // rows of a register table
    int nodes = 120;      // nodes of the lineage diagram
    int failures = 100;   // refused, failed and unfinished steps, entries of the integrity history
    int steps = 100;      // reproduction steps and reviews shown per finding
    int findings = -1;    // findings shown per section (-1: all)
    int cell = 2000;      // characters of any table cell

    void shrink(int round, int totalFindings) {
        if (round < 3) {
            text = std::max(60, text / 4);
            note = std::max(60, note / 4);
            title = std::max(80, title / 2);
            rows = std::max(5, rows / 4);
            nodes = std::max(10, nodes / 2);
            failures = std::max(5, failures / 4);
            steps = std::max(3, steps / 4);
            cell = std::max(100, cell / 4);
        } else {
            findings = findings < 0 ? totalFindings / 2 : findings / 2;
        }
    }
};

const QStringList kSeverityOrder{"critical", "high", "medium", "low", "info"};

int severityRank(const QJsonObject &f) {
    const int i = kSeverityOrder.indexOf(f["severity"].toString());
    return i < 0 ? int(kSeverityOrder.size()) : i;
}

// Which standards a case can claim depends on what it did: the frameworks always, a testing guide only for the kind
// of work the record shows.
enum class Applies { Always, Web, Mobile };

struct Standard {
    const char *id, *title, *applied;
    Applies when;
};
const Standard kStandards[] = {
    {"ISO/IEC 27037:2012", "Identification, collection, acquisition and preservation of digital evidence",
     "Every item of evidence is identified with its source, acquisition method, tool and time, hashed (SHA-256, SHA-1, MD5) and kept "
     "read-only. A file copied from a source was hashed as it was read and again on the copy; a live response or a device's output "
     "was hashed as it was received, since there is no source to compare it with later.",
     Applies::Always},
    {"ISO/IEC 27041:2015", "Assuring suitability and adequacy of incident investigative methods",
     "The tool, version and command of every step are recorded, and so is the nebula build that wrote this report; a finding counts "
     "only once someone other than the actors who wrote or changed it has verified it. No validation of the tools against reference "
     "data is recorded in this case.",
     Applies::Always},
    {"ISO/IEC 27042:2015", "Analysis and interpretation of digital evidence",
     "Analysis works on copies and derived artifacts; findings keep what the evidence shows apart from interpretation (hypothesis, "
     "alternatives, and the confidence the examiner stated).",
     Applies::Always},
    {"ISO/IEC 27043:2015", "Incident investigation principles and processes",
     "The work is organized in defined processes: authorization, acquisition, preservation, examination, analysis, review and "
     "reporting. The phases below are those the custody log shows.",
     Applies::Always},
    {"NIST SP 800-86", "Guide to integrating forensic techniques into incident response",
     "Collection, examination, analysis and reporting phases, with each tool's output kept as a sealed derived artifact.", Applies::Always},
    {"NIST SP 800-101 Rev. 1", "Guidelines on mobile device forensics",
     "Mobile data comes only from examiner-controlled devices and emulators in the recorded scope, with the device and method recorded.",
     Applies::Mobile},
    {"OWASP WSTG v4.2", "Web Security Testing Guide", "Web test cases are referenced by their WSTG identifiers in the findings' categories.",
     Applies::Web},
    {"OWASP MASTG", "Mobile Application Security Testing Guide",
     "Static and dynamic mobile tests follow MASTG procedures; instrumentation observes (enumerates, traces, logs) and changes no control.",
     Applies::Mobile},
    {"OWASP MASVS v2", "Mobile Application Security Verification Standard",
     "Mobile findings are categorized by MASVS v2 control (MASVS-STORAGE, MASVS-NETWORK, ...).", Applies::Mobile},
    {"ACPO principles", "ACPO Good Practice Guide for Digital Evidence: the four principles",
     "1: originals are never changed. 2: live targets are reached only by authorized examiners, inside the recorded scope. "
     "3: a hash-chained audit trail lets a third party repeat every step. 4: the lead examiner is responsible for the case.",
     Applies::Always},
};

struct Phase {
    const char *name, *refs, *web, *mobile;   // the references of every case, and those of web and mobile work
};
const Phase kPhases[] = {
    {"Authorization and scoping", "ISO/IEC 27043 initialization; ACPO principle 4", "", ""},
    {"Identification and acquisition", "ISO/IEC 27037; NIST SP 800-86 collection", "", "NIST SP 800-101 acquisition"},
    {"Preservation and integrity verification", "ISO/IEC 27037 preservation; ACPO principle 1", "", ""},
    {"Examination", "NIST SP 800-86 examination", "OWASP WSTG", "OWASP MASTG static tests"},
    {"Dynamic observation of live targets", "ACPO principle 2", "OWASP WSTG", "OWASP MASTG dynamic tests"},
    {"Analysis and interpretation", "ISO/IEC 27042; NIST SP 800-86 analysis", "", ""},
    {"Independent review", "ISO/IEC 27041; ACPO principle 3", "", ""},
    {"Reporting", "ISO/IEC 27042 and NIST SP 800-86 reporting", "", ""},
};
constexpr int kPhaseCount = int(sizeof kPhases / sizeof kPhases[0]);
constexpr int kAcquisitionPhase = 1;
constexpr int kPreservationPhase = 2;
constexpr int kExaminationPhase = 3;
constexpr int kDynamicPhase = 4;
constexpr int kReportingPhase = kPhaseCount - 1;

// The phases a custody action belongs to (coordination such as the task board belongs to none). The method's kind
// decides first: a step that reaches a live target is dynamic observation, and also an acquisition when it brings
// evidence back (web.acquire, android.pull), whatever its name says.
QList<int> phasesOf(const QString &a) {
    static const QStringList auth{"case.created", "case.create", "scope.set", "case.scope", "case.update", "case.updated"};
    static const QStringList preservation{"case.verify", "case.repair", "custody.repaired", "state.mismatch", "case.adopt_state", "state.adopted"};
    if (auth.contains(a)) return {0};
    if (a.startsWith("task.") || a.startsWith("team.") || a.startsWith("activity.") || a.startsWith("toolkit.") || a == "kit.installed") return {};
    if (preservation.contains(a) || a == "evidence.transfer" || a == "evidence.transferred" || a == "evidence.verify" || a == "derived.verify")
        return {kPreservationPhase};
    if (a == "finding.reviewed" || a == "finding.review") return {6};
    if (a.startsWith("finding.") || a.startsWith("timeline.")) return {5};
    if (a.startsWith("report.")) return {kReportingPhase};
    const Method *m = findMethod(a);
    const bool acquires = a.startsWith("evidence.") || a.contains("acquire") || a.contains("pull") || a.contains("capture");
    if (m && m->kind == Method::Active) return acquires ? QList<int>{kAcquisitionPhase, kDynamicPhase} : QList<int>{kDynamicPhase};
    if (acquires) return {kAcquisitionPhase};
    if (a.startsWith("derived.") || m) return {kExaminationPhase};
    return {};
}

// The kind of work an action is, for the standards: "web", "mobile" or ""
QString disciplineOf(const QString &action) {
    if (action.startsWith("web.")) return "web";
    for (const char *p : {"apk.", "android.", "emulator.", "frida.", "native.lldb"})
        if (action.startsWith(QLatin1String(p))) return "mobile";
    return {};
}

// Why the case's rules stopped a step, for the reader: the dispatcher records every refusal the same way, so the kind
// comes from the step and the words of its refusal. Order matters: a scope refusal tells the caller who checks the
// authorization, and a refusal of a role names the lead or the examiner.
QString refusalKind(const QString &action, const QString &error) {
    const QString e = error.toLower();
    const auto any = [&](std::initializer_list<const char *> words) {
        for (const char *w : words)
            if (e.contains(QLatin1String(w))) return true;
        return false;
    };
    if (any({"case is closed", "closed case", "is closed", "was closed", "reopen"})) return "closure";
    if (action == "finding.review" || (action.startsWith("finding.") && any({"review", "verdict"}))) return "review gate";
    if (any({"out of scope", "outside the scope", "not in the case scope", "not in scope", "not among the case's authorized", "broad scope", "broad=true"}))
        return "scope";
    if (any({"changed outside nebula", "state.mismatch", "adopt_state"})) return "case file changed outside nebula";
    if (any({"the lead's", "lead's to", "examiner's", "recorded by the examiner", "this call is from", "only the lead", "role"})) return "role";
    if (e.contains("authorization")) return "authorization";
    if (e.contains("scope")) return "scope";
    if (any({"link", "path", "reports/", ".nebula"})) return "path";
    return "other";
}

QString orNone(const QString &s, const QString &none = "none") { return s.trimmed().isEmpty() ? none : s; }

QStringList listOf(const QJsonValue &v) {
    QStringList l;
    if (v.isArray())
        for (const QJsonValue &x : v.toArray()) l << x.toString();
    else if (v.isString() && !v.toString().isEmpty())
        l << v.toString();
    return l;
}

// A list of problems as a custody entry may hold it: strings, or {item|file|id, problem} objects
QStringList problemList(const QJsonValue &v) {
    QStringList out;
    for (const QJsonValue &x : v.toArray()) {
        if (x.isString()) {
            out << x.toString();
        } else if (x.isObject()) {
            const QJsonObject o = x.toObject();
            const QString item = o["item"].toString(o["file"].toString(o["id"].toString()));
            const QString problem = o["problem"].toString(o["message"].toString());
            out << (item.isEmpty() ? problem : problem.isEmpty() ? item : item + ": " + problem);
        }
    }
    return out;
}

QString firstString(const QJsonObject &o, std::initializer_list<const char *> keys) {
    for (const char *k : keys)
        if (o[k].isString() && !o[k].toString().trimmed().isEmpty()) return o[k].toString();
    return {};
}

// Text agents and tools wrote (findings, review notes, sources, commands, errors) may hold a credential that an agent
// pasted or a tool printed. A report is made to be handed to others, so it masks them as the custody log does:
// values under credential names, header values, URL user info and query values, and whatever Patterns::secrets
// finds, each with the case-keyed fingerprint. Hashes, ids and times are untouched, the legal authorization record
// is kept, and text already masked is printed as it is. The clear values stay only where they already are: the
// evidence and the case's own files.
// How the report masks and shortens what it prints. Records nebula and tools wrote (custody details, evidence sources,
// commands, the scope) get every rule of the custody log; text an agent wrote was checked when it was stored and gets
// only the register and the strict formats, and where that changes it, the report says where (never the values), so
// the agent can reword it. Every path is printed short (Report::shortPaths).
class Printer {
public:
    explicit Printer(const QString &root) : m_root(root) {}
    QJsonValue machine(const QJsonValue &v) const { return Report::shortPathsJson(Report::scrubJson(v), m_root); }
    QJsonObject machine(const QJsonObject &o) const { return machine(QJsonValue(o)).toObject(); }
    QJsonArray machine(const QJsonArray &a) const { return machine(QJsonValue(a)).toArray(); }
    QString machineText(const QString &t) const { return Report::shortPaths(Report::scrub(t), m_root); }
    QString written(const QString &where, const QString &t) {
        const QString out = Report::scrubWritten(t);
        if (out != t) note(where, t, out);
        return Report::shortPaths(out, m_root);
    }
    // every string of v, each named by where it is ("F-003 summary", "F-003 reviews[1].notes")
    QJsonValue written(const QString &where, const QJsonValue &v) {
        if (v.isString()) return written(where, v.toString());
        if (v.isArray()) {
            QJsonArray a;
            const QJsonArray in = v.toArray();
            for (qsizetype i = 0; i < in.size(); ++i) a << written(QString("%1[%2]").arg(where).arg(i), in[i]);
            return a;
        }
        if (v.isObject()) {
            QJsonObject o = v.toObject();
            for (auto it = o.begin(); it != o.end(); ++it) it.value() = written(where + (where.endsWith(']') ? "." : " ") + it.key(), it.value());
            return o;
        }
        return v;
    }
    // a record with some fields an agent wrote (an evidence item's description, an artifact's summary)
    QJsonObject mixed(const QString &where, const QJsonObject &o, const QStringList &writtenKeys) {
        QJsonObject rest = o, mine;
        for (const QString &k : writtenKeys)
            if (rest.contains(k)) mine[k] = rest.take(k);
        QJsonObject out = machine(rest);
        for (auto it = mine.begin(); it != mine.end(); ++it) out[it.key()] = written(where + " " + it.key(), it.value());
        return out;
    }
    const QJsonArray &rewritten() const { return m_rewritten; }
    int rewrittenTotal() const { return m_total; }

private:
    void note(const QString &where, const QString &before, const QString &after) {
        ++m_total;
        if (m_rewritten.size() < 50)
            m_rewritten << QJsonObject{{"where", Report::shortPaths(Report::clean(where).left(120), m_root)},
                                       {"before_length", int(before.size())}, {"after_length", int(after.size())}};
    }
    QString m_root;
    QJsonArray m_rewritten;
    int m_total = 0;
};

// The id an item names itself by, or its place in its list
QString itemName(const QJsonObject &o, const QString &list, qsizetype i) {
    const QString id = o["id"].toString();
    return itemId().match(id).hasMatch() || QRegularExpression("^[FTV]-\\d{1,9}$").match(id).hasMatch() ? id : QString("%1[%2]").arg(list).arg(i);
}

// open, sealed or failed. Before Case::failDerived, a failed run was sealed with "failed": true.
// The version of the tool that made an artifact, with the nebula build when nebula made it. Each area records the build
// under its own key (web.*: build, apk.*: tool_build, native.triage: nebula_build), and records made before builds
// were recorded have none; the keys stay as they are, so older artifacts still read.
QString toolVersionOf(const QJsonObject &d) {
    const QString version = d["tool_version"].toString();
    if (d["tool"].toString() != "nebula") return version;
    for (const char *key : {"build", "tool_build", "nebula_build"}) {
        const QString build = d[QLatin1String(key)].toString().trimmed();
        if (!build.isEmpty()) return version + " (build " + build + ")";
    }
    return version;
}

QString derivedState(const QJsonObject &d) {
    const QString s = d["status"].toString("open");
    if (s == "failed" || d["failed"].toBool()) return "failed";
    return s == "sealed" ? s : "open";
}

QString failureOf(const QJsonObject &d) {
    const QString why = d["reason"].toString().trimmed();
    if (!why.isEmpty()) return why;
    return d["summary"].toString().trimmed().isEmpty() ? QStringLiteral("no reason recorded") : d["summary"].toString().trimmed();
}

QString manifestCheck(const QJsonObject &chk) {
    return chk.isEmpty() ? QStringLiteral("not checked") : chk["ok"].toBool() ? QStringLiteral("verified (manifest)") : "FAILED: " + chk["problem"].toString();
}

// --- reading the record as one state -------------------------------------------------------------------------------

struct Snapshot {
    QJsonObject info, scope, verify;
    QString authProblem;
    QJsonArray custody, evidence, derived, timeline, findings, afterClose;
    QJsonObject how;   // how it was read, stated in the report
};

// The verification under the lock (chain, records, state files, reviews) with the re-hash made just before it,
// outside the lock: an item the re-hash saw as the snapshot does takes the re-hash's result; one recorded while the
// files were hashed is checked against its record and the custody log only, and says so.
QJsonObject mergedVerify(const QJsonObject &quick, const QJsonObject &hashed, QStringList *notRehashed) {
    QJsonObject out = quick;
    bool ok = quick["ok"].toBool();
    for (const char *section : {"evidence", "derived", "results"}) {
        // kept tool results are named by their path
        const char *key = QLatin1String(section) == QLatin1String("results") ? "path" : "id";
        if (!quick.contains(section)) continue;
        QHash<QString, QJsonObject> byId;
        for (const QJsonValue &v : hashed[section].toArray()) byId[v.toObject()[key].toString()] = v.toObject();
        QJsonArray items;
        for (const QJsonValue &v : quick[section].toArray()) {
            QJsonObject r = v.toObject();
            const QString id = r[key].toString();
            if (r["ok"].toBool() && !r.contains("note")) {
                if (byId.contains(id) && !byId[id].contains("note")) {
                    r = byId[id];
                } else {
                    r["not_rehashed"] = true;
                    *notRehashed << id;
                }
            }
            ok &= r["ok"].toBool();
            items << r;
        }
        out[section] = items;
    }
    out["ok"] = ok;
    // the check's own list of problems knows only the half it made; the report lists them from the sections above
    out.remove("problems");
    out["hashed_files"] = notRehashed->isEmpty();
    out["rehashed_at"] = hashed["checked"];
    return out;
}

// One consistent state of the record. Re-hashing every original and artifact can take minutes, longer than other
// agents may wait for the case lock, so it runs first, outside the lock; then, under the lock, where no step can be
// recorded, the custody log, the case files, the records and the findings are read and checked against each other.
// When the custody log grew while the files were hashed, the whole read is tried again (twice) so the re-hash covers
// the same state; after that, what was recorded meanwhile is checked without re-hashing, and the report says which.
Snapshot readRecord(const Case &c, const QString &expectHead) {
    for (int attempt = 1;; ++attempt) {
        const QString before = c.custodyHead();
        const QJsonObject hashed = c.verify(true, expectHead);
        Report::hook("rehashed");
        Snapshot s;
        bool taken = false;
        c.locked([&] {
            const bool same = c.custodyHead() == before;
            if (!same && attempt < 3) return;
            const QJsonObject quick = c.verify(false, expectHead);
            s.info = c.info();
            s.scope = c.scope();
            s.authProblem = c.authorizationProblem();
            s.custody = c.custody();
            s.afterClose = c.afterClose();
            s.evidence = c.evidence();
            s.derived = c.derived();
            s.timeline = c.timeline();
            s.findings = c.findings();
            QStringList notRehashed;
            s.verify = mergedVerify(quick, hashed, &notRehashed);
            s.how = {{"method", "read under the case lock after the files were re-hashed"}, {"attempts", attempt}, {"head_unchanged", same},
                     {"rehashed_at", hashed["checked"]}, {"checked_at", quick["checked"]}};
            if (!notRehashed.isEmpty()) s.how["not_rehashed"] = QJsonArray::fromStringList(notRehashed);
            taken = true;
        });
        if (taken) return s;
    }
}

// notes/ lies outside the custody record: what is in it at build time, with SHA-256, so a later change shows. Links
// are listed as links and never followed; FIFOs, sockets and devices are named, never opened.
QJsonArray listNotes(const Case &c, QString *problem) {
    QJsonArray out;
    const QString root = c.path("notes");
    if (Report::isLink(root)) {
        *problem = "notes/ is a link, which is not followed: its files are not listed";
        return out;
    }
    if (!QFileInfo(root).isDir()) return out;
    constexpr int kMaxNotes = 5000;
    QList<QJsonObject> files;
    QStringList pending{QString()};
    while (!pending.isEmpty() && files.size() < kMaxNotes) {
        const QString rel = pending.takeLast();
        const QDir d(rel.isEmpty() ? root : root + "/" + rel);
        for (const QFileInfo &fi : d.entryInfoList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot)) {
            if (files.size() >= kMaxNotes) break;
            const QString r = rel.isEmpty() ? fi.fileName() : rel + "/" + fi.fileName();
            if (fi.isSymLink() || fi.isJunction()) {
                files << QJsonObject{{"path", "notes/" + r}, {"kind", "link"}};
            } else if (fi.isDir()) {
                pending << r;
            } else if (fi.isFile()) {
                QJsonObject o{{"path", "notes/" + r}, {"kind", "file"}, {"size", double(fi.size())},
                              {"modified", fi.lastModified(QTimeZone::UTC).toString(Qt::ISODate)}};
                QFile f(fi.filePath());
                QCryptographicHash h(QCryptographicHash::Sha256);
                if (f.open(QIODevice::ReadOnly) && h.addData(&f)) o["sha256"] = QString::fromLatin1(h.result().toHex());
                else o["problem"] = "unreadable";
                files << o;
            } else {
                files << QJsonObject{{"path", "notes/" + r}, {"kind", "special"}};
            }
        }
    }
    if (files.size() >= kMaxNotes) *problem = QString("notes/ holds more than %1 entries; the first %1 are listed").arg(kMaxNotes);
    std::sort(files.begin(), files.end(), [](const QJsonObject &a, const QJsonObject &b) { return a["path"].toString() < b["path"].toString(); });
    for (const QJsonObject &o : files) out << o;
    return out;
}

// --- the model ----------------------------------------------------------------------------------------------------

struct Model {
    QString title, generated, actor, jsonName;
    bool includeDrafts = true;
    QJsonObject info, scope, verify, snapshot;
    QString authProblem, head, chainProblem, expectHead;
    int entries = 0;
    bool chainOk = true, integrityOk = true;
    QJsonArray evidence, derived, timeline, custody;
    QHash<QString, QJsonObject> ev, dv, evCheck, dvCheck;
    // verified: verified, and the review still covers what the finding says and cites; stale: verified, but the
    // finding or something it cites changed after the review (Case::findings' review_stale)
    QList<QJsonObject> verified, stale, unverified, refuted, withdrawn;
    int unverifiedCount = 0, scopeChanges = 0, truncatedRuns = 0;
    QJsonArray phases, tools, failed, refused, problems, notes, repairs, openDerived, failedDerived, discarded, nodes, edges;
    // the history the check at report time cannot see: verifications that failed, state files found changed outside
    // nebula, earlier reports (and which of them were built while the check failed)
    QJsonArray failedVerifications, stateEvents, earlierReports, unfinished, annotations, notesFiles;
    QJsonArray keptResults;   // tool results a harness kept in .nebula/results/, with their check (case.verify results)
    QJsonArray kitDrift;   // kit files that differ from what kit.installed wrote (case.verify's kit_drift)
    int kitSecurityDrift = 0;   // of them, those that set what the agents may do or which code their harness runs
    int badEarlierReports = 0, skippedNodes = 0;
    QHash<QString, int> annotationsOf;
    QMap<QString, int> refusedByKind;
    QStringList missingTools, reviewers, disciplines;
    QString notesProblem;
    bool scopeEdited = false;   // scope.json does not match the custody log: the scope shown is the one it recorded
    // where masking changed text an agent wrote ({where, before_length, after_length}; the first 50) and how often
    QJsonArray rewritten;
    int rewrittenTotal = 0;
    // a closed case (see Case::kAfterCloseFile): the entry that closed it, and what its post-closure journal holds;
    // journals that reopenings sealed into the log ({seq, time, actor, file, entries, sha256, closed_seq, ok, problem})
    bool closed = false;
    QJsonObject closedBy;   // {seq, time, actor, hash}
    QJsonArray afterClose, sealedJournals;

    bool web() const { return disciplines.contains("web"); }
    bool mobile() const { return disciplines.contains("mobile"); }
    bool applies(Applies a) const { return a == Applies::Always || (a == Applies::Web && web()) || (a == Applies::Mobile && mobile()); }
    int historyFailures() const { return int(failedVerifications.size() + stateEvents.size()) + badEarlierReports; }
};

// What one evidence reference of a finding is: {id, type, name, sha256, integrity}
QJsonObject refInfo(const Model &m, const QString &id) {
    if (m.ev.contains(id)) {
        const QJsonObject e = m.ev[id];
        const QJsonObject chk = m.evCheck.value(id);
        const QString integrity = chk.isEmpty() ? "not checked" : chk["ok"].toBool() ? "verified" : "FAILED: " + chk["problem"].toString();
        return {{"id", id}, {"type", "evidence"}, {"name", e["name"]}, {"sha256", e["sha256"]}, {"integrity", integrity}};
    }
    if (m.dv.contains(id)) {
        const QJsonObject d = m.dv[id];
        const QString state = derivedState(d);
        const QString check = manifestCheck(m.dvCheck.value(id));
        QString integrity = state == "open" ? QStringLiteral("not sealed") : state == "failed" ? "its tool failed (" + failureOf(d) + "); " + check : check;
        if (m.annotationsOf.value(id)) integrity += QString("; %1 annotation(s) after its seal (see Derived artifacts)").arg(m.annotationsOf.value(id));
        return {{"id", id}, {"type", "derived"}, {"name", d["kind"]}, {"sha256", d["manifest_sha256"]}, {"integrity", integrity}};
    }
    return {{"id", id}, {"type", "unknown"}, {"name", ""}, {"sha256", ""}, {"integrity", "not in the case"}};
}

// Steps that started and never recorded how they ended: an Active step logs "started" before it runs and its outcome
// after, the outcome naming the started entry's seq. Without that link (an older or different writer), a started
// entry is closed by the next outcome of the same action and actor.
QJsonArray unfinishedSteps(const QJsonArray &custody) {
    static const char *const linkKeys[] = {"started_seq", "start_seq", "started"};
    QSet<int> linked;
    for (const QJsonValue &v : custody) {
        const QJsonObject d = v.toObject()["details"].toObject();
        for (const char *k : linkKeys)
            if (d[k].isDouble()) linked << d[k].toInt();
    }
    QHash<QString, QList<QJsonObject>> waiting;
    QList<QJsonObject> order;
    for (const QJsonValue &v : custody) {
        const QJsonObject e = v.toObject();
        const QJsonObject d = e["details"].toObject();
        const QString outcome = d["outcome"].toString();
        const QString key = e["action"].toString() + '\n' + e["actor"].toString();
        if (outcome == "started") {
            if (!linked.contains(e["seq"].toInt())) waiting[key] << e;
            continue;
        }
        bool hasLink = false;
        for (const char *k : linkKeys) hasLink |= d[k].isDouble();
        if (!outcome.isEmpty() && !hasLink && !waiting.value(key).isEmpty()) waiting[key].removeFirst();
    }
    QList<QJsonObject> open;
    for (const QList<QJsonObject> &l : std::as_const(waiting)) open << l;
    std::sort(open.begin(), open.end(), [](const QJsonObject &a, const QJsonObject &b) { return a["seq"].toInt() < b["seq"].toInt(); });
    QJsonArray out;
    for (const QJsonObject &e : open)
        out << QJsonObject{{"seq", e["seq"]}, {"time", e["time"]}, {"actor", e["actor"]}, {"action", e["action"]},
                           {"params", e["details"].toObject()["params"]}};
    return out;
}

Model gather(const Case &c, const QJsonObject &p, const QString &actor) {
    Model m;
    m.actor = actor;
    m.generated = nowUtc();
    m.includeDrafts = p["include_drafts"].toBool(true);

    // Integrity first: the report states the record as it was verified, and covers exactly the custody entries that
    // were verified (other agents may append while it is written). A head kept outside the case must still be in the
    // log, or entries were removed.
    m.expectHead = p["head"].toString().trimmed().toLower();
    const Snapshot s = readRecord(c, m.expectHead);
    m.snapshot = s.how;
    Printer pr(QDir::cleanPath(QDir(c.dir()).absolutePath()));
    m.info = pr.written("case", QJsonValue(s.info)).toObject();
    m.scope = pr.machine(s.scope);
    m.authProblem = s.authProblem;
    m.title = pr.written("report title", Report::clean(p["title"].toString()).simplified());
    if (m.title.isEmpty()) m.title = "Forensic examination report: " + Report::clean(m.info["title"].toString()).simplified();

    m.verify = pr.machine(s.verify);
    const QJsonObject chain = m.verify["chain"].toObject();
    m.chainOk = chain["ok"].toBool();
    m.integrityOk = m.verify["ok"].toBool();
    m.entries = chain["entries"].toInt();
    m.head = chain["head"].toString();
    m.chainProblem = chain["problem"].toString();
    QJsonArray custody = s.custody;
    // a chain that verified (even with a problem at its end: a torn last line, an expected head missing) has a head
    // and a count; a chain broken in the middle has neither, and the report covers what is there
    if (chain.contains("head"))
        while (custody.size() > m.entries) custody.removeLast();
    else
        m.entries = int(custody.size());
    m.custody = custody;
    if (!m.chainOk) m.problems << QJsonObject{{"item", "custody log"}, {"problem", m.chainProblem}};
    {
        QHash<QString, QJsonObject> journalCheck;
        for (const QJsonValue &v : m.verify["after_close"].toArray()) {
            const QJsonObject r = v.toObject();
            journalCheck[r["file"].toString()] = r;
            if (!r["ok"].toBool()) m.problems << QJsonObject{{"item", r["file"]}, {"problem", r["problem"]}};
        }
        for (const QJsonValue &v : std::as_const(custody)) {
            const QJsonObject e = v.toObject();
            if (e["action"].toString() != "case.updated") continue;
            const QJsonObject d = e["details"].toObject();
            const QString to = d["status"].toObject()["to"].toString();
            if (to == "closed") m.closedBy = {{"seq", e["seq"]}, {"time", e["time"]}, {"actor", e["actor"]}, {"hash", e["hash"]}};
            const QJsonObject j = d["after_close"].toObject();
            if (!j.isEmpty()) {
                const QJsonObject chk = journalCheck.value(j["file"].toString());
                m.sealedJournals << QJsonObject{{"seq", e["seq"]}, {"time", e["time"]}, {"actor", e["actor"]}, {"file", j["file"]},
                                                {"entries", j["entries"]}, {"sha256", j["sha256"]}, {"closed_seq", j["closed_seq"]},
                                                {"ok", chk["ok"].toBool(true)}, {"problem", chk["problem"]}};
            }
        }
        m.closed = s.info["status"].toString() == "closed";
        if (!m.closed) m.closedBy = {};
        for (const QJsonValue &v : s.afterClose) {
            const QJsonObject e = v.toObject();
            const QJsonObject d = e["details"].toObject();
            QString what = d["error"].toString();
            if (what.isEmpty() && d["result"].isObject()) what = QString::fromUtf8(QJsonDocument(d["result"].toObject()).toJson(QJsonDocument::Compact));
            if (what.isEmpty() && d["params"].isObject()) what = QString::fromUtf8(QJsonDocument(d["params"].toObject()).toJson(QJsonDocument::Compact));
            m.afterClose << QJsonObject{{"seq", e["seq"]}, {"time", e["time"]}, {"actor", e["actor"]}, {"action", e["action"]},
                                        {"outcome", d["outcome"]}, {"details", pr.machineText(clip(what, 600))}};
        }
    }
    for (const QJsonValue &v : m.verify["evidence"].toArray()) {
        const QJsonObject r = v.toObject();
        m.evCheck[r["id"].toString()] = r;
        if (!r["ok"].toBool()) m.problems << QJsonObject{{"item", r["id"]}, {"problem", r["problem"]}};
    }
    for (const QJsonValue &v : m.verify["derived"].toArray()) {
        const QJsonObject r = v.toObject();
        m.dvCheck[r["id"].toString()] = r;
        if (!r["ok"].toBool()) m.problems << QJsonObject{{"item", r["id"]}, {"problem", r["problem"]}};
    }
    for (const QJsonValue &v : m.verify["state"].toArray()) {
        const QJsonObject r = v.toObject();
        if (r["ok"].toBool()) continue;
        m.problems << QJsonObject{{"item", r["file"]}, {"problem", r["problem"]}};
        if (r["file"].toString() == "scope.json") m.scopeEdited = true;
    }
    for (const QJsonValue &v : m.verify["findings"].toArray()) {
        const QJsonObject r = v.toObject();
        if (!r["ok"].toBool()) m.problems << QJsonObject{{"item", r["id"]}, {"problem", r["problem"]}};
    }
    for (const QJsonValue &v : m.verify["results"].toArray()) {
        const QJsonObject r = v.toObject();
        m.keptResults << r;
        if (!r["ok"].toBool()) m.problems << QJsonObject{{"item", r["path"]}, {"problem", r["problem"]}};
    }
    m.notes = m.verify["notes"].toArray();
    m.kitDrift = m.verify["kit_drift"].toArray();
    for (const QJsonValue &v : m.kitDrift) m.kitSecurityDrift += v.toObject()["security"].toBool();

    for (qsizetype i = 0; i < s.evidence.size(); ++i) {
        const QJsonObject e = s.evidence[i].toObject();
        m.evidence << pr.mixed(itemName(e, "evidence", i), e, {"description", "notes"});
    }
    for (qsizetype i = 0; i < s.derived.size(); ++i) {
        const QJsonObject d = s.derived[i].toObject();
        m.derived << pr.mixed(itemName(d, "derived", i), d, {"summary", "description", "notes"});
    }
    for (qsizetype i = 0; i < s.timeline.size(); ++i) {
        const QJsonObject t = s.timeline[i].toObject();
        m.timeline << pr.written(QString("timeline[%1]").arg(i), QJsonValue(t));
    }
    for (const QJsonValue &v : m.evidence) m.ev[v.toObject()["id"].toString()] = v.toObject();
    for (const QJsonValue &v : m.derived) {
        const QJsonObject d = v.toObject();
        m.dv[d["id"].toString()] = d;
        const QString state = derivedState(d);
        if (state == "open") m.openDerived << QJsonObject{{"id", d["id"]}, {"kind", d["kind"]}, {"created", d["created"]}};
        else if (state == "failed") m.failedDerived << QJsonObject{{"id", d["id"]}, {"kind", d["kind"]}, {"reason", failureOf(d)}};
    }

    // --- everything the custody log says: phases, tools, failures, refusals, the integrity history -------------------
    QSet<QString> disciplines;
    struct Count {
        int entries = 0, errors = 0, refused = 0;
        QString first, last;
    };
    QList<Count> phases(kPhaseCount);
    struct ToolUse {
        QString tool, version, first, last;
        int runs = 0, nonzero = 0;
        QMap<QString, int> seen;
    };
    QMap<QString, ToolUse> tools;
    const auto useTool = [&](const QString &tool, const QString &version, const QString &where) -> ToolUse & {
        ToolUse &u = tools[tool + '\n' + version];
        u.tool = tool;
        u.version = version;
        ++u.seen[where];
        return u;
    };
    // requireTool's message names the tool id; only known ids count, so "the app is not installed" is not a tool
    static const QRegularExpression notInstalled("([A-Za-z0-9._+-]+) is not installed");
    const auto noteMissing = [&](const QString &text) {
        const QString t = notInstalled.match(text).captured(1);
        if (toolInfo(t) && !m.missingTools.contains(t)) m.missingTools << t;
    };
    static const QStringList mobileTools{"adb", "apktool", "jadx", "aapt", "aapt2", "apksigner", "apkanalyzer", "frida", "frida-ps",
                                         "frida-trace", "objection", "emulator", "avdmanager", "sdkmanager"};

    // the phases of each entry; a tool run (and a pane a step opened) belongs to the step that ran it, whose
    // dispatcher entry follows it in the log
    QList<QList<int>> phaseOf(custody.size());
    QHash<QString, QList<int>> pendingRuns;
    for (int i = 0; i < custody.size(); ++i) {
        const QJsonObject e = custody[i].toObject();
        const QString action = e["action"].toString(), who = e["actor"].toString();
        const QJsonObject d = e["details"].toObject();
        const QString outcome = d["outcome"].toString();
        if (outcome == "started") continue;   // counted by its outcome; an outcome that never came is listed apart
        if (action == "tool.run" || action == "pane.opened") {
            const QString method = d["method"].toString();
            if (findMethod(method)) phaseOf[i] = phasesOf(method);
            else pendingRuns[who] << i;
            continue;
        }
        phaseOf[i] = phasesOf(action);
        if (findMethod(action) && !outcome.isEmpty())
            for (int j : pendingRuns.take(who)) phaseOf[j] = phaseOf[i].isEmpty() ? QList<int>{kExaminationPhase} : phaseOf[i];
    }
    for (auto it = pendingRuns.begin(); it != pendingRuns.end(); ++it)
        for (int j : it.value()) phaseOf[j] = {custody[j].toObject()["action"].toString() == "pane.opened" ? kDynamicPhase : kExaminationPhase};

    for (int i = 0; i < custody.size(); ++i) {
        const QJsonObject e = custody[i].toObject();
        const QString action = e["action"].toString(), time = e["time"].toString();
        const QJsonObject d = e["details"].toObject();
        // refused: the case's rules stopped the step before it ran (no current authorization, a target outside the
        // scope, a review by a finding's own writer, a closed case, a path that is not allowed); it is not a failure
        // of the step, and nothing was done
        const QString outcome = d["outcome"].toString();
        if (outcome == "started") continue;
        const bool refused = outcome == "refused";
        const bool error = outcome == "error" || action == "derived.failed";
        if (action == "scope.set") ++m.scopeChanges;
        for (int ph : phaseOf[i]) {
            Count &k = phases[ph];
            ++k.entries;
            if (error) ++k.errors;
            if (refused) ++k.refused;
            if (k.first.isEmpty()) k.first = time;
            k.last = time;
        }
        if (!refused) {
            QString kind = disciplineOf(action);
            if (action == "tool.run" && mobileTools.contains(d["tool"].toString())) kind = "mobile";
            if (!kind.isEmpty()) disciplines << kind;
        }
        if (refused) {
            const QString reason = pr.machineText(d["error"].toString());
            const QString kind = refusalKind(action, reason);
            ++m.refusedByKind[kind];
            m.refused << QJsonObject{{"seq", e["seq"]}, {"time", time}, {"actor", e["actor"]}, {"action", action}, {"kind", kind}, {"reason", reason}};
        }
        // steps stopped before they reached nebula, as the agent's harness reported them (activity.record): blocked by
        // the case kit's permission rules, or an approval the examiner turned down
        if (action == "activity.record" && outcome == "ok") {
            const QJsonObject a = d["params"].toObject();
            const QString kind = a["kind"].toString().toLower();
            const bool rejected = kind == "approval" && a["reply"].toString().toLower().startsWith("reject");
            if (kind == "blocked" || rejected) {
                const QString what = firstString(a, {"tool", "action"});
                QString reason = firstString(a, {"reason", "summary"});
                for (const char *k : {"command", "url", "query", "path"})
                    if (!a[k].toString().trimmed().isEmpty()) reason += (reason.isEmpty() ? QString() : QStringLiteral(": ")) + a[k].toString();
                if (rejected) reason = "the examiner turned it down" + (reason.isEmpty() ? QString() : " (" + reason + ")");
                const QString k = rejected ? QStringLiteral("rejected by the examiner") : QStringLiteral("harness");
                ++m.refusedByKind[k];
                m.refused << QJsonObject{{"seq", e["seq"]}, {"time", time}, {"actor", e["actor"]},
                                         {"action", what.isEmpty() ? QStringLiteral("activity.record") : "harness: " + what}, {"kind", k},
                                         {"reason", pr.machineText(orNone(reason, "no reason recorded"))}};
            }
        }
        if (outcome == "error") {
            const QString why = pr.machineText(d["error"].toString());
            m.failed << QJsonObject{{"time", time}, {"actor", e["actor"]}, {"action", action}, {"error", why}};
            noteMissing(why);
        }
        if (action == "derived.failed") {
            const QString why = pr.machineText(d["reason"].toString());
            m.failed << QJsonObject{{"time", time}, {"actor", e["actor"]}, {"action", "derived.failed " + d["id"].toString() + " (" + d["kind"].toString() + ")"}, {"error", why}};
            noteMissing(why);
        }
        if (action == "derived.discarded") m.discarded << QJsonObject{{"id", d["id"]}, {"kind", d["kind"]}, {"time", time}, {"actor", e["actor"]}};
        if (action == "custody.repaired")
            m.repairs << QJsonObject{{"seq", e["seq"]}, {"time", time}, {"actor", e["actor"]}, {"removed_bytes", d["removed_bytes"]}, {"removed_sha256", d["removed_sha256"]}, {"saved_to", d["saved_to"]}};
        if (action == "tool.run") {
            ToolUse &u = useTool(d["tool"].toString(), d["version"].toString(), "custody (tool.run)");
            ++u.runs;
            if (u.first.isEmpty()) u.first = time;
            u.last = time;
            if (d["exit"].toInt() != 0) ++u.nonzero;
            // "truncated": output kept nowhere (runTool streams whole output to files when it has a folder for them)
            if (d["truncated"].toBool()) ++m.truncatedRuns;
            // a capture that ran for its planned time (stopped_at_timeout) ended normally
            if (d["timed_out"].toBool() || d.contains("error")) {
                const QString why = d["timed_out"].toBool() ? QStringLiteral("timed out") : pr.machineText(d["error"].toString());
                m.failed << QJsonObject{{"time", time}, {"actor", e["actor"]}, {"action", "tool.run " + d["tool"].toString()}, {"error", why}};
                noteMissing(why);
            }
        }
        // a verification that failed: the check at report time cannot see it any more once the cause was put right
        if (action == "case.verify" && outcome != "refused" && outcome != "error") {
            const QJsonObject r = d["result"].toObject();
            if (r.contains("ok") && !r["ok"].toBool()) {
                QStringList problems = problemList(d["problems"]);
                if (problems.isEmpty()) problems = problemList(r["problems"]);
                for (QString &x : problems) x = pr.machineText(x);
                QJsonObject f{{"seq", e["seq"]}, {"time", time}, {"actor", e["actor"]}, {"problems", QJsonArray::fromStringList(problems)}};
                for (const char *k : {"problems_total", "problem_count"})
                    if (d[k].isDouble() || r[k].isDouble()) f["problems_total"] = d[k].isDouble() ? d[k] : r[k];
                m.failedVerifications << f;
            }
        }
        if (action == "state.mismatch" || action == "state.adopted" || (action == "case.adopt_state" && outcome == "ok")) {
            QJsonObject o = d;
            o.remove("outcome");
            m.stateEvents << QJsonObject{{"seq", e["seq"]}, {"time", time}, {"actor", e["actor"]}, {"action", action}, {"details", pr.machine(o)}};
        }
        if (action == "report.build" && outcome == "ok") {
            const QJsonObject r = d["result"].toObject();
            QJsonObject o{{"seq", e["seq"]}, {"time", time}, {"actor", e["actor"]},
                          {"file", firstString(r, {"file", "path"})}, {"sha256", r["sha256"]}, {"json_sha256", r["json_sha256"]},
                          {"custody_head", r["custody_head"]}, {"integrity_ok", r["integrity_ok"]}, {"integrity_problems", r["integrity_problems"]}};
            if (r.contains("integrity_ok") && !r["integrity_ok"].toBool()) ++m.badEarlierReports;
            m.earlierReports << o;
        }
        // an annotation or correction of a sealed artifact, kept apart from it (the artifact is never touched)
        if (action == "derived.annotated" || action == "derived.annotate") {
            const QJsonObject params = d["params"].toObject();
            if (action == "derived.annotate" && outcome != "ok") continue;
            QJsonObject a{{"seq", e["seq"]}, {"time", time}, {"actor", e["actor"]}, {"action", action},
                          {"id", firstString(d, {"id", "derived"}).isEmpty() ? firstString(params, {"id", "derived"}) : firstString(d, {"id", "derived"})},
                          {"kind", firstString(d, {"annotation_kind", "type"}).isEmpty() ? firstString(params, {"kind", "type"}) : firstString(d, {"annotation_kind", "type"})},
                          {"text", pr.written(QString("annotation (custody seq %1)").arg(e["seq"].toInt()),
                                              firstString(d, {"text", "note", "annotation", "correction"}).isEmpty()
                                                  ? firstString(params, {"text", "note", "annotation", "correction"})
                                                  : firstString(d, {"text", "note", "annotation", "correction"}))}};
            m.annotations << a;
        }
    }
    // the store's own entries say it once; the dispatcher's entries are used only when the store wrote none
    {
        bool store = false;
        for (const QJsonValue &v : m.annotations) store |= v.toObject()["action"].toString() == "derived.annotated";
        QJsonArray kept;
        for (const QJsonValue &v : m.annotations)
            if (!store || v.toObject()["action"].toString() == "derived.annotated") {
                kept << v;
                ++m.annotationsOf[v.toObject()["id"].toString()];
            }
        m.annotations = kept;
    }
    m.unfinished = pr.machine(unfinishedSteps(custody));

    // findings, each with what its evidence references are
    for (qsizetype i = 0; i < s.findings.size(); ++i) {
        const QJsonObject in = s.findings[i].toObject();
        QJsonObject f = pr.written(itemName(in, "finding", i), QJsonValue(in)).toObject();
        QJsonArray refs;
        for (const QString &id : listOf(f["evidence"])) refs << refInfo(m, id);
        f["evidence_details"] = refs;
        const QString st = f["status"].toString();
        const QString category = f["category"].toString().toUpper();
        if (st != "withdrawn" && st != "refuted") {
            if (category.startsWith("MASVS") || category.startsWith("MASTG") || category.startsWith("MSTG")) disciplines << "mobile";
            if (category.startsWith("WSTG")) disciplines << "web";
        }
        if (st == "verified") (f["review_stale"].toBool() ? m.stale : m.verified) << f;
        else if (st == "refuted") m.refuted << f;
        else if (st == "withdrawn") m.withdrawn << f;
        else {
            ++m.unverifiedCount;
            if (m.includeDrafts) m.unverified << f;
        }
    }
    const auto order = [](const QJsonObject &a, const QJsonObject &b) {
        const int ra = severityRank(a), rb = severityRank(b);
        return ra != rb ? ra < rb : a["id"].toString() < b["id"].toString();
    };
    for (QList<QJsonObject> *l : {&m.verified, &m.stale, &m.unverified, &m.refuted, &m.withdrawn}) std::stable_sort(l->begin(), l->end(), order);
    // the reviewers who sign: those whose verification still covers a finding
    for (const QJsonObject &f : m.verified) {
        QString who;
        for (const QJsonValue &r : f["reviews"].toArray())
            if (r["verdict"].toString() == "verified") who = r["reviewer"].toString();
        if (!who.isEmpty() && !m.reviewers.contains(who)) m.reviewers << who;
    }

    // the kind of work the evidence and the artifacts show
    for (const QJsonValue &v : m.evidence) {
        const QJsonObject e = v.toObject();
        const QString method = e["method"].toString().toLower(), source = e["source"].toString().toLower();
        if (method.contains("adb") || e["tool"].toString() == "adb") disciplines << "mobile";
        if (method.startsWith("http") || method.contains("har import") || source.startsWith("http://") || source.startsWith("https://")) disciplines << "web";
    }
    static const QStringList mobileKinds{"apktool", "apk-triage", "jadx", "manifest", "frida", "frida-trace", "lldb-session"};
    static const QStringList webKinds{"bundle", "routes", "sourcemap", "browser-profile"};
    for (const QJsonValue &v : m.derived) {
        const QString kind = v.toObject()["kind"].toString();
        if (mobileKinds.contains(kind)) disciplines << "mobile";
        if (webKinds.contains(kind)) disciplines << "web";
    }
    m.disciplines = QStringList(disciplines.begin(), disciplines.end());
    m.disciplines.sort();

    // the tools: nebula itself first, then every external tool the record names
    m.tools << QJsonObject{{"tool", "nebula"}, {"version", QString(NEBULA_VERSION) + " (build " + NEBULA_BUILD + ")"}, {"runs", 0}, {"nonzero_exits", 0},
                           {"first", ""}, {"last", ""}, {"recorded_in", QJsonArray{"this report"}}};
    for (const QJsonValue &v : m.derived)
        if (!v.toObject()["tool"].toString().isEmpty()) useTool(v.toObject()["tool"].toString(), toolVersionOf(v.toObject()), "derived artifacts");
    for (const QJsonValue &v : m.evidence)
        if (!v.toObject()["tool"].toString().isEmpty()) useTool(v.toObject()["tool"].toString(), v.toObject()["tool_version"].toString(), "evidence acquisition");
    for (const ToolUse &u : tools) {
        QJsonArray seen;
        for (auto it = u.seen.begin(); it != u.seen.end(); ++it) seen << (it.key() == "custody (tool.run)" ? it.key() : QString("%1 (%2)").arg(it.key()).arg(it.value()));
        m.tools << QJsonObject{{"tool", u.tool}, {"version", u.version}, {"runs", u.runs}, {"nonzero_exits", u.nonzero},
                               {"first", u.first}, {"last", u.last}, {"recorded_in", seen}};
    }
    for (int i = 0; i < kPhaseCount; ++i) {
        const Count &k = phases[i];
        const int ran = k.entries - k.errors - k.refused;
        QString status = k.entries == 0 ? "not performed" : ran > 0 ? "performed" : k.errors > 0 ? "failed" : "refused";
        QString byReport;
        // the report performs two phases itself: it verifies the whole record, and it is the report
        if (i == kPreservationPhase) {
            status = m.integrityOk ? "performed" : "failed";
            byReport = m.integrityOk ? "verified again by this report" : "the verification by this report FAILED";
        }
        if (i == kReportingPhase) {
            status = "performed";
            byReport = "this report";
        }
        QStringList refs{kPhases[i].refs};
        if (m.web() && *kPhases[i].web) refs << kPhases[i].web;
        if (m.mobile() && *kPhases[i].mobile) refs << kPhases[i].mobile;
        QJsonObject ph{{"phase", kPhases[i].name}, {"standards", refs.join("; ")}, {"status", status}, {"custody_entries", k.entries},
                       {"errors", k.errors}, {"refused", k.refused}, {"first", k.first}, {"last", k.last}};
        if (!byReport.isEmpty()) ph["by_report"] = byReport;
        m.phases << ph;
    }

    // lineage: evidence parents and derived inputs, between items whose ids are ids and nothing else
    for (const QJsonValue &v : m.evidence) {
        const QJsonObject e = v.toObject();
        if (!itemId().match(e["id"].toString()).hasMatch()) {
            ++m.skippedNodes;
            continue;
        }
        m.nodes << QJsonObject{{"id", e["id"]}, {"type", "evidence"}, {"label", e["name"]}};
        const QString parent = e["parent"].toString();
        if (itemId().match(parent).hasMatch()) m.edges << QJsonObject{{"from", parent}, {"to", e["id"]}, {"relation", "parent"}};
    }
    for (const QJsonValue &v : m.derived) {
        const QJsonObject d = v.toObject();
        if (!itemId().match(d["id"].toString()).hasMatch()) {
            ++m.skippedNodes;
            continue;
        }
        m.nodes << QJsonObject{{"id", d["id"]}, {"type", "derived"}, {"label", d["kind"]}, {"state", derivedState(d)}};
        for (const QString &in : listOf(d["inputs"]))
            if (itemId().match(in).hasMatch()) m.edges << QJsonObject{{"from", in}, {"to", d["id"]}, {"relation", "input"}};
    }
    m.rewritten = pr.rewritten();
    m.rewrittenTotal = pr.rewrittenTotal();
    return m;
}

// --- rendering --------------------------------------------------------------------------------------------------

struct Rendered {
    QString source;
    QStringList sections;
    QJsonObject truncated;
    int blocks = 0;
};

QString buildText() { return QString(NEBULA_VERSION) + " (build " + NEBULA_BUILD + ")"; }

class Renderer {
public:
    Renderer(const Model &m, const Limits &lim) : m(m), lim(lim) {}

    Rendered render() {
        Report::t_cuts = 0;
        t_cellCap = lim.cell;
        d.front(m.title);
        const QJsonObject &i = m.info;
        d.md("# " + mdInline(m.title, lim.title) + "\n\n**Case** " + mdInline(i["id"].toString()) + " · **Examiner** " + mdInline(orNone(i["examiner"].toString())) +
             " · **Generated** " + m.generated + " by " + mdInline(m.actor) + " with nebula " + mdInline(buildText()));
        if (!m.integrityOk)
            d.component("nebula:callout", callout("danger", "INTEGRITY CHECK FAILED",
                                                  QString("The integrity check at report time found **%1 problem(s)** in the case record. Treat the affected "
                                                          "items as unreliable until the cause is explained: see *Integrity statement*.")
                                                      .arg(m.problems.size())));
        else if (m.historyFailures())
            d.component("nebula:callout", callout("warning", "Integrity history",
                                                  "The record verifies at report time, but earlier in the case " + historyText() +
                                                      ". See *Integrity history* in the integrity statement."));
        summary();
        authorization();
        methodology();
        verifiedFindings();
        if (m.includeDrafts) unverifiedFindings();
        evidenceRegister();
        derivedArtifacts();
        lineage();
        timeline();
        toolInventory();
        integrity();
        afterClosing();
        limitations();
        signOff();
        appendix();
        if (Report::t_cuts) truncated["texts"] = Report::t_cuts;
        t_cellCap = 0;
        return {d.source(), sections, truncated, d.blocks()};
    }

private:
    const Model &m;
    const Limits &lim;
    Doc d;
    QStringList sections;
    QJsonObject truncated;
    int number = 0;

    void more(const char *key, qsizetype n) {
        if (n > 0) truncated[key] = truncated[key].toInt() + int(n);
    }

    // "2 verification(s) failed, 1 state file was found changed outside nebula and 1 report was built while the check failed"
    QString historyText() const {
        QStringList parts;
        if (!m.failedVerifications.isEmpty()) parts << QString("%1 verification(s) failed").arg(m.failedVerifications.size());
        if (!m.stateEvents.isEmpty()) parts << QString("%1 change(s) of a case file outside nebula were found or adopted").arg(m.stateEvents.size());
        if (m.badEarlierReports) parts << QString("%1 report(s) were built while the integrity check failed").arg(m.badEarlierReports);
        if (parts.size() > 1) return parts.mid(0, parts.size() - 1).join(", ") + " and " + parts.last();
        return parts.join("");
    }

    void section(const QString &title) {
        const QString t = QString::number(++number) + ". " + title;
        sections << t;
        d.md("## " + t);
    }

    // a register table, capped; says how many rows were left out and where they are
    void table(const QString &title, const QStringList &cols, QList<QJsonArray> rows, const QString &key, int cap = -1) {
        if (rows.isEmpty()) {
            d.md("None recorded.");
            return;
        }
        const int limit = cap < 0 ? lim.rows : cap;
        const qsizetype total = rows.size();
        if (total > limit) rows = rows.mid(0, limit);
        if (d.room(20)) d.component("nebula:table", tableBody(title, cols, rows));
        else d.md("**" + mdInline(title) + "**\n\n" + mdTable(cols, rows));
        if (total > rows.size()) {
            truncated[key] = int(total - rows.size());
            d.md(QString("*Showing %1 of %2 rows; all of them are in %3.*").arg(rows.size()).arg(total).arg(mdInline(m.jsonName)));
        }
    }

    // the findings of one section, as many as the limits let the document hold; the rest are in the twin
    QList<QJsonObject> shown(const QList<QJsonObject> &l, const QString &what) {
        if (lim.findings < 0 || l.size() <= lim.findings) return l;
        more("findings", l.size() - lim.findings);
        d.md(QString("*%1 %2 are not shown here, to keep the document within the viewer's limits: all of them are in %3.*")
                 .arg(l.size() - lim.findings)
                 .arg(what)
                 .arg(mdInline(m.jsonName)));
        return l.mid(0, lim.findings);
    }

    void summary() {
        section("Summary");
        QMap<QString, int> bySeverity;
        for (const QJsonObject &f : m.verified) ++bySeverity[f["severity"].toString()];
        QStringList items;
        const auto item = [&](const QString &label, const QJsonValue &value, const QString &tone = {}, const QString &hint = {}) {
            items << "  - " + flowMap({{"label", label}, {"value", value}, {"tone", tone.isEmpty() ? QJsonValue() : QJsonValue(tone)},
                                       {"hint", hint.isEmpty() ? QJsonValue() : QJsonValue(hint)}});
        };
        // twelve items at most (the stats component's limit): findings whose review went stale are a note on the verified count
        item("Evidence items", int(m.evidence.size()));
        item("Derived artifacts", int(m.derived.size()));
        item("Custody entries", m.entries);
        item("Verified findings", int(m.verified.size()), m.stale.isEmpty() ? QString() : QStringLiteral("bad"),
             m.stale.isEmpty() ? QString() : QString("%1 more changed after review").arg(m.stale.size()));
        for (const QString &s : kSeverityOrder) {
            const int n = bySeverity.value(s);
            item("Verified " + s, n, n > 0 && (s == "critical" || s == "high") ? "bad" : "");
        }
        item("Unverified findings", m.unverifiedCount, m.unverifiedCount ? "neutral" : "");
        item("Refuted findings", int(m.refuted.size()));
        item("Integrity", m.integrityOk ? "verified" : "FAILED", !m.integrityOk ? "bad" : m.historyFailures() ? "neutral" : "good",
             m.integrityOk && m.historyFailures() ? QString("%1 earlier failure(s) on record").arg(m.historyFailures()) : QString());
        d.component("nebula:stats", "items:\n" + items.join('\n') + "\n");

        const QJsonObject &i = m.info;
        QList<QJsonArray> rows{{"Case", i["id"].toString()},
                               {"Title", i["title"].toString()},
                               {"Purpose", orNone(i["purpose"].toString(), "not recorded")},
                               {"Examiner", orNone(i["examiner"].toString(), "not recorded")},
                               {"Disciplines", orNone(listOf(i["methodology"]).join(", "), "not recorded")},
                               {"Status", i["status"].toString()},
                               {"Opened", i["created"].toString() + " by " + i["created_by"].toString()},
                               {"Workstation", i["host"].toObject()["hostname"].toString() + " (" + i["host"].toObject()["os"].toString() + ")"},
                               {"Case created with", "nebula " + i["nebula_version"].toString()},
                               {"Report built with", "nebula " + buildText()}};
        d.component("nebula:table", tableBody("Case", {"Field", "Value"}, rows));
        if (!i["conclusion"].toString().trimmed().isEmpty()) d.md("**Conclusion**\n\n" + mdBlock(i["conclusion"].toString(), lim.text));
        d.md(QString("This report covers %1 evidence item(s), %2 derived artifact(s) and %3 custody entries. It states %4 verified finding(s)%5%6; "
                     "%7 finding(s) were considered and refuted.")
                 .arg(m.evidence.size())
                 .arg(m.derived.size())
                 .arg(m.entries)
                 .arg(m.verified.size())
                 .arg(m.stale.isEmpty() ? QString()
                                        : QString(", plus %1 that changed after their review and are not relied on until reviewed again").arg(m.stale.size()))
                 .arg(m.unverifiedCount ? QString(" and %1 unverified one(s), which are leads and not conclusions").arg(m.unverifiedCount) : QString())
                 .arg(m.refuted.size()));
    }

    void authorization() {
        section("Authorization and scope");
        const QJsonObject a = m.scope["authorization"].toObject();
        const QJsonObject t = m.scope["targets"].toObject();
        QList<QJsonArray> rows{{"Authorized by", orNone(a["authorized_by"].toString(), "NOT RECORDED")},
                               {"Reference", orNone(a["reference"].toString(), "NOT RECORDED")},
                               {"Granted", orNone(a["granted"].toString(), "not recorded")},
                               {"Expires", orNone(a["expires"].toString(), "no end date")},
                               {"Statement", orNone(a["statement"].toString(), "not recorded")},
                               {"Status at report time", m.authProblem.isEmpty() ? QStringLiteral("valid") : "NOT VALID: " + m.authProblem},
                               {"Authorized hosts", orNone(listOf(t["hosts"]).join(", "))},
                               {"Authorized packages", orNone(listOf(t["packages"]).join(", "))},
                               {"Examiner-controlled devices", orNone(listOf(t["devices"]).join(", "))},
                               {"Emulators (lab devices)", t["lab_devices"].toBool(true) ? QStringLiteral("in scope") : QStringLiteral("not in scope")}};
        d.component("nebula:table", tableBody("Authorization", {"Field", "Value"}, rows));
        const QStringList rules = listOf(m.scope["rules"]);
        if (rules.isEmpty()) {
            d.md("No rules of engagement were recorded.");
        } else {
            QString list = "**Rules of engagement**\n\n";
            for (qsizetype k = 0; k < rules.size() && k < lim.rows; ++k) list += "- " + mdInline(rules[k], lim.note) + "\n";
            if (rules.size() > lim.rows) {
                more("rules", rules.size() - lim.rows);
                list += QString("\n*%1 more rule(s) are in %2.*\n").arg(rules.size() - lim.rows).arg(mdInline(m.jsonName));
            }
            d.md(list);
        }
        d.md(QString("Active steps (network, devices, app processes) are refused by nebula without a current authorization and outside these "
                     "targets. The scope was set or changed %1 time(s); every change, with its before and after, is in the custody log.")
                 .arg(m.scopeChanges));
        if (m.scopeEdited)
            d.component("nebula:callout", callout("danger", "scope.json was changed outside nebula",
                                                  "The scope file does not match the custody log. This section shows the scope the custody log "
                                                  "recorded last, and nebula refuses every active step until `case.scope` records the scope again."));
        if (m.refused.isEmpty()) return;
        QStringList kinds;
        for (auto it = m.refusedByKind.begin(); it != m.refusedByKind.end(); ++it) kinds << QString("%1 %2").arg(it.value()).arg(it.key());
        d.md(QString("%1 step(s) were refused and did not run (%2). A step is refused when it reaches outside the scope (scope), runs "
                     "without a current authorization (authorization), is a review the review gate stops: by someone who wrote or changed "
                     "the finding, from their session, by a role that may not review, or without the notes a verdict needs (review gate), "
                     "changes a closed case (closure), works from a case file changed outside nebula, is not the caller's role to take "
                     "(role), or asks for a path that is not allowed (path). The agents' harness also stops steps before they reach "
                     "nebula, by the case kit's permission rules (harness), and the examiner may turn down a live step an agent asks to "
                     "run (rejected by the examiner). Each refusal is in the custody log.")
                 .arg(m.refused.size())
                 .arg(kinds.join(", ")));
        QList<QJsonArray> refusedRows;
        for (const QJsonValue &v : m.refused) {
            const QJsonObject r = v.toObject();
            refusedRows << QJsonArray{r["seq"], r["time"], r["actor"], r["action"], r["kind"], clip(r["reason"].toString(), 400)};
        }
        table("Refused steps", {"Seq", "Time (UTC)", "Actor", "Action", "Kind", "Reason"}, refusedRows, "refused_steps", lim.failures);
    }

    void methodology() {
        section("Methodology");
        QStringList guides;
        if (m.web()) guides << "web work (OWASP WSTG)";
        if (m.mobile()) guides << "mobile work (OWASP MASTG and MASVS, NIST SP 800-101)";
        d.md("The examination was done within the frameworks below. A testing guide is named only for the kind of work the record shows" +
             (guides.isEmpty() ? QStringLiteral(": it shows no web or mobile testing, so none is named.") : ": " + guides.join(" and ") + ".") +
             " The phases are derived from the custody log: what was actually done, not what was planned.");
        QList<QJsonArray> rows;
        for (const Standard &s : kStandards)
            if (m.applies(s.when)) rows << QJsonArray{s.id, s.title, s.applied};
        d.component("nebula:table", tableBody("Standards", {"Standard", "Title", "How it is applied"}, rows));
        QStringList items;
        for (const QJsonValue &v : m.phases) {
            const QJsonObject p = v.toObject();
            const QString st = p["status"].toString();
            const QString status = st == "performed" ? "done" : st == "failed" ? "failed" : "skipped";
            QString note = p["by_report"].toString();
            if (p["custody_entries"].toInt() > 0) {
                note = (note.isEmpty() ? QString() : note + "; ") + QString::number(p["custody_entries"].toInt()) + " custody entries, " +
                       p["first"].toString() + " to " + p["last"].toString();
                if (p["errors"].toInt()) note += QString(", %1 failed").arg(p["errors"].toInt());
                if (p["refused"].toInt()) note += QString(", %1 refused by the case's rules").arg(p["refused"].toInt());
            } else if (note.isEmpty()) {
                note = "not performed in this case";
            }
            items << "  - " + flowMap({{"text", "**" + mdInline(p["phase"].toString()) + "** (" + mdInline(p["standards"].toString()) + ")"},
                                       {"status", status}, {"note", note}});
        }
        d.component("nebula:checklist", "title: " + yamlString("Phases performed") + "\nitems:\n" + items.join('\n') + "\n");
    }

    enum class Standing { Verified, Stale, Unverified };

    QString reviewLines(const QJsonArray &reviews) {
        QString body;
        const qsizetype shownReviews = std::min<qsizetype>(reviews.size(), lim.steps);
        // the latest reviews are the ones that count: the earliest are left to the twin
        for (qsizetype k = reviews.size() - shownReviews; k < reviews.size(); ++k) {
            const QJsonObject r = reviews[k].toObject();
            body += "- **" + mdInline(r["verdict"].toString(), 40) + "** by " + mdInline(r["reviewer"].toString(), 120) + ", " + mdInline(r["time"].toString(), 40) +
                    ": " + mdInline(r["notes"].toString(), lim.note) + "\n";
        }
        if (reviews.size() > shownReviews) {
            more("reviews", reviews.size() - shownReviews);
            body += QString("\n*%1 earlier review(s) are in %2.*\n").arg(reviews.size() - shownReviews).arg(mdInline(m.jsonName));
        }
        return body;
    }

    // One finding. Tables need component blocks; once the document's block budget runs low they become Markdown tables.
    void finding(const QJsonObject &f, Standing standing) {
        const QString id = f["id"].toString();
        QString head = "### " + mdInline(id, 40) + " · " + mdInline(f["title"].toString(), lim.title) + "\n\n";
        const QString marker = standing == Standing::Unverified ? QStringLiteral(" (NOT verified)")
                               : standing == Standing::Stale   ? " (REVIEW STALE: " + mdInline(f["review_stale_reason"].toString(), lim.title) + ")"
                                                                : QString();
        // everyone who wrote what the finding says; none of them could review it
        QStringList editors = listOf(f["editors"]);
        editors.removeAll(f["author"].toString());
        head += "**Severity** " + mdInline(orNone(f["severity"].toString(), "unset"), 40) + " · **Category** " + mdInline(orNone(f["category"].toString(), "unset"), 120) +
                " · **Confidence** " + mdInline(orNone(f["confidence"].toString(), "unstated"), 40) + " · **Status** " + mdInline(f["status"].toString(), 40) + marker +
                " · **Author** " + mdInline(f["author"].toString(), 120) + (editors.isEmpty() ? QString() : " · **Edited by** " + mdInline(editors.join(", "), lim.title)) + "\n\n";
        head += "**Statement**\n\n" + orNone(mdBlock(f["summary"].toString(), lim.text), "*No statement recorded.*");
        d.md(head);

        QList<QJsonArray> rows;
        for (const QJsonValue &v : f["evidence_details"].toArray()) {
            const QJsonObject r = v.toObject();
            rows << QJsonArray{r["id"], r["type"], r["name"], r["sha256"], r["integrity"]};
        }
        const QStringList cols{"ID", "Type", "Name", "SHA-256 (manifest for derived)", "Integrity"};
        const qsizetype refs = rows.size();
        if (refs > lim.rows) {
            rows = rows.mid(0, lim.rows);
            more("evidence_references", refs - lim.rows);
        }
        if (rows.isEmpty()) d.md("*No evidence is referenced.*");
        else if (d.room(45)) d.component("nebula:table", tableBody("Evidence for " + id, cols, rows));
        else d.md("**Evidence**\n\n" + mdTable(cols, rows));

        QString body;
        const QStringList steps = listOf(f["steps"]);
        if (!steps.isEmpty()) {
            body += "**Reproduction**\n\n";
            const qsizetype shownSteps = std::min<qsizetype>(steps.size(), lim.steps);
            for (qsizetype n = 0; n < shownSteps; ++n) body += QString::number(n + 1) + ". " + mdInline(steps[n], lim.note) + "\n";
            if (steps.size() > shownSteps) {
                more("steps", steps.size() - shownSteps);
                body += QString("\n*%1 more step(s) are in %2.*\n").arg(steps.size() - shownSteps).arg(mdInline(m.jsonName));
            }
            body += "\n";
        }
        for (const auto &[key, label] : {std::pair<const char *, const char *>{"hypothesis", "Hypothesis and alternatives"}, {"impact", "Impact"}, {"recommendation", "Recommendation"}})
            if (!f[key].toString().trimmed().isEmpty()) body += QString("**%1**\n\n").arg(label) + mdBlock(f[key].toString(), lim.text) + "\n\n";
        const QJsonArray reviews = f["reviews"].toArray();
        body += "**Review**\n\n";
        if (reviews.isEmpty()) body += "*Not reviewed yet.*\n";
        body += reviewLines(reviews);
        d.md(body);
    }

    void verifiedFindings() {
        section("Verified findings");
        if (m.verified.isEmpty()) {
            d.md("No finding has been verified by an independent reviewer.");
        } else {
            d.md("Each finding below carries a *verified* review recorded by an actor other than those who wrote or changed it (actors as "
                 "nebula records them: the role, the pane and, when the agent's harness gives it, the session); the review notes say what "
                 "the reviewer checked. They are ordered by severity.");
            for (const QJsonObject &f : shown(m.verified, "verified findings")) finding(f, Standing::Verified);
        }
        if (m.stale.isEmpty()) return;
        // the review recorded what it saw (the finding's content and the hashes of what it cites); this no longer matches
        d.component("nebula:callout", callout("danger", "Changed after the review",
                                              "These findings were verified, but the finding or an item it cites changed after the review, so the "
                                              "review no longer covers them. They are **not** conclusions of this report until they are reviewed again."));
        for (const QJsonObject &f : shown(m.stale, "findings whose review went stale")) finding(f, Standing::Stale);
    }

    void unverifiedFindings() {
        section("Unverified findings (draft and needs-work)");
        if (m.unverified.isEmpty()) {
            d.md("None: every finding was reviewed.");
            return;
        }
        d.component("nebula:callout", callout("warning", "Not verified",
                                              "These findings have **not** been verified by an independent reviewer. They are leads, not conclusions, "
                                              "and nothing in this report rests on them."));
        for (const QJsonObject &f : shown(m.unverified, "unverified findings")) finding(f, Standing::Unverified);
    }

    void evidenceRegister() {
        section("Evidence register");
        d.md("Every original as acquired: copied into the case, hashed and made read-only. SHA-1 and MD5 are in " + mdInline(m.jsonName) +
             ". Credentials in the case's text (tokens, passwords, cookies, URL query values) are masked in this report as `…(N chars, fp X)`, "
             "with a fingerprint keyed to this case; the clear values stay in the evidence. Output of a command run on a device names the "
             "command, and a response fetched over HTTP its status.");
        QList<QJsonArray> rows;
        for (const QJsonValue &v : m.evidence) {
            const QJsonObject e = v.toObject();
            const QJsonObject chk = m.evCheck.value(e["id"].toString());
            const QString integrity = chk.isEmpty() ? "not checked" : chk["ok"].toBool() ? "verified" : "FAILED";
            QString source = e["source"].toString();
            const int status = e["http"].toObject()["status"].toInt();
            if (status > 0) source += QString(" (HTTP %1)").arg(status);
            // what a device printed is told apart by what was run (android.shell records it, masked)
            if (!e["command"].toString().trimmed().isEmpty()) {
                source += " · command: " + e["command"].toString();
                if (e["exit"].isDouble()) source += QString(" (exit %1)").arg(e["exit"].toInt());
            }
            rows << QJsonArray{e["id"], e["name"], e["size"], e["sha256"], clip(source, lim.note), e["method"], e["acquired"], e["acquired_by"], e["parent"], integrity};
        }
        table("Evidence", {"ID", "Name", "Size (bytes)", "SHA-256", "Source", "Method", "Acquired (UTC)", "By", "Parent", "Integrity"}, rows, "evidence");
    }

    void derivedArtifacts() {
        section("Derived artifacts");
        d.md("What tools made from the evidence, each closed with a SHA-256 manifest of its files: sealed when its tool succeeded, failed "
             "when it did not (a failed attempt is kept as it is, and no finding can be verified on it).");
        QList<QJsonArray> rows;
        for (const QJsonValue &v : m.derived) {
            const QJsonObject x = v.toObject();
            const QString state = derivedState(x);
            QString status = state == "failed" ? "failed: " + clip(failureOf(x), 300) : state == "open" ? QStringLiteral("open (not sealed)") : state;
            if (const int n = m.annotationsOf.value(x["id"].toString())) status += QString("; %1 annotation(s) after the seal").arg(n);
            rows << QJsonArray{x["id"], x["kind"], listOf(x["inputs"]).join(", "), x["tool"], toolVersionOf(x), clip(x["command"].toString(), 400), status, x["files"],
                               x["manifest_sha256"]};
        }
        table("Derived artifacts", {"ID", "Kind", "Inputs", "Tool", "Version", "Command", "Status", "Files", "Manifest SHA-256"}, rows, "derived");
        if (!m.annotations.isEmpty()) {
            d.md("Annotations and corrections recorded after an artifact was sealed (`derived.annotate`). The artifact itself is unchanged, "
                 "so its manifest still verifies; read each one with its annotations.");
            QList<QJsonArray> arows;
            for (const QJsonValue &v : m.annotations) {
                const QJsonObject a = v.toObject();
                arows << QJsonArray{a["id"], a["seq"], a["time"], a["actor"], orNone(a["kind"].toString(), "annotation"), clip(a["text"].toString(), lim.note)};
            }
            table("Annotations", {"Artifact", "Seq", "Time (UTC)", "By", "Kind", "Text"}, arows, "annotations");
        }
        if (m.discarded.isEmpty()) return;
        QStringList gone;
        for (const QJsonValue &v : m.discarded) gone << v.toObject()["id"].toString() + " (" + v.toObject()["kind"].toString() + ")";
        d.md("Discarded before their step ran, with what they held recorded in the custody log (their ids are not given out again): " +
             mdInline(gone.join(", "), 2000) + ".");
    }

    void lineage() {
        section("Evidence lineage");
        if (m.nodes.isEmpty()) {
            d.md("No evidence was acquired.");
            return;
        }
        // node ids are the diagram's own: a record's id is only ever shown through its sanitized label
        QHash<QString, QString> node;
        QString src = "flowchart LR\n";
        for (const QJsonValue &v : m.nodes) {
            if (node.size() >= lim.nodes) break;
            const QJsonObject n = v.toObject();
            const QString id = n["id"].toString();
            if (node.contains(id)) continue;
            const QString key = "n" + QString::number(node.size());
            node[id] = key;
            const QString state = n["state"].toString();
            // the state goes first so that a long kind cannot push it out of the cut label
            const QString label = mermaidLabel(id + (state == "failed" || state == "open" ? " " + state : QString()) + " " + n["label"].toString());
            src += n["type"].toString() == "evidence" ? "  " + key + "[(\"" + label + "\")]\n" : "  " + key + "[\"" + label + "\"]\n";
        }
        int edges = 0;
        for (const QJsonValue &v : m.edges) {
            const QJsonObject e = v.toObject();
            const QString from = node.value(e["from"].toString()), to = node.value(e["to"].toString());
            if (from.isEmpty() || to.isEmpty()) continue;
            src += "  " + from + (e["relation"].toString() == "parent" ? " -.-> " : " --> ") + to + "\n";
            ++edges;
        }
        QStringList failed;
        for (const QJsonValue &v : m.problems) {
            const QString key = node.value(v.toObject()["item"].toString());
            if (!key.isEmpty() && !failed.contains(key)) failed << key;
        }
        if (!failed.isEmpty()) src += "  classDef failed stroke:#d0312d,stroke-width:3px\n  class " + failed.join(',') + " failed\n";
        d.md("Evidence originals (cylinders) and derived artifacts (boxes). A solid arrow is a tool's input, a dotted arrow an "
             "original extracted from another one. An artifact whose tool failed, or that was never sealed, says so after its id." +
             QString(failed.isEmpty() ? "" : " Items outlined in red failed the integrity check."));
        d.component("mermaid", src);
        if (node.size() < m.nodes.size() || edges < m.edges.size()) {
            truncated["lineage_nodes"] = int(m.nodes.size() - node.size());
            d.md(QString("*The diagram shows %1 of %2 artifacts and %3 of %4 links; the full lineage is in %5.*")
                     .arg(node.size())
                     .arg(m.nodes.size())
                     .arg(edges)
                     .arg(m.edges.size())
                     .arg(mdInline(m.jsonName)));
        }
        if (m.skippedNodes)
            d.md(QString("*%1 record(s) whose id is not an evidence or artifact id are left out of the diagram (see the integrity statement).*").arg(m.skippedNodes));
    }

    void timeline() {
        section("Timeline");
        QList<QJsonArray> rows;
        for (const QJsonValue &v : m.timeline) {
            const QJsonObject e = v.toObject();
            rows << QJsonArray{e["utc"], clip(e["description"].toString(), 1000), e["kind"], e["source"], e["id"], e["added_by"]};
        }
        if (!rows.isEmpty())
            d.md("Dated events, in UTC. Events reconstructed from the evidence name the item they come from; process events (kind "
                 "custody: the engagement, a report delivered) are the examiners' own record of the work.");
        table("Timeline", {"Time (UTC)", "Event", "Kind", "Source", "ID", "Added by"}, rows, "timeline");
    }

    void toolInventory() {
        section("Tool inventory");
        QList<QJsonArray> rows;
        for (const QJsonValue &v : m.tools) {
            const QJsonObject t = v.toObject();
            QStringList seen;
            for (const QJsonValue &s : t["recorded_in"].toArray()) seen << s.toString();
            // a tool named only by derived artifacts ran outside nebula's runner (derived.begin): it has no run count
            const QJsonValue runs = t["runs"].toInt() > 0 ? t["runs"] : QJsonValue("n/a");
            rows << QJsonArray{t["tool"], orNone(t["version"].toString(), "unknown"), runs, t["nonzero_exits"], t["first"], t["last"], seen.join(", ")};
        }
        d.md("nebula itself, by its version and the exact source it was built from, and every external tool the case record names, with "
             "the version it reported. Runs come from the custody log's tool.run entries (n/a: the tool ran outside nebula's runner, "
             "and the artifacts it made name it); a non-zero exit is not necessarily a failure (some tools use it to report what they "
             "found).");
        table("Tools", {"Tool", "Version", "Runs", "Non-zero exits", "First run", "Last run", "Recorded in"}, rows, "tools");
    }

    QString snapshotText() const {
        const QJsonObject &s = m.snapshot;
        QString t = QString("one state of the record, read under the case lock at custody entry %1: no step could be recorded while the "
                            "custody log, the case files, the records and the findings were read and checked against each other. The "
                            "originals and the artifacts' files were re-hashed just before (%2)")
                        .arg(m.entries)
                        .arg(s["rehashed_at"].toString());
        if (s["head_unchanged"].toBool()) {
            t += ", and no entry was recorded between the re-hash and the read";
        } else {
            const QStringList later = listOf(s["not_rehashed"]);
            t += QString(". Entries were recorded while the files were hashed (%1 attempts)").arg(s["attempts"].toInt());
            t += later.isEmpty() ? QStringLiteral("; every item was re-hashed all the same")
                                 : "; these items, recorded meanwhile, were checked against their records and the custody log without "
                                   "re-hashing: " + later.join(", ");
        }
        return t + ".";
    }

    // the tool results a harness kept in the case because they were too large for it to carry (.nebula/results/)
    QString keptText() const {
        if (m.keptResults.isEmpty()) return QStringLiteral("none recorded");
        int ok = 0;
        for (const QJsonValue &v : m.keptResults) ok += v.toObject()["ok"].toBool();
        return QString("%1 of %2 file(s) the harness kept in .nebula/results/ match the SHA-256 it recorded (listed in Appendix B)")
            .arg(ok)
            .arg(m.keptResults.size());
    }

    void integrity() {
        section("Integrity statement");
        const QJsonObject chain = m.verify["chain"].toObject();
        // sealed and failed artifacts are both checked against their manifests; open ones have nothing to check yet
        int evOk = 0, sealed = 0, sealedOk = 0, failedN = 0, failedOk = 0;
        for (const QJsonValue &v : m.verify["evidence"].toArray()) evOk += v.toObject()["ok"].toBool();
        for (const QJsonValue &v : m.verify["derived"].toArray()) {
            const QJsonObject r = v.toObject();
            if (r.contains("note")) continue;
            const bool failed = m.dv.contains(r["id"].toString()) && derivedState(m.dv[r["id"].toString()]) == "failed";
            ++(failed ? failedN : sealed);
            (failed ? failedOk : sealedOk) += r["ok"].toBool();
        }
        int stateChecked = 0, stateOk = 0;
        for (const QJsonValue &v : m.verify["state"].toArray()) {
            const QJsonObject r = v.toObject();
            if (r.contains("note")) continue;   // no hash recorded for it (a case made before nebula recorded them)
            ++stateChecked;
            stateOk += r["ok"].toBool();
        }
        int reviewsOk = 0;
        const qsizetype reviews = m.verify["findings"].toArray().size();
        for (const QJsonValue &v : m.verify["findings"].toArray()) reviewsOk += v.toObject()["ok"].toBool();

        const QString chainText = m.chainOk          ? QString("intact: %1 entries, each hashed and chained to the previous one").arg(m.entries)
                                  : !m.head.isEmpty() ? QString("%1 entries chain correctly, but: %2").arg(m.entries).arg(m.chainProblem)
                                                      : "BROKEN: " + m.chainProblem;
        QString text;
        if (m.integrityOk) {
            text = QString("At %1 the case record verified: the custody chain is intact (%2 entries, head `%3`), all %4 evidence original(s) "
                           "match their recorded SHA-256, all %5 sealed derived artifact(s) match their manifests, and every case file "
                           "matches the SHA-256 the custody log recorded for it.")
                       .arg(m.verify["checked"].toString())
                       .arg(m.entries)
                       .arg(m.head)
                       .arg(evOk)
                       .arg(sealed);
            if (m.historyFailures()) text += " Earlier in the case, " + historyText() + ": see *Integrity history* below.";
        } else {
            text = QString("At %1 the integrity check **FAILED** with %2 problem(s), listed below. Custody chain: %3. Until each problem is "
                           "explained, the affected items cannot be relied on.")
                       .arg(m.verify["checked"].toString())
                       .arg(m.problems.size())
                       .arg(mdInline(chainText, 600));
        }
        const QString tone = !m.integrityOk ? "danger" : m.historyFailures() ? "warning" : "success";
        const QString title = !m.integrityOk ? "INTEGRITY CHECK FAILED" : m.historyFailures() ? "Integrity verified now; earlier checks failed" : "Integrity verified";
        d.component("nebula:callout", callout(tone, title, text));

        QList<QJsonArray> rows{{"Custody chain", chainText},
                               {"Custody head (SHA-256)", !m.head.isEmpty() ? m.head : QStringLiteral("unavailable: the chain is broken")}};
        if (!m.expectHead.isEmpty())
            rows << QJsonArray{"Expected head (given)", chain["expected_head_found"].toBool()
                                                            ? m.expectHead + ": in the log, so no entry up to it was removed or rewritten"
                                                            : m.expectHead + ": NOT in the log (entries were removed or the log was rewritten)"};
        QString derivedText = QString("%1 of %2 sealed artifacts match their manifests").arg(sealedOk).arg(sealed);
        if (failedN) derivedText += QString("; %1 of %2 failed ones (kept as they are) match theirs").arg(failedOk).arg(failedN);
        derivedText += QString("; %1 still open").arg(m.openDerived.size());
        if (!m.discarded.isEmpty()) derivedText += QString("; %1 discarded, and gone as recorded").arg(m.discarded.size());
        QString repairs = "none";
        if (!m.repairs.isEmpty()) {
            QStringList l;
            for (const QJsonValue &v : m.repairs) {
                const QJsonObject r = v.toObject();
                l << QString("%1 by %2: %3 bytes of an interrupted write cut off (SHA-256 %4), kept in %5")
                         .arg(r["time"].toString(), r["actor"].toString())
                         .arg(r["removed_bytes"].toInt())
                         .arg(r["removed_sha256"].toString(), r["saved_to"].toString());
            }
            repairs = l.join("; ");
        }
        rows << QJsonArray{"Evidence originals", QString("%1 of %2 match their recorded SHA-256").arg(evOk).arg(m.verify["evidence"].toArray().size())}
             << QJsonArray{"Derived artifacts", derivedText}
             << QJsonArray{"Case files", QString("%1 of %2 (case.json, scope.json, findings.json, tasks.json, timeline.json) match the SHA-256 the "
                                                 "custody log recorded for them")
                                             .arg(stateOk)
                                             .arg(stateChecked)}
             << QJsonArray{"Reviews", QString("%1 of %2 verified finding(s) are as their review saw them").arg(reviewsOk).arg(reviews)}
             << QJsonArray{"Kept tool results", keptText()}
             << QJsonArray{"Case kit", kitText()}
             << QJsonArray{"Custody repairs", repairs}
             << QJsonArray{"Earlier failed checks", m.historyFailures() ? historyText() : QStringLiteral("none recorded")}
             << QJsonArray{"Checked at (UTC)", m.verify["checked"].toString()}
             << QJsonArray{"Record read as", snapshotText()}
             << QJsonArray{"Method", "every custody entry re-hashed, checked against the previous entry's hash and against the exact form nebula "
                                     "writes; every original re-hashed with SHA-256 and its record checked against its custody entry; every file "
                                     "of every sealed or failed derived artifact re-hashed against its manifest; each case file checked against "
                                     "the SHA-256 its last custody entry recorded; each verified finding checked against what its review saw; each "
                                     "tool result a harness kept in .nebula/results/ re-hashed against the SHA-256 its activity entry recorded"};
        d.component("nebula:table", tableBody("Verification at report time", {"Check", "Result"}, rows));
        if (!m.problems.isEmpty()) {
            QList<QJsonArray> prob;
            for (const QJsonValue &v : m.problems) prob << QJsonArray{v.toObject()["item"], v.toObject()["problem"]};
            table("Integrity problems", {"Item", "Problem"}, prob, "integrity_problems");
        }
        if (!m.notes.isEmpty()) {
            QString list = "**Notes from the check** (not problems of the record)\n\n";
            const qsizetype shownNotes = std::min<qsizetype>(m.notes.size(), lim.failures);
            for (qsizetype k = 0; k < shownNotes; ++k) list += "- " + mdInline(m.notes[k].toString(), std::min(600, lim.note)) + "\n";
            if (m.notes.size() > shownNotes) {
                more("check_notes", m.notes.size() - shownNotes);
                list += QString("\n*%1 more are in %2.*\n").arg(m.notes.size() - shownNotes).arg(mdInline(m.jsonName));
            }
            d.md(list);
        }
        kitDriftTable();
        history();
        d.md(QString("The custody head identifies the exact state of the record this report describes; kept outside the case, it lets a later "
                     "check (`report.build head=...`, `case.verify head=...`) prove that no entry up to it was removed. The SHA-256 of this "
                     "report file and of its JSON twin are recorded %1 by the report.build entry that follows it.")
                 .arg(m.closed ? "in the post-closure journal (the case is closed)" : "in the custody log"));
    }

    // A closed case's custody log ends at the entry that closed it; what ran after it (checks, reports, what a harness
    // saw, refused attempts) is in the post-closure journal, apart from the record. Journals that a reopening sealed
    // into the log are listed with their check.
    void afterClosing() {
        if (!m.closed && m.sealedJournals.isEmpty()) return;
        section("After the case was closed");
        if (m.closed) {
            const QJsonObject j = m.verify["after_close"].toArray().isEmpty() ? QJsonObject() : m.verify["after_close"].toArray().last().toObject();
            QString text = QString("The case was closed at custody entry %1 (%2, by %3). Its custody log ends there: nothing is appended to a closed "
                                   "record. What ran after it is recorded apart, in the post-closure journal (`%4`), each entry chained from the "
                                   "closing entry's hash: %5 entr%6 so far")
                               .arg(m.closedBy["seq"].toInt())
                               .arg(m.closedBy["time"].toString(), m.closedBy["actor"].toString(), Case::kAfterCloseFile)
                               .arg(m.afterClose.size())
                               .arg(m.afterClose.size() == 1 ? "y" : "ies");
            text += j.isEmpty() ? QStringLiteral(".") : j["ok"].toBool() ? QStringLiteral(", and it verified.")
                                                                         : ", and its check **FAILED**: " + mdInline(j["problem"].toString(), 600) + ".";
            text += " This report's own entry goes there too.";
            d.md(text);
            QList<QJsonArray> rows;
            for (const QJsonValue &v : m.afterClose) {
                const QJsonObject e = v.toObject();
                rows << QJsonArray{e["seq"], e["time"], e["actor"], e["action"], e["outcome"], e["details"]};
            }
            table("Post-closure journal", {"Seq", "Time (UTC)", "Actor", "Step", "Outcome", "Details"}, rows, "after_close", lim.failures);
        }
        if (!m.sealedJournals.isEmpty()) {
            d.md("Each reopening sealed the journal of the closure before it into the custody log: the reopening entry records its number of "
                 "entries and its SHA-256, and the file is kept in `.nebula/`.");
            QList<QJsonArray> rows;
            for (const QJsonValue &v : m.sealedJournals) {
                const QJsonObject j = v.toObject();
                rows << QJsonArray{j["seq"], j["time"], j["actor"], j["file"], j["entries"], j["sha256"],
                                   j["ok"].toBool() ? QStringLiteral("matches") : "FAILED: " + j["problem"].toString()};
            }
            table("Sealed post-closure journals", {"Reopened at entry", "Time (UTC)", "By", "File", "Entries", "SHA-256", "Check"}, rows, "sealed_journals",
                  lim.failures);
        }
    }

    // The kit against what kit.installed wrote: how the agents were set up. Not part of the record the check vouches for
    // (a drift does not fail it), but a changed permission file or plugin means the agents may have worked under other
    // rules than the case set up.
    QString kitText() const {
        if (m.kitDrift.isEmpty()) return "as kit.installed wrote it (or no kit recorded)";
        QString t = QString("%1 file(s) differ from what kit.installed wrote").arg(m.kitDrift.size());
        if (m.kitSecurityDrift) t += QString(", %1 of them setting what the agents may do or which code their harness runs").arg(m.kitSecurityDrift);
        return t + "; see *Case kit changes* (not a problem of the record)";
    }

    void kitDriftTable() {
        if (m.kitDrift.isEmpty()) return;
        QList<QJsonArray> rows;
        for (const QJsonValue &v : m.kitDrift) {
            const QJsonObject k = v.toObject();
            const QString change = k["problem"].toString() == "changed" ? "changed (SHA-256 now " + k["found_sha256"].toString() + ")"
                                   : k["problem"].toString() == "missing" ? QStringLiteral("missing")
                                                                          : "replaced by a link (" + k["detail"].toString() + ")";
            rows << QJsonArray{k["file"], change, k["security"].toBool() ? QStringLiteral("permissions, tools or code") : QStringLiteral("instructions"),
                               k["installed_seq"], k["recorded_sha256"]};
        }
        table("Case kit changes", {"File", "Change", "Sets", "Installed by entry", "SHA-256 installed"}, rows, "kit_drift", lim.failures);
        QString list;
        for (const QJsonValue &v : m.verify["warnings"].toArray()) list += "- " + mdInline(v.toString(), std::min(900, lim.note)) + "\n";
        if (!list.isEmpty()) d.md("**Warnings from the check**\n\n" + list);
    }

    // what the check at report time cannot see: it only knows the record as it is now
    void history() {
        QList<QPair<int, QJsonArray>> rows;
        for (const QJsonValue &v : m.failedVerifications) {
            const QJsonObject f = v.toObject();
            const QStringList problems = listOf(f["problems"]);
            const int total = f["problems_total"].isDouble() ? f["problems_total"].toInt() : int(problems.size());
            QString what = problems.isEmpty() ? QStringLiteral("its entry lists no problems (recorded by an older nebula); see the custody log around it")
                                              : QString("%1 problem(s): ").arg(total) + problems.mid(0, 10).join("; ");
            if (problems.size() > 10 || total > problems.size()) what += QString("; %1 more in its custody entry").arg(std::max<qsizetype>(total, problems.size()) - std::min<qsizetype>(problems.size(), 10));
            rows << qMakePair(f["seq"].toInt(), QJsonArray{f["seq"], f["time"], f["actor"], "case.verify FAILED", clip(what, lim.note)});
        }
        for (const QJsonValue &v : m.stateEvents) {
            const QJsonObject s = v.toObject();
            const QString action = s["action"].toString();
            const QString what = action == "state.mismatch" ? "a case file was found changed outside nebula, and the write refused"
                                                            : "the version of a case file found outside nebula was adopted";
            const QJsonObject dd = s["details"].toObject();
            QStringList fields;
            for (const char *k : {"file", "recorded", "recorded_sha256", "found", "found_sha256", "refused", "kept", "kept_as", "kept_sha256", "reason"})
                if (dd[k].isString() && !dd[k].toString().isEmpty()) fields << QString("%1: %2").arg(QLatin1String(k), dd[k].toString());
            if (fields.isEmpty() && dd["params"].isObject())
                for (auto it = dd["params"].toObject().begin(); it != dd["params"].toObject().end(); ++it)
                    if (it.value().isString()) fields << it.key() + ": " + it.value().toString();
            rows << qMakePair(s["seq"].toInt(), QJsonArray{s["seq"], s["time"], s["actor"], action + ": " + what, clip(fields.join("; "), lim.note)});
        }
        for (const QJsonValue &v : m.repairs) {
            const QJsonObject r = v.toObject();
            rows << qMakePair(r["seq"].toInt(), QJsonArray{r["seq"], r["time"], r["actor"], "custody.repaired",
                                                           QString("%1 bytes of an interrupted write cut off (SHA-256 %2)").arg(r["removed_bytes"].toInt()).arg(r["removed_sha256"].toString())});
        }
        for (const QJsonValue &v : m.earlierReports) {
            const QJsonObject r = v.toObject();
            if (!r["integrity_ok"].isBool() || r["integrity_ok"].toBool()) continue;
            QString what = r["file"].toString() + ", SHA-256 " + r["sha256"].toString();
            if (r["integrity_problems"].isDouble()) what += QString(", %1 integrity problem(s) at the time").arg(r["integrity_problems"].toInt());
            rows << qMakePair(r["seq"].toInt(), QJsonArray{r["seq"], r["time"], r["actor"], "report built while the integrity check failed", clip(what, lim.note)});
        }
        std::stable_sort(rows.begin(), rows.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
        d.md("**Integrity history**\n\nWhat the custody log records about the integrity of the case before this report: failed "
             "verifications (with the problems their entries list), case files found changed outside nebula, custody repairs, and "
             "reports built while the check failed. A problem that was put right before this report leaves no trace in the check "
             "above, only here.");
        QList<QJsonArray> plain;
        for (const auto &r : rows) plain << r.second;
        if (plain.isEmpty()) d.md("None: no earlier check failed, no case file was found changed outside nebula, and no earlier report was built on a failed check.");
        else table("Integrity history", {"Seq", "Time (UTC)", "Actor", "Event", "Details"}, plain, "integrity_history", lim.failures);
        if (m.earlierReports.isEmpty()) return;
        QList<QJsonArray> reports;
        for (const QJsonValue &v : m.earlierReports) {
            const QJsonObject r = v.toObject();
            const QString state = !r["integrity_ok"].isBool() ? QStringLiteral("not recorded") : r["integrity_ok"].toBool() ? QStringLiteral("verified") : QStringLiteral("FAILED");
            reports << QJsonArray{r["seq"], r["time"], r["actor"], r["file"], r["sha256"], state};
        }
        table("Earlier reports of this case", {"Seq", "Time (UTC)", "By", "File", "SHA-256", "Integrity when built"}, reports, "earlier_reports", lim.failures);
    }

    void limitations() {
        section("Limitations");
        QStringList items;
        if (!m.integrityOk) items << QString("**The integrity check failed** (%1 problem(s)); see the integrity statement.").arg(m.problems.size());
        if (m.historyFailures()) items << "Earlier in the case, " + historyText() + "; see the integrity history.";
        if (m.kitSecurityDrift)
            items << QString("%1 file(s) of the case kit that set what the agents may do or which code their harness runs changed after "
                             "kit.installed: the agents may have worked under other permissions than the case set up; see *Case kit changes*.")
                         .arg(m.kitSecurityDrift);
        if (!m.authProblem.isEmpty()) items << "The authorization is not valid at report time: " + mdInline(m.authProblem) + ".";
        if (m.unverifiedCount)
            items << QString("%1 finding(s) were not independently verified (draft or needs-work)%2. They are not conclusions.")
                         .arg(m.unverifiedCount)
                         .arg(m.includeDrafts ? QStringLiteral("; they are listed separately") : QStringLiteral(" and are not included in this report (include_drafts=false)"));
        if (!m.stale.isEmpty())
            items << QString("%1 verified finding(s) changed, or cite items that changed, after their review; the review no longer covers them.")
                         .arg(m.stale.size());
        if (!m.unfinished.isEmpty())
            items << QString("%1 active step(s) started and recorded no outcome (stopped before they ended, or still running when this report "
                             "was built); what they did is not in the record. They are listed below.")
                         .arg(m.unfinished.size());
        if (!m.openDerived.isEmpty())
            items << QString("%1 derived artifact(s) were never sealed (a tool still running, or one that stopped without closing its artifact), so "
                             "their contents are not covered by a manifest.")
                         .arg(m.openDerived.size());
        if (!m.failedDerived.isEmpty())
            items << QString("%1 derived artifact(s) hold a tool run that failed; they are kept as they are, with a manifest, and no finding can be "
                             "verified on them.")
                         .arg(m.failedDerived.size());
        if (!m.annotations.isEmpty())
            items << QString("%1 annotation(s) or correction(s) were recorded on sealed artifacts after their seal; they are listed with the "
                             "derived artifacts.")
                         .arg(m.annotations.size());
        if (!m.missingTools.isEmpty()) items << "Tools that were missing when a step needed them: " + mdInline(m.missingTools.join(", ")) + ".";
        if (!m.failed.isEmpty()) items << QString("%1 step(s) failed; they are listed below.").arg(m.failed.size());
        if (!m.refused.isEmpty())
            items << QString("%1 step(s) were refused and did not run; they are listed under the authorization.").arg(m.refused.size());
        if (m.truncatedRuns)
            items << QString("%1 tool run(s) wrote more output than nebula kept; their custody entries record how much (stdout_bytes, stderr_bytes).")
                         .arg(m.truncatedRuns);
        if (m.withdrawn.size()) items << QString("%1 finding(s) were withdrawn by their author; they are listed in the appendix.").arg(m.withdrawn.size());
        items << QString("The case's notes (notes/) are outside the custody record: their %1 file(s) are listed with their SHA-256 as they were "
                         "when this report was built (Appendix B), and changes before then leave no trace.")
                     .arg(m.notesFiles.size());
        items << "The report states what the evidence in this case shows. It does not cover systems, versions or data outside the recorded scope.";
        QString list;
        for (const QString &it : items) list += "- " + it + "\n";
        d.md(list);
        if (!m.failed.isEmpty()) {
            QList<QJsonArray> rows;
            for (const QJsonValue &v : m.failed) {
                const QJsonObject f = v.toObject();
                rows << QJsonArray{f["time"], f["actor"], f["action"], clip(f["error"].toString(), 400)};
            }
            table("Failed steps", {"Time (UTC)", "Actor", "Action", "Error"}, rows, "failed_steps", lim.failures);
        }
        if (!m.unfinished.isEmpty()) {
            QList<QJsonArray> rows;
            for (const QJsonValue &v : m.unfinished) {
                const QJsonObject u = v.toObject();
                const QString params = QString::fromUtf8(QJsonDocument(u["params"].toObject()).toJson(QJsonDocument::Compact));
                rows << QJsonArray{u["seq"], u["time"], u["actor"], u["action"], clip(params, 300)};
            }
            table("Unfinished steps", {"Seq", "Started (UTC)", "Actor", "Action", "Parameters"}, rows, "unfinished_steps", lim.failures);
        }
    }

    void signOff() {
        section("Sign-off");
        d.md(QString("This report was generated by nebula from the case record as verified at custody entry %1. The examiner signing below "
                     "confirms that it reflects that record, that the verified findings were reviewed by someone who did not write them, and "
                     "that the work stayed within the recorded authorization. It is not signed until the examiner signs it.")
                 .arg(m.entries));
        const QString date = m.generated.left(10);
        QList<QJsonArray> rows{{"Examiner", orNone(m.info["examiner"].toString(), "not recorded"), date, ""}};
        for (const QString &r : m.reviewers.mid(0, lim.rows)) rows << QJsonArray{"Reviewer", r, "", ""};
        more("reviewers", m.reviewers.size() - std::min<qsizetype>(m.reviewers.size(), lim.rows));
        rows << QJsonArray{"Report generated by", m.actor, m.generated, "n/a (generated)"};
        d.component("nebula:table", tableBody("Sign-off", {"Role", "Name", "Date", "Signature"}, rows));
    }

    void appendix() {
        const QString t = "Appendix A. Findings considered and refuted";
        sections << t;
        d.md("## " + t);
        if (m.refuted.isEmpty()) d.md("No finding was refuted.");
        for (const QJsonObject &f : shown(m.refuted, "refuted findings")) {
            QString s = "### " + mdInline(f["id"].toString(), 40) + " · " + mdInline(f["title"].toString(), lim.title) + "\n\n";
            s += "**Severity claimed** " + mdInline(orNone(f["severity"].toString(), "unset"), 40) + " · **Author** " + mdInline(f["author"].toString(), 120) +
                 " · **Evidence** " + mdInline(orNone(listOf(f["evidence"]).join(", ")), lim.title) + "\n\n";
            s += orNone(mdBlock(f["summary"].toString(), lim.text), "*No statement recorded.*") + "\n\n";
            s += reviewLines(f["reviews"].toArray());
            d.md(s);
        }
        if (!m.withdrawn.isEmpty()) {
            QString s = "**Withdrawn by their author**\n\n";
            const QList<QJsonObject> listed = lim.findings < 0 ? m.withdrawn : m.withdrawn.mid(0, lim.findings);
            for (const QJsonObject &f : listed) s += "- " + mdInline(f["id"].toString(), 40) + " · " + mdInline(f["title"].toString(), lim.title) + "\n";
            if (listed.size() < m.withdrawn.size()) {
                more("findings", m.withdrawn.size() - listed.size());
                s += QString("\n*%1 more are in %2.*\n").arg(m.withdrawn.size() - listed.size()).arg(mdInline(m.jsonName));
            }
            d.md(s);
        }

        const QString n = "Appendix B. Case notes at build time";
        sections << n;
        d.md("## " + n);
        d.md("The examiners' notes (plans and hypotheses, lab setup, the draft conclusion) are not part of the custody record. These are "
             "the files in notes/ when this report was built, each with its SHA-256, so a later change to one of them shows. Links are "
             "listed as links and not followed." +
             (m.notesProblem.isEmpty() ? QString() : " " + mdInline(m.notesProblem) + "."));
        QList<QJsonArray> rows;
        for (const QJsonValue &v : m.notesFiles) {
            const QJsonObject f = v.toObject();
            const QString kind = f["kind"].toString();
            rows << QJsonArray{f["path"], kind == "file" ? f["size"] : QJsonValue(""),
                               kind == "file" ? f["sha256"].toString(f["problem"].toString()) : kind == "link" ? QStringLiteral("a link (not followed)") : QStringLiteral("not a regular file (not read)"),
                               f["modified"]};
        }
        table("Notes", {"File", "Size (bytes)", "SHA-256", "Modified (UTC)"}, rows, "notes_files");
        if (!m.keptResults.isEmpty()) {
            d.md("Tool results too large for the agent's harness to carry were kept in the case by the harness, each recorded in the "
                 "custody log (activity entry `result`) with its SHA-256, and checked against it now.");
            QList<QJsonArray> kept;
            for (const QJsonValue &v : m.keptResults) {
                const QJsonObject r = v.toObject();
                const QString check = r["ok"].toBool() ? (r.contains("note") ? r["note"].toString() : QStringLiteral("matches"))
                                                       : "PROBLEM: " + r["problem"].toString();
                kept << QJsonArray{r["path"], r["tool"], r.contains("bytes") ? r["bytes"] : QJsonValue(""), r["sha256"].toString("not recorded"),
                                   r.contains("journal") ? QJsonValue(r["journal"].toString() + " #" + QString::number(r["seq"].toInteger())) : r["seq"],
                                   check};   // m.verify is masked already
            }
            table("Kept tool results", {"File", "Tool", "Size (bytes)", "SHA-256", "Recorded at entry", "Check"}, kept, "kept_results");
        }

        const QString p = "Appendix C. Provenance of this report";
        sections << p;
        d.md("## " + p);
        d.component("nebula:provenance",
                    "title: " + yamlString("Report provenance") + "\ncommand: " + yamlString("nebula fx report.build") + "\nenvironment: " +
                        flowMap({{"nebula", NEBULA_VERSION}, {"build", NEBULA_BUILD}, {"case", m.info["id"].toString()}, {"custody_entries", m.entries},
                                 {"custody_head", m.chainOk ? m.head : QStringLiteral("unavailable")}, {"generated_by", m.actor}}) +
                        "\nnotes: " +
                        yamlString("Generated from the case record (case.json, scope.json, custody.log, findings.json, timeline.json and the "
                                   "evidence and derived records), read as one state, with credentials in its text masked. The machine-readable "
                                   "twin of this report is " + mdInline(m.jsonName) + "; it holds this file's SHA-256, and the report.build "
                                   "custody entry that follows this report holds the SHA-256 of both files.") +
                        "\n");
    }
};

// --- the JSON twin ----------------------------------------------------------------------------------------------

QJsonArray toArray(const QList<QJsonObject> &l) {
    QJsonArray a;
    for (const QJsonObject &o : l) a << o;
    return a;
}

QJsonObject machineReadable(const Model &m, const QString &docName, const QString &docSha, const QJsonObject &truncated) {
    QJsonArray standards, notApplicable;
    for (const Standard &s : kStandards) {
        if (m.applies(s.when)) standards << QJsonObject{{"id", s.id}, {"title", s.title}, {"applied", s.applied}};
        else notApplicable << QString::fromLatin1(s.id);
    }
    // verified: findings the review still covers; review_stale: verified, but changed (or cite items that changed) since
    QJsonObject findings{{"verified", toArray(m.verified)}, {"review_stale", toArray(m.stale)}, {"refuted", toArray(m.refuted)},
                         {"withdrawn", toArray(m.withdrawn)}, {"unverified_count", m.unverifiedCount}, {"included_drafts", m.includeDrafts}};
    if (m.includeDrafts) findings["unverified"] = toArray(m.unverified);
    QJsonObject custody{{"entries", m.entries}, {"head", m.head}, {"chain_ok", m.chainOk}, {"repairs", m.repairs}, {"snapshot", m.snapshot}};
    if (!m.expectHead.isEmpty()) {
        custody["expected_head"] = m.expectHead;
        custody["expected_head_found"] = m.verify["chain"].toObject()["expected_head_found"].toBool();
    }
    QJsonObject refusedByKind;
    for (auto it = m.refusedByKind.begin(); it != m.refusedByKind.end(); ++it) refusedByKind[it.key()] = it.value();
    // 3: refused steps carry their kind; the integrity history, unfinished steps, annotations, notes files, the nebula
    // build and the record snapshot are new; standards are only those that apply to the work done. 4: text agents
    // wrote is masked by the case's register and the strict formats only, and rewritten says where that changed it;
    // paths are printed short (case-relative, "~" for a home folder)
    return {{"format", 4},
            {"kind", "nebula-forensic-report"},
            {"title", m.title},
            {"generated", m.generated},
            {"generated_by", m.actor},
            {"nebula_version", NEBULA_VERSION},
            {"nebula_build", NEBULA_BUILD},
            {"document", QJsonObject{{"file", docName}, {"sha256", docSha}}},
            {"redaction", "credentials in records nebula and tools wrote (values under credential names, header values, URL user info and "
                          "query values, and values that look like keys or tokens) are masked as <lead>…(N chars, fp X) with a fingerprint keyed "
                          "to the case; in text agents wrote (findings, reviews, the timeline, the case's title and conclusion, summaries, "
                          "annotations) only the values of the case's register and the strict key and token formats are masked, and the "
                          "agents' own placeholders are kept; text that was already masked is kept as it is; the clear values stay in the "
                          "evidence; paths are shown case-relative, with ~ for a home folder"},
            {"rewritten", QJsonObject{{"count", m.rewrittenTotal}, {"places", m.rewritten}}},
            {"case", m.info},
            {"scope", m.scope},
            {"authorization_problem", m.authProblem},
            {"custody", custody},
            {"methodology", QJsonObject{{"disciplines", QJsonArray::fromStringList(m.disciplines)}, {"standards", standards},
                                        {"standards_not_applicable", notApplicable}, {"phases", m.phases}}},
            {"findings", findings},
            {"evidence", m.evidence},
            {"derived", m.derived},
            {"annotations", m.annotations},
            {"lineage", QJsonObject{{"nodes", m.nodes}, {"edges", m.edges}}},
            {"timeline", m.timeline},
            {"tools", m.tools},
            {"integrity", m.verify},
            {"integrity_history", QJsonObject{{"failed_verifications", m.failedVerifications}, {"state_events", m.stateEvents},
                                              {"earlier_reports", m.earlierReports}, {"earlier_reports_on_failed_check", m.badEarlierReports}}},
            {"unfinished_steps", m.unfinished},
            {"after_close", QJsonObject{{"closed", m.closed}, {"closed_by", m.closedBy}, {"journal", m.afterClose}, {"sealed_journals", m.sealedJournals}}},
            {"notes_files", QJsonObject{{"files", m.notesFiles}, {"problem", m.notesProblem}}},
            {"kept_results", m.keptResults},
            {"limitations", QJsonObject{{"unverified_findings", m.unverifiedCount}, {"review_stale", int(m.stale.size())}, {"failed_steps", m.failed},
                                        {"refused_steps", m.refused}, {"refused_by_kind", refusedByKind}, {"missing_tools", QJsonArray::fromStringList(m.missingTools)},
                                        {"open_derived", m.openDerived}, {"failed_derived", m.failedDerived}, {"discarded_derived", m.discarded},
                                        {"truncated_tool_runs", m.truncatedRuns}, {"integrity_problems", m.problems},
                                        {"authorization_problem", m.authProblem}, {"scope_file_edited", m.scopeEdited},
                                        {"kit_drift", int(m.kitDrift.size())}, {"kit_drift_security", m.kitSecurityDrift},
                                        {"unfinished_steps", int(m.unfinished.size())}}},
            {"document_truncated", truncated},
            {"sign_off", QJsonObject{{"examiner", m.info["examiner"]}, {"reviewers", QJsonArray::fromStringList(m.reviewers)}, {"date", m.generated.left(10)}}}};
}

// --- where the files go -------------------------------------------------------------------------------------------

QString twinOf(const QString &neb) { return neb.left(neb.size() - 4) + ".json"; }

// The lexical check cannot see links: reports/, a folder under it, the report or its twin could be a symbolic link
// (or, on Windows, a junction) out of the case. Nothing from the case folder down to the two files may be one (a
// link that dangles included).
void requireNoLinks(const QString &root, const QString &target) {
    const QString link = Report::linkOnTheWay(root, target);
    if (!link.isEmpty())
        throw Refused("a report is written inside the case's reports/ folder, and " + link + " is a link that could lead out of it; remove the link or pick another path");
    if (Report::isLink(twinOf(target)))
        throw Refused("a report is written inside the case's reports/ folder, and its JSON twin " + QDir(root).relativeFilePath(twinOf(target)) +
                      " is a link that could lead out of it; remove the link or pick another path");
}

struct Target {
    QString neb, twin;
    QString oldNeb, oldTwin;   // the SHA-256 of the files replace=true replaces ("" for none)
    bool replacing() const { return !oldNeb.isEmpty() || !oldTwin.isEmpty(); }
};

// Where the report goes: reports/report-<UTC stamp>.neb (a name no file or link has), or `path` inside reports/. A
// path anywhere else is refused (Refused: the custody log records the attempt as refused, not as a failure), and so
// is one where a report already is, unless replace=true. Called once early, so a refusal comes before the slow part,
// and again under the case lock right before the write, where it counts.
Target chooseTarget(const Case &c, const QJsonObject &p, const QDateTime &now) {
    const QString root = QDir::cleanPath(QDir(c.dir()).absolutePath());
    const auto taken = [](const QString &f) { return QFileInfo::exists(f) || Report::isLink(f); };
    QString s = p["path"].toString().trimmed();
    Target t;
    if (s.isEmpty()) {
        const QString stamp = now.toString("yyyyMMdd-HHmm");
        t.neb = root + "/reports/report-" + stamp + ".neb";
        for (int n = 2; taken(t.neb) || taken(twinOf(t.neb)); ++n) t.neb = root + QString("/reports/report-%1-%2.neb").arg(stamp).arg(n);
        t.twin = twinOf(t.neb);
        requireNoLinks(root, t.neb);
        return t;
    }
    if (!s.endsWith(".neb", Qt::CaseInsensitive)) s += ".neb";
    if (!s.contains('/') && !s.contains('\\')) s = "reports/" + s;   // a bare name goes with the other reports
    t.neb = QDir::cleanPath(QFileInfo(s).isRelative() ? QDir(root).absoluteFilePath(s) : s);
    // The JSON twin sits next to it, so the report must stay out of the case's own records (case.json, findings.json,
    // evidence/, derived/), which only the case store writes.
    const QString rel = QDir(root + "/reports").relativeFilePath(t.neb);
    if (rel.isEmpty() || rel == ".." || rel.startsWith("../") || QFileInfo(rel).isAbsolute())
        throw Refused("a report is written inside the case's reports/ folder (path=reports/<name>.neb), not to " + t.neb);
    t.twin = twinOf(t.neb);
    requireNoLinks(root, t.neb);
    // a report whose hash may be in the custody log is never replaced without saying so
    const bool replace = p["replace"].toBool(false);
    for (const QString &f : {t.neb, t.twin}) {
        if (!taken(f)) continue;
        const QString name = QDir(root).relativeFilePath(f);
        if (!QFileInfo(f).isFile()) throw Refused(name + " is in the way and is not a file; pick another path");
        QString sha;
        try {
            sha = hashFile(f)["sha256"].toString();
        } catch (const Error &) {
            throw Refused(name + " exists and cannot be read; pick another path");
        }
        if (!replace)
            throw Refused(name + " already exists (SHA-256 " + sha + "): an earlier report is never replaced silently. Pick another path, "
                          "or pass replace=true to replace it; the custody entry then keeps the SHA-256 of what it replaced");
        (f == t.neb ? t.oldNeb : t.oldTwin) = sha;
    }
    return t;
}

// Why folder is not the case's own reports/ (or a folder under it) as the file system resolves it, or ""
QString notInReports(const QString &root, const QString &folder) {
    const QString reports = QFileInfo(root + "/reports").canonicalFilePath();
    const QString real = QFileInfo(folder).canonicalFilePath();
    if (reports.isEmpty() || reports != QDir(root).canonicalPath() + "/reports" || (real != reports && !real.startsWith(reports + "/")))
        return "a report is written inside the case's own reports/ folder, and " + QDir(root).relativeFilePath(folder) + " is not in it";
    return {};
}

// Both files, or neither, and the report they replace (replace=true) stays whole until both are in place. Under the
// case lock, after the last check of the path: the folders from the case root down to the report's are made and
// opened one at a time without following a link (Platform::DirHandle), and every name below is made, linked, renamed
// and removed through that folder's handle, so a folder on the way swapped for a link from then on leads nothing out
// of the case. Both files are written under temporary names there and synced, then each gets its name, the twin first,
// so that a .neb, which reads as a finished report, only ever appears with its twin beside it. A new name is made in
// one step that fails on any name already taken (a link to nowhere included). A name replace=true replaces first gets
// a second name (without hard links, it is moved aside), is then replaced in one step, and what it held is removed only
// once both new files have their names. Any failure takes back what was made and puts back what was replaced. The
// folder must still be where it was opened when the files have their names (one moved away meanwhile holds them):
// what was written is taken back otherwise.
void commitReport(const Case &c, const Target &t, const QByteArray &neb, const QByteArray &twin) {
    const QString root = QDir::cleanPath(QDir(c.dir()).absolutePath());
    const QString folder = QFileInfo(t.neb).absolutePath();
    requireNoLinks(root, t.neb);
    Platform::DirHandle d;
    if (!d.open(root, QDir(root).relativeFilePath(folder), true)) Report::throwFor(d);
    requireNoLinks(root, t.neb);
    if (const QString problem = notInReports(root, folder); !problem.isEmpty()) throw Refused(problem);
    Report::hook("commit");
    using Kind = Platform::DirHandle::Kind;
    const QString nebName = QFileInfo(t.neb).fileName(), twinName = QFileInfo(t.twin).fileName();
    const QString nebPart = QFileInfo(Report::partName(t.neb)).fileName(), twinPart = QFileInfo(Report::partName(t.twin)).fileName();
    const auto shown = [&](const QString &name) { return QDir(root).relativeFilePath(folder + "/" + name); };
    struct Aside {
        QString name, kept;
    };
    QList<Aside> asides;   // what replace=true replaces, under a second name until both new files are in place
    QStringList made;
    // Takes back what was made and puts back what was replaced; what could not be put back is named
    const auto undo = [&]() -> QString {
        for (const QString &f : {nebPart, twinPart}) d.remove(f);
        for (const QString &f : std::as_const(made)) d.remove(f);
        QStringList stuck;
        for (const Aside &a : std::as_const(asides)) {
            // a second name of a file still under its own name is only dropped (rename does nothing for two names of
            // one file, so it is removed after)
            if (d.kind(a.name) == Kind::None && !d.rename(a.kept, a.name)) stuck << shown(a.name) + " is kept as " + shown(a.kept);
            else d.remove(a.kept);
        }
        if (stuck.isEmpty())
            return t.replacing() ? QString(" The earlier files are as they were: report SHA-256 %1, twin SHA-256 %2.").arg(orNone(t.oldNeb), orNone(t.oldTwin)) : QString();
        return " The earlier files could not all be put back: " + stuck.join("; ") + QString(" (report SHA-256 %1, twin SHA-256 %2).").arg(orNone(t.oldNeb), orNone(t.oldTwin));
    };
    // part gets the name: a name nothing has in one step; a report replace=true replaces kept under a second name first
    const auto place = [&](const QString &part, const QString &name) {
        const Kind k = d.kind(name);
        if (k != Kind::None) {
            // chooseTarget found a file here under this lock, and replace=true; anything else took the name meanwhile
            if (!t.replacing() || k != Kind::File) throw Error("cannot create " + shown(name) + ": something is already there");
            const QString kept = "." + name + "." + QString::number(QRandomGenerator::system()->generate64(), 16) + ".old";
            if (d.link(name, kept)) {
                asides << Aside{name, kept};
                if (!d.rename(part, name)) throw Error(d.error());
                made << name;
                return;
            }
            if (!d.linksUnsupported() || !d.rename(name, kept)) throw Error(d.error());
            asides << Aside{name, kept};
        }
        if (!d.moveNew(part, name)) throw Error(d.error());
        made << name;
    };
    const QString changed = QStringLiteral("the reports folder changed while the report was written (a link?)");
    try {
        // a folder on the way swapped for a link, or moved, since it was opened
        if (!d.stillThere()) throw Refused(changed);
        if (!d.writeNew(twinPart, twin) || !d.writeNew(nebPart, neb)) throw Error(d.error());
        place(twinPart, twinName);
        Report::hook("placed");
        place(nebPart, nebName);
        if (!d.stillThere()) throw Refused(changed);
    } catch (const Refused &e) {
        throw Refused(e.message() + "; nothing was kept." + undo());
    } catch (const Error &e) {
        const QString put = undo();
        // a write that failed because its folder was removed or moved meanwhile says so
        if (!d.stillThere()) throw Refused(changed + "; nothing was kept." + put);
        throw Error(e.message() + ". Nothing was kept." + put);
    }
    for (const Aside &a : std::as_const(asides)) d.remove(a.kept);
    d.sync();
}

} // namespace

// --- methods ----------------------------------------------------------------------------------------------------

QList<Method> reportMethods() {
    QList<Method> m;
    m << Method{"report.build",
                "Writes the investigation report as a nebula view document (reports/report-<UTC stamp>.neb) with a machine-readable JSON twin "
                "next to it, from the case record read as one consistent state: summary, authorization and scope with every refused step "
                "and why (scope, authorization, review gate, closure, ...), methodology (the frameworks, the testing guides that match the "
                "work done, and the phases actually performed according to the custody log), verified findings by severity with their "
                "evidence and hashes, unverified findings in a separate marked section (include_drafts, default true), verified findings "
                "that changed after their review marked apart, refuted ones in an appendix, the evidence register, derived artifacts "
                "(sealed, failed, open, discarded) with their annotations, a lineage diagram, the timeline, the tool inventory with the "
                "nebula build, an integrity statement from a fresh verification (a failure is stated prominently) with the integrity "
                "history (earlier failed verifications, case files changed outside nebula, reports built on a failed check), failed and "
                "unfinished steps, limitations, what was recorded after the case was closed, the notes/ files with their SHA-256 and a "
                "sign-off block. Text the team wrote is printed as written, placeholders included: only a credential found in evidence "
                "or one in a known key or token format is masked in it, and rewritten lists where (item and field, lengths, never the "
                "value) with a warning; machine records are masked in full; text already masked is kept as it is. Home folders print as "
                "~ and the case folder as relative paths. Never writes over an earlier report unless replace=true, and never through a "
                "link. The document is checked with the view checker and shown in nebula when it runs. Returns {path, json, file, "
                "json_file (case-relative), sha256, json_sha256, checker: {errors, warnings}, sections, custody_head, integrity_ok, "
                "findings, rewritten, warning}.",
                schema({{"title", str("report title (default: 'Forensic examination report: <case title>')")},
                        {"include_drafts", boolean("include unverified findings (draft, needs-work) in their own marked section, default true")},
                        {"path", str("where to write it, inside the case's reports/ folder (default reports/report-<yyyyMMdd-HHmm>.neb)")},
                        {"replace", boolean("replace a report already at path= (refused otherwise); the custody entry keeps the SHA-256 of the "
                                            "files it replaced, default false")},
                        {"head", str("a custody head kept outside the case (64 hex digits, from an earlier case.verify or report): the "
                                     "report states whether the log still contains it, and fails the integrity check if not")}}),
                Method::Write, true,
                [](const QJsonObject &p, Ctx &ctx) -> QJsonValue {
                    Case &c = ctx.kase();
                    static const QRegularExpression hexHead("^[0-9a-f]{64}$");
                    const QString head = p["head"].toString().trimmed().toLower();
                    if (!head.isEmpty() && !hexHead.match(head).hasMatch())
                        throw Error("report.build: head is a custody head (64 hex digits, from case.verify or an earlier report), not '" + clip(head, 80) + "'");
                    const QDateTime now = QDateTime::currentDateTimeUtc();
                    // a path that is refused is refused before the slow part; it is checked again where it counts
                    chooseTarget(c, p, now);

                    Model model = gather(c, p, ctx.actor);
                    model.notesFiles = listNotes(c, &model.notesProblem);
                    const int totalFindings = int(model.verified.size() + model.stale.size() + model.unverified.size() + model.refuted.size() + model.withdrawn.size());

                    Target target;
                    Rendered r;
                    QByteArray bytes, twinBytes;
                    QString sha, twinSha;
                    c.locked([&] {
                        target = chooseTarget(c, p, now);
                        model.jsonName = QFileInfo(target.twin).fileName();
                        // Within the checker's limits whatever the case holds: long registers and texts are cut (and say
                        // so), more each round, then whole findings are left to the twin; the JSON keeps everything.
                        Limits lim;
                        r = Renderer(model, lim).render();
                        for (int round = 0; (r.source.toUtf8().size() > kMaxBytes || r.blocks > kMaxBlocks) && round < 16; ++round) {
                            lim.shrink(round, totalFindings);
                            r = Renderer(model, lim).render();
                        }
                        bytes = r.source.toUtf8();
                        if (bytes.size() > kMaxBytes || r.blocks > kMaxBlocks)
                            throw Error(QString("report.build: the document does not fit the view checker's limits (%1 bytes, %2 blocks) even cut down").arg(bytes.size()).arg(r.blocks));
                        sha = sha256Hex(bytes);
                        twinBytes = QJsonDocument(machineReadable(model, QFileInfo(target.neb).fileName(), sha, r.truncated)).toJson(QJsonDocument::Indented);
                        twinSha = sha256Hex(twinBytes);
                        commitReport(c, target, bytes, twinBytes);
                    });

                    const QJsonObject check = ViewEngine::instance().check(r.source, QFileInfo(target.neb).absolutePath());
                    QJsonObject checker;
                    if (check.contains("fatal")) {
                        checker = {{"available", false}, {"fatal", check["fatal"]}};
                    } else {
                        int errors = 0, warnings = 0;
                        QJsonArray problems;
                        for (const QJsonValue &v : check["diagnostics"].toArray()) {
                            const QJsonObject dg = v.toObject();
                            const bool error = dg["severity"].toString() == "error";
                            (error ? errors : warnings)++;
                            if (problems.size() < 10)
                                problems << QString("%1 line %2 %3: %4 %5").arg(dg["severity"].toString()).arg(dg["line"].toInt())
                                                .arg(dg["component"].toString(), dg["message"].toString(), dg["hint"].toString()).trimmed();
                        }
                        checker = {{"errors", errors}, {"warnings", warnings}};
                        if (!problems.isEmpty()) checker["problems"] = problems;
                    }

                    // case-relative names next to the absolute ones: the custody entry keeps short strings only, and a
                    // hash is only useful with the file it belongs to
                    const QDir root(c.dir());
                    QJsonObject out{{"path", target.neb},
                                    {"json", target.twin},
                                    {"file", root.relativeFilePath(target.neb)},
                                    {"json_file", root.relativeFilePath(target.twin)},
                                    {"sha256", sha},
                                    {"json_sha256", twinSha},
                                    {"bytes", int(bytes.size())},
                                    {"build", NEBULA_BUILD},
                                    {"checker", checker},
                                    {"sections", QJsonArray::fromStringList(r.sections)},
                                    {"custody_head", model.head},
                                    {"custody_entries", model.entries},
                                    {"integrity_ok", model.integrityOk},
                                    {"findings", QJsonObject{{"verified", int(model.verified.size())}, {"review_stale", int(model.stale.size())},
                                                             {"unverified", model.unverifiedCount}, {"refuted", int(model.refuted.size())},
                                                             {"withdrawn", int(model.withdrawn.size())}}}};
                    if (!target.oldNeb.isEmpty()) out["replaced_sha256"] = target.oldNeb;
                    if (!target.oldTwin.isEmpty()) out["replaced_json_sha256"] = target.oldTwin;
                    if (!model.expectHead.isEmpty()) out["expected_head_found"] = model.verify["chain"].toObject()["expected_head_found"].toBool();
                    if (!r.truncated.isEmpty()) out["truncated"] = r.truncated;
                    if (!model.integrityOk) out["integrity_problems"] = int(model.problems.size());
                    if (model.historyFailures()) out["earlier_integrity_failures"] = model.historyFailures();
                    if (!model.refused.isEmpty()) out["refused_steps"] = int(model.refused.size());
                    if (!model.unfinished.isEmpty()) out["unfinished_steps"] = int(model.unfinished.size());
                    // text an agent wrote that the report had to mask: where (never the values), to reword it
                    if (model.rewrittenTotal > 0) {
                        out["rewritten"] = model.rewritten;
                        out["warning"] = QString("the report masked %1 value(s) in text agents wrote (rewritten: where, with the lengths "
                                                 "before and after): a value of the case's register of credentials, or one in a known key "
                                                 "or token format. Reword those fields to name the value the way nebula prints it "
                                                 "(AKIA…(20 chars, fp d5a5c710)) or as \"the value with fingerprint d5a5c710\", then build "
                                                 "the report again")
                                             .arg(model.rewrittenTotal);
                    }
                    if (ctx.api) {
                        try {
                            QJsonObject show{{"file", target.neb}, {"cwd", QFileInfo(target.neb).absolutePath()}};
                            if (ctx.callerPane >= 0) show["pane"] = ctx.callerPane;   // next to the agent that asked
                            const QJsonValue v = ctx.callApi("view.show", show);
                            if (v.isObject() && v.toObject().contains("view")) out["view"] = v.toObject()["view"];
                        } catch (const std::exception &e) {
                            // nebula is not running: the report is on disk all the same
                            out["note"] = "not shown: " + clip(QString::fromUtf8(e.what()), 300) + ". Open it in nebula with view.show file=" + target.neb + ".";
                        }
                    }
                    return out;
                }};
    return m;
}

} // namespace Fx
