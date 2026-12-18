#include "patterns.h"
#include "case.h"
#include <QCryptographicHash>
#include <QHash>
#include <QMessageAuthenticationCode>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSet>
#include <QUrl>
#include <QtEndian>
#include <algorithm>
#include <climits>
#include <cmath>
#include <functional>
#include <optional>
#include <utility>
#include <vector>

namespace Fx::Patterns {

namespace {

// line and column of an offset, computed incrementally (hits come in ascending order)
struct LineIndex {
    const QString &text;
    int pos = 0, line = 1, lineStart = 0;
    explicit LineIndex(const QString &t) : text(t) {}
    void at(int offset, int *l, int *c) {
        if (offset < pos) { pos = 0; line = 1; lineStart = 0; }
        for (; pos < offset && pos < text.size(); ++pos)
            if (text[pos] == '\n') { ++line; lineStart = pos + 1; }
        *l = line;
        *c = offset - lineStart + 1;
    }
};

struct SecretRule { const char *name; QRegularExpression re; int group; };

const QList<SecretRule> &secretRules() {
    static const QList<SecretRule> r = {
        {"aws-access-key", QRegularExpression("\\b((?:AKIA|ASIA|AGPA|AIDA|AROA|ANPA|ANVA)[A-Z0-9]{16})\\b"), 1},
        {"google-api-key", QRegularExpression("\\b(AIza[0-9A-Za-z_-]{35})\\b"), 1},
        {"stripe-key", QRegularExpression("\\b((?:sk|rk)_(?:live|test)_[0-9A-Za-z]{16,})\\b"), 1},
        {"slack-token", QRegularExpression("\\b(xox[abposr]-[0-9A-Za-z-]{10,})\\b"), 1},
        {"github-token", QRegularExpression("\\b((?:ghp|gho|ghu|ghs|ghr)_[0-9A-Za-z]{36}|github_pat_[0-9A-Za-z_]{40,})\\b"), 1},
        // the header; the hit spans the whole block (see keyBlockEnd)
        {"private-key", QRegularExpression("(-----BEGIN (?:RSA |EC |DSA |OPENSSH |ENCRYPTED )?PRIVATE KEY-----)"), 1},
        {"jwt", QRegularExpression("\\b(eyJ[0-9A-Za-z_-]{8,}\\.eyJ[0-9A-Za-z_-]{8,}\\.[0-9A-Za-z_-]{8,})\\b"), 1},
        {"firebase-url", QRegularExpression("\\b(https://[a-z0-9-]+\\.firebaseio\\.com)\\b"), 1},
        {"sendgrid-key", QRegularExpression("\\b(SG\\.[0-9A-Za-z_-]{22}\\.[0-9A-Za-z_-]{43})\\b"), 1},
        {"twilio-key", QRegularExpression("\\b(SK[0-9a-f]{32})\\b"), 1},
        // user:password@ in any scheme's address, an empty user too ("redis://:pw@host", "amqps://:pw@mq")
        {"basic-auth-url", QRegularExpression("(?i)\\b[a-z][a-z0-9+.-]*://([^\\s:/@\"']*:[^\\s:/@\"']+)@"), 1},
        // a long, random-looking value assigned to a name that says it is secret
        {"assigned-secret", QRegularExpression("(?i)(?:secret|token|passw(?:or)?d|api[_-]?key|apikey|access[_-]?key|private[_-]?key|client[_-]?secret|auth)"
                                               "[\"']?\\s*[:=]\\s*[\"']([^\"'\\s]{12,200})[\"']"), 1},
    };
    return r;
}

// Where a private key that starts at headerEnd ends: its END line, or, when there is none (the text was cut, or the
// key is assembled in code), the run of base64, whitespace and backslash escapes that follows the header
int keyBlockEnd(const QString &text, int headerEnd) {
    static const QRegularExpression end("-----END [A-Z ]*PRIVATE KEY-----");
    constexpr int kMaxBlock = 65536;
    const auto m = end.match(text, headerEnd);
    if (m.hasMatch() && m.capturedStart() - headerEnd <= kMaxBlock) return int(m.capturedEnd());
    int i = headerEnd;
    for (; i < text.size() && i - headerEnd < kMaxBlock; ++i) {
        const char16_t c = text[i].unicode();
        const bool b64 = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '+' || c == '/' || c == '=';
        if (!b64 && c != '\\' && c != ' ' && c != '\t' && c != '\r' && c != '\n') break;
    }
    while (i > headerEnd && text[i - 1].isSpace()) --i;
    return i;
}

const QRegularExpression &urlRe() {
    static const QRegularExpression re("\\b((?:https?|wss?)://[A-Za-z0-9._~%!$&'()*+,;=:@/?#\\[\\]-]+)");
    return re;
}

// a URL match without the punctuation that usually follows a URL in text
int urlLength(const QString &u) {
    int n = int(u.size());
    while (n > 0 && QStringLiteral(".,;:)]}'\"").contains(u[n - 1])) --n;
    return n;
}

// quoted strings that look like API paths: "/api/...", "/v1/...", "/graphql", or any multi-segment absolute path
const QRegularExpression &pathRe() {
    static const QRegularExpression re("[\"'`](/(?:[A-Za-z0-9_.~%{}:$-]+/)*[A-Za-z0-9_.~%{}:$-]+/?(?:\\?[A-Za-z0-9_.~%=&{}-]*)?)[\"'`]");
    return re;
}

const QRegularExpression &ipRe() {
    static const QRegularExpression re("\\b((?:25[0-5]|2[0-4]\\d|1?\\d?\\d)(?:\\.(?:25[0-5]|2[0-4]\\d|1?\\d?\\d)){3})\\b");
    return re;
}

bool looksLikeApiPath(const QString &p) {
    if (p.size() < 3 || p.size() > 300) return false;
    static const QRegularExpression asset("\\.(?:png|jpe?g|gif|svg|webp|ico|css|woff2?|ttf|otf|eot|mp[34]|webm|map)(?:\\?|$)", QRegularExpression::CaseInsensitiveOption);
    if (asset.match(p).hasMatch()) return false;
    static const QRegularExpression api("^/(?:api|v\\d+|graphql|rest|rpc|oauth|auth|login|logout|users?|accounts?|admin|internal|services?|gateway)\\b",
                                        QRegularExpression::CaseInsensitiveOption);
    if (api.match(p).hasMatch()) return true;
    return p.count('/') >= 2 && !p.startsWith("//") && !p.contains("..");
}

bool falsePositive(const QString &rule, const QString &v) {
    if (rule != "assigned-secret") return false;
    static const QRegularExpression placeholder("^(?:\\$\\{|\\{\\{|<|%|process\\.env|undefined|null|true|false|your[_-]|xxx|\\*{3})", QRegularExpression::CaseInsensitiveOption);
    if (placeholder.match(v).hasMatch()) return true;
    if (v.contains(' ')) return true;
    return entropy(v) < 3.0;   // words and repeated characters are not secrets
}

// --- fingerprints -----------------------------------------------------------------------------------------------

thread_local QByteArray t_key;
thread_local Register *t_register = nullptr;   // the register of the case whose key is in force (see KeyScope)
thread_local bool t_examining = false;          // see Examining
thread_local const QString *t_given = nullptr;  // what the examining call's own parameters hold (see Examining)
thread_local QStringList *t_written = nullptr;   // what redactWritten masked on this thread (see WrittenMasks)

const QByteArray &processKey() {
    static const QByteArray key = [] {
        QByteArray k(32, Qt::Uninitialized);
        QRandomGenerator::system()->fillRange(reinterpret_cast<quint32 *>(k.data()), k.size() / int(sizeof(quint32)));
        return k;
    }();
    return key;
}

// --- spans to mask ----------------------------------------------------------------------------------------------

// How many leading characters mask() shows of a value of n characters: a short value gives away a larger share of
// itself per character shown
qsizetype leadLength(qsizetype n) { return n >= 20 ? 4 : n >= 12 ? 2 : n >= 8 ? 1 : 0; }

// A part of a text to replace: by "***" for URL user info, else by the mask of what it covers. precaution: masked
// because it might be a credential (every query value in custody), not because anything says it is one: not added to
// the register, which would then mask the same page number or id everywhere
struct Span { int start, end; bool userinfo = false; bool precaution = false; };

// --- the register of masked values (see Register) --------------------------------------------------------------

bool credentialWord(QStringView w);

// A character that ends a word for the register: what separates values in commands, lists, headers and code. A value
// with one in it is never registered, and no word the register reads runs across one.
bool wordBreak(QChar c) {
    if (c.isSpace() || c.category() == QChar::Other_Control) return true;
    switch (c.unicode()) {
    case '"': case '\'': case '`': case '|': case ',': case ';': case '&': case '(': case ')': case '[': case ']':
    case '{': case '}': case '<': case '>': case '\\': case 0x2026:
        return true;
    default:
        return false;
    }
}

// Punctuation inside a word where a value may start or end ("TOKEN=<value>", "https://host/<value>", "user:<value>")
bool wordJoint(QChar c) {
    switch (c.unicode()) {
    case '=': case ':': case '/': case '.': case '@': case '+': case '#': case '?': case '!': case '$': case '%': case '^':
    case '*': case '~': case '-':
        return true;
    default:
        return false;
    }
}

// opencode's session ids: identifiers, never secrets
bool opencodeSessionId(QStringView v) {
    static const QRegularExpression re("^ses_[0-9A-Za-z]{26}$");
    return re.matchView(v).hasMatch();
}

// Four characters in a row that are no punctuation: what a token has and "a.b=c+d" (code, a path) does not
constexpr int kRun = 4;

// Whether a masked value goes into the register (see Register)
bool registrable(const QString &v) {
    const qsizetype n = v.size();
    if (n < 8 || n > 512) return false;
    bool allDigits = true, allHex = true;
    int run = 0, longest = 0;
    for (const QChar c : v) {
        if (wordBreak(c)) return false;
        run = wordJoint(c) ? 0 : run + 1;
        longest = std::max(longest, run);
        allDigits = allDigits && c.isDigit();
        allHex = allHex && (c.isDigit() || (c.unicode() >= 'a' && c.unicode() <= 'f') || (c.unicode() >= 'A' && c.unicode() <= 'F'));
    }
    if (longest < kRun) return false;
    // numbers are ids, counts and times far more often than credentials; a SHA-1, SHA-256 or SHA-512 is one of the
    // case's own hashes, which must stay exact wherever it is quoted
    if (allDigits || (allHex && (n == 40 || n == 64 || n == 128))) return false;
    return !opencodeSessionId(v) && credentialWord(v) && entropy(v) >= 2.5;
}

// Text that reads as a word: lowercase letters, or a capital and lowercase letters ("password", "Password"). A prefix
// that reads as one is not kept, and a word that reads as one is never masked as a prefix (see Register).
bool wordLike(QStringView s) {
    if (s.isEmpty()) return false;
    for (qsizetype i = 0; i < s.size(); ++i)
        if (!(s[i].isLower() || (i == 0 && s[i].isUpper()))) return false;
    return true;
}

// Adds a masked value to the register in force, if it may hold a credential (see Register); fp: its fingerprint, when
// known. A value found in evidence leaves its prefix too.
void remember(const QString &value, QString fp = {}) {
    if (!t_register || !registrable(value)) return;
    if (fp.isEmpty()) fp = fingerprint(value);
    const bool found = t_examining && !(t_given && t_given->contains(value));
    t_register->add(fp, int(value.size()), found);
    if (!found) return;
    if (const int n = prefixLength(value); n > 0) t_register->addPrefix(prefixFingerprint(QStringView(value).left(n)), n, fp.toULongLong(nullptr, 16), int(value.size()));
}

// The mask of a value (see mask()); keep: add it to the register in force, if it may hold a credential
QString maskValue(const QString &value, bool keep) {
    const qsizetype n = value.size();
    qsizetype shown = leadLength(n);
    if (shown > 0 && value[shown - 1].isHighSurrogate()) --shown;
    const QString fp = fingerprint(value);
    if (keep) remember(value, fp);
    return QString("%1…(%2 chars, fp %3)").arg(value.left(shown)).arg(n).arg(fp.left(8));
}

struct Span;
void registerSpans(const QString &text, QList<Span> &out, bool foundOnly = false, bool prefixes = true);

// The masks already in a text ("<lead>…(N chars, fp XXXXXXXX)", as mask() writes them), their leads included. A record
// is often redacted twice (by a module, then by the dispatcher for custody): masking a mask again would garble it.
QList<Span> maskSpans(const QString &text) {
    QList<Span> out;
    if (!text.contains(QChar(0x2026))) return out;
    static const QRegularExpression re(QChar(0x2026) + QStringLiteral("\\((\\d{1,9}) chars, fp [0-9a-f]{8}\\)"));
    int previousEnd = 0;
    for (auto it = re.globalMatch(text); it.hasNext();) {
        const auto m = it.next();
        const int start = std::max(previousEnd, int(m.capturedStart(0) - leadLength(m.captured(1).toLongLong())));
        out << Span{start, int(m.capturedEnd(0))};
        previousEnd = int(m.capturedEnd(0));
    }
    return out;
}

// What is left of a span beside a mask and says nothing by itself: separators, an auth scheme, the name of a cookie
// or a parameter whose value is the mask ("Bearer ", "sid=", "; b="), and the attributes of a Set-Cookie line
// ("; Path=/; HttpOnly; SameSite=Lax"), which say how a cookie is sent, never what it holds
bool saysNothing(QStringView piece) {
    static const QRegularExpression re(
        "^[\\s;,&\"'`]*(?:(?:Basic|Bearer|Digest|Token|Negotiate|NTLM|OAuth|Hawk|AWS4-HMAC-SHA256)(?:\\s+|$))?"
        "(?:[A-Za-z0-9!#$%'*+.^_`|~-]{1,128}=)?[\\s;,&\"'`]*"
        "(?:(?:Path=/[^\\s;,]{0,200}|Domain=\\.?[A-Za-z0-9.-]{1,253}|Max-Age=-?\\d{1,12}|SameSite=(?:Strict|Lax|None)|Secure|HttpOnly|Partitioned|"
        "Priority=(?:Low|Medium|High)|Expires=[A-Za-z]{3},? \\d{1,2}[ -][A-Za-z]{3}[ -]\\d{2,4} \\d{2}:\\d{2}:\\d{2} GMT)[\\s;,]*)*$",
        QRegularExpression::CaseInsensitiveOption);
    return re.matchView(piece).hasMatch();
}

// The spans (sorted, apart) without the masks they overlap: what lies beside a mask is masked on its own, unless it
// says nothing. A value written next to a mask is never let through because of it.
QList<Span> outsideMasks(const QString &text, const QList<Span> &spans, const QList<Span> &masks) {
    QList<Span> out;
    int mi = 0;
    for (const Span &s : spans) {
        while (mi < masks.size() && masks[mi].end <= s.start) ++mi;
        if (mi >= masks.size() || masks[mi].start >= s.end) {
            out << s;
            continue;
        }
        const auto piece = [&](int a, int b) {
            while (a < b && text[a].isSpace()) ++a;
            while (b > a && text[b - 1].isSpace()) --b;
            if (b > a && !saysNothing(QStringView(text).mid(a, b - a))) out << Span{a, b, s.userinfo, s.precaution};
        };
        int pos = s.start;
        for (int k = mi; k < masks.size() && masks[k].start < s.end; ++k) {
            piece(pos, masks[k].start);
            pos = std::max(pos, masks[k].end);
        }
        piece(pos, s.end);
    }
    return out;
}

// The spans sorted and apart: overlapping ones become one
QList<Span> mergeSpans(QList<Span> spans) {
    // the widest first at each start, user info first among equals: a span inside another takes its replacement
    std::sort(spans.begin(), spans.end(), [](const Span &a, const Span &b) {
        if (a.start != b.start) return a.start < b.start;
        if (a.end != b.end) return a.end > b.end;
        return a.userinfo && !b.userinfo;
    });
    QList<Span> merged;
    for (const Span &s : std::as_const(spans)) {
        if (s.end <= s.start) continue;
        if (!merged.isEmpty() && s.start < merged.last().end) {
            if (s.end > merged.last().end) {
                merged.last().end = s.end;
                merged.last().userinfo = false;   // a union of different things: masked as a whole
            }
            merged.last().precaution = merged.last().precaution && s.precaution;
        } else {
            merged << s;
        }
    }
    return merged;
}

// masks: the masks made, in order (not "***")
QString applySpans(const QString &text, QList<Span> spans, int *count = nullptr, QStringList *masks = nullptr) {
    if (count) *count = 0;
    if (spans.isEmpty()) return text;
    // a value masked as part of a wider span ("sessionid=<value>" inside a Cookie line that runs on into prose) is a
    // credential by itself all the same: the register learns it, so it is masked wherever it appears later
    if (t_register && spans.size() > 1)
        for (const Span &s : std::as_const(spans))
            if (!s.userinfo && !s.precaution && s.end > s.start) remember(text.mid(s.start, s.end - s.start));
    QList<Span> merged = mergeSpans(std::move(spans));
    const QList<Span> masked = maskSpans(text);
    if (!masked.isEmpty()) merged = outsideMasks(text, merged, masked);
    if (merged.isEmpty()) return text;
    QString out;
    out.reserve(text.size());
    int pos = 0;
    for (const Span &s : std::as_const(merged)) {
        out += QStringView(text).mid(pos, s.start - pos);
        if (s.userinfo) {
            out += QStringLiteral("***");
        } else {
            const QString m = maskValue(text.mid(s.start, s.end - s.start), !s.precaution);
            if (masks) *masks << m;
            out += m;
        }
        pos = s.end;
    }
    out += QStringView(text).mid(pos);
    if (count) *count = int(merged.size());
    return out;
}

// What an agent writes in place of a value it must not repeat (AGENTS.case.md asks for nebula's mask form, and agents
// also write their own): a bracketed label that says it is one ("<masked, fp a6ffe03a>", "<17 chars, fp f63f1d00>",
// "<AWS fp d5a5c710>", "[redacted]", "<id>"), a mention of a fingerprint with or without a lead ("fp a6ffe03a",
// "Zq…(fp f63f1d00)", "s3cr…, fp 3fd7d3d7") and the words masked and redacted. The heuristic rules (names, headers,
// query values) do not mask them; the strict formats and the register still look inside, so a real key written in
// brackets is masked all the same.
QList<Span> placeholderSpans(const QString &text) {
    QList<Span> out;
    static const QRegularExpression bracket("<([^<>\\r\\n]{1,64})>|\\[([^\\[\\]\\r\\n]{1,64})\\]");
    static const QRegularExpression says("\\bfp [0-9a-f]{8}\\b|\\b(?:masked|redacted|elided|omitted|hidden|removed|placeholder)\\b|^\\s*\\d{1,4} chars?\\b",
                                         QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression label("^[A-Za-z_][\\w .-]{0,40}$");
    if (text.contains('<') || text.contains('['))
        for (auto it = bracket.globalMatch(text); it.hasNext();) {
            const auto m = it.next();
            const bool angle = m.capturedLength(1) > 0;
            const QStringView inner = angle ? m.capturedView(1) : m.capturedView(2);
            if (says.matchView(inner).hasMatch() || (angle && label.matchView(inner).hasMatch()))
                out << Span{int(m.capturedStart(0)), int(m.capturedEnd(0))};
        }
    if (text.contains(QLatin1String("fp "))) {
        static const QRegularExpression fp(QStringLiteral("(?:[^\\s\u2026<>\\[\\](){}\"'`]{0,4}\u2026[,;:]?\\s*)?\\(?(?:\\d{1,4} chars?,?\\s*)?\\bfp [0-9a-f]{8}\\b\\)?"));
        for (auto it = fp.globalMatch(text); it.hasNext();) {
            const auto m = it.next();
            out << Span{int(m.capturedStart(0)), int(m.capturedEnd(0))};
        }
    }
    static const QRegularExpression word("\\b(?:masked|redacted)(?: value)?\\b", QRegularExpression::CaseInsensitiveOption);
    for (auto it = word.globalMatch(text); it.hasNext();) {
        const auto m = it.next();
        out << Span{int(m.capturedStart(0)), int(m.capturedEnd(0))};
    }
    return out.isEmpty() ? out : mergeSpans(out);
}

// What the input of a prefix fingerprint starts with: a value never holds a control character (see wordBreak), so no
// value's fingerprint is a prefix fingerprint
const QByteArray &prefixTag() {
    static const QByteArray tag("\0nebula prefix\0", 15);
    return tag;
}

// A value of the register (or a prefix of one: [start, end) then runs to the end of the word) found at [start, end)
using RegisterFound = std::function<void(int start, int end, quint64 fingerprint, int valueLength, bool prefix)>;

// The words of text, and the parts of a word between punctuation, whose fingerprint the register in force holds (see
// Register); foundOnly: only those found in evidence. Only a part whose length some entry has is fingerprinted.
// prefixes: also the words and parts that start with a prefix the register keeps, to the end of the word.
void scanRegister(const QString &text, bool foundOnly, bool prefixes, const RegisterFound &report) {
    const Register *r = t_register;
    if (!r || r->isEmpty()) return;
    const QList<int> &lengths = r->lengths();
    const QList<int> noPrefixes;
    const QList<int> &prefixLengths = prefixes ? r->prefixLengths() : noPrefixes;
    const int shortest = prefixLengths.isEmpty() ? lengths.first() : std::min(lengths.first(), prefixLengths.first());
    const int n = int(text.size());
    if (n < shortest) return;
    // one keyed hash, made at the first candidate and reset for each: fingerprint() without making the key ready each time
    std::optional<QMessageAuthenticationCode> mac;
    const auto hash = [&](QStringView part, bool prefix) {
        if (!mac) mac.emplace(QCryptographicHash::Sha256, t_key.isEmpty() ? processKey() : t_key);
        mac->reset();
        if (prefix) mac->addData(prefixTag());
        mac->addData(part.toUtf8());
        return qFromBigEndian<quint64>(mac->result().constData());
    };
    std::vector<char> end;
    std::vector<int> nextRun;
    QList<int> starts;
    for (int i = 0; i < n;) {
        while (i < n && wordBreak(text[i])) ++i;
        const int b = i;
        while (i < n && !wordBreak(text[i])) ++i;
        const int e = i;
        if (e - b < shortest) continue;
        // where a value may start and end in the word: its ends, and either side of its punctuation
        end.assign(size_t(e - b + 1), 0);
        end[size_t(e - b)] = 1;
        starts = {b};
        for (int k = b; k < e; ++k)
            if (wordJoint(text[k])) {
                end[size_t(k - b)] = 1;
                starts << k + 1;
            }
        // nextRun[k]: where the first run of kRun characters without punctuation from k on starts (see registrable)
        nextRun.assign(size_t(e - b + 1), INT_MAX);
        for (int k = e - 1, run = 0; k >= b; --k) {
            run = wordJoint(text[k]) ? 0 : run + 1;
            nextRun[size_t(k - b)] = run >= kRun ? k : nextRun[size_t(k - b + 1)];
        }
        for (const int st : std::as_const(starts)) {
            const int runAt = nextRun[size_t(st - b)];
            if (runAt == INT_MAX) break;   // nor from any later start
            for (const int len : lengths) {
                const int t = st + len;
                if (t > e) break;   // lengths are sorted
                if (!end[size_t(t - b)] || runAt + kRun > t) continue;
                const quint64 fp = hash(QStringView(text).mid(st, len), false);
                const int known = r->lookup(fp, len);
                if (known == 2 || (known == 1 && !foundOnly)) report(st, t, fp, len, false);
            }
            // a prefix of a found value: the word, or its part from here, is masked to the end of the word, unless it
            // reads as a word itself
            bool plain = false, checked = false;
            for (const int len : prefixLengths) {
                const int t = st + len;
                if (t > e) break;
                if (runAt + kRun > t) continue;
                if (!checked) {
                    plain = wordLike(QStringView(text).mid(st, e - st));
                    checked = true;
                }
                if (plain) break;
                const QList<QPair<quint64, int>> values = r->withPrefix(hash(QStringView(text).mid(st, len), true), len);
                for (const auto &[fp, length] : values) report(st, e, fp, length, true);
            }
        }
    }
}

void registerSpans(const QString &text, QList<Span> &out, bool foundOnly, bool prefixes) {
    // a prefix is masked as a precaution: what an agent typed is not a value of its own, and never enters the register
    scanRegister(text, foundOnly, prefixes, [&](int start, int end, quint64, int, bool prefix) { out << Span{start, end, false, prefix}; });
}

// Where the secret rules match in text, in order; strict: only the formats a credential has by itself (keys, tokens,
// JWTs, private keys, user:password@ in an address), not a value assigned to a name that says secret
struct SecretMatch { int offset, length, rule; };
QList<SecretMatch> secretMatches(const QString &text, bool strict) {
    QList<SecretMatch> found;
    const QList<SecretRule> &rules = secretRules();
    for (int ri = 0; ri < rules.size(); ++ri) {
        const SecretRule &r = rules[ri];
        if (strict && qstrcmp(r.name, "assigned-secret") == 0) continue;
        for (auto it = r.re.globalMatch(text); it.hasNext();) {
            const auto m = it.next();
            if (falsePositive(r.name, m.captured(r.group))) continue;
            const int start = int(m.capturedStart(r.group));
            int end = int(m.capturedEnd(r.group));
            if (qstrcmp(r.name, "private-key") == 0) end = keyBlockEnd(text, end);
            found << SecretMatch{start, end - start, ri};
        }
    }
    std::stable_sort(found.begin(), found.end(), [](const SecretMatch &a, const SecretMatch &b) { return a.offset < b.offset; });
    return found;
}

void secretSpans(const QString &text, QList<Span> &out, bool strict = false) {
    for (const SecretMatch &f : secretMatches(text, strict)) out << Span{f.offset, f.offset + f.length};
}

// a template in an address ("{id}", "${userId}", ":id") names a value; it is not one
bool placeholder(QStringView v) {
    static const QRegularExpression re("^(?:\\{[^{}]{0,40}\\}|\\$\\{[^{}]{0,40}\\}|:[A-Za-z_][A-Za-z0-9_]{0,40})$");
    return re.matchView(v).hasMatch();
}

// "?@inscope.example/": after '?' an '@' and a host only make a URL look as if it went to that host (it goes to the
// host before the '?'). That names an address, not a value.
bool hostAfterAt(QStringView v) {
    static const QRegularExpression re("^@[A-Za-z0-9-]+(?:\\.[A-Za-z0-9-]+)+\\.?(?::\\d{1,5})?(?:/[^?#]*)?$");
    return re.matchView(v).hasMatch();
}

bool credentialShaped(QStringView raw);
bool credentialParamName(QStringView rawName);

// the values of "a=1&b=2" in text[start, end): every one, whatever its name
void paramSpans(const QString &text, int start, int end, QList<Span> &out) {
    int b = start;
    while (b <= end) {
        int e = text.indexOf('&', b);
        if (e < 0 || e > end) e = end;
        const int eq = text.indexOf('=', b);
        const bool named = eq >= 0 && eq < e;
        const int vs = named ? eq + 1 : b;
        const QStringView v = QStringView(text).mid(vs, e - vs);
        // every value is masked (custody masks every query value); only one whose name or shape says credential is
        // one for the register
        if (e > vs && !placeholder(v) && (named || !hostAfterAt(v)))
            out << Span{vs, e, false, !((named && credentialParamName(QStringView(text).mid(b, eq - b))) || credentialShaped(v))};
        b = e + 1;
    }
}

// a fragment that is not parameters: an anchor or a client-side route stays, unless it looks like a token
bool randomLooking(QStringView s) {
    if (s.size() < 16 || s.contains('/')) return false;
    bool digit = false, letter = false;
    for (const QChar c : s) {
        digit |= c.isDigit();
        letter |= c.isLetter();
    }
    return digit && letter && entropy(s.toString()) > 3.5;
}

// A path segment, path parameter or value that is a credential by its shape (the rule of Web::shownUrl): what the
// secret rules find in it once decoded, or what pathTemplate names {token}, {hex}, {uuid} or {email}
// ("/password/reset/Zx8kQ2pL9vR4tY7wN3mB", "/users/ana@example.com"). Ids ("12345"), dates and words stay.
bool credentialShaped(QStringView raw) {
    if (raw.isEmpty() || raw == u"***" || raw.contains(QChar(0x2026)) || placeholder(raw)) return false;
    const QString v = QUrl::fromPercentEncoding(raw.toUtf8());
    int found = 0;
    redact(v, &found);
    if (found > 0) return true;
    const QString t = pathTemplate("/" + QString(v).replace('/', '_'));
    for (const char *ph : {"{uuid}", "{hex}", "{token}", "{email}"})
        if (t.contains(QLatin1String(ph))) return true;
    return false;
}

// A URL parameter name that says its value is a credential, or a one-time code that works like one (Web::shownUrl's
// list, and what sensitiveName says)
bool credentialParamName(QStringView rawName) {
    const QString name = QUrl::fromPercentEncoding(rawName.toUtf8()).trimmed();
    static const QRegularExpression re("^(?:access_?token|id_?token|refresh_?token|api_?key|apikey|key|token|auth|authorization|sig|signature|"
                                       "session|session_?id|sid|jsessionid|phpsessid|aspsessionid\\w*|sessid|jwt|password|passwd|pwd|pass|secret|"
                                       "client_?secret|code|otp|ticket|saml_?request|saml_?response|assertion|client_?assertion|hmac|nonce_?str|"
                                       "x-amz-signature|x-amz-credential|x-amz-security-token|x-goog-signature|x-goog-credential|"
                                       "key-pair-id|policy)$",
                                       QRegularExpression::CaseInsensitiveOption);
    return re.match(name).hasMatch() || sensitiveName(name);
}

// "name=value" parts of a path segment or its ";" parameters at text[start, end): a value whose name or shape says
// credential, or a bare part shaped like one
void pathParamSpans(const QString &text, int start, int end, QList<Span> &out) {
    int b = start;
    while (b <= end) {
        int e = text.indexOf(';', b);
        if (e < 0 || e > end) e = end;
        const int eq = text.indexOf('=', b);
        if (eq >= 0 && eq < e) {
            const QStringView value = QStringView(text).mid(eq + 1, e - eq - 1);
            if (!value.isEmpty() && value != u"***" && !value.contains(QChar(0x2026)) && !placeholder(value) &&
                (credentialParamName(QStringView(text).mid(b, eq - b)) || credentialShaped(value)))
                out << Span{eq + 1, e};
        } else if (credentialShaped(QStringView(text).mid(b, e - b))) {
            out << Span{b, e};
        }
        b = e + 1;
    }
}

// The path of an address at text[start, end): segments shaped like a credential, and the values of "name=value"
// segments and ";jsessionid=..." path parameters (as Web::shownUrl shows a URL)
void pathSpans(const QString &text, int start, int end, QList<Span> &out) {
    int b = start;
    while (b < end) {
        int e = text.indexOf('/', b);
        if (e < 0 || e > end) e = end;
        if (e > b) {
            int be = text.indexOf(';', b);
            if (be < 0 || be > e) be = e;
            const QStringView base = QStringView(text).mid(b, be - b);
            if (base.contains('=')) pathParamSpans(text, b, be, out);
            else if (credentialShaped(base)) out << Span{b, be};
            if (be < e) pathParamSpans(text, be + 1, e, out);
        }
        b = e + 1;
    }
}

// user info, path segments and parameters shaped like credentials, query values and fragment values of the URL (or
// relative address) at text[start, end)
void addressSpans(const QString &text, int start, int end, QList<Span> &out) {
    int pos = start;
    const int scheme = text.indexOf(QStringLiteral("://"), start);
    if (scheme > start && scheme < end) {
        const int a = scheme + 3;
        int ae = a;
        while (ae < end && text[ae] != '/' && text[ae] != '?' && text[ae] != '#') ++ae;
        const int at = ae > a ? int(text.lastIndexOf('@', ae - 1)) : -1;
        if (at >= a && QStringView(text).mid(a, at - a) != u"***") out << Span{a, at, true};   // "***": replaced already
        pos = ae;
    }
    int q = text.indexOf('?', pos), h = text.indexOf('#', pos);
    if (q >= end) q = -1;
    if (h >= end) h = -1;
    pathSpans(text, pos, q >= 0 && (h < 0 || q < h) ? q : h >= 0 ? h : end, out);
    if (q >= 0 && (h < 0 || q < h)) paramSpans(text, q + 1, h >= 0 ? h : end, out);
    if (h >= 0) {
        const QStringView frag = QStringView(text).mid(h + 1, end - h - 1);
        if (frag.contains('=')) {
            const qsizetype fq = frag.indexOf('?');
            paramSpans(text, fq >= 0 ? int(h + 1 + fq + 1) : h + 1, end, out);
        } else if (randomLooking(frag) || credentialShaped(frag)) {
            out << Span{h + 1, end};
        }
    }
}

// The user info of an address in any other scheme ("redis://:pw@cache", "amqps://user:pw@mq", "ssh://git@host"):
// replaced by "***" as in an http URL. http(s) and ws(s) addresses are read whole by addressSpans.
void userinfoSpans(const QString &text, QList<Span> &out) {
    if (!text.contains(QLatin1String("://"))) return;
    static const QRegularExpression re("(?<![A-Za-z0-9+.-])([A-Za-z][A-Za-z0-9+.-]{0,31})://([^\\s/?#\"'`<>\\[\\]]+)@");
    for (auto it = re.globalMatch(text); it.hasNext();) {
        const auto m = it.next();
        const QString scheme = m.captured(1).toLower();
        if (scheme == "http" || scheme == "https" || scheme == "ws" || scheme == "wss") continue;
        if (m.capturedView(2) == u"***") continue;   // replaced already
        out << Span{int(m.capturedStart(2)), int(m.capturedEnd(2)), true};
    }
}

const QRegularExpression &authSchemeRe() {
    static const QRegularExpression re("^(?:Basic|Bearer|Digest|Token|Negotiate|NTLM|OAuth|Hawk|AWS4-HMAC-SHA256)[ \\t]+(?=\\S)",
                                       QRegularExpression::CaseInsensitiveOption);
    return re;
}

// A word that reads as a credential rather than as prose: long enough, and with a digit, a symbol of the token
// alphabets, or capitals inside it ("eyJhbGciOi", "dXNlcjpwYXNz", "SECRET3")
bool credentialWord(QStringView w) {
    if (w.size() < 6) return false;
    bool digit = false, symbol = false, innerUpper = false, lower = false;
    for (qsizetype i = 0; i < w.size(); ++i) {
        const QChar c = w[i];
        digit |= c.isDigit();
        symbol |= QStringLiteral("._~+/=").contains(c);
        lower |= c.isLower();
        innerUpper |= i > 0 && c.isUpper();
    }
    return digit || symbol || (innerUpper && lower) || w.size() >= 24;
}

// "Bearer eyJhbGciOi...", "Basic dXNlcjpwYXNz", "token abc123def" in prose: the credential after the scheme. In prose
// the word must look like one (credentialWord), so "Bearer tokens" and "Basic usage" stay.
void schemeSpans(const QString &text, QList<Span> &out) {
    static const QRegularExpression re("(?<![\\w-])(?:Bearer|Basic|Token)[ \\t]+([A-Za-z0-9._~+/-]+=*)(?![\\w…])",
                                       QRegularExpression::CaseInsensitiveOption);
    for (auto it = re.globalMatch(text); it.hasNext();) {
        const auto m = it.next();
        if (credentialWord(m.capturedView(1))) out << Span{int(m.capturedStart(1)), int(m.capturedEnd(1))};
    }
}

// A whole value that is an auth scheme and its credential ("Bearer SECRET3" in a record's string): the scheme says
// what the rest is. Basic and Token are also English words, so their credential must look like one.
bool schemeValue(const QString &v) {
    static const QRegularExpression re("^\\s*(Bearer|Basic|Token|Negotiate|NTLM|OAuth|Hawk)[ \\t]+([A-Za-z0-9._~+/-]+=*)\\s*$",
                                       QRegularExpression::CaseInsensitiveOption);
    const auto m = re.match(v);
    if (!m.hasMatch()) return false;
    const QString scheme = m.captured(1).toLower();
    return scheme == "bearer" || scheme == "ntlm" || scheme == "negotiate" ? m.capturedLength(2) >= 3 : credentialWord(m.capturedView(2));
}

// Where "name:" starts a header line, a YAML key or an object member (at the start of a line, or after a quote, '{',
// '[', '(' or ','), not where prose says "the token: it expires"
bool keyPosition(const QString &text, int nameStart) {
    int i = nameStart - 1;
    if (i >= 0 && (text[i] == '"' || text[i] == '\'' || text[i] == '`')) return true;
    while (i >= 0 && (text[i] == ' ' || text[i] == '\t')) --i;
    return i < 0 || QStringLiteral("\r\n{[(,'\"`").contains(text[i]);
}

// An unquoted value that is code, not data: a type in demangled C++ ("[with _Key = unsigned int; _Alloc =
// std::allocator<char>]", "_Key = {anonymous}::Node*"), a declaration ("token: string;", "password: Optional[str]",
// "apiKey: Promise<string>"), a reference to where the value comes from ("${TOKEN}", "$API_KEY", "{{ secret }}",
// "process.env.TOKEN"), a format field ("{0:x8}", "%s") or a placeholder ("key=value", "<your-token>"). A quoted value
// is a literal, which is what a hard-coded credential looks like, and is never let through here.
bool codeValue(QStringView v) {
    static const QRegularExpression type(
        "^(?:(?:const|volatile|unsigned|signed|struct|class|enum|union|typename|static|final|readonly)\\s+)*"
        "(?:void|bool|boolean|Boolean|char|wchar_t|char8_t|char16_t|char32_t|short|int|long|float|double|unsigned|signed|const|"
        "volatile|struct|class|enum|union|typename|auto|size_t|ssize_t|ptrdiff_t|u?int(?:8|16|32|64|ptr|max)_t|string|String|str|"
        "bytes|number|Number|bigint|any|unknown|never|object|Object|Integer|Long|Short|Byte|Int|ByteArray|CharArray|nullptr|"
        "nullptr_t|NULL|null|nil|None|undefined|true|false|True|False)"
        "(?:\\s*(?:\\*|&|\\?|\\[\\]|\\|\\s*(?:null|undefined|None)))*\\s*[;,]?$");
    // std::allocator<char>, llvm::StringRef, ::operator new
    static const QRegularExpression qualified("^(?:const\\s+)?(?:::)?(?:[A-Za-z_]\\w*::)+[A-Za-z_~]\\w*|^[{(]anonymous(?: namespace)?\\b");
    // List<String>, Promise<string>, Optional[str]
    static const QRegularExpression generic("^(?:[A-Z]\\w*<[\\w:<>,\\s*&\\[\\]|?]*>|(?:Optional|List|Dict|Union|Tuple|Set|Sequence|Mapping|"
                                            "Iterable|Callable|Type|Literal)\\[[\\w\\[\\],\\s.|]*\\])[\\s*&?]*[;,]?$");
    // ("name=${TOKEN}": a value after '=' ends at '}', so the closing braces may be missing)
    static const QRegularExpression reference("^(?:\\$\\{[^{}]{1,64}\\}?|\\$[A-Z_][A-Z0-9_]{0,63}|\\{\\{[^{}]{1,64}(?:\\}\\})?|<[A-Za-z_][\\w .-]{0,40}>|"
                                              "process\\.env\\.[A-Za-z_]\\w*|os\\.environ\\b.*|System\\.getenv\\(.*|\\{\\d{1,2}(?::[\\w.,+#-]{0,12})?\\}?|"
                                              "%[-+ #0]*\\d*(?:\\.\\d+)?(?:hh|h|ll|l|z|j|t)?[sdiuxXpfgc@]|value|values|VALUE|x{3,}|X{3,}|\\*{3,}|\\.{3}|"
                                              "(?:your|YOUR)[_-][\\w-]{1,40})[;,]?$");
    return type.matchView(v).hasMatch() || qualified.matchView(v).hasMatch() || generic.matchView(v).hasMatch() ||
           reference.matchView(v).hasMatch();
}

// "Authorization header: Bearer x", "the Cookie header: a=b": the name before "header" is the one that counts. Where
// that name starts, or -1.
int headerWordBefore(const QString &text, int nameStart, QString *word) {
    int e = nameStart;
    while (e > 0 && (text[e - 1] == ' ' || text[e - 1] == '\t')) --e;
    int b = e;
    while (b > 0 && e - b < 64 && (text[b - 1].isLetterOrNumber() || text[b - 1] == '-' || text[b - 1] == '_')) --b;
    if (e == b || e == nameStart) return -1;
    *word = text.mid(b, e - b);
    return b;
}

// "password=on" (QEMU's -vnc :0,password=on), "require_password=false": a switch that says a credential is used, not one
bool switchValue(QStringView v) {
    static const QRegularExpression re("^(?:on|off|yes|no|true|false|enabled?|disabled?)$", QRegularExpression::CaseInsensitiveOption);
    return re.matchView(v).hasMatch();
}

// "name: value", "name=value", "\"name\": \"value\"" with a name that says the value is a credential. colon: also the
// "name: value" forms (header lines, YAML, JSON); a path or URL ("/auth:login") takes only "name=value".
void assignmentSpans(const QString &text, bool colon, QList<Span> &out) {
    static const QRegularExpression re("\\b([A-Za-z_][A-Za-z0-9_.-]{0,63})[\"']?[ \\t]*(?:(:)(?![:/])|(=)(?![=>]))");
    static const QSet<QString> httpCredential{"authorization", "proxy-authorization", "cookie", "set-cookie"};
    for (auto it = re.globalMatch(text); it.hasNext();) {
        const auto m = it.next();
        const bool isColon = m.capturedLength(2) > 0;
        if (isColon && !colon) continue;
        QString name = m.captured(1);
        int nameStart = int(m.capturedStart(1));
        if (name.compare(QLatin1String("header"), Qt::CaseInsensitive) == 0) {
            QString before;
            const int at = headerWordBefore(text, nameStart, &before);
            if (at >= 0 && sensitiveName(before)) {
                name = before;
                nameStart = at;
            }
        }
        if (!sensitiveName(name)) continue;
        // the HTTP credential headers are headers wherever they appear ("sent Cookie: ..."); other names only
        // where they start a line or a member
        if (isColon && !httpCredential.contains(name.toLower()) && !keyPosition(text, nameStart)) continue;
        int vs = int(m.capturedEnd(0));
        while (vs < text.size() && (text[vs] == ' ' || text[vs] == '\t')) ++vs;
        if (vs >= text.size()) continue;
        int ve = vs;
        const QChar q = text[vs];
        const bool quoted = q == '"' || q == '\'' || q == '`';
        if (quoted) {
            ++vs;
            ve = vs;
            while (ve < text.size() && text[ve] != q && text[ve] != '\n') ++ve;
        } else if (q == '<') {
            // "key=<stripe-key value>": a placeholder runs to its '>', spaces and all
            const int close = int(text.indexOf('>', vs));
            const int nl = int(text.indexOf('\n', vs));
            if (close > vs && close - vs <= 64 && (nl < 0 || close < nl)) ve = close + 1;
            else while (ve < text.size() && !QStringLiteral("\r\n\"'` \t&;,)}]#").contains(text[ve])) ++ve;
        } else {
            static const QString stopColon = QStringLiteral("\r\n\"'`");
            static const QString stopEquals = QStringLiteral("\r\n\"'` \t&;,)}]#");
            const QString &stop = isColon ? stopColon : stopEquals;
            while (ve < text.size() && !stop.contains(text[ve])) ++ve;
        }
        while (ve > vs && text[ve - 1].isSpace()) --ve;
        const QStringView value = QStringView(text).mid(vs, ve - vs);
        // "password-secret=sec0" (QEMU's reference to a -object secret) stays masked here: only the caller can tell
        // whether the id names a secret kept in a file (qemu.start does) or one given inline
        if (!quoted && (codeValue(value) || switchValue(value))) continue;
        // a harness's session id ("child_session=ses_..."): an identifier, quoted or not
        if (opencodeSessionId(value)) continue;
        // "Authorization: Bearer x": the scheme says what kind of credential it is, and is not one; a bearer or basic
        // credential is one word
        const auto scheme = authSchemeRe().matchView(QStringView(text).mid(vs, ve - vs));
        if (scheme.hasMatch()) {
            vs += int(scheme.capturedLength(0));
            if (!scheme.captured(0).trimmed().startsWith(QLatin1String("Digest"), Qt::CaseInsensitive))
                for (int i = vs; i < ve; ++i)
                    if (text[i].isSpace()) {
                        ve = i;
                        break;
                    }
        }
        if (ve > vs) out << Span{vs, ve};
    }
}

// --- names ------------------------------------------------------------------------------------------------------

QStringList nameTokens(const QString &name) {
    QString spaced;
    spaced.reserve(name.size() + 4);
    for (int i = 0; i < name.size(); ++i) {
        const QChar c = name[i];
        if (i > 0 && c.isUpper() && name[i - 1].isLower()) spaced += ' ';   // apiKey -> api key
        spaced += c.isLetterOrNumber() ? c.toLower() : QChar(' ');
    }
    return spaced.split(' ', Qt::SkipEmptyParts);
}

bool headersName(const QString &name) {
    const QStringList t = nameTokens(name);
    return !t.isEmpty() && (t.last() == "header" || t.last() == "headers");
}

// headers that carry no credential: their values are kept (and still redacted as text)
bool plainHeader(const QString &name) {
    static const QSet<QString> plain{"accept", "accept-charset", "accept-encoding", "accept-language", "cache-control", "connection",
                                     "content-encoding", "content-language", "content-length", "content-type", "dnt", "host",
                                     "if-match", "if-modified-since", "if-none-match", "if-range", "if-unmodified-since", "origin",
                                     "pragma", "priority", "range", "referer", "te", "upgrade-insecure-requests", "user-agent", "via",
                                     "x-requested-with"};
    const QString n = name.trimmed().toLower();
    return plain.contains(n) || n.startsWith("sec-fetch-") || n.startsWith("sec-ch-ua");
}

QString maskCredential(const QString &value) {
    if (value.trimmed().isEmpty()) return value;
    // masked before ("Bearer ey…(19 chars, fp …)", "sid=…(9 chars, fp …); b=…"): only what sits beside the masks and
    // says something is masked now
    if (!maskSpans(value).isEmpty()) return applySpans(value, {Span{0, int(value.size())}});
    const auto scheme = authSchemeRe().match(value.trimmed());
    if (scheme.hasMatch()) return scheme.captured(0) + mask(value.trimmed().mid(scheme.capturedLength(0)));
    return mask(value);
}

QString headerValue(const QString &name, const QString &value) { return plainHeader(name) ? redactText(value) : maskCredential(value); }

// --- credential flags in command lines ---------------------------------------------------------------------------

// The clients whose short flags carry credentials: curl's -u, -U, -b and -H, HTTPie's and xh's -a, sshpass's -p
// and the MySQL clients' -p<password> (attached only: a lone -p asks, and the next word is a database). Other tools
// give the same letters other meanings (adb's pm -u, git's -b, sort's -u, ssh's -p), and wget's -U, -b and -H are a
// user agent, a switch and a switch.
enum class Client { None, Curl, HttpPie, SshPass, MySql, Other };

Client clientOf(QStringView word) {
    const qsizetype slash = std::max(word.lastIndexOf('/'), word.lastIndexOf('\\'));
    QString n = word.mid(slash + 1).toString().toLower();
    if (n.endsWith(QLatin1String(".exe"))) n.chop(4);
    if (n == "curl" || n == "curlie") return Client::Curl;
    if (n == "http" || n == "https" || n == "xh" || n == "xhs") return Client::HttpPie;
    if (n == "sshpass") return Client::SshPass;
    if (n == "mysql" || n == "mysqldump" || n == "mysqladmin" || n == "mariadb" || n == "mariadb-dump" || n == "mariadb-admin") return Client::MySql;
    if (n == "wget" || n == "wget2" || n == "aria2c" || n == "ssh" || n == "scp" || n == "sftp" || n == "rsync") return Client::Other;
    return Client::None;
}

enum class FlagValue { None, Header, Secret, User };

// What the value of a named flag holds ("--cookie", "--http-password", "--ks-pass"; name without its dashes and
// without "=value"). User: a user name, or user:password for HTTP clients.
FlagValue namedFlag(QStringView name) {
    const QString n = name.toString().toLower();
    if (n == "header" || n == "proxy-header") return FlagValue::Header;
    if (n == "user") return FlagValue::User;
    static const QSet<QString> exact{"proxy-user", "cookie", "oauth2-bearer", "auth", "proxyauth", "proxy-auth", "basic-auth", "http-auth"};
    if (exact.contains(n)) return FlagValue::Secret;
    static const QRegularExpression split("[^a-z0-9]+");
    const QStringList t = n.split(split, Qt::SkipEmptyParts);
    if (t.isEmpty()) return FlagValue::None;
    // switches that name a credential without taking one: --no-password, --ask-pass, --prompt-token
    static const QSet<QString> switches{"no", "ask", "prompt", "skip", "without", "disable"};
    // flags whose value only points at a credential: --password-file, --token-env, --cookie-jar
    static const QSet<QString> pointers{"file", "path", "dir", "env", "var", "name", "type", "id", "length", "size", "format", "mode", "stdin",
                                        "fd", "prompt", "command", "cmd", "helper", "url", "uri", "jar", "store", "header", "source"};
    if (switches.contains(t.first()) || pointers.contains(t.last())) return FlagValue::None;
    static const QSet<QString> strong{"password", "passwd", "pass", "pwd", "passphrase", "secret", "token", "apikey", "credential", "credentials",
                                      "bearer", "cookie", "authorization", "storepass", "keypass", "srcstorepass", "deststorepass", "srckeypass",
                                      "destkeypass", "passin", "passout", "authtoken"};
    if (t.join(QString()).contains(QLatin1String("apikey"))) return FlagValue::Secret;
    for (const QString &w : t)
        if (strong.contains(w)) return FlagValue::Secret;
    return FlagValue::None;
}

// What a flag word ("--user=a:b", "-u", "-sSu", "-ua:b", "-storepass") holds, and where its value starts in the word
// (-1: the value is the next word)
struct FlagUse { FlagValue kind = FlagValue::None; int value = -1; };

FlagUse classifyFlag(QStringView word, Client client) {
    if (word.size() < 2 || word[0] != '-') return {};
    if (word[1] == '-') {
        const qsizetype eq = word.indexOf('=');
        return {namedFlag(word.mid(2, eq < 0 ? -1 : eq - 2)), eq < 0 ? -1 : int(eq + 1)};
    }
    if (word.size() > 2) {
        // keytool's -storepass and -keypass, openssl's -pass, -passin and -passout: named flags with one dash
        static const QSet<QString> named{"pass", "password", "passwd", "passphrase", "storepass", "keypass", "srcstorepass", "deststorepass",
                                         "srckeypass", "destkeypass", "passin", "passout", "token", "secret", "apikey", "api-key", "authtoken"};
        const qsizetype eq = word.indexOf('=');
        if (named.contains(word.mid(1, eq < 0 ? -1 : eq - 1).toString().toLower())) return {FlagValue::Secret, eq < 0 ? -1 : int(eq + 1)};
    }
    // mysql -pS3cret (no space: "-p S3cret" asks for the password and names the database S3cret)
    if (client == Client::MySql) return word.size() > 2 && word[1] == 'p' ? FlagUse{FlagValue::Secret, 2} : FlagUse{};
    // sshpass -p pw, -ppw
    if (client == Client::SshPass) return word[1] == 'p' ? FlagUse{FlagValue::Secret, word.size() > 2 ? 2 : -1} : FlagUse{};
    // a cluster of short flags ("-sSu"): the first one that takes a value takes the rest of the word, or the next one
    const QString credential = client == Client::Curl ? QStringLiteral("uUbH") : client == Client::HttpPie ? QStringLiteral("a") : QString();
    if (credential.isEmpty()) return {};
    const QString valued = client == Client::Curl ? QStringLiteral("AbcCdDeEFHKmoPQrtTuUwxXyYz") : QStringLiteral("aAopPs");
    for (int i = 1; i < word.size(); ++i) {
        const QChar c = word[i];
        if (credential.contains(c)) return {c == 'H' ? FlagValue::Header : FlagValue::Secret, i + 1 < word.size() ? i + 1 : -1};
        if (valued.contains(c) || (!c.isLetterOrNumber() && c != '#')) return {};
    }
    return {};
}

// A value that names where a credential is, not the credential: apksigner's and openssl's env:NAME, file:path, fd:N
// and stdin
bool pointsAtCredential(const QString &v) {
    static const QRegularExpression re("^(?:env|file|fd):\\S|^stdin$", QRegularExpression::CaseInsensitiveOption);
    return re.match(v).hasMatch();
}

// The part of a value that is a credential, in v's positions: [from, to). Header lines keep their name and, for the
// credential headers, the auth scheme. Nothing ({0, 0}) when the value holds none.
QPair<int, int> credentialPart(FlagValue kind, const QString &v, Client client) {
    switch (kind) {
    case FlagValue::None: break;
    case FlagValue::User:
        if (client == Client::None && !v.contains(':')) break;   // pm --user 0, am start --user 10
        [[fallthrough]];
    case FlagValue::Secret:
        if (v.trimmed().isEmpty() || pointsAtCredential(v)) break;
        return {0, int(v.size())};
    case FlagValue::Header: {
        if (v.startsWith('@')) break;   // a file of headers
        static const QRegularExpression line("^[ \t]*([A-Za-z0-9!#$%&'*+.^_`|~-]+)[ \t]*:[ \t]*");
        const auto m = line.match(v);
        if (!m.hasMatch() || plainHeader(m.captured(1))) break;
        int from = int(m.capturedEnd(0));
        const auto scheme = authSchemeRe().matchView(QStringView(v).mid(from));
        if (scheme.hasMatch()) from += int(scheme.capturedLength(0));
        int to = int(v.size());
        while (to > from && v[to - 1].isSpace()) --to;
        if (to > from) return {from, to};
        break;
    }
    }
    return {0, 0};
}

// One word as a POSIX shell reads it, from text[from]: the positions of its characters (without the quotes and the
// backslashes that escape) and where it ends. A line ends it even inside quotes: a record is read line by line.
struct ShellWord { QList<int> chars; int end = 0; };

ShellWord shellWord(const QString &text, int from) {
    ShellWord w;
    QChar quote;
    int i = from;
    for (; i < text.size(); ++i) {
        const QChar c = text[i];
        if (c == '\n' || c == '\r') break;
        if (quote.isNull()) {
            if (c == ' ' || c == '\t' || QStringLiteral(";|&<>()").contains(c)) break;
            if (c == '\'' || c == '"') quote = c;
            else if (c == '\\' && i + 1 < text.size() && text[i + 1] != '\n') w.chars << ++i;
            else w.chars << i;
        } else if (c == quote) {
            quote = QChar();
        } else if (quote == '"' && c == '\\' && i + 1 < text.size() && QStringLiteral("\"\\$`").contains(text[i + 1])) {
            w.chars << ++i;
        } else {
            w.chars << i;
        }
    }
    w.end = i;
    return w;
}

QString wordText(const QString &text, const QList<int> &chars) {
    QString s;
    s.reserve(chars.size());
    for (const int i : chars) s += text[i];
    return s;
}

// The clients a text runs (HTTP clients, sshpass, ssh, the MySQL clients), by where their names start
QList<QPair<int, Client>> clientsIn(const QString &text) {
    static const QRegularExpression re("(?<![\\w.-])(?:[\\w.~-]*[/\\\\])?(?:curl|curlie|wget2?|xhs?|https?|aria2c|sshpass|ssh|scp|sftp|rsync|"
                                       "mysqldump|mysqladmin|mysql|mariadb-dump|mariadb-admin|mariadb)(?:\\.exe)?(?![\\w.:/\\\\-])",
                                       QRegularExpression::CaseInsensitiveOption);
    QList<QPair<int, Client>> out;
    for (auto it = re.globalMatch(text); it.hasNext();) {
        const auto m = it.next();
        out << qMakePair(int(m.capturedStart(0)), clientOf(m.capturedView(0)));
    }
    return out;
}

// The values of credential flags in a text that holds command lines ("curl -u lab:pass ...", "wget --password=x",
// "keytool -storepass x"). A short flag counts when an HTTP client that gives it that meaning comes before it on the
// same line.
void flagSpans(const QString &text, QList<Span> &out) {
    const auto gap = [](QChar c) { return c.isSpace() || QStringLiteral("(;|&`").contains(c); };
    QList<QPair<int, Client>> clients;
    bool clientsFound = false;
    int ci = -1;
    for (int j = int(text.indexOf('-')); j >= 0 && j + 1 < text.size(); j = int(text.indexOf('-', j + 1))) {
        // a flag starts a word, quoted or not: "-u", "'--header=X: y'"
        int start = j;
        if (j > 0) {
            const QChar p = text[j - 1];
            if (p == '\'' || p == '"') {
                if (j > 1 && !gap(text[j - 2])) continue;
                start = j - 1;
            } else if (!gap(p)) {
                continue;
            }
        }
        const QChar second = text[j + 1];
        if (!second.isLetterOrNumber() && second != '-' && second != '#') continue;
        const ShellWord w = shellWord(text, start);
        const QString word = wordText(text, w.chars);
        if (!clientsFound) {
            clients = clientsIn(text);
            clientsFound = true;
        }
        while (ci + 1 < clients.size() && clients[ci + 1].first < start) ++ci;
        Client client = Client::None;
        if (ci >= 0 && text.lastIndexOf('\n', start) < clients[ci].first) client = clients[ci].second;
        const FlagUse use = classifyFlag(word, client);
        j = std::max(j, w.end - 1);
        if (use.kind == FlagValue::None) continue;
        QList<int> chars;
        if (use.value >= 0) {
            chars = w.chars.mid(use.value);
        } else {
            int k = w.end;
            while (k < text.size() && (text[k] == ' ' || text[k] == '\t')) ++k;
            if (k >= text.size() || text[k] == '\n' || text[k] == '\r') continue;
            const ShellWord v = shellWord(text, k);
            // another flag, not a value, unless a client's short flag (curl takes the next word whatever it is)
            const bool shortFlag = word.size() >= 2 && word[1] != '-';
            if (v.chars.isEmpty() || (text[v.chars.first()] == '-' && !(shortFlag && client != Client::None))) continue;
            chars = v.chars;
            j = std::max(j, v.end - 1);
        }
        if (chars.isEmpty()) continue;
        const auto [from, to] = credentialPart(use.kind, wordText(text, chars), client);
        if (to > from) out << Span{chars[from], chars[to - 1] + 1};
    }
}

// An argument that is a flag's value, for a record
QString flagArgument(FlagValue kind, const QString &value, Client client) {
    if (kind == FlagValue::Header) return value.startsWith('@') ? redactText(value) : redactHeaders(value);
    const auto [from, to] = credentialPart(kind, value, client);
    return to > from ? maskCredential(value) : redactText(value);
}

// --- records ----------------------------------------------------------------------------------------------------

enum class Mode { Plain, Secret, Headers, HeaderValue, Session };

// The fields that hold a harness's session ids (a call's via, a finding's editors, a subagent record, the session that
// began a derived artifact)
bool sessionField(const QString &key) {
    static const QSet<QString> names{"session", "parent_session", "child_session", "editor_sessions", "begun_session"};
    return names.contains(key.toLower());
}

// What such a field holds that is no credential: a harness session id, a case id (an emulator session is its artifact,
// D-0012) or a few short plain words (frida.stop's session=frida-trace); a word long enough to be a random token is not
bool sessionIdentifier(const QString &v) {
    static const QRegularExpression re("^(?:[EDFT]-\\d{1,9}|[a-z]{1,16}(?:-[a-z]{1,16}){0,3})$");
    return harnessSessionId(v) || re.match(v).hasMatch();
}

Mode modeFor(const QString &key, const QJsonValue &v) {
    if (key.isEmpty()) return Mode::Plain;
    if (sessionField(key)) return Mode::Session;
    // an opencode session id under the harness's own names (sessionID, parentID): an identifier, whatever the key says
    if (v.isString() && opencodeSessionId(v.toString())) return Mode::Plain;
    if (headersName(key)) return Mode::Headers;
    // a case's scope holds {"authorization": {"authorized_by", "reference", ...}}: the legal authorization, which
    // custody must keep; an HTTP Authorization is a string
    if (key.compare("authorization", Qt::CaseInsensitive) == 0 && v.isObject()) return Mode::Plain;
    return sensitiveName(key) ? Mode::Secret : Mode::Plain;
}

// ["Authorization", "Bearer x"]: one header as a pair, the way Frida's observe-http and the capture addon write them
bool headerPair(const QJsonArray &a) {
    static const QRegularExpression token("^[A-Za-z0-9!#$%&'*+.^_`|~-]{1,256}$");
    return a.size() == 2 && a[0].isString() && !a[1].isArray() && !a[1].isObject() && token.match(a[0].toString()).hasMatch();
}

// [["Authorization", "Bearer x"], ["Accept", "*/*"]] under a key that does not say headers: a list of pairs that
// names a credential header is a header list all the same
bool headerPairList(const QJsonArray &a) {
    if (a.isEmpty()) return false;
    bool credential = false;
    for (const QJsonValue &e : a) {
        if (!e.isArray() || !headerPair(e.toArray())) return false;
        const QString n = e.toArray()[0].toString();
        credential |= !n.startsWith('-') && sensitiveName(n);
    }
    return credential;
}

QJsonValue walk(const QJsonValue &v, Mode mode, const QString &name) {
    if (v.isArray()) {
        const QJsonArray in = v.toArray();
        if (mode == Mode::Headers && headerPair(in)) return QJsonArray{in[0], walk(in[1], Mode::HeaderValue, in[0].toString())};
        if (mode == Mode::Plain && headerPairList(in)) {
            // only the credentials' values are masked: the other pairs may not be headers at all
            QJsonArray a;
            for (const QJsonValue &e : in) {
                const QJsonArray pair = e.toArray();
                const QString n = pair[0].toString();
                a << (!n.startsWith('-') && sensitiveName(n) ? QJsonArray{pair[0], walk(pair[1], Mode::HeaderValue, n)} : walk(pair, Mode::Plain, name));
            }
            return a;
        }
        // ["Authorization", "Bearer x"] on its own: the scheme says the value is a credential
        if (mode == Mode::Plain && headerPair(in) && in[1].isString() && schemeValue(in[1].toString()))
            return QJsonArray{in[0], maskCredential(in[1].toString())};
        // a list of strings may be a command ("argv": ["curl", "-u", "lab:pass"]): a flag's value is the next one
        if (mode == Mode::Plain && in.size() > 1 && std::all_of(in.begin(), in.end(), [](const QJsonValue &e) { return e.isString(); })) {
            QStringList list;
            for (const QJsonValue &e : in) list << e.toString();
            return QJsonArray::fromStringList(redactArgv(list));
        }
        QJsonArray a;
        for (const QJsonValue &e : in) a << walk(e, mode, name);
        return a;
    }
    if (v.isObject()) {
        const QJsonObject o = v.toObject();
        QJsonObject r;
        switch (mode) {
        case Mode::Plain:
            for (auto it = o.begin(); it != o.end(); ++it) r[it.key()] = walk(it.value(), modeFor(it.key(), it.value()), it.key());
            return r;
        case Mode::Secret:
        case Mode::Session:
            for (auto it = o.begin(); it != o.end(); ++it) r[it.key()] = walk(it.value(), Mode::Secret, it.key());
            return r;
        case Mode::Headers:
            // [{"name": "Cookie", "value": "..."}] (HAR), or {"Cookie": "..."}
            if (o["name"].isString() && o.contains("value")) {
                r = o;
                r["value"] = walk(o["value"], Mode::HeaderValue, o["name"].toString());
                return r;
            }
            for (auto it = o.begin(); it != o.end(); ++it) r[it.key()] = walk(it.value(), Mode::HeaderValue, it.key());
            return r;
        case Mode::HeaderValue:
            return walk(v, plainHeader(name) ? Mode::Plain : Mode::Secret, name);
        }
    }
    if (v.isString()) {
        const QString s = v.toString();
        switch (mode) {
        case Mode::Plain: return schemeValue(s) ? maskCredential(s) : redactText(s);
        case Mode::Secret: return maskCredential(s);
        case Mode::Headers: return redactHeaders(s);
        case Mode::HeaderValue: return headerValue(name, s);
        case Mode::Session: return sessionIdentifier(s) ? QJsonValue(s) : QJsonValue(maskCredential(s));
        }
    }
    if (v.isDouble() && (mode == Mode::Secret || mode == Mode::Session || (mode == Mode::HeaderValue && !plainHeader(name))))
        return mask(QString::number(v.toDouble(), 'g', 17));
    return v;
}

} // namespace

// --- public -----------------------------------------------------------------------------------------------------

double entropy(const QString &s) {
    if (s.isEmpty()) return 0;
    QHash<QChar, int> counts;
    for (const QChar c : s) ++counts[c];
    double h = 0;
    for (const int n : std::as_const(counts)) {
        const double p = double(n) / s.size();
        h -= p * std::log2(p);
    }
    return h;
}

KeyScope::KeyScope(const QByteArray &key, Register *reg) : m_previous(t_key), m_previousRegister(t_register) {
    // the register belongs to the key it was made under: another key without one has none
    t_register = reg ? reg : key == t_key ? t_register : nullptr;
    t_key = key;
}
KeyScope::~KeyScope() {
    t_key = m_previous;
    t_register = m_previousRegister;
}

Examining::Examining(const QString &given) : m_previous(t_examining), m_previousGiven(t_given), m_given(given) {
    t_examining = true;
    t_given = &m_given;
}
Examining::~Examining() {
    t_examining = m_previous;
    t_given = m_previousGiven;
}

void Register::insert(quint64 fingerprint, int length, bool found) {
    m_entries[{fingerprint, length}] = found;
    if (!m_lengths.contains(length)) {
        m_lengths << length;
        std::sort(m_lengths.begin(), m_lengths.end());
    }
}

void Register::read(const QByteArray &lines) {
    static const QRegularExpression line("^([0-9a-f]{16}) (\\d{1,3}) (found|given)$");
    static const QRegularExpression prefix("^([0-9a-f]{16}) (\\d{1,3}) prefix ([0-9a-f]{16}) (\\d{1,3})$");
    for (const QByteArray &l : lines.split('\n')) {
        const QString text = QString::fromLatin1(l.trimmed());
        const auto m = line.match(text);
        if (!m.hasMatch()) {
            const auto p = prefix.match(text);
            if (p.hasMatch())
                insertPrefix(p.captured(1).toULongLong(nullptr, 16), p.captured(2).toInt(), p.captured(3).toULongLong(nullptr, 16), p.captured(4).toInt());
            continue;
        }
        const int length = m.captured(2).toInt();
        if (length < 8 || length > 512) continue;
        const bool found = m.captured(3) == "found";
        const quint64 fp = m.captured(1).toULongLong(nullptr, 16);
        if (lookup(fp, length) >= (found ? 2 : 1)) continue;
        insert(fp, length, found);
    }
}

QByteArray Register::takeAdded() { return std::exchange(m_added, QByteArray()); }

int Register::lookup(quint64 fingerprint, int length) const {
    const auto it = m_entries.constFind({fingerprint, length});
    return it == m_entries.constEnd() ? 0 : *it ? 2 : 1;
}

int Register::lookup(const QString &fingerprint, int length) const {
    bool ok = false;
    const quint64 fp = fingerprint.toULongLong(&ok, 16);
    return ok && fingerprint.size() == 16 ? lookup(fp, length) : 0;
}

bool Register::add(const QString &fingerprint, int length, bool found) {
    bool ok = false;
    const quint64 fp = fingerprint.toULongLong(&ok, 16);
    if (!ok || fingerprint.size() != 16 || lookup(fp, length) >= (found ? 2 : 1)) return false;
    insert(fp, length, found);
    m_added += (fingerprint + ' ' + QString::number(length) + (found ? " found\n" : " given\n")).toLatin1();
    return true;
}

qsizetype Register::foundCount() const { return std::count(m_entries.cbegin(), m_entries.cend(), true); }

bool Register::insertPrefix(quint64 prefixFp, int prefixLength, quint64 valueFp, int valueLength) {
    if (prefixLength < 8 || prefixLength > 64 || valueLength <= prefixLength || valueLength > 512) return false;
    QList<QPair<quint64, int>> &values = m_prefixes[{prefixFp, prefixLength}];
    if (values.contains(qMakePair(valueFp, valueLength))) return false;
    values << qMakePair(valueFp, valueLength);
    ++m_prefixCount;
    if (!m_prefixLengths.contains(prefixLength)) {
        m_prefixLengths << prefixLength;
        std::sort(m_prefixLengths.begin(), m_prefixLengths.end());
    }
    return true;
}

bool Register::addPrefix(quint64 prefixFp, int prefixLength, quint64 valueFp, int valueLength) {
    if (!insertPrefix(prefixFp, prefixLength, valueFp, valueLength)) return false;
    const auto hex = [](quint64 v) { return QString::number(v, 16).rightJustified(16, '0'); };
    m_added += QString("%1 %2 prefix %3 %4\n").arg(hex(prefixFp)).arg(prefixLength).arg(hex(valueFp)).arg(valueLength).toLatin1();
    return true;
}

QList<QPair<quint64, int>> Register::withPrefix(quint64 prefixFp, int prefixLength) const { return m_prefixes.value({prefixFp, prefixLength}); }

namespace {

// The part of a value that every value of its format shares: its fingerprinted prefix starts after it
int publicPart(QStringView v) {
    static const QList<QPair<QString, int>> formats = {
        {"github_pat_", 11}, {"sk-ant-api03-", 13}, {"sk_live_", 8}, {"sk_test_", 8}, {"rk_live_", 8}, {"rk_test_", 8}, {"pk_live_", 8},
        {"pk_test_", 8},     {"sk-proj-", 8},       {"glpat-", 6},   {"xoxb-", 5},    {"xoxp-", 5},    {"xoxa-", 5},    {"xoxr-", 5},
        {"xoxs-", 5},        {"AKIA", 4},           {"ASIA", 4},     {"AGPA", 4},     {"AIDA", 4},     {"AROA", 4},     {"ANPA", 4},
        {"ANVA", 4},         {"AIza", 4},           {"ghp_", 4},     {"gho_", 4},     {"ghu_", 4},     {"ghs_", 4},     {"ghr_", 4},
        {"sk-", 3},
    };
    for (const auto &[start, n] : formats)
        if (v.startsWith(start)) return n;
    return 0;
}

} // namespace

int prefixLength(const QString &value) {
    // a JWT starts with its header, the same in many tokens
    if (value.startsWith(QLatin1String("eyJ"))) return 0;
    // at least 8 characters, and at least 4 of the value's own past the part its format shares
    const int shared = publicPart(value);
    const int n = std::max(8, shared + 4);
    if (value.size() <= n) return 0;
    const QStringView part = QStringView(value).left(n);
    // a value that starts like a word ("password2024!") would mask the word wherever it is written
    if (shared == 0 && wordLike(part)) return 0;
    int run = 0, longest = 0;
    for (const QChar c : part) {
        if (wordBreak(c)) return 0;
        run = wordJoint(c) ? 0 : run + 1;
        longest = std::max(longest, run);
    }
    return longest >= kRun ? n : 0;
}

quint64 prefixFingerprint(QStringView part) {
    const QByteArray &key = t_key.isEmpty() ? processKey() : t_key;
    return qFromBigEndian<quint64>(QMessageAuthenticationCode::hash(prefixTag() + part.toUtf8(), key, QCryptographicHash::Sha256).constData());
}

const Register *registerInForce() { return t_register; }

QList<RegisterHit> registeredIn(const QString &text, bool foundOnly) {
    QList<RegisterHit> out;
    QSet<QPair<int, quint64>> whole;
    scanRegister(text, foundOnly, true, [&](int start, int end, quint64 fp, int length, bool prefix) {
        // a word that is a whole value is not also its prefix
        if (prefix && whole.contains({start, fp})) return;
        if (!prefix) whole.insert({start, fp});
        out << RegisterHit{start, end - start, QString::number(fp, 16).rightJustified(16, '0'), length, prefix};
    });
    return out;
}

QStringList foundCredentials(const QString &text) {
    QList<Span> spans;
    // a prefix is no credential: what carries one is a request that uses it
    registerSpans(text, spans, true, false);
    QStringList out;
    for (const Span &s : std::as_const(spans)) {
        const QString m = maskValue(text.mid(s.start, s.end - s.start), false);
        if (!out.contains(m)) out << m;
    }
    return out;
}

bool harnessSessionId(QStringView value) {
    static const QRegularExpression uuid("^[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}$");
    return opencodeSessionId(value) || uuid.matchView(value).hasMatch();
}

QString fingerprint(const QString &value) {
    const QByteArray &key = t_key.isEmpty() ? processKey() : t_key;
    return QString::fromLatin1(QMessageAuthenticationCode::hash(value.toUtf8(), key, QCryptographicHash::Sha256).toHex().left(16));
}

QString mask(const QString &value) { return maskValue(value, true); }

bool sensitiveName(const QString &name) {
    const QString lower = name.trimmed().toLower();
    // handshake and CORS headers name credentials without holding any
    if (lower.startsWith("sec-") || lower.startsWith("access-control-")) return false;
    static const QSet<QString> words{"authorization", "auth", "authn", "authz", "cookie", "cookies", "key", "apikey", "password",
                                     "passwd", "pass", "pwd", "passphrase", "secret", "secrets", "token", "tokens", "credential",
                                     "credentials", "creds", "session", "sessionid", "bearer", "csrf", "xsrf", "signature", "sig"};
    static const QStringList parts{"passw", "secret", "token", "apikey", "cookie", "session", "sessid", "credential", "bearer",
                                   "authorization", "privatekey", "accesskey", "csrf", "xsrf"};
    const QStringList tokens = nameTokens(name);
    // a name that ends in what it describes of a credential holds that, not the credential: "signature_files"
    // (META-INF/CERT.SF), "token_type", "password_file", "key_size", "cookie_names", "signature_algorithm"
    static const QSet<QString> about{"file", "files", "path", "paths", "dir", "dirs", "name", "names", "type", "types", "count", "length",
                                     "size", "format", "mode", "scheme", "schemes", "version", "versions", "algorithm", "algorithms",
                                     "alg", "url", "uri", "endpoint", "expiry", "expires", "ttl", "lifetime", "jar", "env", "var"};
    if (tokens.size() > 1 && about.contains(tokens.last())) return false;
    for (const QString &t : tokens) {
        if (words.contains(t)) return true;
        for (const QString &p : parts)
            if (t.contains(p)) return true;
    }
    const QString joined = tokens.join(QString());   // api_key, x-api-key, private_key
    for (const QString &p : parts)
        if (joined.contains(p)) return true;
    return false;
}

QList<Hit> addresses(const QString &text, int maxHits) {
    struct Found { int offset, length; QString kind; };
    QList<Found> found;
    for (auto it = urlRe().globalMatch(text); it.hasNext();) {
        const auto m = it.next();
        const int n = urlLength(m.captured(1));
        if (n > 0) found << Found{int(m.capturedStart(1)), n, "url"};
    }
    for (auto it = pathRe().globalMatch(text); it.hasNext();) {
        const auto m = it.next();
        if (looksLikeApiPath(m.captured(1))) found << Found{int(m.capturedStart(1)), int(m.capturedLength(1)), "endpoint"};
    }
    for (auto it = ipRe().globalMatch(text); it.hasNext();) {
        const auto m = it.next();
        const QString ip = m.captured(1);
        if (ip.startsWith("0.") || ip == "255.255.255.255") continue;
        // version numbers ("1.2.3.4") inside identifiers are common; require a non-identifier neighbour
        const int s = int(m.capturedStart(1)), e = int(m.capturedEnd(1));
        if ((s > 0 && (text[s - 1].isLetterOrNumber() || text[s - 1] == '.')) || (e < text.size() && (text[e] == '.' || text[e].isLetter()))) continue;
        found << Found{s, e - s, "ip"};
    }
    std::stable_sort(found.begin(), found.end(), [](const Found &a, const Found &b) { return a.offset < b.offset; });
    QList<Hit> hits;
    QSet<QString> seen;
    LineIndex idx(text);
    for (const Found &f : std::as_const(found)) {
        if (hits.size() >= maxHits) break;
        QString value = text.mid(f.offset, f.length);
        if (f.kind != "ip") {
            // the value is one address, so addressSpans reads every name=value in it (";jsessionid=..." included)
            // and ends each value where the address's syntax ends it, as redactText and Web::shownUrl do: an
            // assignment read across it would run into the next segment ("/cart;jsessionid=X/checkout")
            QList<Span> spans;
            addressSpans(value, 0, int(value.size()), spans);
            secretSpans(value, spans);
            value = applySpans(value, spans);
        }
        const QString key = f.kind + '\x1f' + value;
        if (seen.contains(key)) continue;
        seen.insert(key);
        Hit h;
        h.kind = f.kind;
        h.value = value;
        h.offset = f.offset;
        h.length = f.length;
        idx.at(f.offset, &h.line, &h.column);
        hits << h;
    }
    return hits;
}

QList<Hit> secrets(const QString &text, int maxHits) {
    const QList<SecretRule> &rules = secretRules();
    QList<Hit> hits;
    LineIndex idx(text);
    for (const SecretMatch &f : secretMatches(text, false)) {
        if (hits.size() >= maxHits) break;
        const QString clear = text.mid(f.offset, f.length);
        Hit h;
        h.kind = "secret";
        h.rule = rules[f.rule].name;
        h.value = mask(clear);
        h.fingerprint = fingerprint(clear);
        h.sha256 = sha256Hex(clear.toUtf8());
        h.offset = f.offset;
        h.length = f.length;
        idx.at(f.offset, &h.line, &h.column);
        hits << h;
    }
    return hits;
}

QString redact(const QString &text, int *count) {
    QList<Span> spans;
    secretSpans(text, spans);
    return applySpans(text, spans, count);
}

QString redactText(const QString &text, int *count) {
    if (count) *count = 0;
    if (text.isEmpty()) return text;
    QList<Span> spans, addresses;
    for (auto it = urlRe().globalMatch(text); it.hasNext();) {
        const auto m = it.next();
        const int a = int(m.capturedStart(1)), e = a + urlLength(m.captured(1));
        addressSpans(text, a, e, spans);
        addresses << Span{a, e};
    }
    // a relative address with a query, on its own ("/api/login?password=...")
    if (text.startsWith('/') && text.contains('?') && !text.contains(QRegularExpression("\\s"))) {
        addressSpans(text, 0, int(text.size()), spans);
        addresses << Span{0, int(text.size())};
    }
    userinfoSpans(text, spans);
    // a name=value inside an address is read by addressSpans, whose value ends where the address's syntax ends it
    // ("/cart;jsessionid=A1B2/checkout" keeps "/checkout", as Web::shownUrl does); one before it ("password=https://...")
    // is an assignment
    QList<Span> assigned;
    assignmentSpans(text, true, assigned);
    for (const Span &s : std::as_const(assigned)) {
        bool inside = false;
        for (const Span &a : std::as_const(addresses)) inside = inside || (s.start > a.start && s.start < a.end);
        if (!inside) spans << s;
    }
    flagSpans(text, spans);
    schemeSpans(text, spans);
    // what these rules mask because of where a value stands, they do not mask where an agent wrote a placeholder
    // ("lumen_sid=<masked, fp a6ffe03a>; Path=/", "token=Zq…(fp f63f1d00)"); what stands beside one is masked on its own
    if (!spans.isEmpty()) {
        const QList<Span> holders = placeholderSpans(text);
        if (!holders.isEmpty()) spans = outsideMasks(text, mergeSpans(spans), holders);
    }
    secretSpans(text, spans);
    registerSpans(text, spans);
    return applySpans(text, spans, count);
}

QString redactWritten(const QString &text, bool foundOnly, QStringList *masked) {
    if (text.isEmpty()) return text;
    QList<Span> spans;
    secretSpans(text, spans, true);
    registerSpans(text, spans, foundOnly);
    if (spans.isEmpty()) return text;
    QStringList made;
    const QString out = applySpans(text, spans, nullptr, &made);
    if (masked) *masked << made;
    if (t_written)
        for (const QString &m : std::as_const(made))
            if (!t_written->contains(m)) *t_written << m;
    return out;
}

QJsonValue redactWrittenJson(const QJsonValue &value, bool foundOnly, QStringList *masked) {
    if (value.isString()) return redactWritten(value.toString(), foundOnly, masked);
    if (value.isArray()) {
        QJsonArray a;
        for (const QJsonValue &x : value.toArray()) a << redactWrittenJson(x, foundOnly, masked);
        return a;
    }
    if (value.isObject()) {
        QJsonObject o = value.toObject();
        for (auto it = o.begin(); it != o.end(); ++it) it.value() = redactWrittenJson(it.value(), foundOnly, masked);
        return o;
    }
    return value;
}

WrittenMasks::WrittenMasks() : m_previous(t_written) { t_written = &m_masks; }
WrittenMasks::~WrittenMasks() {
    if (m_previous)
        for (const QString &m : std::as_const(m_masks))
            if (!m_previous->contains(m)) *m_previous << m;
    t_written = m_previous;
}

QStringList WrittenMasks::fingerprints() const {
    static const QRegularExpression fp("fp ([0-9a-f]{8})\\)$");
    QStringList out;
    for (const QString &m : m_masks) {
        const QString f = fp.match(m).captured(1);
        if (!f.isEmpty() && !out.contains(f)) out << f;
    }
    return out;
}

QString redactCommandLine(const QString &command, int *count) { return redactText(command, count); }

QStringList redactArgv(const QStringList &argv) {
    QStringList out;
    Client client = Client::None;
    FlagValue pending = FlagValue::None;
    for (const QString &a : argv) {
        if (pending != FlagValue::None) {
            out << flagArgument(pending, a, client);
            pending = FlagValue::None;
            continue;
        }
        if (const Client c = clientOf(a); c != Client::None) client = c;
        const FlagUse use = a.startsWith('-') ? classifyFlag(a, client) : FlagUse{};
        if (use.kind == FlagValue::None) {
            out << redactText(a);
        } else if (use.value < 0) {
            out << a;
            pending = use.kind;
        } else {
            out << a.left(use.value) + flagArgument(use.kind, a.mid(use.value), client);
        }
    }
    return out;
}

QString redactHeaders(const QString &lines) {
    static const QRegularExpression header("^([ \\t]*)([A-Za-z0-9!#$%&'*+.^_`|~-]+)([ \\t]*:[ \\t]*)(.*?)(\\r?)$");
    QStringList out;
    for (const QString &line : lines.split('\n')) {
        const auto m = header.match(line);
        if (!m.hasMatch()) out << (schemeValue(line) ? maskCredential(line) : redactText(line));   // a header's value alone
        else out << m.captured(1) + m.captured(2) + m.captured(3) + headerValue(m.captured(2), m.captured(4)) + m.captured(5);
    }
    return out.join('\n');
}

QJsonValue redactJson(const QJsonValue &value, const QString &key) { return walk(value, modeFor(key, value), key); }

QString pathTemplate(const QString &path) {
    static const QRegularExpression uuid("^[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}$");
    static const QRegularExpression number("^-?\\d+$");
    static const QRegularExpression hex("^[0-9a-fA-F]{16,}$");
    static const QRegularExpression date("^\\d{4}-\\d{2}-\\d{2}(?:T[\\d:.]+Z?)?$");
    static const QRegularExpression token("^[A-Za-z0-9_-]{20,}$");
    static const QRegularExpression email("^[^@/]+@[^@/]+\\.[a-z]{2,}$", QRegularExpression::CaseInsensitiveOption);
    const QString p = path.section('?', 0, 0).section('#', 0, 0);
    QStringList segs = p.split('/');
    for (QString &s : segs) {
        if (s.isEmpty()) continue;
        if (uuid.match(s).hasMatch()) s = "{uuid}";
        else if (number.match(s).hasMatch()) s = "{id}";
        else if (date.match(s).hasMatch()) s = "{date}";
        else if (email.match(s).hasMatch()) s = "{email}";
        else if (hex.match(s).hasMatch()) s = "{hex}";
        else if (token.match(s).hasMatch() && entropy(s) > 3.5 && s.contains(QRegularExpression("\\d")) && s.contains(QRegularExpression("[A-Za-z]"))) s = "{token}";
    }
    return segs.join('/');
}

QJsonObject toJson(const Hit &h) {
    QJsonObject o{{"kind", h.kind}, {"value", h.value}, {"line", h.line}, {"column", h.column}};
    if (!h.rule.isEmpty()) o["rule"] = h.rule;
    if (!h.fingerprint.isEmpty()) o["fingerprint"] = h.fingerprint;
    return o;
}

QJsonArray toJson(const QList<Hit> &hits) {
    QJsonArray a;
    for (const Hit &h : hits) a << toJson(h);
    return a;
}

} // namespace Fx::Patterns
