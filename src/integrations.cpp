#include "paths.h"
#include "integrations.h"
#include "platform.h"
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>

namespace {

const char *kMarker = "pane.report_state";
const QStringList kAgents = {"claude", "opencode", "codex", "gemini", "devin"};

QString home() { return QDir::homePath(); }
QString bin() { return Paths::selfExe(); }

// Windows has no `sh` to rely on: nebula itself is the hook (`ctl --hook` stays silent and succeeds when it is not
// inside a nebula pane or cannot reach nebula, which is what the sh one-liner does). The marker is still in the text.
QString reportCmd(const QString &state) {
    if (Platform::isWindows)
        return QString("\"%1\" ctl --hook pane.report_state state=%2 ttl=3600").arg(bin(), state);
    return QString("sh -c '[ -n \"$NEBULA_PANE\" ] && \"${NEBULA_BIN:-nebula}\" ctl pane.report_state state=%1 ttl=3600 >/dev/null 2>&1; exit 0'").arg(state);
}

bool readText(const QString &path, QString *out) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return false;
    *out = QString::fromUtf8(f.readAll());
    return true;
}

// A file that is there but cannot be read (permissions, a directory): never taken as empty and written over
bool unreadable(const QString &path) {
    const QFileInfo fi(path);
    return fi.exists() && (!fi.isFile() || !fi.isReadable());
}

// The user's file is replaced only by a complete new one: the text goes to a temporary file next to it first, so a
// full disk or a crash leaves it as it was. A symlinked file (dotfiles) is written through the link, and keeps its
// permissions (these files can hold API keys).
bool writeText(const QString &path, const QString &text) {
    QFileInfo fi(path);
    for (int depth = 0; fi.isSymLink() && depth < 32; ++depth) fi.setFile(fi.symLinkTarget());
    const QString target = fi.isSymLink() ? path : fi.filePath();
    QDir().mkpath(QFileInfo(target).absolutePath());
    const bool existed = fi.exists();
    const QFileDevice::Permissions perms = existed ? fi.permissions() : QFileDevice::Permissions();
    QSaveFile f(target);
    if (!f.open(QIODevice::WriteOnly)) return false;
    const QByteArray data = text.toUtf8();
    if (f.write(data) != data.size()) {
        f.cancelWriting();
        return false;
    }
    if (!f.commit()) return false;
    if (existed && QFile::permissions(target) != perms) QFile::setPermissions(target, perms);
    return true;
}

void backupOnce(const QString &path) {
    const QString bak = path + ".nebula-bak";
    if (QFileInfo::exists(path) && !QFileInfo::exists(bak)) QFile::copy(path, bak);
}

// JSONC, which opencode and gemini accept (// and /* */ comments, trailing commas), as plain JSON. *comments tells
// whether comments were dropped: those would be lost if the file were written back.
QString plainJson(const QString &t, bool *comments) {
    *comments = false;
    QString noComments;
    noComments.reserve(t.size());
    bool str = false;
    for (int i = t.startsWith(QChar(0xFEFF)) ? 1 : 0; i < t.size(); ++i) {
        const QChar c = t[i];
        if (str) {
            noComments += c;
            if (c == '\\' && i + 1 < t.size()) noComments += t[++i];
            else if (c == '"') str = false;
            continue;
        }
        if (c == '"') { str = true; noComments += c; continue; }
        if (c == '/' && i + 1 < t.size() && t[i + 1] == '/') {
            *comments = true;
            while (i < t.size() && t[i] != '\n') ++i;
            if (i < t.size()) noComments += '\n';
            continue;
        }
        if (c == '/' && i + 1 < t.size() && t[i + 1] == '*') {
            *comments = true;
            const int end = t.indexOf("*/", i + 2);
            i = end < 0 ? int(t.size()) : end + 1;
            noComments += ' ';
            continue;
        }
        noComments += c;
    }
    QString out;
    out.reserve(noComments.size());
    str = false;
    for (int i = 0; i < noComments.size(); ++i) {
        const QChar c = noComments[i];
        if (str) {
            out += c;
            if (c == '\\' && i + 1 < noComments.size()) out += noComments[++i];
            else if (c == '"') str = false;
            continue;
        }
        if (c == '"') str = true;
        if (c == ',') {   // drop a comma that only whitespace separates from } or ]
            int j = i + 1;
            while (j < noComments.size() && noComments[j].isSpace()) ++j;
            if (j < noComments.size() && (noComments[j] == '}' || noComments[j] == ']')) continue;
        }
        out += c;
    }
    return out;
}

