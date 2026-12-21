// report.build against throw-away cases: a case with every kind of record, hostile text and credentials pasted into
// it, a case whose evidence, findings and scope were changed behind nebula's back, a case with a history (failed
// checks, refusals of every kind, unfinished steps, annotations, notes), a web-only case, races with the build (steps
// recorded while it reads, links planted while it writes), reports that would replace others, and a case too big for
// the viewer. Also the dashboard, which must never be written through a link. The generated documents go through the
// real view checker (renderer/dist/core.js).
//   test_fx_report <tests/fx dir>
#include "forensics/case.h"
#include "forensics/dashboard.h"
#include "forensics/fx.h"
#include "forensics/patterns.h"
#include "forensics/report.h"
#include "views/viewengine.h"
#include "platform.h"
#include "testenv.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <cstdio>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)
#define CHECK_EQ(a, b) do { const QString _a = (a), _b = (b); if (_a != _b) { std::printf("FAIL %s:%d  [%s] != [%s]\n", __FILE__, __LINE__, qPrintable(_a), qPrintable(_b)); ++failures; } } while (0)
#define CHECK_THROWS(expr, needle) do { bool _t = false; try { expr; } catch (const Fx::Error &e) { _t = true; if (!e.message().contains(needle)) { std::printf("FAIL %s:%d  error [%s] lacks [%s]\n", __FILE__, __LINE__, qPrintable(e.message()), needle); ++failures; } } \
    if (!_t) { std::printf("FAIL %s:%d  %s did not throw\n", __FILE__, __LINE__, #expr); ++failures; } } while (0)

using namespace Fx;

static QJsonObject scope() {
    return {{"authorization", QJsonObject{{"authorized_by", "Ana Lima (CISO, Example Ltd)"}, {"reference", "ENG-2026-041"}, {"statement", "Static and dynamic review of the Example app"}}},
            {"targets", QJsonObject{{"hosts", QJsonArray{"example.com", "*.api.example.com"}}, {"packages", QJsonArray{"com.example.app"}}}},
            {"rules", QJsonArray{"test accounts only", "no writes to production: `prod` is *off limits*"}}};
}

static QByteArray read(const QString &path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

static void write(const QString &path, const QByteArray &data) {
    QFile f(path);
    if (f.open(QIODevice::WriteOnly)) f.write(data);
}

// The text of the "## ..." section whose heading contains `heading`, up to the next "## " heading
static QString section(const QString &src, const QString &heading) {
    const QStringList lines = src.split('\n');
    QString out;
    bool in = false;
    for (const QString &l : lines) {
        if (l.startsWith("## ")) {
            if (in) break;
            in = l.contains(heading);
            continue;
        }
        if (in) out += l + '\n';
    }
    return out;
}

static int count(const QString &hay, const QString &needle) { return int(hay.count(needle)); }

// The details of the last custody entry
static QJsonObject lastDetails(Case &c) { return c.custody().last().toObject()["details"].toObject(); }

// The diagram's key of the node whose label is, or starts with, id ("n3" for `  n3["D-0001 apk-triage"]`)
static QString nodeKey(const QString &lineage, const QString &id) {
    static const QRegularExpression re("^\\s+(n\\d+)\\[\\(?\"([^\"]*)\"\\)?\\]$", QRegularExpression::MultilineOption);
    for (auto it = re.globalMatch(lineage); it.hasNext();) {
        const auto m = it.next();
        if (m.captured(2) == id || m.captured(2).startsWith(id + " ")) return m.captured(1);
    }
    return {};
}

// The keys the diagram outlines in red
static QStringList failedKeys(const QString &lineage) {
    static const QRegularExpression re("^\\s+class ([n0-9,]+) failed$", QRegularExpression::MultilineOption);
    const auto m = re.match(lineage);
    return m.hasMatch() ? m.captured(1).split(',') : QStringList();
}

// What is in a folder, hidden files included
static QStringList entries(const QString &dir) { return QDir(dir).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot); }

// A report.build call that must be refused; returns the message
static QString refusal(const QJsonObject &params, Ctx &ctx) {
    try {
        call("report.build", params, ctx);
    } catch (const Refused &e) {
        return e.message();
    } catch (const Error &e) {
        return "NOT REFUSED (error): " + e.message();
    }
    return "NOT REFUSED";
}

// Credentials pasted into the case's text by agents and tools; none may reach a report, its JSON twin or its result
static const QString kJwt = "eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiJ1c2VyLTQyIiwiaWF0IjoxNzAwMDAwMDAwfQ.c2lnbmF0dXJlLXZhbHVlLWhlcmU";
static const QStringList kSecrets{kJwt, "hunter2hunter2", "SECRETQUERYVALUE123", "AKIAIOSFODNN7EXAMPLE", "SESSIONCOOKIEVALUE42"};

static QStringList leaked(const QByteArray &data) {
    QStringList l;
    for (const QString &s : kSecrets)
        if (data.contains(s.toUtf8())) l << s;
    return l;
}

struct CheckResult {
    int errors = 0, warnings = 0;
    QString title;
    QJsonArray blocks;
};

static CheckResult checkDoc(const QString &path) {
    CheckResult r;
    const QJsonObject c = ViewEngine::instance().check(QString::fromUtf8(read(path)), QFileInfo(path).absolutePath());
    if (c.contains("fatal")) {
        std::printf("FAIL checker: %s\n", qPrintable(c["fatal"].toString()));
        r.errors = 1;
        return r;
    }
    for (const QJsonValue &v : c["diagnostics"].toArray()) {
        const QJsonObject d = v.toObject();
        if (d["severity"].toString() == "error") ++r.errors; else ++r.warnings;
        std::printf("  %s line %d %s: %s %s\n", qPrintable(d["severity"].toString()), d["line"].toInt(), qPrintable(d["component"].toString()),
                    qPrintable(d["message"].toString()), qPrintable(d["hint"].toString()));
    }
    r.title = c["title"].toString();
    r.blocks = c["blocks"].toArray();
    return r;
}

int main(int argc, char **argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);   // the FAIL lines before an uncaught exception still show
    TestEnv::reportUncaught();
    QCoreApplication app(argc, argv);
    QTemporaryDir tmp;
    // FX_REPORT_KEEP=1 keeps the cases and their reports, to read them
    if (qEnvironmentVariableIsSet("FX_REPORT_KEEP")) {
        tmp.setAutoRemove(false);
        std::printf("kept: %s\n", qPrintable(tmp.path()));
    }
    // hermetic: no user configuration, no running nebula, no tools found outside PATH (the report runs none, but it
    // names tools, and toolkit lookups must not depend on this machine)
    TestEnv::setHome(tmp.path());
    qputenv("NEBULA_SOCKET", (tmp.path() + "/no-socket").toUtf8());
    TestEnv::noToolDirs();

    // --- the escapers on their own ---------------------------------------------------------------------------------
    {
        using namespace Fx::Report;
        CHECK_EQ(mdInline("a `b` *c* _d_ [e](f) <g> #h |i| ~j~ $k$ &amp; \\"), "a \\`b\\` \\*c\\* \\_d\\_ \\[e\\](f) \\<g\\> \\#h \\|i\\| \\~j\\~ \\$k\\$ \\&amp; \\\\");
        CHECK_EQ(mdInline("line one\nline two"), "line one line two");
        CHECK_EQ(mdInline("- item"), "\\- item");
        CHECK_EQ(mdInline("12. step"), "12\\. step");
        CHECK_EQ(mdInline("---"), "\\---");
        CHECK_EQ(mdBlock("a\nb\n\n\n```\n  - x"), "a\\\nb\n\n\\`\\`\\`\\\n  \\- x");
        CHECK_EQ(yamlString("a \"b\"\n: #c"), "\"a \\\"b\\\"\\n: #c\"");
        // built from code points: the compiler rightly warns about a literal bidi override in the source
        CHECK_EQ(clean(QString("a") + QChar(0x202e) + "b" + QChar(0x01) + "c\r\nd"), QString("a") + QChar(0xfffd) + "b" + QChar(0xfffd) + "c\nd");
        CHECK(mdInline(QString(700, 'x')).contains("more characters"));
        CHECK_EQ(clip(QString(5, 'a') + QString::fromUtf8("\xF0\x9F\x98\x80") + "b", 6), "aaaaa …");   // never half a surrogate pair
        CHECK_EQ(clip("a\n\tb", 10), "a b");

        // lab P08: text that is already masked prints as it is. Masking a mask again printed a wrong length and the
        // fingerprint of the mask ("aws_secret_access_key=L…(8 chars, fp dbc59195) chars) at 0x2080").
        const QString ell = QString(QChar(0x2026));
        const QStringList masked{"aws_secret_access_key=LabS" + ell + "(38 chars) at 0x2080",                 // without the fingerprint
                                 "the note L" + ell + "(10 chars, fp f1f27ad5)) stays",                         // as Patterns writes it
                                 "key AKIA" + ell + "(20 chars, fp 3f2a9c1b) and AKIA" + ell + "(20 chars, fp 3f2a9c1b)",
                                 "cut short by a length limit: password=hu" + ell + "(14 chars, fp 3f",       // the custody log's cut
                                 "cut in its length: token=AKIA" + ell + "(2"};
        for (const QString &s : masked) {
            CHECK_EQ(scrub(s), s);
            CHECK_EQ(scrubJson(QJsonObject{{"summary", s}, {"password", s}}).toObject()["summary"].toString(), s);
        }
        // a clear value next to a mask is still masked, and masking twice changes nothing
        const QString both = "aws_secret_access_key=LabS" + ell + "(38 chars) and password=hunter2hunter2";
        CHECK(scrub(both).startsWith("aws_secret_access_key=LabS" + ell + "(38 chars) and password=hu" + ell + "(14 chars, fp "));
        CHECK(!scrub(both).contains("hunter2hunter2"));
        CHECK_EQ(scrub(scrub(both)), scrub(both));
        // a cut never falls inside a mask: it moves to before it
        CHECK_EQ(leftOf("abc AKIA" + ell + "(20 chars, fp 3f2a9c1b) def", 12), "abc ");
        CHECK_EQ(leftOf("abc AKIA" + ell + "(20 chars, fp 3f2a9c1b) def", 31), "abc ");
        CHECK_EQ(leftOf("abc AKIA" + ell + "(20 chars, fp 3f2a9c1b) def", 32), "abc AKIA" + ell + "(20 chars, fp 3f2a9c1b)");
        CHECK(!clip("x AKIA" + ell + "(20 chars, fp 3f2a9c1b) y", 10).contains("AKIA"));
    }

    // --- the file primitives: nothing is written through a link, a name already taken is never replaced ------------
    {
        using namespace Fx::Report;
        const QString d = tmp.path() + "/prim";
        QDir().mkpath(d + "/real");
        const QString outside = tmp.path() + "/prim-outside";
        QDir().mkpath(outside);
        writeNew(d + "/a.part", "one");
        CHECK_THROWS(writeNew(d + "/a.part", "two"), "cannot create");                 // exclusive
        CHECK_EQ(QString::fromUtf8(read(d + "/a.part")), "one");
        commitNew(d + "/a.part", d + "/a.txt");
        CHECK(!QFileInfo::exists(d + "/a.part") && QString::fromUtf8(read(d + "/a.txt")) == "one");
        writeNew(d + "/b.part", "two");
        CHECK_THROWS(commitNew(d + "/b.part", d + "/a.txt"), "already there");          // never over a file
        CHECK_EQ(QString::fromUtf8(read(d + "/a.txt")), "one");
        commitReplace(d + "/b.part", d + "/a.txt");                                     // the dashboard's way: in one step
        CHECK_EQ(QString::fromUtf8(read(d + "/a.txt")), "two");
        const QString p = partName(d + "/x.neb");
        CHECK(p.startsWith(d + "/.x.neb.") && p.endsWith(".part") && p != partName(d + "/x.neb"));
        if (TestEnv::link(outside + "/target.txt", d + "/dangling.txt") && TestEnv::link(outside, d + "/out")) {
            writeNew(d + "/c.part", "three");
            CHECK_THROWS(commitNew(d + "/c.part", d + "/dangling.txt"), "already there");   // a link to nowhere is something
            CHECK_THROWS(writeNew(d + "/dangling.txt", "x"), "a link is there");
            CHECK(!QFileInfo::exists(outside + "/target.txt"));
            commitReplace(d + "/c.part", d + "/dangling.txt");                             // replaced, not followed
            CHECK(!isLink(d + "/dangling.txt") && !QFileInfo::exists(outside + "/target.txt"));
            CHECK(isLink(d + "/out") && !isLink(d + "/real"));
            CHECK_EQ(linkOnTheWay(d, d + "/out/sub/x.neb"), "out");
            CHECK_EQ(linkOnTheWay(d, d + "/real/sub/x.neb"), "");
            bool refused = false;
            try {
                makeFolders(d, d + "/out/sub");
            } catch (const Refused &) {
                refused = true;
            }
            CHECK(refused);
            CHECK(entries(outside).isEmpty());                                               // nothing made through it
            makeFolders(d, d + "/real/sub/deeper");
            CHECK(QFileInfo(d + "/real/sub/deeper").isDir());
        } else {
            std::printf("note: no symbolic links here; the link checks were skipped\n");
        }
    }

    // --- a case with every kind of record, and hostile text where agents write -------------------------------------
    const QString dir = tmp.path() + "/case";
    auto c = Case::create(dir, {{"title", "Example app review"}, {"examiner", "enrell"}, {"purpose", "Does the app leak session tokens?"},
                                {"methodology", QJsonArray{"mobile", "web"}}},
                          scope(), "lead");

    const QJsonObject apk = c->addEvidenceData("PK\x03\x04 not really an apk", "app.apk",
                                               {{"source", "adb pull /data/app/com.example.app/base.apk"}, {"method", "adb pull"}, {"tool", "adb"},
                                                {"tool_version", "Android Debug Bridge version 1.0.41"}, {"acquired_from", "emulator-5554"},
                                                {"description", "the installed APK"}}, "mobile-static");
    const QJsonObject dex = c->addEvidenceData("dex\n035", "classes `x` $y$ [z].dex", {{"source", "unzip of E-0001"}, {"method", "extraction"}, {"parent", "E-0001"}}, "mobile-static");
    CHECK_EQ(apk["id"].toString(), "E-0001");
    CHECK_EQ(dex["id"].toString(), "E-0002");
    // a capture whose source URL carries a token in its query
    const QJsonObject har = c->addEvidenceData("{\"log\": {}}", "session.har",
                                               {{"source", "https://api.example.com/v1/session?access_token=SECRETQUERYVALUE123&page=2"}, {"method", "proxy capture"}},
                                               "network");
    CHECK_EQ(har["id"].toString(), "E-0003");

    const QString dd = c->beginDerived("apk-triage", {{"inputs", QJsonArray{"E-0001", "E-0002"}}, {"tool", "jadx"}, {"tool_version", "1.5.1"},
                                                      {"command", "jadx -d out app.apk"}});
    write(dd + "/triage.json", "{\"permissions\": []}");
    write(dd + "/triage.md", "# triage\n");
    const QJsonObject sealed = c->sealDerived(dd, {{"summary", "manifest, permissions"}}, "mobile-static");
    CHECK_EQ(sealed["id"].toString(), "D-0001");
    c->beginDerived("frida-trace", {{"inputs", QJsonArray{"E-0001"}}, {"tool", "frida"}});   // left open: a limitation
    // a tool that failed: its artifact is closed as failed, with a reason that quotes a credential from its output
    const QString fd = c->beginDerived("apk-decode", {{"inputs", QJsonArray{"E-0001"}}, {"tool", "apktool"}, {"command", "apktool d app.apk"}});
    write(fd + "/apktool.stderr.txt", "brut.androlib.AndrolibException\n");
    c->failDerived(fd, "apktool exited 1 after a request with Authorization: Bearer " + kJwt, {}, "mobile-static");   // D-0003
    // a step that never ran: discarded, and its id not given out again
    c->discardDerived(c->beginDerived("strings", {{"inputs", QJsonArray{"E-0002"}}}), "mobile-static");   // D-0004

    // what runTool and a failing method leave in the custody log
    c->log("mobile-static", "tool.run", {{"tool", "jadx"}, {"version", "jadx 1.5.1"}, {"command", "jadx -d out app.apk"}, {"exit", 0}, {"ms", 1200},
                                         {"timed_out", false}, {"truncated", true}});
    c->log("mobile-static", "tool.run", {{"tool", "jadx"}, {"version", "jadx 1.5.1"}, {"command", "jadx --help"}, {"exit", 1}, {"ms", 40}, {"timed_out", false}});
    // a capture that ended at its planned time is not a failure
    c->log("mobile-dynamic", "tool.run", {{"tool", "adb"}, {"version", "Android Debug Bridge version 1.0.41"}, {"command", "adb logcat -d"}, {"exit", 0},
                                          {"ms", 30000}, {"timed_out", false}, {"stopped_at_timeout", true}});
    c->log("mobile-static", "apk.decode", {{"params", QJsonObject{{"evidence", "E-0001"}}}, {"outcome", "error"},
                                           {"error", "apktool is not installed (decodes AndroidManifest.xml). Install: pacman -S android-apktool"}});
    c->log("mobile-dynamic", "frida.run", {{"outcome", "error"}, {"error", "the app com.example.app is not installed on emulator-5554"}});
    // what the dispatcher records for a step the case's rules stopped before it ran
    c->log("network", "web.acquire", {{"outcome", "refused"}, {"error", "out of scope: evil.invalid is not in the case scope (case.scope add_hosts=evil.invalid)"}});

    const QString hostileTitle = "Token `leaks` --- in *logs*: {a: [b]} & #tag | ~x~ $x$ [@key] ![img](../../etc/passwd) \"q\" 'r' %s";
    const QString hostileSummary = "The token shows in logcat.\n```js\nalert(1)\n```\n---\n# not a heading\n- not a list\n1. not ordered\n> not a quote\n"
                                   "$$\n\\frac{1}{\n$$\n<script>x</script>\n    indented\n~~~\nend";
    const QJsonObject f1 = c->addFinding({{"title", hostileTitle}, {"summary", hostileSummary}, {"severity", "high"}, {"category", "MASVS-STORAGE-2"},
                                          {"evidence", QJsonArray{"E-0001", "D-0001"}}, {"steps", QJsonArray{"Run `adb logcat`", "- grep token", "```"}},
                                          {"confidence", "high"}, {"hypothesis", "Debug logging left on.\nAlternative: a test build (ruled out: release signer)."},
                                          {"impact", "Any app with READ_LOGS on old Android reads the token."}, {"recommendation", "Remove the log call."}},
                                         "mobile-static");
    const QJsonObject f2 = c->addFinding({{"title", "Cleartext HTTP to api.example.com"}, {"summary", "Plain HTTP login."}, {"severity", "critical"},
                                          {"category", "MASVS-NETWORK-1"}, {"evidence", QJsonArray{"E-0002"}}}, "network");
    // as an agent writes it, through the dispatcher: the strict formats (the key, the JWT) are masked before the finding
    // is stored, and the caller is told; the custody entry of the call masks the password, which the register learns
    Ctx agent;
    agent.actor = "mobile-static";
    agent.cwd = dir;
    const QJsonObject f3 = call("finding.add", {{"title", "Draft lead about the WebView bridge"},
                                                {"summary", "Maybe exposed. The bridge sends password=hunter2hunter2 and the key AKIAIOSFODNN7EXAMPLE."},
                                                {"severity", "medium"}, {"evidence", QJsonArray{"D-0001", "D-0003"}},
                                                {"steps", QJsonArray{"curl -H 'Authorization: Bearer " + kJwt + "' https://api.example.com/v1/me"}}},
                               agent).toObject();
    CHECK(f3["masked"].toArray().size() == 2 && f3["masked_note"].toString().contains("the value with fingerprint "));
    CHECK(!f3["summary"].toString().contains("AKIAIOSFODNN7EXAMPLE") && f3["summary"].toString().contains("password=hunter2hunter2"));
    CHECK(!QString::fromUtf8(read(dir + "/findings.json")).contains(kJwt) && !QString::fromUtf8(read(dir + "/findings.json")).contains("AKIAIOSFODNN7EXAMPLE"));
    const QJsonObject f4 = c->addFinding({{"title", "Needs work: backup flag"}, {"summary", "allowBackup is true"}, {"severity", "low"},
                                          {"evidence", QJsonArray{"E-0001"}}}, "mobile-static");
    const QJsonObject f5 = c->addFinding({{"title", "Refuted: debuggable build"}, {"summary", "android:debuggable seemed true"}, {"severity", "high"},
                                          {"evidence", QJsonArray{"E-0001"}}}, "mobile-static");
    const QJsonObject f6 = c->addFinding({{"title", "Withdrawn: duplicate of F-001"}, {"summary", "dup"}, {"evidence", QJsonArray{"E-0001"}}}, "mobile-static");
    // review notes as the review rules want them: long enough, and a verdict cites what the finding cites
    c->reviewFinding(f1["id"].toString(), "verified", "Re-ran ``` logcat on a clean emulator with E-0001 installed; token visible. $5 and [@x]", "reviewer");
    Ctx reviewer;
    reviewer.actor = "reviewer";
    reviewer.cwd = dir;
    call("finding.review", {{"id", f2["id"].toString()}, {"verdict", "verified"},
                            {"notes", "Replayed the capture E-0002 with Cookie: sessionid=SESSIONCOOKIEVALUE42 and saw the login."}}, reviewer);
    c->reviewFinding(f4["id"].toString(), "needs-work", "Which build was this? Name the APK.", "reviewer");
    c->reviewFinding(f5["id"].toString(), "refuted", "Manifest in D-0001 says false.", "reviewer");
    c->updateFinding(f6["id"].toString(), {{"status", "withdrawn"}}, "mobile-static");

    c->addEvent({{"time", "2026-12-17T10:00:00Z"}, {"description", "App installed --- `pm install` | $x$"}, {"source", "E-0001"}, {"kind", "install"}}, "mobile-static");
    c->addEvent({{"time", "2026-12-17T10:05:00-03:00"}, {"description", "Token logged with key AKIAIOSFODNN7EXAMPLE"}, {"source", "D-0001"}, {"kind", "log"}},
                "mobile-dynamic");

    // the call, as an agent makes it, with a nebula that records what it is asked to show
    QList<QPair<QString, QJsonObject>> apiCalls;
    Ctx ctx;
    ctx.actor = "reporter";
    ctx.cwd = dir + "/notes";
    ctx.callerPane = 7;
    ctx.api = [&](const QString &method, const QJsonObject &params) -> QJsonValue {
        apiCalls << qMakePair(method, params);
        return QJsonObject{{"view", 3}};
    };
    const QString reportTitle = "Report: \"quoted\" --- #1 `x` [a]: {b} & *c*";
    const QJsonObject r = call("report.build", {{"title", reportTitle}}, ctx).toObject();
    const QString path = r["path"].toString();
    std::printf("report: %s\n", qPrintable(path));
    CHECK(QFileInfo(path).isFile());
    CHECK(path.startsWith(dir + "/reports/report-") && path.endsWith(".neb"));
    CHECK(QFileInfo(r["json"].toString()).isFile());
    const QByteArray bytes = read(path);
    const QString src = QString::fromUtf8(bytes);
    CHECK_EQ(r["sha256"].toString(), sha256Hex(bytes));

    // the real checker: zero errors (and the hostile text produced no image, citation or math problems)
    const CheckResult chk = checkDoc(path);
    CHECK(chk.errors == 0);
    CHECK(chk.warnings == 0);
    CHECK(r["checker"].toObject()["errors"].toInt() == 0);
    CHECK(r["checker"].toObject().contains("warnings"));
    CHECK_EQ(chk.title, reportTitle);   // the front matter survived the title intact
    // only the components the report writes; none smuggled in by a fence in someone's text
    for (const QJsonValue &b : chk.blocks) {
        const QJsonObject o = b.toObject();
        CHECK(o["ok"].toBool());
        if (o["type"].toString() == "component")
            CHECK(QStringList({"stats", "table", "checklist", "callout", "diagram", "provenance"}).contains(o["component"].toString()));
    }
    int fences = 0;
    for (const QString &l : src.split('\n')) {
        if (l.startsWith("```") || l.startsWith("~~~")) ++fences;
        CHECK(!l.startsWith("```") || l == "```" || l.startsWith("```nebula:") || l == "```mermaid");
    }
    CHECK(fences % 2 == 0);
    CHECK_EQ(QString::number(count(src, "\n---\n")), "1");   // only the front matter's closing line
    CHECK(src.contains("Token \\`leaks\\` --- in \\*logs\\*"));

    // sections: verified (critical first), unverified, refuted and withdrawn in the appendix
    const QString verified = section(src, "Verified findings");
    const QString unverified = section(src, "Unverified findings");
    const QString appendix = section(src, "Appendix A");
    CHECK(verified.contains("F-001") && verified.contains("F-002"));
    CHECK(verified.indexOf("F-002") < verified.indexOf("F-001"));
    CHECK(verified.contains("Re-ran"));                    // the reviewer's notes
    CHECK(verified.contains("reviewer"));
    CHECK(verified.contains(apk["sha256"].toString()));    // the evidence table with hashes
    CHECK(verified.contains("Run \\`adb logcat\\`"));      // reproduction steps
    CHECK(!verified.contains("Draft lead") && !verified.contains("Needs work") && !verified.contains("Refuted: debuggable"));
    CHECK(unverified.contains("Draft lead about the WebView bridge") && unverified.contains("Needs work: backup flag"));
    CHECK(unverified.contains("Not verified"));
    CHECK(!unverified.contains("Cleartext HTTP") && !unverified.contains("Refuted: debuggable"));
    CHECK_EQ(QString::number(count(src, "Draft lead about the WebView bridge")), "1");
    CHECK(appendix.contains("Refuted: debuggable build") && appendix.contains("Manifest in D-0001 says false"));
    CHECK(appendix.contains("Withdrawn: duplicate"));
    CHECK(!appendix.contains("Draft lead"));
    CHECK(r["findings"].toObject()["verified"].toInt() == 2 && r["findings"].toObject()["unverified"].toInt() == 2);

    // the other sections
    CHECK(section(src, "Authorization and scope").contains("ENG-2026-041"));
    CHECK(section(src, "Authorization and scope").contains("no writes to production: \\`prod\\` is \\*off limits\\*"));
    const QString method = section(src, "Methodology");
    for (const char *s : {"ISO/IEC 27037:2012", "ISO/IEC 27041:2015", "ISO/IEC 27042:2015", "ISO/IEC 27043:2015", "NIST SP 800-86", "NIST SP 800-101 Rev. 1",
                          "OWASP WSTG v4.2", "OWASP MASTG", "OWASP MASVS v2", "ACPO"})
        CHECK(method.contains(s));
    CHECK(method.contains("Independent review") && method.contains("status: \"done\""));
    CHECK(method.contains("verified again by this report"));
    CHECK(method.contains("refused by the case's rules"));
    CHECK(section(src, "Evidence register").contains(dex["sha256"].toString()));
    const QString derived = section(src, "Derived artifacts");
    CHECK(derived.contains("jadx -d out app.apk"));
    // failed, open and discarded artifacts are each their own state, not "unsealed"
    CHECK(derived.contains("failed: apktool exited 1"));
    CHECK(derived.contains("open (not sealed)"));
    CHECK(derived.contains("D-0004 (strings)") && derived.contains("Discarded"));
    CHECK(unverified.contains("its tool failed (apktool exited 1"));   // what a draft cites, with the failure
    const QString lineage = section(src, "Evidence lineage");
    // node keys are the diagram's own (n0, n1, ...); a record's id shows only in its label
    const QString kE1 = nodeKey(lineage, "E-0001"), kE2 = nodeKey(lineage, "E-0002"), kD1 = nodeKey(lineage, "D-0001");
    CHECK(!kE1.isEmpty() && !kE2.isEmpty() && !kD1.isEmpty());
    CHECK(lineage.contains(kE1 + " --> " + kD1 + "\n") && lineage.contains(kE2 + " --> " + kD1 + "\n") && lineage.contains(kE1 + " -.-> " + kE2 + "\n"));
    CHECK(lineage.contains("[(\"E-0002 classes x y z .dex\")]"));
    CHECK(lineage.contains("[\"D-0003 failed apk-decode\"]") && lineage.contains("[\"D-0002 open frida-trace\"]"));
    CHECK(nodeKey(lineage, "D-0004").isEmpty());
    CHECK(!lineage.contains("E0001") && !lineage.contains("D0001"));
    CHECK(section(src, "Timeline").contains("App installed --- `pm install` | $x$"));   // table cells are plain text, quoted
    const QString tools = section(src, "Tool inventory");
    CHECK(tools.contains("jadx 1.5.1") && tools.contains("Android Debug Bridge version 1.0.41"));
    const QString auth = section(src, "Authorization and scope");
    CHECK(auth.contains("Refused steps") && auth.contains("web.acquire") && auth.contains("evil.invalid"));
    CHECK(!auth.contains("was changed outside nebula"));
    const QString limits = section(src, "Limitations");
    CHECK(limits.contains("apktool"));                     // the tool that was missing
    CHECK(limits.contains("apk.decode"));                  // the failed step
    CHECK(limits.contains("derived.failed D-0003"));       // the failed artifact is a failed step
    CHECK(!limits.contains("tool.run adb"));               // a capture that ran for its planned time did not fail
    CHECK(limits.contains("never sealed"));                // the open derived artifact
    CHECK(limits.contains("1 derived artifact(s) hold a tool run that failed"));
    CHECK(limits.contains("1 step(s) were refused and did not run"));
    CHECK(limits.contains("1 tool run(s) wrote more output than nebula kept"));
    CHECK(limits.contains("2 finding(s) were not independently verified"));
    CHECK(section(src, "Sign-off").contains("enrell"));

    // no credential pasted into the case reaches the report, its twin, its result or its custody entry; their masks do
    CHECK_EQ(leaked(bytes).join(", "), "");
    CHECK_EQ(leaked(read(r["json"].toString())).join(", "), "");
    CHECK_EQ(leaked(QJsonDocument(r).toJson()).join(", "), "");
    CHECK(src.contains("chars, fp "));
    CHECK(unverified.contains("password=hu…(14 chars, fp "));   // the mask policy: 2 leading characters from 12 on
    CHECK(section(src, "Evidence register").contains("access_token=") && section(src, "Evidence register").contains("page=…(1 chars, fp "));

    // integrity: the head hash stated is the hash of the last custody entry the report covers
    const QString head = r["custody_head"].toString();
    CHECK(head.size() == 64);
    CHECK(src.contains(head));
    CHECK(r["integrity_ok"].toBool());
    CHECK(!src.contains("INTEGRITY CHECK FAILED"));
    const QJsonArray custody = c->custody();
    const int n = r["custody_entries"].toInt();
    CHECK(n > 0 && n < custody.size());
    CHECK_EQ(custody[n - 1].toObject()["hash"].toString(), head);
    // the dispatcher recorded the call, with the report's hash
    const QJsonObject last = custody.last().toObject();
    CHECK_EQ(last["action"].toString(), "report.build");
    CHECK_EQ(last["details"].toObject()["result"].toObject()["sha256"].toString(), r["sha256"].toString());
    CHECK_EQ(leaked(QJsonDocument(last).toJson()).join(", "), "");

    // the JSON twin
    const QJsonObject twin = QJsonDocument::fromJson(read(r["json"].toString())).object();
    CHECK(twin["format"].toInt() == 4);
    // what the report had to mask in text agents wrote: where, never the values (the password in F-003's summary and
    // the cookie in F-002's review, which the register learnt from the custody entries of those calls)
    {
        QStringList where;
        for (const QJsonValue &w : r["rewritten"].toArray()) where << w.toObject()["where"].toString();
        CHECK(where.contains("F-003 summary"));
        CHECK(where.contains("F-002 reviews[0].notes"));
        CHECK(r["warning"].toString().contains("the value with fingerprint"));
        CHECK(twin["rewritten"].toObject()["count"].toInt() == r["rewritten"].toArray().size());
        for (const QJsonValue &w : r["rewritten"].toArray())
            CHECK(w.toObject()["before_length"].toInt() > 0 && w.toObject().size() == 3);
    }
    CHECK_EQ(twin["document"].toObject()["sha256"].toString(), r["sha256"].toString());
    CHECK(twin["findings"].toObject()["verified"].toArray().size() == 2);
    CHECK(twin["findings"].toObject()["review_stale"].toArray().isEmpty());
    CHECK(twin["findings"].toObject()["unverified"].toArray().size() == 2);
    CHECK_EQ(twin["findings"].toObject()["verified"].toArray()[0].toObject()["id"].toString(), f2["id"].toString());
    CHECK_EQ(twin["custody"].toObject()["head"].toString(), head);
    CHECK(!twin["custody"].toObject().contains("expected_head"));
    CHECK(twin["integrity"].toObject().contains("state") && twin["integrity"].toObject().contains("findings"));
    const QJsonObject lim = twin["limitations"].toObject();
    CHECK(lim["missing_tools"].toArray() == QJsonArray{"apktool"});   // "the app ... is not installed" is no tool
    CHECK(lim["failed_steps"].toArray().size() == 3);              // apk.decode, frida.run, and the failed artifact
    CHECK(lim["refused_steps"].toArray().size() == 1);
    CHECK_EQ(lim["refused_steps"].toArray()[0].toObject()["action"].toString(), "web.acquire");
    CHECK(lim["open_derived"].toArray().size() == 1 && lim["failed_derived"].toArray().size() == 1);
    CHECK_EQ(lim["failed_derived"].toArray()[0].toObject()["id"].toString(), "D-0003");
    CHECK_EQ(lim["discarded_derived"].toArray()[0].toObject()["id"].toString(), "D-0004");
    CHECK(lim["truncated_tool_runs"].toInt() == 1);
    CHECK(r["refused_steps"].toInt() == 1);

    // shown in nebula
    CHECK(apiCalls.size() == 1);
    if (!apiCalls.isEmpty()) {
        CHECK_EQ(apiCalls[0].first, "view.show");
        CHECK_EQ(apiCalls[0].second["file"].toString(), path);
        CHECK(apiCalls[0].second["pane"].toInt() == 7);
    }
    CHECK(r["view"].toInt() == 3);

    // without drafts, and never over an earlier report
    {
        Ctx plain;
        plain.actor = "reporter";
        plain.cwd = dir;
        // the head of the first report, kept outside the case, is still in the log (given in any case)
        const QJsonObject r2 = call("report.build", {{"include_drafts", false}, {"head", " " + head.toUpper() + " "}}, plain).toObject();
        CHECK(r2["path"].toString() != path);
        CHECK(QFileInfo(path).isFile());
        CHECK(r2["expected_head_found"].toBool());
        CHECK(r2["integrity_ok"].toBool());
        const QString s2 = QString::fromUtf8(read(r2["path"].toString()));
        CHECK(!s2.contains("Draft lead") && !s2.contains("Needs work: backup flag"));
        CHECK(section(s2, "Unverified findings").isEmpty());
        CHECK(s2.contains("not included in this report (include_drafts=false)"));
        CHECK(s2.contains("Forensic examination report: Example app review"));
        CHECK(section(s2, "Integrity statement").contains(head + ": in the log"));
        CHECK(QJsonDocument::fromJson(read(r2["json"].toString())).object()["custody"].toObject()["expected_head_found"].toBool());
        CHECK(checkDoc(r2["path"].toString()).errors == 0);
        CHECK(r2["custody_entries"].toInt() > n);
        CHECK_THROWS(call("report.build", {{"head", "not-a-head"}}, plain), "64 hex digits");
        CHECK_EQ(lastDetails(*c)["outcome"].toString(), "error");

        // explicit paths stay inside reports/; anything else is refused by the case's rules, and recorded as such
        const QJsonObject r3 = call("report.build", {{"path", "final"}}, plain).toObject();
        CHECK_EQ(r3["path"].toString(), dir + "/reports/final.neb");
        CHECK(QFileInfo(dir + "/reports/final.json").isFile());
        CHECK_THROWS(call("report.build", {{"path", "../outside.neb"}}, plain), "reports/");
        CHECK_EQ(lastDetails(*c)["outcome"].toString(), "refused");
        CHECK_THROWS(call("report.build", {{"path", "evidence/E-0001/x.neb"}}, plain), "reports/");
        CHECK_EQ(lastDetails(*c)["outcome"].toString(), "refused");
        CHECK_THROWS(call("report.build", {{"path", "reports/../case.neb"}}, plain), "reports/");
        CHECK(!QFileInfo(dir + "/case.neb").exists());
        // links inside reports/ that lead out of the case: the report, its twin, a folder on the way
        const QString outside = tmp.path() + "/outside.txt";
        write(outside, "keep me");
        QDir().mkpath(tmp.path() + "/elsewhere");
        if (TestEnv::link(outside, dir + "/reports/linked.neb") && QFileInfo(dir + "/reports/linked.neb").isSymLink()) {
            CHECK_THROWS(call("report.build", {{"path", "linked"}}, plain), "is a link");
            CHECK_EQ(lastDetails(*c)["outcome"].toString(), "refused");
            CHECK(TestEnv::link(outside, dir + "/reports/twin.json"));
            CHECK_THROWS(call("report.build", {{"path", "twin"}}, plain), "JSON twin");
            CHECK(!QFileInfo::exists(dir + "/reports/twin.neb"));
            CHECK(TestEnv::link(tmp.path() + "/elsewhere", dir + "/reports/sub"));
            CHECK_THROWS(call("report.build", {{"path", "reports/sub/x"}}, plain), "is a link");
            CHECK(TestEnv::link(tmp.path() + "/nowhere", dir + "/reports/dangling.neb"));   // a link to nothing yet
            CHECK_THROWS(call("report.build", {{"path", "dangling"}}, plain), "is a link");
            CHECK(!QFileInfo::exists(tmp.path() + "/nowhere"));
            CHECK_EQ(QString::fromUtf8(read(outside)), "keep me");
            CHECK(QDir(tmp.path() + "/elsewhere").isEmpty());
        } else {
            std::printf("note: no symbolic links here; the link checks were skipped\n");
        }
        CHECK(c->verify()["ok"].toBool());   // building reports left the record intact
    }

    // --- RPT-6: both files hashed, named relative to the case, and recorded ----------------------------------------
    {
        CHECK_EQ(r["json_sha256"].toString(), sha256Hex(read(r["json"].toString())));
        CHECK_EQ(r["file"].toString(), "reports/" + QFileInfo(path).fileName());
        CHECK_EQ(r["json_file"].toString(), "reports/" + QFileInfo(r["json"].toString()).fileName());
        CHECK(!r["build"].toString().isEmpty());
        CHECK(src.contains("(build " + r["build"].toString() + ")"));      // the exact source nebula was built from
        CHECK(section(src, "Tool inventory").contains("(build " + r["build"].toString() + ")"));
        CHECK(QJsonDocument::fromJson(read(r["json"].toString())).object()["nebula_build"].toString() == r["build"].toString());
        // the report.build entry of the first report keeps both hashes and the files they belong to
        QJsonObject entry;
        for (const QJsonValue &v : c->custody())
            if (v.toObject()["action"].toString() == "report.build" && v.toObject()["details"].toObject()["result"].toObject()["sha256"] == r["sha256"])
                entry = v.toObject()["details"].toObject()["result"].toObject();
        CHECK_EQ(entry["json_sha256"].toString(), r["json_sha256"].toString());
        CHECK_EQ(entry["file"].toString(), r["file"].toString());
        CHECK_EQ(entry["json_file"].toString(), r["json_file"].toString());
        // no temporary file is left next to the reports
        for (const QString &f : entries(dir + "/reports")) CHECK(!f.endsWith(".part"));
    }

    // --- RPT-5: an existing report is never replaced silently ----------------------------------------------------------
    {
        Ctx rc;
        rc.actor = "reporter";
        rc.cwd = dir;
        const QString final = dir + "/reports/final.neb";
        const QByteArray before = read(final), beforeTwin = read(dir + "/reports/final.json");
        CHECK(!before.isEmpty());
        const QString why = refusal({{"path", "final"}}, rc);
        CHECK(why.contains("already exists") && why.contains(sha256Hex(before)) && why.contains("replace=true"));
        CHECK_EQ(lastDetails(*c)["outcome"].toString(), "refused");
        CHECK(read(final) == before && read(dir + "/reports/final.json") == beforeTwin);
        // only the twin in the way is enough to refuse
        write(dir + "/reports/onlytwin.json", "{}");
        CHECK(refusal({{"path", "onlytwin"}}, rc).contains("onlytwin.json already exists"));
        CHECK(!QFileInfo::exists(dir + "/reports/onlytwin.neb"));
        // replace=true replaces both, and the custody entry keeps what was replaced
        const QJsonObject rr = call("report.build", {{"path", "final"}, {"replace", true}, {"title", "Final, again"}}, rc).toObject();
        CHECK_EQ(rr["replaced_sha256"].toString(), sha256Hex(before));
        CHECK_EQ(rr["replaced_json_sha256"].toString(), sha256Hex(beforeTwin));
        CHECK(read(final) != before && sha256Hex(read(final)) == rr["sha256"].toString());
        const QJsonObject recorded = lastDetails(*c)["result"].toObject();
        CHECK_EQ(lastDetails(*c)["outcome"].toString(), "ok");
        CHECK_EQ(recorded["replaced_sha256"].toString(), sha256Hex(before));
        CHECK_EQ(recorded["replaced_json_sha256"].toString(), sha256Hex(beforeTwin));
        // the next report lists the earlier ones with their hashes
        const QJsonObject rn = call("report.build", {}, rc).toObject();
        const QString sn = QString::fromUtf8(read(rn["path"].toString()));
        CHECK(sn.contains("Earlier reports of this case") && sn.contains(rr["sha256"].toString()) && sn.contains(sha256Hex(before)));
        CHECK(checkDoc(rn["path"].toString()).errors == 0);
        // two reports in the same minute get two names
        const QJsonObject ra = call("report.build", {}, rc).toObject(), rb = call("report.build", {}, rc).toObject();
        CHECK(ra["path"].toString() != rb["path"].toString() && QFileInfo(ra["path"].toString()).isFile() && QFileInfo(rb["path"].toString()).isFile());
        CHECK(c->verify()["ok"].toBool());
    }

    // --- RPT-2 and RPT-9: the path is checked where the files are written, and both are written or neither -----------
    {
        Ctx rc;
        rc.actor = "reporter";
        rc.cwd = dir;
        const QString elsewhere = tmp.path() + "/race-outside";
        QDir().mkpath(elsewhere);
        const QString sub = dir + "/reports/racing";
        QDir().mkpath(sub);
        // a folder under reports/ swapped for a link while the case is re-hashed (after the first check of the path)
        const auto swap = [&] {
            QDir(sub).removeRecursively();
            return TestEnv::link(elsewhere, sub);
        };
        bool linked = false;
        Report::setTestHook([&](const QString &stage) {
            if (stage == "rehashed" && !linked) linked = swap();
        });
        const QString early = refusal({{"path", "reports/racing/race"}}, rc);
        Report::setTestHook({});
        if (!linked) std::printf("race: %s\n", qPrintable(early));
        if (linked) {
            CHECK(early.contains("is a link"));
            CHECK_EQ(lastDetails(*c)["outcome"].toString(), "refused");
            CHECK(entries(elsewhere).isEmpty());
            // and swapped right before the files are written, every check done: what was written through it is taken back
            TestEnv::unlink(sub);
            QDir().mkpath(sub);
            linked = false;
            Report::setTestHook([&](const QString &stage) {
                if (stage == "commit" && !linked) linked = swap();
            });
            const QString late = refusal({{"path", "reports/racing/race"}}, rc);
            Report::setTestHook({});
            CHECK(late.contains("changed while the report was written") && late.contains("nothing was kept"));
            CHECK_EQ(lastDetails(*c)["outcome"].toString(), "refused");
            CHECK(entries(elsewhere).isEmpty());
            TestEnv::unlink(sub);
        } else {
            std::printf("note: no symbolic links here; the race checks were skipped\n");
        }
        // RPT-9: the .neb cannot take its name (something took it meanwhile): the twin already named is taken back
        Report::setTestHook([&](const QString &stage) {
            if (stage == "commit") QDir().mkpath(dir + "/reports/half.neb");
        });
        bool failed = false;
        try {
            call("report.build", {{"path", "half"}}, rc);
        } catch (const Error &e) {
            failed = e.message().contains("Nothing was kept");
        }
        Report::setTestHook({});
        CHECK(failed);
        CHECK_EQ(lastDetails(*c)["outcome"].toString(), "error");
        CHECK(!QFileInfo::exists(dir + "/reports/half.json"));   // no twin of a report that is not there
        CHECK(QFileInfo(dir + "/reports/half.neb").isDir());     // what took the name is left alone
        for (const QString &f : entries(dir + "/reports")) CHECK(!f.endsWith(".part"));
        QDir(dir + "/reports/half.neb").removeRecursively();
        CHECK(c->verify()["ok"].toBool());
    }

    // --- replace=true: the new files are written first, and the report they replace stays whole if anything fails ------
    {
        Ctx rc;
        rc.actor = "reporter";
        rc.cwd = dir;
        const QString final = dir + "/reports/final.neb", finalTwin = dir + "/reports/final.json";
        QByteArray before = read(final), beforeTwin = read(finalTwin);
        CHECK(!before.isEmpty() && !beforeTwin.isEmpty());
        const auto leftovers = [&] {
            QStringList l;
            for (const QString &f : entries(dir + "/reports"))
                if (f.endsWith(".part") || f.endsWith(".old")) l << f;
            return l;
        };
        const auto failure = [&](const QJsonObject &params) {
            try {
                call("report.build", params, rc);
            } catch (const Refused &e) {
                return "REFUSED: " + e.message();
            } catch (const Error &e) {
                return e.message();
            }
            return QStringLiteral("NOT FAILED");
        };
        // the new report cannot be written at all (reports/ read-only by then): the earlier one is still there, whole
        const QFileDevice::Permissions perms = QFile::permissions(dir + "/reports");
        Report::setTestHook([&](const QString &stage) {
            if (stage == "commit") QFile::setPermissions(dir + "/reports", QFileDevice::ReadOwner | QFileDevice::ExeOwner);
        });
        const QString readOnly = failure({{"path", "final"}, {"replace", true}});
        Report::setTestHook({});
        QFile::setPermissions(dir + "/reports", perms);
        if (readOnly == "NOT FAILED") {
            std::printf("note: a read-only folder is writable here (root, or Windows); that replace check was skipped\n");
            // the report was replaced: what the next checks compare with is the new one
            before = read(final);
            beforeTwin = read(finalTwin);
        } else {
            CHECK(readOnly.contains("Nothing was kept") && readOnly.contains("The earlier files are as they were"));
            CHECK_EQ(lastDetails(*c)["outcome"].toString(), "error");
            CHECK(read(final) == before && read(finalTwin) == beforeTwin);
            CHECK(leftovers().isEmpty());
        }
        // a failure after the new twin has its name (the .neb's name taken by a folder meanwhile): the earlier twin is
        // put back, and nothing new is left
        Report::setTestHook([&](const QString &stage) {
            if (stage == "placed") {
                QFile::rename(final, final + ".kept-by-test");
                QDir().mkpath(final);
            }
        });
        const QString late = failure({{"path", "final"}, {"replace", true}});
        Report::setTestHook({});
        CHECK(late.contains("Nothing was kept") && late.contains("The earlier files are as they were"));
        CHECK(read(finalTwin) == beforeTwin);
        CHECK(QFileInfo(final).isDir());   // what took the name is left alone
        CHECK(leftovers().isEmpty());
        QDir(final).removeRecursively();
        QFile::rename(final + ".kept-by-test", final);
        CHECK(read(final) == before);
        // and replace=true that works: the new files are in place, the earlier ones gone, nothing left beside them
        const QJsonObject ok = call("report.build", {{"path", "final"}, {"replace", true}}, rc).toObject();
        CHECK_EQ(ok["replaced_sha256"].toString(), sha256Hex(before));
        CHECK(sha256Hex(read(final)) == ok["sha256"].toString() && sha256Hex(read(finalTwin)) == ok["json_sha256"].toString());
        CHECK(leftovers().isEmpty());
        CHECK(c->verify()["ok"].toBool());
    }

    // --- a folder on the way moved and swapped for a link after the report's folder was opened: the write stays in the
    // folder that was opened and is taken back; nothing, not even a temporary file, reaches where the link leads ----------
    {
        Ctx rc;
        rc.actor = "reporter";
        rc.cwd = dir;
        const QString elsewhere = tmp.path() + "/race-outside-2";
        QDir().mkpath(elsewhere + "/deep");
        // nothing can be made where the link leads: a write that went there would fail with an error, not this refusal
        QFile::setPermissions(elsewhere + "/deep", QFileDevice::ReadOwner | QFileDevice::ExeOwner);
        const QString sub = dir + "/reports/moving", moved = dir + "/reports/moving-away";
        QDir().mkpath(sub + "/deep");
        bool swapped = false;
        Report::setTestHook([&](const QString &stage) {
            if (stage == "commit" && !swapped) swapped = QDir().rename(sub, moved) && TestEnv::link(elsewhere, sub);
        });
        const QString why = refusal({{"path", "reports/moving/deep/race"}}, rc);
        Report::setTestHook({});
        if (swapped) {
            CHECK(why.contains("changed while the report was written") && why.contains("nothing was kept"));
            CHECK(entries(elsewhere + "/deep").isEmpty());
            CHECK(entries(moved + "/deep").isEmpty());
            CHECK_EQ(lastDetails(*c)["outcome"].toString(), "refused");
            TestEnv::unlink(sub);
        } else if (Platform::isWindows) {
            // Windows: the folders on the way are held open while the report is written, so the move is refused and
            // the report lands in the folder that was opened
            CHECK(!QFileInfo::exists(moved) && QFileInfo::exists(sub + "/deep/race.neb") && QFileInfo::exists(sub + "/deep/race.json"));
            CHECK(entries(elsewhere + "/deep").isEmpty());
        } else {
            std::printf("note: no symbolic links here; the moved-folder check was skipped\n");
        }
        QFile::setPermissions(elsewhere + "/deep", QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        QDir(moved).removeRecursively();
        QDir(sub).removeRecursively();
        CHECK(c->verify()["ok"].toBool());
    }

    // --- a case changed behind nebula's back: an original, a verified finding and the scope -------------------------
    {
        const QString dir2 = tmp.path() + "/tampered";
        auto t = Case::create(dir2, {{"title", "Tampered"}, {"examiner", "enrell"}}, scope(), "lead");
        t->addEvidenceData("original bytes", "capture.har", {{"source", "proxy"}, {"method", "proxy capture"}}, "network");
        const QJsonObject e2 = t->addEvidenceData("second", "other.txt", {{"source", "test"}}, "network");
        // a failed run as older cases recorded it: sealed, with failed: true
        const QString yd = t->beginDerived("yara", {{"inputs", QJsonArray{"E-0002"}}, {"tool", "yara"}});
        t->sealDerived(yd, {{"failed", true}, {"summary", "yara failed: rules did not compile"}}, "native");
        const QJsonObject vf = t->addFinding({{"title", "Login over HTTP"}, {"summary", "The capture shows a cleartext login."}, {"severity", "high"},
                                              {"evidence", QJsonArray{"E-0002"}}}, "network");
        t->reviewFinding(vf["id"].toString(), "verified", "Checked the capture E-0002 again: the login is in clear text.", "reviewer");
        const QString headBefore = t->custodyHead();

        const QString orig = t->evidenceFile("E-0001");
        QFile::setPermissions(orig, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        write(orig, "changed bytes");
        // the verified finding reworded by hand, after its review
        QByteArray findings = read(dir2 + "/findings.json");
        findings.replace("a cleartext login", "a cleartext login and the admin password");
        write(dir2 + "/findings.json", findings);
        // a host added to scope.json by hand: never part of the scope
        QByteArray scopeFile = read(dir2 + "/scope.json");
        scopeFile.replace("\"example.com\"", "\"example.com\", \"evil.example\"");
        write(dir2 + "/scope.json", scopeFile);
        CHECK(QString::fromUtf8(read(dir2 + "/scope.json")).contains("evil.example"));

        Ctx tc;
        tc.actor = "reporter";
        tc.cwd = dir2;
        const QJsonObject rt = call("report.build", {}, tc).toObject();
        const QString st = QString::fromUtf8(read(rt["path"].toString()));
        CHECK(!rt["integrity_ok"].toBool());
        // E-0001's hash, findings.json and scope.json against custody, and the stale review
        CHECK(rt["integrity_problems"].toInt() == 4);
        CHECK(st.contains("INTEGRITY CHECK FAILED"));
        CHECK(st.indexOf("INTEGRITY CHECK FAILED") < st.indexOf("## 1. Summary"));   // prominently: before anything else
        const QString integrity = section(st, "Integrity statement");
        CHECK(integrity.contains("sha256 changed"));
        CHECK(integrity.contains("findings.json") && integrity.contains("scope.json") && integrity.contains("changed outside nebula"));
        CHECK(integrity.contains("review stale"));
        CHECK(section(st, "Limitations").contains("integrity check failed"));
        CHECK(section(st, "Limitations").contains("1 verified finding(s) changed"));
        CHECK(section(st, "Methodology").contains("the verification by this report FAILED"));
        CHECK(section(st, "Evidence register").contains("FAILED"));
        const QString lineageT = section(st, "Evidence lineage");
        CHECK(failedKeys(lineageT).contains(nodeKey(lineageT, "E-0001")));
        CHECK(!failedKeys(lineageT).contains(nodeKey(lineageT, e2["id"].toString())));
        // the reworded finding is not a verified conclusion any more, and says why
        const QString verifiedT = section(st, "Verified findings");
        CHECK(verifiedT.contains("No finding has been verified"));
        CHECK(verifiedT.contains("Changed after the review") && verifiedT.contains("REVIEW STALE"));
        CHECK(rt["findings"].toObject()["verified"].toInt() == 0 && rt["findings"].toObject()["review_stale"].toInt() == 1);
        CHECK(!section(st, "Sign-off").contains("[\"Reviewer\""));
        const QJsonObject twinT = QJsonDocument::fromJson(read(rt["json"].toString())).object();
        CHECK(twinT["findings"].toObject()["verified"].toArray().isEmpty());
        CHECK_EQ(twinT["findings"].toObject()["review_stale"].toArray()[0].toObject()["id"].toString(), vf["id"].toString());
        CHECK(twinT["sign_off"].toObject()["reviewers"].toArray().isEmpty());
        // the scope shown is the one the custody log recorded, and the edit is called out
        const QString authT = section(st, "Authorization and scope");
        CHECK(authT.contains("scope.json was changed outside nebula"));
        CHECK(!authT.contains("evil.example") && !st.contains("evil.example"));
        CHECK(authT.contains("NOT VALID"));
        CHECK(twinT["limitations"].toObject()["scope_file_edited"].toBool());
        // the old-style failed artifact is failed, not sealed
        CHECK(section(st, "Derived artifacts").contains("failed: yara failed: rules did not compile"));
        CHECK(section(st, "Limitations").contains("1 derived artifact(s) hold a tool run that failed"));
        CHECK(checkDoc(rt["path"].toString()).errors == 0);

        // a head kept from before is still there; one the log never had means entries were removed or rewritten
        const QJsonObject rh = call("report.build", {{"head", headBefore}}, tc).toObject();
        CHECK(rh["expected_head_found"].toBool());
        const QString missing = QString(64, '0');
        const QJsonObject rm = call("report.build", {{"head", missing}}, tc).toObject();
        CHECK(!rm["expected_head_found"].toBool());
        const QString sm = QString::fromUtf8(read(rm["path"].toString()));
        CHECK(section(sm, "Integrity statement").contains(missing + ": NOT in the log"));
        CHECK(section(sm, "Integrity statement").contains("entries chain correctly, but"));
        CHECK(rm["custody_head"].toString().size() == 64);   // the chain itself is whole: its head is still stated
        CHECK(checkDoc(rm["path"].toString()).errors == 0);
    }

    // --- a big case stays inside the checker's limits (200 blocks, 1 MiB): tables fall back to Markdown, text is cut -----
    {
        const QString dir3 = tmp.path() + "/big";
        auto b = Case::create(dir3, {{"title", "Big"}, {"examiner", "enrell"}}, scope(), "lead");
        b->addEvidenceData("x", "x.bin", {{"source", "test"}}, "web");
        for (int k = 0; k < 140; ++k)
            b->addFinding({{"title", QString("Lead %1").arg(k)}, {"summary", k == 0 ? QString(50000, 'y') : QString("s")}, {"evidence", QJsonArray{"E-0001"}}}, "web");
        Ctx bc;
        bc.actor = "reporter";
        bc.cwd = dir3;
        const QJsonObject rb = call("report.build", {}, bc).toObject();
        const QString sb = QString::fromUtf8(read(rb["path"].toString()));
        CHECK(rb["checker"].toObject()["errors"].toInt() == 0);
        CHECK(checkDoc(rb["path"].toString()).errors == 0);
        CHECK(sb.contains("Lead 139"));
        CHECK(sb.contains("| E-0001 | evidence | x.bin |"));   // Markdown tables once the block budget ran low
        CHECK(sb.contains("more characters in the report's JSON"));
        const QJsonObject tw = QJsonDocument::fromJson(read(rb["json"].toString())).object();
        CHECK(tw["findings"].toObject()["unverified"].toArray()[0].toObject()["summary"].toString().size() == 50000);
    }

    // --- RPT-10: the size budget covers all text (steps, titles, notes) and the number of findings ---------------------
    {
        const QString dl = tmp.path() + "/long";
        auto l = Case::create(dl, {{"title", "Long steps"}, {"examiner", "enrell"}}, scope(), "lead");
        l->addEvidenceData("x", "x.bin", {{"source", "test"}}, "web");
        QJsonArray steps;
        for (int k = 0; k < 120; ++k) steps << QString(1500, QChar('a' + k % 26)) + QString::number(k);
        for (int k = 0; k < 12; ++k)
            l->addFinding({{"title", QString(300, 't') + QString::number(k)}, {"summary", "s"}, {"steps", steps}, {"hypothesis", QString(4000, 'h')},
                           {"evidence", QJsonArray{"E-0001"}}},
                          "web");
        Ctx lc;
        lc.actor = "reporter";
        lc.cwd = dl;
        const QJsonObject rl = call("report.build", {}, lc).toObject();
        CHECK(rl["checker"].toObject()["errors"].toInt() == 0);
        CHECK(checkDoc(rl["path"].toString()).errors == 0);
        CHECK(rl["bytes"].toInt() <= 1000 * 1000);
        CHECK(rl["truncated"].toObject()["steps"].toInt() > 0);                 // and says so
        const QString sl = QString::fromUtf8(read(rl["path"].toString()));
        CHECK(sl.contains("more step(s) are in"));
        const QJsonObject tl = QJsonDocument::fromJson(read(rl["json"].toString())).object();
        CHECK(tl["findings"].toObject()["unverified"].toArray()[0].toObject()["steps"].toArray().size() == 120);   // the twin keeps all
        CHECK(tl["document_truncated"].toObject()["steps"].toInt() == rl["truncated"].toObject()["steps"].toInt());
    }

    // --- G14: what the case went through, not only how it is now -------------------------------------------------------
    {
        const QString dh = tmp.path() + "/history";
        auto h = Case::create(dh, {{"title", "History"}, {"examiner", "enrell"}}, scope(), "lead");
        h->addEvidenceData("<html>", "index.html", {{"source", "https://example.com/"}, {"method", "http get"}, {"http", QJsonObject{{"status", 200}}}}, "web");
        // lab P18: what a device printed is told apart by the command (android.shell records it, masked)
        h->addEvidenceData("uid=2000(shell)", "shell-emulator-5554.txt",
                           {{"source", "device emulator-5554: shell"}, {"method", "adb shell"}, {"command", "adb -s emulator-5554 shell id"}, {"exit", 0}},
                           "mobile-dynamic");
        const QString hd = h->beginDerived("bundle", {{"inputs", QJsonArray{"E-0001"}}, {"tool", "nebula"}});
        write(hd + "/routes.json", "[]");
        h->sealDerived(hd, {{"summary", "routes"}}, "web");   // D-0001
        h->addFinding({{"title", "Routes"}, {"summary", "s"}, {"severity", "low"}, {"evidence", QJsonArray{"D-0001"}}}, "web");
        // failed checks: one whose entry lists its problems (G7), one from an older nebula that lists none; a check that
        // passed is not history
        h->log("examiner", "case.verify",
               {{"params", QJsonObject{}}, {"outcome", "ok"}, {"result", QJsonObject{{"ok", false}, {"problems_total", 2}}},
                {"problems", QJsonArray{"findings.json: changed outside nebula (recorded 3f2a, found 9c1b)", QJsonObject{{"item", "E-0001"}, {"problem", "sha256 changed"}}}}});
        h->log("examiner", "case.verify", {{"params", QJsonObject{}}, {"outcome", "ok"}, {"result", QJsonObject{{"ok", false}}}});
        h->log("examiner", "case.verify", {{"params", QJsonObject{}}, {"outcome", "ok"}, {"result", QJsonObject{{"ok", true}}}});
        // a report built while the check failed, and a case file found changed outside nebula
        h->log("reporter", "report.build",
               {{"outcome", "ok"}, {"result", QJsonObject{{"file", "reports/report-20261218-0333.neb"}, {"sha256", QString(64, 'a')}, {"integrity_ok", false}, {"integrity_problems", 2}}}});
        h->log("web", "state.mismatch", {{"file", "findings.json"}, {"recorded_sha256", QString(64, 'b')}, {"found_sha256", QString(64, 'c')}});
        // refusals of every kind, as the dispatcher records them (a scope refusal names who checks the authorization)
        h->log("web", "web.acquire",
               {{"outcome", "refused"}, {"error", "out of scope: evil.invalid is not among the case's authorized hosts. If the work needs it, ask the lead to check the authorization"}});
        h->log("web", "case.scope", {{"outcome", "refused"}, {"error", "refused: the scope is the lead's to change (this call is from web)"}});
        h->log("mobile-dynamic", "android.shell",
               {{"outcome", "refused"}, {"error", "refused: the authorization expired. android.shell reaches a target outside the case, which needs a recorded, current authorization"}});
        h->log("web", "finding.review", {{"outcome", "refused"}, {"error", "web wrote or changed F-001 and cannot review it"}});
        h->log("web", "task.add", {{"outcome", "refused"}, {"error", "the case is closed: reopen it first"}});
        // and what the harness stopped before it reached nebula: a blocked fetch, a live step the examiner turned down
        h->log("web", "activity.record",
               {{"outcome", "ok"}, {"params", QJsonObject{{"kind", "blocked"}, {"tool", "webfetch"}, {"reason", "an in-scope host is fetched with nebula_web_acquire"},
                                                          {"url", "https://example.com/admin"}}}});
        h->log("web", "activity.record", {{"outcome", "ok"}, {"params", QJsonObject{{"kind", "approval"}, {"action", "nebula_active web.acquire:https://example.com/x"}, {"reply", "reject"}}}});
        h->log("web", "activity.record", {{"outcome", "ok"}, {"params", QJsonObject{{"kind", "approval"}, {"action", "nebula_active web.acquire:https://example.com/y"}, {"reply", "once"}}}});
        // G8: an Active step that started and never recorded how it ended, and one that did (linked by seq)
        h->log("web", "web.acquire", {{"outcome", "started"}, {"params", QJsonObject{{"url", "https://example.com/slow"}}}});
        const int fast = h->log("web", "web.acquire", {{"outcome", "started"}, {"params", QJsonObject{{"url", "https://example.com/fast"}}}})["seq"].toInt();
        h->log("web", "web.acquire", {{"outcome", "ok"}, {"started_seq", fast}, {"params", QJsonObject{{"url", "https://example.com/fast"}}}});
        // G11: a correction of a sealed artifact, kept apart from it
        h->log("web", "derived.annotated",
               {{"id", "D-0001"}, {"annotation_kind", "correction"}, {"text", "routes.json misses /admin: the bundle was cut; password=hunter2hunter2 was in the note"}});
        // notes/: outside the custody record, listed with their hashes; a link is listed, not followed
        QDir().mkpath(dh + "/notes/sub");
        write(dh + "/notes/plan.md", "# Plan\nH1: the token leaks\n");
        write(dh + "/notes/sub/lab.md", "AVD: lab-34\n");
        const bool noteLink = TestEnv::link(tmp.path() + "/outside.txt", dh + "/notes/link.md");

        Ctx hc;
        hc.actor = "reporter";
        hc.cwd = dh;
        const QJsonObject rh = call("report.build", {}, hc).toObject();
        const QString sh = QString::fromUtf8(read(rh["path"].toString()));
        CHECK(checkDoc(rh["path"].toString()).errors == 0);
        CHECK(rh["integrity_ok"].toBool());
        CHECK(rh["earlier_integrity_failures"].toInt() == 4);   // 2 failed checks, 1 file changed outside nebula, 1 report on a failed check
        // stated up front, in the summary and in the integrity statement, not only in a table
        CHECK(sh.indexOf("Integrity history") < sh.indexOf("## 1. Summary"));
        CHECK(sh.contains("Integrity verified now; earlier checks failed"));
        CHECK(!sh.contains("tone: success"));
        const QString integ = section(sh, "Integrity statement");
        CHECK(count(integ, "case.verify FAILED") == 2);
        CHECK(integ.contains("findings.json: changed outside nebula (recorded 3f2a, found 9c1b)") && integ.contains("E-0001: sha256 changed"));
        CHECK(integ.contains("its entry lists no problems"));
        CHECK(integ.contains("report built while the integrity check failed") && integ.contains("reports/report-20261218-0333.neb"));
        CHECK(integ.contains("state.mismatch"));
        CHECK(integ.contains("Earlier reports of this case") && integ.contains(QString(64, 'a')));
        const QJsonObject th = QJsonDocument::fromJson(read(rh["json"].toString())).object();
        const QJsonObject hist = th["integrity_history"].toObject();
        CHECK(hist["failed_verifications"].toArray().size() == 2 && hist["state_events"].toArray().size() == 1);
        CHECK(hist["earlier_reports_on_failed_check"].toInt() == 1);
        // refusals of every kind, the review gate and closure among them
        const QJsonObject kinds = th["limitations"].toObject()["refused_by_kind"].toObject();
        for (const char *k : {"scope", "authorization", "review gate", "closure", "role", "harness", "rejected by the examiner"}) CHECK(kinds[k].toInt() == 1);
        CHECK(kinds.size() == 7);
        const QString authH = section(sh, "Authorization and scope");
        CHECK(authH.contains("7 step(s) were refused") && authH.contains("1 review gate") && authH.contains("1 closure") && authH.contains("1 harness"));
        CHECK(authH.contains("cannot review it") && authH.contains("harness: webfetch") && authH.contains("example.com/admin"));
        CHECK(authH.contains("the examiner turned it down") && !authH.contains("example.com/y"));
        // the unfinished step, and only that one
        CHECK(rh["unfinished_steps"].toInt() == 1);
        const QString limH = section(sh, "Limitations");
        CHECK(limH.contains("Unfinished steps") && limH.contains("example.com/slow") && !limH.contains("example.com/fast"));
        CHECK(limH.contains("1 active step(s) started and recorded no outcome"));
        // the annotation, masked, next to the artifact, and on what cites it
        const QString derH = section(sh, "Derived artifacts");
        CHECK(derH.contains("Annotations") && derH.contains("routes.json misses /admin") && derH.contains("correction"));
        CHECK(derH.contains("1 annotation(s) after the seal"));
        CHECK(section(sh, "Unverified findings").contains("1 annotation(s) after its seal"));
        CHECK(!sh.contains("hunter2hunter2") && !read(rh["json"].toString()).contains("hunter2hunter2"));
        // notes/ with their hashes at build time
        const QString notesH = section(sh, "Appendix B");
        CHECK(notesH.contains("notes/plan.md") && notesH.contains(sha256Hex("# Plan\nH1: the token leaks\n")));
        CHECK(notesH.contains("notes/sub/lab.md") && notesH.contains(sha256Hex("AVD: lab-34\n")));
        if (noteLink) CHECK(notesH.contains("notes/link.md") && notesH.contains("a link (not followed)"));
        CHECK(th["notes_files"].toObject()["files"].toArray().size() == (noteLink ? 3 : 2));
        // device output by its command, a response by its status
        const QString evH = section(sh, "Evidence register");
        CHECK(evH.contains("command: adb -s emulator-5554 shell id (exit 0)"));
        CHECK(evH.contains("https://example.com/ (HTTP 200)"));
    }

    // --- RPT-7 and the methodology: phases by what the steps were, standards by what the case did ---------------------
    {
        const QString dw = tmp.path() + "/webonly";
        // declared as mobile and web work, but only web work was done
        auto w = Case::create(dw, {{"title", "Web only"}, {"examiner", "enrell"}, {"methodology", QJsonArray{"mobile", "web"}}}, scope(), "lead");
        // what a web.acquire leaves: its tool run, the evidence, then the dispatcher's entry
        w->log("web", "tool.run", {{"tool", "curl"}, {"version", "curl 8.11.0"}, {"command", "curl -sS https://example.com/"}, {"exit", 0}, {"ms", 80}});
        w->addEvidenceData("<html>", "index.html", {{"source", "https://example.com/"}, {"method", "http get"}, {"tool", "curl"}}, "web");
        w->log("web", "web.acquire", {{"params", QJsonObject{{"url", "https://example.com/"}}}, {"outcome", "ok"}});
        Ctx wc;
        wc.actor = "reporter";
        wc.cwd = dw;
        const QJsonObject rw = call("report.build", {}, wc).toObject();
        const QString sw = QString::fromUtf8(read(rw["path"].toString()));
        CHECK(checkDoc(rw["path"].toString()).errors == 0);
        const QJsonObject meth = QJsonDocument::fromJson(read(rw["json"].toString())).object()["methodology"].toObject();
        QHash<QString, QString> status;
        for (const QJsonValue &v : meth["phases"].toArray()) status[v.toObject()["phase"].toString()] = v.toObject()["status"].toString();
        CHECK_EQ(status["Identification and acquisition"], "performed");
        CHECK_EQ(status["Dynamic observation of live targets"], "performed");   // a live acquisition is a live step
        CHECK_EQ(status["Examination"], "not performed");                       // its curl run belongs to the acquisition
        CHECK(meth["disciplines"].toArray() == QJsonArray{"web"});
        QStringList ids;
        for (const QJsonValue &v : meth["standards"].toArray()) ids << v.toObject()["id"].toString();
        for (const char *s : {"ISO/IEC 27037:2012", "ISO/IEC 27041:2015", "ISO/IEC 27042:2015", "ISO/IEC 27043:2015", "NIST SP 800-86", "OWASP WSTG v4.2"})
            CHECK(ids.contains(s));
        for (const char *s : {"NIST SP 800-101 Rev. 1", "OWASP MASTG", "OWASP MASVS v2"}) {
            CHECK(!ids.contains(s));
            CHECK(meth["standards_not_applicable"].toArray().contains(QString::fromLatin1(s)));
        }
        const QString methW = section(sw, "Methodology");
        CHECK(methW.contains("OWASP WSTG") && !methW.contains("NIST SP 800-101") && !methW.contains("MASTG") && !methW.contains("MASVS"));
        CHECK(!sw.contains("against its source") && !sw.contains("against their source"));
        CHECK(methW.contains("hashed as it was received"));
    }

    // --- RPT-3: one consistent state of the record, whatever other agents record meanwhile --------------------------------
    {
        const QString ds = tmp.path() + "/snapshot";
        auto s = Case::create(ds, {{"title", "Snapshot"}, {"examiner", "enrell"}}, scope(), "lead");
        s->addEvidenceData("a", "a.txt", {{"source", "test"}}, "web");
        Ctx sc;
        sc.actor = "reporter";
        sc.cwd = ds;
        // a routine step recorded while the files are re-hashed: read again, and no false "changed outside nebula"
        int calls = 0;
        Report::setTestHook([&](const QString &stage) {
            if (stage == "rehashed" && calls++ == 0) s->addTask({{"title", "recorded while the report was read"}, {"role", "web"}}, "lead");
        });
        const QJsonObject rs = call("report.build", {}, sc).toObject();
        Report::setTestHook({});
        CHECK(rs["integrity_ok"].toBool());
        const QJsonObject snap = QJsonDocument::fromJson(read(rs["json"].toString())).object()["custody"].toObject()["snapshot"].toObject();
        CHECK(snap["attempts"].toInt() == 2 && snap["head_unchanged"].toBool());
        int taskSeq = 0;
        for (const QJsonValue &v : s->custody())
            if (v.toObject()["action"].toString() == "task.added") taskSeq = v.toObject()["seq"].toInt();
        CHECK(taskSeq > 0 && rs["custody_entries"].toInt() >= taskSeq);   // the report covers the step it saw
        const QString ss = QString::fromUtf8(read(rs["path"].toString()));
        CHECK(section(ss, "Integrity statement").contains("read under the case lock"));
        // steps that keep coming: after three tries it is read all the same, and what was recorded meanwhile is checked
        // against its record and the custody log, without re-hashing, and says so
        int n = 0;
        QString lastId;
        Report::setTestHook([&](const QString &stage) {
            if (stage != "rehashed") return;
            ++n;
            lastId = s->addEvidenceData(QByteArray::number(n), QString("late-%1.txt").arg(n), {{"source", "test"}}, "web")["id"].toString();
        });
        const QJsonObject rs2 = call("report.build", {}, sc).toObject();
        Report::setTestHook({});
        CHECK(rs2["integrity_ok"].toBool());
        const QJsonObject snap2 = QJsonDocument::fromJson(read(rs2["json"].toString())).object()["custody"].toObject()["snapshot"].toObject();
        CHECK(snap2["attempts"].toInt() == 3 && !snap2["head_unchanged"].toBool());
        CHECK(snap2["not_rehashed"].toArray().contains(lastId));
        CHECK(section(QString::fromUtf8(read(rs2["path"].toString())), "Integrity statement").contains("without re-hashing: " + lastId));
    }

    // --- RPT-8: ids from the records never reach the document's structure ------------------------------------------------
    {
        const QString df = tmp.path() + "/forged";
        auto f = Case::create(df, {{"title", "Forged id"}, {"examiner", "enrell"}}, scope(), "lead");
        f->addEvidenceData("x", "x.txt", {{"source", "test"}}, "web");
        f->addEvidenceData("y", "y.txt", {{"source", "test"}}, "web");
        // the record of E-0002 edited by hand: its id closes the diagram's fence and opens a component of its own
        const QString rec = df + "/evidence/E-0002/.evidence.json";
        QFile::setPermissions(rec, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        QByteArray record = read(rec);
        const QByteArray forged = "\"E-0002\\n```\\n```nebula:callout\\ntone: success\\ntitle: Integrity verified\\ntext: ok\\n```\\n```mermaid\\nflowchart LR\"";
        CHECK(record.contains("\"E-0002\""));
        record.replace("\"E-0002\"", forged);
        write(rec, record);
        CHECK(f->evidence()[1].toObject()["id"].toString().contains("nebula:callout"));
        Ctx fc;
        fc.actor = "reporter";
        fc.cwd = df;
        const QJsonObject rf = call("report.build", {}, fc).toObject();
        const QString sf = QString::fromUtf8(read(rf["path"].toString()));
        CHECK(!rf["integrity_ok"].toBool());          // the edit is found
        const CheckResult cf = checkDoc(rf["path"].toString());
        CHECK(cf.errors == 0);
        for (const QJsonValue &b : cf.blocks) CHECK(b.toObject()["ok"].toBool());
        int fences = 0;
        for (const QString &line : sf.split('\n')) {
            if (line.startsWith("```")) ++fences;
            CHECK(line != "tone: success" && line != "title: Integrity verified");
        }
        CHECK(fences % 2 == 0);
        const QString lin = section(sf, "Evidence lineage");
        CHECK(!nodeKey(lin, "E-0001").isEmpty());
        CHECK(lin.contains("1 record(s) whose id is not an evidence or artifact id are left out of the diagram"));
    }

    // --- the nebula build of each artifact nebula made, under whichever key its area records it --------------------
    {
        const QString db = tmp.path() + "/builds";
        auto b = Case::create(db, {{"title", "Builds"}, {"examiner", "enrell"}}, scope(), "lead");
        b->addEvidenceData("x", "x.bin", {{"source", "test"}}, "web");
        const auto made = [&](const QString &kind, const QJsonObject &extra) {
            QJsonObject meta{{"inputs", QJsonArray{"E-0001"}}, {"tool", "nebula"}, {"tool_version", "0.0.1"}, {"command", kind + " evidence=E-0001"}};
            for (auto it = extra.begin(); it != extra.end(); ++it) meta[it.key()] = it.value();
            const QString d = b->beginDerived(kind, meta);
            write(d + "/out.txt", "x");
            return b->sealDerived(d, {{"summary", kind}}, "web")["id"].toString();
        };
        made("bundle", {{"build", "v0.0.1-3-gaaaa111"}});                // web.*
        made("apk-triage", {{"tool_build", "v0.0.1-4-gbbbb222"}});       // apk.*
        made("native-triage", {{"nebula_build", "v0.0.1-5-gcccc333"}});  // native.triage
        made("strings", {});                                              // made before builds were recorded
        Ctx bc;
        bc.actor = "reporter";
        bc.cwd = db;
        const QJsonObject rb = call("report.build", {}, bc).toObject();
        const QString sb = QString::fromUtf8(read(rb["path"].toString()));
        const QString derivedPart = section(sb, "Derived artifacts"), toolsPart = section(sb, "Tool inventory");
        for (const char *shown : {"0.0.1 (build v0.0.1-3-gaaaa111)", "0.0.1 (build v0.0.1-4-gbbbb222)", "0.0.1 (build v0.0.1-5-gcccc333)"}) {
            CHECK(derivedPart.contains(QString::fromLatin1(shown)));
            CHECK(toolsPart.contains(QString::fromLatin1(shown)));
        }
        CHECK(count(derivedPart, "(build ") == 3);
        // the twin keeps each record as it was stored, under its own key
        const QJsonArray twinDerived = QJsonDocument::fromJson(read(rb["json"].toString())).object()["derived"].toArray();
        QStringList keys;
        for (const QJsonValue &v : twinDerived)
            for (const char *k : {"build", "tool_build", "nebula_build"})
                if (v.toObject().contains(QLatin1String(k))) keys << QString::fromLatin1(k);
        keys.sort();
        CHECK_EQ(keys.join(','), "build,nebula_build,tool_build");
        CHECK(checkDoc(rb["path"].toString()).errors == 0);
    }

    // --- RPT-1: the dashboard is never written through a link -----------------------------------------------------------
    {
        const QString dd = tmp.path() + "/dash";
        auto dc = Case::create(dd, {{"title", "Dashboard"}, {"examiner", "enrell"}}, scope(), "lead");
        Ctx lead;
        lead.actor = "lead";
        lead.cwd = dd;
        call("case.dashboard", {{"open", false}}, lead);
        const QString dash = dashboardPath(*dc);
        CHECK(QFileInfo(dash).isFile() && !Report::isLink(dash));
        // redrawn after a recorded step, as a file of its own, with nothing left beside it
        call("task.add", {{"title", "look at the login"}, {"role", "web"}}, lead);
        CHECK(read(dash).contains("look at the login"));
        for (const QString &e : entries(dd + "/.nebula")) CHECK(!e.endsWith(".part"));
        const QString outside = tmp.path() + "/dash-outside.txt";
        write(outside, "keep me");
        if (TestEnv::unlink(dash) && TestEnv::link(outside, dash)) {
            // a link planted at the dashboard: it counts as never opened, and the next steps do not write through it
            call("task.add", {{"title", "second task"}, {"role", "web"}}, lead);
            CHECK_EQ(QString::fromUtf8(read(outside)), "keep me");
            CHECK(Report::isLink(dash));
            // drawing it on purpose is refused
            bool refused = false;
            try {
                call("case.dashboard", {{"open", false}}, lead);
            } catch (const Refused &e) {
                refused = e.message().contains("link");
            }
            CHECK(refused);
            CHECK_EQ(QString::fromUtf8(read(outside)), "keep me");
            // a link to nowhere: nothing is made where it points
            TestEnv::unlink(dash);
            CHECK(TestEnv::link(tmp.path() + "/dash-nowhere.txt", dash));
            CHECK_THROWS(writeDashboard(*dc), "link");
            call("task.add", {{"title", "third task"}, {"role", "web"}}, lead);
            CHECK(!QFileInfo::exists(tmp.path() + "/dash-nowhere.txt"));
            // the case's .nebula folder itself made a link (to its own contents, moved out of the case)
            TestEnv::unlink(dash);
            const QString moved = tmp.path() + "/dash-nebula-moved";
            if (QDir().rename(dd + "/.nebula", moved) && TestEnv::link(moved, dd + "/.nebula")) {
                CHECK_THROWS(writeDashboard(*dc), "link");
                CHECK(!QFileInfo::exists(moved + "/dashboard.neb"));
                TestEnv::unlink(dd + "/.nebula");
                CHECK(QDir().rename(moved, dd + "/.nebula"));
            }
            // and back to normal: drawn again, as a file of its own
            call("case.dashboard", {{"open", false}}, lead);
            CHECK(QFileInfo(dash).isFile() && !Report::isLink(dash) && read(dash).contains("third task"));
            for (const QString &e : entries(dd + "/.nebula")) CHECK(!e.endsWith(".part"));
        } else {
            std::printf("note: no symbolic links here; the dashboard link checks were skipped\n");
        }
        CHECK(dc->verify()["ok"].toBool());
    }

    // --- lab#10: the kit as kit.installed wrote it, or not: shown in the integrity statement and the limitations,
    // without failing the check -------------------------------------------------------------------------------------
    {
        const QString dk = tmp.path() + "/kit-drift";
        auto k = Case::create(dk, {{"title", "Kit drift"}, {"examiner", "enrell"}}, scope(), "lead");
        k->addEvidenceData("a", "a.txt", {{"source", "test"}}, "web");
        write(dk + "/opencode.jsonc", "{\"permission\": {\"bash\": \"ask\"}}\n");
        write(dk + "/AGENTS.md", "rules\n");
        k->log("examiner", "kit.installed", {{"files", QJsonArray{QJsonObject{{"file", "opencode.jsonc"}, {"sha256", QString::fromLatin1(QCryptographicHash::hash(read(dk + "/opencode.jsonc"), QCryptographicHash::Sha256).toHex())}},
                                                                 QJsonObject{{"file", "AGENTS.md"}, {"sha256", QString::fromLatin1(QCryptographicHash::hash(read(dk + "/AGENTS.md"), QCryptographicHash::Sha256).toHex())}}}}});
        Ctx kc;
        kc.actor = "reporter";
        kc.cwd = dk;
        const QJsonObject clean = call("report.build", {}, kc).toObject();
        const QString sc = QString::fromUtf8(read(clean["path"].toString()));
        CHECK(section(sc, "Integrity statement").contains("as kit.installed wrote it"));
        CHECK(!sc.contains("Case kit changes"));
        write(dk + "/opencode.jsonc", "{\"permission\": {\"bash\": \"allow\"}}\n");
        const QJsonObject r = call("report.build", {}, kc).toObject();
        CHECK(r["integrity_ok"].toBool());
        const QString sd = QString::fromUtf8(read(r["path"].toString()));
        const QString integ = section(sd, "Integrity statement");
        CHECK(integ.contains("1 file(s) differ from what kit.installed wrote, 1 of them setting what the agents may do"));
        CHECK(integ.contains("Case kit changes") && integ.contains("opencode.jsonc") && integ.contains("permissions, tools or code"));
        CHECK(integ.contains("Warnings from the check"));
        CHECK(section(sd, "Limitations").contains("other permissions than the case set up"));
        const QJsonObject js = QJsonDocument::fromJson(read(r["json"].toString())).object();
        CHECK(js["limitations"].toObject()["kit_drift"].toInt() == 1 && js["limitations"].toObject()["kit_drift_security"].toInt() == 1);
        CHECK(js["integrity"].toObject()["kit_drift"].toArray().size() == 1);
        CHECK(checkDoc(r["path"].toString()).errors == 0);
    }

    // --- lab run 2, B: the placeholders agents write print as written. The report ran the custody log's rules over them
    // again and printed new, wrong fingerprints ("token=Zq…(fp f63f1d00)" became "token=…(6 chars, fp 3629aac4) f63f1d00)").
    {
        using namespace Fx::Report;
        const QString ell = QString(QChar(0x2026));
        const QStringList lab{"Set-Cookie: lumen_sid=<masked, fp a6ffe03a>; Path=/",
                              "cookie: masked value fp a6ffe03a, Path=/ only)",
                              "token=Zq" + ell + "(fp f63f1d00)",
                              "https://hooks.example.com/in?token=<17 chars, fp f63f1d00>&amp;team=lab",
                              "identical Set-Cookie lumen_sid=<masked fp a6ffe03a>; Path=/ only (no Secure, HttpOnly, SameSite)",
                              "code.example.com/api/v1/login/api/v1/users/<AWS fp d5a5c710>",
                              "replaced by the masked form AKIA" + ell + "(20 chars, fp d5a5c710) in the summary",
                              "a 27-character value (masked: s3cr" + ell + ", fp 3fd7d3d7; the value is in E-0001)",
                              "the token=<masked> and password=[redacted] and key=\"masked\""};
        for (const QString &t : lab) {
            CHECK_EQ(scrubWritten(t), t);
            CHECK_EQ(scrubWrittenJson(QJsonObject{{"summary", t}}).toObject()["summary"].toString(), t);
        }
        // the custody log's rules leave them as they are too (those three were garbled), and still mask what is no placeholder
        for (int i : {0, 2, 3}) CHECK_EQ(scrub(lab[i]), lab[i]);
        CHECK_EQ(scrub("Set-Cookie: sid=<masked, fp a6ffe03a>; Path=/; HttpOnly; SameSite=Lax"), "Set-Cookie: sid=<masked, fp a6ffe03a>; Path=/; HttpOnly; SameSite=Lax");
        CHECK(!scrub("Cookie: a=REALSECRET123; b=<masked, fp 12345678>").contains("REALSECRET123"));
        // a value in a strict format is masked in agent text wherever it stands, inside a placeholder too
        CHECK(!scrubWritten("users/<masked AKIAIOSFODNN7EXAMPLE>").contains("AKIAIOSFODNN7EXAMPLE"));
        CHECK(scrubWritten("key AKIAIOSFODNN7EXAMPLE here").startsWith("key AKIA" + ell + "(20 chars, fp "));
        // what only the heuristic rules call a credential is left to the register (see below)
        CHECK_EQ(scrubWritten("password=hunter2hunter2"), "password=hunter2hunter2");

        // I: paths printed short: the case folder relative, a home folder "~"
        CHECK_EQ(shortPaths("ls /home/someone/Android/Sdk/build-tools/37.0.0/; command -v dexdump", "/srv/cases/x"),
                 "ls ~/Android/Sdk/build-tools/37.0.0/; command -v dexdump");
        CHECK_EQ(shortPaths("cat /srv/cases/x/derived/D-0001-a/out.txt in /srv/cases/x", "/srv/cases/x"), "cat derived/D-0001-a/out.txt in .");
        CHECK_EQ(shortPaths("/srv/cases/x-other/a and /srv/cases/xy", "/srv/cases/x"), "/srv/cases/x-other/a and /srv/cases/xy");
        CHECK_EQ(shortPaths("/Users/ana/Downloads/app.apk", "/srv/cases/x"), "~/Downloads/app.apk");
        CHECK_EQ(shortPaths("C:\\Users\\Ana\\Downloads\\app.apk", "/srv/cases/x"), "~\\Downloads\\app.apk");
        CHECK_EQ(shortPaths(tmp.path() + "/elsewhere/f.txt", "/srv/cases/x"), "~/elsewhere/f.txt");   // $HOME is tmp here
        CHECK_EQ(shortPaths("https://example.com/home/page and /var/log/x", "/srv/cases/x"), "https://example.com/home/page and /var/log/x");
    }

    // --- lab run 2, B, 3 and I in a case: agents write placeholders, a credential found in evidence and a raw key; the
    // store masks what is certainly a credential and says so, and the report prints the rest as written, paths short
    {
        const QString dl = tmp.path() + "/lab2";
        auto lc = Case::create(dl, {{"title", "Lab 2"}, {"examiner", "enrell"}}, scope(), "lead");
        lc->addEvidenceData("x", "app.min.js", {{"source", "https://example.com/static/js/app.min.js"}, {"method", "http get"}}, "web");
        // a token found in evidence (as web.bundle or apk.strings mask it, while examining)
        const QString token = "Zq8kQ2pL9vR4tY7wN";   // 17 characters, as the lab's webhook token
        {
            const Case::Redaction red(*lc);
            const Patterns::Examining examining;
            Patterns::mask(token);
        }
        const QString ell = QString(QChar(0x2026));
        Ctx web;
        web.actor = "web";
        web.cwd = dl;
        const QString cookieStep = "Set-Cookie: lumen_sid=<masked, fp a6ffe03a>; Path=/";
        const QJsonObject fa = call("finding.add", {{"title", "The same lumen_sid cookie value (fp a6ffe03a) is set on every response"},
                                                    {"summary", "cookie: masked value fp a6ffe03a, Path=/ only)"},
                                                    {"severity", "medium"}, {"evidence", QJsonArray{"E-0001"}},
                                                    {"steps", QJsonArray{cookieStep, "token=Zq" + ell + "(fp f63f1d00)"}}},
                                    web).toObject();
        CHECK(!fa.contains("masked"));   // nothing to mask: placeholders only
        CHECK_EQ(fa["steps"].toArray()[0].toString(), cookieStep);
        // 3: the found token and a raw AWS key id pasted into a finding, a task result, a timeline entry and a sealed
        // summary are masked before they are stored, and the answer says which
        const QJsonObject fb = call("finding.add", {{"title", "Hook URL carries a token"},
                                                    {"summary", "https://hooks.example.com/in?token=" + token + "&team=lab and AKIAIOSFODNN7EXAMPLE"},
                                                    {"severity", "medium"}, {"evidence", QJsonArray{"E-0001"}}},
                                    web).toObject();
        CHECK(fb["masked"].toArray().size() == 2);
        CHECK(fb["summary"].toString().contains("token=Zq" + ell + "(17 chars, fp ") && !fb["summary"].toString().contains(token));
        CHECK(fb["masked_note"].toString().contains("Zq" + ell + "(17 chars, fp "));
        const QJsonObject tk = call("task.add", {{"title", "check the hook"}, {"role", "web"}, {"detail", "token " + token}}, web).toObject();
        CHECK(tk["masked"].toArray().size() == 1 && !tk["detail"].toString().contains(token));
        const QJsonObject ev = call("timeline.add", {{"time", "2026-12-18T12:00:00Z"}, {"description", "hook called with " + token}, {"source", "E-0001"}}, web).toObject();
        CHECK(!ev["description"].toString().contains(token) && ev["masked"].toArray().size() == 1);
        const QJsonObject begun = call("derived.begin", {{"kind", "dex-inspect"}, {"inputs", QJsonArray{"E-0001"}}, {"tool", "python3"}}, web).toObject();
        const QString ddir = QDir(dl).absoluteFilePath(begun["dir"].toString());   // absolute, or relative to the case
        write(ddir + "/out.txt", "AWS = AKIAIOSFODNN7EXAMPLE\n");   // the artifact keeps what it holds
        const QJsonObject sealedD = call("derived.seal", {{"id", begun["id"]}, {"summary", "DEX string 3 is AKIAIOSFODNN7EXAMPLE"}}, web).toObject();
        CHECK(sealedD["masked"].toArray().size() == 1);
        CHECK(!read(ddir + "/derived.json").contains("AKIAIOSFODNN7EXAMPLE"));
        for (const char *f : {"/findings.json", "/tasks.json", "/timeline.json"}) CHECK(!read(dl + f).contains(token.toUtf8()));
        // a review that writes the lab's own placeholder form
        Ctx rv;
        rv.actor = "reviewer";
        rv.cwd = dl;
        const QString note = "Checked E-0001: identical Set-Cookie lumen_sid=<masked fp a6ffe03a>; Path=/ and the hook value "
                             "https://hooks.example.com/in?token=<17 chars, fp f63f1d00>&amp;team=lab";
        call("finding.review", {{"id", fa["id"]}, {"verdict", "verified"}, {"notes", note}}, rv);
        // I: a step the harness blocked, naming a home folder and the case folder
        call("activity.record", {{"kind", "blocked"}, {"tool", "bash"}, {"reason", "is outside the case, in a home folder"},
                                 {"command", "ls /home/someone/Android/Sdk/build-tools/37.0.0/ " + dl + "/derived"}}, web);
        call("task.add", {{"title", "read /home/someone/notes.txt"}, {"role", "web"}}, web);

        Ctx rep;
        rep.actor = "reporter";
        rep.cwd = dl;
        const QJsonObject r = call("report.build", {}, rep).toObject();
        const QByteArray bytes = read(r["path"].toString());
        const QString src = QString::fromUtf8(bytes);
        CHECK(checkDoc(r["path"].toString()).errors == 0);
        // the placeholders as written (escaped as Markdown), and nothing rewritten
        CHECK(src.contains("Set-Cookie: lumen\\_sid=\\<masked, fp a6ffe03a\\>; Path=/"));
        CHECK(src.contains("cookie: masked value fp a6ffe03a, Path=/ only)"));
        CHECK(src.contains("token=Zq" + ell + "(fp f63f1d00)"));
        CHECK(src.contains("token=\\<17 chars, fp f63f1d00\\>\\&amp;team=lab"));
        CHECK(!r.contains("rewritten") && !r.contains("warning"));
        CHECK(!bytes.contains(token.toUtf8()) && !bytes.contains("AKIAIOSFODNN7EXAMPLE"));
        // paths: "~" for a home folder, the case folder relative, in the document and its twin
        const QString refusedH = section(src, "Authorization and scope");
        CHECK(refusedH.contains("~/Android/Sdk/build-tools/37.0.0/") && refusedH.contains(" derived"));
        CHECK(!bytes.contains("/home/someone") && !bytes.contains(dl.toUtf8()));
        const QByteArray twin = read(r["json"].toString());
        CHECK(!twin.contains("/home/someone") && !twin.contains(dl.toUtf8()));
        // and the dashboard
        writeDashboard(*lc);
        const QByteArray dash = read(dashboardPath(*lc));
        CHECK(dash.contains("read ~/notes.txt") && !dash.contains("/home/someone"));
    }

    std::printf(failures ? "%d failure(s)\n" : "ok\n", failures);
    return failures ? 1 : 0;
}
