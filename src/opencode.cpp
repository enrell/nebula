#include "opencode.h"
#include "paths.h"
#include "platform.h"
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QProcess>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSet>
#include <cstdio>

namespace Opencode {

namespace {

// Text from a report (a title, a message) is the agent's: kept short and without control characters
QString cleanText(const QByteArray &b64) {
    const auto decoded = QByteArray::fromBase64Encoding(b64, QByteArray::AbortOnBase64DecodingErrors);
    if (!decoded) return {};
    QString s = QString::fromUtf8(decoded.decoded.left(1024));
    QString out;
    out.reserve(s.size());
    for (const QChar c : s) {
        const char16_t u = c.unicode();
        out += (u < 0x20 || (u >= 0x7f && u <= 0x9f)) ? QChar(' ') : c;
    }
    return out.trimmed().left(300);
}

QString value(const QStringList &args, int i) { return i + 1 < args.size() ? args[i + 1] : QString(); }

void say(const QString &text) {
    std::fprintf(stderr, "nebula: %s\n", qPrintable(text));
    std::fflush(stderr);
}

} // namespace

QString newSessionId() {
    static const char digits[] = "0123456789abcdefghijklmnopqrstuvwxyz";
    QString id = "ses_";
    QRandomGenerator *rng = QRandomGenerator::system();
    for (int i = 0; i < 26; ++i) id += QChar(digits[rng->bounded(36)]);
    return id;
}

bool isSessionId(const QString &id) {
    static const QRegularExpression ok(R"(^ses[A-Za-z0-9_.:-]{0,125}$)");
    return ok.match(id).hasMatch();
}

bool isAgentId(const QString &id) {
    static const QRegularExpression ok(R"(^[A-Za-z0-9_][A-Za-z0-9_.-]*(/[A-Za-z0-9_][A-Za-z0-9_.-]*)*$)");
    return id.size() <= 128 && ok.match(id).hasMatch();
}

QJsonObject Model::toJson() const {
    QJsonObject o{{"providerID", providerID}, {"id", id}};
    if (!variant.isEmpty()) o["variant"] = variant;
    return o;
}

std::optional<Model> parseModel(const QString &ref, QString *error) {
    const auto fail = [error](const QString &why) -> std::optional<Model> {
        if (error) *error = why;
        return std::nullopt;
    };
    const QString r = ref.trimmed();
    // characters a model id has: letters, digits and . _ - : @ + / #; nothing a shell or JSON reader would act on
    static const QRegularExpression chars(R"(^[A-Za-z0-9._:@+/#-]+$)");
    if (r.isEmpty() || r.size() > 200 || !chars.match(r).hasMatch())
        return fail("model is provider/model[#variant] (letters, digits and . _ - : @ + only), e.g. anthropic/claude-sonnet-4-5#high");
    const int slash = int(r.indexOf('/'));
    if (slash <= 0) return fail("model needs its provider: provider/model, e.g. anthropic/claude-sonnet-4-5 (got " + r + ")");
    Model m;
    m.providerID = r.left(slash);
    QString rest = r.mid(slash + 1);
    const int hash = int(rest.lastIndexOf('#'));
    if (hash >= 0) {
        m.variant = rest.mid(hash + 1);
        rest = rest.left(hash);
        if (m.variant.isEmpty() || m.variant.contains('/')) return fail("the variant after # is empty or not a name: " + r);
    }
    m.id = rest;
    if (m.id.isEmpty() || m.providerID.contains('#') || m.id.contains('#') || m.id.startsWith('/') || m.id.endsWith('/'))
        return fail("model is provider/model[#variant]: " + r);
    return m;
}

std::optional<Report> parseOsc(const QByteArray &body) {
    if (!body.startsWith("7501;") || body.size() > 8192) return std::nullopt;
    QHash<QByteArray, QByteArray> f;
    for (const QByteArray &part : body.mid(5).split(':')) {
        const int eq = int(part.indexOf('='));
        if (eq <= 0) continue;   // "?" (the TUI's probe) and anything else without a key
        f.insert(part.left(eq), part.mid(eq + 1));
    }
    static const QSet<QByteArray> states = {"working", "blocked", "clear", "idle"};
    if (!states.contains(f.value("state"))) return std::nullopt;
    Report r;
    r.state = QString::fromLatin1(f.value("state"));
    const QString sid = QString::fromUtf8(f.value("id"));
    if (isSessionId(sid)) r.session = sid;
    static const QRegularExpression word("^[a-z][a-z_-]{0,31}$");
    const QString kind = QString::fromUtf8(f.value("kind"));
    if (word.match(kind).hasMatch()) r.kind = kind;
    r.title = cleanText(f.value("title"));
    r.message = cleanText(f.value("msg"));
    return r;
}

QString paneState(const Report &r) {
    if (r.state == "working" || r.state == "blocked" || r.state == "idle") return r.state;
    return {};   // clear: the session's turn is over; the app's idle follows
}

QStringList launchArgv(const Launch &l, const QString &helper) {
    QStringList tui{l.program.isEmpty() ? QStringLiteral("opencode") : l.program, "--session", l.session};
    if (!l.prompt.isEmpty()) tui << "--prompt" << l.prompt;
    if (l.agent.isEmpty() && l.model.isEmpty()) return tui;
    QStringList argv{helper, "opencode-start", "--session", l.session, "--dir", l.dir};
    if (!l.agent.isEmpty()) argv << "--agent" << l.agent;
    if (!l.model.isEmpty()) argv << "--model" << l.model;
    return argv << "--" << tui;
}

QString helperProgram() {
    const QString self = Paths::selfExe();
    if (Platform::isWindows) {
        const QString fx = QFileInfo(self).dir().filePath("nebula-fx.exe");
        if (QFileInfo(fx).isFile()) return fx;
    }
    return self;
}

// The opencode command inside a helper's arguments: what follows its "--", without the program
static QStringList unwrapHelper(const QStringList &args) {
    if (args.value(0) != "opencode-start") return args;
    const int dd = int(args.indexOf("--"));
    return dd < 0 ? QStringList() : args.mid(dd + 2);
}

QString sessionFromArgs(const QStringList &args) {
    // a helper's own --session (before its --) names the same session as the opencode command after it
    for (int i = 0; i < args.size(); ++i) {
        const QString name = args[i].section('=', 0, 0);
        const bool inlineValue = args[i].contains('=');
        if (name == "--prompt" || name == "-p") {
            if (!inlineValue) ++i;   // a prompt's words are not flags
            continue;
        }
        if (name != "--session" && name != "-s") continue;
        const QString v = inlineValue ? args[i].section('=', 1) : value(args, i);
        if (isSessionId(v)) return v;
    }
    return {};
}

QStringList restoreArgv(const QStringList &args, const QString &session) {
    static const QSet<QString> keepBool = {"--standalone", "--auto", "--print-logs"};
    static const QSet<QString> keepValued = {"--server", "--log-level"};
    // dropped with their value: the old session and prompt, and the flags opencode 2 refuses with "Unrecognized flag"
    static const QSet<QString> dropValued = {"--session", "-s", "--prompt", "-p", "-m", "--model", "--agent", "--port", "--hostname"};
    const QStringList a = unwrapHelper(args);
    QStringList out{"opencode"};
    for (int i = 0; i < a.size(); ++i) {
        const QString &w = a[i];
        const QString name = w.section('=', 0, 0);
        const bool inlineValue = w.contains('=');
        if (dropValued.contains(name)) {
            if (!inlineValue) ++i;
            continue;
        }
        if (keepBool.contains(w)) {
            if (!out.contains(w)) out << w;
            continue;
        }
        if (keepValued.contains(name)) {
            if (inlineValue) out << w;
            else if (i + 1 < a.size()) out << w << a[++i];
            continue;
        }
        // --continue/-c is replaced below; any other flag (unknown to opencode 2) or positional (an old prompt, a
        // directory: the session keeps its own) is not repeated
    }
    if (isSessionId(session)) out << "--session" << session;
    else out << "--continue";
    return out;
}

QJsonObject sessionCreateData(const QString &session, const QString &dir, const QString &agent, const std::optional<Model> &model) {
    QJsonObject data{{"id", session}, {"location", QJsonObject{{"directory", QDir::fromNativeSeparators(dir)}}}};
    if (!agent.isEmpty()) data["agent"] = agent;
    if (model) data["model"] = model->toJson();
    // who started it, for the case plugin: an opencode server is shared by every pane and keeps the environment of
    // whichever client started it, so a session's own metadata is the only place that says which pane it runs in
    QJsonObject nebula;
    bool ok = false;
    const int pane = qEnvironmentVariable("NEBULA_PANE").trimmed().toInt(&ok);
    if (ok && pane >= 0) nebula["pane"] = pane;
    for (const char *k : {"case", "role", "socket"}) {
        const QString v = qEnvironmentVariable(QByteArray("NEBULA_") + QByteArray(k).toUpper()).trimmed();
        if (!v.isEmpty()) nebula[QLatin1String(k)] = v;
    }
    if (!nebula.isEmpty()) data["metadata"] = QJsonObject{{"nebula", nebula}};
    return data;
}

int runStart(const QStringList &args) {
    static const char *usage = "usage: nebula opencode-start --session ses_... --dir DIR [--agent AGENT] [--model provider/model[#variant]] -- opencode --session ses_... [--prompt TEXT]";
    QString session, dir, agent, modelRef;
    QStringList command;
    for (int i = 0; i < args.size(); ++i) {
        const QString &a = args[i];
        if (a == "--") { command = args.mid(i + 1); break; }
        if (a == "-h" || a == "--help") { std::puts(usage); return 0; }
        if (i + 1 >= args.size()) { say(a + " needs a value\n" + usage); return 2; }
        const QString v = args[++i];
        if (a == "--session") session = v;
        else if (a == "--dir") dir = v;
        else if (a == "--agent") agent = v;
        else if (a == "--model") modelRef = v;
        else { say("unknown option " + a + "\n" + usage); return 2; }
    }
    if (!isSessionId(session)) { say("--session must be an opencode session id (ses_ and letters, digits, _ . : -), got '" + session + "'"); return 2; }
    if (!agent.isEmpty() && !isAgentId(agent)) { say("--agent is not an opencode agent id: " + agent); return 2; }
    std::optional<Model> model;
    if (!modelRef.isEmpty()) {
        QString why;
        model = parseModel(modelRef, &why);
        if (!model) { say(why); return 2; }
    }
    if (dir.isEmpty()) dir = QDir::currentPath();
    dir = QFileInfo(dir).absoluteFilePath();
    if (!QFileInfo(dir).isDir()) { say("--dir is not a directory: " + dir); return 2; }
    if (command.isEmpty()) command = QStringList{"opencode", "--session", session};

    // session.create is idempotent: a session that exists already is returned unchanged
    const QByteArray data = QJsonDocument(sessionCreateData(session, dir, agent, model)).toJson(QJsonDocument::Compact);
    QProcess p;
    QString problem;
    p.setProcessChannelMode(QProcess::MergedChannels);
    p.setStandardInputFile(QProcess::nullDevice());
    // (setCommand says why when it cannot run it: a batch file that cannot take these arguments safely)
    if (Platform::setCommand(p, command.first(), {"api", "session.create", "--data", QString::fromUtf8(data)}, &problem)) {
        p.start();
        if (!p.waitForStarted(10000)) {
            problem = "cannot run " + command.first() + ": " + p.errorString();
        } else if (!p.waitForFinished(30000)) {
            p.kill();
            p.waitForFinished(3000);
            problem = "opencode did not answer within 30 s";
        } else if (p.exitStatus() != QProcess::NormalExit || p.exitCode() != 0) {
            const QString out = QString::fromUtf8(p.readAll()).trimmed();
            problem = QString("opencode api session.create failed (exit %1)%2").arg(p.exitCode()).arg(out.isEmpty() ? QString() : ": " + out.right(800));
        }
    }
    if (!problem.isEmpty()) {
        say("could not create session " + session + (agent.isEmpty() ? QString() : " for agent " + agent) + ": " + problem);
        say("opening opencode on the session anyway; it starts with opencode's default agent and model");
    }

    QString error;
    const int code = Platform::replaceProcess(command.first(), command.mid(1), &error);
    if (code < 0) {
        say("cannot start " + command.first() + ": " + error);
        return 127;
    }
    return code;
}

} // namespace Opencode