// Load a JSON (or JSONC) object from disk. Missing file -> empty object. Unparseable -> false (never clobber user
// files). *comments is set when the file has comments, which saveJson would drop.
bool loadJson(const QString &path, QJsonObject *obj, bool *comments = nullptr) {
    if (comments) *comments = false;
    QString t;
    if (!readText(path, &t)) {
        if (unreadable(path)) return false;
        *obj = {};
        return true;
    }
    if (t.trimmed().isEmpty()) { *obj = {}; return true; }
    QJsonParseError err;
    QJsonDocument d = QJsonDocument::fromJson(t.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError) {
        bool c = false;
        d = QJsonDocument::fromJson(plainJson(t, &c).toUtf8(), &err);
        if (comments) *comments = c;
    }
    if (err.error != QJsonParseError::NoError || !d.isObject()) return false;
    *obj = d.object();
    return true;
}

bool saveJson(const QString &path, const QJsonObject &obj) {
    backupOnce(path);
    return writeText(path, QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Indented)));
}

bool found(const QString &agent) { return !QStandardPaths::findExecutable(agent).isEmpty() || QFileInfo::exists(home() + "/." + agent) ; }

// ---- paths
QString claudeSettings() { return home() + "/.claude/settings.json"; }
// opencode 1's plugin that an older nebula installed; opencode 2 imports it, rejects it (a WARN in its log) and never
// calls it: the state comes from opencode 2's own terminal reports now (OSC 7501, see Opencode::parseOsc)
QString opencodePlugin() { return home() + "/.config/opencode/plugins/nebula.js"; }
const char *kOpencodePluginMarker = "// managed by nebula";
// opencode reads opencode.json or opencode.jsonc; use the one that exists
QString opencodeConfig() {
    const QString json = home() + "/.config/opencode/opencode.json", jsonc = json + "c";
    return !QFileInfo::exists(json) && QFileInfo::exists(jsonc) ? jsonc : json;
}
QString codexConfig() { return home() + "/.codex/config.toml"; }
QString geminiSettings() { return home() + "/.gemini/settings.json"; }
QString devinConfigDir() {
#ifdef Q_OS_WIN
    return QDir::fromNativeSeparators(qEnvironmentVariable("APPDATA", QDir::homePath() + "/AppData/Roaming")) + "/devin";
#else
    return home() + "/.config/devin";
#endif
}
QString devinSettings() { return devinConfigDir() + "/config.json"; }
QString devinMcpConfig() { return devinConfigDir() + "/mcp_config.json"; }

const QList<QPair<QString, QString>> kClaudeEvents = {{"UserPromptSubmit", "working"}, {"PreToolUse", "working"}, {"Notification", "blocked"},
                                                       {"Stop", "idle"}, {"SessionEnd", ""}};
const QList<QPair<QString, QString>> kDevinEvents = {{"UserPromptSubmit", "working"}, {"PreToolUse", "working"}, {"PostToolUse", "working"}, {"PermissionRequest", "blocked"},
                                                     {"Stop", "idle"}, {"SessionEnd", ""}};

// Removes the opencode 1 plugin nebula wrote, and only that one: a file at that path without nebula's marker is the
// user's. True when there is none left of nebula's.
bool retireOpencodePlugin() {
    QString t;
    if (!readText(opencodePlugin(), &t) || !t.startsWith(kOpencodePluginMarker)) return true;
    return QFile::remove(opencodePlugin());
}

// The MCP entry nebula writes into opencode's config, and the one an older nebula wrote: opencode 2 reads
// mcp.servers.<name> = {type, command, disabled}; opencode 1 read mcp.<name> = {type, command, enabled}, which 2
// still accepts (mixed in with servers) but which nebula moves to the new place.
QJsonObject opencodeMcpEntry() { return {{"type", "local"}, {"command", QJsonArray{bin(), "mcp"}}, {"disabled", false}}; }
bool isNebulaMcpEntry(const QJsonValue &v) {
    const QJsonArray cmd = v.toObject()["command"].toArray();
    if (cmd.size() != 2 || cmd[1].toString() != "mcp") return false;
    QString program = cmd[0].toString().replace('\\', '/').section('/', -1).toLower();
    if (program.endsWith(".exe")) program.chop(4);
    return program == "nebula" || program == "nebula-fx";
}

