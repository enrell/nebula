#include "launcher.h"
#include "opencode.h"
#include "platform.h"
#include "paths.h"
#include "profiles.h"
#include "terminalsession.h"
#include "workspace.h"
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QPointer>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTimer>

Launcher::Launcher(Workspace *ws, QObject *parent) : QObject(parent), m_ws(ws) {
    connect(ws, &Workspace::agentEvent, this, [this](const QJsonObject &ev) {
        const int pane = ev["pane"].toInt();
        if (!m_pending.contains(pane) || ev["state"].toString() != "idle") return;
        deliver(pane, 0);
    });
}

// A queued prompt goes in once the agent can take it. opencode's pane shows "idle" while nebula's helper still
// creates the session (no TUI reads the keyboard yet), so there the TUI's own first state report is waited for.
void Launcher::deliver(int pane, int waited) {
    auto *s = m_ws->findPane(pane);
    if (!s || !m_pending.contains(pane)) return;
    if (!s->agentReady() && waited < 20) {
        QTimer::singleShot(500, this, [this, pane, waited] { deliver(pane, waited + 1); });
        return;
    }
    const QString prompt = m_pending.take(pane);
    QTimer::singleShot(1500, this, [this, pane, prompt] {
        if (auto *s = m_ws->findPane(pane)) {
            s->paste(prompt);
            QTimer::singleShot(150, s, [s] { s->injectKey(Qt::Key_Return, 0, "\r"); });
        }
    });
}

QList<Launcher::Preset> Launcher::allPresets() const {
    QList<Preset> p = {
        {"claude", "Claude Code", "claude", "--model", "arg"},
        {"codex", "Codex", "codex", "--model", "arg"},
        {"opencode", "opencode", "opencode", "", "opencode"},   // opencode 2 refuses --model: see launch()
        {"gemini", "Gemini CLI", "gemini", "--model", "type"},
        {"devin", "Devin", "devin", "--model", "ddash"},
        {"agy", "Antigravity (agy)", "agy", "--model", "flag:-i"},
        {"aider", "aider", "aider", "--model", "type"},
        {"shell", "Plain shell", "", "", "type"},
    };
    QFile f(Paths::configDir() + "/agents.conf");
    if (f.open(QIODevice::ReadOnly)) {
        for (const QByteArray &raw : f.readAll().split('\n')) {
            const QString line = QString::fromUtf8(raw).trimmed();
            const int eq = line.indexOf('=');
            if (line.isEmpty() || line.startsWith('#') || eq <= 0) continue;
            const QString name = line.left(eq).trimmed();
            p.append({name, name, line.mid(eq + 1).trimmed(), "--model", "type"});
        }
    }
    return p;
}

QVariantList Launcher::presets() const {
    QVariantList l;
    for (const Preset &p : allPresets()) {
        const QString exe = p.command.section(' ', 0, 0);
        l << QVariantMap{{"id", p.id}, {"label", p.label}, {"command", p.command},
                         {"available", exe.isEmpty() || !QStandardPaths::findExecutable(exe).isEmpty()}};
    }
    return l;
}

QString Launcher::currentCwd() const {
    auto *p = m_ws->focusedPane();
    return p && !p->cwd().isEmpty() ? p->cwd() : QDir::homePath();
}

// A prompt pasted into an agent (or a shell) once it is ready: bracketed paste keeps newlines and tabs as text, but an
// ESC could end the paste early (ESC [201~) and turn the rest into key presses, so the other control characters go
static QString pasteSafe(const QString &text) {
    QString out;
    out.reserve(text.size());
    for (const QChar c : QString(text).replace("\r\n", "\n")) {
        const char16_t u = c.unicode();
        if (c == '\n' || c == '\t' || !(u < 0x20 || (u >= 0x7f && u <= 0x9f))) out += c;
    }
    return out;
}

static bool git(const QString &dir, const QStringList &args, QString *out = nullptr) {
    QProcess p;
    p.setWorkingDirectory(dir);
    p.start("git", args);
    if (!p.waitForFinished(20000)) return false;
    if (out) *out = QString::fromUtf8(p.readAllStandardOutput()).trimmed() + QString::fromUtf8(p.readAllStandardError()).trimmed();
    return p.exitCode() == 0;
}

