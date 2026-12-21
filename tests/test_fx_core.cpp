// The shared core of the forensic layer: the pattern scanner and its redaction, running tools (timeouts, output,
// versions, overrides), the custody record of a run, and the commands typed into panes for every shell.
#include "forensics/case.h"
#include "forensics/fx.h"
#include "forensics/patterns.h"
#include "forensics/runner.h"
#include "platform.h"
#include "paths.h"
#include "testenv.h"
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>
#include <cstdio>
#ifndef Q_OS_WIN
#include <csignal>
#include <sys/types.h>
#endif

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)
#define CHECK_EQ(a, b) do { const QString _a = (a), _b = (b); if (_a != _b) { std::printf("FAIL %s:%d  [%s] != [%s]\n", __FILE__, __LINE__, qPrintable(_a), qPrintable(_b)); ++failures; } } while (0)
#define CHECK_THROWS(expr, needle) do { bool _t = false; try { expr; } catch (const Fx::Error &e) { _t = true; if (!e.message().contains(needle)) { std::printf("FAIL %s:%d  error [%s] lacks [%s]\n", __FILE__, __LINE__, qPrintable(e.message()), needle); ++failures; } } \
    if (!_t) { std::printf("FAIL %s:%d  %s did not throw\n", __FILE__, __LINE__, #expr); ++failures; } } while (0)
// none of the clear values may appear in the text
#define CHECK_HIDES(text, ...) do { const QString _t = (text); for (const char *_v : {__VA_ARGS__}) if (_t.contains(QString::fromUtf8(_v))) { std::printf("FAIL %s:%d  [%s] shows [%s]\n", __FILE__, __LINE__, qPrintable(_t), _v); ++failures; } } while (0)

using namespace Fx;
using Platform::ShellKind;

static void write(const QString &path, const QByteArray &data, bool executable = false) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly)) return;
    f.write(data);
    f.close();
    if (executable) QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
}

// A stand-in tool that prints `out` (and `err` on stderr) and exits with `code`: a sh script, or on Windows a .cmd (a
// program there needs an extension PATHEXT lists). Returns its path, the .cmd included.
static QString fakeTool(const QString &path, const QString &out, const QString &err = {}, int code = 0) {
    if (Platform::isWindows) {
        QByteArray s = "@echo off\r\n";
        if (!out.isEmpty()) s += "echo " + out.toUtf8() + "\r\n";
        if (!err.isEmpty()) s += "echo " + err.toUtf8() + " 1>&2\r\n";
        s += "exit /b " + QByteArray::number(code) + "\r\n";
        write(path + ".cmd", s, true);
        return path + ".cmd";
    }
    QByteArray s = "#!/bin/sh\n";
    if (!out.isEmpty()) s += "echo '" + out.toUtf8() + "'\n";
    if (!err.isEmpty()) s += "echo '" + err.toUtf8() + "' >&2\n";
    s += "exit " + QByteArray::number(code) + "\n";
    write(path, s, true);
    return path;
}