bool isOurs(const QJsonValue &entry) {
    for (const QJsonValue &h : entry.toObject()["hooks"].toArray())
        if (h.toObject()["command"].toString().contains(kMarker)) return true;
    return false;
}

QJsonArray withoutOurs(const QJsonArray &arr) {
    QJsonArray out;
    for (const QJsonValue &e : arr)
        if (!isOurs(e)) out << e;
    return out;
}

bool hooksInstalled(const QString &agent) {
    QString t;
    if (agent == "claude") {
        QJsonObject o;
        if (!loadJson(claudeSettings(), &o)) return false;
        for (const QJsonValue &e : o["hooks"].toObject()["Stop"].toArray())
            if (isOurs(e)) return true;
        return false;
    }
    if (agent == "opencode") return false;   // nothing to install: opencode 2 reports its state itself
    if (agent == "codex") return readText(codexConfig(), &t) && t.contains(QRegularExpression(QString("^notify\\s*=.*%1").arg(kMarker), QRegularExpression::MultilineOption));
    if (agent == "devin") {
        QJsonObject o;
        if (!loadJson(devinSettings(), &o)) return false;
        for (const QJsonValue &e : o["hooks"].toObject()["PermissionRequest"].toArray())
            if (isOurs(e)) return true;
        return false;
    }
    return false;
}

bool mcpInstalled(const QString &agent) {
    QString t;
    QJsonObject o;
    if (agent == "claude") {
        QString cfg = home() + "/.claude.json";
        return loadJson(cfg, &o) && o["mcpServers"].toObject().contains("nebula");
    }
    if (agent == "opencode") {
        if (!loadJson(opencodeConfig(), &o)) return false;
        const QJsonObject m = o["mcp"].toObject();
        const QJsonValue v2 = m["servers"].toObject()["nebula"];
        if (v2.isObject()) return !v2.toObject()["disabled"].toBool(false);
        return m["nebula"].isObject() && m["nebula"].toObject()["enabled"].toBool(true);   // an older nebula's entry
    }
    if (agent == "gemini") return loadJson(geminiSettings(), &o) && o["mcpServers"].toObject().contains("nebula");
    if (agent == "devin") return loadJson(devinMcpConfig(), &o) && o["mcpServers"].toObject().contains("nebula");
    if (agent == "codex") return readText(codexConfig(), &t) && t.contains("[mcp_servers.nebula]");
    return false;
}

QString jsonPathError(const QString &p) {
    if (unreadable(p)) return "cannot read " + p + " (permissions?); nothing was changed";
    return p + " is not valid JSON or JSONC; fix it, or edit it by hand (see README)";
}
QString commentsError(const QString &p) { return p + " has comments, which rewriting it would lose; add the entry by hand (see README)"; }

QString installJsonHooks(const QString &path, const QList<QPair<QString, QString>> &events) {
    QJsonObject o;
    bool comments = false;
    if (!loadJson(path, &o, &comments)) return jsonPathError(path);
    if (comments) return commentsError(path);
    QJsonObject hooks = o["hooks"].toObject();
    for (const auto &ev : events) {
        QJsonArray arr = withoutOurs(hooks[ev.first].toArray());
        arr << QJsonObject{{"hooks", QJsonArray{QJsonObject{{"type", "command"}, {"command", reportCmd(ev.second)}}}}};
        hooks[ev.first] = arr;
    }
    o["hooks"] = hooks;
    return saveJson(path, o) ? QString() : "cannot write " + path;
}

