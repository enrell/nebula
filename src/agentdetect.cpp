#include "agentdetect.h"
#include <QFileInfo>
#include <QRegularExpression>
#include <cstring>

namespace AgentDetect {

QString identify(const QStringList &args, const QString &comm) {
    static const QStringList known = {"claude", "opencode", "codex", "gemini", "devin", "aider", "amp", "pi", "droid", "goose",
                                      "crush", "agy", "hermes", "qwen", "kimi", "cursor-agent", "copilot"};
    // "claude.exe", "claude.cmd" and "cli.js" style names: the program without its extension
    const auto bare = [](QString n) {
        for (const char *ext : {".exe", ".cmd", ".bat", ".ps1"})
            if (n.endsWith(ext)) { n.chop(int(strlen(ext))); break; }
        return n;
    };
    QStringList names{bare(comm.toLower())};
    for (int i = 0; i < args.size() && i < 4; ++i) names << bare(QFileInfo(args[i]).fileName().toLower());
    for (const QString &n : std::as_const(names))
        for (const QString &k : known)
            if (n == k || n == k + ".js") return k;
    const QString joined = QString(args.join(' ')).replace('\\', '/').toLower();
    if (joined.contains("claude-code")) return "claude";
    if (joined.contains("opencode")) return "opencode";
    if (joined.contains("gemini-cli")) return "gemini";
    if (joined.contains("/codex")) return "codex";
    return {};
}

namespace {

struct Profile {
    QStringList working;
    QStringList blocked;
};

// Strings that mean "blocked" only together: either alone also appears elsewhere. opencode 2.5's question footer is
// "↑↓ select  enter submit  esc dismiss".
QList<QStringList> blockedTogether(const QString &agent) {
    if (agent == "opencode") return {{"enter submit", "esc dismiss"}};
    return {};
}

const Profile &profile(const QString &agent) {
    static const QHash<QString, Profile> profiles = {
        {"claude", {{"esc to interrupt", "ctrl+c to interrupt"},
                    {"do you want to proceed", "do you want to make this edit", "do you want to create", "do you want to run",
                     "❯ 1. yes", "1. yes", "esc to cancel · tab to amend", "would you like to proceed", "allow claude to"}}},
        // opencode 2.5: busy "esc interrupt"; a permission "△ Permission required ... Allow once  Always allow  Reject"
        // (a question: blockedTogether)
        {"opencode", {{"esc interrupt", "esc to interrupt"},
                      {"permission required", "allow once", "always allow", "allow always", "△ permission"}}},
        {"codex", {{"esc to interrupt", "working ("},
                   {"would you like to run", "yes, proceed", "press enter to confirm", "allow command", "approve this"}}},
        {"gemini", {{"esc to cancel", "(esc to cancel"},
                    {"allow once", "waiting for user confirmation", "apply this change?", "allow execution"}}},
        {"devin", {{"esc twice to interrupt", "starting session", "sending your message"},
                   {"devin needs input", "tool approval pending", "question pending", "network permission pending",
                    "yes, implement plan", "approve once", "do you trust the authors"}}},
        {"aider", {{}, {}}},
    };
    static const Profile generic;
    auto it = profiles.constFind(agent);
    return it == profiles.constEnd() ? generic : *it;
}

bool anyOf(const QString &text, const QStringList &needles) {
    for (const QString &n : needles)
        if (text.contains(n)) return true;
    return false;
}

bool allOf(const QString &text, const QStringList &needles) {
    for (const QString &n : needles)
        if (!text.contains(n)) return false;
    return !needles.isEmpty();
}

bool startsWithBraille(const QString &t) {
    if (t.isEmpty()) return false;
    const ushort c = t.at(0).unicode();
    return c >= 0x2800 && c <= 0x28ff;
}

} // namespace

QString classify(const Signals &s) {
    const QString t = s.tail.toLower();
    const Profile &p = profile(s.agent);

    static const QRegularExpression yesNo(R"(\[y/n\]|\(y/n\)|\[yes/no\]|\(yes/no\)|\(y\)es/\(n\)o|\by/n\b\s*[?:]?\s*$)",
                                          QRegularExpression::MultilineOption);
    if (anyOf(t, p.blocked) || yesNo.match(t).hasMatch()) return "blocked";
    for (const QStringList &together : blockedTogether(s.agent))
        if (allOf(t, together)) return "blocked";

    if (anyOf(t, p.working)) return "working";
    if (s.agent == "claude" && startsWithBraille(s.title)) return "working";

    // Unfocused pane that keeps printing is doing something. When focused, output is mostly the user's own typing.
    if (!s.active && s.recentOutput) return "working";
    return "idle";
}

} // namespace AgentDetect