QVariantMap Launcher::launch(const QVariantMap &o) {
    auto err = [](const QString &m) { return QVariantMap{{"ok", false}, {"error", m}}; };
    const QString agent = o["agent"].toString().isEmpty() ? "shell" : o["agent"].toString();
    Preset pre{agent, agent, agent, "--model", "type"};
    for (const Preset &p : allPresets())
        if (p.id == agent) pre = p;

    // What will be typed into the pane is checked before a worktree or a pane exists, so a refusal leaves nothing
    // behind. The command line is typed key by key: a control character in it is a key press (Ctrl-U erases an open
    // quote, a newline runs what is there), which no quoting survives.
    const Platform::ShellKind kind = Platform::paneShellKind();
    const auto shq = [kind](const QString &s) { return Platform::quote(s, kind); };
    const QVariantMap env = o["env"].toMap();
    QList<QPair<QString, QString>> vars;
    if (!env.isEmpty() && pre.command.isEmpty())
        return err("env needs an agent with a command: the variables are set on the agent's command line, and a plain shell has none "
                   "(type them into the shell, or launch the program as the agent)");
    for (auto it = env.begin(); it != env.end(); ++it) {
        if (!Platform::isEnvName(it.key())) return err("not an environment variable name: " + it.key());
        const QString value = it.value().toString();
        if (Platform::hasControlChars(value)) return err("the value of " + it.key() + " holds a control character, which a shell reads as a key press");
        vars << qMakePair(it.key(), value);
    }
    const QString model = o["model"].toString().trimmed();
    const QString extraArgs = o["args"].toString().trimmed();
    if (Platform::hasControlChars(model)) return err("model holds a control character, which a shell reads as a key press");
    if (Platform::hasControlChars(extraArgs)) return err("args holds a control character, which a shell reads as a key press");
    // opencode: the session nebula opens it on (so restore and pane.find know it from the start), and the agent and
    // model the session is created with
    const bool opencode = pre.promptMode == "opencode";
    QString session = o["session"].toString().trimmed();
    const QString harnessAgent = o["harness_agent"].toString().trimmed();
    if (opencode) {
        if (session.isEmpty()) session = Opencode::newSessionId();
        else if (!Opencode::isSessionId(session)) return err("session must be an opencode session id: ses_ followed by letters, digits, _ . : or - (got " + session + ")");
        if (!harnessAgent.isEmpty() && !Opencode::isAgentId(harnessAgent)) return err("harness_agent is not an opencode agent id (e.g. forensic/web): " + harnessAgent);
        QString why;
        if (!model.isEmpty() && !Opencode::parseModel(model, &why)) return err(why);
    } else if (!session.isEmpty() || !harnessAgent.isEmpty()) {
        return err("session and harness_agent are for opencode; " + agent + " does not take them");
    }

    QString cwd = o["cwd"].toString().trimmed();
    if (cwd.isEmpty()) cwd = currentCwd();
    if (cwd.startsWith("~")) cwd = QDir::homePath() + cwd.mid(1);
    if (!QFileInfo(cwd).isDir()) return err("directory does not exist: " + cwd);

    const QString profile = o["profile"].toString();
    if (!profile.isEmpty() && profile != "none" && !Profiles::instance()->exists(profile)) return err("unknown profile: " + profile);

    QString spaceName;
    if (o["worktree"].toBool()) {
        QString root;
        if (!git(cwd, {"rev-parse", "--show-toplevel"}, &root)) return err("not inside a git repository: " + cwd);
        // launched from inside a worktree (e.g. the pane of an agent started this way): branch off the main checkout,
        // so parallel agents get sibling worktrees instead of repo-a-b chains built on each other's branches
        QString common;
        if (git(cwd, {"rev-parse", "--path-format=absolute", "--git-common-dir"}, &common) && QFileInfo(common).fileName() == ".git")
            root = QFileInfo(common).absolutePath();
        QString branch = o["branch"].toString().trimmed();
        if (branch.isEmpty()) branch = agent + "-" + QString::number(QDateTime::currentSecsSinceEpoch() % 100000);
        branch.replace(QRegularExpression("[^A-Za-z0-9._/-]"), "-");
        const QString path = root + "-" + QString(branch).replace('/', '-');
        QString out;
        if (!git(root, {"worktree", "add", "-b", branch, path}, &out) && !git(root, {"worktree", "add", path, branch}, &out)) return err("git worktree failed: " + out);
        cwd = path;
        spaceName = branch;
    }

    Space *space = m_ws->currentSpace();
    Tab *tab = space ? space->currentTab() : nullptr;
    QString where = o["where"].toString();
    if (where.isEmpty()) where = "split-right";
    int pane = -1;
    if (where == "space" || !tab) {
        m_ws->newSpace(cwd, spaceName.isEmpty() ? (agent == "shell" ? QString() : agent) : spaceName, profile);
        pane = m_ws->currentSpace()->currentTab()->focusedId();
    } else if (where == "tab") {
        pane = space->newTabWith(cwd, profile);
    } else {
        pane = tab->splitWith(where != "split-down", cwd, profile);
    }
    if (pane < 0) return err("could not create a pane");

    QString cmd = pre.command;
    const QString prompt = o["prompt"].toString();
    if (opencode) {
        // A prompt rides on --prompt (opencode submits it at once). On Windows the helper hands the command line to
        // CreateProcess, and to cmd.exe again when opencode is a batch shim, so there it is pasted once the TUI is up.
        const bool promptFlag = !prompt.isEmpty() && !Platform::hasControlChars(prompt) && !Platform::isWindows;
        Opencode::Launch l;
        l.session = session;
        l.dir = QFileInfo(cwd).absoluteFilePath();
        l.agent = harnessAgent;
        l.model = model;
        l.program = pre.command;
        if (promptFlag) l.prompt = prompt;
        cmd = Platform::commandLine(Opencode::launchArgv(l, Opencode::helperProgram()), kind);
        if (!extraArgs.isEmpty()) cmd += " " + extraArgs;
        if (!prompt.isEmpty() && !promptFlag) queuePrompt(pane, pasteSafe(prompt));
    } else if (!cmd.isEmpty()) {
        if (!model.isEmpty() && !pre.modelFlag.isEmpty()) cmd += " " + pre.modelFlag + " " + shq(model);
        if (!extraArgs.isEmpty()) cmd += " " + extraArgs;
    }
    if (!prompt.isEmpty() && !opencode) {
        // a prompt with newlines (or any other control character) cannot ride on the command line; it is pasted
        // into the agent once it is ready instead
        if (pre.command.isEmpty() || pre.promptMode == "type" || Platform::hasControlChars(prompt)) queuePrompt(pane, pasteSafe(prompt));
        else if (pre.promptMode.startsWith("flag:")) cmd += " " + pre.promptMode.mid(5) + " " + shq(prompt);   // e.g. agy -i 'prompt'
        else if (pre.promptMode == "ddash") cmd += " -- " + shq(prompt);   // devin: prompt words live after --
        else cmd += " " + shq(prompt);
    }
    // per-agent environment, set on the command line so it reaches only this agent (and the tools it starts)
    if (!cmd.isEmpty()) cmd = Platform::envPrefix(vars, kind) + cmd;
    if (!cmd.isEmpty()) {
        QPointer<TerminalSession> s = m_ws->findPane(pane);
        QTimer::singleShot(300, this, [s, cmd] {
            if (!s) return;
            s->sendText(cmd);
            s->injectKey(Qt::Key_Return, 0, "\r");
        });
    }
    QVariantMap out{{"ok", true}, {"pane", pane}, {"cwd", cwd}};
    if (opencode) {
        out["session"] = session;
        // known before the TUI says it: restore and pane.find work from the first moment
        if (auto *s = m_ws->findPane(pane)) s->setAgentSession(session);
    }
    return out;
}

void Launcher::queuePrompt(int pane, const QString &prompt) {
    m_pending[pane] = prompt;
    QTimer::singleShot(45000, this, [this, pane] { m_pending.remove(pane); });
}

int Launcher::broadcast(const QVariantList &panes, const QString &text, bool enter) {
    int n = 0;
    for (const QVariant &v : panes) {
        auto *s = m_ws->findPane(v.toInt());
        if (!s) continue;
        s->paste(text);
        if (enter) QTimer::singleShot(150, s, [s] { s->injectKey(Qt::Key_Return, 0, "\r"); });
        ++n;
    }
    return n;
}
