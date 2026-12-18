#include "restore.h"
#include <cstdio>

static int failures = 0;
#define CHECK_EQ(a, b) do { const QString _a = (a), _b = (b); if (_a != _b) { std::printf("FAIL %s:%d  [%s] != [%s]\n", __FILE__, __LINE__, qPrintable(_a), qPrintable(_b)); ++failures; } } while (0)
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

using namespace Restore;

int main() {
    // agents come back in their exact conversation, with the flags they were started with, without the old prompt
    CHECK_EQ(plan("claude", {"claude", "--dangerously-skip-permissions"}, "a1b2").command, "claude --dangerously-skip-permissions --resume a1b2");
    CHECK(plan("claude", {"claude"}, "a1b2").autorun);
    CHECK_EQ(plan("claude", {"claude", "--model", "opus", "fix the bug"}, "").command, "claude --model opus --continue");
    CHECK_EQ(plan("claude", {"claude", "--resume", "old", "-c"}, "new").command, "claude --resume new");
    CHECK_EQ(plan("claude", {"claude", "-r", "abc"}, "").command, "claude --resume abc");
    CHECK_EQ(plan("claude", {"node", "/usr/lib/node_modules/@anthropic-ai/claude-code/cli.js", "--verbose"}, "s").command, "claude --verbose --resume s");
    CHECK_EQ(plan("claude", {"claude", "--permission-mode=plan"}, "s").command, "claude --permission-mode=plan --resume s");
    // opencode 2 refuses -m/--model, --agent, --port and --hostname ("Unrecognized flag"): a pane started with them by an
    // older nebula or by hand comes back without them, in its session (the session keeps its own agent and model)
    CHECK_EQ(plan("opencode", {"opencode", "-m", "anthropic/x", "."}, "ses_1").command, "opencode --session ses_1");
    CHECK_EQ(plan("opencode", {"opencode", "--model=anthropic/x", "--agent", "plan", "--port", "4096", "--hostname", "h"}, "ses_1").command, "opencode --session ses_1");
    CHECK_EQ(plan("opencode", {"opencode", "--continue"}, "").command, "opencode --continue");
    CHECK_EQ(plan("opencode", {"opencode", "-c"}, "ses_2").command, "opencode --session ses_2");
    // the prompt it was started with is never sent again; the flags opencode 2 has are kept
    CHECK_EQ(plan("opencode", {"opencode", "--session", "ses_3", "--prompt", "look at the disk image"}, "").command, "opencode --session ses_3");
    CHECK_EQ(plan("opencode", {"opencode", "-s", "ses_3", "-p", "hi", "--auto", "--standalone", "--server", "http://127.0.0.1:4096", "--log-level", "DEBUG", "--print-logs"}, "").command,
             "opencode --auto --standalone --server http://127.0.0.1:4096 --log-level DEBUG --print-logs --session ses_3");
    CHECK_EQ(plan("opencode", {"opencode", "--session=ses_4", "--prompt=hello"}, "").command, "opencode --session ses_4");
    // the session the TUI reported wins over the one it was started on (the user switched inside it)
    CHECK_EQ(plan("opencode", {"opencode", "--session", "ses_old"}, "ses_new").command, "opencode --session ses_new");
    // a pane that ran nebula's helper comes back as the plain TUI on that session
    CHECK_EQ(plan("opencode", {"/usr/bin/nebula", "opencode-start", "--session", "ses_5", "--dir", "/case", "--agent", "forensic/web",
                                "--model", "anthropic/claude#high", "--", "opencode", "--session", "ses_5", "--prompt", "start"}, "").command,
             "opencode --session ses_5");
    CHECK_EQ(sessionFromArgs("opencode", {"/usr/bin/nebula", "opencode-start", "--session", "ses_5", "--dir", "/case", "--", "opencode", "--session", "ses_5"}), "ses_5");
    CHECK_EQ(sessionFromArgs("opencode", {"opencode", "--prompt", "-s", "x"}), "");
    CHECK_EQ(sessionFromArgs("opencode", {"opencode", "--session", "not-a-session"}), "");
    // the shell's quoting applies to the whole command
    CHECK_EQ(plan("opencode", {"opencode", "--server", "http://h:1/a b"}, "ses_6").command, "opencode --server 'http://h:1/a b' --session ses_6");
    CHECK_EQ(plan("codex", {"codex", "--yolo", "write tests"}, "019a-thread").command, "codex resume 019a-thread --yolo");
    CHECK_EQ(plan("codex", {"codex", "-m", "gpt-5"}, "").command, "codex resume --last -m gpt-5");
    CHECK_EQ(plan("codex", {"codex", "resume", "t-9"}, "").command, "codex resume t-9");
    CHECK_EQ(plan("devin", {"devin", "--permission-mode", "dangerous", "--", "fix", "the", "bug"}, "d-1").command,
             "devin --permission-mode dangerous --resume d-1");
    CHECK_EQ(plan("devin", {"devin", "--model=opus", "--export", "log.json"}, "").command, "devin --model=opus --export log.json --continue");
    CHECK_EQ(plan("devin", {"devin", "--resume", "old", "--print"}, "new").command, "devin --resume new");
    CHECK_EQ(plan("devin", {"devin", "--export", "--", "prompt"}, "").command, "devin --export --continue");
    CHECK_EQ(plan("devin", {"devin", "--process-model", "in-process", "--verbosity", "2"}, "d-2").command,
             "devin --process-model in-process --verbosity 2 --resume d-2");

    CHECK_EQ(sessionFromArgs("claude", {"claude", "--session-id=x-1"}), "x-1");
    CHECK_EQ(sessionFromArgs("opencode", {"opencode", "-s", "ses_9"}), "ses_9");
    CHECK_EQ(sessionFromArgs("devin", {"devin", "--resume", "d-1"}), "d-1");
    CHECK_EQ(sessionFromArgs("codex", {"codex", "resume", "--last"}), "");

    CHECK_EQ(sessionFromPayload(R"({"session_id":"5f1e-ab","hook_event_name":"Stop"})"), "5f1e-ab");
    CHECK_EQ(sessionFromPayload(R"({"type":"agent-turn-complete","thread-id":"0199-abc"})"), "0199-abc");
    CHECK_EQ(sessionFromPayload(R"({"sessionID":"ses_x"})"), "ses_x");
    CHECK_EQ(sessionFromPayload("not json"), "");
    CHECK_EQ(sessionFromPayload(R"x({"session_id":"$(rm -rf ~)"})x"), "");   // never something a shell would expand

    // other programs: interactive ones run again, anything else is typed at the prompt and waits for Enter
    CHECK_EQ(plan("", {"nvim", "src/main.cpp"}, "").command, "nvim src/main.cpp");
    CHECK(plan("", {"nvim", "src/main.cpp"}, "").autorun);
    CHECK(plan("", {"btop"}, "").autorun);
    CHECK(plan("", {"tail", "-f", "/var/log/x"}, "").autorun);
    CHECK(!plan("", {"tail", "/var/log/x"}, "").autorun);
    CHECK(plan("", {"python3"}, "").autorun);
    CHECK(!plan("", {"python3", "train.py"}, "").autorun);
    CHECK(!plan("", {"make", "deploy"}, "").autorun);
    CHECK_EQ(plan("", {"git", "commit", "-m", "it's done"}, "").command, "git commit -m 'it'\\''s done'");
    CHECK_EQ(plan("", {}, "").command, "");

    if (failures) { std::printf("%d failure(s)\n", failures); return 1; }
    std::printf("restore: ok\n");
    return 0;
}
