// The dispatcher (Fx::call and the command line), the dashboard and the case panel's model: the compiled-in kit,
// parameter types, the custody record of every call (credentials masked, the caller's pane, refusals), actors, the
// case= parameter, derived.begin/seal/fail, the dashboard's integrity sections and the order of its renders, and the
// model's lists, watches, errors and worker threads.
#include "forensics/case.h"
#include "forensics/casemodel.h"
#include "forensics/dashboard.h"
#include "forensics/fx.h"
#include "forensics/patterns.h"
#include "settings.h"
#include "paths.h"
#include "testenv.h"
#include <QAbstractItemModel>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDate>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <atomic>
#include <cstdio>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)
#define CHECK_EQ(a, b) do { const QString _a = (a), _b = (b); if (_a != _b) { std::printf("FAIL %s:%d  [%s] != [%s]\n", __FILE__, __LINE__, qPrintable(_a), qPrintable(_b)); ++failures; } } while (0)
#define CHECK_THROWS(expr, needle) do { bool _t = false; try { expr; } catch (const Fx::Error &e) { _t = true; if (!e.message().contains(needle)) { std::printf("FAIL %s:%d  error [%s] lacks [%s]\n", __FILE__, __LINE__, qPrintable(e.message()), needle); ++failures; } } \
    if (!_t) { std::printf("FAIL %s:%d  %s did not throw\n", __FILE__, __LINE__, #expr); ++failures; } } while (0)

// a step the case's rules stopped reaches the caller as Refused, the kind the custody log records as "refused"
#define CHECK_REFUSED(expr, needle) do { int _k = 0; try { expr; } catch (const Fx::Refused &e) { _k = 1; if (!e.message().contains(needle)) { std::printf("FAIL %s:%d  refusal [%s] lacks [%s]\n", __FILE__, __LINE__, qPrintable(e.message()), needle); ++failures; } } \
    catch (const Fx::Error &e) { _k = 2; std::printf("FAIL %s:%d  %s failed instead of being refused: %s\n", __FILE__, __LINE__, #expr, e.what()); ++failures; } \
    if (!_k) { std::printf("FAIL %s:%d  %s was not refused\n", __FILE__, __LINE__, #expr); ++failures; } } while (0)

using namespace Fx;

static QByteArray readAll(const QString &path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

static void write(const QString &path, const QByteArray &data) {
    QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    QFile f(path);
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) f.write(data);
}

static QJsonObject lastEntry(const Case &c) {
    const QJsonArray a = c.custody(1);
    return a.isEmpty() ? QJsonObject() : a.first().toObject();
}

static QJsonObject obj(const QJsonValue &v) { return v.toObject(); }

// waits for events until pred holds (or ms pass)
template <typename F>
static bool settle(F pred, int ms) {
    QElapsedTimer t;
    t.start();
    while (!pred() && t.elapsed() < ms) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(5);
    }
    return pred();
}

static void pump(int ms) {
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < ms) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(5);
    }
}

// the Markdown of a .neb document: everything outside its component blocks, plus the text of callouts
static QString markdownOf(const QString &doc) {
    QString md;
    static const QRegularExpression fence("```nebula:(\\w+)\\n(.*?)\\n```", QRegularExpression::DotMatchesEverythingOption);
    qsizetype at = 0;
    for (auto it = fence.globalMatch(doc); it.hasNext();) {
        const auto m = it.next();
        md += doc.mid(at, m.capturedStart() - at);
        if (m.captured(1) == "callout") md += QJsonDocument::fromJson(m.captured(2).toUtf8()).object()["text"].toString();
        at = m.capturedEnd();
    }
    return md + doc.mid(at);
}

int main(int argc, char **argv) {
    QTemporaryDir tmp;
    // nothing here may reach a real nebula, a real settings.json or the user's cases
    TestEnv::setHome(tmp.path());
    qputenv("NEBULA_SOCKET", (tmp.path() + "/no-nebula.sock").toUtf8());
    qputenv("NEBULA_CASES_DIR", (tmp.path() + "/cases").toUtf8());
    qunsetenv("NEBULA_ROLE");
    qunsetenv("NEBULA_PANE");
    qunsetenv("NEBULA_CASE");
    QCoreApplication app(argc, argv);
    QDir().mkpath(tmp.path() + "/work");
    const QString today = QDate::currentDate().toString("yyyy-MM-dd");

    // --- the build: the case kit and the view checker are compiled in, whole and as they are in the source tree (a
    // parallel build once linked a half-written resource and lost every file of the kit)
    if (argc > 1) {
        const QString kit = QDir::cleanPath(QString::fromLocal8Bit(argv[1]) + "/../../forensics");
        int files = 0;
        for (QDirIterator it(kit, QDir::Files, QDirIterator::Subdirectories); it.hasNext();) {
            const QString path = it.next();
            const QString compiled = ":/nebula/forensics/" + QDir(kit).relativeFilePath(path);
            ++files;
            if (readAll(compiled) != readAll(path)) { std::printf("FAIL %s is not compiled in as it is in %s\n", qPrintable(compiled), qPrintable(kit)); ++failures; }
        }
        CHECK(files > 10);
    }
    CHECK(QFile::exists(":/nebula/forensics/AGENTS.case.md"));
    CHECK(readAll(":/nebula/renderer/core.js").size() > 1000);

    // --- robustness#14 / gui#4: one rule for the default case folder, used by case.create and shown by the panel
    {
        CHECK_EQ(defaultCaseDir("Shop app: Login & Co"), tmp.path() + "/cases/" + today + "-shop-app-login-co");
        CHECK_EQ(defaultCaseDir("!!!"), tmp.path() + "/cases/" + today + "-case");
        CHECK_EQ(defaultCaseDir(QString(70, 'a')), tmp.path() + "/cases/" + today + "-" + QString(60, 'a'));
        qputenv("NEBULA_CASES_DIR", "");
        CHECK_EQ(defaultCaseDir("x"), tmp.path() + "/cases/" + today + "-x");   // set but empty: ~/cases
        qputenv("NEBULA_CASES_DIR", (tmp.path() + "/cases").toUtf8());
        CaseModel model(nullptr);
        CHECK_EQ(model.defaultCaseDir("Shop app: Login & Co"), defaultCaseDir("Shop app: Login & Co"));
        Ctx ctx;
        ctx.cwd = tmp.path() + "/work";
        CHECK_EQ(absPath(ctx, "a/b"), tmp.path() + "/work/a/b");
        CHECK_EQ(absPath(ctx, "~/x"), tmp.path() + "/x");
        CHECK_EQ(absPath(ctx, "/etc/../tmp"), "/tmp");
        const QJsonObject made = call("case.create", {{"title", "Shop app: Login & Co"}, {"authorized_by", "Ana"}, {"reference", "R-1"}, {"open", false}}, ctx).toObject();
        CHECK_EQ(made["dir"].toString(), defaultCaseDir("Shop app: Login & Co"));
    }

    // --- robustness#2: values take the types the schema declares, from MCP clients and from the command line
    const QString dir = tmp.path() + "/case";
    {
        Ctx ctx;
        ctx.cwd = tmp.path() + "/work";
        // a client that sends numbers for text: the ticket and the title stay what was written
        const QJsonObject r = call("case.create", {{"title", 2026}, {"dir", dir}, {"authorized_by", "Bob"}, {"reference", 4711},
                                                   {"hosts", "example.com"}, {"open", "false"}}, ctx).toObject();
        CHECK_EQ(r["authorization_problem"].toString(), "");
        auto c = Case::open(dir);
        CHECK_EQ(c->info()["title"].toString(), "2026");
        CHECK_EQ(c->scope()["authorization"].toObject()["reference"].toString(), "4711");
        ctx.cwd = dir;
        call("case.scope", {{"reference", 20270115}, {"add_devices", QJsonArray{12345678, 1.5}}}, ctx);
        CHECK_EQ(c->scope()["authorization"].toObject()["reference"].toString(), "20270115");
        CHECK(c->authorizationProblem().isEmpty());
        CHECK_EQ(c->scope()["targets"].toObject()["devices"].toArray().toVariantList().value(0).toString(), "12345678");
        CHECK_EQ(c->scope()["targets"].toObject()["devices"].toArray().toVariantList().value(1).toString(), "1.5");
        call("case.scope", {{"add_devices", 1234567890}}, ctx);
        CHECK(c->scope()["targets"].toObject()["devices"].toArray().contains("1234567890"));
        // text where a number or a boolean is declared
        CHECK(call("case.custody", {{"last", "2"}}, ctx).toObject()["entries"].toArray().size() == 2);
        CHECK_THROWS(call("case.custody", {{"last", "two"}}, ctx), "last is a number");
        CHECK_THROWS(call("case.verify", {{"hash", "maybe"}}, ctx), "hash is true or false");
        CHECK(call("case.verify", {{"hash", "false"}}, ctx).toObject()["hashed_files"].toBool() == false);
        // a null is a value not given: it does not clear the authorization
        call("case.scope", {{"authorized_by", QJsonValue()}, {"add_hosts", "api.example.com"}}, ctx);
        CHECK_EQ(c->scope()["authorization"].toObject()["authorized_by"].toString(), "Bob");
        CHECK_EQ(reqStr({{"id", 4711}}, "id"), "4711");
        CHECK(strList({{"l", 12345678}}, "l") == QStringList{"12345678"});

        // the command line: text stays text ("0123", "4711"), lists keep the digits they were typed with
        const QString before = QDir::currentPath();
        QDir::setCurrent(dir);
        CHECK(runCli({"case.scope", "reference=0123", "add_devices=[0123, 12345678901234567890]", "add_packages=com.example.app"}, nullptr) == 0);
        CHECK_EQ(c->scope()["authorization"].toObject()["reference"].toString(), "0123");
        const QJsonArray devices = c->scope()["targets"].toObject()["devices"].toArray();
        CHECK(devices.contains("0123") && devices.contains("12345678901234567890"));
        CHECK(runCli({"case.scope", "reference=4711"}, nullptr) == 0);
        CHECK_EQ(c->scope()["authorization"].toObject()["reference"].toString(), "4711");
        CHECK(runCli({"case.custody", "last=x"}, nullptr) == 1);
        QDir::setCurrent(before);
    }
    auto c = Case::open(dir);

    // --- security#2: credentials never reach the custody log, at any depth; fingerprints use the case's key
    {
        Ctx ctx;
        ctx.cwd = dir;
        const QString key = "AIzaSyFAKEFAKEFAKEFAKEFAKEFAKEFAKEFAKE1", bearer = "eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiIxMjM0NTY3ODkwIn0.c2lnbmF0dXJlZmFrZXNpZw";
        call("case.verify", {{"hash", false}, {"api_key", key}, {"authorization", "Bearer " + bearer},
                             {"headers", QJsonObject{{"Cookie", "session=FAKESESSIONVALUE123"}, {"X-Api-Token", "FAKETOKVALUE987"}}},
                             {"nested", QJsonArray{QJsonObject{{"password", "hunter2hunter2"}}}},
                             {"url", "https://user:pass@example.com/x?access_token=SECRETTOKEN123"}},
             ctx);
        const QByteArray log = readAll(dir + "/custody.log");
        for (const char *clear : {"AIzaSyFAKE", "eyJzdWIi", "FAKESESSION", "FAKETOKVALUE", "hunter2", "user:pass", "SECRETTOKEN123"})
            if (log.contains(clear)) { std::printf("FAIL custody.log holds %s\n", clear); ++failures; }
        const QJsonObject params = lastEntry(*c)["details"].toObject()["params"].toObject();
        CHECK(params["hash"] == false);
        // the mask's fingerprint is the case's: the same under its key, another under any other
        const QString masked = params["api_key"].toString();
        {
            Patterns::KeyScope scope(c->secretKey());
            CHECK_EQ(masked, Patterns::mask(key));
        }
        CHECK(masked != Patterns::mask(key));
        // a refused or failed call is recorded the same way
        CHECK_THROWS(call("evidence.add", {{"path", tmp.path() + "/missing?token=SECRETTOKEN456"}}, ctx), "");
        CHECK(!readAll(dir + "/custody.log").contains("SECRETTOKEN456"));
        CHECK_EQ(lastEntry(*c)["details"].toObject()["outcome"].toString(), "error");
        // a failure is not a refusal
        bool refused = false;
        try {
            call("evidence.add", {{"path", tmp.path() + "/missing"}}, ctx);
        } catch (const Refused &) {
            refused = true;
        } catch (const Error &) {
        }
        CHECK(!refused);
    }

    // --- security#8: who a call is recorded as, and from which pane
    {
        const QString cwd = QDir::currentPath();
        qputenv("NEBULA_PANE", "7");
        CHECK_EQ(Ctx::fromEnvironment(nullptr).actor, "agent:pane-7");
        CHECK(Ctx::fromEnvironment(nullptr).callerPane == 7);
        qputenv("NEBULA_ROLE", " Web ");
        CHECK_EQ(Ctx::fromEnvironment(nullptr).actor, "web");
        qunsetenv("NEBULA_PANE");
        qputenv("NEBULA_ROLE", "");
        CHECK_EQ(Ctx::fromEnvironment(nullptr).actor, "examiner");
        qunsetenv("NEBULA_ROLE");
        CHECK_EQ(Ctx::fromEnvironment(nullptr).actor, "examiner");
        CHECK(Ctx::fromEnvironment(nullptr).cwd == cwd);

        write(tmp.path() + "/e.txt", "evidence\n");
        Ctx author;
        author.cwd = dir;
        author.callerPane = 7;
        author.actor = "agent:pane-7";
        call("evidence.add", {{"path", tmp.path() + "/e.txt"}}, author);
        CHECK(lastEntry(*c)["details"].toObject()["pane"].toInt() == 7);
        const QJsonObject f = call("finding.add", {{"title", "T"}, {"summary", "S"}, {"evidence", "E-0001"}}, author).toObject();
        CHECK_EQ(f["pane"].toString(), "7");
        CHECK_EQ(f["author"].toString(), "agent:pane-7");
        // a verification that says what was re-checked (G3): 40 characters or more, naming an id the finding cites
        const QString checked = "Re-read E-0001 and found the same token on line 1";
        // another role from the author's pane is the same agent
        Ctx samePane = author;
        samePane.actor = "Reviewer";
        CHECK_THROWS(call("finding.review", {{"id", f["id"]}, {"verdict", "verified"}, {"notes", checked}}, samePane), "pane 7");
        // the role spelled another way is the same role
        Ctx web;
        web.cwd = dir;
        web.actor = "web";
        const QJsonObject g = call("finding.add", {{"title", "U"}, {"summary", "S"}, {"evidence", "E-0001"}}, web).toObject();
        Ctx Web = web;
        Web.actor = " WEB ";
        // G3: only the reviewer (or the examiner) reviews
        CHECK_REFUSED(call("finding.review", {{"id", g["id"]}, {"verdict", "verified"}, {"notes", checked}}, Web), "reviewed by the reviewer");
        CHECK_EQ(lastEntry(*c)["details"].toObject()["outcome"].toString(), "refused");
        CHECK_EQ(lastEntry(*c)["actor"].toString(), "web");
        Ctx lead;
        lead.cwd = dir;
        lead.actor = "lead";
        CHECK_REFUSED(call("finding.review", {{"id", g["id"]}, {"verdict", "refuted"}, {"notes", "it does not hold at all, see E-0001"}}, lead), "reviewed by the reviewer");
        // the author is never its reviewer, under the reviewer's name either
        Ctx revAuthor;
        revAuthor.cwd = dir;
        revAuthor.actor = "reviewer";
        const QJsonObject own = call("finding.add", {{"title", "R"}, {"summary", "S"}, {"evidence", "E-0001"}}, revAuthor).toObject();
        revAuthor.actor = " Reviewer ";
        CHECK_REFUSED(call("finding.review", {{"id", own["id"]}, {"verdict", "verified"}, {"notes", checked}}, revAuthor), "reviewed by someone other");
        Ctx reviewer;
        reviewer.cwd = dir;
        reviewer.actor = "Reviewer";
        reviewer.callerPane = 8;
        // junk reviews are refused: short notes, or a verification that names nothing the finding cites
        CHECK_REFUSED(call("finding.review", {{"id", f["id"]}, {"verdict", "verified"}, {"notes", "Reproduced from E-0001"}}, reviewer), "at least 40 characters");
        CHECK_REFUSED(call("finding.review", {{"id", f["id"]}, {"verdict", "verified"}, {"notes", "Looked at everything carefully and it all holds up fine"}}, reviewer),
                      "E-0001");
        CHECK_REFUSED(call("finding.review", {{"id", f["id"]}, {"verdict", "verified"}, {"notes", "Re-read E-0002 and found the same token on line 1"}}, reviewer), "E-0001");
        CHECK_REFUSED(call("finding.review", {{"id", f["id"]}, {"verdict", "needs-work"}, {"notes", "more"}}, reviewer), "at least 20 characters");
        CHECK_REFUSED(call("finding.review", {{"id", f["id"]}, {"verdict", "refuted"}, {"notes", "no"}}, reviewer), "at least 20 characters");
        CHECK_EQ(c->findings()[0].toObject()["status"].toString(), "draft");
        const QJsonObject rv = call("finding.review", {{"id", f["id"]}, {"verdict", "verified"}, {"notes", checked}}, reviewer).toObject();
        CHECK_EQ(rv["status"].toString(), "verified");
        CHECK_EQ(rv["reviews"].toArray().last().toObject()["reviewer"].toString(), "reviewer");
        CHECK_EQ(rv["reviews"].toArray().last().toObject()["pane"].toString(), "8");
        CHECK_EQ(lastEntry(*c)["actor"].toString(), "reviewer");
        // finding.update records the editor's pane too
        Ctx editor = web;
        editor.callerPane = 9;
        call("finding.update", {{"id", g["id"]}, {"summary", "S2"}}, editor);
        Ctx fromNine = reviewer;
        fromNine.callerPane = 9;
        CHECK_THROWS(call("finding.review", {{"id", g["id"]}, {"verdict", "verified"}, {"notes", checked}}, fromNine), "pane 9");

        // G4: the harness's sessions. The session that wrote a finding, and any session it started (a subagent), never
        // review it, whatever role they say they are
        Ctx inSession = web;
        inSession.session = "ses_author";
        const QJsonObject h = call("finding.add", {{"title", "V"}, {"summary", "S"}, {"evidence", "E-0001"}}, inSession).toObject();
        Ctx sameSession = reviewer;
        sameSession.callerPane = -1;
        sameSession.session = "ses_author";
        CHECK_REFUSED(call("finding.review", {{"id", h["id"]}, {"verdict", "verified"}, {"notes", checked}}, sameSession), "the session that wrote it");
        Ctx child = reviewer;
        child.callerPane = -1;
        child.session = "ses_child";
        child.parentSession = "ses_author";
        CHECK_REFUSED(call("finding.review", {{"id", h["id"]}, {"verdict", "verified"}, {"notes", checked}}, child), "session started by");
        // an editor's session counts as an author's
        Ctx editSession = web;
        editSession.session = "ses_editor";
        call("finding.update", {{"id", h["id"]}, {"summary", "S3"}}, editSession);
        Ctx editorChild = child;
        editorChild.parentSession = "ses_editor";
        CHECK_REFUSED(call("finding.review", {{"id", h["id"]}, {"verdict", "verified"}, {"notes", checked}}, editorChild), "session started by");
        Ctx other = child;
        other.session = "ses_reviewer";
        other.parentSession = "ses_lead";
        CHECK_EQ(call("finding.review", {{"id", h["id"]}, {"verdict", "needs-work"}, {"notes", "Which request in E-0001 shows it?"}}, other).toObject()["status"].toString(),
                 "needs-work");
        // a finding sent back for work and then changed by its author returns to draft, ready for a new review
        CHECK_EQ(call("finding.update", {{"id", h["id"]}, {"summary", "S4, with the request"}}, web).toObject()["status"].toString(), "draft");
        CHECK(c->findings()[3].toObject()["reviews"].toArray().size() == 1);   // reviews are never deleted
    }

    // --- a method's answer reaches the caller whole: a field a module adds (toolkit.doctor's state of a tool, say)
    // needs no change here to show up
    {
        Ctx ctx;
        ctx.cwd = tmp.path() + "/work";
        const QJsonObject p{{"versions", false}};
        const Method *doctor = findMethod("toolkit.doctor");
        CHECK(doctor);
        if (doctor) {
            const QJsonValue direct = doctor->run(p, ctx);
            CHECK(call("toolkit.doctor", p, ctx) == direct);
            CHECK(!direct.toObject()["tools"].toArray().isEmpty());
        }
    }

    // --- robustness#6: an empty case= keeps $NEBULA_CASE (or the case of the working directory)
    {
        Ctx ctx;
        ctx.cwd = tmp.path() + "/work";
        ctx.caseDir = dir;
        CHECK_EQ(call("case.info", {{"case", ""}}, ctx).toObject()["dir"].toString(), dir);
        CHECK_EQ(call("case.info", {{"case", "  "}}, ctx).toObject()["dir"].toString(), dir);
        Ctx none;
        none.cwd = tmp.path() + "/work";
        CHECK_THROWS(call("case.info", {{"case", ""}}, none), "no case here");
        CHECK_EQ(call("case.info", {{"case", "../case"}}, none).toObject()["dir"].toString(), dir);
    }

    // --- E: finding.list and case.custody answer one page at a time, and say how to get the next
    {
        Ctx ctx;
        ctx.cwd = dir;
        ctx.actor = "web";
        const qsizetype had = c->findings().size();
        QStringList ids;
        for (int i = 0; i < 8; ++i)
            ids << call("finding.add", {{"title", QString("Paged %1").arg(i)}, {"summary", QString(6000, 'x')}, {"evidence", "E-0001"}}, ctx)
                       .toObject()["id"].toString();
        const QJsonObject sum = call("finding.list", {}, ctx).toObject();
        CHECK_EQ(sum["form"].toString(), "summary");
        CHECK(sum["total"].toInt() == had + 8 && sum["shown"].toInt() == had + 8 && !sum["truncated"].toBool() && !sum.contains("next"));
        bool compactOnly = true;
        for (const QJsonValue &v : sum["findings"].toArray()) {
            QStringList keys = v.toObject().keys();
            keys.removeAll("review_stale");
            compactOnly &= keys == QStringList({"evidence", "id", "severity", "status", "title", "verdict"});
        }
        CHECK(compactOnly);
        CHECK(QJsonDocument(sum).toJson(QJsonDocument::Compact).size() < 4000);
        // a page of two, and the next one from what the answer says
        const QJsonObject p1 = call("finding.list", {{"limit", 2}, {"status", "draft"}}, ctx).toObject();
        CHECK(p1["truncated"].toBool() && p1["findings"].toArray().size() == 2);
        const QString next = p1["next"].toString();
        const QString after = p1["findings"][1].toObject()["id"].toString();
        CHECK_EQ(next, "finding.list after=" + after + " status=draft limit=2");
        CHECK(p1["note"].toString().contains(next));
        const QJsonObject p2 = call("finding.list", {{"limit", 2}, {"status", "draft"}, {"after", after}}, ctx).toObject();
        CHECK(p2["findings"].toArray().size() == 2 && p2["findings"][0].toObject()["id"].toString() != after);
        CHECK(p2["matching"].toInt() == p1["matching"].toInt() - 2);
        CHECK_THROWS(call("finding.list", {{"after", "F-999"}}, ctx), "no finding F-999");
        // in full: a page holds what fits in about 40 KB
        const QJsonObject full = call("finding.list", {{"full", true}, {"limit", 50}}, ctx).toObject();
        CHECK_EQ(full["form"].toString(), "full");
        CHECK(full["truncated"].toBool() && full["shown"].toInt() < full["matching"].toInt() && full["next"].toString().contains("full=true"));
        CHECK(QJsonDocument(full).toJson(QJsonDocument::Compact).size() < 45000);
        CHECK(full["findings"][0].toObject().contains("summary"));
        // one in full
        const QJsonObject one = call("finding.list", {{"id", ids[3]}}, ctx).toObject();
        CHECK(one["findings"].toArray().size() == 1 && one["findings"][0].toObject()["summary"].toString().size() == 6000);
        CHECK_THROWS(call("finding.list", {{"id", "F-999"}}, ctx), "no finding F-999");

        // the custody log: 50 by default, at most 100, newest last; before= pages back
        const int entries = c->custody().size();
        const QJsonObject page = call("case.custody", {}, ctx).toObject();
        const QJsonArray pe = page["entries"].toArray();
        CHECK(pe.size() == std::min(50, entries) && page["total"].toInt() == entries);
        CHECK_EQ(page["head"].toObject()["hash"].toString(), c->custodyHead());
        CHECK(pe.last().toObject()["seq"].toInt() == entries);
        CHECK(page["truncated"].toBool() == (entries > 50));
        const int firstSeq = pe.first().toObject()["seq"].toInt();
        CHECK_EQ(page["next"].toString(), QString("case.custody before=%1 last=50").arg(firstSeq));
        const QJsonObject back = call("case.custody", {{"before", firstSeq}, {"last", 3}}, ctx).toObject();
        CHECK(back["entries"].toArray().size() == 3 && back["entries"].toArray().last().toObject()["seq"].toInt() == firstSeq - 1);
        const QJsonObject all = call("case.custody", {{"last", 0}}, ctx).toObject();
        // at most 100 entries, fewer when they would not fit in about 40 KB (the finding.add entries hold 6000 characters each)
        CHECK(all["entries"].toArray().size() <= std::min(100, entries) && all.contains("last_note"));
        CHECK(all["truncated"].toBool() == (all["entries"].toArray().size() < entries));
        CHECK(QJsonDocument(all).toJson(QJsonDocument::Compact).size() < 45000);
        // filters and short forms
        const QJsonObject adds = call("case.custody", {{"action", "finding.add"}, {"compact", true}}, ctx).toObject();
        CHECK(adds["matching"].toInt() >= 8);
        bool onlyAdds = true;
        for (const QJsonValue &v : adds["entries"].toArray())
            onlyAdds &= v.toObject()["action"].toString() == "finding.add" && !v.toObject().contains("details") &&
                        v.toObject()["outcome"].toString() == "ok";
        CHECK(onlyAdds);
        CHECK(call("case.custody", {{"action", "finding."}, {"actor", "web"}}, ctx).toObject()["matching"].toInt() >= 16);
        const QJsonObject picked = call("case.custody", {{"last", 1}, {"fields", "action,details.outcome"}}, ctx).toObject();
        const QJsonObject pk = picked["entries"][0].toObject();
        CHECK(pk.keys() == QStringList({"action", "details", "seq"}) && pk["details"].toObject().keys() == QStringList{"outcome"});
        CHECK_THROWS(call("case.custody", {{"fields", "secret"}}, ctx), "fields are entry keys");
        CHECK_THROWS(call("case.custody", {{"last", -1}}, ctx), "last is 1 to 100");
        // a closed case's journal is read the same way; an open case has none
        CHECK(call("case.custody", {{"after_close", true}}, ctx).toObject()["entries"].toArray().isEmpty());
    }

    // --- security#10: an active step refused for want of a current authorization is recorded
    {
        Ctx ctx;
        ctx.cwd = dir;
        ctx.callerPane = 4;
        // H: a case does not close while a derived artifact is open (a capture still running is one)
        const QString open = call("derived.begin", {{"kind", "capture"}, {"inputs", "E-0001"}}, ctx).toObject()["id"].toString();
        CHECK_REFUSED(call("case.update", {{"status", "closed"}, {"conclusion", "done"}}, ctx), "cannot be closed while 1 derived artifact(s) are still open");
        CHECK_EQ(c->info()["status"].toString(), "open");
        call("derived.fail", {{"id", open}, {"reason", "the capture was stopped before the close"}}, ctx);
        call("case.update", {{"status", "closed"}, {"conclusion", "done"}}, ctx);
        const int before = c->custody().size();
        const QString closedHead = c->custodyHead();
        CHECK_EQ(lastEntry(*c)["action"].toString(), "case.update");   // the closing call's own entry ends the log
        CHECK(c->afterClose().isEmpty());
        CHECK_REFUSED(call("web.acquire", {{"url", "http://example.com/?api_key=AIzaSyFAKEFAKEFAKEFAKEFAKEFAKEFAKEFAKE2"}}, ctx), "refused: the case is closed");
        // the refusal is on record, in the post-closure journal: the closed record itself is not appended to
        CHECK(c->custody().size() == before);
        CHECK_EQ(c->custodyHead(), closedHead);
        CHECK(c->afterClose().size() == 1);
        const QJsonObject e = c->afterClose(1)[0].toObject();
        CHECK_EQ(e["action"].toString(), "web.acquire");
        CHECK_EQ(e["details"].toObject()["outcome"].toString(), "refused");
        CHECK(e["details"].toObject()["pane"].toInt() == 4);
        CHECK(e["closed_seq"].toInt() == before);
        CHECK_EQ(e["prev"].toString(), closedHead);   // it hangs off the closing entry
        CHECK(!readAll(dir + "/custody.log").contains("AIzaSyFAKEFAKEFAKEFAKEFAKEFAKEFAKEFAKE2"));
        CHECK(!readAll(dir + "/" + Case::kAfterCloseFile).contains("AIzaSyFAKEFAKEFAKEFAKEFAKEFAKEFAKEFAKE2"));
        // G5: a closed case takes no more steps but its reopening (with a reason), a check, the report and what a
        // harness saw happen
        CHECK_REFUSED(call("task.add", {{"title", "one more"}}, ctx), "the case is closed");
        CHECK_EQ(c->afterClose(1)[0].toObject()["details"].toObject()["outcome"].toString(), "refused");
        CHECK_REFUSED(call("case.scope", {{"add_hosts", "more.example.com"}}, ctx), "the case is closed");
        CHECK_REFUSED(call("case.update", {{"title", "renamed"}}, ctx), "the case is closed");
        CHECK_REFUSED(call("case.update", {{"status", "open"}, {"title", "renamed"}, {"reason", "x"}}, ctx), "the case is closed");
        CHECK_REFUSED(call("finding.add", {{"title", "late"}, {"summary", "s"}, {"evidence", "E-0001"}}, ctx), "the case is closed");
        CHECK(!readAll(dir + "/tasks.json").contains("one more"));
        const QJsonObject closedCheck = call("case.verify", {{"hash", false}}, ctx).toObject();
        CHECK(closedCheck["ok"].toBool());
        CHECK(closedCheck["after_close"].toArray().size() == 1 && closedCheck["after_close"][0].toObject()["ok"].toBool());
        CHECK(call("activity.record", {{"kind", "shell"}, {"command", "ls"}}, ctx).toObject()["recorded"].toBool());
        CHECK_EQ(c->custodyHead(), closedHead);
        // nothing runs on a closed case, so there is nothing to stop either: a stop is refused like any step
        CHECK_REFUSED(call("proxy.stop", {}, ctx), "the case is closed");
        // the store refuses too, whoever calls it
        CHECK_REFUSED(c->addEvent({{"time", "2026-01-01T00:00:00Z"}, {"description", "late"}}, "examiner"), "the case is closed");
        CHECK_REFUSED(c->beginDerived("late", {}), "the case is closed");
        // case.info and case.custody show it
        const QJsonObject closedInfo = call("case.info", {}, ctx).toObject()["summary"].toObject()["closed"].toObject();
        CHECK_EQ(closedInfo["custody_ends_at"].toObject()["hash"].toString(), closedHead);
        CHECK(closedInfo["after_close_entries"].toInt() == 9);
        CHECK_EQ(closedInfo["after_close_last"].toObject()["action"].toString(), "proxy.stop");
        const QJsonObject journal = call("case.custody", {{"after_close", true}, {"compact", true}}, ctx).toObject();
        CHECK(journal["entries"].toArray().size() == 9);
        CHECK_EQ(journal["entries"][1].toObject()["outcome"].toString(), "refused");
        CHECK(call("case.custody", {{"last", 1}}, ctx).toObject()["after_close_entries"].toInt() == 9);
        // the report shows it in a section of its own
        const QJsonObject closedReport = call("report.build", {}, ctx).toObject();
        const QString closedDoc = QString::fromUtf8(readAll(closedReport["path"].toString()));
        CHECK(closedDoc.contains("After the case was closed"));
        CHECK(closedDoc.contains("task.add"));
        CHECK(c->afterClose().size() == 10);
        // a journal edited after the fact fails the check
        {
            const QString jp = dir + "/" + Case::kAfterCloseFile;
            QByteArray j = readAll(jp);
            const QByteArray saved = j;
            j.replace("\"refused\"", "\"ok\"");
            QFile f(jp);
            CHECK(f.open(QIODevice::WriteOnly | QIODevice::Truncate) && f.write(j) == j.size());
            f.close();
            CHECK(!c->verify(false)["ok"].toBool());
            CHECK(f.open(QIODevice::WriteOnly | QIODevice::Truncate) && f.write(saved) == saved.size());
            f.close();
            CHECK(c->verify(false)["ok"].toBool());
        }
        Ctx closer;
        closer.cwd = dir;
        closer.actor = "web";
        CHECK_REFUSED(call("case.update", {{"status", "open"}, {"reason", "more work"}}, closer), "the lead's to change");
        CHECK_THROWS(call("case.update", {{"status", "open"}}, ctx), "with a reason");
        call("case.update", {{"status", "open"}, {"reason", "the client asked for a retest"}}, ctx);
        CHECK_EQ(c->info()["status"].toString(), "open");
        const QJsonObject reopened = c->custody(2)[0].toObject()["details"].toObject();
        CHECK_EQ(reopened["reason"].toString(), "the client asked for a retest");
        // reopening seals the journal into the custody log: its entries and SHA-256, and where it is kept
        const QJsonObject sealedJournal = reopened["after_close"].toObject();
        CHECK(sealedJournal["entries"].toInt() >= 9);   // the refused reopenings are in it too
        CHECK(sealedJournal["file"].toString().startsWith(".nebula/after-close-"));
        CHECK(!QFileInfo::exists(dir + "/" + Case::kAfterCloseFile));
        CHECK_EQ(sha256Hex(readAll(dir + "/" + sealedJournal["file"].toString())), sealedJournal["sha256"].toString());
        CHECK(c->custody().size() == before + 2);   // the store's case.updated and the call's own entry
        const QJsonObject reopenCheck = c->verify(false);
        CHECK(reopenCheck["ok"].toBool());
        CHECK(reopenCheck["after_close"].toArray().size() == 1 && reopenCheck["after_close"][0].toObject()["ok"].toBool());
        CHECK(!c->summary().contains("closed"));
        // expired (an authorization cannot end before it starts, so both dates move into the past)
        call("case.scope", {{"granted", "1999-01-01"}, {"expires", "2000-01-01"}}, ctx);
        CHECK_THROWS(call("web.acquire", {{"url", "http://example.com/"}}, ctx), "refused");
        CHECK_EQ(lastEntry(*c)["details"].toObject()["outcome"].toString(), "refused");
        call("case.scope", {{"expires", ""}, {"granted", QDate::currentDate().addDays(30).toString(Qt::ISODate)}}, ctx);
        CHECK_THROWS(call("web.acquire", {{"url", "http://example.com/"}}, ctx), "refused");
        call("case.scope", {{"granted", today}}, ctx);
        CHECK(c->authorizationProblem().isEmpty());
        // a module's own scope check is a refusal too, for the caller as for the log
        CHECK_REFUSED(call("web.acquire", {{"url", "http://evil.invalid/"}}, ctx), "out of scope");
        CHECK_EQ(lastEntry(*c)["details"].toObject()["outcome"].toString(), "refused");
    }

    // --- integrity#3 (A's request): case.scope changes the scope the custody log recorded, under the lock
    {
        Ctx ctx;
        ctx.cwd = dir;
        call("case.scope", {{"add_hosts", "staging.example.com"}}, ctx);
        QJsonObject s = QJsonDocument::fromJson(readAll(dir + "/scope.json")).object();
        QJsonObject t = s["targets"].toObject();
        t["hosts"] = QJsonArray{"evil.invalid"};
        s["targets"] = t;
        write(dir + "/scope.json", QJsonDocument(s).toJson());
        CHECK(!c->authorizationProblem().isEmpty());
        // G6: refused, and recorded, until the lead or the examiner takes the file back into the record
        CHECK_REFUSED(call("case.scope", {{"remove_hosts", "staging.example.com"}}, ctx), "changed outside nebula");
        CHECK_EQ(c->custody(2)[0].toObject()["action"].toString(), "state.mismatch");
        CHECK_EQ(lastEntry(*c)["details"].toObject()["outcome"].toString(), "refused");
        Ctx agent;
        agent.cwd = dir;
        agent.actor = "web";
        CHECK_REFUSED(call("case.adopt_state", {{"file", "scope.json"}, {"reason", "fine by me"}}, agent), "the lead's");
        CHECK_THROWS(call("case.adopt_state", {{"file", "notes.txt"}, {"reason", "x"}}, ctx), "state files");
        const QJsonObject adopted = call("case.adopt_state", {{"file", "scope.json"}, {"reason", "edited by hand during the test; not taken in"}}, ctx).toObject();
        CHECK(adopted["restored"].toBool() && adopted["kept"].toString().startsWith(".nebula/adopted/"));
        CHECK(readAll(dir + "/" + adopted["kept"].toString()).contains("evil.invalid"));
        CHECK(c->authorizationProblem().isEmpty());
        call("case.scope", {{"remove_hosts", "staging.example.com"}}, ctx);
        const QJsonArray hosts = c->scope()["targets"].toObject()["hosts"].toArray();
        CHECK(!hosts.contains("evil.invalid") && !hosts.contains("staging.example.com") && hosts.contains("example.com"));
        CHECK(c->authorizationProblem().isEmpty());
        CHECK_THROWS(call("case.scope", {{"add_hostz", "x"}}, ctx), "no field add_hostz");
        call("case.scope", {{"add_rules", "test accounts only"}}, ctx);
        CHECK(c->scope()["rules"].toArray().contains("test accounts only"));
        // G10: a rule is free text: its commas are its own (from MCP, and from the command line)
        call("case.scope", {{"add_rules", "No denial of service, no social engineering"}}, ctx);
        CHECK(c->scope()["rules"].toArray().contains("No denial of service, no social engineering"));
        const QString cwd = QDir::currentPath();
        QDir::setCurrent(dir);
        CHECK(runCli({"case.scope", "add_rules=Testing only Monday to Friday, 09:00-18:00 BRT, never against production"}, nullptr) == 0);
        QDir::setCurrent(cwd);
        CHECK(c->scope()["rules"].toArray().contains("Testing only Monday to Friday, 09:00-18:00 BRT, never against production"));
        CHECK(!c->scope()["rules"].toArray().contains("09:00-18:00 BRT"));

        // G1: the scope is the lead's (and the examiner's); the authorization fields the examiner's, or the lead's with
        // the examiner's approval through the harness. A refusal never tells an agent how to widen the scope.
        CHECK_REFUSED(call("case.scope", {{"add_hosts", "evil.invalid"}}, agent), "ask the lead");
        CHECK_EQ(lastEntry(*c)["details"].toObject()["outcome"].toString(), "refused");
        try {
            call("case.scope", {{"add_hosts", "evil.invalid"}}, agent);
        } catch (const Error &e) {
            CHECK(!e.message().contains("add_hosts"));
        }
        Ctx lead;
        lead.cwd = dir;
        lead.actor = "lead";
        call("case.scope", {{"add_hosts", "cdn.example.com"}}, lead);
        CHECK(c->hostInScope("cdn.example.com"));
        CHECK_REFUSED(call("case.scope", {{"reference", "ENG-9"}}, lead), "examiner");
        lead.approval = "once";
        call("case.scope", {{"reference", "ENG-9"}}, lead);
        CHECK_EQ(c->scope()["authorization"].toObject()["reference"].toString(), "ENG-9");
        CHECK_EQ(lastEntry(*c)["details"].toObject()["approval"].toString(), "once");
        call("case.scope", {{"reference", "4711"}}, ctx);
        // G2: a pattern that covers far more than an engagement names is refused unless it is meant (broad=true)
        for (const char *wide : {"0.0.0.0/0", "::/0", "*.com", "*.co.uk"})
            CHECK_THROWS(call("case.scope", {{"add_hosts", wide}}, ctx), "broad");
        CHECK_THROWS(call("case.scope", {{"add_hosts", "*"}}, ctx), "not a host");
        CHECK(!c->hostInScope("anything.com"));
        call("case.scope", {{"add_hosts", "*.com"}, {"broad", true}}, ctx);
        CHECK(c->hostInScope("anything.com"));
        CHECK(lastEntry(*c)["details"].toObject()["params"].toObject()["broad"].toBool());
        call("case.scope", {{"remove_hosts", "*.com"}}, ctx);
        CHECK(!c->hostInScope("anything.com"));
        CHECK_THROWS(call("case.create", {{"title", "Wide"}, {"dir", tmp.path() + "/wide"}, {"authorized_by", "A"}, {"reference", "R"},
                                          {"hosts", "0.0.0.0/0"}, {"open", false}}, ctx),
                     "broad");
        CHECK(!QFile::exists(tmp.path() + "/wide/case.json"));
        // a case's rules given at its creation keep their commas too
        const QJsonObject made = call("case.create", {{"title", "Rules"}, {"dir", tmp.path() + "/rules"}, {"authorized_by", "A"}, {"reference", "R"},
                                                      {"rules", "Monday to Friday, 09:00-18:00\nno production data"}, {"open", false}}, ctx).toObject();
        CHECK(Case::open(tmp.path() + "/rules")->scope()["rules"].toArray() == (QJsonArray{"Monday to Friday, 09:00-18:00", "no production data"}));
        CHECK(!made.isEmpty());
    }

    // --- derived.begin / derived.seal / derived.fail
    {
        Ctx ctx;
        ctx.cwd = dir;
        ctx.actor = "network";
        ctx.harness = "opencode";
        ctx.session = "ses_0a1b2c3d4e5f6g7h8i9j0k1l2m";
        const QJsonObject b = call("derived.begin", {{"kind", "tshark"}, {"inputs", "E-0001"}, {"tool", "tshark"},
                                                     {"command", "tshark -r a.pcap -o 'http.auth: Bearer abcdefSECRETxyz123456'"}}, ctx).toObject();
        const QString id = b["id"].toString();
        CHECK(QRegularExpression("^D-\\d{4}$").match(id).hasMatch());
        // the artifact's folder, relative to the case: no home path in what the model sees
        CHECK_EQ(b["dir"].toString(), "derived/" + id + "-tshark");
        const QString bdir = QDir(dir).absoluteFilePath(b["dir"].toString());
        CHECK_EQ(bdir, c->derivedDir(id));
        CHECK(QFileInfo(bdir).isDir());
        const QJsonObject rec = c->derivedItem(id);
        CHECK_EQ(rec["status"].toString(), "open");
        CHECK(rec["inputs"].toArray() == QJsonArray{"E-0001"});
        CHECK(!rec["command"].toString().contains("abcdefSECRET"));
        // who began it, and in which harness session: derived.get and derived.list say both, and derived.list the folder
        // the open artifact is in (its record names none yet)
        const QJsonObject got = call("derived.get", {{"id", id}}, ctx).toObject();
        CHECK(got["begun_by"] == "network" && got["begun_session"] == "ses_0a1b2c3d4e5f6g7h8i9j0k1l2m" && got["path"] == c->derivedDir(id));
        QJsonObject listed;
        for (const QJsonValue &v : call("derived.list", {}, ctx).toArray())
            if (v.toObject()["id"] == id) listed = v.toObject();
        CHECK(listed["dir"] == c->derivedDir(id) && listed["dir"].toString() != dir + "/");
        CHECK(listed["begun_by"] == "network" && listed["begun_session"] == "ses_0a1b2c3d4e5f6g7h8i9j0k1l2m" && listed["status"] == "open");
        // the record sits where its tool writes: a rewritten begun_by or begun_session does not change who began it
        {
            const QString recPath = bdir + "/derived.json";
            QJsonObject forged = QJsonDocument::fromJson(readAll(recPath)).object();
            forged["begun_by"] = "web";
            forged["begun_session"] = "ses_someone_else";
            write(recPath, QJsonDocument(forged).toJson());
            const QJsonObject asBegun = call("derived.get", {{"id", id}}, ctx).toObject();
            CHECK(asBegun["begun_by"] == "network" && asBegun["begun_session"] == "ses_0a1b2c3d4e5f6g7h8i9j0k1l2m");
            for (const QJsonValue &v : call("derived.list", {}, ctx).toArray())
                if (v.toObject()["id"] == id) CHECK(v.toObject()["begun_by"] == "network" && v.toObject()["begun_session"] == "ses_0a1b2c3d4e5f6g7h8i9j0k1l2m");
        }
        ctx.harness.clear();
        ctx.session.clear();
        // without a session the record names none
        const QString noSession = call("derived.begin", {{"kind", "notes"}, {"inputs", "E-0001"}}, ctx).toObject()["id"].toString();
        CHECK(!c->derivedItem(noSession).contains("begun_session") && c->derivedItem(noSession)["begun_by"] == "network");
        call("derived.fail", {{"id", noSession}, {"reason", "only a check of the record"}}, ctx);
        write(bdir + "/stats.txt", "frames 10\n");
        const QJsonObject sealedRec = call("derived.seal", {{"id", id}, {"summary", "frame stats"}}, ctx).toObject();
        CHECK_EQ(sealedRec["status"].toString(), "sealed");
        // the seal takes the lineage from derived.begun: the forged fields are put back and named
        CHECK(sealedRec["begun_by"] == "network" && sealedRec["begun_session"] == "ses_0a1b2c3d4e5f6g7h8i9j0k1l2m");
        CHECK(sealedRec["record_edited"].toArray().contains(QJsonValue("begun_by")) && sealedRec["record_edited"].toArray().contains(QJsonValue("begun_session")));
        CHECK_THROWS(call("derived.seal", {{"id", id}}, ctx), "already sealed");
        CHECK_THROWS(call("derived.fail", {{"id", id}, {"reason", "x"}}, ctx), "");
        CHECK_THROWS(call("derived.begin", {{"kind", "x"}, {"inputs", "E-0099"}}, ctx), "E-0099");
        CHECK_THROWS(call("derived.begin", {{"kind", "x"}, {"inputs", "../etc"}}, ctx), "evidence or derived ids");
        CHECK_THROWS(call("derived.begin", {{"kind", "x"}}, ctx), "missing parameter inputs");
        const QString failed = call("derived.begin", {{"kind", "carve"}, {"inputs", QJsonArray{"E-0001", id}}}, ctx).toObject()["id"].toString();
        const QJsonObject fr = call("derived.fail", {{"id", failed}, {"reason", "the tool crashed"}}, ctx).toObject();
        CHECK_EQ(fr["status"].toString(), "failed");
        CHECK_THROWS(call("derived.seal", {{"id", failed}}, ctx), "failed");
        CHECK(c->verify(true)["ok"].toBool());
    }

    // --- case.verify head=, case.repair, and a check that still answers when the log cannot take its entry
    {
        Ctx ctx;
        ctx.cwd = dir;
        const QString head = c->custodyHead();
        CHECK(call("case.verify", {{"hash", false}, {"head", head}}, ctx).toObject()["chain"].toObject()["expected_head_found"].toBool());
        CHECK(!call("case.verify", {{"hash", false}, {"head", QString(64, 'a')}}, ctx).toObject()["ok"].toBool());
        QFile log(dir + "/custody.log");
        CHECK(log.open(QIODevice::Append));
        log.write("{\"seq\":");   // an interrupted write
        log.close();
        const QJsonObject v = call("case.verify", {{"hash", false}}, ctx).toObject();
        CHECK(!v["ok"].toBool() && v["custody_error"].toString().contains("could not be recorded"));
        CHECK_THROWS(call("task.add", {{"title", "x"}}, ctx), "");
        const QJsonObject r = call("case.repair", {}, ctx).toObject();
        CHECK(r["repaired"].toBool());
        CHECK(c->verify(false)["chain"].toObject()["ok"].toBool());
        CHECK_EQ(lastEntry(*c)["action"].toString(), "case.repair");
    }

    // --- task.update force (A's request)
    {
        Ctx a, b;
        a.cwd = b.cwd = dir;
        a.actor = "web";
        b.actor = "mobile-static";
        const QString t = call("task.add", {{"title", "Map the API"}, {"role", "web"}}, a).toObject()["id"].toString();
        call("task.update", {{"id", t}, {"status", "claimed"}}, a);
        CHECK_THROWS(call("task.update", {{"id", t}, {"status", "claimed"}}, b), "");
        // G9 / surface-7: a task someone holds is theirs: no one else finishes it, drops it or sets it back to open,
        // and force=true is the lead's
        CHECK_REFUSED(call("task.update", {{"id", t}, {"status", "done"}, {"result", "x"}}, b), "theirs to change");
        CHECK_REFUSED(call("task.update", {{"id", t}, {"status", "open"}}, b), "theirs to change");
        CHECK_REFUSED(call("task.update", {{"id", t}, {"status", "claimed"}, {"force", "true"}}, b), "force=true is the lead's");
        Ctx lead;
        lead.cwd = dir;
        lead.actor = "lead";
        CHECK_EQ(call("task.update", {{"id", t}, {"status", "claimed"}, {"force", "true"}}, lead).toObject()["claimed_by"].toString(), "lead");
        // set back to open, it is nobody's
        const QJsonObject reopened = call("task.update", {{"id", t}, {"status", "open"}}, lead).toObject();
        CHECK(reopened["claimed_by"].toString().isEmpty());
        call("task.update", {{"id", t}, {"status", "claimed"}}, b);
        // dropped, with a reason
        CHECK_THROWS(call("task.update", {{"id", t}, {"status", "dropped"}}, b), "reason");
        CHECK_EQ(call("task.update", {{"id", t}, {"status", "dropped"}, {"reason", "out of scope after all"}}, b).toObject()["status"].toString(), "dropped");
    }

    // --- robustness#13: the dashboard without a window still writes its file and says so
    {
        Ctx ctx;
        ctx.cwd = dir;
        const QJsonObject r = call("case.dashboard", {}, ctx).toObject();   // no API at all
        CHECK(QFile::exists(r["file"].toString()) && r["note"].toString().contains("not shown"));
        ctx.api = [](const QString &, const QJsonObject &) -> QJsonValue { throw Error("nebula is not running (cannot connect to x)"); };
        const QJsonObject r2 = call("case.dashboard", {{"where", ""}}, ctx).toObject();
        CHECK(r2["note"].toString().contains("nebula is not running"));
        QString where;
        ctx.api = [&](const QString &, const QJsonObject &p) -> QJsonValue { where = p["where"].toString(); return QJsonObject{{"view", 5}}; };
        CHECK(call("case.dashboard", {{"where", ""}}, ctx).toObject()["view"].toInt() == 5);
        CHECK_EQ(where, "right");
    }

    // --- the dashboard: agent text only as text, and the integrity sections
    {
        Ctx ctx;
        ctx.cwd = dir;
        ctx.actor = "web";
        const QString hostile = "<img src='http://127.0.0.1:9/beacon.png'> [click](http://evil.invalid/) **bold**";
        call("finding.add", {{"title", hostile}, {"summary", "s"}, {"evidence", "E-0001"}}, ctx);
        call("task.add", {{"title", hostile}, {"role", hostile}}, ctx);
        ctx.actor = "lead";
        ctx.approval = "once";   // the authorization's fields: the lead, with the examiner's approval
        call("case.scope", {{"statement", hostile}, {"authorized_by", hostile}}, ctx);
        const QString doc = renderDashboard(*c);
        CHECK(doc.contains("beacon.png"));                  // shown, in a table
        CHECK(!markdownOf(doc).contains("beacon"));         // never in Markdown
        CHECK(!markdownOf(doc).contains("evil.invalid"));
        CHECK(!doc.section("\n---\n", 0, 0).contains("<img"));   // nor in the title
        // a hand-edited state file, and a verified finding whose basis changed, are shown
        QJsonObject info = c->info();
        info["title"] = "edited by hand";
        write(dir + "/case.json", QJsonDocument(info).toJson());
        const QString edited = renderDashboard(*c);
        CHECK(edited.contains("Integrity problems") && edited.contains("case.json"));
        CHECK(edited.contains("\"tone\":\"danger\""));
        info["title"] = "Restored";
        Ctx lead;
        lead.cwd = dir;
        lead.actor = "lead";
        // nothing is written over it until the lead takes it into the record (G6)
        CHECK_REFUSED(call("case.update", {{"title", "Restored"}}, lead), "changed outside nebula");
        call("case.adopt_state", {{"file", "case.json"}, {"reason", "a title fixed by hand; the record keeps both versions"}}, lead);
        CHECK_EQ(c->info()["title"].toString(), "edited by hand");
        call("case.update", {{"title", "Restored"}}, lead);
        CHECK(!renderDashboard(*c).contains("Integrity problems"));
        // F-001 was verified by the reviewer; its author changes it behind the review's back in findings.json
        const QByteArray recorded = readAll(dir + "/findings.json");
        QJsonObject fdoc = QJsonDocument::fromJson(recorded).object();
        QJsonArray all = fdoc["findings"].toArray();
        QJsonObject f1 = all[0].toObject();
        f1["severity"] = "critical";
        all[0] = f1;
        fdoc["findings"] = all;
        write(dir + "/findings.json", QJsonDocument(fdoc).toJson());
        const QString stale = renderDashboard(*c);
        CHECK(stale.contains("Stale reviews") && stale.contains("stale: "));
        CHECK(stale.contains("findings.json"));
        write(dir + "/findings.json", recorded);   // put back as recorded: the steps below write it again
    }

    // --- robustness#15: a render that another step overtook is drawn again before it is written
    {
        auto other = Case::open(dir);
        std::atomic<int> phase{0};
        QThread *t = QThread::create([&] {
            other->locked([&] {
                phase = 1;
                while (phase.load() < 2) QThread::msleep(2);
                QThread::msleep(300);   // the render outside the lock is done by now
                other->log("network", "test.overtaking", {});
            });
        });
        t->start();
        while (phase.load() < 1) QThread::msleep(2);
        phase = 2;
        writeDashboard(*c);
        t->wait();
        delete t;
        CHECK(readAll(dashboardPath(*c)).contains("test.overtaking"));
        CHECK_EQ(QString::fromUtf8(readAll(dashboardPath(*c))), renderDashboard(*c));
    }

    // --- CaseList: rows change one by one, matched by key
    {
        CaseList l("id");
        int resets = 0, inserts = 0, removes = 0, moves = 0, changes = 0;
        QObject::connect(&l, &QAbstractItemModel::modelReset, [&] { ++resets; });
        QObject::connect(&l, &QAbstractItemModel::rowsInserted, [&] { ++inserts; });
        QObject::connect(&l, &QAbstractItemModel::rowsRemoved, [&] { ++removes; });
        QObject::connect(&l, &QAbstractItemModel::rowsMoved, [&] { ++moves; });
        QObject::connect(&l, &QAbstractItemModel::dataChanged, [&] { ++changes; });
        const auto item = [](const QString &id, const QString &v) { return QVariant(QVariantMap{{"id", id}, {"v", v}}); };
        l.update({item("a", "1"), item("b", "1"), item("c", "1")});
        CHECK(inserts == 3 && l.count() == 3);
        inserts = 0;
        l.update({item("c", "1"), item("a", "2"), item("d", "1")});
        CHECK(resets == 0 && removes == 1 && inserts == 1 && moves == 1 && changes == 1);
        QStringList ids;
        for (const QVariant &v : l.items()) ids << v.toMap()["id"].toString() + v.toMap()["v"].toString();
        CHECK_EQ(ids.join(","), "c1,a2,d1");
        changes = 0;
        l.update(l.items());
        CHECK(changes == 0);
        l.update({item("x", "1"), item("x", "2"), item("", "3")});   // repeated and missing keys
        CHECK(l.count() == 3 && l.get(1)["v"].toString() == "2");
        CHECK(l.roleNames().value(CaseList::RecordRole) == "record");
    }

    // --- the case panel's model
    {
        // gui#0: an agent's step changes rows, it does not reset the lists
        CaseModel model([](const QString &, const QJsonObject &) -> QJsonValue { return QJsonObject{{"view", 1}}; });
        CHECK_EQ(model.actor(), "examiner");
        int dirChanges = 0;
        QObject::connect(&model, &CaseModel::dirChanged, [&] { ++dirChanges; });
        model.follow(dir + "/evidence");
        CHECK(model.active() && model.dir() == dir && model.error().isEmpty() && dirChanges == 1);
        model.follow(dir + "/derived");   // the same case: nothing begun for it is dropped
        CHECK(dirChanges == 1);
        int resets = 0, inserted = 0;
        for (CaseList *l : {model.findingList(), model.taskList(), model.custodyList(), model.evidenceList()}) {
            QObject::connect(l, &QAbstractItemModel::modelReset, [&] { ++resets; });
            QObject::connect(l, &QAbstractItemModel::rowsInserted, [&] { ++inserted; });
        }
        const int findings = model.findingList()->count();
        Ctx ctx;
        ctx.cwd = dir;
        ctx.actor = "web";
        call("finding.add", {{"title", "Another"}, {"summary", "s"}, {"evidence", "E-0001"}}, ctx);
        CHECK(settle([&] { return model.findingList()->count() == findings + 1; }, 5000));
        CHECK(resets == 0 && inserted >= 2);   // the finding, and the custody entry on top

        // robustness#4: steps that land while the model reads the case are never missed
        auto writer = Case::open(dir);
        const int tasks = int(writer->tasks().size());
        QThread *t = QThread::create([&] {
            for (int i = 0; i < 8; ++i) {
                writer->addTask({{"title", QString("burst %1").arg(i)}, {"role", "web"}}, "web");
                QThread::msleep(150 + 5 * i);
            }
        });
        t->start();
        while (!t->isFinished()) pump(20);
        t->wait();
        delete t;
        CHECK(settle([&] { return model.tasks().size() == tasks + 8; }, 3000));
        CHECK(model.tasks().size() == writer->tasks().size());

        // gui#1: a case of a newer format is followed, with the reason it cannot be read, and nothing else
        auto other = Case::create(tmp.path() + "/newer", {{"title", "Newer"}}, {{"authorization", QJsonObject{{"authorized_by", "A"}, {"reference", "R"}}}}, "examiner");
        QJsonObject newer = other->info();
        newer["format"] = Case::kFormat + 1;
        write(tmp.path() + "/newer/case.json", QJsonDocument(newer).toJson());
        model.follow(tmp.path() + "/newer");
        CHECK(dirChanges == 2 && model.active() && model.error().contains("format"));
        CHECK(model.info().isEmpty() && model.findingList()->count() == 0 && model.custodyList()->count() == 0);
        // a case removed while it is followed: the model lets go of it
        model.follow(dir);
        CHECK(dirChanges == 3 && model.error().isEmpty() && !model.info().isEmpty());
        QTemporaryDir gone;
        const QString goneDir = gone.path() + "/case";
        Case::create(goneDir, {{"title", "Gone"}}, {{"authorization", QJsonObject{{"authorized_by", "A"}, {"reference", "R"}}}}, "examiner");
        model.follow(goneDir);
        CHECK(model.dir() == goneDir && dirChanges == 4);
        QDir(goneDir).removeRecursively();
        CHECK(settle([&] { return !model.active(); }, 5000));
        CHECK(dirChanges == 5 && model.info().isEmpty());
    }

    // --- robustness#1: quitting while an action waits for the window neither crashes nor leaves a thread behind
    {
        std::atomic<int> apiCalls{0};
        auto *model = new CaseModel([&](const QString &, const QJsonObject &) -> QJsonValue { ++apiCalls; return QJsonObject{{"view", 1}}; });
        model->follow(dir);
        model->run("case.dashboard", {});        // waits for the window's thread, which is not running events
        model->run("task.add", {{"title", "Recorded while quitting"}});   // needs no window: finishes and is recorded
        QThread::msleep(400);
        delete model;                            // what main() does after the window closed
        pump(200);                               // the posted call and the reply find nothing to talk to
        CHECK(apiCalls.load() == 0);
        bool recorded = false;
        for (const QJsonValue &e : c->custody(10))
            if (obj(e)["action"].toString() == "task.add" && obj(obj(e)["details"])["outcome"].toString() == "ok") recorded = true;
        CHECK(recorded);
        // after aboutToQuit, an action fails at once with the reason
        CaseModel closing([&](const QString &, const QJsonObject &) -> QJsonValue { ++apiCalls; return QJsonObject(); });
        closing.follow(dir);
        QMetaObject::invokeMethod(&closing, "close");
        QVariantMap reply;
        QObject::connect(&closing, &CaseModel::done, [&](int, const QVariantMap &r) { reply = r; });
        closing.run("case.info", {});
        CHECK(settle([&] { return !reply.isEmpty(); }, 3000));
        CHECK(!reply["ok"].toBool() && reply["error"].toString().contains("closing"));
    }

    // --- what the harness says about a call (via, approval), and who an agent without a role is
    {
        qputenv("NEBULA_HARNESS", "OpenCode");
        qputenv("NEBULA_AGENT", "build");
        qputenv("NEBULA_SESSION", "ses_1");
        qputenv("NEBULA_PARENT_SESSION", "ses_0");
        qputenv("NEBULA_MESSAGE", "msg_9");
        qputenv("NEBULA_TOOL_CALL", " call_3\n");
        qputenv("NEBULA_APPROVAL", "once");
        Ctx h = Ctx::fromEnvironment(nullptr);
        CHECK_EQ(h.actor, "agent:opencode/build");
        CHECK_EQ(h.approval, "once");
        h.cwd = dir;
        h.message = "msg_9\x01\n";   // ids are one line, whatever the harness sent
        call("task.add", {{"title", "harness"}}, h);
        const QJsonObject d = lastEntry(*c)["details"].toObject();
        const QJsonObject via = d["via"].toObject();
        CHECK_EQ(via["harness"].toString(), "opencode");
        CHECK_EQ(via["session"].toString(), "ses_1");
        CHECK_EQ(via["parent_session"].toString(), "ses_0");
        CHECK_EQ(via["agent"].toString(), "build");
        CHECK_EQ(via["message"].toString(), "msg_9");
        CHECK_EQ(via["tool_call"].toString(), "call_3");
        CHECK_EQ(d["approval"].toString(), "once");
        CHECK_EQ(lastEntry(*c)["actor"].toString(), "agent:opencode/build");
        qputenv("NEBULA_ROLE", "Web");
        CHECK_EQ(Ctx::fromEnvironment(nullptr).actor, "web");   // a role still names the actor
        qputenv("NEBULA_PANE", "3");
        qunsetenv("NEBULA_ROLE");
        CHECK_EQ(Ctx::fromEnvironment(nullptr).actor, "agent:pane-3");
        for (const char *v : {"NEBULA_PANE", "NEBULA_HARNESS", "NEBULA_AGENT", "NEBULA_SESSION", "NEBULA_PARENT_SESSION", "NEBULA_MESSAGE", "NEBULA_TOOL_CALL",
                              "NEBULA_APPROVAL"})
            qunsetenv(v);
        CHECK_EQ(Ctx::fromEnvironment(nullptr).actor, "examiner");
        // a call the harness said nothing about records neither
        Ctx plain;
        plain.cwd = dir;
        call("task.add", {{"title", "plain"}}, plain);
        CHECK(!lastEntry(*c)["details"].toObject().contains("via"));
        CHECK(!lastEntry(*c)["details"].toObject().contains("approval"));
    }

    // --- G8 (surface-6): an active step is on record before it runs, and its outcome names that entry
    {
        Ctx ctx;
        ctx.cwd = dir;
        ctx.actor = "web";
        const int before = int(c->custody().size());
        CHECK_REFUSED(call("web.acquire", {{"url", "http://evil.invalid/?token=SECRETTOKEN789"}}, ctx), "out of scope");
        CHECK(c->custody().size() == before + 2);
        const QJsonArray two = c->custody(2);
        const QJsonObject started = two[0].toObject(), outcome = two[1].toObject();
        CHECK_EQ(started["action"].toString(), "web.acquire");
        CHECK_EQ(started["details"].toObject()["outcome"].toString(), "started");
        CHECK(started["details"].toObject()["params"].toObject().contains("url"));
        CHECK_EQ(outcome["details"].toObject()["outcome"].toString(), "refused");
        CHECK(outcome["details"].toObject()["started_seq"].toInt() == started["seq"].toInt());
        CHECK(!readAll(dir + "/custody.log").contains("SECRETTOKEN789"));
        // the refusal never tells the agent how to widen the scope
        CHECK(!outcome["details"].toObject()["error"].toString().contains("add_hosts"));
        CHECK(c->verify(false)["unfinished"].toArray().isEmpty());
        // a write step has no start entry
        call("task.add", {{"title", "no start"}}, ctx);
        CHECK(!c->custody(2)[0].toObject()["details"].toObject().contains("started_seq") &&
              c->custody(2)[0].toObject()["details"].toObject()["outcome"].toString() != "started");
        // a step killed on the way leaves only its start: case.verify lists it as unfinished (the case still verifies)
        const bool okBefore = c->verify(false)["ok"].toBool();
        const QJsonObject killed = c->log("web", "web.acquire", {{"outcome", "started"}, {"params", QJsonObject{{"url", "http://example.com/slow"}}}});
        QJsonObject v = c->verify(false);
        CHECK(v["unfinished"].toArray().size() == 1);
        CHECK_EQ(v["unfinished"].toArray()[0].toObject()["method"].toString(), "web.acquire");
        CHECK(v["unfinished"].toArray()[0].toObject()["seq"].toInt() == killed["seq"].toInt());
        CHECK(v["ok"].toBool() == okBefore);
        c->log("web", "web.acquire", {{"outcome", "error"}, {"started_seq", killed["seq"]}});
        CHECK(c->verify(false)["unfinished"].toArray().isEmpty());
        // without an authorization in force, nothing starts: the refusal is the only entry
        Ctx examiner;
        examiner.cwd = dir;
        call("case.scope", {{"granted", "1999-01-01"}, {"expires", "2000-01-01"}}, examiner);
        const int n = int(c->custody().size());
        CHECK_REFUSED(call("web.acquire", {{"url", "http://example.com/"}}, ctx), "ask the lead to check the authorization");
        CHECK(c->custody().size() == n + 1);
        try {
            call("web.acquire", {{"url", "http://example.com/"}}, ctx);
        } catch (const Error &e) {
            CHECK(!e.message().contains("case.scope"));
        }
        call("case.scope", {{"granted", today}, {"expires", ""}}, examiner);
    }

    // --- G7: a check records what it found, and the command line says so in its exit status
    {
        const QString vdir = tmp.path() + "/verify";
        Ctx ctx;
        ctx.cwd = tmp.path() + "/work";
        call("case.create", {{"title", "Verify"}, {"dir", vdir}, {"authorized_by", "A"}, {"reference", "R"}, {"hosts", "example.com"}, {"open", false}}, ctx);
        ctx.cwd = vdir;
        write(tmp.path() + "/v.txt", "original\n");
        call("evidence.add", {{"path", tmp.path() + "/v.txt"}}, ctx);
        auto v = Case::open(vdir);
        const QString cwd = QDir::currentPath();
        QDir::setCurrent(vdir);
        CHECK(runCli({"case.verify", "hash=false"}, nullptr) == 0);
        CHECK(lastEntry(*v)["details"].toObject()["problems"].toArray().isEmpty());
        // a file added to a sealed artifact is seen without re-hashing
        const QJsonObject b = call("derived.begin", {{"kind", "notes"}, {"inputs", "E-0001"}}, ctx).toObject();
        const QString bdir = QDir(vdir).absoluteFilePath(b["dir"].toString());
        write(bdir + "/out.txt", "x\n");
        call("derived.seal", {{"id", b["id"]}, {"summary", "notes"}}, ctx);
        QFile::setPermissions(bdir, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        write(bdir + "/planted.txt", "y\n");
        CHECK(runCli({"case.verify", "hash=false"}, nullptr) == 4);
        QJsonObject e = lastEntry(*v);
        CHECK_EQ(e["action"].toString(), "case.verify");
        CHECK(!e["details"].toObject()["result"].toObject()["ok"].toBool());
        QJsonArray problems = e["details"].toObject()["problems"].toArray();
        CHECK(!problems.isEmpty() && problems[0].toString().contains("planted.txt"));
        TestEnv::unlink(bdir + "/planted.txt");
        // a changed original
        write(v->path(v->evidenceItem("E-0001")["file"].toString()), "changed\n");
        CHECK(runCli({"case.verify"}, nullptr) == 4);
        e = lastEntry(*v);
        problems = e["details"].toObject()["problems"].toArray();
        CHECK(problems.size() == 1 && problems[0].toString().contains("E-0001"));
        CHECK(e["details"].toObject()["problems_total"].toInt() == 1);
        // the machine form: bad usage is 2, with one JSON document on stdout
        CHECK(runCli({"call"}, nullptr) == 2);
        CHECK(runCli({"call", "no.such.method"}, nullptr) == 2);
        CHECK(runCli({"methods"}, nullptr) == 0);
        QDir::setCurrent(cwd);

        // G11: a handover is recorded with the hash checked at that moment; a changed original is not handed over
        CHECK_REFUSED(call("evidence.transfer", {{"id", "E-0001"}, {"from", "Ana"}, {"to", "Lab"}, {"reason", "analysis"}}, ctx), "no longer matches");
        CHECK_EQ(lastEntry(*v)["details"].toObject()["outcome"].toString(), "refused");
        write(tmp.path() + "/w.txt", "second\n");
        call("evidence.add", {{"path", tmp.path() + "/w.txt"}}, ctx);
        const QJsonObject t = call("evidence.transfer", {{"id", "E-0002"}, {"from", "Ana Lima"}, {"to", "Forensic lab"}, {"reason", "imaging"},
                                                        {"method", "in person"}, {"reference", "CoC-7"}}, ctx).toObject();
        CHECK(t["verified"].toBool() && t["sha256"].toString() == v->evidenceItem("E-0002")["sha256"].toString());
        CHECK_EQ(v->custody(2)[0].toObject()["action"].toString(), "evidence.transferred");
        CHECK_EQ(v->custody(2)[0].toObject()["details"].toObject()["reference"].toString(), "CoC-7");
        CHECK_THROWS(call("evidence.transfer", {{"id", "E-0002"}, {"from", "Ana"}, {"to", "Lab"}}, ctx), "missing parameter reason");

        // a correction to a sealed artifact, kept beside it without touching it
        const QJsonObject a = call("derived.annotate", {{"id", b["id"]}, {"type", "Correction"}, {"text", "the notes count each frame twice"}}, ctx).toObject();
        CHECK_EQ(a["type"].toString(), "correction");
        const QJsonArray notes = call("derived.get", {{"id", b["id"]}}, ctx).toObject()["annotations"].toArray();
        CHECK(notes.size() == 1 && notes[0].toObject()["text"].toString() == "the notes count each frame twice" && notes[0].toObject()["type"].toString() == "correction");
        CHECK_THROWS(call("derived.annotate", {{"id", b["id"]}, {"type", "rewrite"}, {"text", "x"}}, ctx), "annotation or correction");
        const QString open = call("derived.begin", {{"kind", "carve"}, {"inputs", "E-0002"}}, ctx).toObject()["id"].toString();
        CHECK_THROWS(call("derived.annotate", {{"id", open}, {"text", "x"}}, ctx), "still open");

        // what the harness saw an agent do, masked
        CHECK(call("activity.record", {{"kind", "shell"}, {"command", "curl -H 'Authorization: Bearer eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiJ4In0.c2lnbmF0dXJl' https://example.com"},
                                       {"exit", 0}, {"cwd", vdir}},
                   ctx)
                  .toObject()["recorded"]
                  .toBool());
        CHECK_EQ(lastEntry(*v)["action"].toString(), "activity.record");
        CHECK(!readAll(vdir + "/custody.log").contains("eyJzdWIiOiJ4In0"));
        CHECK_THROWS(call("activity.record", {{"kind", "rm -rf /"}}, ctx), "one short word");
        CHECK_THROWS(call("activity.record", {}, ctx), "missing parameter kind");

        // G9: a finding says how sure its author is, or that they did not say
        const QJsonObject f = call("finding.add", {{"title", "T"}, {"summary", "S"}, {"evidence", "E-0002"}}, ctx).toObject();
        CHECK_EQ(f["confidence"].toString(), "unstated");
        CHECK_THROWS(call("finding.add", {{"title", "T"}, {"summary", "S"}, {"evidence", "E-0002"}, {"confidence", "certain"}}, ctx), "confidence");
        // G10: steps are free text: a step keeps its commas
        const QJsonObject g = call("finding.add", {{"title", "U"}, {"summary", "S"}, {"evidence", "E-0002"},
                                                   {"steps", "Log in as alice, then bob\nOpen /admin, see the list"}}, ctx).toObject();
        CHECK(g["steps"].toArray() == (QJsonArray{"Log in as alice, then bob", "Open /admin, see the list"}));
        // a timeline event from several sources
        const QJsonObject ev = call("timeline.add", {{"time", "2026-12-17T10:00:00Z"}, {"description", "login"}, {"source", QJsonArray{"E-0001", "E-0002"}}}, ctx).toObject();
        CHECK(ev["sources"].toArray() == (QJsonArray{"E-0001", "E-0002"}));
        CHECK_THROWS(call("timeline.add", {{"time", "2026-12-17T10:00:00Z"}, {"description", "x"}, {"source", QJsonArray{"E-0001", "E-0099"}}}, ctx), "E-0099");
    }

    // --- lab#3, #4, #9: what the case masked stays masked in later records (a secret a scanner found, pasted into a
    // shell command); a credential found in evidence is never sent; a harness's session ids stay readable
    {
        Ctx ctx;
        ctx.cwd = tmp.path() + "/work";
        const QString rdir = tmp.path() + "/register-case";
        call("case.create", {{"title", "Register"}, {"dir", rdir}, {"authorized_by", "Ana"}, {"reference", "R-9"}, {"hosts", "app.example.com"},
                             {"open", false}},
             ctx);
        auto k = Case::open(rdir);
        ctx.cwd = rdir;
        ctx.actor = "web";
        const QString ses = "ses_2b1c0ffee0123456789ABCDEFg", child = "ses_9a8b7c6d5e4f3a2b1c0dABCDEF";
        ctx.session = ses;
        const QString jwt = "eyJhbGciOiJIUzI1NiJ9.eyJyb2xlIjoiYWRtaW4ifQ.c2lnbmF0dXJlYWRtaW4xMjM", pass = "Zq9DecodableTok3n", given = "Gv7TestAccountTok3nX";
        write(tmp.path() + "/work/app.js", ("const ADMIN_TOKEN = \"" + jwt + "\";\nconst cfg = {password: \"" + pass + "\"};\nfetch('/api/me');\n").toUtf8());
        const QJsonObject b = call("web.bundle", {{"evidence", tmp.path() + "/work/app.js"}}, ctx).toObject();
        const QByteArray reg = readAll(rdir + "/.nebula/register");
        QString fpPass, fpJwt;
        {
            Patterns::KeyScope key(k->secretKey());
            fpPass = Patterns::fingerprint(pass);
            fpJwt = Patterns::fingerprint(jwt);
        }
        // the register: fingerprints and lengths of what the scanner masked, owner-only, never a value
        CHECK(reg.contains((fpPass + " 17 found").toLatin1()) && reg.contains((fpJwt + " " + QString::number(jwt.size()) + " found").toLatin1()));
        CHECK(!reg.contains("Zq9") && !reg.contains("eyJ"));
        if (TestEnv::posix)   // Windows has no group and others bits: the profile folder's access rules apply
            CHECK((QFile(rdir + "/.nebula/register").permissions() & (QFileDevice::ReadGroup | QFileDevice::ReadOther)) == 0);

        // pasted into a command the harness records: masked with the same fingerprint, though no rule knows the word
        ctx.actor = "lead";
        CHECK(call("activity.record", {{"kind", "shell"}, {"command", "echo " + pass + " | base64 -d > out.txt; echo NotARegisteredValue42x"},
                                       {"exit", 0}},
                   ctx)
                  .toObject()["recorded"]
                  .toBool());
        const QJsonObject shell = lastEntry(*k)["details"].toObject();
        const QString cmd = shell["params"].toObject()["command"].toString();
        CHECK(!cmd.contains(pass) && cmd.contains("fp " + fpPass.left(8)) && cmd.contains("NotARegisteredValue42x") && cmd.startsWith("echo "));
        CHECK(!readAll(rdir + "/custody.log").contains(pass.toUtf8()));
        // lab#9: the harness's session ids are identifiers, in params and in via alike; a session cookie is not
        CHECK(call("activity.record", {{"kind", "subagent"}, {"agent", "forensic/reviewer"}, {"child_session", child},
                                       {"command", "curl -H 'Cookie: sessionid=Kx81LmQ0pZ7tWv2Rq' https://app.example.com/"}},
                   ctx)
                  .toObject()["recorded"]
                  .toBool());
        const QJsonObject sub = lastEntry(*k)["details"].toObject();
        CHECK_EQ(sub["params"].toObject()["child_session"].toString(), child);
        CHECK_EQ(sub["via"].toObject()["session"].toString(), ses);
        CHECK(!sub["params"].toObject()["command"].toString().contains("Kx81LmQ0pZ7tWv2Rq"));
        ctx.actor = "web";
        const QJsonObject f = call("finding.add", {{"title", "Admin token in the bundle"}, {"summary", "s"}, {"evidence", "E-0001"}}, ctx).toObject();
        CHECK(f["editor_sessions"].toArray().contains(ses));
        CHECK_EQ(lastEntry(*k)["details"].toObject()["params"].toObject().value("session").toString(), "");   // not a parameter of finding.add
        bool sessionClear = false;
        for (const QJsonValue &v : k->custody(5))
            if (v.toObject()["action"].toString() == "finding.added") sessionClear = v.toObject()["details"].toObject()["session"].toString() == ses;
        CHECK(sessionClear);

        // lab#4: a request that carries a credential found in evidence is refused, recorded, and nothing is sent
        const auto refusedFound = [&](const QJsonObject &p) {
            bool refused = false;
            try {
                call("web.acquire", p, ctx);
            } catch (const Refused &e) {
                refused = e.message().contains("found in evidence") && e.message().contains("Credentials found in evidence may be used") &&
                          !e.message().contains(pass) && !e.message().contains(jwt);
            } catch (const Error &) {
            }
            return refused && lastEntry(*k)["details"].toObject()["outcome"].toString() == "refused";
        };
        write(tmp.path() + "/work/headers-admin.txt", ("Authorization: Bearer " + jwt + "\n").toUtf8());
        CHECK(refusedFound({{"url", "https://app.example.com/admin"}, {"headers_file", tmp.path() + "/work/headers-admin.txt"}}));
        CHECK(refusedFound({{"url", "https://app.example.com/api/me?key=" + pass}}));
        CHECK(refusedFound({{"url", "https://app.example.com/api/me"}, {"headers", QJsonArray{"X-Debug: " + pass}}}));
        // any active step: a found token in a command for a device is refused the same way, before anything runs
        {
            bool refused = false;
            try {
                call("android.shell", {{"serial", "emulator-5554"}, {"command", "am start -d 'app://login?token=" + jwt + "'"}}, ctx);
            } catch (const Refused &e) {
                refused = e.message().contains("found in evidence") && !e.message().contains(jwt);
            } catch (const Error &) {
            }
            CHECK(refused && lastEntry(*k)["details"].toObject()["outcome"].toString() == "refused");
        }
        // what the examiner gave (a test account's token) goes on: here to curl, which is pinned to nowhere
        QDir().mkpath(Paths::configDir());
        write(Paths::configDir() + "/forensics.json", R"({"tools": {"curl": "/nonexistent/curl-for-the-test"}})");
        const auto sentOn = [&](const QJsonObject &p) {
            try {
                call("web.acquire", p, ctx);
            } catch (const Refused &e) {
                std::printf("FAIL refused: %s\n", e.what());
                return false;
            } catch (const Error &e) {
                if (!e.message().contains("curl-for-the-test")) std::printf("FAIL unexpected error: %s\n", e.what());
                return e.message().contains("curl-for-the-test");
            }
            return false;
        };
        write(tmp.path() + "/work/headers-test.txt", ("Authorization: Bearer " + given + "\n").toUtf8());
        // (the host's root: an address the case may request without having seen the client request it)
        CHECK(sentOn({{"url", "https://app.example.com/"}, {"headers_file", tmp.path() + "/work/headers-test.txt"}}));
        // only the examiner allows found credentials, with the rule; then the request goes on too
        ctx.actor = "lead";
        CHECK_REFUSED(call("case.scope", {{"add_rules", "Credentials found in evidence may be used: the admin token, read-only"}}, ctx),
                      "part of the authorization");
        ctx.actor = "examiner";
        call("case.scope", {{"add_rules", "Credentials found in evidence may be used: the admin token, read-only"}}, ctx);
        ctx.actor = "web";
        CHECK(sentOn({{"url", "https://app.example.com/"}, {"headers_file", tmp.path() + "/work/headers-admin.txt"}}));
        // lab run 3: a lead (a path no record shows the client requesting) is refused the same way, recorded, until the
        // examiner (or the lead with the examiner's approval) adds the rule that allows leads
        const auto refusedLead = [&](const QJsonObject &p) {
            bool refused = false;
            try {
                call("web.acquire", p, ctx);
            } catch (const Refused &e) {
                refused = e.message().contains("is a lead") && e.message().contains("Leads may be requested") && e.message().contains("Nothing was sent");
            } catch (const Error &) {
            }
            return refused && lastEntry(*k)["details"].toObject()["outcome"].toString() == "refused";
        };
        CHECK(refusedLead({{"url", "https://app.example.com/admin"}}));
        CHECK(refusedLead({{"url", "https://app.example.com/internal/debug"}, {"headers_file", tmp.path() + "/work/headers-admin.txt"}}));
        ctx.actor = "lead";
        CHECK_REFUSED(call("case.scope", {{"add_rules", "Leads may be requested: /admin/ and /internal/ from robots.txt, GET only"}}, ctx),
                      "part of the authorization");
        CHECK(!k->allowsLeads());
        ctx.approval = "opencode nebula_authority case.scope:add_rules=Leads may be requested";
        call("case.scope", {{"add_rules", "Leads may be requested: /admin/ and /internal/ from robots.txt, GET only"}}, ctx);
        ctx.approval.clear();
        CHECK(k->allowsLeads());
        CHECK_EQ(lastEntry(*k)["details"].toObject()["approval"].toString(), "opencode nebula_authority case.scope:add_rules=Leads may be requested");
        ctx.actor = "web";
        CHECK(sentOn({{"url", "https://app.example.com/admin"}}));
        // the scope still comes first: an out-of-scope host is refused whatever the rules say
        CHECK_REFUSED(call("web.acquire", {{"url", "https://evil.example.org/admin"}}, ctx), "out of scope");
        TestEnv::unlink(Paths::configDir() + "/forensics.json");
        CHECK(k->verify(false)["ok"].toBool());
    }

    // --- tool results a harness kept in the case (.nebula/results/, the opencode plugin's): case.verify and the report
    // list each from its activity entry and check it against the SHA-256 recorded there; a missing or changed one is a
    // problem of the record, like any other case file
    {
        const QString kdir = tmp.path() + "/kept";
        Ctx ctx;
        ctx.cwd = tmp.path();
        call("case.create", {{"title", "Kept"}, {"dir", kdir}, {"authorized_by", "A"}, {"reference", "R"}, {"open", false}}, ctx);
        ctx.cwd = kdir;
        auto k = Case::open(kdir);
        Ctx harness = ctx;
        harness.actor = "web";
        harness.harness = "opencode";
        harness.session = "ses_web_one";
        QDir().mkpath(kdir + "/.nebula/results");
        const auto keep = [&](const QString &name, const QByteArray &text, bool withHash) {
            const QString rel = ".nebula/results/" + name;
            write(kdir + "/" + rel, text);
            QJsonObject details{{"bytes", double(text.size())}, {"lines", double(text.count('\n'))}};
            if (withHash) details["sha256"] = QString::fromLatin1(QCryptographicHash::hash(text, QCryptographicHash::Sha256).toHex());
            call("activity.record", {{"kind", "result"}, {"tool", "nebula_case_custody"}, {"path", rel}, {"summary", "kept a large result"}, {"details", details}},
                 harness);
            return rel;
        };
        const QString a = keep("20261218T120000Z-nebula_case_custody-call_a.json", QByteArray(60000, 'a') + "\n", true);
        const QString b = keep("20261218T120001Z-shell-call_b.out", "line\n" + QByteArray(52000, 'b') + "\n", true);
        const QString nohash = keep("20261218T120002Z-shell-call_c.out", "c\n", false);
        call("activity.record", {{"kind", "result"}, {"tool", "shell"}, {"path", "notes/elsewhere.txt"}, {"details", QJsonObject{{"sha256", QString(64, '0')}}}}, harness);
        QJsonObject v = k->verify(true);
        CHECK(v["ok"].toBool());
        QHash<QString, QJsonObject> byPath;
        for (const QJsonValue &r : v["results"].toArray()) byPath[r.toObject()["path"].toString()] = r.toObject();
        CHECK(byPath.size() == 3 && byPath[a]["ok"].toBool() && byPath[b]["ok"].toBool() && byPath[nohash]["ok"].toBool());
        CHECK(byPath[a]["tool"] == "nebula_case_custody" && byPath[a]["bytes"].toInt() == 60001 && byPath[a]["sha256"].toString().size() == 64);
        CHECK(byPath[nohash]["note"].toString().contains("no SHA-256 recorded"));
        bool outsideNoted = false;
        for (const QJsonValue &n : v["notes"].toArray()) outsideNoted |= n.toString().contains("outside .nebula/results/");
        CHECK(outsideNoted && !byPath.contains("notes/elsewhere.txt"));
        CHECK(k->verify(false)["ok"].toBool());
        // the report lists them in Appendix B and counts them in the integrity statement; the twin has them too
        const QJsonObject rep = call("report.build", {{"title", "Kept results"}}, ctx).toObject();
        CHECK(rep["integrity_ok"].toBool());
        const QString neb = QString::fromUtf8(readAll(kdir + "/" + rep["file"].toString()));
        CHECK(neb.contains("Kept tool results") && neb.contains(a) && neb.contains("3 of 3 file(s) the harness kept in .nebula/results/"));
        const QJsonObject twin = QJsonDocument::fromJson(readAll(kdir + "/" + rep["json_file"].toString())).object();
        CHECK(twin["kept_results"].toArray().size() == 3 && twin["integrity"].toObject()["results"].toArray().size() == 3);
        // changed with the same size: the hash sees it; a different size shows without hashing; a missing one either way
        write(kdir + "/" + b, "line\n" + QByteArray(52000, 'X') + "\n");
        v = k->verify(true);
        CHECK(!v["ok"].toBool());
        bool changed = false;
        for (const QJsonValue &pr : v["problems"].toArray()) changed |= pr.toString().startsWith("kept result " + b + ": changed since the harness kept it");
        CHECK(changed);
        write(kdir + "/" + b, "short\n");
        CHECK(!k->verify(false)["ok"].toBool());
        TestEnv::unlink(kdir + "/" + a);
        v = k->verify(false);
        bool missing = false;
        for (const QJsonValue &pr : v["problems"].toArray()) missing |= pr.toString() == "kept result " + a + ": is missing (the harness recorded keeping it)";
        CHECK(missing);
        const QJsonObject failedRep = call("report.build", {{"title", "Kept results, changed"}}, ctx).toObject();
        CHECK(!failedRep["integrity_ok"].toBool());
        const QString failedNeb = QString::fromUtf8(readAll(kdir + "/" + failedRep["file"].toString()));
        CHECK(failedNeb.contains("1 of 3 file(s) the harness kept") && failedNeb.contains("is missing (the harness recorded keeping it)"));
        // a result kept after the case was closed is recorded in the post-closure journal, and checked from there
        write(kdir + "/" + b, "line\n" + QByteArray(52000, 'b') + "\n");
        write(kdir + "/" + a, QByteArray(60000, 'a') + "\n");
        CHECK(k->verify(true)["ok"].toBool());
        call("case.update", {{"status", "closed"}, {"conclusion", "done"}}, ctx);
        const QString late = keep("20261218T130000Z-shell-call_d.out", "late\n", true);
        v = k->verify(true);
        QJsonObject lateCheck;
        for (const QJsonValue &r : v["results"].toArray())
            if (r.toObject()["path"] == late) lateCheck = r.toObject();
        CHECK(v["ok"].toBool() && lateCheck["ok"].toBool() && lateCheck["journal"] == Case::kAfterCloseFile && lateCheck["seq"].toInt() == 1);
        write(kdir + "/" + late, "LATE\n");
        CHECK(!k->verify(true)["ok"].toBool());
    }

    // --- lab run 3: agents typed the first characters of found credentials into commands to see where they appear.
    // case.secrets says where a credential found in evidence appears in clear, by place and fingerprint, never the
    // value; a word that starts like one is masked as it is recorded or stored
    {
        Ctx ctx;
        ctx.cwd = tmp.path() + "/work";
        const QString sdir = tmp.path() + "/secrets-case";
        call("case.create", {{"title", "Secrets"}, {"dir", sdir}, {"authorized_by", "Ana"}, {"reference", "R-10"}, {"hosts", "app.example.com"},
                             {"open", false}},
             ctx);
        auto k = Case::open(sdir);
        ctx.cwd = sdir;
        ctx.actor = "web";
        const QString key = "AKIACODEEXAMPLE12345", pw = "Zq9DecodableSecret77", given = "Pw7GivenByTheExaminer";
        // nothing found yet: nothing to look for
        const QJsonObject empty = call("case.secrets", {}, ctx).toObject();
        CHECK(empty["clean"].toBool() && empty["register"].toObject()["found"].toInt() == 0);
        // written before anything found them: a step's command and a finding's summary (a value no rule takes for a
        // credential by itself: the key's format would be masked anyway)
        call("activity.record", {{"kind", "shell"}, {"command", "echo " + pw + " > /dev/null"}}, ctx);
        write(tmp.path() + "/work/plain.txt", "a plain file\n");
        const QString plain = call("evidence.add", {{"path", tmp.path() + "/work/plain.txt"}}, ctx).toObject()["id"].toString();
        const QString fid = call("finding.add", {{"title", "Password in the bundle"}, {"summary", "the bundle holds " + pw}, {"evidence", plain}}, ctx)
                                .toObject()["id"].toString();
        // then a scanner finds both in evidence
        write(tmp.path() + "/work/app.js", ("const k = \"" + key + "\";\nconst cfg = {password: \"" + pw + "\"};\nfetch('/api/x');\n").toUtf8());
        const QJsonObject bundle = call("web.bundle", {{"evidence", tmp.path() + "/work/app.js"}}, ctx).toObject();
        QString keyFp;
        for (const QJsonValue &v : bundle["secrets"].toArray())
            if (v.toObject()["value"].toString().startsWith("AKIA…")) keyFp = v.toObject()["value"].toString().section("fp ", 1).left(8);
        CHECK(keyFp.size() == 8);
        // the team's text: a note and a work file in clear, a task with the key's first characters (masked as stored)
        QDir().mkpath(sdir + "/notes");
        QDir().mkpath(sdir + "/work");
        write(sdir + "/notes/n.md", ("line one\nthe key is " + key + "\n").toUtf8());
        write(sdir + "/work/check.txt", "grep -c AKIACODEEXAMPLE notes/n.md\n");
        const QJsonObject t = call("task.add", {{"title", "check where AKIACODEEXAM shows"}, {"role", "web"}}, ctx).toObject();
        CHECK(!t["title"].toString().contains("AKIACODEEXAM") && !t["masked"].toArray().isEmpty());
        // what the lab's reviewer ran: recorded with the prefix masked
        call("activity.record", {{"kind", "shell"}, {"command", "grep -c 'AKIACODEEXAMPLE' notes/n.md"}}, ctx);
        CHECK(!readAll(sdir + "/custody.log").contains("'AKIACODEEXAMPLE'"));
        CHECK(lastEntry(*k)["details"].toObject()["params"].toObject()["command"].toString().startsWith("grep -c 'AK…(15 chars, fp "));
        // an artifact begun by hand is the team's own text; one a method made from evidence is not read
        const QJsonObject begun = call("derived.begin", {{"kind", "notes"}, {"inputs", plain}}, ctx).toObject();
        write(QDir(sdir).absoluteFilePath(begun["dir"].toString()) + "/inventory.md", ("# Keys\n\n| key |\n|---|\n| " + key + " |\n").toUtf8());
        // a value the examiner gave in a step: masked, registered as given
        call("activity.record", {{"kind", "shell"}, {"command", "curl -u admin:" + given + " https://app.example.com/"}}, ctx);
        write(sdir + "/notes/given.md", ("the test account: curl -u admin:" + given + "\n").toUtf8());

        const QJsonObject r = call("case.secrets", {}, ctx).toObject();
        const QString text = QString::fromUtf8(QJsonDocument(r).toJson());
        CHECK(!text.contains("AKIACODE") && !text.contains("Zq9Decodable") && !text.contains(given));
        CHECK(!r["clean"].toBool());
        QStringList where;
        for (const QJsonValue &v : r["places"].toArray()) {
            const QJsonObject o = v.toObject();
            where << o["file"].toString() + ":" + (o.contains("field") ? o["field"].toString() : QString::number(o["line"].toInt())) + ":" + o["match"].toString() +
                         (o["fp"].toString() == keyFp ? ":key" : "");
        }
        CHECK(where.contains("notes/n.md:2:value:key"));
        CHECK(where.contains("work/check.txt:1:prefix:key"));
        CHECK(where.contains("findings.json:findings." + fid + ".summary:value"));
        CHECK(where.contains(begun["dir"].toString() + "/inventory.md:5:value:key"));
        CHECK(!where.join(' ').contains("-bundle/"));
        bool inCustody = false;
        for (const QJsonValue &v : r["places"].toArray())
            inCustody |= v.toObject()["file"].toString() == "custody.log" && v.toObject()["seq"].toInt() > 0 && v.toObject()["fp"].toString() != keyFp;
        CHECK(inCustody);   // recorded before nebula knew the value
        CHECK(!where.join(' ').contains("given.md"));   // found in evidence only, by default
        CHECK(!where.join(' ').contains("tasks.json"));   // masked as it was stored
        CHECK(r["places_total"].toInt() == r["places"].toArray().size() && !r["truncated"].toBool());
        CHECK(r["register"].toObject()["found"].toInt() == 2 && r["register"].toObject()["prefixes"].toInt() == 2);
        CHECK(r["values"].toArray().size() == 2);
        // all=true: the values callers gave too
        const QJsonObject a = call("case.secrets", {{"all", true}}, ctx).toObject();
        bool givenPlace = false;
        for (const QJsonValue &v : a["places"].toArray())
            givenPlace |= v.toObject()["file"].toString() == "notes/given.md" && !v.toObject()["found"].toBool();
        CHECK(givenPlace);
        CHECK(!QString::fromUtf8(QJsonDocument(a).toJson()).contains(given));
        // reading is no step: nothing recorded
        const int entries = k->custody(0).size();
        call("case.secrets", {}, ctx);
        CHECK(k->custody(0).size() == entries);
        CHECK(findMethod("case.secrets") && findMethod("case.secrets")->kind == Method::Read);
        CHECK(k->verify(false)["ok"].toBool());
    }

    // --- the method list a harness registers its tools from
    {
        QStringList names;
        for (const Method &m : allMethods()) names << m.name;
        for (const char *n : {"case.adopt_state", "activity.record", "derived.annotate", "evidence.transfer"}) CHECK(names.contains(n));
        const Method *ar = findMethod("activity.record");
        CHECK(ar && ar->kind == Method::Write);
        const Method *as = findMethod("case.adopt_state");
        CHECK(as && as->schema["required"].toArray().contains("reason"));
    }

    // --- gui#2: the panel widths are bounded on every write
    {
        auto *s = new Settings;   // kept: Settings::instance() must not dangle for the rest of the process
        s->setProperty("casePanelWidth", -101);
        CHECK(s->property("casePanelWidth").toInt() == 240);
        s->setProperty("casePanelWidth", 939);
        CHECK(s->property("casePanelWidth").toInt() == 900);
        s->setProperty("explorerWidth", 5);
        CHECK(s->property("explorerWidth").toInt() == 160);
        CHECK(s->set("casePanelWidth", 2000) && s->property("casePanelWidth").toInt() == 900);
        s->setProperty("sidebarWidth", 4000);
        CHECK(s->property("sidebarWidth").toInt() == 600);
        CHECK(s->set("sidebarWidth", 3) && s->property("sidebarWidth").toInt() == 140);
    }

    if (failures) std::printf("%d failure(s)\n", failures);
    else std::printf("fx dispatch: ok\n");
    return failures ? 1 : 0;
}
