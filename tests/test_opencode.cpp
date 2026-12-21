// opencode 2 as nebula runs it: session ids, the OSC 7501 state reports its TUI writes (checked against the exact
// sequences a real opencode 2.5.1 TUI wrote), model references, the command lines that start and restore a pane, the
// opencode-start helper (run for real through nebula-fx with a stand-in opencode), the global integration (opencode's
// config in a throw-away HOME) and the MCP bridge's caller when a shared opencode service names it in params._meta.
#include "forensics/case.h"
#include "forensics/fx.h"
#include "integrations.h"
#include "opencode.h"
#include "platform.h"
#include "testenv.h"
#include "tools.h"
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <cstdio>

static int failures = 0;
#define CHECK_EQ(a, b) do { const QString _a = (a), _b = (b); if (_a != _b) { std::printf("FAIL %s:%d  [%s] != [%s]\n", __FILE__, __LINE__, qPrintable(_a), qPrintable(_b)); ++failures; } } while (0)
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

static QByteArray readAll(const QString &path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}
static void write(const QString &path, const QByteArray &data) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) { std::printf("FAIL cannot write %s\n", qPrintable(path)); ++failures; return; }
    f.write(data);
}
static QJsonObject json(const QByteArray &b) { return QJsonDocument::fromJson(b).object(); }
static QString compact(const QJsonValue &v) {
    return QString::fromUtf8(v.isObject() ? QJsonDocument(v.toObject()).toJson(QJsonDocument::Compact) : QJsonDocument(v.toArray()).toJson(QJsonDocument::Compact));
}

// What a shell makes of a command line: each argument printf receives, one per line
static QStringList through(const QString &shell, const QStringList &shellArgs, const QString &line) {
    QProcess p;
    p.start(shell, shellArgs + QStringList{line});
    if (!p.waitForFinished(20000)) return {"(timed out)"};
    QStringList out = QString::fromUtf8(p.readAllStandardOutput()).split('\n');
    if (!out.isEmpty() && out.last().isEmpty()) out.removeLast();
    return out;
}

