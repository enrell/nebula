#include "forensics/case.h"
#include "forensics/fx.h"
#include "forensics/patterns.h"
#include "forensics/web.h"
#include "paths.h"
#include "testenv.h"
#include <QCoreApplication>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QThread>
#include <cstdio>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)
#define CHECK_EQ(a, b) do { const QString _a = (a), _b = (b); if (_a != _b) { std::printf("FAIL %s:%d  [%s] != [%s]\n", __FILE__, __LINE__, qPrintable(_a), qPrintable(_b)); ++failures; } } while (0)
#define CHECK_THROWS(expr, needle) do { bool _t = false; try { expr; } catch (const Fx::Error &e) { _t = true; if (!e.message().contains(needle)) { std::printf("FAIL %s:%d  error [%s] lacks [%s]\n", __FILE__, __LINE__, qPrintable(e.message()), needle); ++failures; } } \
    if (!_t) { std::printf("FAIL %s:%d  %s did not throw\n", __FILE__, __LINE__, #expr); ++failures; } } while (0)

using namespace Fx;

static QByteArray readAll(const QString &path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

static void write(const QString &path, const QByteArray &data) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly)) return;
    f.write(data);
}

static QJsonObject jsonFile(const QString &path) { return QJsonDocument::fromJson(readAll(path)).object(); }
static QByteArray text(const QJsonValue &v) { return QJsonDocument(v.toObject()).toJson(); }

static QJsonObject findIn(const QJsonArray &a, const std::function<bool(const QJsonObject &)> &pred) {
    for (const QJsonValue &v : a)
        if (pred(v.toObject())) return v.toObject();
    return {};
}

static int countAction(Case &c, const QString &action) {
    int n = 0;
    for (const QJsonValue &v : c.custody(0)) n += v.toObject()["action"].toString() == action ? 1 : 0;
    return n;
}

static QString lastOutcome(Case &c) { return c.custody(1)[0].toObject()["details"].toObject()["outcome"].toString(); }

// The command line of the last tool that ran, as custody recorded it
static QString lastCommand(Case &c) {
    const QJsonArray log = c.custody(0);
    for (qsizetype i = log.size() - 1; i >= 0; --i)
        if (log[i].toObject()["action"].toString() == "tool.run") return log[i].toObject()["details"].toObject()["command"].toString();
    return {};
}

// Every file under dir (custody.log, records, derived files) that holds needle
static QStringList filesHolding(const QString &dir, const QByteArray &needle) {
    QStringList out;
    for (QDirIterator it(dir, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories); it.hasNext();) {
        const QString f = it.next();
        if (readAll(f).contains(needle)) out << f;
    }
    return out;
}

static void checkNowhere(const QString &dir, const QList<QByteArray> &needles, const char *where) {
    for (const QByteArray &n : needles)
        for (const QString &f : filesHolding(dir, n)) {
            std::printf("FAIL %s: %s holds %s in clear\n", where, qPrintable(f), n.constData());
            ++failures;
        }
}

// No value the HAR or the bundle holds in clear may reach a derived file or a result
static const char *kSecrets[] = {"SuperSecretCookieValue123", "SECRETSIGNATUREVALUE", "KeyValueSecret999", "Hunter2Secret", "AliceVariableValue",
                                 "zzQueryValueA", "QV777uid", "CsrfSecretValue777", "NewSessionSecret55", "zzTicketValue", "4111111111111111",
                                 "alice@example.com"};

