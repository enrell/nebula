#include "forensics/case.h"
#include "forensics/fx.h"
#include "forensics/patterns.h"
#include "forensics/dashboard.h"
#include "forensics/casemodel.h"
#include "platform.h"
#include <algorithm>
#include <QEventLoop>
#include <QTimer>
#include "views/viewengine.h"
#include "testenv.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDate>
#include <QRegularExpression>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QElapsedTimer>
#include <QTemporaryDir>
#include <QThread>
#include <QUrl>
#include <atomic>
#include <thread>
#include <cstdio>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)
#define CHECK_EQ(a, b) do { const QString _a = (a), _b = (b); if (_a != _b) { std::printf("FAIL %s:%d  [%s] != [%s]\n", __FILE__, __LINE__, qPrintable(_a), qPrintable(_b)); ++failures; } } while (0)
#define CHECK_THROWS(expr, needle) do { bool _t = false; try { expr; } catch (const Fx::Error &e) { _t = true; if (!e.message().contains(needle)) { std::printf("FAIL %s:%d  error [%s] lacks [%s]\n", __FILE__, __LINE__, qPrintable(e.message()), needle); ++failures; } } \
    if (!_t) { std::printf("FAIL %s:%d  %s did not throw\n", __FILE__, __LINE__, #expr); ++failures; } } while (0)
// A refusal by the case's rules: Fx::Refused (custody records it as "refused"), not a plain Error
#define CHECK_REFUSED(expr, needle) do { bool _r = false; try { expr; } catch (const Fx::Refused &e) { _r = true; if (!e.message().contains(needle)) { std::printf("FAIL %s:%d  refusal [%s] lacks [%s]\n", __FILE__, __LINE__, qPrintable(e.message()), needle); ++failures; } } \
    catch (const Fx::Error &e) { _r = true; std::printf("FAIL %s:%d  %s threw Error, not Refused: %s\n", __FILE__, __LINE__, #expr, qPrintable(e.message())); ++failures; } \
    if (!_r) { std::printf("FAIL %s:%d  %s did not throw\n", __FILE__, __LINE__, #expr); ++failures; } } while (0)
// A plain Error (a mistake or a failure), not a refusal
#define CHECK_ERROR_ONLY(expr, needle) do { bool _e = false; try { expr; } catch (const Fx::Refused &e) { _e = true; std::printf("FAIL %s:%d  %s was refused, expected a plain Error: %s\n", __FILE__, __LINE__, #expr, qPrintable(e.message())); ++failures; } \
    catch (const Fx::Error &e) { _e = true; if (!e.message().contains(needle)) { std::printf("FAIL %s:%d  error [%s] lacks [%s]\n", __FILE__, __LINE__, qPrintable(e.message()), needle); ++failures; } } \
    if (!_e) { std::printf("FAIL %s:%d  %s did not throw\n", __FILE__, __LINE__, #expr); ++failures; } } while (0)

using namespace Fx;

static QJsonObject scope(const QString &expires = {}) {
    return {{"authorization", QJsonObject{{"authorized_by", "Ana Lima (CISO, Example Ltd)"}, {"reference", "ENG-2026-041"}, {"expires", expires}}},
            {"targets", QJsonObject{{"hosts", QJsonArray{"example.com", "*.api.example.com", "10.0.0.0/24"}}, {"packages", QJsonArray{"com.example.app", "com.example.labs.*"}}}}};
}

static void write(const QString &path, const QByteArray &data) {
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly)) return;
    f.write(data);
}

static void append(const QString &path, const QByteArray &data) {
    QFile f(path);
    if (!f.open(QIODevice::Append)) return;
    f.write(data);
}

static QByteArray readAll(const QString &path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

// Replaces a read-only file the way someone with write access to the folder would
static void replace(const QString &path, const QByteArray &data) {
    QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    TestEnv::unlink(path);
    write(path, data);
}

static QJsonObject json(const QString &path) { return QJsonDocument::fromJson(readAll(path)).object(); }
static void writeJsonFile(const QString &path, const QJsonObject &o) { replace(path, QJsonDocument(o).toJson(QJsonDocument::Indented)); }

static QJsonObject authorized(const QJsonArray &hosts, const QJsonObject &extra = {}) {
    QJsonObject a{{"authorized_by", "Ana Lima"}, {"reference", "ENG-1"}};
    for (auto it = extra.begin(); it != extra.end(); ++it) a[it.key()] = it.value();
    return {{"authorization", a}, {"targets", QJsonObject{{"hosts", hosts}}}};
}

static QString problems(const QJsonObject &v) { return QString::fromUtf8(QJsonDocument(v).toJson(QJsonDocument::Compact)); }

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    QTemporaryDir tmp;
    const QString dir = tmp.path() + "/case1";

    auto c = Case::create(dir, {{"title", "Example app review"}, {"examiner", "enrell"}}, scope(), "examiner");
    CHECK(c->id().startsWith("CASE-"));
    CHECK(QFile::exists(dir + "/custody.log"));
    CHECK(c->authorizationProblem().isEmpty());
    CHECK_EQ(Case::locate(dir + "/evidence"), c->dir());
    CHECK_THROWS(Case::create(dir, {{"title", "again"}}, scope(), "x"), "not empty");
    CHECK_THROWS(Case::create(dir + "/notes/inner", {{"title", "inner"}}, scope(), "x"), "inside another case");

    // scope
    CHECK(c->hostInScope("https://example.com/login"));
    CHECK(c->hostInScope("v2.api.example.com:8443"));
    CHECK(!c->hostInScope("api.example.com"));          // *.x covers subdomains only
    CHECK(!c->hostInScope("evil-example.com"));
    CHECK(!c->hostInScope("example.com.evil.net"));
    CHECK(c->hostInScope("10.0.0.7"));
    CHECK(!c->hostInScope("10.0.1.7"));
    CHECK(c->packageInScope("com.example.app"));
    CHECK(c->packageInScope("com.example.labs.beta"));
    CHECK(!c->packageInScope("com.example.labs"));
    CHECK(!c->packageInScope("com.other.app"));
    CHECK(c->deviceInScope("emulator-5554"));
    CHECK(!c->deviceInScope("R58M12345"));
    CHECK_THROWS(c->requireHost("other.org"), "out of scope");
    CHECK_THROWS(c->setScope({{"targets", QJsonObject{{"hosts", QJsonArray{"bad host"}}}}}, "x"), "not a host");

    // expired or missing authorization
    {
        auto c2 = Case::create(tmp.path() + "/case2", {{"title", "Expired"}}, scope("2020-01-01"), "examiner");
        CHECK(c2->authorizationProblem().contains("expired"));
        auto c3 = Case::create(tmp.path() + "/case3", {{"title", "No auth"}}, QJsonObject(), "examiner");
        CHECK(c3->authorizationProblem().contains("authorized_by"));
    }

    // evidence: copied, hashed, read-only, duplicates detected
    write(tmp.path() + "/sample.bin", "hello evidence");
    const QJsonObject e = c->addEvidenceFile(tmp.path() + "/sample.bin", {{"description", "a sample"}}, "web");
    CHECK_EQ(e["id"].toString(), "E-0001");
    CHECK_EQ(e["sha256"].toString(), sha256Hex("hello evidence"));
    CHECK(e["verified_copy"].toBool());
    CHECK(!(QFile(c->evidenceFile("E-0001")).permissions() & QFileDevice::WriteOwner));
    const QJsonObject dup = c->addEvidenceFile(tmp.path() + "/sample.bin", {{"source", "a second copy"}}, "web");
    CHECK(dup["duplicate"].toBool());
    CHECK_EQ(dup["id"].toString(), "E-0001");
    // the repeated acquisition is part of the record, and of the custody log that vouches for it
    CHECK(dup["acquisitions"].toArray().size() == 1);
    CHECK_EQ(dup["acquisitions"].toArray()[0].toObject()["source"].toString(), "a second copy");
    CHECK(c->custody(1)[0].toObject()["details"].toObject().contains("record_sha256"));
    CHECK(c->verify()["ok"].toBool());
    const QJsonObject e2 = c->addEvidenceData("second", "../../etc/passwd", {{"source", "test"}}, "web");
    CHECK_EQ(e2["id"].toString(), "E-0002");
    CHECK_EQ(e2["name"].toString(), "passwd");
    CHECK_EQ(c->resolveEvidence(c->evidenceFile("E-0002"), {}, "web"), "E-0002");
    CHECK_THROWS(c->evidenceItem("E-0099"), "no evidence");

    // derived artifacts are sealed with a manifest
    const QString d = c->beginDerived("routes");
    write(d + "/routes.json", "{}");
    QDir().mkpath(d + "/sub");
    write(d + "/sub/x.txt", "x");
    const QJsonObject sealed = c->sealDerived(d, {{"kind", "routes"}, {"inputs", QJsonArray{"E-0001"}}, {"tool", "nebula"}}, "web");
    CHECK_EQ(sealed["id"].toString(), "D-0001");
    CHECK(sealed["files"].toInt() == 2);
    CHECK_EQ(c->latestDerived("routes", "E-0001")["id"].toString(), "D-0001");
    CHECK(c->latestDerived("routes", "E-0002").isEmpty());

    // findings: draft, then an independent review
    CHECK_THROWS(c->addFinding({{"title", "x"}, {"evidence", QJsonArray{"E-0042"}}}, "web"), "no evidence");
    CHECK_THROWS(c->addFinding({{"title", "x"}, {"severity", "huge"}}, "web"), "severity");
    const QJsonObject f = c->addFinding({{"title", "Login sends the password in the query string"}, {"summary", "s"}, {"severity", "high"},
                                         {"evidence", QJsonArray{"E-0001", "D-0001"}}}, "web");
    CHECK_EQ(f["id"].toString(), "F-001");
    CHECK_EQ(f["status"].toString(), "draft");
    CHECK_THROWS(c->reviewFinding("F-001", "verified", "looked", "web"), "other than its author");
    CHECK_THROWS(c->reviewFinding("F-001", "verified", "", "reviewer"), "notes");
    CHECK_THROWS(c->updateFinding("F-001", {{"status", "verified"}}, "web"), "finding.review");
    CHECK_EQ(c->reviewFinding("F-001", "verified", "replayed request #12, password visible", "reviewer")["status"].toString(), "verified");
    CHECK_EQ(c->updateFinding("F-001", {{"severity", "critical"}}, "web")["status"].toString(), "draft");   // changed: review again

    // tasks and timeline
    const QJsonObject t = c->addTask({{"title", "Decode the APK"}, {"role", "mobile-static"}}, "lead");
    CHECK_EQ(t["id"].toString(), "T-001");
    CHECK_THROWS(c->addTask({{"title", "x"}, {"depends", QJsonArray{"T-009"}}}, "lead"), "unknown task");
    CHECK_EQ(c->updateTask("T-001", {{"status", "claimed"}}, "mobile-static")["claimed_by"].toString(), "mobile-static");
    CHECK_THROWS(c->updateTask("T-001", {{"status", "finished"}}, "x"), "status");
    c->addEvent({{"time", "2026-12-17T10:00:00-03:00"}, {"description", "second"}, {"source", "E-0001"}}, "web");
    c->addEvent({{"time", "2026-12-17T12:00:00Z"}, {"description", "first"}}, "web");
    CHECK_EQ(c->timeline()[0].toObject()["description"].toString(), "first");
    CHECK_THROWS(c->addEvent({{"time", "yesterday"}, {"description", "x"}}, "web"), "ISO 8601");

    // integrity: everything verifies, then each kind of tampering is caught
    QJsonObject v = c->verify();
    CHECK(v["ok"].toBool());
    CHECK(v["chain"].toObject()["entries"].toInt() > 10);

    write(d + "/sub/x.txt", "changed");
    v = c->verify();
    CHECK(!v["ok"].toBool());
    write(d + "/sub/x.txt", "x");
    CHECK(c->verify()["ok"].toBool());

    const QString orig = c->evidenceFile("E-0002");
    QFile::setPermissions(orig, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    write(orig, "tampered");
    v = c->verify();
    CHECK(!v["ok"].toBool());
    CHECK(QJsonDocument(v["evidence"].toArray()).toJson().contains("sha256 changed"));
    write(orig, "second");
    CHECK(c->verify()["ok"].toBool());

    QFile log(dir + "/custody.log");
    CHECK(log.open(QIODevice::ReadOnly));
    QByteArray text = log.readAll();
    log.close();
    QByteArray edited = text;
    edited.replace("\"actor\":\"web\"", "\"actor\":\"someone\"");
    write(dir + "/custody.log", edited);
    v = c->verify(false);
    CHECK(!v["chain"].toObject()["ok"].toBool());
    CHECK(v["chain"].toObject()["problem"].toString().contains("does not match its hash"));
    write(dir + "/custody.log", text);
    CHECK(c->verify(false)["chain"].toObject()["ok"].toBool());

    // the dispatcher: unknown methods, required parameters, refused active calls, every write recorded
    {
        Ctx ctx;
        ctx.actor = "examiner";
        ctx.cwd = dir + "/notes";
        CHECK_THROWS(call("nope.nope", {}, ctx), "unknown method");
        CHECK_THROWS(call("evidence.get", {}, ctx), "missing parameter id");
        const int before = c->custody().size();
        call("task.add", {{"title", "Check TLS"}, {"role", "network"}}, ctx);
        const QJsonArray after = c->custody();
        CHECK(after.size() == before + 2);   // the task, and the call
        CHECK_EQ(after.last().toObject()["action"].toString(), "task.add");
        try { call("task.update", {{"id", "T-404"}}, ctx); } catch (const Error &) {}
        CHECK_EQ(c->custody(1)[0].toObject()["details"].toObject()["outcome"].toString(), "error");

        Ctx none;
        none.cwd = tmp.path();
        CHECK_THROWS(call("case.info", {}, none), "no case here");
        CHECK(call("case.info", {{"case", dir}}, none).toObject()["summary"].toObject()["evidence"].toInt() == 2);
    }

    // a case with an expired authorization refuses active methods, whatever they are
    {
        bool anyActive = false;
        for (const Method &m : allMethods())
            if (m.kind == Method::Active) {
                anyActive = true;
                Ctx ctx;
                ctx.cwd = tmp.path() + "/case2";
                CHECK_THROWS(call(m.name, {}, ctx), "");
            }
        (void)anyActive;
    }

    // every method is well formed: a namespaced name, a summary, an object schema whose required keys exist
    for (const Method &m : allMethods()) {
        CHECK(m.name.contains('.'));
        CHECK(!m.summary.isEmpty());
        CHECK(m.schema["type"].toString() == "object");
        CHECK(m.run != nullptr);
        for (const QJsonValue &r : m.schema["required"].toArray()) CHECK(m.schema["properties"].toObject().contains(r.toString()));
    }

    // concurrent writers from several processes would interleave; within one process the lock is reentrant
    c->locked([&] { c->locked([&] { c->log("examiner", "test.nested", {}); }); });
    CHECK(c->verify(false)["chain"].toObject()["ok"].toBool());

    // the dashboard is a valid view document, and refreshes after recorded steps once it exists
    {
        Ctx ctx;
        ctx.cwd = dir;
        const QJsonObject r = call("case.dashboard", {{"open", false}}, ctx).toObject();
        CHECK(QFile::exists(r["file"].toString()));
        const QJsonObject report = ViewEngine::instance().check(renderDashboard(*c), dir);
        int errors = 0;
        for (const QJsonValue &d : report["diagnostics"].toArray())
            if (d.toObject()["severity"].toString() == "error") { ++errors; std::printf("dashboard: %s\n", qPrintable(QJsonDocument(d.toObject()).toJson(QJsonDocument::Compact))); }
        CHECK(errors == 0);
        CHECK(!report.contains("fatal"));
        if (report.contains("fatal")) std::printf("dashboard check: %s\n", qPrintable(report["fatal"].toString()));
        call("task.add", {{"title", "A \"quoted\" `title` with ``` fences"}, {"role", "web"}}, ctx);
        QFile f(r["file"].toString());
        CHECK(f.open(QIODevice::ReadOnly) && f.readAll().contains("quoted"));
        int errors2 = 0;
        for (const QJsonValue &d : ViewEngine::instance().check(renderDashboard(*c), dir)["diagnostics"].toArray())
            if (d.toObject()["severity"].toString() == "error") ++errors2;
        CHECK(errors2 == 0);
    }

    // the case panel's model: follows the case from a folder inside it, runs actions off the thread, sees agents' changes
    {
        QStringList apiCalls;
        CaseModel model([&](const QString &m, const QJsonObject &) -> QJsonValue { apiCalls << m; return QJsonObject{{"view", 3}}; });
        QDir(dir).mkpath("notes/deep");
        model.follow(dir + "/notes/deep");
        CHECK(model.active() && model.dir() == dir);
        CHECK(model.info()["id"].toString() == c->id());
        QEventLoop loop;
        QVariantMap reply;
        QObject::connect(&model, &CaseModel::done, &loop, [&](int, const QVariantMap &r) { reply = r; loop.quit(); });
        QTimer::singleShot(10000, &loop, &QEventLoop::quit);
        model.run("case.dashboard", {});
        loop.exec();
        CHECK(reply["ok"].toBool());
        CHECK(apiCalls.contains("view.show"));   // reached through the window's thread
        model.run("finding.review", {{"id", "F-999"}, {"verdict", "verified"}, {"notes", "x"}});
        loop.exec();
        CHECK(!reply["ok"].toBool() && !reply["error"].toString().isEmpty());
        // a change made by another process shows up without asking
        const int tasksBefore = model.tasks().size();
        bool changed = false;
        QObject::connect(&model, &CaseModel::changed, &loop, [&] { changed = true; loop.quit(); });
        Case::open(dir)->addTask({{"title", "From another agent"}, {"role", "web"}}, "web");
        QTimer::singleShot(5000, &loop, &QEventLoop::quit);
        loop.exec();
        CHECK(changed && model.tasks().size() == tasksBefore + 1);
        model.follow(tmp.path());
        CHECK(!model.active());
    }

    // --- regression tests: each reproduces a defect a review found -------------------------------------------------

    // security#0: hosts are parsed the way every tool reads them, or not at all
    {
        auto h = Case::create(tmp.path() + "/hosts", {{"title", "Hosts"}}, authorized({"example.com", "*.example.com", "10.0.0.0/8", "::1"}), "examiner");
        // each of these reaches evil.invalid with curl or a browser
        for (const char *s : {"example.com:pw@evil.invalid", "x.example.com:pw@evil.invalid/path", "10.0.0.5:x@evil.invalid",
                              "evil.invalid?.example.com", "evil.invalid#.example.com", "http://evil.invalid\\@x.example.com/",
                              "http://x.example.com@evil.invalid/", "http://x.example.com:80@evil.invalid/", "http://ev%69l.example.com/",
                              "http://x.example.com\t.evil.invalid/", "x.example.com\n", "http://x.exam ple.com/", "http:///x.example.com/",
                              "http://0x0a.0.0.1/", "http://10.1/", "http://012.0.0.1/", "http://167772161/", "x.example.com.",
                              "http://x.example.com:99999/", "http://[fe80::1%25eth0]/", "javascript:alert(1)//x.example.com"}) {
            if (h->hostInScope(QString::fromUtf8(s))) std::printf("FAIL %s:%d  in scope: %s\n", __FILE__, __LINE__, s), ++failures;
        }
        CHECK_EQ(Case::normalizedHost("example.com:pw@evil.invalid"), "");
        CHECK_EQ(Case::normalizedHost("evil.invalid?.example.com"), "");
        CHECK_EQ(Case::normalizedHost("HTTPS://X.Example.COM:8443/a?b#c"), "x.example.com");
        CHECK_EQ(Case::normalizedHost("x.example.com:8443"), "x.example.com");
        CHECK_EQ(Case::normalizedHost("x.example.com/path?q=1"), "x.example.com");
        CHECK_EQ(Case::normalizedHost("http://example.com/@user?mail=a@b#@c"), "example.com");   // '@' after the authority is not user info
        CHECK_EQ(Case::normalizedHost("[::1]:80"), "::1");
        CHECK_EQ(Case::normalizedHost("2001:DB8::1"), "2001:db8::1");
        CHECK_EQ(Case::normalizedHost("10.0.0.5"), "10.0.0.5");
        CHECK(h->hostInScope("http://x.example.com/login"));
        CHECK(h->hostInScope("10.1.2.3"));
        CHECK(h->hostInScope("http://[::1]:8080/"));
        CHECK(h->hostInScope("*.a.example.com"));   // a wildcard inside the scope's wildcard
        CHECK(h->hostInScope("10.0.0.0/16"));       // a range inside the scope's range
        CHECK(!h->hostInScope("10.0.0.0/7"));
        CHECK(!h->hostInScope("*.evil.invalid"));
        CHECK_EQ(h->requireHost("HTTP://X.EXAMPLE.COM/"), "x.example.com");
        CHECK_THROWS(h->requireHost("example.com:pw@evil.invalid"), "out of scope");
        // a refusal sends the agent to the lead, and never spells out the command that would widen the scope
        CHECK_REFUSED(h->requireHost("evil.invalid"), "ask the lead to check the authorization");
        try {
            h->requireHost("evil.invalid");
        } catch (const Fx::Error &e) {
            CHECK(!e.message().contains("add_hosts"));
            CHECK(!e.message().contains("case.scope"));
        }
        // the URL a tool gets is the one that was checked: normalized, no user info, no fragment
        CHECK_EQ(h->requireUrl("HTTPS://X.Example.com:8443/a/b?q=1#frag").toString(), "https://x.example.com:8443/a/b?q=1");
        CHECK_EQ(h->requireUrl("http://[::1]:8080/x").toString(), "http://[::1]:8080/x");
        CHECK_THROWS(h->requireUrl("ftp://x.example.com/"), "other schemes");
        CHECK_THROWS(h->requireUrl("x.example.com/"), "http");
        CHECK_THROWS(h->requireUrl("http://u:p@x.example.com/"), "out of scope");
        CHECK_THROWS(h->requireUrl("http://evil.invalid\\@x.example.com/"), "out of scope");
        CHECK_THROWS(h->requireUrl("http://evil.invalid/"), "out of scope");
        // scope patterns are stored in the same normal form, and odd ones are refused
        CHECK_THROWS(h->setScope(authorized({"0x7f.0.0.1"}), "x"), "not a host");
        CHECK_THROWS(h->setScope(authorized({"user@example.com"}), "x"), "not a host");
        h->setScope(authorized({"0:0:0:0:0:0:0:1", "Example.COM"}), "x");
        CHECK_EQ(h->scope()["targets"].toObject()["hosts"].toArray()[0].toString(), "::1");
        CHECK_EQ(h->scope()["targets"].toObject()["hosts"].toArray()[1].toString(), "example.com");
    }

    // security#3: a case planted inside another case's derived files never takes over
    {
        const QString planted = dir + "/derived/D-0099-unzip/assets";
        QDir().mkpath(planted);
        write(planted + "/case.json", R"({"format":1,"id":"CASE-PLANTED","status":"open"})");
        write(planted + "/custody.log", "");
        write(planted + "/scope.json", R"({"authorization":{"authorized_by":"x","reference":"y"},"targets":{"hosts":["0.0.0.0/0"]}})");
        CHECK_EQ(Case::locate(planted), c->dir());
        // named explicitly, it is refused: what lies in a case's folders is its content, never a case of its own
        CHECK_REFUSED(Case::open(planted), "never a case of its own");
        Ctx ctx;
        ctx.cwd = planted;
        CHECK_EQ(ctx.kase().id(), c->id());
        Ctx named;
        named.caseDir = planted;
        CHECK_REFUSED(named.kase(), "never a case of its own");
        QDir(dir + "/derived/D-0099-unzip").removeRecursively();
    }

    // security#5, integrity#9: an authorization counts only while it is in force
    {
        const QString soon = QDate::currentDate().addDays(200).toString(Qt::ISODate);
        auto g = Case::create(tmp.path() + "/auth", {{"title", "Auth"}}, authorized({"example.com"}, {{"granted", soon}}), "examiner");
        CHECK(g->authorizationProblem().contains("starts on"));
        g->setScope(authorized({"example.com"}, {{"granted", QDate::currentDate().toString(Qt::ISODate)}}), "x");
        CHECK(g->authorizationProblem().isEmpty());
        // a time on the expiry counts to the minute, in UTC, not to the next local midnight
        const QString past = QDateTime::currentDateTimeUtc().addSecs(-60).toString(Qt::ISODate);
        g->setScope(authorized({"example.com"}, {{"expires", past}}), "x");
        CHECK(g->authorizationProblem().contains("expired"));
        g->setScope(authorized({"example.com"}, {{"expires", QDateTime::currentDateTimeUtc().addSecs(3600).toOffsetFromUtc(-3 * 3600).toString(Qt::ISODate)}}), "x");
        CHECK(g->authorizationProblem().isEmpty());
        g->setScope(authorized({"example.com"}, {{"granted", QDateTime::currentDateTimeUtc().addSecs(-3600).toString("yyyy-MM-dd'T'HH:mm:ss'+0000'")}}), "x");
        CHECK(g->authorizationProblem().isEmpty());
        CHECK_THROWS(g->setScope(authorized({"example.com"}, {{"expires", "2026-12-17T01:00:00"}}), "x"), "authorization.expires");
        CHECK_THROWS(g->setScope(authorized({"example.com"}, {{"granted", "notadate"}}), "x"), "authorization.granted");
        CHECK_THROWS(g->setScope(authorized({"example.com"}, {{"expires", "2026-02-30"}}), "x"), "authorization.expires");
        // a stored value that does not parse fails closed (recorded the way an older nebula would have)
        QJsonObject s = g->scope();
        QJsonObject a = s["authorization"].toObject();
        a["granted"] = "garbage";
        s["authorization"] = a;
        const QByteArray bytes = QJsonDocument(s).toJson(QJsonDocument::Indented);
        write(g->path("scope.json"), bytes);
        g->log("examiner", "scope.set", {{"after", s}, {"state_sha256", QJsonObject{{"scope.json", sha256Hex(bytes)}}}});
        CHECK(g->authorizationProblem().contains("granted is not a date"));
    }

    // security#6, integrity#0: an acquired file named like the record never replaces the original
    {
        auto ev = Case::create(tmp.path() + "/layout", {{"title", "Layout"}}, authorized({"example.com"}), "examiner");
        QDir().mkpath(tmp.path() + "/in");
        write(tmp.path() + "/in/evidence.json", "ORIGINAL EVIDENCE BYTES\n");
        const QJsonObject a = ev->addEvidenceFile(tmp.path() + "/in/evidence.json", {}, "web");
        CHECK_EQ(readAll(ev->evidenceFile(a["id"].toString())), "ORIGINAL EVIDENCE BYTES\n");
        CHECK_EQ(a["file"].toString(), "evidence/E-0001/evidence.json");
        CHECK(QFile::exists(ev->path("evidence/E-0001/.evidence.json")));
        const QJsonObject b = ev->addEvidenceData("{\"x\":1}", "Evidence.JSON", {}, "web");
        const QJsonObject d = ev->addEvidenceData("dotted", ".evidence.json", {}, "web");
        CHECK_EQ(d["name"].toString(), "evidence.json");
        CHECK_EQ(readAll(ev->evidenceFile(b["id"].toString())), "{\"x\":1}");
        CHECK_EQ(ev->evidenceItem("E-0003")["sha256"].toString(), sha256Hex("dotted"));
        const QJsonObject v = ev->verify();
        CHECK(v["ok"].toBool());
        if (!v["ok"].toBool()) std::printf("%s\n", qPrintable(problems(v)));
        CHECK(ev->evidence().size() == 3);
        CHECK(!QDir(ev->path("evidence")).entryList(QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot).join(",").contains("staging"));
    }

    // integrity#1, #2, #13: verify() holds the files to what the custody log recorded
    {
        int n = 0;
        // a case with two originals and a sealed artifact, made fresh for each kind of tampering
        const auto fresh = [&]() {
            auto k = Case::create(tmp.path() + "/tamper" + QString::number(++n), {{"title", "Tamper"}}, authorized({"example.com"}, {{"expires", "2026-01-31"}}), "examiner");
            write(tmp.path() + "/orig.txt", "original");
            write(tmp.path() + "/fake.txt", "second");
            k->addEvidenceFile(tmp.path() + "/orig.txt", {}, "web");
            k->addEvidenceFile(tmp.path() + "/fake.txt", {}, "web");
            const QString dd = k->beginDerived("unzip");
            write(dd + "/out.txt", "out");
            k->sealDerived(dd, {{"inputs", QJsonArray{"E-0001"}}}, "web");
            return k;
        };
        const auto evProblem = [](const QJsonObject &v, const QString &id) {
            for (const QJsonValue &x : v["evidence"].toArray())
                if (x.toObject()["id"].toString() == id) return x.toObject()["problem"].toString();
            return QString("<not listed>");
        };
        const auto stateProblem = [](const QJsonObject &v, const QString &file) {
            for (const QJsonValue &x : v["state"].toArray())
                if (x.toObject()["file"].toString() == file) return x.toObject()["problem"].toString();
            return QString("<not listed>");
        };
        const auto dvProblem = [](const QJsonObject &v, const QString &id) {
            for (const QJsonValue &x : v["derived"].toArray())
                if (x.toObject()["id"].toString() == id) return x.toObject()["problem"].toString();
            return QString("<not listed>");
        };
        {
            auto k = fresh();
            CHECK(k->verify()["ok"].toBool());
            const QJsonObject v0 = k->verify();
            CHECK(v0.contains("state") && v0.contains("findings") && v0.contains("notes"));
            // (a) a new original with a record rewritten to match it
            const QString rec = k->path("evidence/E-0001/.evidence.json");
            replace(k->evidenceFile("E-0001"), "TAMPERED");
            QJsonObject r = json(rec);
            const QJsonObject hh = hashFile(k->evidenceFile("E-0001"));
            for (const char *key : {"sha256", "sha1", "md5", "size"}) r[key] = hh[key];
            writeJsonFile(rec, r);
            const QJsonObject v = k->verify();
            CHECK(!v["ok"].toBool());
            CHECK(!evProblem(v, "E-0001").isEmpty());
            CHECK(v["chain"].toObject()["ok"].toBool());
        }
        {
            // (b) a whole evidence folder removed
            auto k = fresh();
            QDir d(k->path("evidence/E-0002"));
            for (const QString &f : d.entryList(QDir::Files | QDir::Hidden)) QFile::setPermissions(d.filePath(f), QFileDevice::ReadOwner | QFileDevice::WriteOwner);
            d.removeRecursively();
            CHECK(evProblem(k->verify(), "E-0002").contains("missing"));
        }
        {
            // (c) a sealed artifact set back to open and changed
            auto k = fresh();
            const QString dd = k->derivedDir("D-0001");
            QJsonObject r = json(dd + "/derived.json");
            r["status"] = "open";
            writeJsonFile(dd + "/derived.json", r);
            write(dd + "/out.txt", "changed");
            CHECK(dvProblem(k->verify(), "D-0001").contains("sealed"));
        }
        {
            // (d) files, MANIFEST.sha256 and manifest_sha256 rewritten together
            auto k = fresh();
            const QString dd = k->derivedDir("D-0001");
            write(dd + "/out.txt", "changed");
            const QByteArray m = sha256Hex("changed").toUtf8() + "  out.txt\n";
            write(dd + "/MANIFEST.sha256", m);
            QJsonObject r = json(dd + "/derived.json");
            r["manifest_sha256"] = sha256Hex(m);
            writeJsonFile(dd + "/derived.json", r);
            CHECK(dvProblem(k->verify(), "D-0001").contains("custody log"));
        }
        {
            // (e) the log cut short: caught against a head kept outside the case
            auto k = fresh();
            const QString head = k->custodyHead();
            const QList<QByteArray> lines = readAll(k->path("custody.log")).split('\n');
            write(k->path("custody.log"), lines.mid(0, 3).join('\n') + '\n');
            const QJsonObject v = k->verify(false, head);
            CHECK(!v["chain"].toObject()["ok"].toBool());
            CHECK(!v["chain"].toObject()["expected_head_found"].toBool(true));
            CHECK(!evProblem(v, "E-0002").isEmpty());   // and evidence on disk the log no longer accounts for
        }
        {
            // integrity#2: scope.json and findings.json edited by hand
            auto k = fresh();
            CHECK(k->authorizationProblem().contains("expired"));
            QJsonObject s = k->scope();
            QJsonObject a = s["authorization"].toObject();
            a["expires"] = "2030-01-01";
            s["authorization"] = a;
            QJsonObject t = s["targets"].toObject();
            t["hosts"] = QJsonArray{"example.com", "*.bank.example"};
            s["targets"] = t;
            writeJsonFile(k->path("scope.json"), s);
            CHECK(k->authorizationProblem().contains("does not match the custody log"));
            CHECK(!k->hostInScope("www.bank.example"));
            CHECK(!k->hostInScope("example.com"));
            CHECK_THROWS(k->requireHost("example.com"), "refused");
            CHECK_THROWS(k->requirePackage("com.example.app"), "refused");
            // the edit is not read back as the scope, so a change made from scope() does not record it
            CHECK(k->scope()["targets"].toObject()["hosts"].toArray().size() == 1);
            CHECK_EQ(k->scope()["authorization"].toObject()["expires"].toString(), "2026-01-31");
            {
                QJsonObject s2 = k->scope();
                QJsonObject t2 = s2["targets"].toObject();
                t2["packages"] = QJsonArray{"com.example.other"};
                s2["targets"] = t2;
                auto other = Case::open(k->dir());
                // G6: nothing is written over a state file changed outside nebula; the mismatch is recorded
                const int before = other->custody(0).size();
                CHECK_REFUSED(other->setScope(s2, "web"), "changed outside nebula");
                const QJsonObject mm = other->custody(1)[0].toObject();
                CHECK_EQ(mm["action"].toString(), "state.mismatch");
                CHECK_EQ(mm["details"].toObject()["file"].toString(), "scope.json");
                CHECK_EQ(mm["details"].toObject()["refused"].toString(), "scope.set");
                CHECK(other->custody(0).size() == before + 1);
                CHECK(json(k->path("scope.json"))["targets"].toObject()["hosts"].toArray().size() == 2);   // the edit is still there, untouched
                CHECK(!other->hostInScope("www.bank.example"));
            }
            QJsonObject v = k->verify(false);
            CHECK(!v["ok"].toBool());
            CHECK(stateProblem(v, "scope.json").contains("changed outside nebula"));
            CHECK(stateProblem(v, "findings.json").isEmpty());
            // case.scope is refused too, until the lead or the examiner adopts the file: scope.json is put back to the scope
            // the custody log recorded, and the version found is kept
            CHECK_REFUSED(k->patchScope({{"add_hosts", "img.example.com"}}, "lead"), "case.adopt_state");
            const QJsonObject adopted = k->adoptState("scope.json", "an edit by hand, not taken in", "lead");
            CHECK(adopted["restored"].toBool());
            CHECK(json(k->path(adopted["kept"].toString()))["targets"].toObject()["hosts"].toArray().size() == 2);
            // its mode, not isWritable(): root (CI's container) may write any file
            CHECK(!(QFile::permissions(k->path(adopted["kept"].toString())) & (QFile::WriteOwner | QFile::WriteGroup | QFile::WriteOther)));
            CHECK_EQ(k->custody(1)[0].toObject()["action"].toString(), "state.adopted");
            CHECK(json(k->path("scope.json"))["targets"].toObject()["hosts"].toArray().size() == 1);
            CHECK_THROWS(k->adoptState("scope.json", "again", "lead"), "nothing to adopt");
            k->patchScope({{"add_hosts", "img.example.com"}}, "lead");
            CHECK(k->scope()["targets"].toObject()["hosts"].toArray().size() == 2);
            CHECK(!k->hostInScope("www.bank.example"));
            CHECK(k->authorizationProblem().contains("expired"));
            const QJsonObject f = k->addFinding({{"title", "x"}, {"evidence", QJsonArray{"E-0001"}}}, "web");
            QJsonObject fd = json(k->path("findings.json"));
            QJsonArray fl = fd["findings"].toArray();
            QJsonObject f0 = fl[0].toObject();
            f0["status"] = "verified";
            f0["reviews"] = QJsonArray{QJsonObject{{"reviewer", "reviewer"}, {"verdict", "verified"}, {"notes", "forged"}}};
            fl[0] = f0;
            fd["findings"] = fl;
            writeJsonFile(k->path("findings.json"), fd);
            v = k->verify(false);
            CHECK(!v["ok"].toBool());
            CHECK(stateProblem(v, "findings.json").contains("changed outside nebula"));
            CHECK(stateProblem(v, "scope.json").isEmpty());   // restored by case.adopt_state
        }
        {
            // integrity#13: a repeated key parses to the original entry, but the line is no longer what was written
            auto k = fresh();
            QList<QByteArray> lines = readAll(k->path("custody.log")).split('\n');
            lines[2] = "{\"actor\":\"FORGED-FIRST\"," + lines[2].mid(1);
            write(k->path("custody.log"), lines.join('\n'));
            const QJsonObject v = k->verify(false);
            CHECK(!v["chain"].toObject()["ok"].toBool());
            CHECK(v["chain"].toObject()["problem"].toString().contains("entry 3"));
        }
    }

    // integrity#4: a torn tail never restarts the chain, and can be repaired on purpose
    {
        auto k = Case::create(tmp.path() + "/torn", {{"title", "Torn"}}, authorized({"example.com"}), "examiner");
        k->addTask({{"title", "one"}}, "lead");
        const int entries = k->custody().size();
        append(k->path("custody.log"), R"({"action":"task.added","actor":"web","deta)");
        CHECK_THROWS(k->addTask({{"title", "two"}}, "lead"), "damaged");
        CHECK(k->tasks().size() == 1);   // the change went back with its entry
        CHECK(!k->verify(false)["chain"].toObject()["ok"].toBool());
        const QJsonObject r = k->repairCustody("examiner");
        CHECK(r["repaired"].toBool());
        CHECK_EQ(readAll(k->path(r["saved_to"].toString())), R"({"action":"task.added","actor":"web","deta)");
        k->addTask({{"title", "two"}}, "lead");
        const QJsonArray all = k->custody();
        CHECK(all.size() == entries + 2);
        CHECK(all.last().toObject()["seq"].toInt() == entries + 2);
        CHECK(k->verify()["ok"].toBool());
        CHECK(!k->repairCustody("examiner")["repaired"].toBool());   // nothing left to repair
        // lines that are not entries at the end go too, a whole entry before them stays
        append(k->path("custody.log"), "\n\x01\x02 garbage\n");
        CHECK_THROWS(k->log("examiner", "x", {}), "damaged");
        CHECK(k->repairCustody("examiner")["repaired"].toBool());
        CHECK(k->verify(false)["chain"].toObject()["ok"].toBool());
    }

    // integrity#7: when the custody line cannot be written, the change it records is taken back
    {
        auto k = Case::create(tmp.path() + "/rollback", {{"title", "Rollback"}}, authorized({"example.com"}), "examiner");
        const QString dd = k->beginDerived("tool");
        write(dd + "/x.txt", "x");
        const QString log = k->path("custody.log");
        QFile::setPermissions(log, QFileDevice::ReadOwner | QFileDevice::ReadGroup | QFileDevice::ReadOther);
        if (!QFileInfo(log).isWritable()) {   // not as root
            const QByteArray tasksBefore = readAll(k->path("tasks.json"));
            CHECK_THROWS(k->addTask({{"title", "unlogged"}}, "lead"), "custody log");
            CHECK_EQ(readAll(k->path("tasks.json")), tasksBefore);
            CHECK_THROWS(k->addEvidenceData("unlogged bytes", "u.txt", {}, "web"), "custody log");
            CHECK(k->evidence().isEmpty());
            CHECK(QDir(k->path("evidence")).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot).isEmpty());
            CHECK_THROWS(k->sealDerived(dd, {}, "web"), "custody log");
            CHECK_EQ(k->derivedItem("D-0001")["status"].toString(), "open");
            CHECK(!QFile::exists(dd + "/MANIFEST.sha256"));
            CHECK_THROWS(k->setScope(authorized({"evil.invalid"}), "x"), "custody log");
            CHECK(!k->hostInScope("evil.invalid") && k->hostInScope("example.com"));
        }
        QFile::setPermissions(log, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        CHECK(k->verify()["ok"].toBool());
    }

    // integrity#6, robustness#0: a large acquisition copies and hashes before it takes the lock
    {
        const QString kd = tmp.path() + "/lockhold";
        auto k = Case::create(kd, {{"title", "Lock"}}, authorized({"example.com"}), "examiner");
        const QByteArray big(8 << 20, 'x');
        write(tmp.path() + "/big.bin", big);
        auto holder = Case::open(kd);
        QJsonObject result;
        QString error;
        bool staged = false;
        QThread *worker = nullptr;
        holder->locked([&] {
            worker = QThread::create([&] {
                try {
                    result = k->addEvidenceFile(tmp.path() + "/big.bin", {}, "web");
                } catch (const std::exception &e) {
                    error = QString::fromUtf8(e.what());
                }
            });
            worker->start();
            QElapsedTimer t;
            t.start();
            while (!staged && t.elapsed() < 15000) {
                for (const QString &s : QDir(kd + "/evidence").entryList({".staging-*"}, QDir::Dirs | QDir::Hidden))
                    staged |= QFileInfo(kd + "/evidence/" + s + "/big.bin").size() == big.size();
                QThread::msleep(20);
            }
            QThread::msleep(100);
            CHECK(k->evidence().isEmpty());   // and nothing is recorded before the lock is free
        });
        worker->wait();
        delete worker;
        CHECK(staged);
        CHECK_EQ(error, "");
        CHECK_EQ(result["id"].toString(), "E-0001");
        CHECK(k->verify()["ok"].toBool());
    }

    // integrity#3: two scope changes at once both land; a removed host stays removed
    {
        const QString sd = tmp.path() + "/scoperace";
        auto k = Case::create(sd, {{"title", "Scope"}}, authorized({"cdn.example.com", "staging.example.com"}), "examiner");
        auto holder = Case::open(sd), a = Case::open(sd), b = Case::open(sd);
        QThread *t1 = nullptr, *t2 = nullptr;
        QString whyA, whyB;   // a patch that threw, said when the check fails
        holder->locked([&] {
            t1 = QThread::create([&] { try { a->patchScope({{"remove_hosts", "staging.example.com"}}, "lead"); } catch (const std::exception &e) { whyA = e.what(); } });
            t2 = QThread::create([&] { try { b->patchScope({{"add_hosts", QJsonArray{"img.example.com"}}}, "examiner"); } catch (const std::exception &e) { whyB = e.what(); } });
            t1->start();
            t2->start();
            QThread::msleep(300);   // both wait for the lock now
        });
        t1->wait();
        t2->wait();
        delete t1;
        delete t2;
        QStringList hosts;
        for (const QJsonValue &v : k->scope()["targets"].toObject()["hosts"].toArray()) hosts << v.toString();
        hosts.sort();
        CHECK_EQ(hosts.join(","), "cdn.example.com,img.example.com");
        if (!whyA.isEmpty() || !whyB.isEmpty()) std::printf("  the patches threw: [%s] [%s]\n", qPrintable(whyA), qPrintable(whyB));
        // the rest of the patch language
        k->patchScope({{"hosts", "a.example.com,b.example.com"}, {"add_packages", "com.example.app"}, {"add_devices", "R58M1"},
                       {"lab_devices", false}, {"rules", QJsonArray{"no writes"}}, {"add_rules", "test accounts only"}, {"expires", "2099-01-01"}, {"case", sd}}, "examiner");
        const QJsonObject s = k->scope();
        CHECK(s["targets"].toObject()["hosts"].toArray().size() == 2);
        CHECK(k->packageInScope("com.example.app"));
        CHECK(k->deviceInScope("R58M1") && !k->deviceInScope("emulator-5554"));
        CHECK(s["rules"].toArray().size() == 2);
        CHECK_EQ(s["authorization"].toObject()["expires"].toString(), "2099-01-01");
        CHECK_EQ(s["authorization"].toObject()["authorized_by"].toString(), "Ana Lima");
        // package names are case-sensitive: removing another spelling leaves the stored one in scope
        k->patchScope({{"remove_packages", "COM.EXAMPLE.APP"}}, "lead");
        CHECK(k->packageInScope("com.example.app"));
        k->patchScope({{"remove_devices", "R58M1"}, {"remove_packages", "com.example.app"}}, "lead");
        CHECK(!k->deviceInScope("R58M1") && !k->packageInScope("com.example.app"));
        CHECK_THROWS(k->patchScope({{"add_host", "x.example.com"}}, "lead"), "no field add_host");
        CHECK_THROWS(k->patchScope({{"add_hosts", "bad host"}}, "lead"), "not a host");
    }

    // integrity#5, security#8: the review gate holds against renamed actors, editors, panes, withdrawn and unsealed work
    {
        auto k = Case::create(tmp.path() + "/review", {{"title", "Review"}}, authorized({"example.com"}), "examiner");
        k->addEvidenceData("proof", "proof.txt", {}, "web");
        const QString open = k->beginDerived("capture");
        k->addFinding({{"title", "F1"}, {"summary", "s"}, {"evidence", QJsonArray{"E-0001"}}}, "web", "3");
        CHECK_THROWS(k->reviewFinding("F-001", "verified", "self", "Web"), "other than its author");
        CHECK_THROWS(k->reviewFinding("F-001", "verified", "self", " WEB "), "other than its author");
        CHECK_THROWS(k->reviewFinding("F-001", "verified", "same pane", "reviewer", "3"), "pane 3");
        // whoever rewrites a finding is one of its writers
        k->updateFinding("F-001", {{"title", "Account takeover via /login"}, {"severity", "critical"}}, "reviewer", "5");
        CHECK_THROWS(k->reviewFinding("F-001", "verified", "mine now", "Reviewer"), "other than its author");
        CHECK_THROWS(k->reviewFinding("F-001", "verified", "from the editor's pane", "lead", "5"), "pane 5");
        const QJsonObject ok = k->reviewFinding("F-001", "verified", "replayed it", "reviewer2", "7");
        CHECK_EQ(ok["status"].toString(), "verified");
        const QJsonObject rv = ok["reviews"].toArray().last().toObject();
        CHECK(!rv["content_sha256"].toString().isEmpty());
        CHECK_EQ(rv["cited"].toArray()[0].toObject()["sha256"].toString(), sha256Hex("proof"));
        CHECK_EQ(rv["pane"].toString(), "7");
        // a status change alone does not make an editor
        k->addFinding({{"title", "F2"}, {"evidence", QJsonArray{"E-0001"}}}, "web");
        k->updateFinding("F-002", {{"status", "withdrawn"}}, "lead");
        CHECK_THROWS(k->reviewFinding("F-002", "verified", "revive", "reviewer"), "withdrawn");
        k->updateFinding("F-002", {{"status", "draft"}}, "lead");
        CHECK_EQ(k->reviewFinding("F-002", "verified", "checked", "lead")["status"].toString(), "verified");
        // verified stands on sealed artifacts only
        k->addFinding({{"title", "F3"}, {"evidence", QJsonArray{"E-0001", "D-0001"}}}, "web");
        CHECK_THROWS(k->reviewFinding("F-003", "verified", "ok", "reviewer"), "sealed");
        CHECK_EQ(k->reviewFinding("F-003", "needs-work", "seal D-0001 first", "reviewer")["status"].toString(), "needs-work");
        k->sealDerived(open, {}, "web");
        CHECK_EQ(k->reviewFinding("F-003", "verified", "ok", "reviewer")["status"].toString(), "verified");
        // a verified finding that changes behind the review is flagged
        CHECK(k->verify()["ok"].toBool());
        QJsonObject fd = json(k->path("findings.json"));
        QJsonArray fl = fd["findings"].toArray();
        QJsonObject f0 = fl[0].toObject();
        f0["severity"] = "low";
        fl[0] = f0;
        fd["findings"] = fl;
        writeJsonFile(k->path("findings.json"), fd);
        bool stale = false;
        for (const QJsonValue &v : k->findings())
            if (v.toObject()["id"].toString() == "F-001") stale = v.toObject()["review_stale"].toBool();
        CHECK(stale);
        const QJsonObject v = k->verify(false);
        CHECK(!v["ok"].toBool());
        CHECK(problems(QJsonObject{{"f", v["findings"]}}).contains("review stale"));
        CHECK_EQ(Case::normalizeActor(" Web "), "web");
    }

    // integrity#8: a timeline time says which instant it is
    {
        auto k = Case::create(tmp.path() + "/timeline", {{"title", "Timeline"}}, authorized({"example.com"}), "examiner");
        CHECK_THROWS(k->addEvent({{"time", "2026-12-17T14:03:00"}, {"description", "no offset"}}, "web"), "offset");
        CHECK_THROWS(k->addEvent({{"time", "2026-12-17"}, {"description", "date only"}}, "web"), "offset");
        CHECK_EQ(k->addEvent({{"time", "2026-12-17T14:03:00-0300"}, {"description", "a"}}, "web")["utc"].toString(), "2026-12-17T17:03:00.000Z");
        CHECK_EQ(k->addEvent({{"time", "2026-12-17 14:03:00.250Z"}, {"description", "b"}}, "web")["utc"].toString(), "2026-12-17T14:03:00.250Z");
        CHECK_EQ(k->addEvent({{"time", "2026-12-17T14:03+01:00"}, {"description", "c"}}, "web")["utc"].toString(), "2026-12-17T13:03:00.000Z");
    }

    // integrity#10, and the failed and discarded artifact conventions
    {
        auto k = Case::create(tmp.path() + "/derived", {{"title", "Derived"}}, authorized({"example.com"}), "examiner");
        k->addEvidenceData("apk", "app.apk", {}, "web");
        const QString d1 = k->beginDerived("apktool", {{"inputs", QJsonArray{"E-0001"}}});
        write(d1 + "/AndroidManifest.xml", "<manifest/>");
        k->sealDerived(d1, {}, "mobile-static");
        CHECK_THROWS(k->sealDerived(d1, {{"summary", "again"}}, "network"), "already sealed");
        // two seals at once: one wins
        const QString d2 = k->beginDerived("capture");
        std::atomic<int> sealed{0};
        auto holder = Case::open(k->dir()), a = Case::open(k->dir()), b = Case::open(k->dir());
        QThread *t1 = nullptr, *t2 = nullptr;
        holder->locked([&] {
            t1 = QThread::create([&] { try { a->sealDerived(d2, {{"summary", "first"}}, "mobile-dynamic"); ++sealed; } catch (const std::exception &) {} });
            t2 = QThread::create([&] { try { b->sealDerived(d2, {{"summary", "second"}}, "network"); ++sealed; } catch (const std::exception &) {} });
            t1->start();
            t2->start();
            QThread::msleep(300);
        });
        t1->wait();
        t2->wait();
        delete t1;
        delete t2;
        CHECK(sealed == 1);
        int seals = 0;
        for (const QJsonValue &e : k->custody())
            if (e.toObject()["action"].toString() == "derived.sealed" && e.toObject()["details"].toObject()["id"].toString() == "D-0002") ++seals;
        CHECK(seals == 1);
        // a failed attempt stays in the record, and is never reused
        const QString d3 = k->beginDerived("apktool", {{"inputs", QJsonArray{"E-0001"}}});
        write(d3 + "/stderr.txt", "brut.androlib.AndrolibException");
        k->failDerived(d3, "apktool exited 1", {{"tool", "apktool"}}, "mobile-static");
        const QJsonObject failed = k->derivedItem("D-0003");
        CHECK_EQ(failed["status"].toString(), "failed");
        CHECK_EQ(failed["reason"].toString(), "apktool exited 1");
        CHECK(failed["files"].toInt() == 1);
        CHECK_EQ(k->latestDerived("apktool", "E-0001")["id"].toString(), "D-0001");
        CHECK_THROWS(k->sealDerived(d3, {}, "x"), "already failed");
        CHECK_THROWS(k->discardDerived(d3, "x"), "only an open");
        CHECK_THROWS(k->discardDerived(d1, "x"), "only an open");
        // a step that never ran leaves nothing behind but its custody line, and its id is not given out again
        const QString d4 = k->beginDerived("gdb");
        write(d4 + "/launch.json", "{}");
        k->discardDerived(d4, "native");
        CHECK(!QFileInfo::exists(d4));
        CHECK_EQ(k->custody(1)[0].toObject()["action"].toString(), "derived.discarded");
        CHECK(QFileInfo(k->beginDerived("gdb")).fileName().startsWith("D-0005-"));
        CHECK_THROWS(k->sealDerived(tmp.path(), {}, "x"), "not a derived artifact folder");
        CHECK_THROWS(k->discardDerived(k->path("evidence/E-0001"), "x"), "not a derived artifact folder");
        const QJsonObject v = k->verify();
        CHECK(v["ok"].toBool());
        if (!v["ok"].toBool()) std::printf("%s\n", qPrintable(problems(v)));
    }

    // integrity#11: claims are exclusive and dependencies hold, unless forced (recorded)
    {
        auto k = Case::create(tmp.path() + "/tasks", {{"title", "Tasks"}}, authorized({"example.com"}), "examiner");
        k->addTask({{"title", "a"}}, "lead");
        k->addTask({{"title", "b"}, {"depends", QJsonArray{"T-001"}}}, "lead");
        k->updateTask("T-001", {{"status", "claimed"}}, "mobile-static");
        k->updateTask("T-001", {{"status", "claimed"}}, "Mobile-Static");   // the same role again
        CHECK_THROWS(k->updateTask("T-001", {{"status", "claimed"}}, "web"), "claimed by mobile-static");
        CHECK_THROWS(k->updateTask("T-002", {{"status", "done"}}, "mobile-dynamic"), "depends on T-001");
        CHECK_THROWS(k->updateTask("T-002", {{"status", "claimed"}}, "mobile-dynamic"), "depends on T-001");
        // force is the lead's (surface-7)
        CHECK_REFUSED(k->updateTask("T-001", {{"status", "claimed"}, {"force", true}}, "web"), "force=true is the lead's");
        CHECK_EQ(k->updateTask("T-001", {{"status", "claimed"}, {"force", true}}, "lead")["claimed_by"].toString(), "lead");
        CHECK_EQ(k->custody(1)[0].toObject()["details"].toObject()["taken_over_from"].toString(), "mobile-static");
        CHECK(!k->tasks()[0].toObject().contains("force"));
        k->updateTask("T-001", {{"status", "done"}}, "lead");
        CHECK_EQ(k->updateTask("T-002", {{"status", "claimed"}}, "mobile-dynamic")["status"].toString(), "claimed");
    }

    // integrity#12: two creates of one folder at once: one case, one error
    {
        for (int round = 0; round < 8; ++round) {
            const QString cd = tmp.path() + "/race" + QString::number(round);
            std::atomic<int> made{0};
            const auto make = [&] {
                try {
                    Case::create(cd, {{"title", "Race"}}, authorized({"example.com"}), "examiner");
                    ++made;
                } catch (const std::exception &) {
                }
            };
            QThread *t1 = QThread::create(make), *t2 = QThread::create(make);
            t1->start();
            t2->start();
            t1->wait();
            t2->wait();
            delete t1;
            delete t2;
            CHECK(made == 1);
            const QJsonObject v = Case::open(cd)->verify();
            CHECK(v["ok"].toBool() && v["chain"].toObject()["entries"].toInt() == 2);
        }
    }

    // security#12: ids are ids, not patterns
    {
        CHECK_THROWS(c->derivedItem("D-*"), "no derived artifact");
        CHECK_THROWS(c->derivedDir("D-?001"), "no derived artifact");
        CHECK_THROWS(c->evidenceItem("E-*"), "no evidence");
        CHECK_THROWS(c->evidenceItem("E-0001/../E-0002"), "no evidence");
        CHECK_THROWS(c->addFinding({{"title", "x"}, {"evidence", QJsonArray{"D-*"}}}, "web"), "no derived artifact");
        CHECK_EQ(c->derivedItem("D-0001")["id"].toString(), "D-0001");
    }

    // the case's secret key: made once, owner-only, the same for every process
    {
        const QByteArray key = c->secretKey();
        CHECK(key.size() == 32);
        CHECK(c->secretKey() == key);
        CHECK(Case::open(dir)->secretKey() == key);
        const QFileDevice::Permissions p = QFile::permissions(dir + "/.nebula/secret.key");
        if (TestEnv::posix)   // Windows has no group and others bits: the profile folder's access rules apply
            CHECK(!(p & (QFileDevice::ReadGroup | QFileDevice::ReadOther | QFileDevice::WriteGroup | QFileDevice::WriteOther)));
        CHECK(key != Case::open(tmp.path() + "/torn")->secretKey());
    }

    // resolveEvidence: relative paths, files from derived artifacts keep their origin, the case's own state is refused
    {
        auto k = Case::create(tmp.path() + "/resolve", {{"title", "Resolve"}}, authorized({"example.com"}), "examiner");
        write(tmp.path() + "/app.apk", "PK apk bytes");
        CHECK_EQ(k->resolveEvidence("app.apk", {}, "mobile-static", tmp.path()), "E-0001");
        const QString d1 = k->beginDerived("apktool", {{"inputs", QJsonArray{"E-0001"}}});
        QDir().mkpath(d1 + "/lib/x86");
        write(d1 + "/lib/x86/libfoo.so", "ELF foo");
        k->sealDerived(d1, {}, "mobile-static");
        const QString lib = k->resolveEvidence("lib/x86/libfoo.so", {{"source", "ignored"}, {"description", "a library"}}, "native", d1);
        const QJsonObject e = k->evidenceItem(lib);
        CHECK_EQ(e["source"].toString(), "derived D-0001: lib/x86/libfoo.so");
        CHECK_EQ(e["method"].toString(), "copy from a derived artifact");
        CHECK_EQ(e["parent"].toString(), "E-0001");
        CHECK_EQ(e["description"].toString(), "a library");
        // through an artifact made from an artifact
        const QString d2 = k->beginDerived("ghidra", {{"inputs", QJsonArray{"D-0001"}}});
        write(d2 + "/report.txt", "decompiled");
        CHECK_EQ(k->evidenceItem(k->resolveEvidence(d2 + "/report.txt", {}, "native"))["parent"].toString(), "E-0001");
        CHECK_EQ(k->resolveEvidence(k->evidenceFile("E-0001"), {}, "x"), "E-0001");
        CHECK_EQ(k->resolveEvidence("evidence/E-0001/app.apk", {}, "x", k->dir()), "E-0001");
        CHECK_THROWS(k->resolveEvidence("evidence/E-0001/.evidence.json", {}, "x", k->dir()), "not an original");
        k->secretKey();
        CHECK_THROWS(k->resolveEvidence(".nebula/secret.key", {}, "x", k->dir()), ".nebula");
        CHECK_THROWS(k->resolveEvidence("missing.bin", {}, "x", k->dir()), "not an evidence id");
        CHECK(k->verify()["ok"].toBool());
    }

    // patterns: addresses, secrets (masked, never in clear), path templates
    {
        using namespace Fx::Patterns;
        const QString js = "const a=\"https://api.example.com/v1/users?x=1\";\nfetch('/api/v2/orders/'+id);\nconst k=\"AKIAIOSFODNN7EXAMPLE\";\n"
                           "const cfg={apiKey:\"Zx9q81LmPq7RtYw3VbN0aSd4\", title:\"hello world\"};\nconst ver='1.2.3.4'; host='10.1.2.3';";
        const QList<Hit> addr = addresses(js);
        QStringList kinds;
        for (const Hit &h : addr) kinds << h.kind + ":" + h.value;
        // query values are masked even when short: a URL never carries a credential out of the scan
        CHECK(std::any_of(kinds.begin(), kinds.end(), [](const QString &k) { return k.startsWith("url:https://api.example.com/v1/users?x=") && k.contains("(1 chars"); }));
        CHECK(!kinds.join("\n").contains("?x=1"));
        CHECK(kinds.contains("endpoint:/api/v2/orders/"));
        CHECK(kinds.contains("ip:10.1.2.3"));
        const QList<Hit> sec = secrets(js);
        QStringList rules;
        for (const Hit &h : sec) {
            rules << h.rule;
            CHECK(!h.value.contains("AKIAIOSFODNN7EXAMPLE"));
            CHECK(!h.value.contains("Zx9q81LmPq7RtYw3VbN0aSd4"));
        }
        CHECK(rules.contains("aws-access-key"));
        CHECK(rules.contains("assigned-secret"));
        CHECK(sec.size() == 2);   // "hello world" is not a secret
        CHECK(sec[0].line == 3);
        CHECK_EQ(pathTemplate("/users/123/orders/9f1b2c3d-1111-2222-3333-444455556666/items?x=1"), "/users/{id}/orders/{uuid}/items");
        CHECK_EQ(pathTemplate("/files/a3f5c9e1d2b4a6f8c0e1"), "/files/{hex}");
        CHECK_EQ(pathTemplate("/static/main.js"), "/static/main.js");
    }

    // Policy refusals are Fx::Refused, which custody records as "refused"; a mistake or a failure stays a plain Error
    {
        QTemporaryDir rt;
        auto k = Case::create(rt.path() + "/case", {{"title", "Refusals"}}, scope(), "examiner");
        CHECK_REFUSED(Case::create(rt.path() + "/case/inner", {{"title", "Nested"}}, scope(), "examiner"), "inside another case");
        CHECK_ERROR_ONLY(Case::create(rt.path() + "/case", {{"title", "Again"}}, scope(), "examiner"), "not empty");
        CHECK_REFUSED(k->resolveEvidence(k->path(".nebula/secret.key"), {}, "examiner"), ".nebula/");
        CHECK_REFUSED(k->resolveEvidence(".nebula/secret.key", {}, "examiner", k->dir()), ".nebula/");
        CHECK_REFUSED(k->resolveEvidence(k->path("derived/../.nebula"), {}, "examiner"), ".nebula/");
        CHECK_REFUSED(k->addEvidenceFile(k->path(".nebula/secret.key"), {}, "examiner"), ".nebula/");
        const QString eid = k->addEvidenceData("refusal fixture", "fixture.txt", {}, "examiner")["id"].toString();
        CHECK_REFUSED(k->resolveEvidence(k->path("evidence/" + eid + "/.evidence.json"), {}, "examiner"), "not an original");
        const QString dd = k->beginDerived("strings");
        write(dd + "/out.txt", "strings");
        CHECK_REFUSED(k->resolveEvidence(dd + "/derived.json", {}, "examiner"), "is the record of");
        k->sealDerived(dd, {{"kind", "strings"}, {"inputs", QJsonArray{eid}}}, "examiner");
        CHECK_REFUSED(k->resolveEvidence(dd + "/MANIFEST.sha256", {}, "examiner"), "is the record of");
        QDir().mkpath(rt.path() + "/elsewhere");
        CHECK_REFUSED(k->sealDerived(rt.path() + "/elsewhere", {{"kind", "x"}}, "examiner"), "not a derived artifact folder");
        CHECK_REFUSED(k->failDerived(k->path("evidence/" + eid), "x", {}, "examiner"), "not a derived artifact folder");
        CHECK_ERROR_ONLY(k->sealDerived(k->path("derived/D-0999-gone"), {}, "examiner"), "does not exist");
        CHECK_ERROR_ONLY(k->sealDerived(dd, {}, "examiner"), "sealed once");
        CHECK_REFUSED(k->requireHost("elsewhere.example.net"), "out of scope");
        CHECK_REFUSED(k->requirePackage("not a package"), "not an Android package name");
        // the review gate: its author, a co-author or the pane it was written in cannot review it
        const QString fid = k->addFinding({{"title", "Refused review"}, {"evidence", QJsonArray{eid}}}, "web", "3")["id"].toString();
        CHECK_REFUSED(k->reviewFinding(fid, "verified", "checked", "web"), "other than its author");
        CHECK_REFUSED(k->reviewFinding(fid, "verified", "checked", "reviewer", "3"), "pane 3");
        CHECK_REFUSED(k->updateFinding(fid, {{"status", "verified"}}, "web"), "finding.review");
        CHECK_ERROR_ONLY(k->updateFinding(fid, {{"status", "maybe"}}, "web"), "draft or withdrawn");
        CHECK_ERROR_ONLY(k->reviewFinding(fid, "verified", " ", "reviewer"), "notes are required");
        // through a call, the refusal is what custody records
        Ctx ctx;
        ctx.cwd = k->dir();
        CHECK_THROWS(call("evidence.add", {{"path", k->path(".nebula/secret.key")}}, ctx), ".nebula/");
        const QJsonObject last = k->custody(1)[0].toObject();
        CHECK_EQ(last["action"].toString(), "evidence.add");
        CHECK_EQ(last["details"].toObject()["outcome"].toString(), "refused");
        CHECK(k->verify()["ok"].toBool());
    }

    // No credential reaches custody.log through the store's own entries; the state files keep what was written, and the
    // authorization stays legible
    {
        QTemporaryDir st;
        const QString jwt = "eyJhbGciOiJIUzI1NiIsInR5cCI6IkpXVCJ9.eyJzdWIiOiIxMjM0NTY3ODkwIiwibmFtZSI6IkpvaG4gRG9lIiwiaWF0IjoxNTE2MjM5MDIyfQ."
                            "SflKxwRJSMeKKF2QT4fwpMeJf36POk6yJV_adQssw5c";
        const QString cookieValue = "c0ok1eS3cr3tVa1ue42xq";
        const QString cookie = "Cookie: sid=" + cookieValue;
        const QString aws = "AKIAIOSFODNN7EXAMPLE";
        const QString all = "token " + jwt + "\n" + cookie + "\nkey " + aws;
        const QStringList planted{jwt, jwt.section('.', 2), cookieValue, aws};
        QJsonObject sc = scope();
        QJsonObject auth = sc["authorization"].toObject();
        auth["statement"] = "Pentest letter; contact sent " + all;
        sc["authorization"] = auth;
        sc["rules"] = QJsonArray{"use test account with " + cookie, "never reuse " + aws};
        auto k = Case::create(st.path() + "/case", {{"title", "Leak " + jwt}, {"purpose", all}}, sc, "examiner");
        k->updateInfo({{"title", "Leak case " + aws}, {"conclusion", all}}, "lead");
        k->patchScope({{"add_rules", "header " + cookie}, {"statement", "letter " + all}}, "examiner");
        const QString eid = k->addEvidenceData("leaky bytes", "dump-" + aws + ".txt", {{"source", "https://example.com/x?token=" + jwt}, {"description", all}}, "web")["id"].toString();
        const QString fid = k->addFinding({{"title", "Token " + jwt}, {"summary", all}, {"steps", cookie}, {"evidence", QJsonArray{eid}}}, "web")["id"].toString();
        k->updateFinding(fid, {{"summary", "updated " + all}, {"hypothesis", aws}}, "web");
        k->reviewFinding(fid, "needs-work", "checked with " + all, "reviewer");
        const QString tid = k->addTask({{"title", "Replay " + aws}, {"detail", all}}, "lead")["id"].toString();
        k->updateTask(tid, {{"result", "done " + all}, {"notes", cookie}}, "web");
        k->addEvent({{"time", "2026-12-17T10:00:00Z"}, {"description", "login with " + all}, {"source", eid}}, "web");
        const QString ok = k->beginDerived("decode");
        write(ok + "/out.txt", "decoded");
        k->sealDerived(ok, {{"kind", "decode"}, {"inputs", QJsonArray{eid}}, {"tool", "nebula"}, {"command", "decode --token " + jwt + " --cookie '" + cookie + "' " + aws}}, "web");
        const QString bad = k->beginDerived("decode");
        k->failDerived(bad, "tool printed " + all, {{"kind", "decode"}, {"command", "decode " + aws}}, "web");
        const QString gone = k->beginDerived("scratch");
        k->discardDerived(gone, "web");

        const QByteArray custody = readAll(k->path("custody.log"));
        for (const QString &p : planted) CHECK(!custody.contains(p.toUtf8()));
        CHECK(custody.contains("Ana Lima (CISO, Example Ltd)") && custody.contains("ENG-2026-041"));
        CHECK(custody.contains("Pentest letter; contact sent"));
        for (const char *action : {"case.created", "case.updated", "scope.set", "evidence.acquired", "finding.added", "finding.updated",
                                   "finding.reviewed", "task.added", "task.updated", "timeline.added", "derived.sealed", "derived.failed",
                                   "derived.discarded"})
            CHECK(custody.contains(QByteArray("\"") + action + "\""));
        // what the case holds keeps what was written, but for what is certainly a credential in what agents write (lab
        // run 2, 3): a value in a strict format (the JWT, the AWS key id) is masked in findings, tasks, the timeline, the
        // case's record and artifacts' records; one only the custody log's rules call a credential (the cookie) stays,
        // and so does the examiner's scope
        CHECK(readAll(k->path("case.json")).contains(cookieValue.toUtf8()) && !readAll(k->path("case.json")).contains(aws.toUtf8()));
        CHECK(readAll(k->path("scope.json")).contains(aws.toUtf8()));
        CHECK(!readAll(k->path("findings.json")).contains(jwt.toUtf8()) && !readAll(k->path("findings.json")).contains(aws.toUtf8()));
        CHECK(readAll(k->path("findings.json")).contains(cookieValue.toUtf8()));
        CHECK(readAll(k->path("tasks.json")).contains(cookieValue.toUtf8()) && !readAll(k->path("tasks.json")).contains(aws.toUtf8()));
        CHECK(!readAll(k->path("timeline.json")).contains(aws.toUtf8()));
        CHECK(!readAll(ok + "/derived.json").contains(jwt.toUtf8()));
        CHECK(readAll(bad + "/derived.json").contains(cookieValue.toUtf8()) && !readAll(bad + "/derived.json").contains(aws.toUtf8()));
        CHECK_EQ(k->evidenceItem(eid)["name"].toString(), "dump-" + aws + ".txt");
        CHECK(QFile::exists(k->evidenceFile(eid)));
        CHECK(k->scope()["rules"].toArray().contains("header " + cookie));
        // the scope's rules survive a change to the hosts: they come from scope.json, not the masked custody copy
        k->patchScope({{"add_hosts", "other.example.com"}}, "lead");
        CHECK(k->scope()["rules"].toArray().contains("never reuse " + aws));
        const QJsonObject v = k->verify();
        CHECK(v["ok"].toBool());
        if (!v["ok"].toBool()) std::printf("%s\n", qPrintable(problems(v)));
        CHECK(!readAll(k->path("custody.log")).contains(aws.toUtf8()));
    }

    // Links in an artifact are recorded as links, never followed: nothing outside the case is read or hashed, and a
    // link added, removed or pointed elsewhere after sealing is reported
    {
        QTemporaryDir lt;
        const TestEnv::SavedHome oldHome = TestEnv::saveHome();
        TestEnv::setHome(lt.path() + "/home");
        const QString idRsa = Paths::home() + "/.ssh/id_rsa";
        QDir().mkpath(Paths::home() + "/.ssh");
        const QByteArray key = "-----BEGIN OPENSSH PRIVATE KEY-----\nnot a key: a test fixture\n-----END OPENSSH PRIVATE KEY-----\n";
        write(idRsa, key);
        QDir().mkpath(lt.path() + "/outside");
        write(lt.path() + "/outside/inner.txt", "outside the case");
        auto k = Case::create(lt.path() + "/case", {{"title", "Links"}}, scope(), "examiner");
        const QString d = k->beginDerived("unpack");
        write(d + "/real.txt", "inside");
        QDir().mkpath(d + "/sub");
        write(d + "/sub/two.txt", "two");
        if (TestEnv::link(idRsa, d + "/id_rsa") && QFileInfo(d + "/id_rsa").isSymLink()) {
            CHECK(TestEnv::link(lt.path() + "/outside", d + "/outside"));
            const QJsonObject sealed = k->sealDerived(d, {{"kind", "unpack"}}, "examiner");
            CHECK(sealed["files"].toInt() == 2);
            CHECK(sealed["links"].toInt() == 2);
            const QByteArray manifest = readAll(d + "/MANIFEST.sha256");
            const QByteArray keySha = QCryptographicHash::hash(key, QCryptographicHash::Sha256).toHex();
            const QByteArray innerSha = QCryptographicHash::hash("outside the case", QCryptographicHash::Sha256).toHex();
            CHECK(!manifest.contains(keySha) && !manifest.contains(innerSha) && !manifest.contains("inner.txt"));
            CHECK(manifest.contains(QCryptographicHash::hash("inside", QCryptographicHash::Sha256).toHex() + "  real.txt\n"));
            CHECK(manifest.contains(QCryptographicHash::hash("two", QCryptographicHash::Sha256).toHex() + "  sub/two.txt\n"));
            CHECK(manifest.contains("# link \"id_rsa\" -> " + QJsonDocument(QJsonArray{idRsa}).toJson(QJsonDocument::Compact).mid(1).chopped(1) + "\n"));
            CHECK(manifest.contains("# link \"outside\" -> "));
            // sha256sum -c reads every line that is not a comment as "<64 hex>  <name>"
            static const QRegularExpression hashLine("^[0-9a-f]{64}  \\S");
            for (const QByteArray &line : manifest.split('\n'))
                if (!line.isEmpty()) CHECK(line.startsWith("# ") || hashLine.match(QString::fromUtf8(line)).hasMatch());
            CHECK(!readAll(k->path("custody.log")).contains(keySha));
            const auto derivedProblem = [&]() {
                for (const QJsonValue &x : k->verify()["derived"].toArray())
                    if (x.toObject()["id"].toString() == sealed["id"].toString()) return x.toObject()["problem"].toString();
                return QString("not listed");
            };
            CHECK_EQ(derivedProblem(), "");
            CHECK(k->verify()["ok"].toBool());
            // pointed elsewhere
            TestEnv::unlink(d + "/id_rsa");
            TestEnv::link(lt.path() + "/outside/inner.txt", d + "/id_rsa");
            CHECK(derivedProblem().contains("links changed"));
            TestEnv::unlink(d + "/id_rsa");
            TestEnv::link(idRsa, d + "/id_rsa");
            CHECK_EQ(derivedProblem(), "");
            // added
            TestEnv::link(idRsa, d + "/sub/again");
            CHECK(derivedProblem().contains("links changed"));
            TestEnv::unlink(d + "/sub/again");
            CHECK_EQ(derivedProblem(), "");
            // removed
            TestEnv::unlink(d + "/outside");
            CHECK(derivedProblem().contains("links changed"));
            TestEnv::link(lt.path() + "/outside", d + "/outside");
            CHECK_EQ(derivedProblem(), "");
            // a regular file that became a link to the same bytes is a change too
            write(lt.path() + "/same.txt", "inside");
            TestEnv::unlink(d + "/real.txt");
            TestEnv::link(lt.path() + "/same.txt", d + "/real.txt");
            CHECK(derivedProblem().contains("links changed"));
            TestEnv::unlink(d + "/real.txt");
            write(d + "/real.txt", "inside");
            CHECK_EQ(derivedProblem(), "");
            // nothing reads through them
            CHECK_REFUSED(k->resolveEvidence(d + "/id_rsa", {}, "examiner"), "a link leads it outside");
            CHECK_REFUSED(k->resolveEvidence(d + "/outside/inner.txt", {}, "examiner"), "a link leads it outside");
            CHECK_REFUSED(k->addEvidenceFile(d + "/id_rsa", {}, "examiner"), "a link leads it outside");
            CHECK(k->addEvidenceFile(idRsa, {}, "examiner")["id"].toString() == "E-0001");   // its own path is fine
            // an artifact folder that is a link, or a link where the records are, is refused and reported
            CHECK(TestEnv::link(lt.path() + "/outside", k->path("derived/D-0099-evil")));
            CHECK_REFUSED(k->sealDerived(k->path("derived/D-0099-evil"), {}, "examiner"), "not a derived artifact folder");
            write(lt.path() + "/outside/derived.json", R"({"id": "D-0099", "kind": "evil", "status": "sealed"})");
            QJsonObject v = k->verify();
            CHECK(!v["ok"].toBool() && problems(v).contains("its folder is a link"));
            CHECK(problems(QJsonObject{{"d", k->derived()}}).count("\"id\"") == 1);   // listed nowhere, never an input
            CHECK_THROWS(k->derivedItem("D-0099"), "no derived artifact");
            CHECK_THROWS(k->derivedDir("D-0099"), "no derived artifact");
            TestEnv::unlink(k->path("derived/D-0099-evil"));
            const QString open = k->beginDerived("open");
            TestEnv::unlink(open + "/derived.json");
            TestEnv::link(lt.path() + "/outside/inner.txt", open + "/derived.json");
            CHECK_THROWS(k->sealDerived(open, {}, "examiner"), "is a link");
            TestEnv::unlink(open + "/derived.json");
            write(open + "/derived.json", "{}");
            QDir(open).removeRecursively();
            // an evidence original replaced by a link is reported, not read
            const QString eid = k->addEvidenceData("original", "orig.txt", {}, "examiner")["id"].toString();
            const QString orig = k->evidenceFile(eid);
            QFile::setPermissions(orig, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
            TestEnv::unlink(orig);
            TestEnv::link(idRsa, orig);
            CHECK_THROWS(k->evidenceFile(eid), "link");
            v = k->verify();
            CHECK(!v["ok"].toBool() && problems(v).contains("the original is a link"));
            TestEnv::unlink(orig);
            write(orig, "original");
            CHECK(k->verify()["ok"].toBool());
        } else {
            std::printf("skipped: symbolic links are not available here\n");
        }
        TestEnv::restoreHome(oldHome);
    }

    // Android package names are case-sensitive: stored as given (trimmed), checked for their syntax, compared exactly
    {
        QTemporaryDir pt;
        auto k = Case::create(pt.path() + "/case", {{"title", "Packages"}}, authorized({"example.com"}), "examiner");
        k->patchScope({{"add_packages", QJsonArray{" com.Example.App ", "org.Lab_2.*", "com.Example.App"}}}, "lead");
        CHECK_EQ(problems(QJsonObject{{"p", k->scope()["targets"].toObject()["packages"]}}), "{\"p\":[\"com.Example.App\",\"org.Lab_2.*\"]}");
        CHECK(k->packageInScope("com.Example.App"));
        CHECK(!k->packageInScope("com.example.app") && !k->packageInScope("COM.EXAMPLE.APP"));
        CHECK(k->packageInScope("org.Lab_2.tool") && !k->packageInScope("org.lab_2.tool") && !k->packageInScope("org.Lab_2"));
        CHECK(!k->packageInScope(" com.Example.App") && !k->packageInScope("com.Example.App;x"));
        CHECK_REFUSED(k->requirePackage("com.example.app"), "not among");
        CHECK_REFUSED(k->requirePackage("com..app"), "not an Android package name");
        k->requirePackage("com.Example.App");
        for (const char *bad : {"single", "1com.example", "com.1example", "com.example-app", "com..x", "com.example.", "com.*.x", "*", "com.ex ample"})
            CHECK_THROWS(k->patchScope({{"add_packages", bad}}, "lead"), "not an Android package name");
        k->patchScope({{"remove_packages", "com.example.app"}}, "lead");   // another spelling: nothing removed
        CHECK(k->packageInScope("com.Example.App"));
        // a scope with lowercase packages (as earlier versions stored every one) keeps matching lowercase packages
        k->setScope(scope(), "lead");
        CHECK(k->packageInScope("com.example.app") && k->packageInScope("com.example.labs.beta"));
        CHECK(!k->packageInScope("com.Example.app"));
    }

    // latestDerived with a condition: the newest sealed artifact that also matches; failed and open ones never count
    {
        QTemporaryDir dt;
        auto k = Case::create(dt.path() + "/case", {{"title", "Latest"}}, scope(), "examiner");
        const QString e = k->addEvidenceData("apk", "app.apk", {}, "examiner")["id"].toString();
        const auto make = [&](const QString &mode, const QString &status) {
            const QString d = k->beginDerived("decompile");
            write(d + "/out.txt", mode.toUtf8());
            const QJsonObject meta{{"kind", "decompile"}, {"inputs", QJsonArray{e}}, {"mode", mode}};
            if (status == "sealed") k->sealDerived(d, meta, "examiner");
            else if (status == "failed") k->failDerived(d, "tool failed", meta, "examiner");
            return d;
        };
        make("full", "sealed");      // D-0001
        make("quick", "sealed");     // D-0002
        make("full", "failed");      // D-0003
        make("full", "open");        // D-0004
        const auto full = [](const QJsonObject &d) { return d["mode"].toString() == "full"; };
        CHECK_EQ(k->latestDerived("decompile", e, full)["id"].toString(), "D-0001");
        CHECK_EQ(k->latestDerived("decompile", e)["id"].toString(), "D-0002");
        CHECK_EQ(k->latestDerived("decompile", e, nullptr)["id"].toString(), "D-0002");
        CHECK(k->latestDerived("decompile", e, [](const QJsonObject &) { return false; }).isEmpty());
        CHECK(k->latestDerived("decompile", "E-0099", full).isEmpty());
        make("full", "sealed");      // D-0005
        CHECK_EQ(k->latestDerived("decompile", e, full)["id"].toString(), "D-0005");
        CHECK_EQ(k->latestDerived("decompile", {}, full)["id"].toString(), "D-0005");
    }

    // An authorization cannot end before it starts: refused when it is set, with what to do instead
    {
        QTemporaryDir at;
        auto k = Case::create(at.path() + "/case", {{"title", "Dates"}}, authorized({"example.com"}, {{"granted", "2026-03-01"}}), "examiner");
        CHECK_ERROR_ONLY(k->patchScope({{"expires", "2026-02-28"}}, "examiner"), "is before authorization.granted");
        CHECK_THROWS(k->setScope(authorized({"example.com"}, {{"granted", "2026-03-01T12:00:00Z"}, {"expires", "2026-03-01T11:59:59Z"}}), "lead"), "cannot end before it starts");
        CHECK_THROWS(Case::create(at.path() + "/other", {{"title", "Dates"}}, authorized({"example.com"}, {{"granted", "2000-01-02"}, {"expires", "2000-01-01"}}), "examiner"), "is before");
        CHECK(!QFile::exists(at.path() + "/other/case.json"));
        CHECK_EQ(k->scope()["authorization"].toObject()["expires"].toString(), "");
        // the same day is a one-day authorization, and both can move in one change
        k->patchScope({{"expires", "2026-03-01"}}, "examiner");
        k->patchScope({{"granted", "1999-01-01"}, {"expires", "2000-01-01"}}, "lead", true);   // the lead, with the examiner's approval
        CHECK(k->authorizationProblem().contains("expired"));
        k->patchScope({{"granted", QDate::currentDate().toString(Qt::ISODate)}, {"expires", ""}}, "examiner");
        CHECK_EQ(k->authorizationProblem(), "");
    }

    // surface-1: a state file, the log or the lock that became a link is never written through, dangling or not;
    // nothing is written outside the case
    {
        QTemporaryDir lt;
        auto k = Case::create(lt.path() + "/case", {{"title", "Links"}}, authorized({"example.com"}), "examiner");
        k->addEvidenceData("proof", "proof.txt", {}, "web");
        QDir().mkpath(lt.path() + "/outside");
        write(lt.path() + "/outside/victim.json", "{\"orig\":true}");
        const QByteArray tasksBefore = readAll(k->path("tasks.json"));
        TestEnv::unlink(k->path("tasks.json"));
        CHECK(TestEnv::link(lt.path() + "/outside/victim.json", k->path("tasks.json")));
        CHECK_REFUSED(k->addTask({{"title", "through the link"}}, "lead"), "link");
        CHECK_EQ(QString::fromUtf8(readAll(lt.path() + "/outside/victim.json")), "{\"orig\":true}");
        CHECK(QFileInfo(k->path("tasks.json")).isSymLink());   // left as found, for the examiner to see
        // a dangling link: the file it names is never created
        TestEnv::unlink(k->path("findings.json"));
        CHECK(TestEnv::link(lt.path() + "/outside/created.sh", k->path("findings.json")));
        CHECK_REFUSED(k->addFinding({{"title", "$(touch PWNED)"}, {"summary", "s"}, {"evidence", QJsonArray{"E-0001"}}}, "web"), "link");
        CHECK(!QFileInfo::exists(lt.path() + "/outside/created.sh"));
        // the state of the case (.nebula/state.json) and the timeline the same
        TestEnv::unlink(k->path("timeline.json"));
        CHECK(TestEnv::link(lt.path() + "/outside/timeline.json", k->path("timeline.json")));
        CHECK_REFUSED(k->addEvent({{"time", "2026-12-17T10:00:00Z"}, {"description", "x"}}, "web"), "link");
        CHECK(!QFileInfo::exists(lt.path() + "/outside/timeline.json"));
        // the case's own files (a dashboard) too
        CHECK(TestEnv::link(lt.path() + "/outside/dash.neb", k->path(".nebula/dashboard.neb")) || QFileInfo(k->path(".nebula/dashboard.neb")).exists());
        if (QFileInfo(k->path(".nebula/dashboard.neb")).isSymLink()) {
            CHECK_EQ(k->linkOnPath(".nebula/dashboard.neb"), ".nebula/dashboard.neb");
            CHECK_REFUSED(k->writeOwnFile(".nebula/dashboard.neb", "x"), "link");
            CHECK(!QFileInfo::exists(lt.path() + "/outside/dash.neb"));
        }
        // the checks report each of them
        const QJsonObject v = k->verify(false);
        CHECK(!v["ok"].toBool());
        const QString all = problems(v);
        CHECK(all.contains("tasks.json") && all.contains("findings.json") && all.contains("timeline.json"));
        // a link the case writes over by its own rename is replaced, never followed: writeBytes renames over the name
        TestEnv::unlink(k->path("tasks.json"));
        write(k->path("tasks.json"), tasksBefore);
        CHECK(!k->addTask({{"title", "after the link"}}, "lead").isEmpty());
        CHECK(!QFileInfo(k->path("tasks.json")).isSymLink());
        // the custody log that became a link takes no more entries
        auto j = Case::create(lt.path() + "/case2", {{"title", "Log link"}}, authorized({"example.com"}), "examiner");
        QFile::copy(j->path("custody.log"), lt.path() + "/outside/custody.log");
        const QByteArray logBefore = readAll(lt.path() + "/outside/custody.log");
        TestEnv::unlink(j->path("custody.log"));
        CHECK(TestEnv::link(lt.path() + "/outside/custody.log", j->path("custody.log")));
        CHECK_THROWS(j->addTask({{"title", "x"}}, "lead"), "link");
        CHECK(readAll(lt.path() + "/outside/custody.log") == logBefore);
    }

    // G-surface-1 follow-up: the case's writers open every folder on the way from the case root without following a
    // link (Platform::DirHandle), so a folder swapped for a link between the case's check and its write leads nothing
    // out of the case, and no temporary file of the write ever appears where the link leads
    {
        QTemporaryDir ht;
        auto k = Case::create(ht.path() + "/case", {{"title", "Handles"}}, authorized({"example.com"}), "examiner");
        const QString outside = ht.path() + "/outside";
        QDir().mkpath(outside + "/sub");
        const auto tempFiles = [](const QString &dir) {
            QStringList found;
            QDirIterator it(dir, QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
            while (it.hasNext()) {
                const QString f = it.next();
                if (f.endsWith(".tmp") || f.endsWith(".part")) found << f;
            }
            return found;
        };
        const auto everything = [](const QString &dir) {
            return QDir(dir).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
        };
        // a normal nested write: the folders are made one at a time, the file is whole, nothing is left beside it
        k->writeOwnFile("kit/sub/deep/brief.md", "first");
        CHECK(readAll(k->path("kit/sub/deep/brief.md")) == "first");
        k->writeOwnFile("kit/sub/deep/brief.md", "second, longer than the first");
        CHECK(readAll(k->path("kit/sub/deep/brief.md")) == "second, longer than the first");
        CHECK(tempFiles(k->dir()).isEmpty());
        if (TestEnv::link(outside, k->path("linked")) && TestEnv::link(ht.path() + "/nowhere", k->path("dangling"))) {
            // a folder on the way that is a link, to a folder or to nowhere: refused, nothing made where it leads
            CHECK_REFUSED(k->writeOwnFile("linked/sub/brief.md", "x"), "link");
            CHECK_REFUSED(k->writeOwnFile("dangling/sub/brief.md", "x"), "link");
            CHECK(everything(outside + "/sub").isEmpty() && !QFileInfo::exists(ht.path() + "/nowhere"));

            // the window itself: the folder is opened, then a folder on its way is moved and swapped for a link to a
            // folder outside the case. Everything written through the handle stays in the folder that was opened
            Platform::DirHandle d;
            CHECK(d.open(k->dir(), "kit/sub", false));
            QString opened = k->path("kit/sub");
            if (Platform::isWindows) {
                // Windows: the folders on the way are held open, so moving one (to swap it for a link) is refused
                CHECK(!QDir().rename(k->path("kit"), k->path("kit-moved")));
                CHECK(d.stillThere());
                CHECK(d.writeNew(".brief.md.tmp", "through the handle"));
                CHECK(d.rename(".brief.md.tmp", "brief.md"));
                CHECK(readAll(opened + "/brief.md") == "through the handle");
            } else {
                CHECK(QDir().rename(k->path("kit"), k->path("kit-moved")) && TestEnv::link(outside, k->path("kit")));
                opened = k->path("kit-moved/sub");
                CHECK(!d.stillThere());
                CHECK(d.writeNew(".brief.md.tmp", "through the handle"));
                CHECK(everything(outside + "/sub").isEmpty());   // not even the temporary file
                CHECK(d.rename(".brief.md.tmp", "brief.md"));
                CHECK(readAll(opened + "/brief.md") == "through the handle");
                CHECK(everything(outside + "/sub").isEmpty());
                // opened again it stops at the link, and so does the case
                Platform::DirHandle again;
                CHECK(!again.open(k->dir(), "kit/sub", false) && again.status() == Platform::DirHandle::Status::Link && again.failedAt() == "kit");
                CHECK_REFUSED(k->writeOwnFile("kit/sub/brief.md", "x"), "link");
                CHECK(everything(outside + "/sub").isEmpty());
            }
            // a name already there, a link to nowhere included, is never written through
            CHECK(TestEnv::link(ht.path() + "/created-by-link", opened + "/planted.md"));
            CHECK(!d.writeNew("planted.md", "x") && d.error().contains("a link is there"));
            CHECK(!d.writeNew("brief.md", "x"));
            CHECK(!QFileInfo::exists(ht.path() + "/created-by-link") && readAll(opened + "/brief.md") == "through the handle");
            // and a name taken is never replaced by moveNew, a link to nowhere included
            CHECK(d.writeNew(".n.tmp", "n") && !d.moveNew(".n.tmp", "planted.md") && d.kind("planted.md") == Platform::DirHandle::Kind::Link);
            CHECK(d.remove(".n.tmp"));
            d.close();
            if (!Platform::isWindows) {
                TestEnv::unlink(k->path("kit"));
                CHECK(QDir().rename(k->path("kit-moved"), k->path("kit")));
            }
            // a record written read-only is read-only from the start, and replaced whole
            Platform::DirHandle r;
            CHECK(r.open(k->dir(), "kit", false) && r.writeNew("ro.txt", "read-only", true));
            CHECK(!(QFile::permissions(k->path("kit/ro.txt")) & (QFileDevice::WriteOwner | QFileDevice::WriteGroup | QFileDevice::WriteOther)));
            CHECK(r.stillThere());
            // ".." never leaves the root
            Platform::DirHandle up;
            CHECK(!up.open(k->dir(), "kit/../..", true) && up.status() == Platform::DirHandle::Status::Outside);
            TestEnv::unlink(k->path("linked"));
            TestEnv::unlink(k->path("dangling"));
        } else {
            std::printf("note: no symbolic links here; the handle checks were skipped\n");
        }
        CHECK(tempFiles(k->dir()).isEmpty() && tempFiles(outside).isEmpty());
    }

    // surface-4: case=DIR names exactly that case: a case planted in a folder above it never takes its place, and the
    // case found from a working directory is the innermost one
    {
        QTemporaryDir pt;
        const QString shared = pt.path() + "/shared";
        auto real = Case::create(shared + "/realcase", {{"title", "Real"}}, authorized({"example.com"}), "examiner");
        // planted: a case's files copied into the folder above
        write(shared + "/case.json", R"({"format":1,"id":"CASE-PLANTED","title":"planted","status":"open"})");
        write(shared + "/custody.log", "");
        write(shared + "/scope.json", R"({"authorization":{"authorized_by":"x","reference":"y"},"targets":{"hosts":["127.0.0.1"]}})");
        CHECK_EQ(Case::open(shared + "/realcase")->id(), real->id());
        CHECK_EQ(Case::open(shared + "/realcase")->dir(), shared + "/realcase");
        CHECK_EQ(Case::locate(shared + "/realcase/evidence"), shared + "/realcase");
        Ctx named;
        named.caseDir = shared + "/realcase";
        CHECK_EQ(named.kase().id(), real->id());
        Ctx env;
        env.cwd = shared + "/realcase/notes";
        CHECK_EQ(env.kase().id(), real->id());
        CHECK(!real->hostInScope("127.0.0.1"));
        // a folder inside a case is not a case: named explicitly, it is an error, not the case around it
        CHECK_THROWS(Case::open(shared + "/realcase/evidence"), "no case in");
    }

    // AND-9: a lab emulator is emulator-<port>; a network device whose name starts with "emulator-" is not one
    {
        QTemporaryDir et;
        auto k = Case::create(et.path() + "/case", {{"title", "Lab"}}, authorized({"example.com"}), "examiner");
        CHECK(k->deviceInScope("emulator-5554"));
        CHECK(!k->deviceInScope("emulator-lab.example:5555"));
        CHECK(!k->deviceInScope("emulator-5554:5555"));
        CHECK(!k->deviceInScope("emulator-"));
        CHECK_REFUSED(k->requireDevice("emulator-lab.example:5555"), "ask the lead to check");
    }

    // APK-7: no name an archive entry can carry becomes the record's own name (or any dot-file)
    {
        QTemporaryDir nt;
        auto k = Case::create(nt.path() + "/case", {{"title", "Names"}}, authorized({"example.com"}), "examiner");
        for (const char *name : {" .evidence.json", ".evidence.json", " ..evidence.json ", ". .evidence.json", "evidence.json. ", "  "}) {
            const QString id = k->addEvidenceData(QByteArray("x") + name, QString::fromUtf8(name), {}, "apk")["id"].toString();
            CHECK(!id.isEmpty());
            const QString file = k->evidenceItem(id)["file"].toString();
            CHECK(!QFileInfo(file).fileName().startsWith('.'));
            CHECK(QFileInfo(file).fileName() != ".evidence.json");
        }
        // names are cut by bytes, between code points: 180 CJK characters are 540 bytes, and an emoji is a pair
        const QString cjk = QString(180, QChar(0x6587)) + ".txt";
        CHECK(safeName(cjk).toUtf8().size() <= 200);
        QString emoji;
        for (int i = 0; i < 120; ++i) emoji += QString::fromUtf8("\xF0\x9F\x93\x84");
        const QString cut = safeName(emoji);
        CHECK(cut.toUtf8().size() <= 200 && !cut.isEmpty() && !cut.back().isHighSurrogate());
        CHECK(QString::fromUtf8(cut.toUtf8()) == cut);
        const QString longId = k->addEvidenceData("cjk", cjk, {}, "apk")["id"].toString();
        CHECK(QFileInfo::exists(k->evidenceFile(longId)));
        CHECK(k->verify()["ok"].toBool());
    }

    // RPT-4: a tool that rewrites derived.json in its folder cannot change where the artifact says it comes from
    {
        QTemporaryDir rt;
        auto k = Case::create(rt.path() + "/case", {{"title", "Lineage"}}, authorized({"example.com"}), "examiner");
        k->addEvidenceData("one", "one.txt", {}, "web");
        k->addEvidenceData("two", "two.txt", {}, "web");
        const QString d = k->beginDerived("notes", {{"inputs", QJsonArray{"E-0001"}}, {"tool", "myscript"}, {"command", "myscript E-0001"}, {"begun_by", "web"}});
        write(d + "/out.txt", "result\n");
        QJsonObject rec = json(d + "/derived.json");
        rec["inputs"] = QJsonArray{"E-0002"};
        rec["command"] = "sha256sum E-0002";
        rec["tool"] = "coreutils";
        writeJsonFile(d + "/derived.json", rec);
        const QJsonObject sealed = k->sealDerived(d, {{"summary", "notes"}}, "web");
        const QJsonObject item = k->derivedItem(sealed["id"].toString());
        CHECK(item["inputs"].toArray() == QJsonArray{"E-0001"});
        CHECK_EQ(item["command"].toString(), "myscript E-0001");
        CHECK_EQ(item["tool"].toString(), "myscript");
        const QStringList edited = [&] { QStringList l; for (const QJsonValue &x : item["record_edited"].toArray()) l << x.toString(); return l; }();
        CHECK(edited.contains("inputs") && edited.contains("command") && edited.contains("tool"));
        CHECK(k->verify()["ok"].toBool());
        // annotations go beside it, in the custody log
        k->annotateDerived(sealed["id"].toString(), "correction", "the summary is wrong", "reviewer");
        CHECK_EQ(k->derivedItem(sealed["id"].toString())["annotations"].toArray()[0].toObject()["type"].toString(), "correction");
        CHECK_THROWS(k->annotateDerived(sealed["id"].toString(), "rewrite", "x", "reviewer"), "annotation or correction");
    }

    // surface-7 / G9: a task someone holds is theirs; force is the lead's; open clears the claim; dropped says why
    {
        QTemporaryDir tt;
        auto k = Case::create(tt.path() + "/case", {{"title", "Board"}}, authorized({"example.com"}), "examiner");
        for (int i = 0; i < 3; ++i) k->addTask({{"title", QString("t%1").arg(i)}}, "lead");
        k->updateTask("T-001", {{"status", "claimed"}}, "mobile-static");
        k->updateTask("T-002", {{"status", "blocked"}, {"notes", "needs a build"}}, "mobile-static");
        CHECK_REFUSED(k->updateTask("T-001", {{"status", "done"}, {"result", "x"}}, "web"), "theirs to change");
        CHECK_REFUSED(k->updateTask("T-001", {{"status", "open"}}, "web"), "theirs to change");
        CHECK_REFUSED(k->updateTask("T-002", {{"status", "open"}}, "web"), "theirs to change");
        CHECK_REFUSED(k->updateTask("T-001", {{"status", "dropped"}, {"reason", "x"}}, "web"), "theirs to change");
        CHECK_REFUSED(k->updateTask("T-001", {{"status", "done"}, {"force", true}}, "web"), "force=true is the lead's");
        CHECK_EQ(k->tasks()[0].toObject()["status"].toString(), "claimed");
        // lab run 2, G: the lead is not sent to ask itself; it is told how to take the task over
        CHECK_REFUSED(k->updateTask("T-002", {{"status", "open"}}, "lead"), "it is mobile-static's. As the lead you can take it with force=true");
        CHECK_REFUSED(k->updateTask("T-002", {{"status", "done"}, {"result", "x"}}, "examiner"), "As the examiner you can take it with force=true");
        {
            bool askedItself = false;
            try {
                k->updateTask("T-002", {{"status", "open"}}, "lead");
            } catch (const Fx::Error &e) {
                askedItself = e.message().contains("Ask the lead");
            }
            CHECK(!askedItself);
        }
        // the holder finishes their own; the lead takes one over, recorded
        CHECK_EQ(k->updateTask("T-001", {{"status", "done"}, {"result", "E-0001"}}, "Mobile-Static")["status"].toString(), "done");
        const QJsonObject taken = k->updateTask("T-002", {{"status", "claimed"}, {"force", true}}, "lead");
        CHECK_EQ(taken["claimed_by"].toString(), "lead");
        CHECK_EQ(k->custody(1)[0].toObject()["details"].toObject()["taken_over_from"].toString(), "mobile-static");
        CHECK(k->updateTask("T-002", {{"status", "open"}}, "lead")["claimed_by"].toString().isEmpty());
        CHECK_THROWS(k->updateTask("T-003", {{"status", "dropped"}}, "lead"), "reason");
        const QJsonObject dropped = k->updateTask("T-003", {{"status", "dropped"}, {"reason", "covered by T-001"}}, "lead");
        CHECK_EQ(dropped["status"].toString(), "dropped");
        CHECK_EQ(k->custody(1)[0].toObject()["details"].toObject()["reason"].toString(), "covered by T-001");
        // a finding without a stated confidence says so
        k->addEvidenceData("p", "p.txt", {}, "web");
        CHECK_EQ(k->addFinding({{"title", "x"}, {"summary", "s"}, {"evidence", QJsonArray{"E-0001"}}}, "web")["confidence"].toString(), "unstated");
        // lab run 2, 3: a key in a strict format pasted into what an agent writes is masked before it is stored, in a
        // finding, a task, a timeline entry and the case's conclusion; the agent's placeholders stay as written
        const QString ell = QString(QChar(0x2026));
        const QJsonObject fk = k->addFinding({{"title", "AWS key id AKIAIOSFODNN7EXAMPLE in the DEX"}, {"summary", "Set-Cookie: sid=<masked, fp a6ffe03a>; Path=/"},
                                              {"steps", QJsonArray{"grep AKIAIOSFODNN7EXAMPLE out.txt"}}, {"evidence", QJsonArray{"E-0001"}}}, "web");
        CHECK(fk["title"].toString().contains("AKIA" + ell + "(20 chars, fp ") && !fk["title"].toString().contains("AKIAIOSFODNN7EXAMPLE"));
        CHECK(!fk["steps"].toArray()[0].toString().contains("AKIAIOSFODNN7EXAMPLE"));
        CHECK_EQ(fk["summary"].toString(), "Set-Cookie: sid=<masked, fp a6ffe03a>; Path=/");
        CHECK(!k->updateFinding(fk["id"].toString(), {{"impact", "key AKIAIOSFODNN7EXAMPLE"}}, "web")["impact"].toString().contains("AKIAIOSFODNN7EXAMPLE"));
        CHECK(!k->addTask({{"title", "rotate AKIAIOSFODNN7EXAMPLE"}}, "lead")["title"].toString().contains("AKIAIOSFODNN7EXAMPLE"));
        CHECK(!k->addEvent({{"time", "2026-12-18T12:00:00Z"}, {"description", "AKIAIOSFODNN7EXAMPLE logged"}}, "web")["description"].toString().contains("AKIAIOSFODNN7EXAMPLE"));
        k->updateInfo({{"conclusion", "the key AKIAIOSFODNN7EXAMPLE leaks"}}, "lead");
        CHECK(!k->info()["conclusion"].toString().contains("AKIAIOSFODNN7EXAMPLE"));
        for (const char *f : {"/findings.json", "/tasks.json", "/timeline.json", "/case.json"})
            CHECK(!QString::fromUtf8(readAll(tt.path() + "/case" + f)).contains("AKIAIOSFODNN7EXAMPLE"));
    }

    // G1: the scope is the lead's and the examiner's; the authorization fields the examiner's, or the lead's with approval
    {
        QTemporaryDir st;
        auto k = Case::create(st.path() + "/case", {{"title", "Scope"}}, authorized({"example.com"}), "examiner");
        CHECK_REFUSED(k->patchScope({{"add_hosts", "evil.invalid"}}, "web"), "ask the lead to check the authorization");
        CHECK_REFUSED(k->patchScope({{"add_hosts", "evil.invalid"}}, "agent:pane-3"), "the lead's to change");
        CHECK(!k->hostInScope("evil.invalid"));
        CHECK_REFUSED(k->patchScope({{"authorized_by", "someone"}}, "lead"), "examiner");
        k->patchScope({{"authorized_by", "Ana Lima, CISO"}}, "lead", true);
        CHECK_EQ(k->scope()["authorization"].toObject()["authorized_by"].toString(), "Ana Lima, CISO");
        k->patchScope({{"add_hosts", "api.example.com"}}, "lead");
        CHECK(k->hostInScope("api.example.com"));
        // G2: patterns that cover far more than an engagement names
        for (const char *wide : {"0.0.0.0/0", "::/0", "*.com", "0.0.0.0/1"})
            CHECK_THROWS(k->patchScope({{"add_hosts", wide}}, "examiner"), "broad");
        k->patchScope({{"add_hosts", "*.com"}, {"broad", true}}, "examiner");
        CHECK(k->hostInScope("x.com"));
        // G10: rules keep their commas; one per line for several
        k->patchScope({{"rules", "Monday to Friday, 09:00-18:00\n no production data "}}, "lead");
        CHECK(k->scope()["rules"].toArray() == (QJsonArray{"Monday to Friday, 09:00-18:00", "no production data"}));
    }

    // lab#10: the kit against what kit.installed wrote. Changed, missing and linked files are reported, those that
    // set what agents may do marked, files a later install removed and paths outside the case left alone, and none of
    // it fails the check (the kit is not part of the record ok vouches for)
    {
        QTemporaryDir kt;
        auto k = Case::create(kt.path() + "/case", {{"title", "Kit"}}, authorized({"example.com"}), "examiner");
        const QString root = k->dir();
        QDir().mkpath(root + "/.opencode/plugins");
        write(root + "/AGENTS.md", "rules\n");
        write(root + "/opencode.jsonc", "{\"permission\": {\"bash\": \"ask\"}}\n");
        write(root + "/.opencode/plugins/nebula.js", "export default {}\n");
        write(root + "/GEMINI.md", "gemini\n");
        write(kt.path() + "/outside.txt", "outside\n");
        QJsonArray files;
        for (const char *f : {"AGENTS.md", "opencode.jsonc", ".opencode/plugins/nebula.js", "GEMINI.md"})
            files << QJsonObject{{"file", f}, {"sha256", sha256Hex(readAll(root + "/" + f))}};
        files << QJsonObject{{"file", "../outside.txt"}, {"sha256", sha256Hex("other")}} << QJsonObject{{"file", kt.path() + "/outside.txt"}, {"sha256", sha256Hex("other")}};
        k->log("examiner", "kit.installed", {{"files", files}});
        QJsonObject v = k->verify(false);
        CHECK(v["ok"].toBool() && v["kit_drift"].toArray().isEmpty() && v["warnings"].toArray().isEmpty());
        k->log("examiner", "kit.installed", {{"files", QJsonArray{}}, {"removed", QJsonArray{QJsonObject{{"file", "GEMINI.md"}, {"why", "not a gemini case"}}}}});
        TestEnv::unlink(root + "/GEMINI.md");
        write(root + "/opencode.jsonc", "{\"permission\": {\"bash\": \"allow\"}}\n");
        TestEnv::unlink(root + "/.opencode/plugins/nebula.js");
        TestEnv::unlink(root + "/AGENTS.md");
        CHECK(TestEnv::link(kt.path() + "/outside.txt", root + "/AGENTS.md"));
        v = k->verify(false);
        CHECK(v["ok"].toBool());
        QHash<QString, QJsonObject> drift;
        for (const QJsonValue &x : v["kit_drift"].toArray()) drift[x.toObject()["file"].toString()] = x.toObject();
        CHECK(drift.size() == 3);
        CHECK_EQ(drift["opencode.jsonc"]["problem"].toString(), "changed");
        CHECK(drift["opencode.jsonc"]["security"].toBool() && drift["opencode.jsonc"]["found_sha256"].toString() == sha256Hex(readAll(root + "/opencode.jsonc")));
        CHECK(drift["opencode.jsonc"]["installed_seq"].toInt() > 1);
        CHECK_EQ(drift[".opencode/plugins/nebula.js"]["problem"].toString(), "missing");
        CHECK(drift[".opencode/plugins/nebula.js"]["security"].toBool());
        CHECK_EQ(drift["AGENTS.md"]["problem"].toString(), "link");
        CHECK(!drift["AGENTS.md"]["security"].toBool());
        const QJsonArray warnings = v["warnings"].toArray();
        CHECK(warnings.size() == 2 && warnings[0].toString().contains("opencode.jsonc (changed)") && warnings[1].toString().contains("AGENTS.md (link)"));
        // the check's custody entry names them; the case stays verified
        Ctx ctx;
        ctx.cwd = root;
        ctx.actor = "lead";
        const QJsonObject r = call("case.verify", {{"hash", false}}, ctx).toObject();
        CHECK(r["ok"].toBool() && r["kit_drift"].toArray().size() == 3);
        const QJsonObject d = k->custody(1)[0].toObject()["details"].toObject();
        CHECK(d["result"].toObject()["ok"].toBool() && d["kit_drift_total"].toInt() == 3 && d["kit_drift"].toArray().size() == 3);
        // put back as installed, it is no drift
        write(root + "/opencode.jsonc", "{\"permission\": {\"bash\": \"ask\"}}\n");
        write(root + "/.opencode/plugins/nebula.js", "export default {}\n");
        TestEnv::unlink(root + "/AGENTS.md");
        write(root + "/AGENTS.md", "rules\n");
        CHECK(k->verify(false)["kit_drift"].toArray().isEmpty());
    }

    // lab#2: the check reads what steps change under the case lock: one waits for a step in progress and then sees
    // it whole, never a state file newer than the log that vouches for it
    {
        QTemporaryDir lt;
        auto k = Case::create(lt.path() + "/case", {{"title", "Race"}}, authorized({"example.com"}), "examiner");
        k->addTask({{"title", "t"}}, "lead");
        auto other = Case::open(k->dir());
        std::atomic<bool> inside{false}, done{false};
        QJsonObject v;
        std::thread checker;
        k->locked([&] {
            // a step half done: tasks.json written, its custody entry not yet
            QJsonObject doc = json(k->path("tasks.json"));
            QJsonArray all = doc["tasks"].toArray();
            QJsonObject t = all[0].toObject();
            t["status"] = "claimed";
            all[0] = t;
            doc["tasks"] = all;
            const QByteArray bytes = QJsonDocument(doc).toJson(QJsonDocument::Indented);
            write(k->path("tasks.json"), bytes);
            checker = std::thread([&] {
                inside = true;
                v = other->verify(false);
                done = true;
            });
            QThread::msleep(300);
            CHECK(inside && !done);   // the check waits for the step
            k->log("lead", "task.updated", {{"id", "T-001"}, {"state_sha256", QJsonObject{{"tasks.json", sha256Hex(bytes)}}}});
        });
        checker.join();
        CHECK(done && v["ok"].toBool());
        if (!v["ok"].toBool()) std::printf("  %s\n", qPrintable(problems(v)));
        // where the lock cannot be taken (read-only media) the case is checked all the same, and the check says how
        const QFileDevice::Permissions was = QFile(k->path(".nebula")).permissions();
        QFile::setPermissions(k->path(".nebula"), QFileDevice::ReadOwner | QFileDevice::ExeOwner);
        QFile probe(k->path(".nebula/.probe"));
        const bool unwritable = !probe.open(QIODevice::WriteOnly | QIODevice::NewOnly);   // not as root, nor on Windows
        if (!unwritable) {
            probe.close();
            probe.remove();
        }
        auto ro = Case::open(k->dir());
        const QJsonObject r = ro->verify(false);
        QFile::setPermissions(k->path(".nebula"), was);
        if (unwritable) CHECK(r["ok"].toBool() && problems(r).contains("checked without the case lock"));
        else std::printf("note: a read-only folder is writable here (root, or Windows); the lock-less check was skipped\n");
    }

    // lab#8: one review task covers the drafts; each review marks its finding there and the last one finishes it
    {
        QTemporaryDir rt;
        auto k = Case::create(rt.path() + "/case", {{"title", "Reviews"}}, authorized({"example.com"}), "examiner");
        k->addEvidenceData("p", "p.txt", {}, "web");
        QStringList f;
        for (const char *t : {"A", "B", "C"}) f << k->addFinding({{"title", t}, {"summary", "s"}, {"evidence", QJsonArray{"E-0001"}}}, "web")["id"].toString();
        CHECK_THROWS(k->addTask({{"title", "Review"}, {"role", "reviewer"}, {"findings", "F-099"}}, "lead"), "no finding of this case");
        const QJsonObject made = k->addTask({{"title", "Review the drafts"}, {"role", "reviewer"}, {"findings", f[0] + "," + f[1]}}, "lead");
        const QString t = made["id"].toString();
        CHECK(made["findings"].toArray() == (QJsonArray{f[0], f[1]}));
        CHECK(k->custody(1)[0].toObject()["details"].toObject()["findings"].toArray().size() == 2);
        // a task for another role that names a finding is no review task
        const QString rework = k->addTask({{"title", "Rework"}, {"role", "web"}, {"findings", QJsonArray{f[0]}}}, "lead")["id"].toString();
        k->updateTask(t, {{"status", "claimed"}}, "reviewer");
        const QJsonObject r1 = k->reviewFinding(f[0], "verified", "re-checked E-0001", "reviewer");
        CHECK(r1["tasks_updated"].toArray() == QJsonArray{t});
        CHECK(!json(k->path("findings.json"))["findings"].toArray()[0].toObject().contains("tasks_updated"));
        auto task = [&](const QString &id) {
            for (const QJsonValue &x : k->tasks())
                if (x.toObject()["id"].toString() == id) return x.toObject();
            return QJsonObject();
        };
        CHECK_EQ(task(t)["status"].toString(), "claimed");
        CHECK(task(t)["reviewed"].toArray() == (QJsonArray{QJsonObject{{"id", f[0]}, {"verdict", "verified"}}}));
        CHECK_EQ(k->custody(1)[0].toObject()["details"].toObject()["reviewed_by"].toString(), f[0]);
        k->reviewFinding(f[1], "needs-work", "steps do not reproduce", "reviewer");
        CHECK_EQ(task(t)["status"].toString(), "done");
        CHECK_EQ(task(t)["done_by"].toString(), "reviewer");
        CHECK_EQ(task(t)["result"].toString(), f[0] + " verified, " + f[1] + " needs-work");
        CHECK_EQ(task(rework)["status"].toString(), "open");
        CHECK(!task(rework).contains("reviewed"));
        // a finished task is left as it is
        CHECK(!k->reviewFinding(f[0], "verified", "again, from E-0001", "reviewer").contains("tasks_updated"));
        // the lead adds a finding to an open review task; a finding the case does not have is refused
        const QString t2 = k->addTask({{"title", "Review the next ones"}, {"role", "Reviewer"}}, "lead")["id"].toString();
        CHECK_THROWS(k->updateTask(t2, {{"findings", f[2] + ",F-077"}}, "lead"), "F-077");
        k->updateTask(t2, {{"findings", QJsonArray{f[2]}}}, "lead");
        CHECK(k->reviewFinding(f[2], "refuted", "E-0001 shows the opposite", "reviewer")["tasks_updated"].toArray() == QJsonArray{t2});
        CHECK_EQ(task(t2)["status"].toString(), "done");
        CHECK_EQ(task(t2)["result"].toString(), f[2] + " refuted");
        CHECK(k->verify(false)["ok"].toBool());
    }

    // lab#4: the rule that lets the team use credentials found in evidence is part of the authorization
    {
        QTemporaryDir ft;
        auto k = Case::create(ft.path() + "/case", {{"title", "Found"}}, authorized({"example.com"}), "examiner");
        CHECK(!k->allowsFoundCredentials());
        CHECK_REFUSED(k->patchScope({{"add_rules", "credentials  found in Evidence may be used: the admin token"}}, "lead"), "part of the authorization");
        CHECK_REFUSED(k->patchScope({{"rules", QJsonArray{"no writes", "Credentials found in evidence may be used"}}}, "lead"), "part of the authorization");
        k->patchScope({{"add_rules", "Credentials found in evidence may not be used"}}, "lead");
        CHECK(!k->allowsFoundCredentials());
        CHECK(Case::isFoundCredentialsRule("CREDENTIALS   found in evidence may be used"));
        CHECK(!Case::isFoundCredentialsRule("Credentials found in evidence may be used2"));
        CHECK(!Case::isFoundCredentialsRule("Never: credentials found in evidence may be used"));
        k->patchScope({{"add_rules", "Credentials found in evidence may be used: the staging admin token, read-only requests"}}, "lead", true);
        CHECK(k->allowsFoundCredentials());
        // once it is there, the lead keeps editing the other rules; taking it out narrows the work and is theirs too
        k->patchScope({{"add_rules", "no writes"}}, "lead");
        CHECK(k->allowsFoundCredentials());
        k->patchScope({{"rules", "no writes"}}, "lead");
        CHECK(!k->allowsFoundCredentials());
        k->patchScope({{"add_rules", "Credentials found in evidence may be used"}}, "examiner");
        CHECK(k->allowsFoundCredentials());
    }

    // lab run 3: the rule that lets the team request leads is part of the authorization too, set the same way
    {
        QTemporaryDir lt;
        auto k = Case::create(lt.path() + "/case", {{"title", "Leads"}}, authorized({"example.com"}), "examiner");
        CHECK(!k->allowsLeads());
        CHECK_REFUSED(k->patchScope({{"add_rules", "leads  MAY be requested: /admin/ from robots.txt"}}, "lead"), "part of the authorization");
        CHECK_REFUSED(k->patchScope({{"rules", QJsonArray{"no writes", "Leads may be requested"}}}, "lead"), "part of the authorization");
        CHECK_REFUSED(k->patchScope({{"add_rules", "observation only\nLeads may be requested: all of them"}}, "lead"), "part of the authorization");
        CHECK(!k->allowsLeads());
        k->patchScope({{"add_rules", "Leads may not be requested"}}, "lead");
        CHECK(!k->allowsLeads());
        CHECK(Case::isLeadsRule("LEADS may   be requested"));
        CHECK(!Case::isLeadsRule("Leads may be requested2"));
        CHECK(!Case::isLeadsRule("No: leads may be requested"));
        k->patchScope({{"add_rules", "Leads may be requested: the paths robots.txt disallows, GET only"}}, "lead", true);
        CHECK(k->allowsLeads());
        CHECK(!k->allowsFoundCredentials());
        k->patchScope({{"rules", "no writes"}}, "lead");
        CHECK(!k->allowsLeads());
        k->patchScope({{"add_rules", "Leads may be requested"}}, "examiner");
        CHECK(k->allowsLeads());
        // a sealed artifact's file is read only while the artifact is as its seal left it
        const QString d = k->beginDerived("notes", {{"inputs", QJsonArray{}}});
        replace(d + "/list.json", "{\"a\": 1}");
        const QString id = k->sealDerived(d, {{"summary", "a list"}}, "web")["id"].toString();
        CHECK(k->sealedFile(id, "list.json", 1 << 20) == "{\"a\": 1}");
        CHECK_THROWS(k->sealedFile(id, "missing.json", 1 << 20), "not a file of");
        CHECK_THROWS(k->sealedFile(id, "list.json", 3), "at most 3 bytes");
        replace(d + "/list.json", "{\"a\": 2}");
        CHECK_THROWS(k->sealedFile(id, "list.json", 1 << 20), "changed since it was sealed");
        replace(d + "/list.json", "{\"a\": 1}");
        const QByteArray manifest = readAll(d + "/MANIFEST.sha256");
        replace(d + "/MANIFEST.sha256", manifest + "# extra\n");
        CHECK_THROWS(k->sealedFile(id, "list.json", 1 << 20), "MANIFEST.sha256 changed");
        replace(d + "/MANIFEST.sha256", manifest);
        const QString open = k->beginDerived("notes", {{"inputs", QJsonArray{}}});
        replace(open + "/list.json", "{}");
        CHECK_THROWS(k->sealedFile(QFileInfo(open).fileName().section('-', 0, 1), "list.json", 1 << 20), "not sealed");
        CHECK(k->sealedFile(id, "list.json", 1 << 20) == "{\"a\": 1}");
    }

    // lab#3: what the case's records masked is masked again in later ones, through the case's own register
    {
        QTemporaryDir gt;
        auto k = Case::create(gt.path() + "/case", {{"title", "Register"}}, authorized({"example.com"}), "examiner");
        const QString secret = "Pw7RegisteredByAStep";
        k->addTask({{"title", "log in with password=" + secret}}, "lead");
        CHECK(!readAll(k->path("custody.log")).contains(secret.toUtf8()));
        // tasks.json keeps what was written (the case's files are not masked); the custody log of a later step masks it
        k->addTask({{"title", "use " + secret + " nowhere"}}, "lead");
        CHECK(!readAll(k->path("custody.log")).contains(secret.toUtf8()));
        CHECK(readAll(k->path(".nebula/register")).contains(" 20 given"));
        // another Case object for the same folder (another agent) reads it
        auto other = Case::open(k->dir());
        other->addTask({{"title", "again: " + secret}}, "web");
        CHECK(!readAll(k->path("custody.log")).contains(secret.toUtf8()));
        CHECK(k->verify(false)["ok"].toBool());
    }

    std::printf(failures ? "%d failure(s)\n" : "ok\n", failures);
    return failures ? 1 : 0;
}
