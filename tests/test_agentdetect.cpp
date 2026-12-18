#include "agentdetect.h"
#include <cstdio>
#include <cstdlib>

static int failures = 0;
#define CHECK_EQ(a, b) do { const QString _a = (a), _b = (b); if (_a != _b) { std::printf("FAIL %s:%d  %s != %s\n", __FILE__, __LINE__, qPrintable(_a), qPrintable(_b)); ++failures; } } while (0)

using namespace AgentDetect;

int main() {
    CHECK_EQ(identify({"node", "/usr/lib/node_modules/@anthropic-ai/claude-code/cli.js"}, "node"), "claude");
    CHECK_EQ(identify({"/usr/bin/opencode"}, "opencode"), "opencode");
    // Windows: executables carry an extension, paths use backslashes, npm installs run through node
    CHECK_EQ(identify({"C:\\Users\\me\\.local\\bin\\claude.exe"}, "claude"), "claude");
    CHECK_EQ(identify({"codex.exe"}, "codex"), "codex");
    CHECK_EQ(identify({"/usr/bin/devin"}, "devin"), "devin");
    CHECK_EQ(identify({"devin.exe", "--permission-mode", "dangerous"}, "devin"), "devin");
    CHECK_EQ(identify({"node.exe", "C:\\Users\\me\\AppData\\Roaming\\npm\\node_modules\\@anthropic-ai\\claude-code\\cli.js"}, "node"), "claude");
    CHECK_EQ(identify({"node.exe", "C:\\Users\\me\\AppData\\Roaming\\npm\\node_modules\\@openai\\codex\\bin\\codex.js"}, "node"), "codex");
    CHECK_EQ(identify({"C:\\Program Files\\PowerShell\\7\\pwsh.exe", "-NoLogo"}, "pwsh"), "");
    CHECK_EQ(identify({"fish"}, "fish"), "");
    CHECK_EQ(identify({"btop"}, "btop"), "");

    CHECK_EQ(classify({"claude", "✻ Baking… (13m 40s · esc to interrupt)", "", false, true}), "working");
    CHECK_EQ(classify({"claude", "Do you want to proceed?\n❯ 1. Yes\n  2. No", "", false, true}), "blocked");
    CHECK_EQ(classify({"claude", "> \n? for shortcuts", "✳ Claude Code", false, true}), "idle");
    CHECK_EQ(classify({"claude", "> ", "⠂ Fix bug", false, true}), "working");
    CHECK_EQ(classify({"opencode", "esc interrupt", "", false, true}), "working");
    CHECK_EQ(classify({"opencode", "Permission required\nAllow once  Allow always  Reject", "", false, true}), "blocked");
    // opencode 2.5.1, the bottom of its screen as captured from a real TUI: busy, idle, home, a permission, a question
    CHECK_EQ(identify({"nebula", "opencode-start", "--session", "ses_x", "--", "opencode", "--session", "ses_x"}, "nebula"), "opencode");
    CHECK_EQ(classify({"opencode", "  ┃  Build · Fake Model Fake\n  ╹▀▀▀▀\n   ⬝⬝⬝⬝⬝⬝⬝⬝ esc interrupt        shift+tab agents  ctrl+p commands", "", false, true}), "working");
    CHECK_EQ(classify({"opencode", "     Build · Fake Model · 12.0s · 0.4 tok/s\n  ┃  Build · Fake Model Fake\n  ╹▀▀▀▀\n  /…/case5  15 (0%)  ctrl+p commands", "", false, true}), "idle");
    CHECK_EQ(classify({"opencode", "  ┃  Ask anything… \"Fix a TODO in the codebase\"\n  ┃  Build · Fake Model Fake\n  /…/case5  shift+tab agents  ctrl+p commands\n  2.5.1", "", false, true}), "idle");
    CHECK_EQ(classify({"opencode", "  ┃  △ Permission required\n  ┃  $ echo needs-approval\n  ┃   Allow once   Always allow   Reject        ctrl+f fullscreen  ⇆ select  enter confirm", "", false, true}), "blocked");
    CHECK_EQ(classify({"opencode", "  ┃   Always allow   Reject        ctrl+f fullscreen  ⇆ select  enter confirm", "", false, true}), "blocked");
    CHECK_EQ(classify({"opencode", "  ┃  Questions\n  ┃  Which evidence first?\n  ┃  1. Disk\n  ┃  2. Memory\n  ┃  3. Type your own answer\n  ┃  ↑↓ select  enter submit  esc dismiss", "", false, true}), "blocked");
    // either half of the question footer alone is not a question
    CHECK_EQ(classify({"opencode", "  press enter submit to send", "", false, true}), "idle");
    CHECK_EQ(classify({"opencode", "  esc dismiss", "", false, true}), "idle");
    CHECK_EQ(classify({"claude", "↑↓ select  enter submit  esc dismiss", "", false, true}), "idle");
    CHECK_EQ(classify({"codex", "Working (3s • esc to interrupt)", "", false, true}), "working");
    CHECK_EQ(classify({"codex", "Would you like to run the following command?\n1. Yes, proceed", "", false, true}), "blocked");
    CHECK_EQ(classify({"devin", "Thinking · 6m 20s (esc twice to interrupt)", "", false, true}), "working");
    CHECK_EQ(classify({"devin", "Starting session…", "", false, true}), "working");
    CHECK_EQ(classify({"devin", "Devin needs input\n(Approve once)\nNo", "", false, true}), "blocked");
    CHECK_EQ(classify({"devin", "✱ Do you trust the authors of this directory?\n❯ 1 Yes, trust", "", false, true}), "blocked");
    CHECK_EQ(classify({"devin", "❯ Ask Devin to build features, fix bugs, or work on your code", "devin", false, true}), "idle");
    CHECK_EQ(classify({"aider", "Apply changes? (Y)es/(N)o [Yes]:", "", false, true}), "blocked");
    CHECK_EQ(classify({"aider", "Continue? [y/n]", "", false, true}), "blocked");
    CHECK_EQ(classify({"aider", "> ", "", true, false}), "working");
    CHECK_EQ(classify({"aider", "> ", "", true, true}), "idle");
    CHECK_EQ(classify({"aider", "> ", "", false, false}), "idle");
    CHECK_EQ(classify({"claude", "bypass permissions on (shift+tab to cycle)", "", false, true}), "idle");

    if (failures) return 1;
    std::puts("agentdetect: all tests passed");
    return 0;
}