QString removeJsonHooks(const QString &path) {
    QJsonObject o;
    bool comments = false;
    if (!loadJson(path, &o, &comments)) return jsonPathError(path);
    if (comments) return commentsError(path);
    QJsonObject hooks = o["hooks"].toObject();
    for (const QString &k : hooks.keys()) {
        const QJsonArray arr = withoutOurs(hooks[k].toArray());
        if (arr.isEmpty()) hooks.remove(k); else hooks[k] = arr;
    }
    if (hooks.isEmpty()) o.remove("hooks"); else o["hooks"] = hooks;
    return saveJson(path, o) ? QString() : "cannot write " + path;
}

} // namespace

Integrations::Integrations(QObject *parent) : QObject(parent) { s_instance = this; }

void Integrations::migrate() { retireOpencodePlugin(); }

QVariantList Integrations::list() const {
    QVariantList l;
    for (const QString &a : kAgents) {
        const bool hookSupport = a != "gemini" && a != "opencode";
        QString note;
        if (a == "codex") note = "hooks: turn completion only (working/blocked stay heuristic)";
        if (a == "gemini") note = "no hook support upstream; state uses screen heuristics";
        if (a == "opencode") note = "opencode 2 reports its state itself; no plugin needed";
        l << QVariantMap{{"id", a}, {"found", found(a)}, {"hookSupport", hookSupport}, {"hooks", hooksInstalled(a)}, {"mcp", mcpInstalled(a)}, {"note", note}};
    }
    return l;
}

QString Integrations::install(const QString &agent, const QString &kind) {
    QString err;
    if (kind == "hooks") {
        if (agent == "claude") {
            err = installJsonHooks(claudeSettings(), kClaudeEvents);
        } else if (agent == "devin") {
            err = installJsonHooks(devinSettings(), kDevinEvents);
        } else if (agent == "opencode") {
            // opencode 2 says what it is doing on its own output (OSC 7501): there is nothing to install, only an
            // older nebula's opencode 1 plugin to take away
            if (!retireOpencodePlugin()) err = "cannot remove nebula's old opencode plugin " + opencodePlugin();
        } else if (agent == "codex") {
            QString t;
            if (!readText(codexConfig(), &t) && unreadable(codexConfig())) return "cannot read " + codexConfig() + " (permissions?); nothing was changed";
            static const QRegularExpression notify("^notify\\s*=", QRegularExpression::MultilineOption);
            if (notify.match(t).hasMatch() && !t.contains(kMarker)) return "codex already has a custom `notify` in config.toml; not overriding it";
            t.remove(QRegularExpression(QString("^notify\\s*=.*%1.*\\n").arg(kMarker), QRegularExpression::MultilineOption));
            const QString shCmd = "[ -n \\\"$NEBULA_PANE\\\" ] && \\\"${NEBULA_BIN:-nebula}\\\" ctl pane.report_state state=idle ttl=3600 payload=\\\"$0\\\" >/dev/null 2>&1; exit 0";
            const QString entry = Platform::isWindows
                ? QString("notify = [\"%1\", \"ctl\", \"--hook\", \"pane.report_state\", \"state=idle\", \"ttl=3600\"]\n").arg(bin())
                : QString("notify = [\"sh\", \"-c\", \"%1\"]\n").arg(shCmd);
            const int firstTable = t.indexOf(QRegularExpression("^\\[", QRegularExpression::MultilineOption));
            if (firstTable < 0) t += (t.isEmpty() || t.endsWith('\n') ? "" : "\n") + entry;
            else t.insert(firstTable, entry + "\n");
            backupOnce(codexConfig());
            if (!writeText(codexConfig(), t)) err = "cannot write " + codexConfig();
        } else return "no hook support for " + agent;
    } else if (kind == "mcp") {
        if (agent == "claude") {
            QProcess p;
            p.start(Platform::program("claude"), {"mcp", "add", "--scope", "user", "nebula", "--", bin(), "mcp"});
            if (!p.waitForFinished(20000) || p.exitCode() != 0) err = "`claude mcp add` failed: " + QString::fromUtf8(p.readAllStandardError()).trimmed();
        } else if (agent == "opencode" || agent == "gemini" || agent == "devin") {
            const QString path = agent == "opencode" ? opencodeConfig() : agent == "gemini" ? geminiSettings() : devinMcpConfig();
            QJsonObject o;
            bool comments = false;
            if (!loadJson(path, &o, &comments)) return jsonPathError(path);
            if (comments) return commentsError(path);
            if (agent == "opencode") {
                QJsonObject m = o["mcp"].toObject();
                // an mcp.nebula nebula did not write would be a second server under the same name
                if (m.contains("nebula") && !isNebulaMcpEntry(m["nebula"]))
                    return path + " already has its own mcp.nebula entry (not one nebula wrote); remove or rename it first";
                if (!o.contains("$schema")) o["$schema"] = "https://opencode.ai/config.json";
                m.remove("nebula");   // an older nebula's opencode 1 entry: moved to mcp.servers
                QJsonObject servers = m["servers"].toObject();
                servers["nebula"] = opencodeMcpEntry();
                m["servers"] = servers;
                o["mcp"] = m;
                retireOpencodePlugin();
            } else {
                QJsonObject m = o["mcpServers"].toObject();
                m["nebula"] = QJsonObject{{"command", bin()}, {"args", QJsonArray{"mcp"}}};
                o["mcpServers"] = m;
            }
            if (!saveJson(path, o)) err = "cannot write " + path;
        } else if (agent == "codex") {
            QString t;
            if (!readText(codexConfig(), &t) && unreadable(codexConfig())) return "cannot read " + codexConfig() + " (permissions?); nothing was changed";
            if (!t.contains("[mcp_servers.nebula]")) {
                t += QString("%1# managed by nebula (mcp)\n[mcp_servers.nebula]\ncommand = \"%2\"\nargs = [\"mcp\"]\n").arg(t.isEmpty() || t.endsWith("\n\n") ? "" : "\n", bin());
                backupOnce(codexConfig());
                if (!writeText(codexConfig(), t)) err = "cannot write " + codexConfig();
            }
        }
    } else return "unknown kind";
    emit changed();
    return err;
}

