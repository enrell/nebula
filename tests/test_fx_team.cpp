#include "forensics/case.h"
#include "forensics/fx.h"
#include "forensics/runner.h"
#include "forensics/team.h"
#include "tools.h"
#include "paths.h"
#include "platform.h"
#include "testenv.h"
#include <QCoreApplication>
#include <QDate>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>
#include <QTemporaryDir>
#include <cstdio>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)
#define CHECK_EQ(a, b) do { const QString _a = (a), _b = (b); if (_a != _b) { std::printf("FAIL %s:%d  [%s] != [%s]\n", __FILE__, __LINE__, qPrintable(_a), qPrintable(_b)); ++failures; } } while (0)
#define CHECK_THROWS(expr, needle) do { bool _t = false; try { expr; } catch (const Fx::Error &e) { _t = true; if (!e.message().contains(needle)) { std::printf("FAIL %s:%d  error [%s] lacks [%s]\n", __FILE__, __LINE__, qPrintable(e.message()), needle); ++failures; } } \
    if (!_t) { std::printf("FAIL %s:%d  %s did not throw\n", __FILE__, __LINE__, #expr); ++failures; } } while (0)

using namespace Fx;

static const QStringList kRoles{"lead", "web", "mobile-static", "mobile-dynamic", "network", "native", "reviewer", "reporter"};
static const QStringList kPlaybooks{"web-surface", "apk-static", "android-dynamic", "network-capture", "native-binary", "evidence-handling", "reporting"};

static QByteArray readAll(const QString &path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

static QJsonObject readObject(const QString &path) { return QJsonDocument::fromJson(readAll(path)).object(); }

static int countAction(Case &c, const QString &action) {
    int n = 0;
    for (const QJsonValue &v : c.custody(0))
        if (v.toObject()["action"].toString() == action) ++n;
    return n;
}

static QJsonObject lastAction(Case &c, const QString &action) {
    QJsonObject last;
    for (const QJsonValue &v : c.custody(0))
        if (v.toObject()["action"].toString() == action) last = v.toObject();
    return last;
}

// --- the tool calls the kit teaches ------------------------------------------------------------------------------
// Agents copy the kit's calls as they are, so a wrong name or parameter is a step that fails (or, for a parameter
// nothing reads, a step that silently does something else). The kit writes a call in one form, checked here against
// the schemas agents are given: an inline code span (or a line of a fenced block) holding the MCP tool name and
// key=value arguments, `task_update id=T-004 status=claimed`, or on the command line `{{cli}} task.list role=web`.
// A value is a word, "double quoted", 'single quoted', a JSON [list] or {object}, or a <placeholder>. A call with
// arguments is an example to copy, so it names every required parameter; a bare name only refers to the tool.

struct KitTools {
    QHash<QString, QJsonObject> schema;   // MCP tool name -> its JSON schema (the forensic methods and the pane tools)
    QSet<QString> prefixes;               // the word before the first '_' of each name: case, apk, view, send, ...
    QSet<QString> fxNamespaces;           // case, evidence, ..., team: a name starting with one of them is a tool
};

static const KitTools &kitTools() {
    static const KitTools k = [] {
        KitTools t;
        for (const Tools::Spec &s : Tools::all()) {
            t.schema[s.name] = s.schema;
            if (s.name.contains('_')) t.prefixes << s.name.section('_', 0, 0);
        }
        for (const Method &m : allMethods()) t.fxNamespaces << m.name.section('.', 0, 0);
        return t;
    }();
    return k;
}

// key=value arguments, or why the text is not that
static QString splitArgs(const QString &s, QList<QPair<QString, QString>> *args) {
    static const QRegularExpression keyRe("^[a-z][a-z0-9_]*$");
    const qsizetype n = s.size();
    qsizetype i = 0;
    for (;;) {
        while (i < n && s[i].isSpace()) ++i;
        if (i >= n) return {};
        const qsizetype eq = s.indexOf('=', i);
        qsizetype space = i;
        while (space < n && !s[space].isSpace()) ++space;
        if (eq < 0 || eq > space || !keyRe.match(s.mid(i, eq - i)).hasMatch())
            return "'" + s.mid(i, space - i) + "' is not key=value (write every argument as key=value; prose goes outside the code span)";
        const QString key = s.mid(i, eq - i);
        qsizetype v = eq + 1, e = v;
        QString value;
        if (v < n && (s[v] == '"' || s[v] == '\'')) {
            const QChar q = s[v];
            for (e = v + 1; e < n && s[e] != q; ++e)
                if (q == '"' && s[e] == '\\') ++e;
            if (e >= n) return "the value of " + key + " has no closing quote";
            value = s.mid(v + 1, e - v - 1);
            ++e;
        } else if (v < n && (s[v] == '[' || s[v] == '{')) {
            int depth = 0;
            QChar q;
            for (e = v; e < n; ++e) {
                if (!q.isNull()) {
                    if (s[e] == '\\') ++e;
                    else if (s[e] == q) q = QChar();
                } else if (s[e] == '"') {
                    q = s[e];
                } else if (s[e] == '[' || s[e] == '{') {
                    ++depth;
                } else if ((s[e] == ']' || s[e] == '}') && --depth == 0) {
                    break;
                }
            }
            if (e >= n) return "the value of " + key + " is not a closed JSON " + (s[v] == '[' ? "list" : "object");
            value = s.mid(v, e - v + 1);
            if (QJsonDocument::fromJson(value.toUtf8()).isNull()) return "the value of " + key + " is not JSON: " + value;
            ++e;
        } else if (v < n && s[v] == '<') {   // <a placeholder>, which may hold spaces
            e = s.indexOf('>', v);
            if (e < 0) return "the placeholder after " + key + "= has no closing >";
            value = s.mid(v, e - v + 1);
            ++e;
        } else {
            while (e < n && !s[e].isSpace()) ++e;
            value = s.mid(v, e - v);
        }
        if (e < n && !s[e].isSpace()) return "text right after the value of " + key;
        args->append({key, value});
        i = e;
    }
}

// What is wrong with a call to tool (an MCP name) with these arguments, against its schema; "" when nothing is
static QString checkArgs(const QString &tool, const QString &argText) {
    const QJsonObject schema = kitTools().schema.value(tool);
    if (argText.trimmed().startsWith('{')) return tool + ": write the arguments as key=value, not as a JSON object";
    QList<QPair<QString, QString>> args;
    const QString bad = splitArgs(argText, &args);
    if (!bad.isEmpty()) return tool + ": " + bad;
    static const QRegularExpression placeholder("^<[^<>]+>$");
    static const QRegularExpression number("^-?[0-9]+(\\.[0-9]+)?$");
    const QJsonObject props = schema["properties"].toObject();
    QSet<QString> given;
    for (const auto &a : args) {
        if (!props.contains(a.first)) return tool + " has no parameter " + a.first + " (parameters: " + QStringList(props.keys()).join(", ") + ")";
        if (given.contains(a.first)) return tool + ": " + a.first + " is given twice";
        given << a.first;
        const QString type = props[a.first].toObject()["type"].toString();
        if (placeholder.match(a.second).hasMatch()) continue;
        if ((type == "number" || type == "integer") && !number.match(a.second).hasMatch()) return tool + ": " + a.first + " is a number, not " + a.second;
        if (type == "boolean" && a.second != "true" && a.second != "false") return tool + ": " + a.first + " is true or false, not " + a.second;
        if (type == "array" && a.second.startsWith('{')) return tool + ": " + a.first + " is a list, not an object";
    }
    if (!args.isEmpty())
        for (const QJsonValue &r : schema["required"].toArray())
            if (!given.contains(r.toString())) return tool + " needs " + r.toString() + " (an example with arguments names every required one)";
    return {};
}

// What is wrong with one code span as a tool call; "" when it is a correct call or not a call at all
static QString checkSpan(const QString &spanIn) {
    const KitTools &k = kitTools();
    QString span = spanIn.simplified();
    static const QRegularExpression cli("^(\\{\\{cli\\}\\}|nebula fx|nebula-fx) ");
    const QRegularExpressionMatch cm = cli.match(span);
    if (cm.hasMatch()) {
        QString rest = span.mid(cm.capturedLength());
        if (rest == "--help") return {};
        const bool help = rest.startsWith("help ");
        if (help) rest = rest.mid(5);
        const QString method = rest.section(' ', 0, 0);
        if (!findMethod(method)) return "no method " + method + " (`nebula fx --help` lists them)";
        const QString args = rest.mid(method.size());
        if (help) return args.trimmed().isEmpty() ? QString() : "help takes a method name only";
        return checkArgs(QString(method).replace('.', '_'), args);
    }
    QString word = span.section(' ', 0, 0);
    // opencode's names for the same tools carry the prefix nebula_ (nebula_task_list)
    if (word.startsWith("nebula_")) {
        const QString bare = word.mid(7);
        if (k.schema.contains(bare)) return checkArgs(bare, span.mid(word.size()));
        if (k.fxNamespaces.contains(bare.section('_', 0, 0))) return "no tool " + word;
        return {};   // not a tool's name (nebula_*, a build target)
    }
    static const QRegularExpression dotted("^[a-z]+\\.[a-z_]+$");
    if (dotted.match(word).hasMatch() && findMethod(word))
        return "write the MCP name " + QString(word).replace('.', '_') + " (the command line form needs the {{cli}} prefix)";
    static const QRegularExpression toolLike("^[a-z][a-z0-9]*(_[a-z0-9]+)+$");
    if (k.schema.contains(word)) return checkArgs(word, span.mid(word.size()));
    if (toolLike.match(word).hasMatch() && k.prefixes.contains(word.section('_', 0, 0))) return "no tool " + word;
    return {};
}

// Every problem with the tool names and calls in a Markdown text, as "<name>:<line>: <problem>"
static QStringList checkKitText(const QString &name, const QString &textIn) {
    const KitTools &k = kitTools();
    // fenced blocks: each line is a span; blanked out of the text (newlines kept) so the inline spans keep their lines
    QStringList lines = textIn.split('\n');
    QList<QPair<int, QString>> spans;
    bool fenced = false;
    for (int i = 0; i < lines.size(); ++i) {
        if (lines[i].trimmed().startsWith("```")) {
            fenced = !fenced;
            lines[i].clear();
        } else if (fenced) {
            if (!lines[i].trimmed().isEmpty()) spans << qMakePair(i + 1, lines[i]);
            lines[i].clear();
        }
    }
    const QString text = lines.join('\n');
    // the call checks below report a span's tool name; the scan of the prose skips it so as not to report it twice
    QString prose = text;
    static const QRegularExpression inlineCode("`(\\s*)([^`]+)`");
    for (auto it = inlineCode.globalMatch(text); it.hasNext();) {
        const QRegularExpressionMatch m = it.next();
        spans << qMakePair(int(text.left(m.capturedStart()).count('\n')) + 1, m.captured(2));
        const qsizetype word = m.captured(2).indexOf(QRegularExpression("\\s"));
        prose.replace(m.capturedStart(2), word < 0 ? m.capturedLength(2) : word, QString(word < 0 ? m.capturedLength(2) : word, ' '));
    }
    QStringList problems;
    for (const auto &s : spans) {
        const QString p = checkSpan(s.second);
        if (!p.isEmpty()) problems << QString("%1:%2: %3").arg(name).arg(s.first).arg(p);
    }
    // names in prose too: a word that starts like a forensic tool (case_, apk_, ...) or a view tool must be one
    static const QRegularExpression token("(?<![\\w./{-])([a-z]+(?:_[a-z0-9]+)+)(?![\\w}])");
    for (auto it = token.globalMatch(prose); it.hasNext();) {
        const QRegularExpressionMatch m = it.next();
        QString t = m.captured(1);
        if (t.startsWith("nebula_")) t = t.mid(7);   // opencode's name for the tool
        const QString ns = t.section('_', 0, 0);
        if ((k.fxNamespaces.contains(ns) || ns == "view") && !k.schema.contains(t))
            problems << QString("%1:%2: %3 is not a tool").arg(name).arg(int(prose.left(m.capturedStart()).count('\n')) + 1).arg(t);
    }
    problems.removeDuplicates();
    return problems;
}

static void reportKitProblems(const QStringList &problems) {
    for (const QString &p : problems) std::printf("FAIL kit %s\n", qPrintable(p));
    failures += problems.size();
}

// Records what a method asks of the nebula window and answers like it would.
struct FakeNebula {
    QList<QPair<QString, QJsonObject>> calls;
    int nextPane = 7;
    QHash<int, QString> states;   // pane -> agent state; panes not here are "no such pane"
    QHash<int, QString> sessions;   // pane -> the opencode session pane.get reports
    QString sessionAnswer;          // agent.launch answers with this session instead of the one it was given
    bool down = false;
    Api api() {
        return [this](const QString &method, const QJsonObject &params) -> QJsonValue {
            calls << qMakePair(method, params);
            if (down) throw Error("nebula is not running (cannot connect to /nonexistent)");
            if (method == "agent.launch") {
                const int pane = nextPane++;
                states[pane] = "working";
                QJsonObject r{{"ok", true}, {"pane", pane}, {"cwd", params["cwd"]}};
                if (params["agent"].toString() == "opencode") r["session"] = sessionAnswer.isEmpty() ? params["session"].toString() : sessionAnswer;
                return r;
            }
            if (method == "ping") return QStringLiteral("pong");
            if (method == "pane.get") {
                const int pane = params["pane"].toInt();
                if (!states.contains(pane)) throw Error("no such pane");
                QJsonObject r{{"id", pane}, {"state", states[pane]}, {"summary", "reading the APK manifest"}};
                if (sessions.contains(pane)) r["agent_session"] = sessions[pane];
                return r;
            }
            throw Error("unexpected call " + method);
        };
    }
    int count(const QString &method) const {
        int n = 0;
        for (const auto &c : calls) n += c.first == method;
        return n;
    }
};

// --- opencode's permission rules, as it applies them: a list of {action, resource, effect}, the last match wins, and
// '*' matches any text ('/' included). A tool whose id evaluates to deny with resource "*" is not in the agent's list.
static bool globMatch(const QString &pattern, const QString &text) {
    return QRegularExpression("^" + QRegularExpression::escape(pattern).replace("\\*", ".*") + "$").match(text).hasMatch();
}

static QString evaluate(const QJsonArray &rules, const QString &action, const QString &resource) {
    QString effect = "allow";   // opencode's base rule: * * allow
    for (const QJsonValue &v : rules) {
        const QJsonObject r = v.toObject();
        if (globMatch(r["action"].toString(), action) && globMatch(r["resource"].toString(), resource)) effect = r["effect"].toString();
    }
    return effect;
}

// The permissions list of an opencode agent file's front matter (the flat form the kit writes)
static QJsonArray agentRules(const QString &text) {
    QJsonArray out;
    const QString front = text.section("\n---", 0, 0);
    const QStringList lines = front.mid(front.indexOf("\npermissions:\n") + 14).split('\n');
    static const QRegularExpression item("^  - action: \"([^\"]*)\"$"), res("^    resource: \"([^\"]*)\"$"), eff("^    effect: ([a-z]+)$");
    for (int i = 0; i + 2 < lines.size(); i += 3) {
        const auto a = item.match(lines[i]), r = res.match(lines[i + 1]), e = eff.match(lines[i + 2]);
        if (!a.hasMatch() || !r.hasMatch() || !e.hasMatch()) break;
        out << QJsonObject{{"action", a.captured(1)}, {"resource", r.captured(1)}, {"effect", e.captured(1)}};
    }
    return out;
}

static QString frontValue(const QString &text, const QString &key) {
    const QString front = text.section("\n---", 0, 0);
    for (const QString &l : front.split('\n'))
        if (l.startsWith(key + ": ")) return l.mid(key.size() + 2);
    return {};
}

// The methods the case plugin offers as tools (the rest act on other cases, or are the harness's own record)
static const QStringList kHiddenFromOpencode{"activity.record", "case.create", "case.list", "case.open"};

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    QTemporaryDir tmp;
    TestEnv::setHome(tmp.path());
    qputenv("NEBULA_SOCKET", "/nonexistent");
    qputenv("NEBULA_CASES_DIR", (tmp.path() + "/cases").toUtf8());
    const QString dir = tmp.path() + "/case-team";

    // --- the kit resources: eight roles with front matter, the playbooks they name, the method and the template ----
    {
        const QStringList files = QDir(":/nebula/forensics/roles").entryList({"*.md"}, QDir::Files, QDir::Name);
        CHECK(files.size() == kRoles.size());
        for (const QString &f : files) {
            const QString text = QString::fromUtf8(readAll(":/nebula/forensics/roles/" + f));
            CHECK(text.startsWith("---\n"));
            const QString front = text.section("\n---", 0, 0);
            for (const char *key : {"\nname: ", "\ntitle: ", "\nsummary: ", "\nplaybooks: [", "\ntools: ["})
                if (!front.contains(key)) { std::printf("FAIL role %s lacks %s\n", qPrintable(f), key + 1); ++failures; }
            CHECK(front.contains("\nname: " + QFileInfo(f).completeBaseName() + "\n"));
            for (const char *section : {"## Mission", "## When you are called in", "## Inputs", "## Tools", "## Procedure", "## Outputs", "## Rules", "## Done when"})
                if (!text.contains(section)) { std::printf("FAIL role %s lacks section %s\n", qPrintable(f), section); ++failures; }
        }
        const QJsonArray roles = roleList();
        CHECK(roles.size() == kRoles.size());
        for (int i = 0; i < roles.size() && i < kRoles.size(); ++i) {
            const QJsonObject r = roles[i].toObject();
            CHECK_EQ(r["name"].toString(), kRoles[i]);
            CHECK(!r["title"].toString().isEmpty());
            CHECK(r["summary"].toString().size() > 20);
        }
        for (const QString &p : kPlaybooks) {
            const QString text = QString::fromUtf8(readAll(":/nebula/forensics/playbooks/" + p + ".md"));
            CHECK(!text.isEmpty());
            for (const char *section : {"## Purpose", "## Prerequisites", "## Steps", "## Record", "## Pitfalls"})
                if (!text.contains(section)) { std::printf("FAIL playbook %s lacks section %s\n", qPrintable(p), section); ++failures; }
        }
        CHECK(QFile::exists(":/nebula/forensics/methodology.md"));
        CHECK(readAll(":/nebula/forensics/AGENTS.case.md").split('\n').size() <= 260);   // agents read it at start: keep it short

        // every playbook a role names exists
        Ctx ctx;
        ctx.cwd = tmp.path();
        const QJsonArray full = call("team.roles", {}, ctx).toArray();
        CHECK(full.size() == kRoles.size());
        for (const QJsonValue &v : full)
            for (const QJsonValue &pb : v.toObject()["playbooks"].toArray())
                if (!kPlaybooks.contains(pb.toString())) { std::printf("FAIL role %s names unknown playbook %s\n", qPrintable(v.toObject()["name"].toString()), qPrintable(pb.toString())); ++failures; }

        // the checker itself: it finds what it is for, and passes what is right
        {
            const auto problems = [](const QString &md) { return checkKitText("t.md", md); };
            const auto one = [&](const QString &md, const char *needle) {
                const QStringList p = problems(md);
                if (p.size() != 1 || !p[0].contains(needle)) {
                    std::printf("FAIL checker on [%s]: [%s] lacks [%s]\n", qPrintable(md), qPrintable(p.join(" | ")), needle);
                    ++failures;
                }
            };
            one("Run `case_infoo` first.", "no tool case_infoo");
            one("then `apk_triage evidnce=E-0001`.", "apk_triage has no parameter evidnce");
            one("`android_shell device=emulator-5554 command=\"id\"`", "android_shell has no parameter device");
            one("`emulator_start name=case-lab`", "emulator_start has no parameter name");
            one("`emulator_start headless=true`", "emulator_start needs avd");
            one("`case_custody last=all`", "last is a number");
            one("`report_build include_drafts=no`", "include_drafts is true or false");
            one("`qemu_start ...`", "is not key=value");
            one("`native_gdb target=qemu:1234 ...`", "is not key=value");
            one("`frida_run {\"device\": \"emulator-5554\"}`", "not as a JSON object");
            one("`finding_add title=\"x summary=y evidence=E-0001`", "no closing quote");
            one("`finding_add title=x summary=y evidence=[\"E-0001\"`", "not a closed JSON list");
            one("`derived.seal id=D-0001`", "write the MCP name derived_seal");
            one("`{{cli}} case.infoo`", "no method case.infoo");
            one("`{{cli}} task.list rol=web`", "task_list has no parameter rol");
            one("`view_export format=pdf`", "view_export needs view");
            one("`send_text pane=<n> txt=\"go\"`", "send_text has no parameter txt");
            one("In prose, derived_sael is a typo.", "derived_sael is not a tool");
            one("```\nnative_lldb device=emulator-5554 package=com.example.app\n```", "native_lldb has no parameter device");
            one("`task_update\nid=T-001 status=claimed staus=done`", "task_update has no parameter staus");
            const QStringList fine = problems(
                "Use `case_info`, then `task_update id=<T> status=claimed`, `finding_add title=\"A B\" summary='c d' evidence=E-0001,D-0002 "
                "steps=[\"web_routes evidence=E-0001\", \"flow 12\"]`, `frida_run device=emulator-5554 package=com.example.app "
                "script=trace-java params={\"classes\": [\"com.example.*\"]}`, `case_custody last=1`, `{{cli}} help apk.triage`, "
                "`{{cli}} task.list role=web`, `view_show file=reports/<report>.neb`, `lab_devices`, `case.json`, {{case_id}}, "
                "`allowBackup=true`, `wait_for_state pane=<n>`, `whoami`, `task_add role=<author's role> title=\"Rework F-003\"` and "
                "`derived_begin kind=tshark inputs=E-0003`.");
            if (!fine.isEmpty()) {
                std::printf("FAIL checker refuses correct calls: %s\n", qPrintable(fine.join(" | ")));
                ++failures;
            }
        }

        // every name and call in the kit is a tool and a parameter agents are actually given
        QStringList kit{":/nebula/forensics/AGENTS.case.md", ":/nebula/forensics/methodology.md", ":/nebula/forensics/README.md"};
        for (const QString &f : files) kit << ":/nebula/forensics/roles/" + f;
        for (const QString &p : QDir(":/nebula/forensics/playbooks").entryList({"*.md"}, QDir::Files, QDir::Name)) kit << ":/nebula/forensics/playbooks/" + p;
        for (const QString &p : QDir(":/nebula/forensics/opencode/commands").entryList({"*.md"}, QDir::Files, QDir::Name))
            kit << ":/nebula/forensics/opencode/commands/" + p;
        // the agent preamble, with its role filled in (the kit renders it per role)
        reportKitProblems(checkKitText("opencode/agent.md", QString::fromUtf8(readAll(":/nebula/forensics/opencode/agent.md")).replace("{{role}}", "web")));
        int calls = 0;
        for (const QString &path : kit) {
            const QString text = QString::fromUtf8(readAll(path));
            reportKitProblems(checkKitText(QFileInfo(path).fileName(), text));
            static const QRegularExpression call("`[a-z]+_[a-z_]+ [a-z_]+=");
            calls += int(text.count(call));
        }
        CHECK(calls > 100);   // the kit teaches by example: the check above has something to check
        reportKitProblems(checkKitText("mcpInstructions", mcpInstructions()));

        // a role's tools (its opencode agent's list): every glob names a method, and every nebula tool its brief's Tools
        // section teaches is among them, so an agent is never told to use a tool it does not have
        for (const QString &f : files) {
            const QString text = QString::fromUtf8(readAll(":/nebula/forensics/roles/" + f));
            const QString role = QFileInfo(f).completeBaseName();
            const QString list = frontValue(text, "tools");
            CHECK(list.startsWith('[') && list.endsWith(']'));
            QStringList globs;
            for (const QString &g : list.mid(1, list.size() - 2).split(',', Qt::SkipEmptyParts)) globs << g.trimmed();
            QSet<QString> methods;
            for (const QString &g : globs) {
                int n = 0;
                for (const Method &m : allMethods())
                    if (globMatch(g, m.name)) { methods << m.name; ++n; }
                if (!n) { std::printf("FAIL role %s: tools glob %s names no method\n", qPrintable(role), qPrintable(g)); ++failures; }
            }
            CHECK(methods.contains("team.context"));
            CHECK(!methods.contains("activity.record"));
            const QString tools = text.section("## Tools", 1, 1).section("\n## ", 0, 0);
            static const QRegularExpression span("`([a-z]+_[a-z_]+)");
            for (auto it = span.globalMatch(tools); it.hasNext();) {
                const QString t = it.next().captured(1);
                const Method *m = nullptr;
                for (const Method &x : allMethods())
                    if (QString(x.name).replace('.', '_') == t) m = &x;
                if (m && !methods.contains(m->name)) { std::printf("FAIL role %s teaches %s but its tools lack %s\n", qPrintable(role), qPrintable(t), qPrintable(m->name)); ++failures; }
            }
            // the reviewer runs no live step and the reporter none either; the lead examines nothing live itself
            if (role == "reviewer" || role == "reporter" || role == "lead")
                for (const QString &n : methods)
                    if (findMethod(n)->kind == Method::Active) { std::printf("FAIL role %s has the active method %s\n", qPrintable(role), qPrintable(n)); ++failures; }
            if (role == "reviewer") CHECK(methods.contains("finding.review"));
            if (role != "reviewer") CHECK(!methods.contains("finding.review"));
        }

        // AGENTS.md is where agents look a tool up: every method a case uses is in it
        const QString agentsTpl = QString::fromUtf8(readAll(":/nebula/forensics/AGENTS.case.md"));
        static const QStringList outsideCase{"case.create", "case.list", "case.open"};
        for (const Method &m : allMethods())
            if (!outsideCase.contains(m.name) && !agentsTpl.contains("`" + QString(m.name).replace('.', '_') + "`")) {
                std::printf("FAIL AGENTS.case.md does not name %s\n", qPrintable(QString(m.name).replace('.', '_')));
                ++failures;
            }
    }

    // --- case.create installs the kit ------------------------------------------------------------------------------
    Ctx ctx;
    ctx.actor = "examiner";
    ctx.cwd = tmp.path();
    const QJsonObject created = call("case.create", {{"title", "Example app review"}, {"dir", dir}, {"purpose", "Which servers does the app send account data to?"},
                                                     {"authorized_by", "Ana Lima (CISO, Example Ltd)"}, {"reference", "ENG-2026-041"},
                                                     {"hosts", QJsonArray{"example.com", "*.api.example.com"}}, {"packages", "com.example.app"},
                                                     {"rules", QJsonArray{"test accounts only"}}, {"open", false}},
                                      ctx).toObject();
    auto c = Case::open(dir);
    CHECK_EQ(created["case"].toString(), c->id());

    QStringList expected{"AGENTS.md", "CLAUDE.md", "GEMINI.md", ".mcp.json", ".gemini/settings.json", ".nebula/methodology.md",
                         "opencode.jsonc", ".opencode/plugins/nebula.js", ".nebula/opencode/methods.json"};
    for (const QString &r : kRoles)
        expected << ".nebula/roles/" + r + ".md" << ".claude/agents/forensic-" + r + ".md" << ".opencode/agents/forensic/" + r + ".md";
    for (const QString &p : kPlaybooks) expected << ".nebula/playbooks/" + p + ".md" << ".opencode/skills/playbook-" + p + "/SKILL.md";
    for (const char *cmd : {"status", "plan", "review", "report", "verify"}) expected << QString(".opencode/commands/case/%1.md").arg(cmd);
    for (const QString &f : expected)
        if (!QFile::exists(dir + "/" + f)) { std::printf("FAIL kit file missing: %s\n", qPrintable(f)); ++failures; }

    const QString agentsMd = QString::fromUtf8(readAll(dir + "/AGENTS.md"));
    CHECK(agentsMd.contains(c->id()));
    CHECK(agentsMd.contains("Example app review"));
    // the authorization and the scope change while the case runs: AGENTS.md points at team_context, which is current,
    // instead of a copy that would go stale after the next case_scope
    CHECK(!agentsMd.contains("`*.api.example.com`"));
    CHECK(!agentsMd.contains("ENG-2026-041"));
    CHECK(!agentsMd.contains("test accounts only"));
    CHECK(agentsMd.contains("`team_context role=<your role>`"));
    CHECK(agentsMd.contains("Which servers does the app send account data to?"));
    CHECK(agentsMd.contains(dir));
    CHECK(agentsMd.contains("| `mobile-dynamic` |"));
    CHECK(!agentsMd.contains(QRegularExpression("\\{\\{[a-z_]+\\}\\}")));   // every placeholder filled
    CHECK_EQ(QString::fromUtf8(readAll(dir + "/CLAUDE.md")), "@AGENTS.md\n");
    CHECK(readAll(dir + "/.nebula/roles/lead.md") == readAll(":/nebula/forensics/roles/lead.md"));
    CHECK(readAll(dir + "/.nebula/methodology.md") == readAll(":/nebula/forensics/methodology.md"));

    const QString sub = QString::fromUtf8(readAll(dir + "/.claude/agents/forensic-reviewer.md"));
    CHECK(sub.startsWith("---\nname: forensic-reviewer\ndescription: \""));
    CHECK(sub.contains("Read AGENTS.md first"));
    CHECK(sub.contains("## Mission"));
    CHECK(!sub.contains("\nplaybooks: ["));   // the role's own front matter is not repeated in the body

    // what the case gets (the template filled in, and the lines team.cpp writes itself) passes the same check
    {
        QString rendered = agentsMd;
        rendered.replace(QCoreApplication::applicationFilePath() + " fx", "{{cli}}");
        CHECK(rendered.contains("`{{cli}} case.info`"));
        reportKitProblems(checkKitText("AGENTS.md", rendered));
        for (const QString &r : kRoles)
            reportKitProblems(checkKitText("forensic-" + r + ".md", QString::fromUtf8(readAll(dir + "/.claude/agents/forensic-" + r + ".md"))));
    }

    const QJsonObject mcp = readObject(dir + "/.mcp.json")["mcpServers"].toObject()["nebula"].toObject();
    CHECK_EQ(mcp["command"].toString(), QCoreApplication::applicationFilePath());
    CHECK(mcp["args"].toArray() == QJsonArray{"mcp"});
    CHECK_EQ(mcp["env"].toObject()["NEBULA_CASE"].toString(), c->dir());
    CHECK(!QFile::exists(dir + "/opencode.json"));   // opencode 1's config is not written any more

    // --- opencode: the project config, the plugin, the agents, the skills, the commands, the method list ----------------
    const QString fxProgram = [] {
        const QString sibling = QCoreApplication::applicationDirPath() + "/nebula-fx" +
                                (QFileInfo(QCoreApplication::applicationFilePath()).suffix() == "exe" ? ".exe" : "");
        return sibling;
    }();
    const QJsonArray fxCommand = QFileInfo(fxProgram).isFile() ? QJsonArray{fxProgram} : QJsonArray{QCoreApplication::applicationFilePath(), "fx"};
    QJsonArray projectRules;
    {
        const QJsonObject cfg = readObject(dir + "/opencode.jsonc");
        CHECK_EQ(cfg["$schema"].toString(), "https://opencode.ai/config.json");
        CHECK_EQ(cfg["default_agent"].toString(), "forensic/lead");
        const QJsonObject neb = cfg["mcp"].toObject()["servers"].toObject()["nebula"].toObject();
        CHECK_EQ(neb["type"].toString(), "local");
        CHECK(neb["disabled"].toBool());   // the user's global nebula MCP server is off in the case: the plugin's tools replace it
        CHECK(neb["command"].toArray() == (QJsonArray{QCoreApplication::applicationFilePath(), "mcp"}));
        // nothing of the user's own opencode setup in the case: no MCP server starts (theirs included), and no plugin
        // but the case's loads, wherever the case folder is (opencode's policies: the last matching statement wins)
        const QJsonArray policies = cfg["policies"].toArray();
        for (const char *server : {"nebula", "context7", "my-tools", "a.b"}) CHECK_EQ(evaluate(policies, "mcp.use", server), "deny");
        CHECK_EQ(evaluate(policies, "plugin.use", dir + "/.opencode/plugins/nebula.js"), "allow");
        CHECK_EQ(evaluate(policies, "plugin.use", "C:\\cases\\c1\\.opencode\\plugins\\nebula.js"), "allow");
        for (const QString &plugin : {tmp.path() + "/.config/opencode/plugins/nebula.js", tmp.path() + "/.config/opencode/plugins/other.js",
                                      dir + "/.opencode/plugins/other.js", QStringLiteral("opencode-wakatime"), QStringLiteral("@acme/opencode-plugin")})
            CHECK_EQ(evaluate(policies, "plugin.use", plugin), "deny");
        CHECK_EQ(evaluate(policies, "provider.use", "anthropic"), "allow");   // nothing else is denied
        CHECK_EQ(evaluate(policies, "skill.use", "apk-static"), "allow");
        projectRules = cfg["permissions"].toArray();
        CHECK_EQ(evaluate(projectRules, "nebula_active", "web.acquire:url=https://example.com/"), "ask");
        CHECK_EQ(evaluate(projectRules, "nebula_authority", "case.scope:add_hosts=x"), "ask");
        for (const char *f : {"evidence/E-0001/app.apk", "derived/D-0001-apk/derived.json", "derived/D-0001-apk/MANIFEST.sha256", "reports/r.neb",
                              "custody.log", "case.json", ".nebula/results/20261218T120000Z-shell-call_1.out",
                              "scope.json", "findings.json", "tasks.json", "timeline.json", ".nebula/roles/web.md", ".opencode/plugins/nebula.js",
                              "opencode.jsonc", "AGENTS.md", "CLAUDE.md", "GEMINI.md",
                              // anything else in the case too: agents write under notes/ and work/ only
                              "loose.md", "tools/helper.py", "notesx/a.md"})
            if (evaluate(projectRules, "edit", f) != "deny") { std::printf("FAIL the case lets agents edit %s\n", f); ++failures; }
        for (const char *f : {"notes/plan.md", "work/x.txt", "notes/T-001/README.md"})
            if (evaluate(projectRules, "edit", f) != "allow") { std::printf("FAIL the case keeps agents from editing %s\n", f); ++failures; }
        // derived/: the case plugin answers (an open artifact its role began: allow; anything else: deny)
        for (const char *f : {"derived/D-0001-apk/AndroidManifest.xml", "derived/D-0002-tshark/conv.txt", "derived/loose.txt"})
            CHECK_EQ(evaluate(projectRules, "edit", f), "ask");
        CHECK_EQ(evaluate(projectRules, "external_directory", "/etc/passwd"), "ask");
        // opencode's own copies of the results it cut stay out of the case's reach (the plugin keeps large ones in the case)
        CHECK_EQ(evaluate(projectRules, "external_directory", "/home/u/.local/share/opencode/tool-output/*"), "deny");
        CHECK_EQ(evaluate(projectRules, "external_directory", "C:\\Users\\u\\.local\\share\\opencode\\tool-output\\*"), "deny");
        CHECK_EQ(evaluate(projectRules, "external_directory", "/home/u/.local/share/opencode/shell/abc/*"), "ask");
        CHECK_EQ(evaluate(projectRules, "websearch", "anything"), "ask");
        CHECK_EQ(evaluate(projectRules, "skill", "playbook-apk-static"), "allow");
        CHECK_EQ(evaluate(projectRules, "skill", "my-own-skill"), "deny");
    }
    {
        const QString plugin = QString::fromUtf8(readAll(dir + "/.opencode/plugins/nebula.js"));
        const QString baked = "const BAKED_FX = " + QString::fromUtf8(QJsonDocument(fxCommand).toJson(QJsonDocument::Compact)) + ";";
        CHECK(plugin.contains("\n" + baked + "\n"));
        QString source = QString::fromUtf8(readAll(":/nebula/forensics/opencode/nebula.js"));
        CHECK(source.count("\nconst BAKED_FX = [];\n") == 1);
        CHECK_EQ(plugin, source.replace("const BAKED_FX = [];", baked));   // the plugin as shipped, with only the command filled in
        CHECK(plugin.contains("export default {\n  id: \"nebula\","));
    }
    {
        const QJsonArray listed = QJsonDocument::fromJson(readAll(dir + "/.nebula/opencode/methods.json")).array();
        CHECK(listed.size() == allMethods().size());
        for (int i = 0; i < listed.size() && i < allMethods().size(); ++i) {
            const QJsonObject m = listed[i].toObject();
            CHECK_EQ(m["name"].toString(), allMethods()[i].name);
            CHECK(m["schema"].toObject() == allMethods()[i].schema);
            CHECK(QStringList({"read", "write", "active"}).contains(m["kind"].toString()));
        }
    }
    for (const QString &r : kRoles) {
        const QString text = QString::fromUtf8(readAll(dir + "/.opencode/agents/forensic/" + r + ".md"));
        CHECK(text.startsWith("---\ndescription: \""));
        CHECK_EQ(frontValue(text, "mode"), r == "lead" ? "primary" : "all");
        CHECK(frontValue(text, "color").startsWith("\"#"));
        CHECK(text.contains("You are the "));
        CHECK(text.contains("(role `" + r + "`) on case " + c->id()));
        CHECK(text.contains("`nebula_team_context role=" + r + "`"));
        CHECK(text.contains("## Mission"));   // the brief follows the preamble
        CHECK(!text.contains("\nplaybooks: ["));
        CHECK(!text.contains("{{"));
        CHECK(text.contains(QString("from outside the case, ask ") + (r == "lead" ? "the examiner" : "the lead") + "; `nebula_toolkit_doctor`"));
        reportKitProblems(checkKitText("forensic/" + r + ".md", text));
        // the tools the agent ends up with are exactly its role's (from team.brief, which reads the role's tools: list)
        Ctx any;
        any.cwd = tmp.path();
        QSet<QString> want;
        for (const QJsonValue &v : call("team.brief", {{"role", r}, {"playbooks", false}}, any).toObject()["tools"].toArray()) want << v.toString();
        CHECK(!want.isEmpty());
        QJsonArray rules = projectRules;
        for (const QJsonValue &v : agentRules(text)) rules << v;
        CHECK(agentRules(text).size() > 5);
        QSet<QString> got;
        for (const Method &m : allMethods())
            if (!kHiddenFromOpencode.contains(m.name) && evaluate(rules, "nebula_" + QString(m.name).replace('.', '_'), "*") != "deny") got << m.name;
        if (got != want) {
            std::printf("FAIL forensic/%s has tools [%s], its role [%s]\n", qPrintable(r), qPrintable(QStringList(got.values()).join(",")),
                        qPrintable(QStringList(want.values()).join(",")));
            ++failures;
        }
        CHECK_EQ(evaluate(rules, "nebula_unavailable", "*"), "allow");
        // live steps and authority changes still ask (the reviewer runs none), whatever the agent's deny-all said
        CHECK_EQ(evaluate(rules, "nebula_active", "web.acquire:url=https://example.com/"), r == "reviewer" ? "deny" : "ask");
        CHECK_EQ(evaluate(rules, "nebula_authority", "case.scope:add_hosts=x"), "ask");
        // only the lead starts subagents, and only the case's roles
        CHECK_EQ(evaluate(rules, "subagent", "forensic/web"), r == "lead" ? "allow" : "deny");
        CHECK_EQ(evaluate(rules, "subagent", "general"), "deny");
        CHECK_EQ(evaluate(rules, "edit", "notes/plan.md"), r == "reviewer" ? "deny" : "allow");
        CHECK_EQ(evaluate(rules, "edit", "evidence/E-0001/x"), "deny");
        // no Code Mode (`execute` does HTTP past the case's checks); opencode's own tools stay
        CHECK_EQ(evaluate(rules, "execute", "*"), "deny");
        for (const char *tool : {"read", "grep", "glob", "shell", "webfetch"}) CHECK_EQ(evaluate(rules, tool, "*"), "allow");
    }
    for (const QString &p : kPlaybooks) {
        const QString text = QString::fromUtf8(readAll(dir + "/.opencode/skills/playbook-" + p + "/SKILL.md"));
        CHECK(text.startsWith("---\nname: playbook-" + p + "\ndescription: \""));
        CHECK(frontValue(text, "description").size() > 30);
        CHECK(text.endsWith(QString::fromUtf8(readAll(":/nebula/forensics/playbooks/" + p + ".md"))));
    }
    for (const char *cmd : {"status", "plan", "review", "report", "verify"}) {
        const QByteArray text = readAll(dir + "/.opencode/commands/case/" + QString(cmd) + ".md");
        CHECK(text == readAll(":/nebula/forensics/opencode/commands/" + QString(cmd) + ".md"));
        CHECK(text.startsWith("---\ndescription: "));
        CHECK(text.contains("\nagent: forensic/"));
    }
    CHECK(QString::fromUtf8(readAll(dir + "/.opencode/commands/case/review.md")).contains("agent: forensic/reviewer\nsubtask: true\n"));
    CHECK_EQ(readObject(dir + "/.gemini/settings.json")["mcpServers"].toObject()["nebula"].toObject()["env"].toObject()["NEBULA_CASE"].toString(), c->dir());

    // one custody entry lists every file it wrote, with the SHA-256 of what it wrote
    CHECK(countAction(*c, "kit.installed") == 1);
    {
        const QJsonArray written = lastAction(*c, "kit.installed")["details"].toObject()["files"].toArray();
        CHECK(written.size() == expected.size());
        for (const QJsonValue &v : written) {
            const QString f = v.toObject()["file"].toString();
            CHECK_EQ(v.toObject()["sha256"].toString(), sha256Hex(readAll(dir + "/" + f)));
        }
    }
    CHECK(c->verify()["ok"].toBool());

    // a second install keeps what is there and records only what it writes
    {
        QFile f(dir + "/AGENTS.md");
        QFile::setPermissions(f.fileName(), QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        CHECK(f.open(QIODevice::WriteOnly));
        f.write("edited by the lead\n");
        f.close();
        installCaseKit(*c, "examiner");
        CHECK_EQ(QString::fromUtf8(readAll(dir + "/AGENTS.md")), "edited by the lead\n");
        CHECK(countAction(*c, "kit.installed") == 1);   // nothing written, nothing recorded
        TestEnv::unlink(dir + "/.nebula/playbooks/reporting.md");
        installCaseKit(*c, "examiner");
        CHECK(countAction(*c, "kit.installed") == 2);
        const QJsonObject d = lastAction(*c, "kit.installed")["details"].toObject();
        CHECK(d["files"].toArray().size() == 1);
        CHECK_EQ(d["files"].toArray()[0].toObject()["file"].toString(), ".nebula/playbooks/reporting.md");
        CHECK(d["kept"].toArray().contains(QJsonValue("AGENTS.md")));
        CHECK_EQ(QString::fromUtf8(readAll(dir + "/AGENTS.md")), "edited by the lead\n");
    }

    // --- team.brief: the case's copy inside a case, the built-in one elsewhere ----------------------------------------
    {
        Ctx in;
        in.cwd = dir + "/notes";
        const QJsonObject b = call("team.brief", {{"role", "mobile-dynamic"}}, in).toObject();
        CHECK(b["brief"].toString().contains("## Procedure"));
        CHECK(b["source"].toString().startsWith(c->dir()));
        CHECK(!b["playbooks"].toArray().isEmpty());
        CHECK(b["playbooks"].toArray()[0].toObject()["text"].toString().contains("## Steps"));
        Ctx out;
        out.cwd = tmp.path();
        const QJsonObject b2 = call("team.brief", {{"role", "reviewer"}, {"playbooks", false}}, out).toObject();
        CHECK_EQ(b2["source"].toString(), "built-in");
        CHECK(!b2["playbooks"].toArray().isEmpty() && !b2["playbooks"].toArray()[0].toObject().contains("text"));
        CHECK_THROWS(call("team.brief", {{"role", "hacker"}}, out), "unknown role");
    }

    // --- team.launch: a coding agent in a pane, with its role and the case in its environment -------------------------
    FakeNebula neb;
    Ctx lead;
    lead.actor = "lead";
    lead.cwd = dir;
    lead.api = neb.api();
    {
        // opencode by default: the role's agent forensic/<role> on a session nebula chooses; the role comes from the
        // agent (the case plugin), so the pane's environment names only the case
        const QJsonObject r = call("team.launch", {{"role", "web"}}, lead).toObject();
        CHECK(r["pane"].toInt() == 7);
        CHECK(neb.calls.size() == 1);
        CHECK_EQ(neb.calls[0].first, "agent.launch");
        const QJsonObject a = neb.calls[0].second;
        CHECK_EQ(a["agent"].toString(), "opencode");
        CHECK_EQ(a["harness_agent"].toString(), "forensic/web");
        CHECK(QRegularExpression("^ses_[0-9a-z]{26}$").match(a["session"].toString()).hasMatch());
        CHECK_EQ(a["cwd"].toString(), c->dir());
        CHECK_EQ(a["where"].toString(), "split-right");
        CHECK(a["env"].toObject() == (QJsonObject{{"NEBULA_CASE", c->dir()}}));
        CHECK(a["prompt"].toString().startsWith("You are the "));
        CHECK(a["prompt"].toString().contains("(role web) on case " + c->id()));
        CHECK(a["prompt"].toString().endsWith("check the board with nebula_task_list role=web and start."));
        CHECK(!a.contains("model"));
        CHECK_EQ(r["harness_agent"].toString(), "forensic/web");
        CHECK_EQ(r["session"].toString(), a["session"].toString());
        const QJsonObject team = c->state()["team"].toObject();
        const QJsonObject web = team["web"].toObject();
        CHECK(web["pane"].toInt() == 7);
        CHECK_EQ(web["agent"].toString(), "opencode");
        CHECK_EQ(web["harness_agent"].toString(), "forensic/web");
        CHECK_EQ(web["session"].toString(), a["session"].toString());
        CHECK_EQ(web["by"].toString(), "lead");
        CHECK(!web["started"].toString().isEmpty());
        CHECK_EQ(c->custody(1)[0].toObject()["action"].toString(), "team.launch");
        CHECK_EQ(c->custody(1)[0].toObject()["actor"].toString(), "lead");

        // the session nebula answers with is the one recorded (agent.launch may have chosen another)
        neb.sessionAnswer = "ses_fromthewindow0000000000000";
        const QJsonObject n = call("team.launch", {{"role", "native"}, {"model", "fake/fake-1"}}, lead).toObject();
        CHECK_EQ(n["session"].toString(), "ses_fromthewindow0000000000000");
        CHECK_EQ(c->state()["team"].toObject()["native"].toObject()["session"].toString(), "ses_fromthewindow0000000000000");
        CHECK_EQ(c->state()["team"].toObject()["native"].toObject()["model"].toString(), "fake/fake-1");
        CHECK_EQ(neb.calls.last().second["model"].toString(), "fake/fake-1");
        neb.sessionAnswer.clear();

        // other agents start as before: NEBULA_ROLE in the environment, AGENTS.md and the brief in the prompt
        call("team.launch", {{"role", "network"}, {"agent", "claude"}}, lead);
        const QJsonObject cl = neb.calls.last().second;
        CHECK_EQ(cl["agent"].toString(), "claude");
        CHECK_EQ(cl["env"].toObject()["NEBULA_ROLE"].toString(), "network");
        CHECK_EQ(cl["env"].toObject()["NEBULA_CASE"].toString(), c->dir());
        CHECK(!cl.contains("harness_agent") && !cl.contains("session"));
        CHECK(cl["prompt"].toString().contains(".nebula/roles/network.md"));
        CHECK(cl["prompt"].toString().endsWith("check the board with task_list role=network and start."));
        CHECK(!c->state()["team"].toObject()["network"].toObject().contains("session"));

        call("team.launch", {{"role", "mobile-static"}, {"agent", "codex"}, {"model", "gpt-5"}, {"where", "tab"}, {"prompt", "decode E-0001 first."}}, lead);
        const QJsonObject b = neb.calls.last().second;
        CHECK_EQ(b["agent"].toString(), "codex");
        CHECK_EQ(b["model"].toString(), "gpt-5");
        CHECK_EQ(b["where"].toString(), "tab");
        CHECK(b["prompt"].toString().endsWith("then decode E-0001 first."));

        // refusals happen before anything reaches the window
        const int before = neb.calls.size();
        CHECK_THROWS(call("team.launch", {{"role", "hacker"}}, lead), "unknown role");
        CHECK_THROWS(call("team.launch", {{"role", "web"}, {"where", "space"}}, lead), "where is one of");
        CHECK_THROWS(call("team.launch", {{"role", "web"}, {"agent", "shell"}}, lead), "coding agent");
        CHECK_THROWS(call("team.launch", {}, lead), "missing parameter role");
        CHECK(neb.calls.size() == before);
        CHECK_EQ(c->custody(1)[0].toObject()["details"].toObject()["outcome"].toString(), "error");

        // relaunching a role replaces the member and says which pane it replaced
        const QJsonObject again = call("team.launch", {{"role", "web"}}, lead).toObject();
        CHECK(again["replaced_pane"].toInt() == 7);
        CHECK(c->state()["team"].toObject()["web"].toObject()["pane"].toInt() == again["pane"].toInt());
    }

    // --- team.assemble: validates every role first, then starts them stacked to the right ------------------------------
    {
        const int before = neb.calls.size();
        CHECK_THROWS(call("team.assemble", {{"roles", QJsonArray{"reviewer", "nobody"}}}, lead), "unknown role");
        CHECK(neb.calls.size() == before);
        const QJsonObject r = call("team.assemble", {{"roles", "lead,reviewer,reporter"}}, lead).toObject();
        CHECK(r["members"].toArray().size() == 3);
        CHECK(!r.contains("errors"));
        CHECK(neb.calls.size() == before + 3);
        CHECK_EQ(neb.calls[before].second["where"].toString(), "split-right");
        CHECK_EQ(neb.calls[before + 1].second["where"].toString(), "split-down");
        CHECK_EQ(neb.calls[before + 2].second["where"].toString(), "split-down");
        CHECK_EQ(neb.calls[before + 2].second["harness_agent"].toString(), "forensic/reporter");
        CHECK(!neb.calls[before + 2].second["env"].toObject().contains("NEBULA_ROLE"));
        // another agent for all of them
        const QJsonObject cx = call("team.assemble", {{"roles", "network"}, {"agent", "codex"}}, lead).toObject();
        CHECK(cx["members"].toArray().size() == 1);
        CHECK_EQ(neb.calls.last().second["env"].toObject()["NEBULA_ROLE"].toString(), "network");
    }

    // a case made without the kit gets it when its first teammate starts
    {
        auto bare = Case::create(tmp.path() + "/bare", {{"title", "Bare"}}, {{"authorization", QJsonObject{{"authorized_by", "x"}, {"reference", "y"}}}}, "examiner");
        Ctx b;
        b.cwd = bare->dir();
        b.api = neb.api();
        CHECK(!QFile::exists(bare->path("AGENTS.md")));
        call("team.launch", {{"role", "lead"}}, b);
        CHECK(QFile::exists(bare->path("AGENTS.md")));
        CHECK(QFile::exists(bare->path(".nebula/roles/lead.md")));
    }

    // --- team.status: works with the window, without it, and when panes are gone ---------------------------------------
    {
        Ctx exam;
        exam.actor = "web";
        exam.cwd = dir;
        call("task.add", {{"title", "Map the routes"}, {"role", "web"}}, exam);
        call("task.add", {{"title", "Pull the APK"}, {"role", "mobile-dynamic"}}, exam);
        call("task.update", {{"id", "T-002"}, {"status", "blocked"}, {"notes", "no device in scope"}}, exam);
        call("task.add", {{"title", "Who owns this?"}}, exam);
        QFile src(tmp.path() + "/capture.har");
        CHECK(src.open(QIODevice::WriteOnly));
        src.write("{\"log\": {}}");
        src.close();
        call("evidence.add", {{"path", src.fileName()}, {"description", "a capture"}}, exam);
        call("finding.add", {{"title", "A finding"}, {"summary", "s"}, {"evidence", QJsonArray{"E-0001"}}, {"severity", "low"}}, exam);

        const QJsonObject teamNow = c->state()["team"].toObject();
        const int webPane = teamNow["web"].toObject()["pane"].toInt();
        neb.states.remove(teamNow["mobile-static"].toObject()["pane"].toInt());   // the mobile-static pane was closed
        neb.states[webPane] = "idle";
        neb.sessions[webPane] = "ses_anothersession000000000000";   // the examiner switched the pane to another session

        // a subagent session the lead's opencode session started, as the case plugin reports it: with the child's own
        // identity, so the session ids are in "via" (parameters that look like tokens are masked)
        Ctx plugin;
        plugin.actor = "web";
        plugin.cwd = dir;
        plugin.harness = "opencode";
        plugin.session = "ses_child000000000000000000000";
        plugin.parentSession = "ses_leadsession00000000000000";
        plugin.agentId = "forensic/web";
        call("activity.record", {{"kind", "session"}, {"agent", "forensic/web"}, {"summary", "subagent session started"}}, plugin);

        Ctx s;
        s.cwd = dir;
        s.api = neb.api();
        QJsonObject st = call("team.status", {}, s).toObject();
        CHECK_EQ(st["nebula"].toString(), "reachable");
        QHash<QString, QString> states;
        QHash<QString, QJsonObject> byRole;
        for (const QJsonValue &v : st["members"].toArray()) {
            states[v.toObject()["role"].toString()] = v.toObject()["state"].toString();
            byRole[v.toObject()["role"].toString()] = v.toObject();
        }
        CHECK_EQ(states["mobile-static"], "gone");
        CHECK_EQ(states["web"], "idle");
        CHECK_EQ(states["reviewer"], "working");
        CHECK_EQ(st["members"].toArray()[0].toObject()["role"].toString(), "lead");   // listed in the team's order
        // each member's harness session, and the one its pane reports now when it moved on
        CHECK_EQ(byRole["web"]["session"].toString(), teamNow["web"].toObject()["session"].toString());
        CHECK_EQ(byRole["web"]["harness_agent"].toString(), "forensic/web");
        CHECK_EQ(byRole["web"]["pane_session"].toString(), "ses_anothersession000000000000");
        CHECK(!byRole["reviewer"].contains("pane_session"));
        const QJsonArray subs = st["subagents"].toArray();
        CHECK(subs.size() == 1);
        CHECK_EQ(subs[0].toObject()["session"].toString(), "ses_child000000000000000000000");
        CHECK_EQ(subs[0].toObject()["agent"].toString(), "forensic/web");
        CHECK_EQ(subs[0].toObject()["by"].toString(), "web");
        CHECK_EQ(subs[0].toObject()["parent_session"].toString(), "ses_leadsession00000000000000");
        const QJsonObject tasks = st["tasks"].toObject();
        CHECK(tasks["web"].toObject()["open"].toInt() == 1);
        CHECK(tasks["mobile-dynamic"].toObject()["blocked"].toInt() == 1);
        CHECK(tasks["(unassigned)"].toObject()["open"].toInt() == 1);
        CHECK(st["blocked"].toArray().size() == 1);
        CHECK_EQ(st["blocked"].toArray()[0].toObject()["notes"].toString(), "no device in scope");
        CHECK(st["awaiting_review"].toArray().size() == 1);
        CHECK_EQ(st["awaiting_review"].toArray()[0].toObject()["id"].toString(), "F-001");

        // nebula not running: every member is "unknown", and it gives up after the first failed call
        neb.down = true;
        const int before = neb.calls.size();
        st = call("team.status", {}, s).toObject();
        CHECK(neb.calls.size() == before + 1);
        CHECK(st["nebula"].toString().startsWith("unreachable"));
        for (const QJsonValue &v : st["members"].toArray()) CHECK_EQ(v.toObject()["state"].toString(), "unknown");
        CHECK(st["tasks"].toObject()["web"].toObject()["open"].toInt() == 1);

        // no way to reach a window at all
        Ctx none;
        none.cwd = dir;
        st = call("team.status", {}, none).toObject();
        CHECK(st["members"].toArray().size() == 7);
        CHECK_EQ(st["members"].toArray()[0].toObject()["state"].toString(), "unknown");
    }

    // --- a verified finding whose review went stale is back among those awaiting review -----------------------------
    {
        auto st = Case::create(tmp.path() + "/stale", {{"title", "Stale"}}, {{"authorization", QJsonObject{{"authorized_by", "x"}, {"reference", "y"}}}}, "examiner");
        QFile src(tmp.path() + "/log.txt");
        CHECK(src.open(QIODevice::WriteOnly));
        src.write("GET /api/login 200\n");
        src.close();
        Ctx web;
        web.actor = "web";
        web.cwd = st->dir();
        call("evidence.add", {{"path", src.fileName()}}, web);
        call("finding.add", {{"title", "Login over HTTP"}, {"summary", "s"}, {"evidence", QJsonArray{"E-0001"}}}, web);
        Ctx rev;
        rev.actor = "reviewer";
        rev.cwd = st->dir();
        call("finding.review", {{"id", "F-001"}, {"verdict", "verified"}, {"notes", "re-read E-0001 line 1 and compared it with the summary"}}, rev);
        CHECK(call("team.status", {}, rev).toObject()["awaiting_review"].toArray().isEmpty());

        // findings.json changed by hand after the review: the verdict no longer covers what the finding says
        const QString file = st->path("findings.json");
        QJsonObject doc = readObject(file);
        QJsonArray all = doc["findings"].toArray();
        QJsonObject f = all[0].toObject();
        f["title"] = "Login over HTTP, and more";
        all[0] = f;
        doc["findings"] = all;
        QFile::setPermissions(file, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        QFile out(file);
        CHECK(out.open(QIODevice::WriteOnly | QIODevice::Truncate));
        out.write(QJsonDocument(doc).toJson());
        out.close();
        const QJsonArray awaiting = call("team.status", {}, rev).toObject()["awaiting_review"].toArray();
        CHECK(awaiting.size() == 1);
        CHECK_EQ(awaiting[0].toObject()["id"].toString(), "F-001");
        CHECK_EQ(awaiting[0].toObject()["status"].toString(), "verified");
        CHECK(awaiting[0].toObject()["review_stale"].toString().contains("changed after it was verified"));
    }

    // --- an authorization that starts later is shown as not valid yet in the case context ------------------------------
    {
        const QString starts = QDate::currentDate().addDays(2).toString(Qt::ISODate);
        auto later = Case::create(tmp.path() + "/later", {{"title", "Later"}},
                                  {{"authorization", QJsonObject{{"authorized_by", "x"}, {"reference", "y"}, {"granted", starts}}}}, "examiner");
        Ctx web;
        web.cwd = later->dir();
        const QJsonObject ctxNow = call("team.context", {{"role", "web"}}, web).toObject();
        const QString card = ctxNow["text"].toString();
        CHECK(card.contains("granted " + starts));
        CHECK(card.contains("**Not valid now:**"));
        CHECK(card.contains("not in force yet"));
        CHECK(!ctxNow["authorized"].toBool());
    }

    // --- team.context: what each role keeps in mind, as the case is now ----------------------------------------------
    {
        Ctx web;
        web.cwd = dir;
        QJsonObject wc = call("team.context", {{"role", "web"}}, web).toObject();
        QString text = wc["text"].toString();
        CHECK_EQ(wc["case"].toString(), c->id());
        CHECK_EQ(wc["role"].toString(), "web");
        CHECK(wc["authorized"].toBool());
        CHECK(text.startsWith("# Case " + c->id() + ": Example app review\n"));
        CHECK(text.contains("Which servers does the app send account data to?"));
        CHECK(text.contains("ENG-2026-041"));
        CHECK(text.contains("In force now"));
        CHECK(text.contains("`example.com`"));
        CHECK(text.contains("`*.api.example.com`"));
        CHECK(text.contains("`com.example.app`"));
        CHECK(text.contains("test accounts only"));
        CHECK(text.contains("## Your role: Web examiner (`web`)"));
        CHECK(text.contains("`.nebula/playbooks/web-surface.md`"));
        CHECK(text.contains("- T-001 (open): Map the routes"));
        CHECK(!text.contains("Pull the APK"));   // another role's task
        CHECK(!text.contains("Findings waiting for review"));   // the reviewer's and the lead's
        CHECK(text.contains("## Rules that always hold"));
        CHECK(text.contains("\n8. Stay in the case folder: do not look for tools, settings or files elsewhere on this machine"));
        CHECK(wc["tasks"].toArray().size() == 1);

        const QJsonObject rc = call("team.context", {{"role", "reviewer"}}, web).toObject();
        CHECK(rc["text"].toString().contains("Findings waiting for review:\n- F-001 (draft): A finding"));
        CHECK(rc["awaiting_review"].toArray().size() == 1);
        const QString lc = call("team.context", {{"role", "lead"}}, web).toObject()["text"].toString();
        CHECK(lc.contains("The board: "));
        CHECK(lc.contains("mobile-dynamic 0 open, 0 claimed, 1 blocked"));
        CHECK(lc.contains("Findings waiting for review:"));
        const QString none = call("team.context", {}, web).toObject()["text"].toString();
        CHECK(none.contains("You run without a role"));
        CHECK(none.contains("`example.com`"));
        const QString odd = call("team.context", {{"role", "hacker"}}, web).toObject()["text"].toString();
        CHECK(odd.contains("`hacker` is not one of the case's roles"));

        // never stale: a scope change is in the next answer (the case plugin refreshes the prompt with it)
        Ctx exam;
        exam.actor = "examiner";
        exam.cwd = dir;
        call("case.scope", {{"add_hosts", QJsonArray{"cdn.example.net"}}}, exam);
        text = call("team.context", {{"role", "web"}}, web).toObject()["text"].toString();
        CHECK(text.contains("`cdn.example.net`"));
        CHECK(!QString::fromUtf8(readAll(dir + "/AGENTS.md")).contains("cdn.example.net"));   // nothing stale to update there
    }

    // --- nebula's opencode 1 config goes, only when it is exactly nebula's ------------------------------------------
    {
        auto v1 = Case::create(tmp.path() + "/v1", {{"title", "V1"}}, {{"authorization", QJsonObject{{"authorized_by", "x"}, {"reference", "y"}}}}, "examiner");
        const QByteArray nebulaV1 = QJsonDocument(QJsonObject{{"$schema", "https://opencode.ai/config.json"},
                                                              {"mcp", QJsonObject{{"nebula", QJsonObject{{"type", "local"}, {"command", QJsonArray{"/usr/bin/nebula", "mcp"}},
                                                                                                         {"enabled", true},
                                                                                                         {"environment", QJsonObject{{"NEBULA_CASE", v1->dir()}}}}}}}})
                                        .toJson();
        const auto writeV1 = [&](const QByteArray &bytes) {
            QFile f(v1->path("opencode.json"));
            CHECK(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            f.write(bytes);
        };
        writeV1(nebulaV1);
        CHECK(installCaseKit(*v1, "examiner").isEmpty());
        CHECK(!QFile::exists(v1->path("opencode.json")));
        const QJsonArray removed = lastAction(*v1, "kit.installed")["details"].toObject()["removed"].toArray();
        CHECK(removed.size() == 1);
        CHECK_EQ(removed[0].toObject()["file"].toString(), "opencode.json");
        CHECK_EQ(removed[0].toObject()["sha256"].toString(), sha256Hex(nebulaV1));
        // anything more in it is someone's: kept
        QJsonObject theirs = QJsonDocument::fromJson(nebulaV1).object();
        theirs["model"] = "anthropic/claude";
        writeV1(QJsonDocument(theirs).toJson());
        TestEnv::unlink(v1->path("GEMINI.md"));
        const QStringList kept = installCaseKit(*v1, "examiner");
        CHECK(QFile::exists(v1->path("opencode.json")));
        CHECK(!lastAction(*v1, "kit.installed")["details"].toObject().contains("removed"));
        // and the examiner is told that opencode reads it too
        CHECK(kept.size() == 1 && kept[0].startsWith("opencode.json in the case folder is not the one nebula wrote"));
        CHECK(lastAction(*v1, "kit.installed")["details"].toObject()["warnings"].toArray().size() == 1);
        QJsonObject other = QJsonDocument::fromJson(nebulaV1).object();
        QJsonObject mcp = other["mcp"].toObject();
        QJsonObject n = mcp["nebula"].toObject();
        n["enabled"] = false;
        mcp["nebula"] = n;
        other["mcp"] = mcp;
        writeV1(QJsonDocument(other).toJson());
        installCaseKit(*v1, "examiner");
        CHECK(QFile::exists(v1->path("opencode.json")));
        CHECK(v1->verify()["ok"].toBool());
    }

    // --- the kit never writes through a link ---------------------------------------------------------------------------
    {
        auto lk = Case::create(tmp.path() + "/links", {{"title", "Links"}}, {{"authorization", QJsonObject{{"authorized_by", "x"}, {"reference", "y"}}}}, "examiner");
        QDir().mkpath(tmp.path() + "/elsewhere/dir");
        QFile outside(tmp.path() + "/elsewhere/shellrc");
        CHECK(outside.open(QIODevice::WriteOnly));
        outside.write("# the user's file\n");
        outside.close();
        CHECK(TestEnv::link(tmp.path() + "/elsewhere/shellrc", lk->path("AGENTS.md")));          // a link at a kit file
        CHECK(TestEnv::link(tmp.path() + "/elsewhere/missing", lk->path("CLAUDE.md")));          // a dangling one
        CHECK(TestEnv::link(tmp.path() + "/elsewhere/dir", lk->path(".opencode")));              // a link on the way
        installCaseKit(*lk, "examiner");
        CHECK_EQ(QString::fromUtf8(readAll(tmp.path() + "/elsewhere/shellrc")), "# the user's file\n");
        CHECK(!QFile::exists(tmp.path() + "/elsewhere/missing"));
        CHECK(QDir(tmp.path() + "/elsewhere/dir").entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden).isEmpty());
        CHECK(!QFileInfo(lk->path("AGENTS.md")).isSymLink());
        CHECK(QString::fromUtf8(readAll(lk->path("AGENTS.md"))).contains("# Case " + lk->id()));
        CHECK(!QFileInfo(lk->path("CLAUDE.md")).isSymLink());
        CHECK_EQ(QString::fromUtf8(readAll(lk->path("CLAUDE.md"))), "@AGENTS.md\n");
        CHECK(QFileInfo(lk->path(".opencode")).isSymLink());   // left as it is, and nothing written through it
        const QJsonObject d = lastAction(*lk, "kit.installed")["details"].toObject();
        CHECK(d["replaced_links"].toArray().contains(QJsonValue("AGENTS.md")));
        CHECK(d["replaced_links"].toArray().contains(QJsonValue("CLAUDE.md")));
        bool refusedPlugin = false;
        for (const QJsonValue &v : d["refused"].toArray()) refusedPlugin |= v.toObject()["file"].toString() == ".opencode/plugins/nebula.js";
        CHECK(refusedPlugin);
        for (const QJsonValue &v : d["files"].toArray()) CHECK(!v.toObject()["file"].toString().startsWith(".opencode/"));
        // a teammate's launch does not go through the link either
        FakeNebula n2;
        Ctx lead2;
        lead2.actor = "lead";
        lead2.cwd = lk->dir();
        lead2.api = n2.api();
        call("team.launch", {{"role", "web"}}, lead2);
        CHECK(QDir(tmp.path() + "/elsewhere/dir").entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden).isEmpty());
    }

    // --- instruction files above the case folder: agents would load them, so the kit and team.status say so -----------
    {
        QDir().mkpath(tmp.path() + "/work/cases");
        QFile parent(tmp.path() + "/work/AGENTS.md");
        CHECK(parent.open(QIODevice::WriteOnly));
        parent.write("private notes\n");
        parent.close();
        Ctx exam;
        exam.actor = "examiner";
        exam.cwd = tmp.path();
        call("case.create", {{"title", "Nested"}, {"dir", tmp.path() + "/work/cases/nested"}, {"open", false}}, exam);
        auto nested = Case::open(tmp.path() + "/work/cases/nested");
        const QJsonArray kw = lastAction(*nested, "kit.installed")["details"].toObject()["warnings"].toArray();
        bool named = false;
        for (const QJsonValue &v : kw) named |= v.toString().startsWith(tmp.path() + "/work/AGENTS.md is above the case folder");
        CHECK(named);
        Ctx s;
        s.cwd = nested->dir();
        const QJsonArray sw = call("team.status", {}, s).toObject()["warnings"].toArray();
        named = false;
        for (const QJsonValue &v : sw) named |= v.toString().startsWith(tmp.path() + "/work/AGENTS.md");
        CHECK(named);
        for (const QJsonValue &v : sw) CHECK(!v.toString().startsWith(nested->dir() + "/"));   // the case's own files are not warned about
        CHECK(ancestorInstructions(dir).filter(tmp.path() + "/work/").isEmpty());
    }

    // --- team.context says what this machine lacks: the tools the role's methods use, and the nebula window ------------
    {
        const QByteArray savedPath = qgetenv("PATH");
        const QString bin = tmp.path() + "/toolbin";
        QDir().mkpath(bin);
        QDir().mkpath(Paths::configDir());
        // a stand-in that does nothing: a sh script, or a .cmd on Windows (a program there needs an extension PATHEXT lists)
        const auto fakeTool = [&](const QString &name) {
            QFile f(bin + "/" + name + (Platform::isWindows ? ".cmd" : ""));
            CHECK(f.open(QIODevice::WriteOnly));
            f.write(Platform::isWindows ? "@echo off\r\nexit /b 0\r\n" : "#!/bin/sh\nexit 0\n");
            f.close();
            f.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        };
        // jadx is there; apktool is pinned to a file that does not exist; nothing else is installed
        fakeTool("jadx");
        QFile cfg(Paths::configDir() + "/forensics.json");
        CHECK(cfg.open(QIODevice::WriteOnly | QIODevice::Truncate));
        cfg.write(QJsonDocument(QJsonObject{{"tools", QJsonObject{{"apktool", tmp.path() + "/nowhere/apktool"}}}}).toJson());
        cfg.close();
        qputenv("PATH", bin.toUtf8());
        TestEnv::noToolDirs();

        FakeNebula up;
        Ctx ms;
        ms.cwd = dir;
        ms.api = up.api();
        QJsonObject mc = call("team.context", {{"role", "mobile-static"}}, ms).toObject();
        QString text = mc["text"].toString();
        CHECK(up.count("ping") == 1);
        CHECK_EQ(mc["nebula"].toString(), "reachable");
        CHECK(!text.contains("nebula window"));
        CHECK(text.contains("## This machine\n"));
        CHECK(text.indexOf("## This machine") < text.indexOf("## Rules that always hold"));
        CHECK(text.contains("- Tools your methods use that this machine lacks:"));
        CHECK(text.contains("  - apktool (") && text.contains("): unusable: " + Paths::configDir() + "/forensics.json sets \"apktool\""));
        CHECK(text.contains("`apk_decode` needs it."));
        CHECK(text.contains("  - java (") && text.contains("missing. `apk_decode`, `apk_decompile` need it."));
        CHECK(text.contains("missing. `apk_triage` works without it and says what could not be checked."));
        CHECK(!text.contains("  - jadx ("));   // installed
        CHECK(!text.contains("  - adb ("));    // no mobile-static method runs it
        CHECK(!text.contains("mitmdump"));
        CHECK(text.contains("`toolkit_doctor` says how"));
        CHECK(text.contains("Do not look for tools or settings outside the case."));
        bool apktool = false;
        for (const QJsonValue &v : mc["missing_tools"].toArray()) {
            const QJsonObject m = v.toObject();
            CHECK(!m["needed_by"].toArray().isEmpty() || !m["optional_for"].toArray().isEmpty());
            if (m["tool"].toString() != "apktool") continue;
            apktool = true;
            CHECK(m["problem"].toString().contains("which does not exist"));
            CHECK(m["needed_by"].toArray() == QJsonArray{"apk.decode"});
        }
        CHECK(apktool);
        // the lead (and an agent without a role) hears about every method's tools
        const QString lt = call("team.context", {{"role", "lead"}}, ms).toObject()["text"].toString();
        CHECK(lt.contains("  - adb (") && lt.contains("`android_devices`"));
        CHECK(lt.contains("  - mitmdump (") && lt.contains("`proxy_start` needs it."));
        CHECK(lt.contains("  - qemu-system-aarch64 (") && lt.contains("`qemu_start` needs it for ARM64 images."));
        CHECK(call("team.context", {}, ms).toObject()["text"].toString().contains("  - adb ("));
        // with only jadx installed the lead hears of every other tool team.cpp maps to methods: each one a toolkit tool
        // (toolkit.doctor's list), each method a real one
        {
            QSet<QString> methodNames;
            for (const Method &m : allMethods()) methodNames << m.name;
            const QJsonArray all = call("team.context", {{"role", "lead"}}, ms).toObject()["missing_tools"].toArray();
            CHECK(all.size() >= 28);
            for (const QJsonValue &v : all) {
                const QJsonObject m = v.toObject();
                if (!toolInfo(m["tool"].toString())) { std::printf("FAIL team.context names %s, which is not a toolkit tool\n", qPrintable(m["tool"].toString())); ++failures; }
                for (const char *key : {"needed_by", "optional_for"})
                    for (const QJsonValue &name : m[key].toArray())
                        if (!methodNames.contains(name.toString())) { std::printf("FAIL team.context names %s, which is not a method\n", qPrintable(name.toString())); ++failures; }
            }
        }

        // the window down: views and panes fail until the examiner starts nebula, the rest works
        FakeNebula down;
        down.down = true;
        ms.api = down.api();
        mc = call("team.context", {{"role", "mobile-static"}}, ms).toObject();
        text = mc["text"].toString();
        CHECK(mc["nebula"].toString().startsWith("unreachable: nebula is not running"));
        CHECK(text.contains("- The nebula window is not running or does not answer (nebula is not running (cannot connect to /nonexistent)): views and "
                            "panes are unavailable, so `case_dashboard` fails until the examiner starts nebula. Everything else works.\n"));
        const QString lead = call("team.context", {{"role", "lead"}}, ms).toObject()["text"].toString();
        CHECK(lead.contains("`team_launch`") && lead.contains("`emulator_start`") && lead.contains("`native_gdb`"));
        Ctx bare;   // no window to ask at all
        bare.cwd = dir;
        CHECK(call("team.context", {{"role", "web"}}, bare).toObject()["text"].toString().contains("The nebula window is not running"));

        // everything installed (as far as the role's methods go) and the window up: no section at all
        for (const char *t : {"apktool", "java", "apksigner", "aapt2", "unzip", "rizin", "rz-bin", "binwalk", "file", "strings", "yara"}) fakeTool(t);
        CHECK(TestEnv::unlink(cfg.fileName()));
        ms.api = up.api();
        mc = call("team.context", {{"role", "mobile-static"}}, ms).toObject();
        CHECK(!mc["text"].toString().contains("## This machine"));
        CHECK(mc["missing_tools"].toArray().isEmpty());
        qputenv("PATH", savedPath);
        qunsetenv("NEBULA_FX_TOOL_DIRS");
    }

    // --- what got into opencode in the case: an old kit's config, and what the case plugin reports ---------------------
    {
        auto iso = Case::create(tmp.path() + "/iso", {{"title", "Isolation"}}, {{"authorization", QJsonObject{{"authorized_by", "x"}, {"reference", "y"}}}}, "examiner");
        installCaseKit(*iso, "examiner");
        FakeNebula n3;
        Ctx lead3;
        lead3.actor = "lead";
        lead3.cwd = iso->dir();
        lead3.api = n3.api();
        const auto has = [](const QJsonArray &warnings, const QString &needle) {
            for (const QJsonValue &v : warnings)
                if (v.toString().contains(needle)) return true;
            return false;
        };
        QJsonObject st = call("team.status", {}, lead3).toObject();
        CHECK(!st.contains("warnings"));
        CHECK(!call("team.launch", {{"role", "web"}}, lead3).toObject().contains("warnings"));
        // the case plugin could not keep a plugin and an MCP server out (a broader policy allows them)
        Ctx plugin;
        plugin.actor = "web";
        plugin.cwd = iso->dir();
        plugin.harness = "opencode";
        plugin.session = "ses_isolation000000000000000000";
        plugin.agentId = "forensic/web";
        const QString summary = "plugins globplug are loaded although the case's opencode.jsonc denies them";
        call("activity.record", {{"kind", "isolation"}, {"summary", summary},
                                  {"details", QJsonObject{{"plugins", QJsonArray{"globplug"}}, {"mcp_connected", QJsonArray{}}, {"mcp_kept_out", 3}, {"opencode", "2.5.1"}}}},
             plugin);
        st = call("team.status", {}, lead3).toObject();
        CHECK(has(st["warnings"].toArray(), "reported: " + summary + ". A policy in a broader opencode configuration"));
        const QJsonObject again = call("team.launch", {{"role", "native"}}, lead3).toObject();
        CHECK(has(again["warnings"].toArray(), "plugins globplug"));
        CHECK(!call("team.launch", {{"role", "reviewer"}, {"agent", "claude"}}, lead3).toObject().contains("warnings"));   // not opencode
        Ctx w3;
        w3.cwd = iso->dir();
        QString text = call("team.context", {{"role", "web"}}, w3).toObject()["text"].toString();
        CHECK(text.contains("reported: " + summary) && text.contains("Tell the examiner."));
        // a clean start since: nothing to warn about
        call("activity.record", {{"kind", "isolation"}, {"summary", "opencode in the case: no MCP server and no plugin besides nebula's"},
                                  {"details", QJsonObject{{"plugins", QJsonArray{}}, {"mcp_connected", QJsonArray{}}, {"mcp_kept_out", 16}, {"opencode", "2.5.1"}}}},
             plugin);
        CHECK(!call("team.status", {}, lead3).toObject().contains("warnings"));
        CHECK(!call("team.context", {{"role", "web"}}, w3).toObject()["text"].toString().contains("opencode in this case"));
        // an opencode.jsonc without the policies (an older nebula wrote it): said, with what to do
        QFile old(iso->path("opencode.jsonc"));
        CHECK(old.open(QIODevice::WriteOnly | QIODevice::Truncate));
        old.write(QJsonDocument(QJsonObject{{"$schema", "https://opencode.ai/config.json"}, {"default_agent", "forensic/lead"}}).toJson());
        old.close();
        st = call("team.status", {}, lead3).toObject();
        CHECK(has(st["warnings"].toArray(), "the case's opencode.jsonc does not deny MCP servers and other plugins"));
        CHECK(has(st["warnings"].toArray(), "Delete opencode.jsonc and .opencode/plugins/nebula.js from the case folder"));
        CHECK(has(call("team.launch", {{"role", "network"}}, lead3).toObject()["warnings"].toArray(), "does not deny MCP servers"));
        CHECK(call("team.context", {{"role", "web"}}, w3).toObject()["text"].toString().contains("does not deny MCP servers"));
        TestEnv::unlink(iso->path("GEMINI.md"));   // a kit install that keeps it says so too
        CHECK(installCaseKit(*iso, "examiner").filter("does not deny MCP servers").size() == 1);
        CHECK(has(lastAction(*iso, "kit.installed")["details"].toObject()["warnings"].toArray(), "does not deny MCP servers"));
        // deleted as the warning says: the next launch writes it again, with the policies
        CHECK(TestEnv::unlink(iso->path("opencode.jsonc")));
        CHECK(TestEnv::unlink(iso->path(".opencode/plugins/nebula.js")));
        CHECK(!call("team.launch", {{"role", "network"}}, lead3).toObject().contains("warnings"));
        CHECK(readObject(iso->path("opencode.jsonc"))["policies"].toArray().size() == 4);
        CHECK(iso->verify()["ok"].toBool());
    }

    // --- lab run 3: the examiner's standalone run was killed, and the shared opencode service resumed the case's
    // interrupted sessions by itself. The case plugin records the move (kind session, resumed); team.status and
    // team.context warn about a session that moved to a process the team did not start --------------------------------
    {
        auto mv = Case::create(tmp.path() + "/moved", {{"title", "Moved"}}, {{"authorization", QJsonObject{{"authorized_by", "x"}, {"reference", "y"}}}}, "examiner");
        installCaseKit(*mv, "examiner");
        FakeNebula n4;
        Ctx lead4;
        lead4.actor = "lead";
        lead4.cwd = mv->dir();
        lead4.api = n4.api();
        const auto has = [](const QJsonArray &warnings, const QString &needle) {
            for (const QJsonValue &v : warnings)
                if (v.toString().contains(needle)) return true;
            return false;
        };
        const QString launched = call("team.launch", {{"role", "web"}}, lead4).toObject()["session"].toString();
        const auto inProcess = [&](const QString &session, const QString &process) {
            Ctx p;
            p.actor = "web";
            p.cwd = mv->dir();
            p.harness = "opencode";
            p.session = session;
            p.agentId = "forensic/web";
            p.harnessProcess = process;
            return p;
        };
        const QString team = "1111@2026-12-18T10:00:00Z", standalone = "2222@2026-12-18T17:26:11Z", service = "3333@2026-12-18T17:28:48Z";
        const auto facts = [](const QString &id, const QString &mode) {
            return QJsonObject{{"id", id}, {"pid", id.section('@', 0, 0).toInt()}, {"started", id.section('@', 1)}, {"mode", mode}, {"opencode", "2.5.1"}};
        };
        // the team's pane works in its process; the examiner's own standalone run in another
        Ctx t1 = inProcess(launched, team);
        call("activity.record", {{"kind", "shell"}, {"command", "ls work"}}, t1);
        CHECK_EQ(lastAction(*mv, "activity.record")["details"].toObject()["via"].toObject()["process"].toString(), team);
        const QString labSession = "ses_lab00000000000000000000run3";
        Ctx s1 = inProcess(labSession, standalone);
        call("activity.record", {{"kind", "isolation"}, {"summary", "opencode in the case: no MCP server and no plugin besides nebula's"},
                                  {"details", QJsonObject{{"plugins", QJsonArray{}}, {"mcp_connected", QJsonArray{}}, {"mcp_kept_out", 16}, {"opencode", "2.5.1"},
                                                          {"process", facts(standalone, "standalone")}}}},
             s1);
        call("timeline.add", {{"time", "2026-12-18T17:27:00Z"}, {"description", "a step of the standalone run"}}, s1);
        QJsonObject st = call("team.status", {}, lead4).toObject();
        CHECK(!has(st["warnings"].toArray(), "moved"));
        // the shared service takes the session over: the plugin's record
        Ctx s2 = inProcess(labSession, service);
        call("activity.record", {{"kind", "session"},
                                  {"summary", "resumed in another opencode process: the shared service (pid 3333, started 2026-12-18T17:28:48Z, opencode 2.5.1); "
                                              "its earlier steps were made by process " + standalone},
                                  {"details", QJsonObject{{"resumed", true}, {"process", facts(service, "service")}, {"previous_process", standalone}, {"earlier_entries", 3}}}},
             s2);
        const QJsonObject moved = lastAction(*mv, "activity.record")["details"].toObject();
        CHECK_EQ(moved["via"].toObject()["process"].toString(), service);
        CHECK_EQ(moved["params"].toObject()["details"].toObject()["previous_process"].toString(), standalone);
        st = call("team.status", {}, lead4).toObject();
        CHECK(has(st["warnings"].toArray(), "session " + labSession + " (forensic/web) moved at "));
        CHECK(has(st["warnings"].toArray(), "to opencode's shared service (pid 3333, started 2026-12-18T17:28:48Z), a process the team did not start"));
        CHECK(has(st["warnings"].toArray(), "case_custody session=" + labSession));
        // a move is no subagent
        for (const QJsonValue &v : st["subagents"].toArray()) CHECK(v.toObject()["session"].toString() != labSession);
        Ctx w4;
        w4.cwd = mv->dir();
        QString text = call("team.context", {{"role", "web"}}, w4).toObject()["text"].toString();
        CHECK(text.contains("session " + labSession + " (forensic/web) moved") && text.contains("Tell the examiner."));
        // the custody filter that shows what it did there
        const QJsonObject page = call("case.custody", {{"session", labSession}, {"fields", "details.via"}}, w4).toObject();
        CHECK(page["matching"].toInt() == 3);
        CHECK_EQ(page["entries"].toArray().last().toObject()["details"].toObject()["via"].toObject()["process"].toString(), service);
        // moved on to the team's own process: nothing to warn about for it any more
        Ctx s3 = inProcess(labSession, team);
        call("activity.record", {{"kind", "session"}, {"summary", "resumed in another opencode process"},
                                  {"details", QJsonObject{{"resumed", true}, {"process", facts(team, "service")}, {"previous_process", service}}}},
             s3);
        CHECK(!has(call("team.status", {}, lead4).toObject()["warnings"].toArray(), labSession));
        // a session team.launch started that moves to a standalone opencode nobody launched
        Ctx t2 = inProcess(launched, "4444@2026-12-18T18:00:00Z");
        call("activity.record", {{"kind", "session"}, {"summary", "resumed in another opencode process: a standalone opencode"},
                                  {"details", QJsonObject{{"resumed", true}, {"process", facts("4444@2026-12-18T18:00:00Z", "standalone")}, {"previous_process", team}}}},
             t2);
        st = call("team.status", {}, lead4).toObject();
        CHECK(has(st["warnings"].toArray(), "session " + launched + " (forensic/web) moved at "));
        CHECK(has(st["warnings"].toArray(), "to a standalone opencode (pid 4444"));
        CHECK(mv->verify()["ok"].toBool());
    }

    CHECK(c->verify()["ok"].toBool());
    std::printf(failures ? "%d failure(s)\n" : "ok\n", failures);
    return failures ? 1 : 0;
}