int main(int argc, char **argv) {
    QTemporaryDir tmp;
    // nothing here may reach a real nebula, the user's opencode config or the user's cases
    TestEnv::setHome(tmp.path());
    qputenv("XDG_CONFIG_HOME", (tmp.path() + "/.config").toUtf8());
    qputenv("NEBULA_SOCKET", (tmp.path() + "/no-nebula.sock").toUtf8());
    qputenv("NEBULA_CASES_DIR", (tmp.path() + "/cases").toUtf8());
    for (const char *v : {"NEBULA_ROLE", "NEBULA_PANE", "NEBULA_CASE", "NEBULA_HARNESS", "NEBULA_SESSION", "NEBULA_PARENT_SESSION", "NEBULA_AGENT",
                          "NEBULA_MESSAGE", "NEBULA_TOOL_CALL", "NEBULA_APPROVAL"})
        qunsetenv(v);
    QCoreApplication app(argc, argv);
    const QString fx = argc > 1 ? QString::fromLocal8Bit(argv[1]) : QString();   // the nebula-fx binary

    // --- the build id is a string literal from the generated header, as NEBULA_VERSION is
    {
        static_assert(sizeof(NEBULA_BUILD) > 1, "NEBULA_BUILD is empty");
        const QString build = QStringLiteral("nebula " NEBULA_VERSION " (" NEBULA_BUILD ")");
        CHECK(build.startsWith("nebula "));
        CHECK(QString(NEBULA_BUILD) == "unknown" || QRegularExpression("^[0-9A-Za-z._+-]+$").match(NEBULA_BUILD).hasMatch());
    }

    // --- session ids: ses_ and 26 of [0-9a-z]; opencode takes any id that starts with "ses" and creates it on first use
    {
        QSet<QString> seen;
        static const QRegularExpression shape("^ses_[0-9a-z]{26}$");
        for (int i = 0; i < 500; ++i) {
            const QString id = Opencode::newSessionId();
            if (!shape.match(id).hasMatch()) { std::printf("FAIL bad session id %s\n", qPrintable(id)); ++failures; break; }
            seen.insert(id);
        }
        CHECK(seen.size() == 500);
        CHECK(Opencode::isSessionId("ses_neb_c7"));
        CHECK(Opencode::isSessionId("ses_01JZ.x:y-z"));
        // what opencode refuses (exit 1), and what it accepts but nebula never types into a shell
        for (const char *bad : {"", "nebula-pane-1", "SES_UPPER", "ses_has space", "ses_\"q", "ses_a/b", "ses_$(id)", "ses_a;b", "ses_ünï"})
            CHECK(!Opencode::isSessionId(QString::fromUtf8(bad)));
        CHECK(!Opencode::isSessionId("ses_" + QString(200, 'a')));
    }

    // --- model references: provider/model[#variant] -> the {providerID, id, variant} session.create takes
    {
        auto m = Opencode::parseModel("anthropic/claude-sonnet-4-5");
        CHECK(m && m->providerID == "anthropic" && m->id == "claude-sonnet-4-5" && m->variant.isEmpty());
        CHECK_EQ(compact(m->toJson()), R"({"id":"claude-sonnet-4-5","providerID":"anthropic"})");
        m = Opencode::parseModel(" openrouter/anthropic/claude-opus-4#high ");
        CHECK(m && m->providerID == "openrouter" && m->id == "anthropic/claude-opus-4" && m->variant == "high");
        CHECK_EQ(compact(m->toJson()), R"({"id":"anthropic/claude-opus-4","providerID":"openrouter","variant":"high"})");
        m = Opencode::parseModel("fake/fake-two");
        CHECK(m && m->providerID == "fake" && m->id == "fake-two");
        QString why;
        for (const char *bad : {"", "claude-sonnet", "/x", "a/", "a/b#", "a/b c", "a/$(id)", "a#b/c", "a/b#c/d", "a/'b'", "a/b\nc"}) {
            why.clear();
            CHECK(!Opencode::parseModel(QString::fromUtf8(bad), &why));
            CHECK(!why.isEmpty());
        }
        CHECK(!Opencode::parseModel("p/" + QString(300, 'm')));
        CHECK(Opencode::isAgentId("forensic/web") && Opencode::isAgentId("build") && Opencode::isAgentId("forensic/mobile-dynamic"));
        for (const char *bad : {"", "/x", "a//b", "a b", "a;b", "../x", "-x"}) CHECK(!Opencode::isAgentId(bad));
    }

    // --- OSC 7501: the exact bodies a real opencode 2.5.1 TUI wrote (oc-cli spike, raw tmux captures, each ended by
    // ESC \), in the order it wrote them: start, a turn, a permission, a question, the end of the turn
    {
        using Opencode::parseOsc;
        CHECK(!parseOsc("7501;?"));   // the TUI's probe at start: not a report
        auto r = parseOsc("7501;state=idle:app=opencode");
        CHECK(r && r->state == "idle" && r->session.isEmpty() && Opencode::paneState(*r) == "idle");
        r = parseOsc("7501;state=working:app=opencode:title=TmV3IHNlc3Npb24gLSAyMDI2LTEyLTE4VDAzOjQxOjA2Ljk4OFo=");
        CHECK(r && r->state == "working" && r->session.isEmpty() && r->title == "New session - 2026-12-18T03:41:06.988Z");
        r = parseOsc("7501;state=working:id=ses_neb_c7:app=opencode:title=TmV3IHNlc3Npb24gLSAyMDI2LTEyLTE4VDAzOjQxOjA2Ljk4OFo=");
        CHECK(r && r->state == "working" && r->session == "ses_neb_c7" && Opencode::paneState(*r) == "working");
        r = parseOsc("7501;state=working:id=ses_neb_c7:app=opencode:title=c3RyZWFtaW5nIHdvcmQgMCBzdHJlYW1pbmcgd29yZCAxIHN0cmVhbWluZyB3b3JkIDIgc3RyZWFtaW5nIHdvcmQgMyBzdHJlYW1pbmcgd29yZCA0IHN0cmVhbWluZyB3by4uLg==");
        CHECK(r && r->title == "streaming word 0 streaming word 1 streaming word 2 streaming word 3 streaming word 4 streaming wo...");
        // blocked: once for the app (no id), once for the session
        r = parseOsc("7501;state=blocked:kind=permission:app=opencode:title=c3RyZWFtaW5nIHdvcmQgMCBzdHJlYW1pbmcgd29yZCAxIHN0cmVhbWluZyB3b3JkIDIgc3RyZWFtaW5nIHdvcmQgMyBzdHJlYW1pbmcgd29yZCA0IHN0cmVhbWluZyB3by4uLg==:msg=UGVybWlzc2lvbiBuZWVkcyBpbnB1dA==");
        CHECK(r && r->state == "blocked" && r->session.isEmpty() && r->kind == "permission" && r->message == "Permission needs input");
        r = parseOsc("7501;state=blocked:id=ses_neb_c7:kind=permission:app=opencode:title=c3RyZWFtaW5nIHdvcmQgMCBzdHJlYW1pbmcgd29yZCAxIHN0cmVhbWluZyB3b3JkIDIgc3RyZWFtaW5nIHdvcmQgMyBzdHJlYW1pbmcgd29yZCA0IHN0cmVhbWluZyB3by4uLg==:msg=UGVybWlzc2lvbiBuZWVkcyBpbnB1dA==");
        CHECK(r && r->state == "blocked" && r->session == "ses_neb_c7" && r->kind == "permission" && Opencode::paneState(*r) == "blocked");
        r = parseOsc("7501;state=blocked:id=ses_neb_c7:kind=question:app=opencode:title=c3RyZWFtaW5nIHdvcmQgMCBzdHJlYW1pbmcgd29yZCAxIHN0cmVhbWluZyB3b3JkIDIgc3RyZWFtaW5nIHdvcmQgMyBzdHJlYW1pbmcgd29yZCA0IHN0cmVhbWluZyB3by4uLg==:msg=SW5wdXQgbmVlZHMgcmVzcG9uc2U=");
        CHECK(r && r->kind == "question" && r->message == "Input needs response" && Opencode::paneState(*r) == "blocked");
        // the end of a turn (also after a model error): clear for the session, then idle for the app
        r = parseOsc("7501;state=clear:id=ses_neb_c7");
        CHECK(r && r->state == "clear" && r->session == "ses_neb_c7" && Opencode::paneState(*r).isEmpty());
        r = parseOsc("7501;state=clear:id=ses_neb_c7b");
        CHECK(r && r->session == "ses_neb_c7b");

        // what the agent controls is only ever text: control characters go, the length is bounded
        r = parseOsc("7501;state=working:id=ses_x:title=" + QByteArray("a\x1b]0;evil\x07<b>b</b>\nc").toBase64());
        CHECK(r && r->title == "a ]0;evil <b>b</b> c");
        r = parseOsc("7501;state=working:title=" + QByteArray(5000, 'x').toBase64().left(6000));
        CHECK(r && r->title.size() <= 300);
        r = parseOsc("7501;state=working:title=%%%not-base64");
        CHECK(r && r->title.isEmpty());
        r = parseOsc("7501;state=blocked:id=ses_x:kind=<img src=x>");
        CHECK(r && r->kind.isEmpty());
        // an id nebula would not type into a shell is not taken as the pane's session
        r = parseOsc("7501;state=working:id=ses_$(id)");
        CHECK(r && r->state == "working" && r->session.isEmpty());
        for (const char *bad : {"7501;", "7501;state=", "7501;state=done", "7501;state=WORKING", "7502;state=working", "7;file://h/x", "9;9;C:\\x", "0;title"})
            CHECK(!parseOsc(bad));
        CHECK(!parseOsc("7501;state=working:title=" + QByteArray(9000, 'A')));
    }

    // --- what a pane runs: the TUI on its session (opencode 2 refuses --model and --agent), or the helper first
    {
        Opencode::Launch l;
        l.session = "ses_abc";
        l.dir = "/cases/c1";
        CHECK_EQ(Opencode::launchArgv(l, "/opt/nebula/bin/nebula").join(' '), "opencode --session ses_abc");
        l.prompt = "look at the disk image";
        CHECK_EQ(Opencode::launchArgv(l, "/opt/nebula/bin/nebula").join('|'), "opencode|--session|ses_abc|--prompt|look at the disk image");
        l.agent = "forensic/web";
        l.model = "anthropic/claude-sonnet-4-5#high";
        const QStringList a = Opencode::launchArgv(l, "/opt/nebula/bin/nebula");
        CHECK_EQ(a.join('|'), "/opt/nebula/bin/nebula|opencode-start|--session|ses_abc|--dir|/cases/c1|--agent|forensic/web|--model|anthropic/claude-sonnet-4-5#high|--|"
                              "opencode|--session|ses_abc|--prompt|look at the disk image");
        const QStringList tui = a.mid(a.indexOf("--") + 1);
        CHECK(!tui.contains("--model") && !tui.contains("-m") && !tui.contains("--agent"));
        l.prompt.clear();
        l.agent.clear();
        CHECK_EQ(Opencode::launchArgv(l, "nebula").join(' '), "nebula opencode-start --session ses_abc --dir /cases/c1 --model anthropic/claude-sonnet-4-5#high -- opencode --session ses_abc");
        // and back: the session it names, and the plain TUI on it
        CHECK_EQ(Opencode::sessionFromArgs(a.mid(1)), "ses_abc");
        CHECK_EQ(Opencode::restoreArgv(a.mid(1), "ses_abc").join(' '), "opencode --session ses_abc");
        CHECK_EQ(Opencode::restoreArgv({"--standalone", "-c", "./case"}, "").join(' '), "opencode --standalone --continue");
        CHECK_EQ(Opencode::restoreArgv({"--model", "a/b", "--agent", "plan", "--port", "1", "--hostname", "h", "--auto"}, "ses_q").join(' '), "opencode --auto --session ses_q");
        CHECK_EQ(Opencode::sessionFromArgs({"--prompt", "--session ses_fake", "-s", "ses_real"}), "ses_real");
    }

    // --- the launch line through the real shells, word for word (SHELL=bash and SHELL=fish runs both reach here)
    {
        const QStringList words = {"printf", "%s\\n", "plain", "with space", "it's", "a\\b", "\\'", "trailing\\", "$(id)", "`id`", "*", "~", "{a,b}",
                                   "x=y", "-x", "ünï", "a\"b", "!!", "50%", "#hash", "a;b|c&d", "provider/model#high"};
        const QStringList expect = words.mid(2);
        // (on Windows "bash" is WSL's launcher, and there is no /bin/sh)
        if (TestEnv::posix) {
            CHECK(through("/bin/sh", {"-c"}, Platform::commandLine(words, Platform::ShellKind::Posix)) == expect);
            const QString bash = QStandardPaths::findExecutable("bash");
            if (!bash.isEmpty()) CHECK(through(bash, {"--norc", "--noprofile", "-c"}, Platform::commandLine(words, Platform::ShellKind::Posix)) == expect);
            const QString fish = QStandardPaths::findExecutable("fish");
            if (!fish.isEmpty()) CHECK(through(fish, {"--no-config", "-c"}, Platform::commandLine(words, Platform::ShellKind::Fish)) == expect);
        }
        CHECK_EQ(Platform::commandLine({"C:/Program Files/nebula/nebula.exe", "opencode-start", "it's"}, Platform::ShellKind::PowerShell),
                 "& 'C:/Program Files/nebula/nebula.exe' 'opencode-start' 'it''s'");
        CHECK(Platform::commandLine({"C:/Program Files/nebula/nebula-fx.exe", "x"}, Platform::ShellKind::Cmd).startsWith("\"C:/Program Files/nebula/nebula-fx.exe\" "));
        CHECK(Platform::commandLine({}, Platform::ShellKind::Posix).isEmpty());
    }

    // --- session.create's data: id, agent, model, directory, and who started it (this process's NEBULA_*)
    {
        qputenv("NEBULA_PANE", "3");
        qputenv("NEBULA_CASE", "/cases/c1");
        qputenv("NEBULA_ROLE", "web");
        qputenv("NEBULA_SOCKET", "/run/nebula.sock");
        const QJsonObject d = Opencode::sessionCreateData("ses_t", "/cases/c1", "forensic/web", Opencode::parseModel("fake/fake-two#high"));
        CHECK_EQ(compact(d), R"({"agent":"forensic/web","id":"ses_t","location":{"directory":"/cases/c1"},)"
                             R"("metadata":{"nebula":{"case":"/cases/c1","pane":3,"role":"web","socket":"/run/nebula.sock"}},)"
                             R"("model":{"id":"fake-two","providerID":"fake","variant":"high"}})");
        qputenv("NEBULA_PANE", "not-a-pane");
        qunsetenv("NEBULA_CASE");
        qunsetenv("NEBULA_ROLE");
        qunsetenv("NEBULA_SOCKET");
        CHECK_EQ(compact(Opencode::sessionCreateData("ses_t", "/d", "", std::nullopt)), R"({"id":"ses_t","location":{"directory":"/d"}})");
        qunsetenv("NEBULA_PANE");
        qputenv("NEBULA_SOCKET", (tmp.path() + "/no-nebula.sock").toUtf8());
    }

    // --- `nebula-fx opencode-start`: creates the session through `<opencode> api session.create`, then becomes the TUI
    // (exec: the same process, so the pane's foreground program is opencode itself), with a stand-in opencode
    if (!Platform::isWindows && !fx.isEmpty()) {
        const QString bin = tmp.path() + "/bin", log = tmp.path() + "/oc.log", dir = tmp.path() + "/case dir";
        QDir().mkpath(dir);
        // the stand-in: `api ...` logs its arguments and answers (or fails with FAKE_OC_API_FAIL); anything else is the
        // TUI, which logs its pid and arguments and exits 7
        write(bin + "/opencode", R"(#!/bin/sh
if [ "$1" = api ]; then
  line=API; for a in "$@"; do line="$line	$a"; done
  printf '%s\n' "$line" >> "$FAKE_OC_LOG"
  if [ -n "$FAKE_OC_API_FAIL" ]; then echo "boom: no server"; exit 3; fi
  echo '{"id":"x"}'; exit 0
fi
line="TUI	$$"; for a in "$@"; do line="$line	$a"; done
printf '%s\n' "$line" >> "$FAKE_OC_LOG"
exit 7
)");
        QFile::setPermissions(bin + "/opencode", QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        const auto start = [&](const QStringList &args, const QStringList &extraEnv, QString *err, qint64 *pid) {
            QFile::remove(log);
            QProcess p;
            QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
            env.insert("FAKE_OC_LOG", log);
            env.insert("NEBULA_PANE", "3");
            env.insert("NEBULA_CASE", dir);
            env.insert("NEBULA_ROLE", "web");
            env.remove("FAKE_OC_API_FAIL");
            for (const QString &kv : extraEnv) env.insert(kv.section('=', 0, 0), kv.section('=', 1));
            p.setProcessEnvironment(env);
            p.start(fx, QStringList{"opencode-start"} + args);
            p.waitForStarted(10000);
            if (pid) *pid = p.processId();
            if (!p.waitForFinished(30000)) { p.kill(); p.waitForFinished(); return -999; }
            if (err) *err = QString::fromUtf8(p.readAllStandardError());
            return p.exitStatus() == QProcess::NormalExit ? p.exitCode() : -998;
        };
        const auto lines = [&] {
            QList<QStringList> out;
            for (const QByteArray &l : readAll(log).split('\n'))
                if (!l.isEmpty()) out << QString::fromUtf8(l).split('\t');
            return out;
        };
        QString err;
        qint64 pid = 0;
        int code = start({"--session", "ses_t1", "--dir", dir, "--agent", "forensic/web", "--model", "fake/fake-two#high", "--",
                          bin + "/opencode", "--session", "ses_t1", "--prompt", "look at E-0001, then 'report'"}, {}, &err, &pid);
        CHECK(code == 7);   // the TUI's exit code
        auto l = lines();
        CHECK(l.size() == 2);
        if (l.size() == 2) {
            CHECK_EQ(l[0].mid(0, 4).join(' '), "API api session.create --data");
            const QJsonObject d = json(l[0].value(4).toUtf8());
            CHECK_EQ(d["id"].toString(), "ses_t1");
            CHECK_EQ(d["agent"].toString(), "forensic/web");
            CHECK_EQ(compact(d["model"]), R"({"id":"fake-two","providerID":"fake","variant":"high"})");
            CHECK_EQ(d["location"].toObject()["directory"].toString(), dir);
            CHECK_EQ(compact(d["metadata"]), QString(R"({"nebula":{"case":"%1","pane":3,"role":"web","socket":"%2"}})").arg(dir, tmp.path() + "/no-nebula.sock"));
            CHECK_EQ(l[1].join('|'), QString("TUI|%1|--session|ses_t1|--prompt|look at E-0001, then 'report'").arg(pid));   // the same process: exec
        }
        CHECK(err.isEmpty());

        // session.create fails: it says why, and the TUI still opens on the session
        code = start({"--session", "ses_t2", "--dir", dir, "--agent", "forensic/lead", "--", bin + "/opencode", "--session", "ses_t2"}, {"FAKE_OC_API_FAIL=1"}, &err, nullptr);
        CHECK(code == 7);
        l = lines();
        CHECK(l.size() == 2 && l.value(1).value(0) == "TUI" && l.value(1).mid(2).join(' ') == "--session ses_t2");
        CHECK(err.contains("could not create session ses_t2 for agent forensic/lead") && err.contains("boom: no server") && err.contains("exit 3"));

        // refused before anything runs
        for (const QStringList &bad : QList<QStringList>{{"--session", "nebula-1", "--dir", dir, "--", bin + "/opencode"},
                                                         {"--session", "ses_x", "--dir", dir, "--model", "no-provider", "--", bin + "/opencode"},
                                                         {"--session", "ses_x", "--dir", dir, "--agent", "a b", "--", bin + "/opencode"},
                                                         {"--session", "ses_x", "--dir", tmp.path() + "/missing", "--", bin + "/opencode"},
                                                         {"--session", "ses_x", "--bogus", "1", "--", bin + "/opencode"},
                                                         {"--session"}}) {
            code = start(bad, {}, &err, nullptr);
            CHECK(code == 2);
            CHECK(!QFile::exists(log));
            CHECK(!err.isEmpty());
        }
        // a program that is not there: why, and 127 as a shell would say
        code = start({"--session", "ses_t3", "--dir", dir, "--", tmp.path() + "/no/opencode", "--session", "ses_t3"}, {}, &err, nullptr);
        CHECK(code == 127);
        CHECK(err.contains("cannot start"));
    }

    // --- the global integration: opencode 2's MCP entry, the move from what an older nebula wrote, and nothing else
    // in the user's file touched
    {
        Integrations integ;
        const QString cfg = tmp.path() + "/.config/opencode/opencode.json";
        const QString plugin = tmp.path() + "/.config/opencode/plugins/nebula.js";
        const QString self = QCoreApplication::applicationFilePath();
        const auto entryOf = [&] { return json(readAll(cfg))["mcp"].toObject()["servers"].toObject()["nebula"].toObject(); };
        const auto opencodeRow = [&] {
            for (const QVariant &v : integ.list())
                if (v.toMap()["id"] == "opencode") return v.toMap();
            return QVariantMap();
        };
        CHECK(!opencodeRow()["mcp"].toBool());
        CHECK(!opencodeRow()["hookSupport"].toBool());   // the state comes from opencode itself

        // a fresh install: the V2 shape
        CHECK_EQ(integ.install("opencode", "mcp"), "");
        CHECK_EQ(compact(entryOf()), compact(QJsonObject{{"command", QJsonArray{self, "mcp"}}, {"disabled", false}, {"type", "local"}}));
        CHECK(!json(readAll(cfg))["mcp"].toObject().contains("nebula"));
        CHECK(opencodeRow()["mcp"].toBool());
        CHECK_EQ(integ.remove("opencode", "mcp"), "");
        CHECK(!json(readAll(cfg)).contains("mcp"));
        CHECK(!opencodeRow()["mcp"].toBool());

        // what an older nebula wrote (V1 mcp.nebula and the opencode 1 plugin) moves; the user's own keys stay
        write(cfg, R"({"$schema":"https://opencode.ai/config.json","theme":"tokyonight","mcp":{"nebula":{"type":"local","command":["/usr/lib/nebula/bin/nebula","mcp"],"enabled":true},)"
                   R"("probe":{"type":"local","command":["python3","probe.py"],"enabled":true},"servers":{"mine":{"type":"remote","url":"http://127.0.0.1:9/mcp"}}}})");
        CHECK(opencodeRow()["mcp"].toBool());   // the old entry still works in opencode 2
        write(plugin, "// managed by nebula - reports agent state to the nebula sidebar\nexport const NebulaPlugin = async () => ({})\n");
        CHECK_EQ(integ.install("opencode", "mcp"), "");
        QJsonObject o = json(readAll(cfg));
        CHECK_EQ(o["theme"].toString(), "tokyonight");
        CHECK(!o["mcp"].toObject().contains("nebula"));
        CHECK_EQ(compact(o["mcp"].toObject()["probe"]), R"({"command":["python3","probe.py"],"enabled":true,"type":"local"})");
        CHECK_EQ(compact(o["mcp"].toObject()["servers"].toObject()["mine"]), R"({"type":"remote","url":"http://127.0.0.1:9/mcp"})");
        CHECK_EQ(compact(entryOf()), compact(QJsonObject{{"command", QJsonArray{self, "mcp"}}, {"disabled", false}, {"type", "local"}}));
        CHECK(!QFile::exists(plugin));
        CHECK(QFile::exists(cfg + ".nebula-bak"));
        CHECK_EQ(integ.remove("opencode", "mcp"), "");
        o = json(readAll(cfg));
        CHECK(!o["mcp"].toObject()["servers"].toObject().contains("nebula") && o["mcp"].toObject()["servers"].toObject().contains("mine"));
        CHECK(o["mcp"].toObject().contains("probe"));

        // an mcp.nebula nebula did not write, a plugin without nebula's marker, a file with comments: left as they are
        const QByteArray own = R"({"mcp":{"nebula":{"type":"local","command":["/home/u/bin/my-wrapper","--mcp"]}}})";
        write(cfg, own);
        CHECK(integ.install("opencode", "mcp").contains("not one nebula wrote"));
        CHECK(integ.remove("opencode", "mcp").contains("nebula did not write"));
        CHECK(readAll(cfg) == own);
        const QByteArray mine = "// my own nebula helper\nexport default { id: 'nebula', setup() {} }\n";
        write(plugin, mine);
        integ.migrate();
        CHECK_EQ(integ.install("opencode", "hooks"), "");
        CHECK_EQ(integ.remove("opencode", "hooks"), "");
        CHECK(readAll(plugin) == mine);
        write(plugin, "// managed by nebula - reports agent state to the nebula sidebar\n");
        integ.migrate();
        CHECK(!QFile::exists(plugin));
        const QByteArray commented = "{\n  // my comment\n  \"theme\": \"x\"\n}\n";
        write(cfg, commented);
        CHECK(integ.install("opencode", "mcp").contains("comments"));
        CHECK(readAll(cfg) == commented);
        // an existing opencode.jsonc (and no opencode.json) is the one used
        QFile::remove(cfg);
        write(cfg + "c", R"({"theme":"y"})");
        CHECK_EQ(integ.install("opencode", "mcp"), "");
        CHECK(json(readAll(cfg + "c"))["mcp"].toObject()["servers"].toObject().contains("nebula"));
        CHECK(!QFile::exists(cfg));
        QFile::remove(cfg + "c");

        // the user's file is replaced only by a complete one: a symlinked dotfile stays a link, with the permissions
        // it had (it can hold API keys)
        const QString dot = tmp.path() + "/dotfiles/opencode.json";
        write(dot, R"({"provider":{"x":{"options":{"apiKey":"sk-secret"}}}})");
        QFile::setPermissions(dot, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        if (TestEnv::link(dot, cfg)) {
            CHECK_EQ(integ.install("opencode", "mcp"), "");
            CHECK(QFileInfo(cfg).isSymbolicLink());
            CHECK(json(readAll(dot))["mcp"].toObject()["servers"].toObject().contains("nebula"));
            CHECK(json(readAll(dot))["provider"].toObject().contains("x"));
            if (TestEnv::posix)   // Windows has no group and others bits to keep
                CHECK(QFile::permissions(dot) == (QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ReadUser | QFileDevice::WriteUser));
            CHECK(QDir(tmp.path() + "/dotfiles").entryList(QDir::Files | QDir::Hidden).size() == 1);   // no temporary left
            TestEnv::unlink(cfg);
        } else {
            std::printf("note: no symbolic links here; the symlinked-dotfile check was skipped\n");
        }
        QFile::remove(cfg + ".nebula-bak");
        // a file nebula cannot read is not taken as empty, and one it cannot replace is left as it was
        const QByteArray theirs = R"({"theme":"z"})";
        write(cfg, theirs);
        QFile::setPermissions(cfg, QFileDevice::WriteOwner);
        if (!QFileInfo(cfg).isReadable()) {   // not as root
            const QString e = integ.install("opencode", "mcp");
            CHECK(e.contains("cannot read"));
            QFile::setPermissions(cfg, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
            CHECK(readAll(cfg) == theirs);
            const QString codex = tmp.path() + "/.codex/config.toml";
            write(codex, "model = \"gpt\"\n");
            QFile::setPermissions(codex, QFileDevice::WriteOwner);
            CHECK(integ.install("codex", "hooks").contains("cannot read"));
            CHECK(integ.install("codex", "mcp").contains("cannot read"));
            QFile::setPermissions(codex, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
            CHECK(readAll(codex) == "model = \"gpt\"\n");
            const QString cfgDir = QFileInfo(cfg).absolutePath();
            QFile::setPermissions(cfgDir, QFileDevice::ReadOwner | QFileDevice::ExeOwner);
            CHECK(integ.install("opencode", "mcp").startsWith("cannot write"));
            QFile::setPermissions(cfgDir, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
            CHECK(readAll(cfg) == theirs);
        }
        QFile::setPermissions(cfg, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    }

    // --- the MCP bridge's caller: from this server's environment, or, when a shared opencode service names the session
    // in params._meta, the pane that runs that session (that environment is another client's)
    {
        QStringList asked;
        const Tools::Api api = [&asked](const QString &method, const QJsonObject &params) -> QJsonValue {
            asked << method + " " + params["agent_session"].toString();
            if (method == "pane.find" && params["agent_session"].toString() == "ses_known") return QJsonObject{{"pane", 4}, {"agent", "opencode"}};
            throw Tools::ToolError{method == "pane.find" ? "no pane runs that session" : "nebula is not running"};
        };
        // the environment of whichever client started the shared service
        qputenv("NEBULA_PANE", "9");
        qputenv("NEBULA_ROLE", "web");
        qputenv("NEBULA_CASE", (tmp.path() + "/not-a-case").toUtf8());
        qputenv("NEBULA_HARNESS", "claude");
        qputenv("NEBULA_SESSION", "other");
        qputenv("NEBULA_APPROVAL", "once");   // what the other client's person approved

        Tools::Caller c = Tools::Caller::fromMeta({}, api);
        CHECK(!c.fromHarness() && c.pane() == 9);
        Fx::Ctx ctx = Tools::forensicContext(api, c);
        CHECK_EQ(ctx.actor, "web");
        CHECK(ctx.callerPane == 9 && ctx.caseDir == tmp.path() + "/not-a-case" && ctx.harness == "claude");
        CHECK_EQ(ctx.approval, "once");
        CHECK(asked.isEmpty());

        const QJsonObject known{{"ai.opencode/sessionID", "ses_known"}, {"progressToken", 1}};
        c = Tools::Caller::fromMeta(known, api);
        CHECK(c.fromHarness() && c.harness() == "opencode" && c.session() == "ses_known");
        CHECK(c.pane() == 4 && c.pane() == 4);
        CHECK_EQ(asked.join(","), "pane.find ses_known");   // asked once
        ctx = Tools::forensicContext(api, c);
        CHECK_EQ(ctx.actor, "agent:pane-4");
        CHECK(ctx.callerPane == 4 && ctx.caseDir.isEmpty());
        CHECK(ctx.harness == "opencode" && ctx.session == "ses_known" && ctx.parentSession.isEmpty() && ctx.agentId.isEmpty());
        CHECK(ctx.approval.isEmpty());   // never another client's approval
        CHECK_EQ(compact(ctx.via()), R"({"harness":"opencode","session":"ses_known"})");

        asked.clear();
        c = Tools::Caller::fromMeta({{"ai.opencode/sessionID", "ses_gone"}}, api);
        ctx = Tools::forensicContext(api, c);
        CHECK_EQ(ctx.actor, "agent:opencode");
        CHECK(ctx.callerPane == -1 && ctx.session == "ses_gone");
        asked.clear();
        c = Tools::Caller::fromMeta({{"ai.opencode/sessionID", "ses_$(id)"}}, api);   // not an id: not asked about
        ctx = Tools::forensicContext(api, c);
        CHECK(ctx.actor == "agent:opencode" && ctx.session.isEmpty() && ctx.callerPane == -1 && asked.isEmpty());

        // whoami says who the bridge thinks called
        const Tools::Spec *whoami = Tools::find("whoami");
        CHECK(whoami);
        if (whoami) {
            QJsonObject r = Tools::call(*whoami, {}, known, api);
            QJsonObject w = json(r["content"].toArray()[0].toObject()["text"].toString().toUtf8());
            CHECK(!r["isError"].toBool() && w["pane"].toInt() == 4 && w["harness"] == "opencode" && w["session"] == "ses_known" && !w.contains("role"));
            r = Tools::call(*whoami, {}, {}, api);
            w = json(r["content"].toArray()[0].toObject()["text"].toString().toUtf8());
            CHECK(w["pane"].toInt() == 9 && w["role"] == "web" && w["harness"] == "claude");
            r = Tools::call(*whoami, {}, {{"ai.opencode/sessionID", "ses_gone"}}, api);
            w = json(r["content"].toArray()[0].toObject()["text"].toString().toUtf8());
            CHECK(w["pane"].isNull() && w.contains("note"));
        }

        // a forensic step: the case is found from the directory (the server's cwd is the session's), not from the
        // environment; custody names the pane that runs the session; a refusal says "refused"
        const QString caseDir = tmp.path() + "/cases/oc-case";
        Fx::Ctx maker;
        maker.cwd = tmp.path();
        try {
            Fx::call("case.create", {{"title", "opencode caller"}, {"authorized_by", "Ana"}, {"reference", "R-1"}, {"dir", caseDir}, {"open", false}}, maker);
        } catch (const std::exception &e) {
            std::printf("FAIL case.create: %s\n", e.what());
            ++failures;
        }
        const QString before = QDir::currentPath();
        QDir::setCurrent(caseDir);
        const Tools::Spec *info = Tools::find("case_info"), *acquire = Tools::find("web_acquire");
        CHECK(info && acquire);
        if (info && acquire) {
            QJsonObject r = Tools::call(*info, {}, {}, api);   // NEBULA_CASE (another client's) points nowhere
            CHECK(r["isError"].toBool());
            r = Tools::call(*info, {}, known, api);
            CHECK(!r["isError"].toBool());
            CHECK(r["content"].toArray()[0].toObject()["text"].toString().contains("opencode caller"));
            r = Tools::call(*acquire, {{"url", "http://out-of-scope.invalid/"}}, known, api);
            CHECK(r["isError"].toBool());
            CHECK(r["content"].toArray()[0].toObject()["text"].toString().startsWith("refused"));
            const QJsonArray last = Fx::Case::open(caseDir)->custody(1);
            const QJsonObject e = last.isEmpty() ? QJsonObject() : last[0].toObject();
            CHECK_EQ(e["action"].toString(), "web.acquire");
            CHECK_EQ(e["actor"].toString(), "agent:pane-4");
            CHECK_EQ(e["details"].toObject()["outcome"].toString(), "refused");
            CHECK(e["details"].toObject()["pane"].toInt() == 4);
            CHECK_EQ(compact(e["details"].toObject()["via"]), R"({"harness":"opencode","session":"ses_known"})");
            CHECK(!e["details"].toObject().contains("approval"));
        }
        QDir::setCurrent(before);
        // a tool that throws something else is still a tool error, not the end of the server
        Tools::Spec broken;
        broken.name = "broken";
        broken.run = [](const QJsonObject &, const Tools::Api &, const Tools::Caller &) -> QString { throw std::runtime_error("bad state"); };
        const QJsonObject r = Tools::call(broken, {}, {}, api);
        CHECK(r["isError"].toBool() && r["content"].toArray()[0].toObject()["text"].toString() == "bad state");
        for (const char *v : {"NEBULA_PANE", "NEBULA_ROLE", "NEBULA_CASE", "NEBULA_HARNESS", "NEBULA_SESSION", "NEBULA_APPROVAL"}) qunsetenv(v);
    }

    if (failures) { std::printf("%d failure(s)\n", failures); return 1; }
    std::printf("opencode: ok\n");
    return 0;
}