QString Integrations::remove(const QString &agent, const QString &kind) {
    QString err;
    if (kind == "hooks") {
        if (agent == "claude") {
            err = removeJsonHooks(claudeSettings());
        } else if (agent == "devin") {
            err = removeJsonHooks(devinSettings());
        } else if (agent == "opencode") {
            if (!retireOpencodePlugin()) err = "cannot remove nebula's old opencode plugin " + opencodePlugin();
        } else if (agent == "codex") {
            QString t;
            if (readText(codexConfig(), &t)) {
                t.remove(QRegularExpression(QString("^notify\\s*=.*%1.*\\n\\n?").arg(kMarker), QRegularExpression::MultilineOption));
                if (!writeText(codexConfig(), t)) err = "cannot write " + codexConfig();
            }
        }
    } else if (kind == "mcp") {
        if (agent == "claude") {
            QProcess p;
            p.start(Platform::program("claude"), {"mcp", "remove", "--scope", "user", "nebula"});
            p.waitForFinished(20000);
        } else if (agent == "opencode" || agent == "gemini" || agent == "devin") {
            const QString path = agent == "opencode" ? opencodeConfig() : agent == "gemini" ? geminiSettings() : devinMcpConfig();
            QJsonObject o;
            bool comments = false;
            if (!loadJson(path, &o, &comments)) return jsonPathError(path);
            if (comments) return commentsError(path);
            const QString k = agent == "opencode" ? "mcp" : "mcpServers";
            QJsonObject m = o[k].toObject();
            if (agent == "opencode") {
                if (m.contains("nebula") && !isNebulaMcpEntry(m["nebula"]))
                    return path + " has an mcp.nebula entry nebula did not write; remove it by hand";
                QJsonObject servers = m["servers"].toObject();
                servers.remove("nebula");
                if (servers.isEmpty()) m.remove("servers"); else m["servers"] = servers;
            }
            m.remove("nebula");
            if (m.isEmpty()) o.remove(k); else o[k] = m;
            if (!saveJson(path, o)) err = "cannot write " + path;
        } else if (agent == "codex") {
            QString t;
            if (readText(codexConfig(), &t)) {
                t.remove(QRegularExpression("\\n?# managed by nebula \\(mcp\\)\\n\\[mcp_servers\\.nebula\\]\\n(?:[^\\[\\n][^\\n]*\\n?)*"));
                if (!writeText(codexConfig(), t)) err = "cannot write " + codexConfig();
            }
        }
    } else return "unknown kind";
    emit changed();
    return err;
}
