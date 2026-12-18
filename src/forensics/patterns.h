#pragma once
#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QString>
#include <QStringList>

// What examiners look for in text pulled from evidence (JavaScript bundles, decompiled sources, resources, strings of
// binaries): addresses the target talks to, and values that look like credentials. One set of rules for every adapter.
// Nothing here returns a credential in clear: secrets come back masked, addresses without their user info and with
// their query and fragment values masked, and the masks carry a keyed fingerprint, not a hash anyone could test
// guesses against.
namespace Fx::Patterns {

struct Hit {
    QString kind;      // url, endpoint, host, ip, secret
    QString rule;      // for secrets: aws-access-key, jwt, private-key, ...
    QString value;     // secrets: masked (see mask()); addresses: sanitized (no user info, query and fragment values masked)
    QString fingerprint;   // secrets: the keyed fingerprint of the clear value (see fingerprint()), to correlate it across files
    // The plain SHA-256 of the clear value, for matching inside this process only: toJson() never writes it, because
    // with the length and leading characters it lets a guessable value be recovered offline. Use offset and length.
    QString sha256;
    int line = 0;      // 1-based; 0 when unknown
    int column = 0;    // 1-based
    int offset = -1;   // where the match starts in the scanned text, in UTF-16 code units (QString positions)
    int length = 0;    // its length in the scanned text (a private key: the whole block, up to its END line)
};

// URLs (http, https, ws, wss), API-looking paths ("/api/v1/users/{id}"), hosts and IPv4 addresses in text. URL user
// info becomes "***", every query and fragment value is masked (the names stay), and whatever the secret rules find
// in what is left is masked too.
QList<Hit> addresses(const QString &text, int maxHits = 5000);
// Values that look like credentials (AWS and Google keys, Stripe, Slack, GitHub tokens, private keys, JWTs, and
// high-entropy values assigned to names such as secret, token, password, api_key). Values come back masked.
QList<Hit> secrets(const QString &text, int maxHits = 1000);
// The text with every value secrets() finds replaced by its mask (overlapping finds become one); count: how many
// values were replaced. Text without secrets comes back unchanged, and so do masks already in it (see redactText).
QString redact(const QString &text, int *count = nullptr);
// A copy of a record (method parameters for the custody log, a tool's options) with credentials masked, at any depth:
// values under names that say they hold one (authorization, cookie, set-cookie, auth, api_key, apikey, key, password,
// passwd, pass, pwd, secret, token, credential, session, bearer, ...); header values under a name ending in header or
// headers, given as lines, {name: value}, {name, value} objects or [name, value] pairs (the names stay; values of
// headers known to carry no credential, such as Accept or User-Agent, are only redacted like text); "Name: value"
// lines whose name says it holds a credential; URL user info and query values; the values of credential flags in an
// array of strings read as a command (see redactArgv); and whatever redactText finds in any string. key: the name the
// value sits under, if any. An object under "authorization" is the legal authorization of a case, not an HTTP
// credential, and is kept, and so is a harness session id (harnessSessionId) under session, parent_session,
// child_session or editor_sessions: an identifier (any other value there is masked). Redacting a record twice gives
// the same record.
QJsonValue redactJson(const QJsonValue &value, const QString &key = {});
// One string redacted as redactJson does for a string under a name that says nothing: values after names that say
// they hold a credential ("Authorization: ...", "password=...", "\"token\": \"...\""), URL user info and query values,
// the values of credential flags in command lines (curl -u/-U/-b/-H, wget --user/--password, --cookie,
// --oauth2-bearer, --password, -storepass, the values of -H/--header lines other than plain headers such as Accept),
// and whatever secrets() finds. Unquoted values that are code rather than data (a type in demangled C++ such as
// "_Key = unsigned", a declaration such as "token: string", a placeholder such as "${TOKEN}") stay. Masks already in
// the text ("<lead>…(N chars, fp XXXXXXXX)") stay as they are, so redacting twice gives the same string; what sits
// next to one is still masked on its own. count: how many values were masked or replaced by "***" (masks already
// there are not counted).
QString redactText(const QString &text, int *count = nullptr);
// Text an agent wrote into the case (a finding and its review, a task, a timeline entry, the case's title and
// conclusion, an artifact's summary), when it is stored and when the report prints it: only what is certainly a
// credential is masked: the values of the case's register in force (see Register; foundOnly: only those found in
// evidence) and the formats secrets() knows by themselves (cloud and API keys, tokens, JWTs, private keys, user:password@
// in an address), never what redactText's other rules mask because of where a value stands (after a credential name,
// in a header, in a query), which would mask the placeholders agents write ("<masked, fp a6ffe03a>", "token=Zq…(fp
// f63f1d00)"). Masks already in the text stay as they are. masked: the masks made, appended.
QString redactWritten(const QString &text, bool foundOnly = false, QStringList *masked = nullptr);
// The same for every string of a record, at any depth
QJsonValue redactWrittenJson(const QJsonValue &value, bool foundOnly = false, QStringList *masked = nullptr);
// While it lives, what redactWritten masks on this thread is kept here (and passed on to an enclosing one): the
// dispatcher tells the caller what was masked in what it wrote
class WrittenMasks {
public:
    WrittenMasks();
    ~WrittenMasks();
    WrittenMasks(const WrittenMasks &) = delete;
    WrittenMasks &operator=(const WrittenMasks &) = delete;
    const QStringList &masks() const { return m_masks; }
    QStringList fingerprints() const;   // the 8 hex digits of each mask's fingerprint
    void discard() { m_masks.clear(); }   // nothing to pass on (the report says where it masked in its own way)

private:
    QStringList m_masks;
    QStringList *m_previous;
};
// A command line given as one string (sh -c, adb shell, a line typed into a pane). The same as redactText, which reads
// credential flags wherever they appear; named for callers that hold a command.
QString redactCommandLine(const QString &command, int *count = nullptr);
// An argument list (the program first) for a record: the values of credential flags masked, whether attached
// ("--password=x", curl's "-uuser:pass") or in the next argument, every argument redacted as text. Short flags count
// only after an HTTP client that gives them that meaning (curl -u/-U/-b/-H, HTTPie and xh -a); -u, -b or -p of other
// tools stay. Values that only point at a credential (env:NAME, file:path, fd:N, stdin, "@file" headers) stay.
QStringList redactArgv(const QStringList &argv);
// Header lines ("Name: value", one per line): every name stays; values are masked, except those of headers known to
// carry no credential (Accept, User-Agent, Content-Type, ...), which are only redacted as text
QString redactHeaders(const QString &lines);
// Does this name (a JSON key, a header, an environment variable: api_key, X-Api-Token, AWS_SECRET_ACCESS_KEY) say
// that its value is a credential?
bool sensitiveName(const QString &name);

// "AKIA…(20 chars, fp 3f2a9c1b)": enough to recognise a value, never enough to use it. Leading characters: 4 from 20
// characters on, 2 from 12, 1 from 8, none below.
QString mask(const QString &value);
// HMAC-SHA256 of the value under the current key (see KeyScope), as 16 hex digits. The same value has the same
// fingerprint under the same key, so it can be followed across files and tools; without the key it says nothing.
QString fingerprint(const QString &value);

// The values a case's redaction has masked, by their keyed fingerprint (16 hex digits of fingerprint()) and length,
// never the values: the case keeps it in .nebula/register (Case::Redaction). While a KeyScope with a register is in
// force, every value mask() hides that could be a credential is added to it: one word (no spaces, quotes, brackets,
// '|', ',', ';', '&' or '\') of 8 to 512 characters that reads as a credential (a digit, one of . _ ~ + / =, mixed
// case, or 24 characters or more), holds four characters in a row that are no punctuation (= : / . @ + # ? ! $ % ^ *
// ~ -) and is no repetition (2.5 bits of entropy a character), not only digits, not shaped like a SHA-1, SHA-256 or
// SHA-512 (the case's own hashes) and not a harness session id. A query value masked only because custody masks every query value
// is not added. And redactText masks every word, or part of a word between punctuation ("TOKEN=<value>",
// "a|<value>|b"), whose fingerprint is in it: a value masked once, by a scanner in evidence or as a credential in a
// step's parameters, is masked again where no rule recognises it (a command an agent ran, a list in a script). A value
// masked while examining evidence (see Examining) is marked found: a credential found in evidence, which web.acquire
// does not send (see foundCredentials).
//
// A value found in evidence also leaves its prefix: the keyed fingerprint of its first characters (see prefixLength),
// with the value's own fingerprint and length, never the characters. redactText and redactWritten then mask a word, or
// a part of one after punctuation, that starts with those characters (8 or more of them; the whole of the word or
// part is masked): what an agent types to look for a value without typing all of it (grep -c 'AKIACODEEXA'). To keep
// that from masking ordinary text, the prefix holds at least 4 characters past the part every value of a format
// shares (sk_live_, github_pat_, glpat-, ...), no prefix is kept for a JWT (its first part is a header, the same in many
// tokens) or for a value that starts like a word (lowercase letters, or a capital and lowercase letters), and a word or
// part that reads as one is never masked as a prefix.
class Register {
public:
    // Adds the entries of a register file ("<fingerprint> <length> found|given" lines, and "<prefix fingerprint>
    // <prefix length> prefix <fingerprint> <length>" lines; anything else is skipped). An entry known as given and read
    // as found becomes found.
    void read(const QByteArray &lines);
    // The lines of the entries added (or turned found) since the last call, to append to the file
    QByteArray takeAdded();
    bool isEmpty() const { return m_entries.isEmpty(); }
    qsizetype size() const { return m_entries.size(); }
    qsizetype foundCount() const;
    qsizetype prefixCount() const { return m_prefixCount; }
    // 0: unknown, 1: masked, 2: masked and found in evidence
    int lookup(const QString &fingerprint, int length) const;
    int lookup(quint64 fingerprint, int length) const;   // the fingerprint's 16 hex digits as a number
    bool add(const QString &fingerprint, int length, bool found);
    const QList<int> &lengths() const { return m_lengths; }
    // The prefix of a found value: prefixFp is prefixFingerprint() of its first prefixLength characters
    bool addPrefix(quint64 prefixFp, int prefixLength, quint64 valueFp, int valueLength);
    // The values (fingerprint, length) whose first prefixLength characters have this prefix fingerprint
    QList<QPair<quint64, int>> withPrefix(quint64 prefixFp, int prefixLength) const;
    const QList<int> &prefixLengths() const { return m_prefixLengths; }

private:
    void insert(quint64 fingerprint, int length, bool found);
    bool insertPrefix(quint64 prefixFp, int prefixLength, quint64 valueFp, int valueLength);
    QHash<QPair<quint64, int>, bool> m_entries;   // (fingerprint, length) -> found
    QList<int> m_lengths;                         // sorted, distinct
    QHash<QPair<quint64, int>, QList<QPair<quint64, int>>> m_prefixes;   // (prefix fingerprint, its length) -> values
    QList<int> m_prefixLengths;                                          // sorted, distinct
    qsizetype m_prefixCount = 0;
    QByteArray m_added;
};

// How many leading characters of a value found in evidence its prefix entry fingerprints: 8, or 4 past the part every
// value of its format shares when that is longer (sk_live_..., github_pat_...); 0 when it keeps none (no longer than
// that, a JWT, a value that starts like a word)
int prefixLength(const QString &value);
// The keyed fingerprint of a value's first characters, as the register keeps it: never equal to fingerprint() of the
// same characters (the input is marked as a prefix), so a prefix never passes for a value
quint64 prefixFingerprint(QStringView part);

// Where values of the register in force appear in text, as redactText reads it (words, and parts of a word between
// punctuation), never the text itself: the value's fingerprint (16 hex digits, as masks show the first 8) and length,
// and whether the text holds only a prefix of it. foundOnly: only values found in evidence.
struct RegisterHit {
    int offset = 0, length = 0;   // in text
    QString fingerprint;
    int valueLength = 0;
    bool prefix = false;
};
QList<RegisterHit> registeredIn(const QString &text, bool foundOnly);
// The register in force on this thread (see KeyScope), or null
const Register *registerInForce();

// Sets the fingerprint key for this thread while it lives (the dispatcher uses a random key kept with each case, so
// fingerprints agree across the calls of one case), and the case's register of masked values (Register; a scope with
// the same key and none keeps the one in force); restores the previous ones when it ends. Without any, a random key
// made once per process is used: never a plain hash.
class KeyScope {
public:
    explicit KeyScope(const QByteArray &key, Register *reg = nullptr);
    ~KeyScope();
    KeyScope(const KeyScope &) = delete;
    KeyScope &operator=(const KeyScope &) = delete;

private:
    QByteArray m_previous;
    Register *m_previousRegister = nullptr;
};

// While it lives, what mask() adds to the register on this thread is marked found in evidence, except a value that
// given holds (the call's own parameters: a command the caller typed and the device echoed back is the caller's): the
// dispatcher sets it around the methods that examine evidence (web.bundle, apk.strings, native.triage, android.logcat,
// ...)
class Examining {
public:
    explicit Examining(const QString &given = {});
    ~Examining();
    Examining(const Examining &) = delete;
    Examining &operator=(const Examining &) = delete;

private:
    bool m_previous;
    const QString *m_previousGiven;
    QString m_given;
};

// The values of the register in force that are marked found in evidence and that text names (as words, the way
// redactText reads them), each masked; empty when there is no register
QStringList foundCredentials(const QString &text);

// A harness's session id (opencode: ses_ and 26 letters and digits; a UUID, as Claude Code's): an identifier that ties
// a custody entry to the harness's transcript, never masked, under the fields that hold one (session, parent_session,
// child_session, editor_sessions) or in text
bool harnessSessionId(QStringView value);

// Shannon entropy in bits per character
double entropy(const QString &s);
// "/users/123/orders/9f3e…" -> "/users/{id}/orders/{uuid}": numbers, UUIDs, hex, hashes and long tokens become placeholders
QString pathTemplate(const QString &path);

// {kind, value, line, column, rule?, fingerprint?}: never the plain sha256
QJsonObject toJson(const Hit &h);
QJsonArray toJson(const QList<Hit> &hits);

} // namespace Fx::Patterns