static void checkNoSecrets(const QByteArray &data, const char *where) {
    for (const char *s : kSecrets)
        if (data.contains(s)) { std::printf("FAIL %s holds %s in clear\n", where, s); ++failures; }
}

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    if (argc < 2) {
        std::printf("usage: test_fx_web <tests/fx folder>\n");
        return 2;
    }
    const QString fx = QDir(QString::fromLocal8Bit(argv[1])).absoluteFilePath("web");
    QTemporaryDir tmp;
    // before anything reads paths: the tool configuration (forensics.json) lives under HOME
    TestEnv::setHome(tmp.path());
    qputenv("NEBULA_SOCKET", "/nonexistent");
    TestEnv::noToolDirs();   // tools come from PATH and the test's own forensics.json, nothing else
    for (const char *v : {"http_proxy", "https_proxy", "HTTP_PROXY", "HTTPS_PROXY", "ALL_PROXY", "all_proxy"}) qunsetenv(v);

    // --- source map paths --------------------------------------------------------------------------------------
    CHECK_EQ(Web::sourcePath("webpack:///./src/index.js"), "src/index.js");
    CHECK_EQ(Web::sourcePath("webpack:///../../../etc/evil.js"), "etc/evil.js");
    CHECK_EQ(Web::sourcePath("/abs/path.js"), "abs/path.js");
    CHECK_EQ(Web::sourcePath("webpack://app/./src/App.vue?vue&type=script"), "app/src/App.vue_vue&type=script");
    CHECK_EQ(Web::sourcePath("C:\\Windows\\..\\..\\system32\\con.js"), "Windows/system32/_con.js");
    CHECK_EQ(Web::sourcePath("..\\..\\x.js"), "x.js");
    CHECK_EQ(Web::sourcePath("file:///home/dev/a.js"), "home/dev/a.js");
    CHECK_EQ(Web::sourcePath("https://cdn.example.com/lib/x.js"), "cdn.example.com/lib/x.js");
    CHECK_EQ(Web::sourcePath("a/.../b. /c.js"), "a/b/c.js");
    CHECK_EQ(Web::sourcePath("../.."), "");
    for (const QString &p : {Web::sourcePath("webpack:///../../.."), Web::sourcePath("/../../etc/passwd"), Web::sourcePath("..//..//x"),
                             Web::sourcePath("a/../../../../b")}) {
        CHECK(!p.startsWith('/'));
        CHECK(!p.split('/').contains(".."));
    }
    // scrub masks credentials inside a longer text and keeps the rest: in a URL every query value (a name says nothing
    // about what a value is) and the user info
    {
        const QString s = Web::scrub("https://maps.example.com/js?key=AKIAIOSFODNN7EXAMPLE&v=3");
        CHECK(!s.contains("AKIAIOSFODNN7EXAMPLE"));
        CHECK(s.startsWith("https://maps.example.com/js?key=AKIA…"));
        CHECK(s.contains("&v=…(1 chars, fp "));
        CHECK(!s.contains("v=3"));
        CHECK_EQ(Web::scrub("/api/v1/users"), "/api/v1/users");
        CHECK_EQ(Web::scrub("https://u:pw1234@h.example/x"), "https://***@h.example/x");
        CHECK(!Web::scrub("sent password=Hunter2Hunter2 to the form").contains("Hunter2Hunter2"));
    }
    // shownUrl (the URL in an evidence record) keeps what the examiner needs to read and masks only credentials
    {
        CHECK_EQ(Web::shownUrl("https://h.example/list?page=2&sort=name"), "https://h.example/list?page=2&sort=name");
        CHECK_EQ(Web::shownUrl("/api/v1/admin/export?format=csv"), "/api/v1/admin/export?format=csv");
        CHECK_EQ(Web::shownUrl("https://h.example/orders/123/items?limit=50#top"), "https://h.example/orders/123/items?limit=50#top");
        CHECK_EQ(Web::shownUrl("https://xn--bcher-kva.de/x?page=2"), "https://xn--bcher-kva.de/x?page=2");
        // a host in Unicode is shown as it went on the wire
        CHECK_EQ(Web::shownUrl(QString::fromUtf8("https://BÜCHER.de:8443/x?page=2")), "https://xn--bcher-kva.de:8443/x?page=2");
        CHECK_EQ(Web::shownUrl(QString::fromUtf8("https://u:pw@bücher.de/")), "https://***@xn--bcher-kva.de/");
        const QString tok = Web::shownUrl("https://h.example/cb?access_token=AbcSecretTok123&page=2&state=ok");
        CHECK(!tok.contains("AbcSecretTok123"));
        CHECK(tok.contains("page=2") && tok.contains("state=ok") && tok.contains("access_token=Ab…(15 chars, fp "));
        const QString amz = Web::shownUrl("https://b.s3.example.com/f?X-Amz-Signature=0a1b2c3d4e5f60718293&X-Amz-Expires=300&response-content-type=text");
        CHECK(!amz.contains("0a1b2c3d4e5f60718293"));
        CHECK(amz.contains("response-content-type=text"));
        // a credential in the path: a reset or invite token, a session id as a path parameter, a UUID, an address
        for (const char *secret : {"Zq7RkT9vXw2mLp4sN8bYc3Hd6Fg", "9f8e7d6c5b4a39281706f5e4d3c2b1a0"}) {
            const QString u = Web::shownUrl("https://h.example/password/reset/" + QString::fromLatin1(secret) + "?lang=en");
            CHECK(!u.contains(QString::fromLatin1(secret)));
            CHECK(u.startsWith("https://h.example/password/reset/") && u.endsWith("?lang=en"));
        }
        const QString jsession = Web::shownUrl("https://h.example/app;jsessionid=ABCDEF0123456789XYZ/page.do?x=1");
        CHECK(!jsession.contains("ABCDEF0123456789XYZ"));
        CHECK(jsession.contains(";jsessionid=") && jsession.endsWith("/page.do?x=1"));
        CHECK(!Web::shownUrl("https://h.example/u/6f1c2a7e-3b4d-4e5f-8a9b-0c1d2e3f4a5b/edit").contains("6f1c2a7e-3b4d"));
        CHECK(!Web::shownUrl("https://h.example/users/alice@example.com/profile").contains("alice@example.com"));
        CHECK_EQ(Web::shownUrl("https://u:pw1234@h.example/x?page=2"), "https://***@h.example/x?page=2");
        CHECK(!Web::shownUrl("https://h.example/#access_token=FragSecret999&expires_in=3600").contains("FragSecret999"));
        CHECK(Web::shownUrl("https://h.example/#access_token=FragSecret999&expires_in=3600").contains("expires_in=3600"));
    }
    // names from a source map fit the file systems they are written to, in bytes, whatever the script
    {
        const QString cjk = Web::sourcePath("webpack:///src/" + QString(120, QChar(0x6F22)) + ".js");
        CHECK(cjk.startsWith("src/") && cjk.endsWith(".js"));
        for (const QString &seg : cjk.split('/')) CHECK(seg.toUtf8().size() <= 200);
        CHECK(Web::sourcePath("webpack:///src/" + QString(120, QChar(0x6F22)) + ".js") == cjk);   // the same name, the same path
        CHECK(Web::sourcePath("webpack:///src/" + QString(119, QChar(0x6F22)) + "x.js") != cjk);   // another name, another path
        QString deep = "webpack:///";
        for (int i = 0; i < 30; ++i) deep += QString(60, QChar(0x0436)) + "/";
        const QString d = Web::sourcePath(deep + "leaf.js");
        CHECK(d.toUtf8().size() <= 2000);
        CHECK(d.endsWith("/leaf.js"));
        for (const QString &seg : d.split('/')) CHECK(seg.toUtf8().size() <= 200 && !seg.isEmpty());
    }

    // --- a case ------------------------------------------------------------------------------------------------
    const QString dir = tmp.path() + "/case";
    Ctx ctx;
    ctx.actor = "examiner";   // the case and its scope are the examiner's (or the lead's), not an adapter's
    ctx.cwd = tmp.path();
    call("case.create", {{"title", "Web surface"}, {"dir", dir}, {"authorized_by", "Ana Lima (CISO, Example Ltd)"}, {"reference", "ENG-2026-041"},
                         {"hosts", QJsonArray{"app.example.com", "api.example.com", "127.0.0.1"}}, {"open", false}},
         ctx);
    ctx.cwd = dir;
    Case &c = ctx.kase();
    Ctx examiner = ctx;
    ctx.actor = "web";
    const auto scope = [&](const QJsonObject &params) { call("case.scope", params, examiner); };

    // --- HAR import and routes ---------------------------------------------------------------------------------
    {
        const QJsonObject r = call("web.import_har", {{"path", fx + "/sample.har"}, {"description", "test session"}}, ctx).toObject();
        CHECK_EQ(r["evidence"].toObject()["id"].toString(), "E-0001");
        CHECK_EQ(c.evidenceItem("E-0001")["method"].toString(), "HAR import");
        CHECK_EQ(c.evidenceItem("E-0001")["tool"].toString(), "WebInspector");
        CHECK(r["derived"].toString().startsWith("D-"));
        CHECK(r["entries"].toInt() == 9);
        CHECK(r["total_routes"].toInt() == 7);
        CHECK(r["out_of_scope_hosts"].toInt() == 1);
        checkNoSecrets(text(r), "web.import_har result");

        const QString ddir = c.derivedDir(r["derived"].toString());
        CHECK_EQ(c.derivedItem(r["derived"].toString())["status"].toString(), "sealed");
        CHECK_EQ(c.derivedItem(r["derived"].toString())["kind"].toString(), "routes");
        const QJsonObject doc = jsonFile(ddir + "/routes.json");
        checkNoSecrets(readAll(ddir + "/routes.json"), "routes.json");
        checkNoSecrets(readAll(ddir + "/routes.md"), "routes.md");
        const QJsonArray routes = doc["routes"].toArray();
        const auto route = [&](const QString &method, const QString &path) {
            return findIn(routes, [&](const QJsonObject &o) { return o["method"].toString() == method && o["path"].toString() == path; });
        };
        const QJsonObject users = route("GET", "/api/v1/users/{id}");
        CHECK(users["count"].toInt() == 2);
        CHECK(users["statuses"].toObject()["200"].toInt() == 1 && users["statuses"].toObject()["404"].toInt() == 1);
        CHECK(users["query_params"].toArray() == (QJsonArray{"include", "page"}));
        CHECK(users["auth"].toObject()["schemes"].toArray() == QJsonArray{"Bearer"});
        CHECK(users["auth"].toObject()["cookies"].toArray() == (QJsonArray{"session", "theme"}));
        CHECK(users["sets_cookies"].toArray() == QJsonArray{"csrftoken"});
        CHECK(users["response_types"].toArray().contains("application/json"));
        CHECK_EQ(users["first_seen"].toString(), "2026-12-17T10:00:01.000Z");
        CHECK_EQ(users["last_seen"].toString(), "2026-12-17T10:00:05.500Z");
        CHECK(users["in_scope"].toBool());
        CHECK(users["entries"].toArray() == (QJsonArray{0, 1}));
        CHECK(route("GET", "/api/v1/orders/{uuid}")["auth"].toObject()["headers"].toArray() == QJsonArray{"x-api-key"});
        const QJsonObject orders = route("POST", "/api/v1/orders");
        CHECK(orders["body_keys"].toArray() == (QJsonArray{"card", "item", "qty"}));
        CHECK(orders["body_types"].toArray() == QJsonArray{"application/json"});
        const QJsonObject login = route("POST", "/login");
        CHECK(login["body_keys"].toArray() == (QJsonArray{"password", "username"}));
        CHECK(login["sets_cookies"].toArray() == QJsonArray{"session"});
        const QJsonArray ops = route("POST", "/graphql")["graphql"].toArray();
        CHECK(ops.size() == 2);
        const QJsonObject viewer = findIn(ops, [](const QJsonObject &o) { return o["name"].toString() == "GetViewer"; });
        CHECK_EQ(viewer["type"].toString(), "query");
        CHECK(viewer["variables"].toArray() == QJsonArray{"first"});
        const QJsonObject update = findIn(ops, [](const QJsonObject &o) { return o["name"].toString() == "UpdateProfile"; });
        CHECK_EQ(update["type"].toString(), "mutation");
        CHECK(update["variables"].toArray() == QJsonArray{"name"});
        const QJsonObject socket = route("GET", "/socket");
        CHECK(socket["websocket"].toObject()["upgrades"].toInt() == 1);
        CHECK(socket["websocket"].toObject()["sent"].toInt() == 1 && socket["websocket"].toObject()["received"].toInt() == 2);
        CHECK(socket["schemes"].toArray() == QJsonArray{"wss"});
        const QJsonObject tracker = findIn(doc["hosts"].toArray(), [](const QJsonObject &o) { return o["host"].toString() == "tracker.thirdparty.net"; });
        CHECK(!tracker.isEmpty() && !tracker["in_scope"].toBool());
        const QJsonObject appHost = findIn(doc["hosts"].toArray(), [](const QJsonObject &o) { return o["host"].toString() == "app.example.com"; });
        CHECK(appHost["in_scope"].toBool());
        CHECK(appHost["ips"].toArray() == QJsonArray{"203.0.113.10"});
        CHECK(appHost["requests"].toInt() == 8);

        // the contract proxy.stop relies on: an evidence id in, a derived id out; the same inputs reuse the inventory
        const QJsonObject again = call("web.routes", {{"evidence", "E-0001"}}, ctx).toObject();
        CHECK_EQ(again["derived"].toString(), r["derived"].toString());
        CHECK(again["reused"].toBool());
        const QJsonObject forced = call("web.routes", {{"evidence", "E-0001"}, {"force", true}, {"limit", 2}}, ctx).toObject();
        CHECK(forced["derived"].toString() != r["derived"].toString());
        CHECK(forced["routes"].toArray().size() == 2);
        CHECK(forced["truncated"].toInt() == 5);
        CHECK(forced["routes"].toArray()[0].toObject()["count"].toInt() == 2);
        CHECK(forced["see"].toString().endsWith("routes.json"));
        // derived content is reproducible: the same HAR gives the same bytes, whenever it is mapped (G12)
        for (const char *f : {"/routes.json", "/routes.md"})
            CHECK(readAll(c.derivedDir(forced["derived"].toString()) + f) == readAll(c.derivedDir(r["derived"].toString()) + f));
        const QJsonObject only = call("web.routes", {{"evidence", "E-0001"}, {"host", "tracker.thirdparty.net"}}, ctx).toObject();
        CHECK(only["total_routes"].toInt() == 1);
        CHECK(only["derived"].toString() != forced["derived"].toString());
        // a scope change makes the in_scope marks stale: the inventory is rebuilt, not reused
        scope({{"add_hosts", QJsonArray{"tracker.thirdparty.net"}}});
        const QJsonObject rescoped = call("web.routes", {{"evidence", "E-0001"}}, ctx).toObject();
        CHECK(!rescoped["reused"].toBool());
        CHECK(rescoped["out_of_scope_hosts"].toInt() == 0);
        scope({{"remove_hosts", QJsonArray{"tracker.thirdparty.net"}}});

        // the cookies a route sets, with the attributes a finding cites (Secure, HttpOnly, SameSite, Path)
        const QJsonObject csrf = users["set_cookie_attributes"].toObject()["csrftoken"].toArray()[0].toObject();
        CHECK(csrf["secure"].toBool() && !csrf["httponly"].toBool());
        CHECK_EQ(csrf["path"].toString(), "/");
        CHECK(!csrf.contains("samesite"));
        const QJsonObject session = login["set_cookie_attributes"].toObject()["session"].toArray()[0].toObject();
        CHECK(session["httponly"].toBool() && !session["secure"].toBool());
        const QString md = QString::fromUtf8(readAll(ddir + "/routes.md"));
        CHECK(md.contains("sets csrftoken (Secure; no HttpOnly; no SameSite; Path=/)"));
        CHECK(md.contains("sets session (no Secure; HttpOnly; no SameSite"));
        // derived content is reproducible: no wall-clock time in it (derived.json has the dates)
        CHECK(!doc.contains("generated"));

        // a scope.json edited outside nebula makes every host out of scope; what was made then is not reused once the
        // scope is whole again, and what was made before is not reused while it is broken
        const QByteArray scopeBytes = readAll(dir + "/scope.json");
        CHECK(!scopeBytes.isEmpty());
        write(dir + "/scope.json", scopeBytes + "\n");
        QJsonObject broken;
        try {
            broken = call("web.routes", {{"evidence", "E-0001"}}, ctx).toObject();
        } catch (const Error &) {
            // a case that refuses every write while its state files do not match custody is as good
        }
        if (!broken.isEmpty()) {
            CHECK(!broken["reused"].toBool());
            CHECK(broken["out_of_scope_hosts"].toInt() == broken["total_hosts"].toInt());
        }
        write(dir + "/scope.json", scopeBytes);
        const QJsonObject whole = call("web.routes", {{"evidence", "E-0001"}}, ctx).toObject();
        CHECK(whole["out_of_scope_hosts"].toInt() == 1);
        if (!broken.isEmpty()) CHECK(whole["derived"].toString() != broken["derived"].toString());

        CHECK_THROWS(call("web.import_har", {{"path", fx + "/app.min.js"}}, ctx), "not a HAR");
        // a folder, a device or a pipe is not a capture: refused before it is read (/dev/zero would never end)
        CHECK_THROWS(call("web.import_har", {{"path", fx}}, ctx), "not a regular file");
        if (QFileInfo::exists("/dev/zero")) CHECK_THROWS(call("web.import_har", {{"path", "/dev/zero"}}, ctx), "not a regular file");
        CHECK(c.evidence().size() == 1);   // a file that is not a HAR is not acquired
        checkNoSecrets(readAll(dir + "/custody.log"), "custody.log");
    }

    // --- internationalized hosts: the ASCII (xn--) form everywhere ---------------------------------------------------
    {
        scope({{"add_hosts", QJsonArray{"xn--bcher-kva.de"}}});
        QJsonArray entries;
        for (const char *u : {"https://xn--bcher-kva.de/api/books?page=2", "https://B\u00dcCHER.de/api/books", "https://xn--80ak6aa92e.com/login"})
            entries << QJsonObject{{"startedDateTime", "2026-12-17T10:00:00.000Z"},
                                   {"request", QJsonObject{{"method", "GET"}, {"url", QString::fromUtf8(u)}, {"headers", QJsonArray{}}}},
                                   {"response", QJsonObject{{"status", 200}, {"headers", QJsonArray{}}}}};
        const QJsonObject log{{"version", "1.2"}, {"creator", QJsonObject{{"name", "test"}, {"version", "1"}}}, {"entries", entries}};
        write(tmp.path() + "/idn.har", QJsonDocument(QJsonObject{{"log", log}}).toJson());
        const QJsonObject r = call("web.import_har", {{"path", tmp.path() + "/idn.har"}}, ctx).toObject();
        const QJsonArray hosts = jsonFile(c.derivedDir(r["derived"].toString()) + "/routes.json")["hosts"].toArray();
        const QJsonObject books = findIn(hosts, [](const QJsonObject &o) { return o["host"].toString() == "xn--bcher-kva.de"; });
        CHECK(books["in_scope"].toBool());
        CHECK(books["requests"].toInt() == 2);   // the Unicode and the ASCII spelling are one host
        const QJsonObject lookalike = findIn(hosts, [](const QJsonObject &o) { return o["host"].toString() == "xn--80ak6aa92e.com"; });
        CHECK(!lookalike.isEmpty() && !lookalike["in_scope"].toBool());
        CHECK(hosts.size() == 2);
        CHECK(!readAll(c.derivedDir(r["derived"].toString()) + "/routes.md").contains("b\xc3\xbc" "cher"));
        CHECK(call("web.routes", {{"evidence", r["input"]}, {"host", QString::fromUtf8("b\u00fccher.de")}}, ctx).toObject()["total_routes"].toInt() == 1);

        write(tmp.path() + "/in/idn.js", QString::fromUtf8("fetch(\"https://xn--bcher-kva.de/api/x\");var u=\"https://b\u00fccher.de/y\";\n").toUtf8());
        const QJsonObject b = call("web.bundle", {{"evidence", tmp.path() + "/in/idn.js"}}, ctx).toObject();
        const QJsonArray bh = jsonFile(c.derivedDir(b["derived"].toString()) + "/bundle.json")["hosts"].toArray();
        CHECK(bh.size() == 1);
        CHECK_EQ(bh[0].toObject()["host"].toString(), "xn--bcher-kva.de");
        CHECK(bh[0].toObject()["in_scope"].toBool());
        scope({{"remove_hosts", QJsonArray{"xn--bcher-kva.de"}}});
    }

    // --- a minified bundle ---------------------------------------------------------------------------------------
    {
        const QString js = QString::fromUtf8(readAll(fx + "/app.min.js"));
        const QJsonObject r = call("web.bundle", {{"evidence", fx + "/app.min.js"}}, ctx).toObject();
        CHECK(r["derived"].toString().startsWith("D-"));
        CHECK_EQ(r["type"].toString(), "javascript");
        CHECK(r["minified"].toBool());
        const QString ddir = c.derivedDir(r["derived"].toString());
        const QJsonObject doc = jsonFile(ddir + "/bundle.json");
        for (const QByteArray &data : {readAll(ddir + "/bundle.json"), readAll(ddir + "/bundle.md"), text(r)}) CHECK(!data.contains("AKIAIOSFODNN7EXAMPLE"));
        const QJsonObject aws = findIn(doc["secrets"].toArray(), [](const QJsonObject &o) { return o["rule"].toString() == "aws-access-key"; });
        CHECK(aws["value"].toString().startsWith("AKIA…"));
        CHECK(aws["column"].toInt() == js.indexOf("AKIAIOSFODNN7EXAMPLE") + 1);
        // a keyed fingerprint to follow the value across files, never its plain hash
        CHECK(aws["fingerprint"].toString().size() == 16);
        CHECK(!aws.contains("sha256"));
        CHECK(!readAll(ddir + "/bundle.json").contains(sha256Hex("AKIAIOSFODNN7EXAMPLE").toUtf8()));
        CHECK(r["counts"].toObject()["secrets"].toInt() == 1);

        const QJsonObject endpoint = findIn(doc["addresses"].toArray(), [](const QJsonObject &o) { return o["value"].toString() == "/api/v2/users/"; });
        CHECK(endpoint["line"].toInt() == 1);
        CHECK(endpoint["column"].toInt() == js.indexOf("/api/v2/users/") + 1);
        const QJsonArray calls = doc["calls"].toArray();
        const auto callOf = [&](const QString &api, const QString &arg) {
            return findIn(calls, [&](const QJsonObject &o) { return o["api"].toString() == api && o["arg"].toString() == arg; });
        };
        // a literal with more joined to it is read as the whole expression, with what is unknown as a placeholder
        const QJsonObject fetchCall = findIn(calls, [](const QJsonObject &o) { return o["api"].toString() == "fetch" && o["resolved"].toString() == "/api/v2/users/{e}"; });
        CHECK(fetchCall["column"].toInt() == js.indexOf("fetch(\"/api/v2/users/") + 1);
        CHECK(fetchCall["context"].toString().contains("fetch("));
        CHECK_EQ(fetchCall["expression"].toString(), "\"/api/v2/users/\"+e");
        CHECK_EQ(fetchCall["credentials"].toString(), "include");
        CHECK_EQ(endpoint["label"].toString(), "lead");   // the literal is a piece of that call's address
        CHECK(!callOf("axios.post", "https://api.example.com/v2/orders").isEmpty());
        CHECK_EQ(callOf("xhr.open", "/api/v2/health")["method"].toString(), "GET");
        CHECK(!callOf("WebSocket", "wss://rt.example.com/live").isEmpty());
        CHECK_EQ(callOf("$.ajax", "/legacy/endpoint.php")["from"].toString(), "url property");
        CHECK(!callOf("fetch", "${o.apiUrl}/search?q=${e}").isEmpty());
        CHECK(!callOf("EventSource", "/api/v2/stream").isEmpty());
        CHECK(findIn(calls, [](const QJsonObject &o) { return o["arg"].toString().contains("help.example.com"); }).isEmpty());   // window.open is not a request
        CHECK(calls.size() == 7);   // refetch(q) is not fetch(...)

        const QJsonArray ops = doc["graphql"].toObject()["operations"].toArray();
        CHECK_EQ(findIn(ops, [](const QJsonObject &o) { return o["name"].toString() == "GetViewer"; })["type"].toString(), "query");
        const QJsonObject ast = findIn(ops, [](const QJsonObject &o) { return o["name"].toString() == "UpdateProfile"; });
        CHECK_EQ(ast["type"].toString(), "mutation");
        CHECK_EQ(ast["form"].toString(), "ast");
        CHECK(doc["graphql"].toObject()["gql_tags"].toInt() == 1);

        const QJsonObject map = doc["sourcemap"].toObject();
        CHECK_EQ(map["url"].toString(), "app.min.js.map");
        CHECK(map["line"].toInt() == 2);
        CHECK(!map["inline"].toBool());
        CHECK(!findIn(doc["frameworks"].toArray(), [](const QJsonObject &o) { return o["name"].toString() == "webpack"; }).isEmpty());
        const QJsonArray config = doc["config"].toArray();
        CHECK_EQ(findIn(config, [](const QJsonObject &o) { return o["key"].toString() == "apiUrl"; })["value"].toString(), "https://api.example.com/v2");
        CHECK_EQ(findIn(config, [](const QJsonObject &o) { return o["key"].toString() == "VUE_APP_GRAPHQL_ENDPOINT"; })["value"].toString(), "/graphql");
        const auto host = [&](const QString &h) { return findIn(doc["hosts"].toArray(), [&](const QJsonObject &o) { return o["host"].toString() == h; }); };
        CHECK(host("api.example.com")["in_scope"].toBool());
        CHECK(!host("rt.example.com").isEmpty() && !host("rt.example.com")["in_scope"].toBool());
        CHECK(!host("evil.other.org")["in_scope"].toBool());
        CHECK(r["hosts"].toArray()[0].toObject()["in_scope"].toBool());   // in-scope hosts come first

        const QJsonObject small = call("web.bundle", {{"evidence", r["input"]}, {"limit", 1}}, ctx).toObject();
        CHECK(small["reused"].toBool());
        CHECK(small["calls"].toArray().size() == 1);
        CHECK(small["truncated"].toObject()["calls"].toInt() == 6);
    }

    // --- a bundle that builds its URLs: base + literal, templates, single segments --------------------------------
    {
        write(tmp.path() + "/in/lab.js",
              "var config={apiBaseUrl:\"/api/v1\",cdn:\"https://cdn.example.com\"};function me(){return fetch(config.apiBaseUrl+\"/me\")}"
              "function order(id){return fetch(`${config.apiBaseUrl}/orders/${id}`)}fetch(\"/me\");"
              "var x=new XMLHttpRequest;x.open(\"GET\",\"/api/v1/admin/export?format=csv\");fetch(config.apiBaseUrl+\"/users/\"+uid+\"/avatar\");"
              "fetch(other.base+\"/unknown\");fetch(\"/api/v1/reset?token=LabQueryToken55&page=2\");\n");
        const QJsonObject r = call("web.bundle", {{"evidence", tmp.path() + "/in/lab.js"}}, ctx).toObject();
        const QString ddir = c.derivedDir(r["derived"].toString());
        const QJsonObject doc = jsonFile(ddir + "/bundle.json");
        const QJsonArray addresses = doc["addresses"].toArray();
        const auto address = [&](const QString &v) { return findIn(addresses, [&](const QJsonObject &o) { return o["value"].toString() == v; }); };
        CHECK_EQ(address("/me")["kind"].toString(), "endpoint");
        CHECK_EQ(address("/api/v1/me")["from"].toString(), "call fetch");
        CHECK_EQ(address("/api/v1/me")["resolved_from"].toString(), "config.apiBaseUrl+\"/me\"");
        CHECK(!address("/api/v1/orders/{id}").isEmpty());
        CHECK(!address("/api/v1/users/{uid}/avatar").isEmpty());
        CHECK(!address("/api/v1/admin/export?format=csv").isEmpty());   // a harmless query value stays readable
        CHECK(address("/unknown").isEmpty());                            // an unknown base resolves nothing
        const QJsonObject reset = findIn(addresses, [](const QJsonObject &o) { return o["value"].toString().startsWith("/api/v1/reset?token="); });
        CHECK(reset["value"].toString().endsWith("&page=2"));
        const QJsonArray calls = doc["calls"].toArray();
        const QJsonObject meCall = findIn(calls, [](const QJsonObject &o) { return o["resolved"].toString() == "/api/v1/me"; });
        CHECK_EQ(meCall["base"].toString(), "config.apiBaseUrl");
        CHECK(meCall.contains("expression"));
        CHECK_EQ(findIn(calls, [](const QJsonObject &o) { return o["api"].toString() == "xhr.open"; })["arg"].toString(), "/api/v1/admin/export?format=csv");
        for (const QByteArray &data : {readAll(ddir + "/bundle.json"), readAll(ddir + "/bundle.md"), text(r), readAll(dir + "/custody.log")})
            CHECK(!data.contains("LabQueryToken55"));
        CHECK(QString::fromUtf8(readAll(ddir + "/bundle.md")).contains("`/api/v1/me`"));
        CHECK(!doc.contains("generated"));
        const QJsonObject redo = call("web.bundle", {{"evidence", r["input"]}, {"force", true}}, ctx).toObject();
        CHECK(redo["derived"].toString() != r["derived"].toString());
        for (const char *f : {"/bundle.json", "/bundle.md"}) CHECK(readAll(c.derivedDir(redo["derived"].toString()) + f) == readAll(ddir + f));
    }

    // --- observed or lead (lab run 2, A): what the client's code requests is observed, a string no call uses a lead --
    {
        // the lab target's bundle, as served (minified), from where it was served
        write(tmp.path() + "/in/served.min.js",
              "!function(){\"use strict\";var e={apiBaseUrl:\"/api/v1\",version:\"0.3.1\"},t=window.__TOKEN__;"
              "function n(n){return fetch(e.apiBaseUrl+\"/users/\"+n,{credentials:\"include\"}).then(function(e){return e.json()})}"
              "function r(){return fetch(e.apiBaseUrl+\"/orders\").then(function(e){return e.json()})}"
              "function o(n){var r=new XMLHttpRequest;r.open(\"GET\",\"/api/v1/admin/export?format=\"+n),r.setRequestHeader(\"Authorization\",t),"
              "r.onload=function(){a(r.responseText)},r.send()}"
              "function i(e){try{navigator.sendBeacon(\"https://telemetry.lumen-analytics.example/collect\",JSON.stringify({ev:e}))}catch(e){}}"
              "var u={\"/login\":1,\"/account\":2,\"/orders/:id\":3,\"/admin/export\":4};"
              "/* the debug console moved to \"/internal/debug\" */}();\n//# sourceMappingURL=served.min.js.map\n");
        const QString ev = call("evidence.add", {{"path", tmp.path() + "/in/served.min.js"}, {"source", "http://127.0.0.1:18731/static/js/served.min.js"}}, ctx)
                               .toObject()["id"].toString();
        const QJsonObject r = call("web.bundle", {{"evidence", ev}}, ctx).toObject();
        const QString ddir = c.derivedDir(r["derived"].toString());
        const QJsonObject doc = jsonFile(ddir + "/bundle.json");
        const QJsonArray addresses = doc["addresses"].toArray();
        const auto address = [&](const QString &v) { return findIn(addresses, [&](const QJsonObject &o) { return o["value"].toString() == v; }); };
        // the call sites: observed, with the call kind, the reason and the address to request
        const QJsonObject users = address("/api/v1/users/{n}");
        CHECK_EQ(users["label"].toString(), "observed");
        CHECK_EQ(users["call"].toString(), "fetch");
        CHECK(users["reason"].toString().startsWith("a call site (fetch at 1:"));
        CHECK(users["reason"].toString().contains("observed and requested plainly"));
        CHECK_EQ(users["request"].toString(), "http://127.0.0.1:18731/api/v1/users/{n}");
        CHECK(users["request_note"].toString().contains("{n} is a value the code fills in at run time"));
        CHECK(users["request_note"].toString().contains("never a guessed or enumerated one"));
        CHECK(users["request_note"].toString().contains("credentials include"));
        const QJsonObject orders = address("/api/v1/orders");
        CHECK_EQ(orders["label"].toString(), "observed");
        CHECK_EQ(orders["request"].toString(), "http://127.0.0.1:18731/api/v1/orders");
        CHECK(!orders.contains("request_note"));
        // a literal with more joined to it is the whole expression: the call builds export?format={n}
        const QJsonObject exportCall = address("/api/v1/admin/export?format={n}");
        CHECK_EQ(exportCall["label"].toString(), "observed");
        CHECK_EQ(exportCall["call"].toString(), "xhr.open GET");
        CHECK(exportCall["request_note"].toString().contains("the code sends Authorization with it: request it without that header"));
        const QJsonObject xhr = findIn(doc["calls"].toArray(), [](const QJsonObject &o) { return o["api"].toString() == "xhr.open"; });
        CHECK(xhr["sends_headers"].toArray() == QJsonArray{"Authorization"});
        CHECK_EQ(xhr["resolved"].toString(), "/api/v1/admin/export?format={n}");
        // the pieces of a call's address, the base, routes and a comment: leads, each with why
        const QJsonObject piece = address("/api/v1/admin/export?format=");
        CHECK_EQ(piece["label"].toString(), "lead");
        CHECK(piece["reason"].toString().contains("a piece of the address the call at 1:"));
        CHECK_EQ(address("/users/")["label"].toString(), "lead");
        CHECK(address("/api/v1")["reason"].toString().startsWith("the base the code joins its call paths to (e.apiBaseUrl)"));
        for (const char *route : {"/login", "/account", "/orders/:id", "/admin/export"}) {
            CHECK_EQ(address(route)["label"].toString(), "lead");
            CHECK(address(route)["reason"].toString().startsWith("a string that no call in this file requests"));
            CHECK(!address(route).contains("request"));
        }
        CHECK_EQ(address("/internal/debug")["label"].toString(), "lead");
        CHECK_EQ(address("/internal/debug")["reason"].toString(), "in a comment: a lead");
        // a call site out of the scope: observed, never requested
        const QJsonObject beacon = address("https://telemetry.lumen-analytics.example/collect");
        CHECK_EQ(beacon["label"].toString(), "observed");
        CHECK(!beacon["in_scope"].toBool() && !beacon.contains("request"));
        CHECK(beacon["reason"].toString().contains("out of the scope: record it, never request it"));
        // every address has a label and a reason
        bool labelled = true;
        for (const QJsonValue &v : addresses)
            labelled &= (v.toObject()["label"].toString() == "observed" || v.toObject()["label"].toString() == "lead") && !v.toObject()["reason"].toString().isEmpty();
        CHECK(labelled);
        // the source map the served file names: observed
        CHECK_EQ(doc["sourcemap"].toObject()["label"].toString(), "observed");
        CHECK_EQ(doc["sourcemap"].toObject()["request"].toString(), "http://127.0.0.1:18731/static/js/served.min.js.map");
        // the list to work from: in-scope observed addresses, once each, in the order of the file
        QStringList toRequest;
        for (const QJsonValue &v : r["to_request"].toArray()) toRequest << v.toObject()["request"].toString();
        CHECK(toRequest == QStringList({"http://127.0.0.1:18731/api/v1/users/{n}", "http://127.0.0.1:18731/api/v1/orders",
                                        "http://127.0.0.1:18731/api/v1/admin/export?format={n}", "http://127.0.0.1:18731/static/js/served.min.js.map"}));
        CHECK(r["counts"].toObject()["observed"].toInt() == 4 && r["counts"].toObject()["leads"].toInt() == 8);
        CHECK(r["labels"].toString().startsWith("observed: the client's own code requests it"));
        CHECK(r["labels"].toString().contains("an observation-only authorization allows that"));
        const QJsonObject summaryUsers = findIn(r["endpoints"].toArray(), [](const QJsonObject &o) { return o["value"].toString() == "/api/v1/users/{n}"; });
        CHECK_EQ(summaryUsers["label"].toString(), "observed");
        const QString mdText = QString::fromUtf8(readAll(ddir + "/bundle.md"));
        CHECK(mdText.contains("## What the client requests (observed)"));
        CHECK(mdText.contains("| `http://127.0.0.1:18731/api/v1/orders` | fetch |"));
        CHECK(mdText.contains("| Kind | Value | Where | Seen as | Label | Reason |"));

        // a page: its links, form, scripts are observed; a string in its inline script is a lead
        write(tmp.path() + "/in/page.html",
              "<!DOCTYPE html><html><head><script src=\"/static/js/served.min.js\"></script></head><body>"
              "<a href=\"/login\">Sign in</a> <a href='/account'>Account</a> <form action=\"/api/v1/search\" method=\"get\"></form>"
              "<a href=\"https://elsewhere.example.net/help\">Help</a>"
              "<script>window.cfg={apiBaseUrl:\"/api/v1\"};</script></body></html>\n");
        const QString pageEv = call("evidence.add", {{"path", tmp.path() + "/in/page.html"}, {"source", "http://127.0.0.1:18731/"}}, ctx).toObject()["id"].toString();
        const QJsonObject page = call("web.bundle", {{"evidence", pageEv}}, ctx).toObject();
        const QJsonObject pdoc = jsonFile(c.derivedDir(page["derived"].toString()) + "/bundle.json");
        const auto paddress = [&](const QString &v) { return findIn(pdoc["addresses"].toArray(), [&](const QJsonObject &o) { return o["value"].toString() == v; }); };
        CHECK_EQ(paddress("/login")["label"].toString(), "observed");
        CHECK_EQ(paddress("/login")["call"].toString(), "a href");
        CHECK_EQ(paddress("/account")["request"].toString(), "http://127.0.0.1:18731/account");
        CHECK_EQ(paddress("/api/v1/search")["call"].toString(), "form action");
        CHECK(paddress("/api/v1/search")["reason"].toString().startsWith("a form of the page (form action)"));
        CHECK_EQ(paddress("https://elsewhere.example.net/help")["label"].toString(), "observed");
        CHECK(!paddress("https://elsewhere.example.net/help")["in_scope"].toBool());
        CHECK_EQ(paddress("/api/v1")["label"].toString(), "lead");
        CHECK_EQ(pdoc["scripts"][0].toObject()["label"].toString(), "observed");
        CHECK_EQ(pdoc["scripts"][0].toObject()["request"].toString(), "http://127.0.0.1:18731/static/js/served.min.js");
        QStringList pageRequests;
        for (const QJsonValue &v : page["to_request"].toArray()) pageRequests << v.toObject()["request"].toString();
        CHECK(pageRequests == QStringList({"http://127.0.0.1:18731/static/js/served.min.js", "http://127.0.0.1:18731/login",
                                           "http://127.0.0.1:18731/account", "http://127.0.0.1:18731/api/v1/search"}));

        // a file whose own address is not known (a source recovered from a map): relative call sites are observed,
        // to be requested on the origin that serves the file
        write(tmp.path() + "/in/src-api.js", "export function listOrders() { return fetch(\"/api/v1/orders\"); }\n");
        const QJsonObject src = call("web.bundle", {{"evidence", tmp.path() + "/in/src-api.js"}}, ctx).toObject();
        const QJsonObject srcOrders = findIn(src["endpoints"].toArray(), [](const QJsonObject &o) { return o["value"].toString() == "/api/v1/orders"; });
        CHECK_EQ(srcOrders["label"].toString(), "observed");
        CHECK(!srcOrders.contains("request") && srcOrders["reason"].toString().contains("a relative address"));
    }

    // --- an HTML page --------------------------------------------------------------------------------------------
    {
        const QJsonObject r = call("web.bundle", {{"evidence", fx + "/index.html"}}, ctx).toObject();
        CHECK_EQ(r["type"].toString(), "html");
        const QJsonArray scripts = r["scripts"].toArray();
        CHECK(scripts.size() == 3);
        CHECK_EQ(scripts[0].toObject()["src"].toString(), "/assets/vendor.4f2a.js");
        CHECK_EQ(scripts[0].toObject()["via"].toString(), "modulepreload");
        CHECK_EQ(scripts[1].toObject()["src"].toString(), "/static/js/main.abc123.js");
        const QJsonObject cdn = scripts[2].toObject();
        CHECK(!cdn["in_scope"].toBool());
        CHECK(cdn["integrity"].toBool());
        CHECK(r["inline_scripts"].toInt() == 2);
        CHECK(!findIn(r["frameworks"].toArray(), [](const QJsonObject &o) { return o["name"].toString() == "next.js"; }).isEmpty());
        CHECK(!findIn(r["calls"].toArray(), [](const QJsonObject &o) { return o["arg"].toString() == "/api/v1/session"; }).isEmpty());
        CHECK(!findIn(r["config"].toArray(), [](const QJsonObject &o) { return o["key"].toString() == "apiBaseUrl"; }).isEmpty());
    }

    // --- source maps: nothing lands outside sources/ -------------------------------------------------------------
    {
        const QJsonObject r = call("web.sourcemap", {{"evidence", fx + "/evil.map"}}, ctx).toObject();
        const QString ddir = c.derivedDir(r["derived"].toString());
        const QString src = ddir + "/sources";
        CHECK(r["sources"].toInt() == 12);
        CHECK(r["written"].toInt() == 10);
        CHECK(r["without_content"].toInt() == 2);
        CHECK(r["refused"].toArray().isEmpty());
        CHECK_EQ(QString::fromUtf8(readAll(src + "/src/index.js")), "console.log('index')");
        CHECK_EQ(QString::fromUtf8(readAll(src + "/etc/evil.js")), "evil()");
        CHECK(QFileInfo::exists(src + "/abs/path.js"));
        CHECK(QFileInfo::exists(src + "/Windows/system32/_con.js"));
        CHECK(QFileInfo::exists(src + "/outside/win.js"));
        CHECK(QFileInfo::exists(src + "/app/src/components/App.vue_vue&type=script"));
        CHECK(QFileInfo::exists(src + "/app/src/components/App.vue_vue&type=template"));
        const QString canonSrc = QDir(src).canonicalPath();
        for (QDirIterator it(tmp.path(), QDir::Files, QDirIterator::Subdirectories); it.hasNext();) {
            const QString f = QFileInfo(it.next()).canonicalFilePath();
            const QString name = QFileInfo(f).fileName();
            if ((name == "evil.js" || name == "path.js" || name == "win.js" || name == "_con.js") && !f.startsWith(canonSrc + "/")) {
                std::printf("FAIL a recovered source landed outside sources/: %s\n", qPrintable(f));
                ++failures;
            }
        }
        const QJsonObject list = jsonFile(ddir + "/sources.json");
        const QJsonObject evil = findIn(list["sources"].toArray(), [](const QJsonObject &o) { return o["original"].toString() == "webpack:///../../../etc/evil.js"; });
        CHECK_EQ(evil["path"].toString(), "etc/evil.js");
        CHECK_EQ(evil["sha256"].toString(), sha256Hex("evil()"));
        CHECK(evil["had_content"].toBool());
        CHECK(!findIn(list["sources"].toArray(), [](const QJsonObject &o) { return o["original"].toString() == "missing.js"; })["had_content"].toBool());
        CHECK(c.verify()["ok"].toBool());

        // an index map with sections and the XSSI guard
        const QJsonObject idx = call("web.sourcemap", {{"evidence", fx + "/indexed.map"}}, ctx).toObject();
        CHECK(idx["written"].toInt() == 4);
        CHECK(idx["external_sections"].toArray().size() == 1);
        CHECK(idx["paths"].toArray().contains("lib/b.js"));
        CHECK(idx["paths"].toArray().contains("shared.js"));
        CHECK(idx["paths"].toArray().contains("lib/shared.js"));
        CHECK_THROWS(call("web.sourcemap", {{"evidence", fx + "/sample.har"}}, ctx), "not a source map");
    }

    // --- an inline source map: extracted by web.bundle, recovered by web.sourcemap --------------------------------
    {
        const QByteArray map = QJsonDocument(QJsonObject{{"version", 3}, {"sources", QJsonArray{"webpack:///./src/inline.ts"}},
                                                         {"sourcesContent", QJsonArray{"export const k = 1"}}, {"mappings", "AAAA"}})
                                   .toJson(QJsonDocument::Compact);
        write(tmp.path() + "/in/inline.js", "console.log(1);\n//# sourceMappingURL=data:application/json;charset=utf-8;base64," + map.toBase64() + "\n");
        const QJsonObject b = call("web.bundle", {{"evidence", tmp.path() + "/in/inline.js"}}, ctx).toObject();
        CHECK(b["sourcemap"].toObject()["inline"].toBool());
        CHECK(readAll(b["inline_map"].toString()) == map);
        const QString bundleEv = b["input"].toString();
        const QJsonObject s = call("web.sourcemap", {{"evidence", b["inline_map"]}}, ctx).toObject();
        CHECK(s["paths"].toArray() == QJsonArray{"src/inline.ts"});
        const QJsonObject ev = c.evidenceItem(s["input"].toString());
        CHECK(ev["source"].toString().startsWith("derived " + b["derived"].toString()));
        CHECK_EQ(ev["parent"].toString(), bundleEv);
    }

    // --- names in a HAR that are values in disguise ------------------------------------------------------------------
    {
        const QString jwt = "eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiJkaXNndWlzZSJ9.RGlzZ3Vpc2VkU2lnbmF0dXJl";
        const QString opaque = "Zq7RkT9vXw2mLp4sN8bYc3Hd6Fg";   // a bare query string or body: a token, not a name
        QJsonArray entries;
        const auto entry = [&](const QString &method, const QString &url, const QJsonObject &post, const QJsonArray &headers = {}) {
            QJsonObject req{{"method", method}, {"url", url}, {"headers", headers}};
            if (!post.isEmpty()) req["postData"] = post;
            entries << QJsonObject{{"startedDateTime", "2026-12-17T10:00:00.000Z"}, {"request", req},
                                   {"response", QJsonObject{{"status", 200}, {"headers", QJsonArray{}}}}};
        };
        entry("GET", "https://app.example.com/cb?" + jwt, {});
        entry("GET", "https://app.example.com/cb?" + opaque, {}, QJsonArray{QJsonObject{{"name", "Cookie"}, {"value", jwt + "=1; lang=en"}}});
        entry("POST", "https://app.example.com/hook", {{"mimeType", "application/x-www-form-urlencoded"}, {"text", opaque}});
        entry("POST", "https://app.example.com/rpc", {{"mimeType", "application/json"}, {"text", "{\"" + jwt + "\": 1, \"id\": 2}"}});
        const QJsonObject log{{"version", "1.2"}, {"creator", QJsonObject{{"name", "test"}, {"version", "1"}}}, {"entries", entries}};
        write(tmp.path() + "/disguise.har", QJsonDocument(QJsonObject{{"log", log}}).toJson());
        const QJsonObject r = call("web.import_har", {{"path", tmp.path() + "/disguise.har"}}, ctx).toObject();
        const QString ddir = c.derivedDir(r["derived"].toString());
        for (const QByteArray &data : {readAll(ddir + "/routes.json"), readAll(ddir + "/routes.md"), text(r), readAll(dir + "/custody.log")})
            CHECK(!data.contains(jwt.toUtf8()) && !data.contains(opaque.toUtf8()));
        const QJsonArray routes = jsonFile(ddir + "/routes.json")["routes"].toArray();
        const QJsonObject rpc = findIn(routes, [](const QJsonObject &o) { return o["path"].toString() == "/rpc"; });
        CHECK(rpc["body_keys"].toArray().contains("id"));   // ordinary names stay
        CHECK(rpc["body_keys"].toArray().size() == 2);
        const QJsonObject cb = findIn(routes, [](const QJsonObject &o) { return o["path"].toString() == "/cb"; });
        CHECK(cb["query_params"].toArray().size() == 2);
        CHECK(cb["auth"].toObject()["cookies"].toArray().contains("lang"));
        for (const QJsonValue &v : cb["query_params"].toArray()) CHECK(v.toString().contains("chars, fp "));
    }

    // --- credentials the secret rules do not know stay out of a bundle analysis --------------------------------------
    {
        const QByteArray js =
            "var cfg={apiUrl:\"https://svc:SvcPassw0rd77@api.example.com/v2?key=BundleQueryKey9\",login:{password:\"Hunter2Bundle\"}};"
            "fetch(\"/api/login?password=Hunter2Bundle\");fetch(\"https://api.example.com/v2/me?access_token=BundleQueryKey9\");\n"
            "var k=\"-----BEGIN PRIVATE KEY-----\\nMIIEvQIBADANBgkqhkiG9w0BAQEFAASCBKcwggSjAgEAAoIBAQC7PrivateKeyBodyX\\n-----END PRIVATE KEY-----\";\n";
        write(tmp.path() + "/in/creds.js", js);
        const QJsonObject r = call("web.bundle", {{"evidence", tmp.path() + "/in/creds.js"}}, ctx).toObject();
        const QString ddir = c.derivedDir(r["derived"].toString());
        for (const QByteArray &data : {readAll(ddir + "/bundle.json"), readAll(ddir + "/bundle.md"), text(r), readAll(dir + "/custody.log")})
            for (const char *s : {"SvcPassw0rd77", "BundleQueryKey9", "Hunter2Bundle", "PrivateKeyBodyX", "MIIEvQIBADAN"})
                if (data.contains(s)) { std::printf("FAIL the bundle analysis holds %s in clear\n", s); ++failures; }
        const QJsonObject doc = jsonFile(ddir + "/bundle.json");
        const QJsonObject key = findIn(doc["secrets"].toArray(), [](const QJsonObject &o) { return o["rule"].toString() == "private-key"; });
        CHECK(key["value"].toString().contains("chars, fp "));
        CHECK(key["line"].toInt() == 2);
        // the analysis still finds what it is for
        CHECK(doc["calls"].toArray().size() == 2);
        CHECK(findIn(doc["calls"].toArray(), [](const QJsonObject &o) { return o["arg"].toString().startsWith("/api/login?password="); })["line"].toInt() == 1);
        CHECK(!findIn(doc["config"].toArray(), [](const QJsonObject &o) { return o["key"].toString() == "apiUrl"; }).isEmpty());
    }

    // --- a failed artifact is never reused ---------------------------------------------------------------------------
    {
        write(tmp.path() + "/in/again.js", "fetch('/api/v9/again');\n");
        const QJsonObject first = call("web.bundle", {{"evidence", tmp.path() + "/in/again.js"}}, ctx).toObject();
        const QString ev = first["input"].toString();
        const QString scopeKey = c.derivedItem(first["derived"].toString())["scope_key"].toString();
        CHECK(!scopeKey.isEmpty());
        // a newer attempt with the same input and options that failed halfway
        const QString failedDir = c.beginDerived("bundle", {{"inputs", QJsonArray{ev}}, {"scope_key", scopeKey}, {"tool", "nebula"}});
        write(failedDir + "/bundle.json", "{\"half\": ");
        c.failDerived(failedDir, "stopped halfway", {}, "web");
        const QJsonObject again = call("web.bundle", {{"evidence", ev}}, ctx).toObject();
        CHECK(again["reused"].toBool());
        CHECK_EQ(again["derived"].toString(), first["derived"].toString());
        // only a failed attempt: the analysis runs again
        write(tmp.path() + "/in/fresh.js", "fetch('/api/v9/fresh');\n");
        const QString fresh = c.addEvidenceFile(tmp.path() + "/in/fresh.js", {}, "web")["id"].toString();
        const QString failed2 = c.beginDerived("bundle", {{"inputs", QJsonArray{fresh}}, {"scope_key", scopeKey}, {"tool", "nebula"}});
        c.failDerived(failed2, "stopped", {}, "web");
        const QJsonObject made = call("web.bundle", {{"evidence", fresh}}, ctx).toObject();
        CHECK(!made["reused"].toBool());
        CHECK_EQ(c.derivedItem(made["derived"].toString())["status"].toString(), "sealed");
        CHECK(c.derivedDir(made["derived"].toString()) != failed2);
        CHECK(c.verify()["ok"].toBool());

        // an artifact made by hand (derived.begin) is not this method's result, even with the same kind, input and file
        write(tmp.path() + "/in/hand.map", "{\"version\":3,\"sources\":[\"webpack:///./src/real.js\"],\"sourcesContent\":[\"real()\"],\"mappings\":\"\"}");
        const QString mapEv = c.addEvidenceFile(tmp.path() + "/in/hand.map", {}, "web")["id"].toString();
        const QJsonObject hand = call("derived.begin", {{"kind", "sourcemap"}, {"inputs", QJsonArray{mapEv}}, {"tool", "nebula"},
                                                        {"tool_version", NEBULA_VERSION}, {"command", "web.sourcemap evidence=" + mapEv}},
                                      ctx).toObject();
        write(QDir(c.dir()).absoluteFilePath(hand["dir"].toString()) + "/sources.json", "{\"sources\": [], \"written\": 99}");
        call("derived.seal", {{"id", hand["id"]}, {"summary", "made by hand"}}, ctx);
        const QJsonObject real = call("web.sourcemap", {{"evidence", mapEv}}, ctx).toObject();
        CHECK(!real["reused"].toBool());
        CHECK(real["written"].toInt() == 1);
        // nor is one another build of nebula made (its parsing or its redaction may differ)
        const QString other = c.beginDerived("sourcemap", {{"inputs", QJsonArray{mapEv}}, {"tool", "nebula"}, {"tool_version", NEBULA_VERSION},
                                                           {"build", "another-build"}, {"method", "web.sourcemap"},
                                                           {"command", "web.sourcemap evidence=" + mapEv}});
        write(other + "/sources.json", "{\"sources\": [], \"written\": 98}");
        c.sealDerived(other, {{"summary", "older build"}}, "web");
        const QJsonObject again2 = call("web.sourcemap", {{"evidence", mapEv}}, ctx).toObject();
        CHECK(again2["reused"].toBool());
        CHECK_EQ(again2["derived"].toString(), real["derived"].toString());
        CHECK(again2["written"].toInt() == 1);
    }

    // --- hostile input costs linear time -----------------------------------------------------------------------------
    {
        // thousands of sources with one name: each finds its free name at once
        QJsonArray sources, contents;
        for (int i = 0; i < 4000; ++i) {
            sources << "webpack:///./a.js";
            contents << QString("s(%1)").arg(i);
        }
        write(tmp.path() + "/in/same.map",
              QJsonDocument(QJsonObject{{"version", 3}, {"sources", sources}, {"sourcesContent", contents}, {"mappings", ""}}).toJson(QJsonDocument::Compact));
        QElapsedTimer t;
        t.start();
        const QJsonObject r = call("web.sourcemap", {{"evidence", tmp.path() + "/in/same.map"}}, ctx).toObject();
        CHECK(r["written"].toInt() == 4000);
        const QJsonArray list = jsonFile(c.derivedDir(r["derived"].toString()) + "/sources.json")["sources"].toArray();
        CHECK_EQ(list.last().toObject()["path"].toString(), "a~4000.js");
        CHECK(!jsonFile(c.derivedDir(r["derived"].toString()) + "/sources.json").contains("generated"));
        if (t.elapsed() > 20000) { std::printf("FAIL 4000 sources with one name took %lld ms\n", qint64(t.elapsed())); ++failures; }

        // a page of unclosed <script> tags followed by text that almost closes them
        QByteArray html = "<!doctype html><html>";
        for (int i = 0; i < 5000; ++i) html += "<script>";
        for (int i = 0; i < 100000; ++i) html += "</scrip";
        write(tmp.path() + "/in/unclosed.html", html);
        t.restart();
        const QJsonObject b = call("web.bundle", {{"evidence", tmp.path() + "/in/unclosed.html"}}, ctx).toObject();
        CHECK(b["inline_scripts"].toInt() == 5000);
        if (t.elapsed() > 20000) { std::printf("FAIL 5000 unclosed scripts took %lld ms\n", qint64(t.elapsed())); ++failures; }
    }

    // --- web.acquire refuses before it runs anything ---------------------------------------------------------------
    {
        const QString marker = tmp.path() + "/curl-ran";
        const bool posix = !QStandardPaths::findExecutable("sh").isEmpty();
#ifndef Q_OS_WIN
        if (posix) {
            write(tmp.path() + "/bin/fake_curl", "#!/bin/sh\ntouch '" + marker.toUtf8() + "'\necho '{}'\n");
            QFile::setPermissions(tmp.path() + "/bin/fake_curl", QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
            write(Paths::configDir() + "/forensics.json", QJsonDocument(QJsonObject{{"tools", QJsonObject{{"curl", tmp.path() + "/bin/fake_curl"}}}}).toJson());
        }
#endif
        const int runsBefore = countAction(c, "tool.run");
        // each attempt is one custody entry: "refused" for the case's rules (scope, credentials in the URL), "error"
        // for a request that cannot be made as given
        const auto attempt = [&](const QJsonObject &params, const QString &needle, const QString &outcome) {
            const qsizetype before = c.custody(0).size();
            QString err;
            try {
                call("web.acquire", params, ctx);
            } catch (const Error &e) {
                err = e.message();
            }
            const QString what = QString::fromUtf8(QJsonDocument(params).toJson(QJsonDocument::Compact));
            if (err.isEmpty() || !err.contains(QRegularExpression(needle)) || lastOutcome(c) != outcome || c.custody(0).size() < before + 1) {
                std::printf("FAIL %s: error [%s], outcome %s (want %s, /%s/)\n", qPrintable(what), qPrintable(err), qPrintable(lastOutcome(c)),
                            qPrintable(outcome), qPrintable(needle));
                ++failures;
            }
        };
        attempt({{"url", "https://not-in-scope.example.org/x"}}, "out of scope", "refused");
        attempt({{"url", "file:///etc/passwd"}}, "http:// or https://", "refused");
        attempt({{"url", "ftp://app.example.com/x"}}, "http:// or https://", "refused");
        attempt({{"url", "https://user:pw@app.example.com/"}}, "not in the URL", "refused");
        // URLs that name an in-scope host but lead elsewhere, and addresses that only some tools read as 127.0.0.1
        for (const char *u : {"http://app.example.com:pw@evil.invalid/", "http://app.example.com@evil.invalid/", "http://evil.invalid#@app.example.com/",
                              "http://evil.invalid?@app.example.com/", "http://evil.invalid\\@app.example.com/", "http://app.example.com.evil.invalid/",
                              "http://evil.invalid/.app.example.com", "http://evil.invalid%40app.example.com/", "http://evil.invalid%2523@app.example.com/",
                              "HTTP://APP.EXAMPLE.COM.evil.invalid/", "http://app.example.com\t.evil.invalid/", "http://0x7f.0.0.1/", "http://2130706433/",
                              "http://127.1/", "http://017.0.0.1/"})
            attempt({{"url", QString::fromUtf8(u)}}, "scope|credentials", "refused");
        // a Host header is a target too
        attempt({{"url", "https://app.example.com/"}, {"headers", QJsonArray{"Host: evil.example.org"}}}, "out of scope", "refused");
        attempt({{"url", "https://app.example.com/"}, {"headers", QJsonArray{"Host: app.example.com@evil.example.org"}}}, "Host header", "refused");
        attempt({{"url", "https://app.example.com/"}, {"headers", QJsonArray{"Host: *.example.com"}}}, "Host header", "refused");
        attempt({{"url", "https://app.example.com/"}, {"headers", QJsonArray{"Host: 2130706433"}}}, "Host header", "refused");
        attempt({{"url", "https://app.example.com/"}, {"headers", QJsonArray{"X-A: b\r\nX-B: c"}}}, "line break", "error");
        attempt({{"url", "https://app.example.com/"}, {"headers", QJsonArray{"no colon here"}}}, "Name: value", "error");
        attempt({{"url", "https://app.example.com/"}, {"headers", QJsonArray{QString("X-A: b") + QChar(1)}}}, "control character", "error");
        // a header without a value makes curl send none: the record would say otherwise
        attempt({{"url", "https://app.example.com/"}, {"headers", QJsonArray{"User-Agent:"}}}, "no value", "error");
        attempt({{"url", "https://app.example.com/"}, {"headers", QJsonArray{"Accept:  "}}}, "no value", "error");
        attempt({{"url", "https://app.example.com/"}, {"user_agent", "agent-a"}, {"headers", QJsonArray{"user-agent: agent-b"}}}, "User-Agent once", "error");
        // a proxy is a target: in scope, no credentials in it, host and port only
        attempt({{"url", "https://app.example.com/"}, {"proxy", "http://proxy.evil.example.org:8080"}}, "out of scope", "refused");
        attempt({{"url", "https://app.example.com/"}, {"proxy", "http://u:pw@127.0.0.1:8080"}}, "user info", "refused");
        attempt({{"url", "https://app.example.com/"}, {"proxy", "socks5://127.0.0.1:1080"}}, "host:port", "error");
        attempt({{"url", "https://app.example.com/"}, {"proxy", "http://127.0.0.1"}}, "host:port", "error");
        // a headers file is read only when it is a regular file, and only so much of it
        write(tmp.path() + "/big-headers.txt", "X-Big: " + QByteArray(70 * 1024, 'a') + "\n");
        attempt({{"url", "https://app.example.com/"}, {"headers_file", tmp.path() + "/big-headers.txt"}}, "larger than", "error");
        attempt({{"url", "https://app.example.com/"}, {"headers_file", tmp.path()}}, "not a regular file", "error");
        if (QFileInfo::exists("/dev/zero")) attempt({{"url", "https://app.example.com/"}, {"headers_file", "/dev/zero"}}, "not a regular file", "error");
        CHECK(countAction(c, "tool.run") == runsBefore);
        CHECK(!QFileInfo::exists(marker));
        // the scope comes before the tool: a broken curl override is reported only for a target that may be reached
        write(Paths::configDir() + "/forensics.json", QJsonDocument(QJsonObject{{"tools", QJsonObject{{"curl", tmp.path() + "/bin/missing-curl"}}}}).toJson());
        attempt({{"url", "https://evil.example.org/"}}, "out of scope", "refused");
        attempt({{"url", "https://app.example.com/"}}, "missing-curl", "error");
        CHECK(countAction(c, "tool.run") == runsBefore);
        write(Paths::configDir() + "/forensics.json", "{\"tools\": {}}");
        if (!posix) std::printf("skip: no POSIX shell for the fake curl (the refusals were still checked against the custody log)\n");
    }

    // --- web.acquire against a local server -----------------------------------------------------------------------
    const QString python = QStandardPaths::findExecutable("python3");
    const QString curl = QStandardPaths::findExecutable("curl");
    if (python.isEmpty() || curl.isEmpty()) {
        std::printf("skip: live acquisition needs python3 and curl\n");
    } else {
        const QString www = tmp.path() + "/www";
        QDir().mkpath(www + "/sub");
        QFile::copy(fx + "/app.min.js", www + "/app.js");
        write(www + "/sub/index.html", "<html><script src=\"/app.js\"></script></html>\n");
        write(www + "/head", "named like a file curl writes\n");
        QTcpServer probe;
        probe.listen(QHostAddress::LocalHost, 0);
        const quint16 port = probe.serverPort();
        probe.close();
        QProcess server;
        server.setProgram(python);
        server.setArguments({"-I", "-m", "http.server", QString::number(port), "--bind", "127.0.0.1", "--directory", www});
        server.setStandardOutputFile(QProcess::nullDevice());
        server.setStandardErrorFile(QProcess::nullDevice());
        server.start();
        bool up = false;
        QElapsedTimer t;
        t.start();
        while (!up && t.elapsed() < 10000) {
            QTcpSocket s;
            s.connectToHost(QHostAddress::LocalHost, port);
            up = s.waitForConnected(300);
            if (!up) QThread::msleep(100);
        }
        if (!up) {
            std::printf("skip: the local http.server did not start\n");
        } else {
            const QString base = QString("http://127.0.0.1:%1").arg(port);

            // lab run 3: a request goes only to an address the case has observed; anything else is a lead, refused and
            // recorded until a scope rule allows leads. The lab's site: robots.txt Disallow lines and a comment were
            // turned into requests on the lead's order.
            {
                // the root is a page of its own (http.server would list the folder: links to every file)
                write(www + "/index.html", "<html><body><a href=\"lab/index.html\">Lab</a></body></html>\n");
                QDir().mkpath(www + "/lab/api/v1/users");
                QDir().mkpath(www + "/admin");
                QDir().mkpath(www + "/internal");
                write(www + "/lab/index.html", "<html><body><a href=\"/lab/linked\">Linked</a> <a href=\"/sub\">Old</a>\n"
                                              "<form action=\"search\" method=\"get\"></form>\n<!-- debug console: /internal/debug -->\n"
                                              "<script src=\"/lab/lab.js\"></script></body></html>\n");
                write(www + "/robots.txt", ("User-agent: *\nDisallow: /admin/\nDisallow: /internal/\nSitemap: " + base + "/lab/map.xml\n").toUtf8());
                write(www + "/lab/map.xml", ("<?xml version=\"1.0\"?><urlset><url><loc>" + base + "/lab/from-sitemap</loc></url></urlset>\n").toUtf8());
                write(www + "/lab/lab.js", "function getUser(n){return fetch(\"/lab/api/v1/users/\"+n)}\ngetUser(7);\n"
                                          "function exportAs(f){return fetch(\"/lab/api/v1/export?format=\"+f)}\nexportAs(\"csv\");\n"
                                          "fetch(\"/lab/api/v1/orders\");\nvar hidden = \"/lab/api/v1/hidden\";\n");
                for (const char *f : {"/lab/linked", "/lab/search", "/lab/from-sitemap", "/lab/api/v1/users/7", "/lab/api/v1/users/86420",
                                      "/lab/api/v1/orders", "/lab/api/v1/hidden", "/lab/api/v1/export", "/admin/index.html", "/internal/debug"})
                    write(www + f, "{}\n");
                const auto lead = [&](const QString &url, const QString &needle = "is a lead") {
                    QString err;
                    try {
                        call("web.acquire", {{"url", url}}, ctx);
                    } catch (const Refused &e) {
                        err = e.message();
                    } catch (const Error &e) {
                        err = "error: " + e.message();
                    }
                    if (!err.contains(needle) || (needle == "is a lead" && !err.contains("Leads may be requested")) || lastOutcome(c) != "refused") {
                        std::printf("FAIL %s: [%s] (outcome %s), want a refusal [%s]\n", qPrintable(url), qPrintable(err), qPrintable(lastOutcome(c)), qPrintable(needle));
                        ++failures;
                    }
                };
                const auto observed = [&](const QString &url) {
                    try {
                        return call("web.acquire", {{"url", url}}, ctx).toObject();
                    } catch (const Error &e) {
                        std::printf("FAIL %s: %s\n", qPrintable(url), qPrintable(e.message()));
                        ++failures;
                        return QJsonObject();
                    }
                };
                const int acquiredBefore = countAction(c, "tool.run");
                lead(base + "/admin/");
                lead(base + "/internal/debug");
                CHECK(countAction(c, "tool.run") == acquiredBefore);   // nothing was sent
                // the root and the well-known files of an in-scope host
                CHECK(observed(base + "/")["http"].toObject()["status"].toInt() == 200);
                CHECK(observed(base + "/robots.txt")["http"].toObject()["status"].toInt() == 200);
                CHECK_EQ(Web::observedBasis(c, QUrl(base + "/.well-known/security.txt")), "a standard well-known file of an in-scope host");
                CHECK(Web::observedBasis(c, QUrl(base + "/?debug=1")).isEmpty());
                // Disallow lines name paths, never links; the Sitemap line is a link, and so are the sitemap's entries
                lead(base + "/admin/");
                lead(base + "/internal/");
                CHECK(observed(base + "/lab/map.xml")["http"].toObject()["status"].toInt() == 200);
                CHECK(observed(base + "/lab/from-sitemap")["http"].toObject()["status"].toInt() == 200);
                // a page's links, forms and scripts, resolved against the page; a comment is a lead
                lead(base + "/lab/linked");
                CHECK(observed(base + "/lab/index.html")["http"].toObject()["status"].toInt() == 200);
                CHECK(observed(base + "/lab/linked")["http"].toObject()["status"].toInt() == 200);
                CHECK_EQ(Web::observedBasis(c, QUrl(base + "/lab/search")).left(10), "a link of ");
                CHECK(observed(base + "/lab/lab.js")["http"].toObject()["status"].toInt() == 200);
                lead(base + "/internal/debug");
                // a redirect's Location is observed once the redirect is acquired
                lead(base + "/sub/");
                CHECK(observed(base + "/sub")["http"].toObject()["status"].toInt() == 301);
                CHECK(Web::observedBasis(c, QUrl(base + "/sub/")).startsWith("the redirect of "));
                // what a bundle's code requests: once web.bundle has labelled it, and only with values something acquired shows
                lead(base + "/lab/api/v1/orders");
                QString labJs;
                for (const QJsonValue &v : c.evidence())
                    if (v.toObject()["name"].toString() == "lab.js") labJs = v.toObject()["id"].toString();
                const QJsonObject bundle = call("web.bundle", {{"evidence", labJs}}, ctx).toObject();
                QStringList requests;
                for (const QJsonValue &v : bundle["to_request"].toArray()) requests << v.toObject()["request"].toString();
                CHECK(requests.contains(base + "/lab/api/v1/users/{n}") && requests.contains(base + "/lab/api/v1/orders"));
                CHECK(observed(base + "/lab/api/v1/orders")["http"].toObject()["status"].toInt() == 200);
                CHECK(observed(base + "/lab/api/v1/users/7")["http"].toObject()["status"].toInt() == 200);
                lead(base + "/lab/api/v1/users/86420", "does not appear in anything the case acquired");
                lead(base + "/lab/api/v1/users/..", "is a lead");
                lead(base + "/lab/api/v1/users/7/orders");
                lead(base + "/lab/api/v1/orders?all=1");
                CHECK(observed(base + "/lab/api/v1/export?format=csv")["http"].toObject()["status"].toInt() == 200);
                lead(base + "/lab/api/v1/export?format=docx", "does not appear in anything the case acquired");
                lead(base + "/lab/api/v1/hidden");   // a string no call requests
                // a bundle of a file the team added by hand (not what the target served) shows no request of the client
                write(tmp.path() + "/hand.js", "fetch('/lab/api/v1/hidden');\n");
                const QString handJs = call("evidence.add", {{"path", tmp.path() + "/hand.js"}, {"source", base + "/lab/hand.js"}}, ctx).toObject()["id"].toString();
                CHECK(call("web.bundle", {{"evidence", handJs}}, ctx).toObject()["to_request"].toArray().size() == 1);
                lead(base + "/lab/api/v1/hidden");
                // a sealed bundle that changed is not read: the case cannot be talked into a lead by editing a record
                QString bundleFile;
                for (const QJsonValue &v : c.derived())
                    if (v.toObject()["method"].toString() == "web.bundle" && v.toObject()["inputs"].toArray().contains(labJs))
                        bundleFile = c.derivedDir(v.toObject()["id"].toString()) + "/bundle.json";
                const QByteArray sealed = readAll(bundleFile);
                QJsonObject forged = QJsonDocument::fromJson(sealed).object();
                QJsonArray rows = forged["to_request"].toArray();
                rows << QJsonObject{{"request", base + "/lab/api/v1/hidden"}, {"call", "fetch"}};
                forged["to_request"] = rows;
                write(bundleFile, QJsonDocument(forged).toJson());
                lead(base + "/lab/api/v1/hidden", "changed since it was sealed");
                lead(base + "/lab/api/v1/orders?all=1", "changed since it was sealed");
                write(bundleFile, sealed);
                // a route inventory of what a browser requested: its GET routes, with a value the HAR shows
                write(tmp.path() + "/lab.har", QJsonDocument(QJsonObject{{"log", QJsonObject{{"version", "1.2"}, {"creator", QJsonObject{{"name", "lab"}, {"version", "1"}}},
                    {"entries", QJsonArray{QJsonObject{{"startedDateTime", "2026-12-18T10:00:00Z"},
                                                       {"request", QJsonObject{{"method", "GET"}, {"url", base + "/lab/api/v1/items/41?view=full"}, {"headers", QJsonArray{}}}},
                                                       {"response", QJsonObject{{"status", 200}, {"headers", QJsonArray{}}, {"content", QJsonObject{{"mimeType", "application/json"}}}}}}}}}}}).toJson());
                lead(base + "/lab/api/v1/items/41?view=full");
                // a HAR the team adds as a plain file shows no request of the client; one imported as a capture does
                const QString plainHar = call("evidence.add", {{"path", tmp.path() + "/lab.har"}, {"description", "a HAR as a plain file"}}, ctx).toObject()["id"].toString();
                call("web.routes", {{"evidence", plainHar}}, ctx);
                CHECK(Web::observedBasis(c, QUrl(base + "/lab/api/v1/items/41?view=full")).isEmpty());
                write(tmp.path() + "/lab2.har", readAll(tmp.path() + "/lab.har") + "\n");
                call("web.import_har", {{"path", tmp.path() + "/lab2.har"}, {"description", "the lab browser session"}}, ctx);
                CHECK_EQ(Web::observedBasis(c, QUrl(base + "/lab/api/v1/items/41?view=full")).left(16), "route inventory ");
                CHECK(!Web::observedBasis(c, QUrl(base + "/lab/api/v1/items/41")).isEmpty());
                CHECK(Web::observedBasis(c, QUrl(base + "/lab/api/v1/items/86421")).isEmpty());
                CHECK(Web::observedBasis(c, QUrl(base + "/lab/api/v1/items/41?debug=1")).isEmpty());
                // a Host header picks the site the request reaches: a root there, a lead there
                CHECK(observed(base + "/lab/linked").contains("evidence"));
                QString hostErr;
                try {
                    call("web.acquire", {{"url", base + "/lab/linked"}, {"headers", QJsonArray{QString("Host: app.example.com:%1").arg(port)}}}, ctx);
                } catch (const Refused &e) {
                    hostErr = e.message();
                }
                CHECK(hostErr.contains("http://app.example.com:" + QString::number(port) + "/lab/linked is a lead"));
                // only the examiner, or the lead with the examiner's approval, allows leads; then they go out, recorded
                Ctx leadCtx = ctx;
                leadCtx.actor = "lead";
                CHECK_THROWS(call("case.scope", {{"add_rules", "Leads may be requested: the robots.txt paths"}}, leadCtx), "part of the authorization");
                lead(base + "/admin/");
                scope({{"add_rules", "Leads may be requested: the paths robots.txt disallows and the comment's debug console, GET only"}});
                CHECK(observed(base + "/admin/")["http"].toObject()["status"].toInt() == 200);
                CHECK(observed(base + "/internal/debug")["http"].toObject()["status"].toInt() == 200);
                CHECK_THROWS(call("web.acquire", {{"url", "https://not-in-scope.example.org/admin/"}}, ctx), "out of scope");
                CHECK(c.verify(false)["ok"].toBool());
                // the rest of this test requests what it needs, under that rule
            }

            write(tmp.path() + "/secret-headers.txt",
                  "Authorization: Bearer AcquireSecretToken123\nX-Api-Key: AcquireKeyValue456\nX-Custom-Thing: AcquireOddHeader789\n"
                  "Cookie: sid=AcquireCookie321; lang=en\n");
            const QJsonObject r = call("web.acquire", {{"url", base + "/app.js"},
                                                       {"headers", QJsonArray{"Accept: text/javascript, */*", QString("Host: 127.0.0.1:%1").arg(port)}},
                                                       {"headers_file", tmp.path() + "/secret-headers.txt"}, {"description", "the bundle"}},
                                       ctx).toObject();
            const QJsonObject ev = r["evidence"].toObject();
            const QJsonObject http = r["http"].toObject();
            CHECK(http["status"].toInt() == 200);
            CHECK_EQ(http["remote_ip"].toString(), "127.0.0.1");
            // http.server's type for .js: Windows' registry may name the older one
            CHECK(QStringList({"text/javascript", "application/javascript"}).contains(http["content_type"].toString()));
            CHECK(http["size"].toInt() == readAll(fx + "/app.min.js").size());
            CHECK(http["headers"].toObject().contains("server"));
            CHECK(http["timings"].toObject().contains("total"));
            CHECK_EQ(http["request_headers"].toObject()["accept"].toString(), "text/javascript, */*");
            CHECK(http["request_headers"].toObject()["authorization"].toString().startsWith("Bearer Acqu…"));
            CHECK_EQ(http["request_headers"].toObject()["host"].toString(), QString("127.0.0.1:%1").arg(port));
            // a header of the caller's choosing may hold a credential under any name: only plain headers stay readable
            CHECK(http["request_headers"].toObject()["x-custom-thing"].toString().contains("chars, fp "));
            CHECK(http["request_headers"].toObject()["cookie"].toString().startsWith("sid="));
            // the original is byte for byte what the server sent; the body may equal an earlier copy of the same file
            CHECK_EQ(ev["sha256"].toString(), hashFile(fx + "/app.min.js")["sha256"].toString());
            const QJsonObject headEv = c.evidenceItem(r["headers_evidence"].toString());
            CHECK_EQ(headEv["parent"].toString(), ev["id"].toString());
            CHECK(readAll(c.evidenceFile(headEv["id"].toString())).startsWith("HTTP/1."));
            CHECK(headEv["http"].toObject()["status"].toInt() == 200);
            // anywhere in the case: custody, records (hidden files included), derived files
            checkNowhere(dir, {"AcquireSecretToken123", "AcquireKeyValue456", "AcquireOddHeader789", "AcquireCookie321"}, "request headers");
            CHECK(!text(r).contains("AcquireSecretToken123"));
            CHECK(countAction(c, "tool.run") >= 1);

            // a fresh body: evidence of its own, named from the URL, with the http record
            const QJsonObject page = call("web.acquire", {{"url", base + "/sub/"}}, ctx).toObject();
            const QJsonObject pageEv = c.evidenceItem(page["evidence"].toObject()["id"].toString());
            CHECK_EQ(pageEv["name"].toString(), "index.html");
            CHECK_EQ(pageEv["method"].toString(), "http get (curl)");
            CHECK_EQ(pageEv["tool"].toString(), "curl");
            CHECK_EQ(pageEv["source"].toString(), base + "/sub/");
            CHECK(pageEv["http"].toObject()["status"].toInt() == 200);
            // web.bundle resolves the page's scripts against where it came from
            const QJsonObject pb = call("web.bundle", {{"evidence", pageEv["id"]}}, ctx).toObject();
            CHECK_EQ(pb["scripts"].toArray()[0].toObject()["absolute"].toString(), base + "/app.js");
            CHECK(pb["scripts"].toArray()[0].toObject()["in_scope"].toBool());

            // lab run 2, A: what a served bundle's own code requests is on web.bundle's list, and web.acquire takes it as is
            QDir().mkpath(www + "/api");
            write(www + "/api/x", "{\"orders\": []}\n");
            write(www + "/client.js", "function load(){return fetch('/api/x').then(function(r){return r.json()})}\n");
            const QJsonObject client = call("web.acquire", {{"url", base + "/client.js"}}, ctx).toObject();
            const QJsonObject cb = call("web.bundle", {{"evidence", client["evidence"].toObject()["id"]}}, ctx).toObject();
            CHECK(cb["to_request"].toArray().size() == 1);
            const QString observedUrl = cb["to_request"][0].toObject()["request"].toString();
            CHECK_EQ(observedUrl, base + "/api/x");
            const QJsonObject apiX = call("web.acquire", {{"url", observedUrl}}, ctx).toObject();
            CHECK(apiX["http"].toObject()["status"].toInt() == 200);

            // a redirect is reported, not followed
            const QJsonObject redir = call("web.acquire", {{"url", base + "/sub"}}, ctx).toObject();
            CHECK(redir["http"].toObject()["status"].toInt() == 301);
            CHECK_EQ(redir["redirect"].toObject()["location"].toString(), base + "/sub/");
            CHECK(redir["redirect"].toObject()["in_scope"].toBool());

            // what curl fetched is the URL the scope check normalized: lowercase scheme, no fragment; and a Host header goes
            // out as the host it was checked as
            scope({{"add_hosts", QJsonArray{"localhost"}}});
            const QJsonObject norm = call("web.acquire", {{"url", QString("HTTP://127.0.0.1:%1/app.js#Fragment").arg(port)},
                                                          {"headers", QJsonArray{QString("Host: LOCALHOST:%1").arg(port)}}},
                                          ctx).toObject();
            scope({{"remove_hosts", QJsonArray{"localhost"}}});
            CHECK_EQ(norm["http"].toObject()["url"].toString(), base + "/app.js");
            CHECK(norm["http"].toObject()["status"].toInt() == 200);
            CHECK_EQ(norm["http"].toObject()["request_headers"].toObject()["host"].toString(), QString("localhost:%1").arg(port));
            CHECK(lastCommand(c).endsWith("--url " + base + "/app.js"));
            // a token in the query reaches the server and nothing else: not the records, the custody log or the result
            const QJsonObject q = call("web.acquire", {{"url", base + "/app.js?access_token=QueryTokenSecret77&v=1"}}, ctx).toObject();
            CHECK(q["http"].toObject()["status"].toInt() == 200);
            CHECK(q["http"].toObject()["url"].toString().startsWith(base + "/app.js?access_token="));
            CHECK(!text(q).contains("QueryTokenSecret77"));
            checkNowhere(dir, {"QueryTokenSecret77"}, "query token");
            // a path segment that is a credential does not name the evidence
            write(www + "/eyJhbGciOiJIUzI1NiJ9.eyJyZXNldCI6InBhdGgifQ.UGF0aFNlZ21lbnRTaWc", "reset page\n");
            const QJsonObject seg = call("web.acquire", {{"url", base + "/eyJhbGciOiJIUzI1NiJ9.eyJyZXNldCI6InBhdGgifQ.UGF0aFNlZ21lbnRTaWc"}}, ctx).toObject();
            CHECK_EQ(seg["evidence"].toObject()["name"].toString(), "response");
            checkNowhere(dir, {"UGF0aFNlZ21lbnRTaWc"}, "path token");

            // a URL named like curl's own output files still lands as its own evidence
            const QJsonObject head = call("web.acquire", {{"url", base + "/head"}}, ctx).toObject();
            CHECK_EQ(head["evidence"].toObject()["name"].toString(), "head");
            CHECK(readAll(c.evidenceFile(head["evidence"].toObject()["id"].toString())) == "named like a file curl writes\n");
            CHECK_THROWS(call("web.acquire", {{"url", base + "/"}, {"user_agent", "x\r\nX-Injected: 1"}}, ctx), "line break");

            // the URL as fetched stays readable in the record (page=2 is page=2), and the request as curl sent it is
            // evidence of its own: its request line, and curl's own User-Agent and Accept, which no parameter named
            const QJsonObject paged = call("web.acquire", {{"url", base + "/app.js?page=2&sort=name"}}, ctx).toObject();
            CHECK_EQ(paged["http"].toObject()["url"].toString(), base + "/app.js?page=2&sort=name");
            CHECK_EQ(paged["url"].toString(), base + "/app.js?page=2&sort=name");
            CHECK(paged["http"].toObject()["user_agent"].toString().startsWith("curl/"));
            CHECK_EQ(paged["http"].toObject()["request_headers"].toObject()["accept"].toString(), "*/*");
            CHECK_EQ(paged["http"].toObject()["request_line"].toString(), "GET /app.js?page=2&sort=name HTTP/1.1");
            CHECK_EQ(paged["http"].toObject()["request_from"].toString(), "curl -v");
            const QJsonObject pagedReq = c.evidenceItem(paged["request_evidence"].toString());
            CHECK_EQ(pagedReq["source"].toString(), base + "/app.js?page=2&sort=name");
            const QByteArray reqText = readAll(c.evidenceFile(pagedReq["id"].toString()));
            CHECK(reqText.startsWith("GET /app.js?page=2&sort=name HTTP/1.1\r\n"));
            CHECK(reqText.contains("\r\nUser-Agent: curl/") && reqText.endsWith("\r\n\r\n"));
            // the body is the same bytes as the first app.js: one original, whose record lists this acquisition too
            CHECK(paged["evidence"].toObject()["duplicate"].toBool());
            const QJsonArray appAcq = c.evidenceItem(paged["evidence"].toObject()["id"].toString())["acquisitions"].toArray();
            CHECK(!appAcq.isEmpty() && appAcq.last().toObject()["source"].toString() == base + "/app.js?page=2&sort=name");
            // user_agent= is what the record shows because it is what curl sent
            const QJsonObject ua = call("web.acquire", {{"url", base + "/app.js"}, {"user_agent", "LabAgent/1.0"}}, ctx).toObject();
            CHECK_EQ(ua["http"].toObject()["user_agent"].toString(), "LabAgent/1.0");

            // an answer that is not a success is named for what it is, and identical error pages from other URLs keep
            // each URL's own record: its request, its headers and its entry in the body's acquisitions
            const QJsonObject sitemap = call("web.acquire", {{"url", base + "/sitemap.xml"}}, ctx).toObject();
            CHECK(sitemap["http"].toObject()["status"].toInt() == 404);
            CHECK_EQ(sitemap["name"].toString(), "404 sitemap.xml");
            CHECK_EQ(sitemap["evidence"].toObject()["name"].toString(), "404 sitemap.xml");
            CHECK(c.evidenceItem(sitemap["evidence"].toObject()["id"].toString())["description"].toString().contains("(HTTP 404)"));
            const QJsonObject sectxt = call("web.acquire", {{"url", base + "/.well-known/security.txt"}}, ctx).toObject();
            CHECK_EQ(sectxt["name"].toString(), "404 security.txt");
            CHECK(sectxt["evidence"].toObject()["duplicate"].toBool());
            CHECK_EQ(sectxt["evidence"].toObject()["id"].toString(), sitemap["evidence"].toObject()["id"].toString());
            CHECK_EQ(sectxt["evidence"].toObject()["acquired_as"].toString(), "404 security.txt");
            const QJsonObject secReq = c.evidenceItem(sectxt["request_evidence"].toString());
            CHECK(secReq["id"].toString() != sitemap["request_evidence"].toString());
            CHECK_EQ(secReq["source"].toString(), base + "/.well-known/security.txt");
            CHECK_EQ(secReq["name"].toString(), "404 security.txt.request.txt");
            CHECK(readAll(c.evidenceFile(secReq["id"].toString())).startsWith("GET /.well-known/security.txt HTTP/1.1\r\n"));
            const QJsonObject notFound = c.evidenceItem(sitemap["evidence"].toObject()["id"].toString());
            const QJsonObject lastAcq = notFound["acquisitions"].toArray().last().toObject();
            CHECK_EQ(lastAcq["source"].toString(), base + "/.well-known/security.txt");
            CHECK_EQ(lastAcq["name"].toString(), "404 security.txt");
            CHECK(lastAcq["http"].toObject()["status"].toInt() == 404);

            // a session id in a path parameter, an opaque reset token in the path: neither names evidence, and the
            // records, the result and the file names show them masked
            write(www + "/cart.do", "cart\n");
            const QJsonObject cart = call("web.acquire", {{"url", base + "/shop/cart.do;jsessionid=8F3A2B1C9D4E5F60718293A4B5C6D7E8"}}, ctx).toObject();
            CHECK(cart["name"].toString().endsWith("cart.do"));
            CHECK(cart["url"].toString().startsWith(base + "/shop/cart.do;jsessionid=8F3A…"));
            checkNowhere(dir, {"8F3A2B1C9D4E5F60718293A4B5C6D7E8"}, "path parameter");
            CHECK(!text(cart).contains("8F3A2B1C9D4E5F60718293A4B5C6D7E8"));
            const QJsonObject reset = call("web.acquire", {{"url", base + "/password/reset/Zq7RkT9vXw2mLp4sN8bYc3Hd6FgQ"}}, ctx).toObject();
            CHECK_EQ(reset["name"].toString(), "404 response.html");   // the extension from the content type
            CHECK(!text(reset).contains("Zq7RkT9vXw2mLp4sN8bYc3Hd6FgQ"));
            for (const QString &id : {reset["evidence"].toObject()["id"].toString(), reset["request_evidence"].toString(), reset["headers_evidence"].toString()}) {
                CHECK(!readAll(QFileInfo(c.evidenceFile(id)).absolutePath() + "/.evidence.json").contains("Zq7RkT9vXw2mLp4sN8bYc3Hd6FgQ"));
                CHECK(!readAll(c.evidenceFile(id)).contains("Zq7RkT9vXw2mLp4sN8bYc3Hd6FgQ"));
            }
            for (QDirIterator it(dir, QDir::Files | QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot, QDirIterator::Subdirectories); it.hasNext();)
                CHECK(!it.next().contains("Zq7RkT9vXw2mLp4sN8bYc3Hd6FgQ"));

            // a long name in another script fits the file system in bytes: the body, its request and its headers are
            // all acquired, under a shortened name
            const QString longName = QString(122, QChar(0x0436));   // 244 bytes of UTF-8
            write(www + "/" + longName, "long name\n");
            const QJsonObject lng = call("web.acquire", {{"url", base + "/" + longName}}, ctx).toObject();
            CHECK(lng["http"].toObject()["status"].toInt() == 200);
            CHECK(lng["name"].toString().toUtf8().size() <= 200);
            CHECK(lng["name"].toString().startsWith(QString(10, QChar(0x0436))));
            CHECK(!lng["headers_evidence"].toString().isEmpty() && !lng["request_evidence"].toString().isEmpty());
            CHECK(readAll(c.evidenceFile(lng["evidence"].toObject()["id"].toString())) == "long name\n");

            // a proxy the environment names is never used: the request goes to the host that was checked
            QTcpServer trap;
            trap.listen(QHostAddress::LocalHost, 0);
            const QByteArray trapUrl = QString("http://127.0.0.1:%1").arg(trap.serverPort()).toUtf8();
            for (const char *v : {"http_proxy", "HTTP_PROXY", "ALL_PROXY", "all_proxy"}) qputenv(v, trapUrl);
            QJsonObject direct;
            try {
                direct = call("web.acquire", {{"url", base + "/app.js"}}, ctx).toObject();
            } catch (const Error &e) {
                std::printf("FAIL the acquisition with a proxy in the environment: %s\n", qPrintable(e.message()));
                ++failures;
            }
            for (const char *v : {"http_proxy", "HTTP_PROXY", "ALL_PROXY", "all_proxy"}) qunsetenv(v);
            CHECK(!trap.waitForNewConnection(200));
            CHECK(direct["http"].toObject()["status"].toInt() == 200);
            CHECK(!direct["http"].toObject()["proxy_used"].toBool());
            CHECK(lastCommand(c).contains("--noproxy '*'"));
            // a proxy the caller names, in scope, is used and recorded by name
            const QJsonObject proxied = call("web.acquire", {{"url", base + "/app.js"}, {"proxy", base}}, ctx).toObject();
            const QJsonObject ph = proxied["http"].toObject();
            CHECK(ph["proxy_used"].toBool());
            CHECK_EQ(ph["proxy"].toString(), base);
            CHECK_EQ(ph["request_line"].toString(), "GET " + base + "/app.js HTTP/1.1");
            CHECK(c.evidenceItem(proxied["request_evidence"].toString())["acquired_from"].toString().contains("via proxy 127.0.0.1:" + QString::number(port)));
            CHECK(ph["status"].toInt() == 200 || proxied["name"].toString() == QString::number(ph["status"].toInt()) + " app.js");

            // nothing listens on port 1: the failure is an error, and no evidence is made
            const int before = c.evidence().size();
            CHECK_THROWS(call("web.acquire", {{"url", "http://127.0.0.1:1/"}}, ctx), "curl could not fetch");
            CHECK(c.evidence().size() == before);
            CHECK(c.verify()["ok"].toBool());
        }
        server.kill();
        server.waitForFinished(3000);
    }

    // --- the whole case: credentials only in the originals ------------------------------------------------------------
    {
        const QString evidenceRoot = QDir(dir + "/evidence").canonicalPath() + "/";
        QList<QByteArray> needles;
        for (const char *s : kSecrets) needles << s;
        for (QDirIterator it(dir, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories); it.hasNext();) {
            const QString f = QFileInfo(it.next()).canonicalFilePath();
            const QString name = QFileInfo(f).fileName();
            // an original as acquired, a source recovered from a map, a map extracted from a bundle: the evidence's content
            if ((f.startsWith(evidenceRoot) && !name.startsWith('.')) || f.contains("/sources/") || name == "inline.map") continue;
            const QByteArray data = readAll(f);
            for (const QByteArray &n : needles)
                if (data.contains(n)) { std::printf("FAIL %s holds %s in clear\n", qPrintable(f), n.constData()); ++failures; }
        }
        CHECK(c.verify()["ok"].toBool());
    }

    std::printf(failures ? "%d failure(s)\n" : "ok\n", failures);
    return failures ? 1 : 0;
}