static QByteArray readAll(const QString &path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

static QString json(const QJsonValue &v) {
    return QString::fromUtf8(v.isObject() ? QJsonDocument(v.toObject()).toJson(QJsonDocument::Compact) : QJsonDocument(v.toArray()).toJson(QJsonDocument::Compact));
}

static QJsonObject lastEntry(Case &c, const QString &action) {
    QJsonObject found;
    for (const QJsonValue &v : c.custody())
        if (v.toObject()["action"].toString() == action) found = v.toObject();
    return found["details"].toObject();
}

// --- patterns ---------------------------------------------------------------------------------------------------

static void testPatterns() {
    using namespace Fx::Patterns;

    // masks: the length and a keyed fingerprint, fewer leading characters for short values
    CHECK(mask("abcdefghijklmnopqrstu").startsWith("abcd…(21 chars, fp "));
    CHECK(mask("abcdefghijklm").startsWith("ab…(13 chars, fp "));
    CHECK(mask("abcdefgh").startsWith("a…(8 chars, fp "));
    CHECK(mask("abc").startsWith("…(3 chars, fp "));
    CHECK(!mask("Summer2024!!").contains(sha256Hex("Summer2024!!").left(8)));

    // fingerprints: stable under one key, different under another, never the plain hash
    QString f1, f1again, f2;
    { KeyScope k("case-key-1"); f1 = fingerprint("Summer2024!!"); }
    { KeyScope k("case-key-1"); f1again = fingerprint("Summer2024!!"); }
    { KeyScope k("case-key-2"); f2 = fingerprint("Summer2024!!"); }
    CHECK(f1.size() == 16 && f1 == f1again && f1 != f2);
    CHECK(fingerprint("Summer2024!!") != f1);   // the per-process key
    CHECK(!sha256Hex("Summer2024!!").startsWith(f1) && !sha256Hex("Summer2024!!").startsWith(fingerprint("Summer2024!!")));
    {
        KeyScope outer("case-key-1");
        { KeyScope inner("case-key-2"); CHECK(fingerprint("Summer2024!!") == f2); }
        CHECK(fingerprint("Summer2024!!") == f1);   // restored
    }
    {
        KeyScope k("case-key-1");
        CHECK(mask("Summer2024!!").endsWith("fp " + f1.left(8) + ")"));
    }

    // secrets: offsets and lengths place the clear value; toJson carries a fingerprint, never the sha256
    {
        const QString text = "const a = 1;\nconst cfg = {password: \"Summer2024!!\", key: \"AKIAIOSFODNN7EXAMPLE\"};\n";
        const QList<Hit> hits = secrets(text);
        CHECK(hits.size() == 2);
        for (const Hit &h : hits) {
            const QString clear = text.mid(h.offset, h.length);
            CHECK(clear == "Summer2024!!" || clear == "AKIAIOSFODNN7EXAMPLE");
            CHECK(h.sha256 == sha256Hex(clear.toUtf8()));
            CHECK(h.fingerprint == fingerprint(clear));
            CHECK(h.line == 2);
            const QJsonObject o = toJson(h);
            CHECK(!o.contains("sha256"));
            CHECK(o["fingerprint"].toString() == h.fingerprint);
            CHECK_HIDES(json(o), "Summer2024!!", "AKIAIOSFODNN7EXAMPLE");
            CHECK(!json(o).contains(h.sha256));
        }
        if (hits.size() == 2) CHECK(hits[0].value.startsWith("Su…(12 chars, fp "));
    }

    // a private key: the whole block, header to END line; without an END line, the key material that follows
    {
        const QString pem = "x\n-----BEGIN PRIVATE KEY-----\nMIIEvQIBADANBgkqhkiG9w0BAQEFAASC\n-----END PRIVATE KEY-----\nbye\n";
        const QList<Hit> h = secrets(pem);
        CHECK(h.size() == 1);
        if (!h.isEmpty()) {
            CHECK(pem.mid(h[0].offset, h[0].length).startsWith("-----BEGIN PRIVATE KEY-----"));
            CHECK(pem.mid(h[0].offset, h[0].length).endsWith("-----END PRIVATE KEY-----"));
        }
        int n = -1;
        const QString red = redact(pem, &n);
        CHECK(n == 1);
        CHECK(red.startsWith("x\n") && red.endsWith("\nbye\n"));
        CHECK_HIDES(red, "MIIEvQIBADAN", "BEGIN PRIVATE");
        const QString code = "const k = \"-----BEGIN RSA PRIVATE KEY-----\\nMIIEpAIBAAKCAQEAx\\nQmlu\"; next();";
        const QString redCode = redact(code);
        CHECK_HIDES(redCode, "MIIEpAIBAAKCAQEAx", "Qmlu");
        CHECK(redCode.startsWith("const k = \"") && redCode.endsWith("\"; next();"));
    }

    // redact: every secret replaced by its mask, overlapping finds as one, other text untouched
    {
        int n = -1;
        CHECK_EQ(redact("nothing to hide here", &n), "nothing to hide here");
        CHECK(n == 0);
        const QString t = "user=lab\napi_key = \"Zx9q81LmPq7RtYw3VbN0aSd4\"\nkey AKIAIOSFODNN7EXAMPLE end\n"
                          "token = \"ghp_abcdefghijklmnopqrstuvwxyz0123456789\"\n";
        const QString r = redact(t, &n);
        CHECK(n == 3);   // the GitHub token is found by two rules
        CHECK_HIDES(r, "Zx9q81LmPq7RtYw3VbN0aSd4", "AKIAIOSFODNN7EXAMPLE", "abcdefghijklmnopqrstuvwxyz0123456789");
        CHECK(r.startsWith("user=lab\napi_key = \"Zx9q…(24 chars, fp ") && r.contains(" end\n"));
    }

    // addresses: no user info, no query or fragment values, nothing the secret rules find
    {
        const QString js = "fetch('https://admin:S3cr3tPassw0rd!@api.example.com/v1/users?access_token=ghp_abcdefghijklmnopqrstuvwxyz0123456789');\n"
                           "x = \"/api/v1/login?password=Hunter2Hunter2xyz&apikey=AIzaSyD-abcdefghijklmnopqrstuvwxyz12345\";\n"
                           "y = 'https://app.example.com/#/callback?code=AUTHCODE123&state=st4te'; z = 'https://docs.example.com/guide#install';\n"
                           "w = 'https://cdn.example.com/files/AKIAIOSFODNN7EXAMPLE/a.js'; v = \"/api/v1/users/{id}?fields={fields}\";";
        const QList<Hit> hits = addresses(js);
        QStringList values;
        for (const Hit &h : hits) {
            values << h.kind + ":" + h.value;
            CHECK(h.offset >= 0 && h.length > 0);
            const QString original = js.mid(h.offset, h.length);
            CHECK(original.startsWith("https://") || original.startsWith("/api/"));
        }
        const QString all = values.join('\n');
        CHECK_HIDES(all, "admin", "S3cr3tPassw0rd", "ghp_abcdefghijklmnopqrstuvwxyz", "Hunter2Hunter2xyz", "AIzaSyD-abcdefghij", "AUTHCODE123",
                    "st4te", "AKIAIOSFODNN7EXAMPLE");
        CHECK(all.contains("url:https://***@api.example.com/v1/users?access_token=ghp_…(40 chars, fp "));
        CHECK(all.contains("endpoint:/api/v1/login?password=Hu…(17 chars, fp "));
        CHECK(all.contains("&apikey=AIza…(39 chars, fp "));
        CHECK(all.contains("url:https://app.example.com/#/callback?code="));
        CHECK(values.contains("url:https://docs.example.com/guide#install"));          // an anchor is not a value
        CHECK(values.contains("endpoint:/api/v1/users/{id}?fields={fields}"));   // templates name values
        // the same hosts as before: the masking keeps every URL parseable
        int urls = 0;
        for (const Hit &h : hits)
            if (h.kind == "url") ++urls;
        CHECK(urls == 4);
        const QList<Hit> ips = addresses("host='10.1.2.3'; ver='1.2.3.4.5'");
        CHECK(ips.size() == 1 && ips[0].kind == "ip" && ips[0].value == "10.1.2.3");
    }

    // names that say a value is a credential
    for (const char *n : {"password", "api_key", "apiKey", "X-Api-Token", "AWS_SECRET_ACCESS_KEY", "set-cookie", "Authorization", "PHPSESSID",
                          "client_secret", "session", "ks-pass", "x-csrf-token", "accessToken"})
        CHECK(sensitiveName(QString::fromLatin1(n)));
    for (const char *n : {"title", "authorized_by", "keystore", "monkey", "passport", "bypass", "headers", "headers_file", "url", "NEBULA_ROLE",
                          "sec-websocket-key", "access-control-allow-credentials", "user_agent"})
        CHECK(!sensitiveName(QString::fromLatin1(n)));

    // records (custody params): every credential masked at any depth, the rest kept
    {
        const QJsonObject params{
            {"hash", false},
            {"count", 3},
            {"title", "Example app"},
            {"api_key", "AIzaSyFAKEFAKEFAKEFAKEFAKEFAKEFAKEFAKE12"},
            {"authorization", "Bearer eyJFAKE.eyJFAKE.SIG"},
            {"password", "pw"},
            {"pin_password", 123456},
            {"headers", QJsonObject{{"Cookie", "session=FAKESESSION"}, {"X-Api-Token", "FAKETOK"}, {"Accept", "text/html"}}},
            {"url", "https://user:pa55@example.com/a?access_token=abc&page=2#frag"},
            {"nested", QJsonArray{QJsonObject{{"token", "t1secret"}}, QJsonObject{{"name", "ok"}}}},
            {"note", "sent Authorization: Bearer zz9top with password=hunter2 and user=bob"},
        };
        const QJsonObject r = redactJson(params).toObject();
        const QString s = json(r);
        CHECK_HIDES(s, "AIzaSyFAKE", "eyJFAKE", "FAKESESSION", "FAKETOK", "\"pw\"", "123456", "user:pa55", "pa55", "access_token=abc", "t1secret", "zz9top",
                    "hunter2");
        CHECK(r["hash"] == QJsonValue(false) && r["count"].toInt() == 3);
        CHECK_EQ(r["title"].toString(), "Example app");
        CHECK(r["authorization"].toString().startsWith("Bearer ey…(19 chars, fp "));
        const QJsonObject h = r["headers"].toObject();
        CHECK(h.contains("Cookie") && h.contains("X-Api-Token"));
        CHECK_EQ(h["Accept"].toString(), "text/html");
        CHECK(r["url"].toString().startsWith("https://***@example.com/a?access_token=…(3 chars, fp "));
        CHECK(r["url"].toString().endsWith("#frag"));
        CHECK_EQ(r["nested"].toArray()[1].toObject()["name"].toString(), "ok");
        CHECK(r["note"].toString().contains(" with password=…(7 chars") && r["note"].toString().endsWith(" and user=bob"));
        CHECK(r["note"].toString().startsWith("sent Authorization: Bearer …(6 chars"));
    }
    {
        // web.acquire's header lines, and HAR-style header lists
        const QJsonObject r = redactJson(QJsonObject{
            {"headers", QJsonArray{"Authorization: Bearer abc123def", "Accept: */*", "X-Custom: value123xyz"}},
            {"request_headers", QJsonArray{QJsonObject{{"name", "Cookie"}, {"value", "a=1secret"}}, QJsonObject{{"name", "User-Agent"}, {"value", "probe/1"}}}},
            {"headers_file", "/case/notes/headers.txt"},
        }).toObject();
        const QString s = json(r);
        CHECK_HIDES(s, "abc123def", "value123xyz", "1secret");
        const QJsonArray lines = r["headers"].toArray();
        CHECK(lines[0].toString().startsWith("Authorization: Bearer a…(9 chars"));
        CHECK_EQ(lines[1].toString(), "Accept: */*");
        CHECK(lines[2].toString().startsWith("X-Custom: v…(11 chars"));
        CHECK_EQ(r["request_headers"].toArray()[0].toObject()["name"].toString(), "Cookie");
        CHECK_EQ(r["request_headers"].toArray()[1].toObject()["value"].toString(), "probe/1");
        CHECK_EQ(r["headers_file"].toString(), "/case/notes/headers.txt");
    }
    {
        // a case's scope: the legal authorization is kept, not mistaken for an HTTP credential
        const QJsonObject scope{{"authorization", QJsonObject{{"authorized_by", "Ana Lima (CISO)"}, {"reference", "ENG-2026-041"}}}};
        CHECK(redactJson(scope).toObject() == scope);
        CHECK(redactJson(QJsonValue("Bearer abcdef123456"), "Authorization").toString().startsWith("Bearer ab…(12 chars"));
        CHECK(redactJson(QJsonArray{"a", "b"}, "tokens").toArray()[0].toString().startsWith("…(1 chars"));
    }
    {
        const QString t = redactText("curl -H 'Authorization: Bearer abc' -d '{\"token\": \"tok123\"}' https://u:p@x.example/a?k=v");
        CHECK_HIDES(t, "abc'", "tok123", "u:p@", "k=v");
        CHECK(t.contains("-d '{\"token\": \"") && t.contains("https://***@x.example/a?k="));
        CHECK_EQ(redactText("The app keeps the API token: in SharedPreferences. Hardcoded secret: none"),
                 "The app keeps the API token: in SharedPreferences. Hardcoded secret: none");   // prose, not a key
        CHECK(redactText("token: abc123\nok").startsWith("token: …(6 chars") && redactText("token: abc123\nok").endsWith("\nok"));
        CHECK_HIDES(redactText("cookie _session=s3ss10n; __Host-csrf=c5rf"), "s3ss10n");
        CHECK_EQ(redactHeaders("Accept: text/html\nCookie: a=b\nbroken line"), "Accept: text/html\nCookie: " + mask("a=b") + "\nbroken line");
    }
}

// Redacting what was redacted changes nothing: the dispatcher redacts module errors and records again for custody
// lab#3: a value the case masked once is masked wherever it shows up again; the register holds fingerprints and
// lengths, never values
static void testRegister() {
    using namespace Fx::Patterns;
    const QString secret = "Zq9DecodableTok3n", other = "s3cr3tDecodableValue9876xyz";
    // without a register nothing is remembered: plain text with the value stays as it is
    { KeyScope k("case-key-r"); mask(secret); CHECK(redactText("echo " + secret).contains(secret)); }

    Register reg;
    QString fp, fpOther;
    {
        KeyScope k("case-key-r", &reg);
        fp = fingerprint(secret);
        // masked once (as a scanner or a credential parameter does)...
        const QString m = mask(secret);
        CHECK(reg.lookup(fp, int(secret.size())) == 1);
        // ...masked again where no rule would see it: a word, a part between punctuation, a command
        const QString cmd = redactText("echo " + secret + " | base64 -d; TOKEN=" + secret + " ./run --x=" + secret + ",y '" + secret + "' \"" + secret + "\"");
        CHECK_HIDES(cmd, "Zq9Decodable");
        CHECK(cmd.contains("fp " + fp.left(8)));
        CHECK(cmd.contains("echo ") && cmd.contains("| base64 -d; TOKEN=") && cmd.contains(" ./run --x="));
        CHECK_EQ(redactText("https://app.example.com/v1/" + secret + "/items"), "https://app.example.com/v1/" + m + "/items");
        // what is only like it stays: another word that holds it, a longer or shorter one, another value
        for (const QString &kept : {"x" + secret, secret + "X", secret.left(16), QStringLiteral("NotARegisteredValue42x")})
            CHECK_EQ(redactText("echo " + kept), "echo " + kept);
        // the register's own masks are not masked twice
        CHECK_EQ(redactText("echo " + m), "echo " + m);
        // a value found while examining evidence is marked so, and the mark only ever goes up
        {
            Examining e;
            mask(other);
        }
        fpOther = fingerprint(other);
        CHECK(reg.lookup(fpOther, int(other.size())) == 2);
        // what the examining call's own parameters hold is the caller's (a command the device echoes back), not found
        {
            const QString typed = "Ck4Vz81QmPw0xyz", printed = "Dv5Wa92RnQx1abc";
            Examining e("curl --cookie sid=" + typed);
            mask(typed);
            mask(printed);
            CHECK(reg.lookup(fingerprint(typed), int(typed.size())) == 1 && reg.lookup(fingerprint(printed), int(printed.size())) == 2);
        }
        mask(other);
        CHECK(reg.lookup(fpOther, int(other.size())) == 2);
        CHECK(foundCredentials("Authorization: Bearer " + secret).isEmpty());
        const QStringList found = foundCredentials("Cookie: a=" + other + "; b=2");
        CHECK(found.size() == 1 && found.value(0).contains("fp " + fpOther.left(8)) && !found.value(0).contains(other));
        // values that are no credentials never go in: numbers, the case's hashes, session ids, short or spaced
        // values, and query values masked only because custody masks every query value
        const qsizetype before = reg.size();
        for (const QString &v : {QStringLiteral("12345678901234"), QString(64, 'a'), QStringLiteral("0123456789abcdef0123456789abcdef01234567"),
                                 QStringLiteral("ses_0123456789abcdefABCDEFghij"), QStringLiteral("abc123"), QStringLiteral("two words here 12"),
                                 QStringLiteral("plainlowercasewords")})
            mask(v);
        redactText("see https://app.example.com/search?q=summerholidays2026&page=12");
        CHECK(reg.size() == before);
        CHECK(redactText("summerholidays2026 is a search term").startsWith("summerholidays2026"));
        // a credential in a query (by its name or its shape) is one
        redactText("https://app.example.com/cb?access_token=Kx81LmQ0pZ7tWv2");
        CHECK(reg.lookup(fingerprint("Kx81LmQ0pZ7tWv2"), 15) == 1);
    }
    // the file form: what was added, once; read back, found wins; bad lines are skipped
    const QByteArray lines = reg.takeAdded();
    CHECK(lines.contains((fp + " 17 given\n").toLatin1()) && lines.contains((fpOther + " 27 found\n").toLatin1()));
    CHECK(!lines.contains("Zq9") && !lines.contains("s3cr3t"));
    CHECK(reg.takeAdded().isEmpty());
    Register back;
    back.read(lines + "garbage\n" + (fp + " 17 found\n").toLatin1() + "0123456789abcdef 4 given\n");
    CHECK(back.lookup(fp, 17) == 2 && back.lookup(fpOther, 27) == 2 && back.lookup("0123456789abcdef", 4) == 0);
    // another key has another register: a scope with a different key and none masks nothing extra
    {
        KeyScope k("case-key-r", &reg);
        KeyScope other("case-key-other");
        CHECK(redactText("echo " + secret).contains(secret));
    }
}

// lab run 3: the reviewer typed the first characters of credentials found in evidence into commands to see where they
// appear (grep -c 'AKIACODEEXAMPLE'). A value found in evidence leaves its prefix in the register (a keyed fingerprint
// of its first 8 characters, at least 4 of them past the part its format shares), and a word, or a part of one, that
// starts with it is masked to the end of the word; plain words, a format's shared part and a JWT's header are not
static void testRegisterPrefixes() {
    using namespace Fx::Patterns;
    const QString aws = "AKIACODEEXAMPLE12345", google = "AIzaSyDECODABLE0123456789abcdefghijklm", pw = "Zq9DecodableSecret77",
                  stripe = "sk_live_" "51HxQ2aBcDeFgHiJkLmNoPqRs", jwt = "eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiIxMjM0NTY3ODkwIn0.c2lnbmF0dXJlLXZhbHVlLWhlcmU",
                  word = "passwordForAdmin2024";
    CHECK(prefixLength(aws) == 8 && prefixLength(google) == 8 && prefixLength(pw) == 8);
    CHECK(prefixLength(stripe) == 12);   // sk_live_ is every live Stripe key's: 4 characters of its own past it
    CHECK(prefixLength(jwt) == 0 && prefixLength(word) == 0 && prefixLength("Abcdefgh123") == 0 && prefixLength("AKIA1234") == 0);
    Register reg;
    QString fpAws;
    {
        KeyScope k("case-key-p", &reg);
        fpAws = fingerprint(aws);
        {
            Examining e;
            for (const QString &v : {aws, google, pw, stripe, jwt, word}) mask(v);
        }
        CHECK(reg.prefixCount() == 4);
        // what the lab's reviewer typed
        const QString cmd = redactText("grep -c 'AKIACODEEXAMPLE' a; grep -c 'AIzaSyDECODABLE' b; grep 'Zq9Decodable' c");
        CHECK_HIDES(cmd, "AKIACODEEXAMPLE");
        CHECK_HIDES(cmd, "AIzaSyDECODABLE");
        CHECK_HIDES(cmd, "Zq9Decodable");
        CHECK(cmd.startsWith("grep -c 'AK…(15 chars, fp ") && cmd.contains("' a; grep -c '") && cmd.endsWith("' c"));
        // 8 characters are enough, 7 are not; the part every value of the format shares is no prefix
        CHECK_HIDES(redactText("x AKIACODE y"), "AKIACODE");
        CHECK_EQ(redactText("x AKIACOD y"), "x AKIACOD y");
        CHECK_EQ(redactText("live keys start with sk_live_ and AKIA"), "live keys start with sk_live_ and AKIA");
        CHECK_EQ(redactText("x sk_live_51H y"), "x sk_live_51H y");
        CHECK_HIDES(redactText("x sk_live_51Hx y"), "sk_live_51Hx");
        // a part of a word after punctuation is masked to the end of the word
        const QString assigned = redactText("ARG=AKIACODEEXAM ./run");
        CHECK(assigned.startsWith("ARG=AK…(12 chars, fp ") && assigned.endsWith(" ./run"));
        // a plain word never passes for a prefix; a JWT's header and a value that starts like a word keep none
        CHECK_EQ(redactText("passwordForAdmin is the field"), "passwordForAdmin is the field");
        CHECK_EQ(redactText("eyJhbGciOiJIUzI1NiJ9 is the header"), "eyJhbGciOiJIUzI1NiJ9 is the header");
        // what an agent writes into the case is masked as it is stored, and the mask is listed
        QStringList made;
        const QString written = redactWritten("the key starts AKIACODEEXA, see E-0001", false, &made);
        CHECK_HIDES(written, "AKIACODEEXA");
        CHECK(made.size() == 1 && written.endsWith(", see E-0001"));
        // a prefix is no credential: a request that carries one is not refused for it, the whole value is
        CHECK(foundCredentials("GET /x?k=AKIACODEEXAMPLE").isEmpty());
        CHECK(foundCredentials("GET /x?k=" + aws).size() == 1);
        // where, for case.secrets: the value's fingerprint and length; a whole value is not also its own prefix
        const QList<RegisterHit> hits = registeredIn("a " + aws + " b AKIACODEEXAMP c", true);
        CHECK(hits.size() == 2);
        if (hits.size() == 2) {
            CHECK(!hits[0].prefix && hits[0].offset == 2 && hits[0].length == 20 && hits[0].fingerprint == fpAws && hits[0].valueLength == 20);
            CHECK(hits[1].prefix && hits[1].offset == 25 && hits[1].length == 13 && hits[1].fingerprint == fpAws && hits[1].valueLength == 20);
        }
        CHECK(registeredIn("nothing here, AKIACOD", true).isEmpty());
        // a prefix is never a value of its own in the register
        const qsizetype n = reg.size();
        redactText("grep AKIACODEEXAMPLE1 x");
        CHECK(reg.size() == n);
    }
    // the file form: a prefix line holds fingerprints and lengths only; read back, it masks the same; a reader that does
    // not know prefix lines skips them (their third word is neither found nor given)
    const QByteArray lines = reg.takeAdded();
    CHECK(lines.contains((" 8 prefix " + fpAws + " 20\n").toLatin1()));
    CHECK(lines.contains(" 12 prefix "));
    CHECK(!lines.contains("AKIA") && !lines.contains("Zq9") && !lines.contains("sk_live"));
    Register back;
    back.read(lines);
    CHECK(back.prefixCount() == 4 && back.size() == reg.size());
    {
        KeyScope k("case-key-p", &back);
        CHECK_HIDES(redactText("grep AKIACODEEXAMPLE x"), "AKIACODEEXAMPLE");
    }
    // the same characters under another key say nothing
    {
        KeyScope k("case-key-q", &back);
        CHECK_EQ(redactText("grep AKIACODEEXAMPLE x"), "grep AKIACODEEXAMPLE x");
    }
}

// lab#9: a harness's session ids are identifiers that tie a step to its transcript, never masked; web session cookies are
static void testSessionIds() {
    using namespace Fx::Patterns;
    const QString ses = "ses_2b1c0ffee0123456789ABCDEFg", uuid = "0b6f1a52-7c1e-4b8e-9b1f-3f2a9c1b7d44";
    CHECK(harnessSessionId(ses) && harnessSessionId(uuid) && !harnessSessionId(QStringLiteral("ses_short")) && !harnessSessionId(QStringLiteral("hunter2hunter2")));
    const QJsonObject rec{{"child_session", ses}, {"session", uuid}, {"parent_session", ses}, {"editor_sessions", QJsonArray{ses, uuid}},
                          {"params", QJsonObject{{"child_session", ses}, {"session", "frida-trace"}}}};
    CHECK(redactJson(rec).toObject() == rec);
    // opencode's own event fields name it otherwise; the id stays an identifier there too
    const QJsonObject event{{"sessionID", ses}, {"parentID", ses}, {"details", QJsonObject{{"session_id", ses}}}};
    CHECK(redactJson(event).toObject() == event);
    // a random lowercase token under a session field is no plain word
    CHECK_HIDES(QString::fromUtf8(QJsonDocument(redactJson(QJsonObject{{"session", "qwhjkzxcvbnmasdfghjklpoiuy"}}).toObject()).toJson()), "qwhjkzxcvbnm");
    // anything else under those names is still masked, and so is a web session
    const QJsonObject other = redactJson(QJsonObject{{"session", "Kx81LmQ0pZ7tWv2Rq"}, {"sessionid", "Kx81LmQ0pZ7tWv2Rq"},
                                                     {"headers", QJsonObject{{"Cookie", "sessionid=Kx81LmQ0pZ7tWv2Rq"}}}}).toObject();
    CHECK_HIDES(QString::fromUtf8(QJsonDocument(other).toJson()), "Kx81LmQ0pZ7tWv2Rq");
    // in text: a ses_ id given to a session field stays; a session cookie or token does not
    CHECK_EQ(redactText("opencode run --session " + ses), "opencode run --session " + ses);
    CHECK_EQ(redactText("child_session=" + ses), "child_session=" + ses);
    CHECK_HIDES(redactText("curl -H 'Cookie: sessionid=Kx81LmQ0pZ7tWv2Rq' https://app.example.com/"), "Kx81LmQ0pZ7tWv2Rq");
    CHECK_HIDES(redactText("session_token=Kx81LmQ0pZ7tWv2Rq"), "Kx81LmQ0pZ7tWv2Rq");
}

static void testRedactTwice() {
    using namespace Fx::Patterns;
    const QStringList texts{
        "error fetching https://app.example.com/?token=abc&page=2#frag",
        "https://admin:S3cr3tPassw0rd!@api.example.com/v1?access_token=ghp_abcdefghijklmnopqrstuvwxyz0123456789",
        "sent Authorization: Bearer zz9top with password=hunter2 and user=bob",
        "Authorization: Basic YWxhZGRpbjpvcGVuc2VzYW1l\nCookie: sid=abc123; other=xyz789\nSet-Cookie: a=1; Path=/; HttpOnly",
        "{\"token\": \"tok123\", \"api_key\": \"Zx9q81LmPq7RtYw3VbN0aSd4\"} key AKIAIOSFODNN7EXAMPLE",
        "x\n-----BEGIN PRIVATE KEY-----\nMIIEvQIBADANBgkqhkiG9w0BAQEFAASC\n-----END PRIVATE KEY-----\nbye",
        "jwt eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiJlMmUtc2VjcmV0In0.ZTJlLXNpZ25hdHVyZS1mYWtl here",
        "curl -sS -H 'Authorization: Bearer sekrit' -H 'X-Api-Key: k3yk3y' -b 'sid=abc; x=1' -u lab:pass https://u:p@x.example/a?k=v",
        "token: abc123\nok",
        "/api/login?password=Hunter2Hunter2xyz&apikey=AIzaSyD-abcdefghijklmnopqrstuvwxyz12345",
    };
    for (const QString &t : texts) {
        int first = -1, second = -1;
        const QString once = redactText(t, &first);
        const QString twice = redactText(once, &second);
        CHECK_EQ(twice, once);
        CHECK(first > 0 && second == 0);
        CHECK_EQ(redact(redact(t)), redact(t));
        CHECK_EQ(redactHeaders(redactHeaders(t)), redactHeaders(t));
    }
    // the case found in custody: a module's error already held a mask, and the dispatcher masked it again
    const QString held = "token=" + mask("abc");
    int n = -1;
    CHECK_EQ(redactText(held, &n), held);
    CHECK(n == 0);
    CHECK_EQ(redactText("error: " + held + " refused"), "error: " + held + " refused");
    CHECK_EQ(redactText("Bearer " + mask("eyJFAKE.eyJFAKE.SIG"), &n), "Bearer " + mask("eyJFAKE.eyJFAKE.SIG"));
    // a mask is no cover: a value written next to one is still masked
    CHECK_HIDES(redactText("password=S3cretValue" + mask("x")), "S3cretValue");
    CHECK_HIDES(redactText("Cookie: " + mask("a=1") + "; leaked=Zx9q81LmPq7RtYw3"), "Zx9q81LmPq7RtYw3");
    CHECK_HIDES(redactText("api_key=" + mask("abcdefghijklmnopqrstu") + "AKIAIOSFODNN7EXAMPLE"), "AKIAIOSFODNN7EXAMPLE");

    // records: once is enough, at any depth and in every shape
    const QJsonObject params{
        {"url", "https://user:pa55@example.com/a?access_token=abc&page=2#frag"},
        {"authorization", "Bearer eyJFAKE.eyJFAKE.SIG"},
        {"password", "pw"},
        {"pin_password", 123456},
        {"headers", QJsonObject{{"Cookie", "session=FAKESESSION; b=2"}, {"X-Api-Token", "FAKETOK"}, {"Accept", "text/html"}}},
        {"request_headers", QJsonArray{QJsonObject{{"name", "Cookie"}, {"value", "a=1secret"}}, QJsonArray{"Authorization", "Bearer abc123def"}}},
        {"lines", QJsonObject{{"headers", QJsonArray{"Authorization: Bearer abc123def", "Accept: */*"}}}},
        {"argv", QJsonArray{"curl", "-u", "lab:pass", "https://x.example/"}},
        {"note", "sent Authorization: Bearer zz9top with password=hunter2 and user=bob"},
        {"command", "curl -u lab:pass https://x.example/"},
    };
    const QJsonValue once = redactJson(params);
    CHECK(redactJson(once) == once);
    CHECK_EQ(json(redactJson(once)), json(once));
}

// redactText counts what it masks, so a caller can say how many values it hid
static void testRedactCount() {
    using namespace Fx::Patterns;
    int n = -1;
    CHECK_EQ(redactText("nothing to hide here", &n), "nothing to hide here");
    CHECK(n == 0);
    redactText("", &n);
    CHECK(n == 0);
    // password, user info, two query values, the bearer credential, a -u value and an AWS key
    const QString t = "password=hunter2 then https://u:p@x.example/?a=1&b=2 and Authorization: Bearer abc\ncurl -u lab:pass x\nAKIAIOSFODNN7EXAMPLE";
    const QString r = redactText(t, &n);
    CHECK(n == 7);
    CHECK_HIDES(r, "hunter2", "u:p@", "a=1", "b=2", "Bearer abc", "lab:pass", "AKIAIOSFODNN7EXAMPLE");
    CHECK(redactText(t) == r);   // the count changes nothing
    CHECK_EQ(redactCommandLine(t, &n), r);
    CHECK(n == 7);
}

// Credentials given as command-line flags, wherever a command line appears in text (android.shell's command, an error)
static void testCredentialFlags() {
    using namespace Fx::Patterns;
    // the finding: curl -u reached custody in clear through android.shell's command parameter
    CHECK_HIDES(redactText("curl -u lab:pass https://10.0.2.2/x"), "lab:pass", "pass ");
    CHECK_HIDES(json(redactJson(QJsonObject{{"serial", "emulator-5554"}, {"command", "curl -u lab:pass https://10.0.2.2/x"}})), "lab:pass");
    const QString curl = redactText("sh -c \"curl -sS -U proxyuser:proxypw -b 'sid=c00k1e; x=1' --cookie=jar=v4l --oauth2-bearer tok999 "
                                    "-H 'X-Api-Key: k3yk3y' -HX-Token:t0k3n --header 'Proxy-Authorization: Basic cHJveHk6cHc=' "
                                    "--proxy-header='Cookie: pc=9z9' -H 'Accept: text/html' -o '/tmp/out file' https://x.example/\"");
    CHECK_HIDES(curl, "proxypw", "c00k1e", "v4l", "tok999", "k3yk3y", "t0k3n", "cHJveHk6cHc=", "9z9");
    CHECK(curl.contains("-H 'Accept: text/html'") && curl.contains("-o '/tmp/out file'") && curl.contains("--header 'Proxy-Authorization: Basic "));
    CHECK(curl.contains("-H 'X-Api-Key: ") && curl.contains("-HX-Token:"));   // header names stay
    // clusters and attached values, as curl reads them
    CHECK_HIDES(redactText("curl -sSu lab:pw1 x; curl -ulab:pw2 y; curl -fsSLu lab:pw3 z"), "pw1", "pw2", "pw3");
    CHECK_EQ(redactText("curl -fsSL -o out.txt -x proxy.example:3128 -p https://x.example/"), "curl -fsSL -o out.txt -x proxy.example:3128 -p https://x.example/");
    // wget and other spellings: named flags count anywhere
    CHECK_HIDES(redactText("wget --user=bob --password=pw123 --http-password pw456 https://x.example/"), "pw123", "pw456", "=bob");
    CHECK_HIDES(redactText("mysql --password=dbpw789 -h db"), "dbpw789");
    CHECK_HIDES(redactText("keytool -list -storepass st0repw -keypass k3ypw -keystore k.jks"), "st0repw", "k3ypw");
    CHECK_HIDES(redactText("openssl pkcs12 -in a.p12 -passin pass:inpw -passout pass:outpw"), "inpw", "outpw");
    CHECK_HIDES(redactText("http -a admin:httpiepw https://x.example/; xh --auth=bob:xhpw x.example"), "httpiepw", "xhpw");
    CHECK_HIDES(redactText("curl --user=lab:pw9 x\ncurl --user lab:pw8 y"), "pw9", "pw8");
    // flags that are not credentials stay: ports, users of other tools, git's branches, values that point at a credential
    for (const char *kept : {"ssh -p 2222 host", "adb shell pm list packages -u -3 --user 0", "adb shell am start --user 10 -n a/.B",
                             "git checkout -b feature; sort -u list.txt", "grep -H -b pattern file", "wget -b -U agent/1 -H https://x.example/",
                             "openssl pkcs12 -passin env:P12_PW -passout file:/run/pw.txt", "apksigner sign --ks-pass stdin --ks k.jks a.apk",
                             "curl --password-file /run/pw.txt --cookie-jar jar.txt -H @headers.txt x", "docker login --password-stdin -u bob registry",
                             "a well-known -- separator", "ansible-playbook --ask-pass site.yml", "curl --no-progress-meter x"})
        CHECK_EQ(redactText(QString::fromLatin1(kept)), QString::fromLatin1(kept));
    // a short flag counts only after the client on the same line
    CHECK_EQ(redactText("curl https://x.example/\ngit checkout -b feature"), "curl https://x.example/\ngit checkout -b feature");

    // argument lists: the same rules, a flag's value in the next argument
    const QStringList argv = redactArgv({"wget", "--user=bob", "--password", "wgetpw", "-b", "https://x.example/"});
    CHECK_HIDES(argv.join(' '), "bob", "wgetpw");
    CHECK(argv.contains("-b") && argv.contains("https://x.example/"));   // wget's -b is a switch
    CHECK_EQ(redactArgv({"adb", "shell", "pm", "list", "packages", "--user", "0"}).join(' '), "adb shell pm list packages --user 0");
    CHECK_HIDES(redactArgv({"keytool", "-storepass", "st0repw", "-keystore", "k.jks"}).join(' '), "st0repw");
    CHECK_EQ(redactArgv({"openssl", "pkcs12", "-passin", "env:P12_PW"}).join(' '), "openssl pkcs12 -passin env:P12_PW");
    CHECK_HIDES(redactArgv({"xh", "-a", "bob:xhpw", "x.example"}).join(' '), "xhpw");
    const QStringList twice = redactArgv(redactArgv({"curl", "-ulab:pw2", "-H", "Authorization: Bearer abc", "--cookie=a=1"}));
    CHECK(twice == redactArgv({"curl", "-ulab:pw2", "-H", "Authorization: Bearer abc", "--cookie=a=1"}));
    // a record's list of strings is read as a command too
    CHECK_HIDES(json(redactJson(QJsonObject{{"argv", QJsonArray{"curl", "-u", "lab:pass", "https://x.example/"}}})), "lab:pass");
    CHECK_EQ(json(redactJson(QJsonObject{{"packages", QJsonArray{"-u", "com.example"}}})), "{\"packages\":[\"-u\",\"com.example\"]}");
}

// Headers written as [name, value] pairs (Frida's observe-http log, the mitmproxy addon's flows)
static void testHeaderPairs() {
    using namespace Fx::Patterns;
    const QJsonObject flow{
        {"request", QJsonObject{{"headers", QJsonArray{QJsonArray{"Authorization", "Bearer abc123def"}, QJsonArray{"Accept", "*/*"},
                                                       QJsonArray{"X-Api-Key", "k3yk3y"}, QJsonArray{"Cookie", "sid=s3ss10n"}}}}},
        {"response", QJsonObject{{"Headers", QJsonArray{QJsonArray{"Set-Cookie", "sid=n3w; Path=/"}, QJsonArray{"Content-Length", 42}}}}},
        {"respHEADER", QJsonArray{"X-Auth-Token", "t0k3n"}},
        {"req_headers", QJsonArray{QJsonArray{"x-secret", 12345}}},
    };
    const QJsonObject r = redactJson(flow).toObject();
    CHECK_HIDES(json(r), "abc123def", "k3yk3y", "s3ss10n", "n3w", "t0k3n", "12345");
    const QJsonArray req = r["request"].toObject()["headers"].toArray();
    CHECK(req.size() == 4);
    CHECK_EQ(req[0].toArray()[0].toString(), "Authorization");
    CHECK(req[0].toArray()[1].toString().startsWith("Bearer a…(9 chars, fp "));
    CHECK(req[1].toArray() == (QJsonArray{"Accept", "*/*"}));
    CHECK_EQ(req[2].toArray()[0].toString(), "X-Api-Key");
    CHECK(r["response"].toObject()["Headers"].toArray()[1].toArray() == (QJsonArray{"Content-Length", 42}));
    CHECK_EQ(r["respHEADER"].toArray()[0].toString(), "X-Auth-Token");
    // header lines in an array of two stay lines
    const QJsonArray lines = redactJson(QJsonArray{"Authorization: Bearer abc123def", "Accept: */*"}, "headers").toArray();
    CHECK(lines[0].toString().startsWith("Authorization: Bearer a…(9 chars") && lines[1].toString() == "Accept: */*");
    // a pair outside a headers key is an ordinary list
    CHECK(redactJson(QJsonObject{{"pair", QJsonArray{"Authorization", "plain"}}}).toObject()["pair"].toArray() == (QJsonArray{"Authorization", "plain"}));
}

// What is not a credential stays readable: the host after '@' in a URL that only looks like it goes there, and code
static void testNotCredentials() {
    using namespace Fx::Patterns;
    // the finding: the in-scope host of a bypass attempt was masked as if it were a secret
    for (const char *kept : {"web.acquire takes an http:// or https:// URL with a host, got: http://evil.invalid?@inscope.invalid/",
                             "got: http://evil.invalid\t@inscope.invalid/", "got: http://evil.invalid#@inscope.invalid/",
                             "got: http://evil.invalid?@inscope.invalid:8443/a/b"})
        CHECK_EQ(redactText(QString::fromLatin1(kept)), QString::fromLatin1(kept));
    // real user info is still masked, and its host kept; a password with a raw '?' too
    CHECK_EQ(redactText("got: http://inscope.invalid:pw@evil.invalid/"), "got: http://***@evil.invalid/");
    CHECK_EQ(redactText("got: http://inscope.invalid@evil.invalid/"), "got: http://***@evil.invalid/");
    CHECK_HIDES(redactText("got: https://bob:pa?ss9@inscope.invalid/"), "pa?ss9", "ss9");
    CHECK(redactText("https://x.example/?tok3nvalue").endsWith("?" + mask("tok3nvalue")));   // a bare query value is still one
    CHECK(redactText("https://x.example/?bob@example.com").contains("…"));

    // demangled C++ and declarations: types and references, not values
    for (const char *kept : {"std::_Rb_tree<_Key, _Val>::_M_insert [with _Key = unsigned int; T = int; Allocator = std::allocator<char>]",
                             "llvm::DenseMap<KeyT, ValueT> [with KeyT = llvm::StringRef; ValueT = unsigned]", "[with Key = const char *]",
                             "  token: string;", "  password: string | null;", "  apiKey: Promise<string>;", "  password: Optional[str]",
                             "secret = ${SECRET}", "token=$API_TOKEN", "api_key: {{ api_key }}", "password = <your-password>",
                             "const token = process.env.TOKEN;", "password = os.environ[\"PW\"]", "require_password=false", "token: null",
                             "[with _Key = {anonymous}::ChainEdge*; _Val = (anonymous namespace)::Node]", "type_signature = {3:x16}",
                             "A key=value pair.", "snprintf(buf, n, \"password=%s\", pw)", "api_key=your-api-key"})
        CHECK_EQ(redactText(QString::fromLatin1(kept)), QString::fromLatin1(kept));
    // real credentials are still masked, quoted or not
    CHECK_HIDES(redactText("password = \"hunter2hunter2\""), "hunter2hunter2");
    CHECK_HIDES(redactText("password = \"string\""), "\"string\"");   // a literal, whatever it says
    CHECK_HIDES(redactText("api_key=AKfoo123bar"), "AKfoo123bar");
    CHECK_HIDES(redactText("token: abc123"), "abc123");
    CHECK_HIDES(redactText("secret = Zx9q81LmPq"), "Zx9q81LmPq");
    CHECK_HIDES(redactText("_Key = s3cr3tk3y"), "s3cr3tk3y");
    CHECK_HIDES(redactText("password=std"), "=std");
}

// Forms the review found unmasked (NAT-6, surface-5, the lab's per-tool flags) and the false positives it reported
static void testRedactionGaps() {
    using namespace Fx::Patterns;
    // WEB-2: opaque tokens in a URL's path, and ";jsessionid=" path parameters, as Web::shownUrl masks them: in text,
    // in an argv (curl's in tool.run) and in a record (web.acquire's params)
    {
        const QString token = "Zx8kQ2pL9vR4tY7wN3mB5cD1";
        const QString url = "https://shop.example.com/password/reset/" + token;
        const QString r = redactText("curl -sS -o page.html " + url);
        CHECK_HIDES(r, "Zx8kQ2pL9vR4tY7wN3mB5cD1");
        CHECK(r.contains("https://shop.example.com/password/reset/Zx8k"));   // the mask keeps its lead
        CHECK_EQ(redactText(r), r);
        CHECK_HIDES(redactArgv({"curl", "-sS", url}).join(' '), "Zx8kQ2pL9vR4tY7wN3mB5cD1");
        CHECK_HIDES(json(redactJson(QJsonObject{{"url", url}, {"method", "GET"}})), "Zx8kQ2pL9vR4tY7wN3mB5cD1");
        CHECK_HIDES(redactText("see https://api.example.com/v1/users/ana.lima@example.com/orders"), "ana.lima@example.com");
        CHECK_HIDES(redactText("GET https://api.example.com/files/550e8400-e29b-41d4-a716-446655440000/raw"), "550e8400-e29b-41d4-a716-446655440000");
        CHECK_HIDES(redactText("https://cdn.example.com/blob/0123456789abcdef0123456789abcdef/x.js"), "0123456789abcdef0123456789abcdef");
        CHECK_HIDES(redactText("https://app.example.com/cart;jsessionid=A1B2C3D4E5F6/checkout"), "A1B2C3D4E5F6");
        CHECK(redactText("https://app.example.com/cart;jsessionid=A1B2C3D4E5F6/checkout").endsWith(")/checkout"));
        // an address hit masks a path parameter the same way: the next segment stays ("/checkout")
        {
            const QString cart = "https://app.example.com/cart;jsessionid=A1B2C3D4E5F6/checkout";
            const QList<Hit> hits = addresses("fetch('" + cart + "'); go('https://app.example.com/x;sid=s3ss10n;v=2/y');");
            CHECK(hits.size() == 2);
            if (hits.size() == 2) {
                CHECK_HIDES(hits[0].value, "A1B2C3D4E5F6");
                CHECK(hits[0].value.endsWith(")/checkout"));
                CHECK_EQ(hits[0].value, redactText(cart));
                CHECK_HIDES(hits[1].value, "s3ss10n");
                CHECK(hits[1].value.endsWith(";v=2/y"));
            }
        }
        CHECK(redactText("https://app.example.com/auth/token=Qm9vazEyMzQ1Ng/next").endsWith(")/next"));
        CHECK_HIDES(redactText("password=https://u.example.com/x"), "u.example.com");   // an assignment before an address
        CHECK_HIDES(redactText("https://app.example.com/x;sid=s3ss10n;v=2/y"), "s3ss10n");
        CHECK(redactText("https://app.example.com/x;sid=s3ss10n;v=2/y").contains(";v=2/y"));
        CHECK_HIDES(redactText("https://app.example.com/auth/token=Qm9vazEyMzQ1Ng/next"), "Qm9vazEyMzQ1Ng");
        CHECK_HIDES(redactText("/password/reset/" + token + "?lang=pt"), "Zx8kQ2pL9vR4tY7wN3mB5cD1");
        CHECK_HIDES(redactText("https://app.example.com/#" + token), "Zx8kQ2pL9vR4tY7wN3mB5cD1");
        // ids, dates, words, versions and placeholders name resources: kept
        for (const char *kept : {"https://api.example.com/v1/orders/12345/items/2024-01-31", "https://example.com/docs/getting-started#install",
                                 "https://github.com/frida/frida/releases/download/16.5.2/frida-server-16.5.2-android-arm64.xz",
                                 "https://app.example.com/products;color=red/12345", "https://api.example.com/users/{id}/reset/:token"})
            CHECK_EQ(redactText(QString::fromLatin1(kept)), QString::fromLatin1(kept));
    }
    // NAT-6: the user info of any scheme's address, an empty user included
    for (const char *t : {"redis://:r3d1sPw@cache.internal:6379/0", "amqps://:mqPw99@mq.internal/vhost", "postgres://app:pgPw77@db/x",
                          "mongodb+srv://u:mongoPw5@cluster.example/db", "REDIS://:upperPw1@h"}) {
        const QString r = redactText(QString::fromLatin1(t));
        CHECK_HIDES(r, "r3d1sPw", "mqPw99", "pgPw77", "mongoPw5", "upperPw1");
        CHECK(r.contains("://***@"));
        CHECK_EQ(redactText(r), r);
        CHECK(!secrets(QString::fromLatin1(t)).isEmpty());   // counted as a secret where secrets are listed
    }
    CHECK_EQ(redactText("redis://cache.internal:6379/0 and ssh://host/path"), "redis://cache.internal:6379/0 and ssh://host/path");
    CHECK_HIDES(json(redactJson(QJsonObject{{"dsn", "redis://:r3d1sPw@cache/0"}})), "r3d1sPw");

    // surface-5: a bearer credential in prose, after "Authorization header:", in [name, value] pairs under any key, and
    // a value that starts with an auth scheme under a key that does not say credential
    CHECK_HIDES(redactText("the app then sends Bearer eyJhbGciOiJIUzI1NiJ9abc123 to the API"), "eyJhbGciOiJIUzI1NiJ9abc123");
    CHECK_HIDES(redactText("Authorization header: Bearer zz9top"), "zz9top");
    CHECK_HIDES(redactText("it used the Cookie header: sid=c00k1e"), "c00k1e");
    CHECK(redactText("Authorization header: Bearer zz9top").startsWith("Authorization header: Bearer …(6 chars"));
    CHECK_HIDES(redactText("login used Basic dXNlcjpwYXNzd29yZA== over http"), "dXNlcjpwYXNzd29yZA==");
    const QJsonObject rec{{"x", QJsonArray{QJsonArray{"Authorization", "Bearer SECRET2"}, QJsonArray{"Accept", "*/*"}}},
                          {"auth_header", "Bearer SECRET3"}, {"value", "Bearer SECRET4"}, {"pair", QJsonArray{"X-Thing", "Bearer SECRET5"}},
                          {"list", QJsonArray{"Bearer SECRET6"}}};
    const QJsonObject red = redactJson(rec).toObject();
    CHECK_HIDES(json(red), "SECRET2", "SECRET3", "SECRET4", "SECRET5", "SECRET6");
    CHECK(red["x"].toArray()[1].toArray() == (QJsonArray{"Accept", "*/*"}));
    CHECK(red["x"].toArray()[0].toArray()[1].toString().startsWith("Bearer …(7 chars"));
    CHECK(redactJson(red) == red);
    // prose that only names a scheme stays
    for (const char *kept : {"Bearer tokens expire after an hour", "Basic usage: run it", "a Token Ring network", "Bearer JWT", "Basic HTTP auth",
                             "the bearer token is kept in memory"})
        CHECK_EQ(redactText(QString::fromLatin1(kept)), QString::fromLatin1(kept));
    CHECK(redactJson(QJsonObject{{"title", "Basic usage"}}).toObject()["title"].toString() == "Basic usage");

    // sshpass -p and mysql -p<password>; ssh's -p and mysql's lone -p (it asks) stay
    CHECK_HIDES(redactText("sshpass -p 'ssh9Pass' ssh -p 2222 lab@10.0.2.2"), "ssh9Pass");
    CHECK(redactText("sshpass -p 'ssh9Pass' ssh -p 2222 lab@10.0.2.2").contains("ssh -p 2222 lab@10.0.2.2"));
    CHECK_HIDES(redactText("sshpass -pssh8Pass scp a host:b"), "ssh8Pass");
    CHECK_HIDES(redactText("mysql -uroot -pDbPw123 -h db app"), "DbPw123");
    CHECK_HIDES(redactArgv({"mysqldump", "-u", "root", "-pDumpPw1", "app"}).join(' '), "DumpPw1");
    CHECK_HIDES(redactArgv({"sshpass", "-p", "argvPw9", "ssh", "-p", "22", "h"}).join(' '), "argvPw9");
    CHECK(redactArgv({"sshpass", "-p", "argvPw9", "ssh", "-p", "22", "h"}).mid(3) == (QStringList{"ssh", "-p", "22", "h"}));
    CHECK_EQ(redactText("mysql -u root -p appdb"), "mysql -u root -p appdb");

    // switches: QEMU's -vnc :0,password=on; placeholders in prose
    for (const char *kept : {"-vnc :0,password=on", "password=off", "require_password=true", "PASSWORD=No", "key=<stripe-key value>",
                             "set token=<your token here> first"})
        CHECK_EQ(redactText(QString::fromLatin1(kept)), QString::fromLatin1(kept));
    // a reference to a QEMU secret object stays masked: qemu.start tells one to a file secret from one given inline
    CHECK(redactText("-vnc :0,password-secret=vnc0") != "-vnc :0,password-secret=vnc0");
    CHECK_HIDES(redactText("password=onion99"), "onion99");
    CHECK_HIDES(redactText("client_secret=sec0abc"), "sec0abc");   // a client secret is one
    CHECK_HIDES(redactText("key=<unterminated stripe-key"), "unterminated");

    // names that describe a credential without holding it: the APK's signing files, a token's type
    const QJsonObject apk{{"signature_files", QJsonArray{"META-INF/LAB.SF", "META-INF/LAB.RSA"}}, {"token_type", "bearer"}, {"password_file", "/run/pw"}};
    CHECK(redactJson(apk).toObject() == apk);
    for (const char *n : {"signature_files", "token_type", "password_file", "key_size", "cookie_names", "signature_algorithm"})
        CHECK(!sensitiveName(QString::fromLatin1(n)));
    for (const char *n : {"signature", "session_id", "api_key_id", "client_secret", "auth_token"}) CHECK(sensitiveName(QString::fromLatin1(n)));
}

// --- platform ---------------------------------------------------------------------------------------------------

static void testPlatform() {
    CHECK(Platform::hasControlChars(QStringLiteral("a\tb")) && Platform::hasControlChars(QStringLiteral("x\x15y")) && Platform::hasControlChars(QString(QChar(0x7f))) &&
          Platform::hasControlChars(QString(QChar(0x85))));
    CHECK(!Platform::hasControlChars(QStringLiteral("é€ ’ plain")));
    CHECK(Platform::isEnvName("_A1") && Platform::isEnvName("NEBULA_ROLE"));
    CHECK(!Platform::isEnvName("1A") && !Platform::isEnvName("A-B") && !Platform::isEnvName("") && !Platform::isEnvName("-S"));

    CHECK_EQ(Platform::quote("it's", ShellKind::Posix), "'it'\\''s'");
    CHECK_EQ(Platform::quote("a\\'b\\", ShellKind::Fish), "'a\\\\\\'b\\\\'");
    CHECK_EQ(Platform::quote("^a\\.com(:\\d+)?$", ShellKind::Fish), "'^a\\.com(:\\d+)?$'");   // only where fish reads an escape
    CHECK_EQ(Platform::quote(QString::fromUtf8("a'b‘c’d‚e‛f“g"), ShellKind::PowerShell), QString::fromUtf8("'a''b‘‘c’’d‚‚e‛‛f“g'"));
    CHECK_EQ(Platform::quote("plain", ShellKind::Cmd), "plain");
    CHECK_EQ(Platform::quote("a&b|c", ShellKind::Cmd), "a^&b^|c");
    CHECK_EQ(Platform::quote("50% (x)", ShellKind::Cmd), "^\"50^% ^(x^)^\"");
    CHECK_EQ(Platform::quote("say \"hi\"", ShellKind::Cmd), "^\"say \\^\"hi\\^\"^\"");
    CHECK_EQ(Platform::quote("", ShellKind::Cmd), "^\"^\"");

    const QList<QPair<QString, QString>> env{{"A", "1"}, {"B", "x y"}};
    CHECK_EQ(Platform::envPrefix(env, ShellKind::Posix), "env 'A=1' 'B=x y' ");
    CHECK_EQ(Platform::envPrefix(env, ShellKind::Fish), "env 'A=1' 'B=x y' ");
    CHECK_EQ(Platform::envPrefix(env, ShellKind::PowerShell), "$env:A='1'; $env:B='x y'; ");
    CHECK_EQ(Platform::envPrefix(env, ShellKind::Cmd), "set ^\"A=1^\" && set ^\"B=x y^\" && ");
    CHECK(Platform::envPrefix({}, ShellKind::Posix).isEmpty());

    CHECK(Platform::shellKind("/usr/bin/fish") == ShellKind::Fish);
    CHECK(Platform::shellKind("pwsh -NoProfile") == ShellKind::PowerShell);
    CHECK(Platform::shellKind("C:/Windows/System32/cmd.exe") == ShellKind::Cmd);
    CHECK(Platform::shellKind("/bin/zsh") == ShellKind::Posix);

    // no Settings in this process (like nebula-fx and `nebula mcp`): the pane shell comes from settings.json
    const QString settings = Paths::configDir() + "/settings.json";
    const QByteArray shellBefore = qgetenv("SHELL");
    qputenv("SHELL", "/bin/bash");
    TestEnv::unlink(settings);
    // with no setting: $SHELL, or PowerShell on Windows (which has no $SHELL)
    CHECK(Platform::paneShellKind() == (Platform::isWindows ? ShellKind::PowerShell : ShellKind::Posix));
    write(settings, R"({"shell": "/usr/bin/pwsh", "fontSize": 12})");
    CHECK(Platform::paneShellKind() == ShellKind::PowerShell);
    CHECK(paneCommand({"mitmdump", "-w", "/case/flows"}, {"K=v"}).startsWith("$env:K='v'; & 'mitmdump'"));
    write(settings, R"({"shell": "/usr/bin/fish"})");
    CHECK(Platform::paneShellKind() == ShellKind::Fish);
    write(settings, R"({"shell": ""})");
    qputenv("SHELL", "/usr/bin/fish");
    CHECK(Platform::paneShellKind() == (Platform::isWindows ? ShellKind::PowerShell : ShellKind::Fish));
    TestEnv::unlink(settings);
    qputenv("SHELL", shellBefore);
}

// --- pane commands ----------------------------------------------------------------------------------------------

// What a shell makes of a command line: printf prints each argument on a line of its own
static QString shellRun(const QString &shell, const QStringList &shellArgs, const QString &cmd, const QString &cwd) {
    QProcess p;
    p.setWorkingDirectory(cwd);
    p.start(shell, shellArgs + QStringList{"-c", cmd});
    if (!p.waitForFinished(20000)) return "(timeout)";
    return QString::fromUtf8(p.readAllStandardOutput());
}

static void testPaneCommands(const QString &tmp) {
    const QStringList words{"plain", "a b", "it's", "x\\", "y'z", "a\\\\b", "end\\", "; touch ./PWN; echo ", "$HOME", "`id`", "$(id)", "*", "~",
                            "=ls", "a\"b", QString::fromUtf8("€uro ’q’"), "{a,b}", "%self", "#c", "", "-n", "x=y"};
    // the same arguments come out of each shell, and nothing runs (on Windows "bash" is WSL's launcher: not this system's)
    const QString bash = TestEnv::posix ? QStandardPaths::findExecutable("bash") : QString();
    const QString fish = TestEnv::posix ? QStandardPaths::findExecutable("fish") : QString();
    QString expected;
    for (const QString &w : words) expected += w + "\n";
    const QString dir = tmp + "/shells";
    QDir().mkpath(dir);
    if (!bash.isEmpty()) {
        CHECK_EQ(shellRun(bash, {"--norc", "--noprofile"}, paneCommand(QStringList{"printf", "%s\\n"} + words, {}, ShellKind::Posix), dir), expected);
        CHECK_EQ(shellRun(bash, {"--norc", "--noprofile"}, paneCommand({"sh", "-c", "printf '%s' \"$A\""}, {"A=it's \\ $x `y`"}, ShellKind::Posix), dir),
                 "it's \\ $x `y`");
    }
    if (!fish.isEmpty()) {
        CHECK_EQ(shellRun(fish, {"--no-config"}, paneCommand(QStringList{"printf", "%s\\n"} + words, {}, ShellKind::Fish), dir), expected);
        CHECK_EQ(shellRun(fish, {"--no-config"}, paneCommand({"sh", "-c", "printf '%s' \"$A\""}, {"A=it's \\ $x `y`"}, ShellKind::Fish), dir),
                 "it's \\ $x `y`");
        // the finding: arguments ending in a backslash broke out of fish's quotes
        shellRun(fish, {"--no-config"}, paneCommand({"true", "x\\", "; touch ./PWN_FISH; echo ", "y\\", "z"}, {}, ShellKind::Fish), dir);
    }
    CHECK(QDir(dir).entryList(QDir::Files).isEmpty());

    // plain arguments stay readable
    CHECK_EQ(paneCommand({"/sdk/emulator", "-avd", "Pixel_Test", "-port", "5558"}, {}, ShellKind::Posix), "/sdk/emulator -avd Pixel_Test -port 5558");
    CHECK_EQ(paneCommand({"frida", "-e", "send('C:\\\\')"}, {}, ShellKind::Fish), "frida -e 'send(\\'C:\\\\\\\\\\')'");
    CHECK_EQ(paneCommand({"lldb", "a b"}, {"ANDROID_SERIAL=emulator-5554"}, ShellKind::Posix), "env 'ANDROID_SERIAL=emulator-5554' lldb 'a b'");
    CHECK_EQ(paneCommand({"x=y", "arg"}, {}, ShellKind::Posix), "'x=y' arg");   // a command, not an assignment
    CHECK_EQ(paneCommand({"mitmdump", QString::fromUtf8("it’s")}, {"K=v"}, ShellKind::PowerShell), QString::fromUtf8("$env:K='v'; & 'mitmdump' 'it’’s'"));
    CHECK_EQ(paneCommand({"C:/Program Files/gdb.exe", "a b", "x&y"}, {"K=1"}, ShellKind::Cmd), "set ^\"K=1^\" && \"C:/Program Files/gdb.exe\" ^\"a b^\" x^&y");

    // refused before anything is typed: control characters, bad environment entries, programs a shell would misread
    for (const ShellKind k : {ShellKind::Posix, ShellKind::Fish, ShellKind::PowerShell, ShellKind::Cmd}) {
        CHECK_THROWS(paneCommand({"tool", "x\x15touch ./PWN #"}, {}, k), "control character");
        CHECK_THROWS(paneCommand({"tool", "x\x03"}, {}, k), "control character");
        CHECK_THROWS(paneCommand({"tool", "line\nnext"}, {}, k), "control character");
        CHECK_THROWS(paneCommand({"tool"}, {"A=1\n"}, k), "control character");
        CHECK_THROWS(paneCommand({"tool"}, {"-Stouch ./PWN"}, k), "NAME=value");
        CHECK_THROWS(paneCommand({"tool"}, {"NOEQ"}, k), "NAME=value");
        CHECK_THROWS(paneCommand({"tool"}, {"1A=x"}, k), "NAME=value");
        CHECK_THROWS(paneCommand({"tool"}, {"A-B=x"}, k), "NAME=value");
        CHECK_THROWS(paneCommand({}, {}, k), "program");
    }
    CHECK_THROWS(paneCommand({"x=y"}, {"A=1"}, ShellKind::Posix), "'='");
    CHECK_THROWS(paneCommand({"C:/50%/tool.exe"}, {}, ShellKind::Cmd), "cmd.exe");
    // the error shows the control character, and not a secret around it (errors go into the custody log)
    try {
        paneCommand({"tool", "--password=hunter2hunter2\x15"}, {}, ShellKind::Posix);
    } catch (const Error &e) {
        CHECK(!e.message().contains("hunter2hunter2"));
    }
    CHECK_THROWS(paneCommand({"tool", "x\x15y"}, {}, ShellKind::Posix), "x\\x15y");
}

// --- command records --------------------------------------------------------------------------------------------

static void testCommandRecords() {
    const QString curl = commandLine("curl", {"-sS", "-H", "Authorization: Bearer sekrit-token-value", "-H", "Accept: text/html", "-u", "admin:hunter2",
                                              "--cookie", "sid=abc123", "-HX-Api-Key: k3yk3y", "--header=Cookie: c=9z9", "-b", "jar=v4l",
                                              "https://bob:pw123@example.com/a?token=zzz&page=2", "-o", "/tmp/out file"});
    CHECK_HIDES(curl, "sekrit-token-value", "hunter2", "abc123", "k3yk3y", "9z9", "v4l", "bob:", "pw123", "zzz");
    CHECK(curl.startsWith("curl -sS -H 'Authorization: Bearer se…(18 chars, fp "));
    CHECK(curl.contains("-H 'Accept: text/html'") && curl.contains("'/tmp/out file'") && curl.contains("https://***@example.com/a?token="));
    // without an HTTP client, short flags mean something else and stay
    CHECK_EQ(commandLine("adb", {"-s", "emulator-5554", "shell", "pm", "list", "packages", "-u", "-3"}), "adb -s emulator-5554 shell pm list packages -u -3");
    CHECK_EQ(commandLine("jadx", {"-d", "/case/derived/D-0001-jadx/jadx", "--show-bad-code", "/case/evidence/E-0001/app.apk"}),
             "jadx -d /case/derived/D-0001-jadx/jadx --show-bad-code /case/evidence/E-0001/app.apk");
    // one argument holding a shell command line
    CHECK_HIDES(commandLine("adb", {"shell", "curl -H 'Authorization: Bearer zz9zz' -u me:pw77 http://10.0.0.2/x"}), "zz9zz", "pw77");
    // credential flags of other tools, by name; flags that only point at a credential stay
    const QString signer = commandLine("apksigner", {"sign", "--ks", "k.jks", "--ks-pass", "pass:storepw99", "--key-pass=pass:keypw99", "--password-file",
                                                    "/run/pw.txt", "--api-key", "AKEY55"});
    CHECK_HIDES(signer, "storepw99", "keypw99", "AKEY55");
    CHECK(signer.contains("--ks k.jks") && signer.contains("--password-file /run/pw.txt"));
    RunResult r;
    r.program = "curl";
    r.args = QStringList{"-u", "a:b"};
    CHECK_EQ(r.commandLine(), commandLine("curl", {"-u", "a:b"}));
    CHECK(!r.commandLine().contains("a:b"));

    const QStringList env = redactEnv({"API_TOKEN=abcdef123456", "NEBULA_ROLE=web", "HTTPS_PROXY=http://u:p4ss@proxy:3128", "NOEQ", "AWS_SECRET_ACCESS_KEY="});
    CHECK(env[0].startsWith("API_TOKEN=ab…(12 chars, fp "));
    CHECK_EQ(env[1], "NEBULA_ROLE=web");
    CHECK_EQ(env[2], "HTTPS_PROXY=http://***@proxy:3128");
    CHECK_EQ(env[3], "NOEQ");
    CHECK_EQ(env[4], "AWS_SECRET_ACCESS_KEY=");
}

// --- running tools ----------------------------------------------------------------------------------------------

static void testRun(const QString &tmp) {
    if (Platform::isWindows) {
        // the same through cmd.exe and PowerShell: what a step runs on Windows
        const RunResult r = run("cmd", {"/d", "/c", "echo hi&echo oops>&2"});
        CHECK(r.ok() && r.out == "hi\r\n" && r.err == "oops\r\n" && r.outBytes == 4 && r.errBytes == 6 && !r.truncated);
        RunOptions o;
        o.timeoutMs = 4000;
        o.timeoutEndsRun = true;
        const RunResult t = run("powershell", {"-NoProfile", "-NonInteractive", "-Command", "Write-Output started; Start-Sleep 30"}, o);
        CHECK(t.stoppedAtTimeout && !t.timedOut && t.exitCode == 0 && t.ok() && t.error.isEmpty());
        CHECK(t.out == "started\r\n");
        return;
    }
    {
        const RunResult r = run("sh", {"-c", "echo hi; echo oops >&2"});
        CHECK(r.ok() && r.out == "hi\n" && r.err == "oops\n" && r.outBytes == 3 && r.errBytes == 5 && !r.truncated);
    }
    {
        // output past maxCapture is cut in memory and counted
        RunOptions o;
        o.maxCapture = 1 << 20;
        const RunResult r = run("head", {"-c", "5000000", "/dev/zero"}, o);
        CHECK(r.ok() && r.truncated && r.out.size() == (1 << 20) && r.outBytes == 5000000);
    }
    {
        // a capture that ends on its timeout ends normally
        RunOptions o;
        o.timeoutMs = 700;
        o.timeoutEndsRun = true;
        const RunResult r = run("sh", {"-c", "echo started; exec sleep 30"}, o);
        CHECK(r.stoppedAtTimeout && !r.timedOut && r.exitCode == 0 && r.ok() && r.error.isEmpty());
        CHECK(r.out == "started\n");
    }
#ifndef Q_OS_WIN
    {
        // a timeout ends what the program started too (a wrapper script's java, an emulator's qemu)
        const QString pidFile = tmp + "/grandchild.pid";
        RunOptions o;
        o.timeoutMs = 800;
        QElapsedTimer t;
        t.start();
        const RunResult r = run("sh", {"-c", "sleep 47 & echo $! > '" + pidFile + "'; sleep 103"}, o);
        CHECK(r.timedOut && !r.ok());
        CHECK(t.elapsed() < 8000);
        const pid_t grandchild = pid_t(readAll(pidFile).trimmed().toLongLong());
        CHECK(grandchild > 0);
        bool gone = false;
        for (int i = 0; i < 50 && !gone && grandchild > 0; ++i) {
            const QByteArray stat = readAll(QString("/proc/%1/stat").arg(grandchild));
            gone = ::kill(grandchild, 0) != 0 || stat.isEmpty() || stat.mid(stat.lastIndexOf(')') + 2, 1) == "Z";
            if (!gone) QThread::msleep(100);
        }
        CHECK(gone);
        if (!gone && grandchild > 0) ::kill(grandchild, SIGKILL);
    }
#endif
}

static void testTools(const QString &tmp, const QString &home) {
    const QString config = Paths::configDir() + "/forensics.json";
    const auto pin = [&](const QJsonObject &tools) { write(config, QJsonDocument(QJsonObject{{"tools", tools}}).toJson()); };

    // versions: asked again when the file changes, is re-pointed, or gave no answer
    const QString ext = Platform::isWindows ? ".cmd" : "";
    const QString yara = fakeTool(tmp + "/bin/yara", "yara-test 1.0"), yara2 = tmp + "/bin2/yara" + ext;
    pin({{"yara", yara}});
    CHECK_EQ(findTool("yara"), yara);
    CHECK_EQ(toolVersion("yara"), "yara-test 1.0");
    fakeTool(tmp + "/bin/yara", "yara-test 2.0 upgraded");
    CHECK_EQ(toolVersion("yara"), "yara-test 2.0 upgraded");
    fakeTool(tmp + "/bin2/yara", "yara-two");
    pin({{"yara", yara2}});
    CHECK_EQ(toolVersion("yara"), "yara-two");
    const QString flag = tmp + "/yara-ready";
    if (Platform::isWindows) write(yara2, ("@echo off\r\nif exist \"" + QDir::toNativeSeparators(flag) + "\" echo yara-three\r\nexit /b 0\r\n").toUtf8(), true);
    else write(yara2, ("#!/bin/sh\n[ -f '" + flag + "' ] && echo yara-three\nexit 0\n").toUtf8(), true);
    CHECK_EQ(toolVersion("yara"), "");
    write(flag, "");
    CHECK_EQ(toolVersion("yara"), "yara-three");

    // overrides: ~ and relative paths; one that leads nowhere is an error, never a silent fallback to PATH
    fakeTool(home + "/bin/file-custom", "custom-file 9.9");
    pin({{"file", "~/bin/file-custom" + ext}});
    CHECK_EQ(findTool("file"), home + "/bin/file-custom" + ext);
    CHECK_EQ(toolVersion("file"), "custom-file 9.9");
    fakeTool(Paths::configDir() + "/tools/file-rel", "rel");
    pin({{"file", "tools/file-rel" + ext}});
    CHECK_EQ(findTool("file"), Paths::configDir() + "/tools/file-rel" + ext);
    const QString onPath = Platform::isWindows ? "cmd" : "sh";
    pin({{"file", onPath}});
    CHECK_EQ(findTool("file"), QStandardPaths::findExecutable(onPath));
    // not executable: no execute bit, or on Windows no program extension
    write(home + "/bin/not-exec" + (Platform::isWindows ? ".txt" : ""), "#!/bin/sh\n");
    pin({{"file", "~/bin/not-exec" + QString(Platform::isWindows ? ".txt" : "")}});
    CHECK(findTool("file").isEmpty());
    CHECK(toolProblem("file").contains("not executable"));
    CHECK_THROWS(requireTool("file"), "not executable");
    pin({{"file", "/nonexistent/file"}});
    CHECK(findTool("file").isEmpty());
    CHECK_THROWS(requireTool("file"), "does not exist");
    pin({{"file", 42}});
    CHECK_THROWS(requireTool("file"), "not a path");
    {
        Ctx ctx;
        ctx.cwd = tmp;
        const QJsonObject d = call("toolkit.doctor", {{"category", "general"}, {"versions", false}}, ctx).toObject();
        bool reported = false;
        for (const QJsonValue &v : d["tools"].toArray())
            if (v.toObject()["tool"] == "file") reported = !v.toObject()["found"].toBool() && v.toObject()["problem"].toString().contains("not a path");
        CHECK(reported);
        CHECK(d["override_problems"].toInt() == 1);
    }
    // G13: the pin's problem names no other place on this machine, in the doctor's answer and in a step's error; the
    // pinned path (the tool's own) and nebula's forensics.json stay
    {
        pin({{"file", QJsonArray{"/srv/clients/acme/bin/file"}}});
        CHECK(toolProblem("file").contains("<path>") && !toolProblem("file").contains("/srv/clients"));
        CHECK(toolProblem("file").startsWith(config + " sets \"file\" to "));
        CHECK_THROWS(requireTool("file"), "not a path");
        try {
            requireTool("file");
        } catch (const Error &e) {
            CHECK(!e.message().contains("/srv/clients"));
        }
        Ctx ctx;
        ctx.cwd = tmp;
        const QJsonObject d = call("toolkit.doctor", {{"category", "general"}, {"versions", false}}, ctx).toObject();
        QString problem;
        for (const QJsonValue &v : d["tools"].toArray())
            if (v.toObject()["tool"] == "file") problem = v.toObject()["problem"].toString();
        CHECK(problem.contains("not a path") && problem.contains("<path>") && !problem.contains("/srv/clients"));
        pin({{"file", "/srv/clients/acme/bin/file"}});
        CHECK_EQ(toolProblem("file"), config + " sets \"file\" to /srv/clients/acme/bin/file (/srv/clients/acme/bin/file), which does not exist");
    }
    // lab#6: a step's error sends the agent to the examiner, never to nebula's settings file or the home folder; the
    // doctor still tells the examiner where and how
    {
        pin({{"file", "/nonexistent/file"}});
        bool thrown = false;
        try {
            requireTool("file");
        } catch (const Error &e) {
            thrown = true;
            CHECK(e.message().contains(". An agent asks the examiner (through the lead) rather than looking for it elsewhere on this machine; "
                                       "toolkit_doctor shows what is installed and how to add it"));
            CHECK(e.message().contains("nebula's forensics.json") && e.message().contains("/nonexistent/file"));
            CHECK(!e.message().contains(home) && !e.message().contains(".config"));
        }
        CHECK(thrown);
        thrown = false;
        try {
            requireTool("no-such-tool-for-the-test");
        } catch (const Error &e) {
            thrown = true;
            CHECK_EQ(e.message(), "no-such-tool-for-the-test is not installed (needed for this step). An agent asks the examiner (through the "
                                  "lead) rather than looking for it elsewhere on this machine; toolkit_doctor shows what is installed and how to "
                                  "add it");
        }
        CHECK(thrown);
        Ctx ctx;
        ctx.cwd = tmp;
        const QJsonObject d = call("toolkit.doctor", {{"category", "general"}, {"versions", false}}, ctx).toObject();
        CHECK(d["to_add_a_tool"].toString().contains(config) && d["to_add_a_tool"].toString().contains("Agents: ask the examiner"));
        // toolkit.doctor names the methods each tool serves, as an agent's tools are named
        QJsonObject strings;
        for (const QJsonValue &v : d["tools"].toArray())
            if (v.toObject()["tool"] == "strings") strings = v.toObject();
        CHECK_EQ(json(strings["optional_for"]), "[\"native.triage\"]");
        CHECK(!strings.contains("needed_by"));
    }
    // every method a tool names exists (a "?" marks one that works without it)
    {
        QStringList methods;
        for (const Method &m : allMethods()) methods << m.name;
        for (const Tool &t : tools())
            for (const QString &m : t.methods) {
                if (!methods.contains(QString(m).remove('?'))) std::fprintf(stderr, "%s names no method: %s\n", qPrintable(t.id), qPrintable(m));
                CHECK(methods.contains(QString(m).remove('?')));
            }
        const Tool *qemu = toolInfo("qemu-system-aarch64");
        CHECK(qemu && qemu->methods == QStringList{"qemu.start"} && qemu->methodsWhen == " for ARM64 images");
        CHECK(toolInfo("adb") && toolInfo("adb")->methods.contains("android.shell"));
        int mapped = 0;
        for (const Tool &t : tools()) mapped += t.methods.isEmpty() ? 0 : 1;
        CHECK(mapped == 30);   // every entry of runner.cpp's table names a tool of the toolkit
    }
    pin({});
    CHECK(toolProblem("file").isEmpty());

    // a tool that is there but cannot run (an apktool wrapper whose jar is gone) is broken, not found: no version, a
    // problem that says why, and a place in the install script's repair list. Only the pinned tools are on PATH here.
    {
        const QByteArray pathBefore = qgetenv("PATH");
        qputenv("PATH", (tmp + "/nobin").toLocal8Bit());
        TestEnv::noToolDirs();
        const QString apktool = fakeTool(tmp + "/broken/apktool", {}, "Error: Unable to access jarfile /opt/apktool/apktool.jar", 1);
        const QString jadx = fakeTool(tmp + "/broken/jadx", "jadx 1.5.1");
        // what a broken tool prints ends up in a script: it must stay inside a comment (a carriage return included,
        // which a .cmd cannot print)
        QString aapt2 = tmp + "/broken/aapt2";
        if (Platform::isWindows) aapt2 = fakeTool(aapt2, {}, "bad rm -rf ~/ x --password=hunter2hunter2", 2);
        else write(aapt2, "#!/bin/sh\nprintf 'bad\\rrm -rf ~/ x --password=hunter2hunter2\\n' >&2\nexit 2\n", true);
        pin({{"apktool", apktool}, {"jadx", jadx}, {"aapt2", aapt2}});
        const ToolProbe probe = probeTool("apktool");
        CHECK(probe.broken && probe.path == apktool && probe.version.isEmpty());
        CHECK(probe.problem.contains("exited with code 1") && probe.problem.contains("Unable to access jarfile") && probe.problem.contains(apktool));
        CHECK_EQ(toolVersion("apktool"), "");   // never the error as a version in a record
        CHECK(!probeTool("jadx").broken && probeTool("jadx").version == "jadx 1.5.1");
        CHECK(!probeTool("apkanalyzer").broken && probeTool("apkanalyzer").path.isEmpty());   // missing is not broken
        Ctx ctx;
        ctx.cwd = tmp;
        const QJsonObject d = call("toolkit.doctor", {{"category", "android"}}, ctx).toObject();
        QJsonObject a, j, m;
        for (const QJsonValue &v : d["tools"].toArray()) {
            if (v.toObject()["tool"] == "apktool") a = v.toObject();
            if (v.toObject()["tool"] == "jadx") j = v.toObject();
            if (v.toObject()["tool"] == "adb") m = v.toObject();
        }
        CHECK(a["found"] == QJsonValue(false) && a["status"] == "broken" && a["path"] == apktool && a["problem"].toString().contains("Unable to access jarfile"));
        // G13: the wrapper's own path stays, the jar it names outside the case does not, in the doctor's answer too
        CHECK(a["problem"].toString().contains("Unable to access jarfile <path>") && !a["problem"].toString().contains("/opt/apktool"));
        CHECK(!a.contains("version") && a["install"].toString().contains("apktool"));
        CHECK(j["found"] == QJsonValue(true) && j["status"] == "ok" && j["version"] == "jadx 1.5.1");
        CHECK(m["found"] == QJsonValue(false) && m["status"] == "missing");
        CHECK(d["broken"].toInt() == 2 && d["found"].toInt() == 1);
        // without version queries nothing is run, so nothing can be found broken
        const QJsonObject quick = call("toolkit.doctor", {{"category", "android"}, {"versions", false}}, ctx).toObject();
        CHECK(quick["broken"].toInt() == 0 && quick["found"].toInt() == 3);

        // surface-3: no file at a caller's path (it overwrote custody.log through MCP); the script comes back as text
        CHECK_THROWS(call("toolkit.install_script", {{"path", tmp + "/install.sh"}}, ctx), "refused");
        CHECK(!QFileInfo::exists(tmp + "/install.sh"));
        const QJsonObject script = call("toolkit.install_script", {}, ctx).toObject();
        CHECK(!script.contains("path") && !QFileInfo::exists(tmp + "/install-forensic-tools.sh"));
        QStringList repaired;
        for (const QJsonValue &v : script["repair"].toArray()) repaired << v.toObject()["tool"].toString();
        CHECK(repaired == (QStringList{"apktool", "aapt2"}));
        CHECK(!script["aur"].toArray().contains(QJsonValue("android-apktool")));   // installed already: reinstalling is the fix
        const QString text = script["script"].toString();
        CHECK(text.contains("# Found but cannot run") && text.contains("#   apktool: " + apktool + " cannot run"));
        // G13: what the broken wrapper said names a folder outside the case: only the wrapper's own path is shown
        CHECK(!text.contains("/opt/apktool/apktool.jar") && text.contains("Unable to access jarfile <path>"));
        CHECK(!probeTool("apktool").problem.contains("/opt/apktool") && probeTool("apktool").problem.contains(apktool));
        // the system image line names $SDKM, which is set before it whatever the SDK list holds
        CHECK(text.indexOf("SDKM=") >= 0 && text.indexOf("SDKM=") < text.indexOf("# \"$SDKM\" \"system-images"));
        CHECK(script["pacman"].toArray().contains(QJsonValue("qemu-system-aarch64")));   // not in qemu-base
        CHECK(text.contains("No AUR helper (yay or paru) found") == !script["aur"].toArray().isEmpty());
        CHECK_HIDES(text, "hunter2hunter2");
        for (const QString &line : text.split('\n'))
            if (line.contains("rm -rf") || line.contains("jarfile")) CHECK(line.startsWith('#'));
        qputenv("PATH", pathBefore);
        qunsetenv("NEBULA_FX_TOOL_DIRS");
        pin({});
    }

    // NEBULA_FX_TOOL_DIRS replaces the known places (PATH stays)
    fakeTool(home + "/.local/bin/nebula-probe-tool", {});
    fakeTool(tmp + "/dirs/nebula-probe-tool", {});
    qunsetenv("NEBULA_FX_TOOL_DIRS");
    CHECK_EQ(findTool("nebula-probe-tool"), home + "/.local/bin/nebula-probe-tool" + ext);
    qputenv("NEBULA_FX_TOOL_DIRS", (tmp + "/nowhere" + QDir::listSeparator() + tmp + "/dirs").toLocal8Bit());
    CHECK_EQ(findTool("nebula-probe-tool"), tmp + "/dirs/nebula-probe-tool" + ext);
    TestEnv::noToolDirs();
    CHECK(findTool("nebula-probe-tool").isEmpty());
    CHECK_EQ(findTool(onPath), QStandardPaths::findExecutable(onPath));
    qunsetenv("NEBULA_FX_TOOL_DIRS");

    // lab run 2, J: dexdump is a toolkit tool (the agents run it on a decoded copy's DEX files instead of writing a
    // parser), found in the newest build-tools of the SDK like apksigner and aapt2, and in the install script
    {
        const QByteArray pathBefore = qgetenv("PATH");
        qputenv("PATH", (tmp + "/empty-path").toLocal8Bit());
        qputenv("ANDROID_HOME", (tmp + "/sdk").toLocal8Bit());
        for (const char *v : {"9.0.0", "36.0.0", "34.0.0"}) fakeTool(tmp + "/sdk/build-tools/" + v + "/dexdump", {});
        const Tool *dexdump = toolInfo("dexdump");
        CHECK(dexdump && dexdump->category == "android" && dexdump->methods.isEmpty() && dexdump->install.contains("build-tools"));
        CHECK_EQ(findTool("dexdump"), tmp + "/sdk/build-tools/36.0.0/dexdump" + ext);
        qunsetenv("ANDROID_HOME");
        CHECK(findTool("dexdump").isEmpty() || !findTool("dexdump").startsWith(tmp + "/sdk"));
        qputenv("PATH", pathBefore);
    }
}

static void testRunTool(const QString &tmp) {
    if (!TestEnv::posix) {
        std::printf("skip: the tool-run records are checked with POSIX tools (head, sh, true); run() itself is checked on this system above\n");
        return;
    }
    auto c = Case::create(tmp + "/case", {{"title", "Core"}},
                          {{"authorization", QJsonObject{{"authorized_by", "Ana Lima (CISO, Example Ltd)"}, {"reference", "ENG-2026-041"}}}}, "examiner");
    Ctx ctx;
    ctx.actor = "examiner";
    ctx.cwd = c->dir();
    ctx.setCase(c);

    // the files hold the whole output; what the caller parses is capped; nothing is recorded as lost
    const QString out = c->dir() + "/derived-probe";
    RunOptions o;
    o.maxCapture = 1 << 20;
    RunResult r = runTool(ctx, "head", {"-c", "5000000", "/dev/zero"}, o, out);
    CHECK(r.ok() && r.truncated && r.out.size() == (1 << 20) && r.outBytes == 5000000);
    CHECK(QFileInfo(out + "/head.stdout.txt").size() == 5000000);
    CHECK(!QFileInfo::exists(out + "/head.stderr.txt"));   // nothing on stderr, no file
    QJsonObject d = lastEntry(*c, "tool.run");
    CHECK(d["truncated"] == QJsonValue(false) && d["stdout_bytes"].toInteger() == 5000000 && d["stdout_file"] == "head.stdout.txt");
    CHECK(d["timed_out"] == QJsonValue(false) && d["exit"].toInt() == 0);

    // in memory only: the record says part of it was not kept
    r = runTool(ctx, "head", {"-c", "3000000", "/dev/zero"}, o);
    d = lastEntry(*c, "tool.run");
    CHECK(r.truncated && d["truncated"] == QJsonValue(true) && d["stdout_bytes"].toInteger() == 3000000 && !d.contains("stdout_file"));

    // a planned stop is recorded as one
    RunOptions cap;
    cap.timeoutMs = 600;
    cap.timeoutEndsRun = true;
    r = runTool(ctx, "sh", {"-c", "echo capturing; exec sleep 30"}, cap, out);
    d = lastEntry(*c, "tool.run");
    CHECK(r.ok() && d["stopped_at_timeout"] == QJsonValue(true) && d["timed_out"] == QJsonValue(false) && d["exit"].toInt() == 0);
    CHECK(readAll(out + "/sh.stdout.txt") == "capturing\n");

    // credentials in the command and the environment stay out of the custody log
    RunOptions e;
    e.env = {"API_TOKEN=tok_1234567890abcdef", "NEBULA_ROLE=web"};
    runTool(ctx, "true", {"--password=hunter2hunter2", "Authorization: Bearer abc.def.ghi", "https://u:pw9@h.example/x?sig=s1g"}, e);
    d = lastEntry(*c, "tool.run");
    const QString rec = json(d);
    CHECK_HIDES(rec, "hunter2hunter2", "abc.def.ghi", "tok_1234567890abcdef", "pw9", "s1g");
    CHECK(d["env"].toArray().contains(QJsonValue("NEBULA_ROLE=web")));
    CHECK(d["command"].toString().contains("true '--password=hu…(14 chars, fp "));   // the program as found: /usr/bin/true

    // G12: every tool runs with one locale and UTC, whatever the examiner's machine uses, and the record says which
    {
        const QByteArray lang = qgetenv("LANGUAGE"), tz = qgetenv("TZ");
        qputenv("LANGUAGE", "pt_BR");
        qputenv("TZ", "America/Recife");
        r = runTool(ctx, "sh", {"-c", "printf '%s|%s|%s' \"$LC_ALL\" \"$TZ\" \"${LANGUAGE-unset}\""});
        CHECK_EQ(QString::fromUtf8(r.out), toolLocale() + "|UTC|unset");
        CHECK(toolLocale() == "C.UTF-8" || toolLocale() == "C");
        d = lastEntry(*c, "tool.run");
        CHECK(d["locale"].toString() == toolLocale() && d["tz"] == "UTC");
        RunOptions own;
        own.env = {"TZ=Europe/Lisbon"};   // a caller that needs another one says so
        CHECK_EQ(QString::fromUtf8(run("sh", {"-c", "printf %s \"$TZ\""}, own).out), "Europe/Lisbon");
        qputenv("LANGUAGE", lang);
        if (tz.isNull()) qunsetenv("TZ");
        else qputenv("TZ", tz);
        if (lang.isNull()) qunsetenv("LANGUAGE");
    }

    // G13: paths outside the case are not repeated in errors, custody or reports; the tool's own and the case's are
    {
        const QString home = Paths::home();
        CHECK_EQ(scrubPaths("Unable to access jarfile " + home + "/Work/client-x/apktool.jar.", {}), "Unable to access jarfile <path>.");
        CHECK_EQ(scrubPaths("cannot open ~/Work/client-x/a.bin: denied"), "cannot open <path>: denied");
        CHECK_EQ(scrubPaths("Unable to access jarfile /opt/x.jar"), "Unable to access jarfile <path>");
        CHECK_EQ(scrubPaths("/opt/tools/apktool: Unable to access jarfile /opt/x.jar", {"/opt/tools/apktool"}),
                 "/opt/tools/apktool: Unable to access jarfile <path>");
        CHECK_EQ(scrubPaths("jarfile:/srv/clients/acme/x.jar"), "jarfile:<path>");
        CHECK_EQ(scrubPaths("load C:\\Users\\bob\\Work\\acme\\x.dll failed"), "load <path> failed");
        CHECK_EQ(scrubPaths("load C:/Users/bob/Work/acme/x.dll failed"), "load <path> failed");
        CHECK_EQ(scrubPaths("C:/Tools/yara.exe: cannot open C:/Users/bob/x.bin", {"C:/Tools/yara.exe"}), "C:/Tools/yara.exe: cannot open <path>");
        CHECK_EQ(scrubPaths("/usr/bin/apktool: /dev/kvm busy, see https://example.org/a/b and a/b/c"),
                 "/usr/bin/apktool: /dev/kvm busy, see https://example.org/a/b and a/b/c");
        CHECK_EQ(scrubPaths(c->dir() + "/evidence/E-0001/a.so: bad ELF; /opt/x/y: no", {c->dir()}), c->dir() + "/evidence/E-0001/a.so: bad ELF; <path>: no");
        CHECK_EQ(scrubPaths(home + "/.local/bin/tool: needs " + home + "/Work/acme/lib.so", {home + "/.local/bin/tool"}),
                 home + "/.local/bin/tool: needs <path>");
        // a run's errText keeps the program and the case it worked in
        RunOptions in;
        in.cwd = c->dir();
        const RunResult bad = run("sh", {"-c", "echo \"missing " + home + "/Work/acme/x.jar and " + c->dir() + "/notes/a.txt\" >&2; exit 3"}, in);
        CHECK_EQ(bad.errText(), "missing <path> and " + c->dir() + "/notes/a.txt");
    }

    // G11: toolkit.clock records the workstation clock and how it is kept, and never sets it
    {
        const QByteArray pathBefore = qgetenv("PATH");
        const QString bin = tmp + "/clockbin";
        write(bin + "/timedatectl",
              "#!/bin/sh\ncase \"$1\" in\n show) printf 'Timezone=America/Recife\\nLocalRTC=no\\nNTP=yes\\nNTPSynchronized=yes\\n';;\n"
              " timesync-status) printf '       Server: 192.0.2.7 (ntp.example.org)\\n       Offset: +1.204ms\\n';;\n"
              " *) echo \"refusing $*\" >&2; touch '" + (tmp + "/clock-was-set").toUtf8() + "'; exit 1;;\nesac\n", true);
        qputenv("PATH", bin.toLocal8Bit());
        TestEnv::noToolDirs();
        const QJsonObject k = call("toolkit.clock", {}, ctx).toObject();
        CHECK(k["timezone"] == "America/Recife" && k["ntp_enabled"] == "yes" && k["ntp_synchronized"] == "yes" && k["rtc_in_local_time"] == "no");
        CHECK(k["ntp_service"] == "systemd-timesyncd" && k["ntp_server"] == "192.0.2.7 (ntp.example.org)" && k["ntp_offset"] == "+1.204ms");
        CHECK(QDateTime::fromString(k["utc"].toString(), Qt::ISODateWithMs).isValid() && k["utc"].toString().endsWith('Z'));
        CHECK(k["sources"].toArray().size() == 2 && !QFileInfo::exists(tmp + "/clock-was-set"));
        const QJsonObject logged = lastEntry(*c, "toolkit.clock");
        CHECK(logged["outcome"] == "ok" && logged["result"].toObject()["ntp_synchronized"] == "yes" && logged["result"].toObject()["utc"] == k["utc"]);
        // its runs are recorded like every other tool's (tool.run, with the command, the exit code and the locale)
        const auto clockRuns = [&](const QString &tool) {
            QStringList commands;
            for (const QJsonValue &v : c->custody())
                if (v.toObject()["action"].toString() == "tool.run" && v.toObject()["details"].toObject()["tool"].toString() == tool) {
                    const QJsonObject run = v.toObject()["details"].toObject();
                    CHECK(run["exit"].toInt() == 0 && run["tz"] == "UTC" && !run["timed_out"].toBool());
                    commands << run["command"].toString();
                }
            return commands;
        };
        const QStringList runs = clockRuns("timedatectl");
        CHECK(runs.size() == 2 && runs.value(0).endsWith("/timedatectl show") && runs.value(1).endsWith("/timedatectl timesync-status"));
        // chrony instead, and nothing at all: what is not known is said to be unknown
        TestEnv::unlink(bin + "/timedatectl");
        write(bin + "/chronyc", "#!/bin/sh\nprintf 'Reference ID    : C0000207 (ntp.example.org)\\nSystem time     : 0.000012 seconds fast of NTP time\\nLeap status     : Normal\\n'\n", true);
        const QJsonObject ch = call("toolkit.clock", {}, ctx).toObject();
        CHECK(ch["ntp_service"] == "chronyd" && ch["ntp_synchronized"] == "yes" && ch["ntp_offset"] == "0.000012 seconds fast of NTP time");
        CHECK(clockRuns("chronyc").size() == 1 && clockRuns("chronyc").value(0).endsWith("/chronyc tracking") && clockRuns("timedatectl").size() == 2);
        TestEnv::unlink(bin + "/chronyc");
        const QJsonObject none = call("toolkit.clock", {}, ctx).toObject();
        CHECK(none["ntp_synchronized"] == "unknown" && none["ntp_service"] == "unknown" && none["ntp_server"] == "unknown" && none["sources"].toArray().isEmpty());
        CHECK(!none["timezone"].toString().isEmpty());

        // surface-3: save=true keeps the install script in the case as a sealed, recorded artifact, never in its root
        const QJsonObject saved = call("toolkit.install_script", {{"save", true}}, ctx).toObject();
        const QString id = saved["id"].toString();
        CHECK(id.startsWith("D-") && saved["path"].toString().startsWith("derived/" + id + "-toolkit-install-script/"));
        CHECK(readAll(c->dir() + "/" + saved["path"].toString()) == saved["script"].toString().toUtf8());
        CHECK(c->derivedItem(id)["status"] == "sealed" && !QFileInfo::exists(c->dir() + "/install-forensic-tools.sh"));
        CHECK(lastEntry(*c, "derived.sealed")["id"] == id && lastEntry(*c, "toolkit.install_script")["outcome"] == "ok");
        // every tool is missing here: the AUR packages need a helper, and without one the script stops and says how
        const QString text = saved["script"].toString();
        CHECK(saved["aur"].toArray().contains(QJsonValue("android-apktool")) && text.contains("aur.archlinux.org/android-apktool.git") &&
              text.contains("    exit 1\nfi\n"));
        CHECK(text.contains("\"$SDKM\" \"build-tools;36.0.0\""));
        qputenv("PATH", pathBefore);
        qunsetenv("NEBULA_FX_TOOL_DIRS");
    }
    CHECK(c->verify()["ok"].toBool());
}

static void testOpenPane(const QString &tmp) {
    auto c = Case::create(tmp + "/case-panes", {{"title", "Panes"}},
                          {{"authorization", QJsonObject{{"authorized_by", "Ana Lima (CISO, Example Ltd)"}, {"reference", "ENG-2026-041"}}}}, "examiner");
    QList<QPair<QString, QJsonObject>> api;
    Ctx ctx;
    ctx.actor = "examiner";
    ctx.cwd = c->dir();
    ctx.setCase(c);
    ctx.callerPane = 3;
    ctx.api = [&](const QString &method, const QJsonObject &params) -> QJsonValue {
        api << qMakePair(method, params);
        if (method == "pane.split" || method == "agent.launch") return QJsonObject{{"pane", 7}};
        return QJsonObject();
    };
    const QString settings = Paths::configDir() + "/settings.json";
    write(settings, R"({"shell": "/bin/bash"})");
    const QString dir = tmp + "/a dir";
    QDir().mkpath(dir);

    // refused before any pane opens
    CHECK_THROWS(openPane(ctx, {"tool", "x\x15touch ./PWN #"}, dir), "control character");
    CHECK_THROWS(openPane(ctx, {"tool"}, dir, "right", {"-Stouch ./PWN"}), "NAME=value");
    CHECK_THROWS(openPane(ctx, {"tool"}, tmp + "/bad\ndir"), "control character");
    CHECK(api.isEmpty());

    const int pane = openPane(ctx, {"tool", "a b"}, dir, "right", {"API_TOKEN=tok_secret_value_123"});
    CHECK(pane == 7);
    CHECK(api.size() == 2);
    if (api.size() == 2) {
        CHECK_EQ(api[0].first, "pane.split");
        CHECK_EQ(api[1].second["text"].toString(), "cd '" + dir + "'; env 'API_TOKEN=tok_secret_value_123' tool 'a b'");
    }
    const QJsonObject d = lastEntry(*c, "pane.opened");
    CHECK(d["command"].toString().startsWith("env 'API_TOKEN=tok_…(20 chars, fp "));
    CHECK_HIDES(d["command"].toString(), "tok_secret_value_123");

    // a fish pane gets fish quoting, cd included
    write(settings, R"({"shell": "/usr/bin/fish"})");
    api.clear();
    openPane(ctx, {"frida", "end\\"}, dir + "\\x");
    if (api.size() == 2) CHECK_EQ(api[1].second["text"].toString(), "cd '" + dir + "\\x'; frida 'end\\\\'");
    TestEnv::unlink(settings);
}

int main(int argc, char **argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);   // the FAIL lines before an uncaught exception still show
    TestEnv::reportUncaught();
    QCoreApplication app(argc, argv);
    QTemporaryDir tmpDir;
    const QString tmp = tmpDir.path(), home = tmp + "/home";
    QDir().mkpath(home);
    // every path the core reads (forensics.json, settings.json, ~/.local/bin) lives in the throw-away HOME
    TestEnv::setHome(home);
    qputenv("APPDATA", (home + "/AppData/Roaming").toLocal8Bit());
    qputenv("NEBULA_SOCKET", (tmp + "/none.sock").toLocal8Bit());
    for (const char *v : {"ANDROID_HOME", "ANDROID_SDK_ROOT", "GHIDRA_INSTALL_DIR", "NEBULA_FX_TOOL_DIRS", "NEBULA_CASE", "NEBULA_ROLE"}) qunsetenv(v);

    testPatterns();
    testRedactTwice();
    testRedactCount();
    testCredentialFlags();
    testHeaderPairs();
    testNotCredentials();
    testRedactionGaps();
    testRegister();
    testRegisterPrefixes();
    testSessionIds();
    testPlatform();
    testPaneCommands(tmp);
    testCommandRecords();
    testRun(tmp);
    testTools(tmp, home);
    testRunTool(tmp);
    testOpenPane(tmp);

    std::printf(failures ? "%d failure(s)\n" : "ok\n", failures);
    return failures ? 1 : 0;
}
