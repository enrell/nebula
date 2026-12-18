#include "terminalsession.h"
#include "opencode.h"
#include "restore.h"
#include "agentdetect.h"
#include "paneids.h"
#include "paths.h"
#include "platform.h"
#include "procinfo.h"
#include "settings.h"
#include "hostclient.h"
#include "profiles.h"
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QKeyEvent>
#include <QUrl>
#include <cerrno>
#include <cstring>

TerminalSession::TerminalSession(const QString &cwd, QObject *parent, int fixedId, bool attach, const QString &prefill, const QString &profile, bool autorun)
    : QObject(parent), m_id(fixedId > 0 ? fixedId : PaneIds::next()), m_prefill(prefill), m_profile(profile), m_cwd(cwd), m_autorun(autorun) {
    PaneIds::reserve(m_id);
    m_vt = vterm_new(m_rows, m_cols);
    vterm_set_utf8(m_vt, 1);
    vterm_output_set_callback(m_vt, cbOutput, this);
    m_screen = vterm_obtain_screen(m_vt);
    static const VTermScreenCallbacks cbs = {cbDamage, nullptr, cbMoveCursor, cbSetProp, cbBell, nullptr, cbPush, cbPop, cbSbClear};
    vterm_screen_set_callbacks(m_screen, &cbs, this);
    vterm_screen_enable_altscreen(m_screen, 1);
    // Answer terminal-identification queries libvterm leaves unhandled (fish, and TUIs probing the
    // terminal, wait for the DA1 reply and warn/degrade if it never comes).
    static const VTermStateFallbacks fb = {nullptr, cbCsi, nullptr, nullptr, nullptr, nullptr, nullptr};
    vterm_state_set_unrecognised_fallbacks(vterm_obtain_state(m_vt), &fb, this);
    vterm_screen_reset(m_screen, 1);

    m_repaint.setSingleShot(true);
    m_repaint.setInterval(8);
    connect(&m_repaint, &QTimer::timeout, this, &TerminalSession::updated);
    m_poll.setInterval(400);
    connect(&m_poll, &QTimer::timeout, this, &TerminalSession::poll);
    m_lastOutput.start();
    start(cwd, attach);
    m_poll.start();
}

TerminalSession::~TerminalSession() {
    HostClient::instance()->unregisterPane(m_id);
    vterm_free(m_vt);
}

// Close the pane for good (the shell is killed). Destroying the object only detaches.
void TerminalSession::terminate() {
    if (!m_terminated) HostClient::instance()->kill(m_id);
    m_terminated = true;
    m_alive = false;
}

void TerminalSession::start(const QString &cwd, bool attach) {
    auto *host = HostClient::instance();
    host->registerPane(m_id, this);
    if (attach) {
        m_replaying = true;
        host->attach(m_id);
    } else {
        QString shell;
        if (Settings::instance()) shell = Settings::instance()->shell();
        host->spawn(m_id, cwd, shell, m_rows, m_cols, Profiles::instance() ? Profiles::instance()->envFor(m_profile) : QStringList());
        host->attach(m_id);
        const QString mode = Settings::instance() ? Settings::instance()->restorePrograms() : QString("run");
        if (!m_prefill.isEmpty() && mode != "off") {
            const bool run = m_autorun && mode == "run";
            const QByteArray note = run ? "\x1b[2m[nebula] session restored, starting it again:\x1b[0m\r\n"
                                        : "\x1b[2m[nebula] session restored - press Enter to resume:\x1b[0m\r\n";
            vterm_input_write(m_vt, note.constData(), size_t(note.size()));
            QTimer::singleShot(350, this, [this, run] {
                if (!m_alive) return;
                sendText(run ? m_prefill + "\r" : m_prefill);
                if (!run) m_pendingRestore = m_prefill;   // remembered until the user acts here (another reboot keeps it)
            });
        }
    }
}

// libvterm drops SGR 2 (faint/dim), which TUIs use for placeholders and suggestions (Claude Code's
// prompt suggestion then looks like real, undeletable input). Carry it through as alternate font 1
// (SGR 11, otherwise unused) and render that as dim. SGR 22 clears faint too, so it also resets the font.
static QByteArray rewriteSgr(const QByteArray &params) {
    const QList<QByteArray> in = params.split(';');
    QList<QByteArray> out;
    bool changed = false;
    for (int i = 0; i < in.size(); ++i) {
        const QByteArray &a = in[i];
        if ((a == "38" || a == "48" || a == "58") && i + 1 < in.size()) {    // extended colour: copy its arguments as is
            const int n = in[i + 1] == "5" ? 2 : in[i + 1] == "2" ? 4 : 0;
            for (int k = 0; k <= n && i < in.size(); ++k) out << in[i++];
            --i;
            continue;
        }
        if (a == "2") { out << "11"; changed = true; }
        else if (a == "22") { out << "22" << "10"; changed = true; }
        else out << a;
    }
    return changed ? out.join(';') : params;
}

QByteArray TerminalSession::translateFaint(const QByteArray &d) {
    QByteArray s = m_sgrCarry + d, r;
    m_sgrCarry.clear();
    r.reserve(s.size());
    qsizetype i = 0;
    for (;;) {
        const qsizetype e = s.indexOf('\x1b', i);
        if (e < 0) { r.append(s.constData() + i, s.size() - i); break; }
        r.append(s.constData() + i, e - i);
        if (e + 1 >= s.size()) { m_sgrCarry = s.mid(e); break; }
        if (s[e + 1] != '[') { r += '\x1b'; i = e + 1; continue; }
        qsizetype j = e + 2;
        while (j < s.size() && ((s[j] >= '0' && s[j] <= '9') || s[j] == ';' || s[j] == ':')) ++j;
        if (j >= s.size()) {
            if (s.size() - e < 64) m_sgrCarry = s.mid(e);
            else r.append(s.constData() + e, s.size() - e);
            break;
        }
        if (s[j] == 'm') r += "\x1b[" + rewriteSgr(s.mid(e + 2, j - e - 2)) + 'm';
        else r.append(s.constData() + e, j + 1 - e);
        i = j + 1;
    }
    return r;
}

// Shells can say where they are with OSC 9;9;"path" (Windows Terminal, ConEmu) or OSC 7;file://host/path. On
// Windows that is the only way to know for PowerShell (see Platform::shellCommandLine); elsewhere it is a fallback.
// opencode's TUI says what it is doing with OSC 7501 (see Opencode::parseOsc).
void TerminalSession::scanCwdReports(const QByteArray &data) {
    const QByteArray s = m_oscCarry + data;
    m_oscCarry.clear();
    int i = 0;
    while ((i = s.indexOf("\x1b]", i)) >= 0) {
        int end = -1, termLen = 1;
        for (int j = i + 2; j < s.size() && j < i + 4096; ++j) {
            if (s[j] == '\a') { end = j; break; }
            if (s[j] == '\x1b' && j + 1 < s.size() && s[j + 1] == '\\') { end = j; termLen = 2; break; }
        }
        if (end < 0) {
            if (s.size() - i < 4096) {
                m_oscCarry = s.mid(i);   // the sequence continues in the next chunk
                return;
            }
            i += 2;   // too long to be a report: skipped, and the reports after it are still read
            continue;
        }
        const QByteArray body = s.mid(i + 2, end - i - 2);
        QString dir;
        if (body.startsWith("9;9;")) {
            dir = QString::fromUtf8(body.mid(4));
            if (dir.size() >= 2 && dir.startsWith('"') && dir.endsWith('"')) dir = dir.mid(1, dir.size() - 2);
        } else if (body.startsWith("7;")) {
            const QUrl url(QString::fromUtf8(body.mid(2)));
            dir = url.path();
            if (dir.size() >= 3 && dir[0] == '/' && dir[2] == ':') dir.remove(0, 1);   // /C:/Users/me -> C:/Users/me
        }
        if (!dir.isEmpty()) m_reportedCwd = QDir::cleanPath(QDir::fromNativeSeparators(dir));
        else if (body.startsWith("7501;")) opencodeReport(body);
        i = end + termLen;
    }
}

// A state report from opencode's TUI: what Claude Code's hooks say through pane.report_state, said by the program
// itself on its own output. working and blocked are the pane's state; idle (the end of a turn) goes through the same
// path as a Stop hook, so a turn that ends while the pane is not looked at is "done". The session a report names is
// the pane's session from then on (restore opens it, pane.find finds the pane by it).
void TerminalSession::opencodeReport(const QByteArray &body) {
    const auto r = Opencode::parseOsc(body);
    if (!r) return;
    m_oscReports = true;
    if (!r->session.isEmpty()) {
        m_seenSessions.removeAll(r->session);
        m_seenSessions << r->session;
        while (m_seenSessions.size() > 32) m_seenSessions.removeFirst();
        setAgentSession(r->session);
    }
    const QString state = Opencode::paneState(*r);
    if (state.isEmpty()) return;
    reportState(state, 3600);
    m_reportedByTui = true;
}

void TerminalSession::hostOutput(const QByteArray &raw) {
    scanCwdReports(raw);
    const QByteArray d = translateFaint(raw);
    vterm_input_write(m_vt, d.constData(), size_t(d.size()));
    if (!m_replaying) m_lastOutput.restart();
    vterm_screen_flush_damage(m_screen);
    if (!m_repaint.isActive()) m_repaint.start();
}

void TerminalSession::hostSize(int rows, int cols) {
    if (rows < 1 || cols < 2) return;
    m_rows = rows;
    m_cols = cols;
    vterm_set_size(m_vt, rows, cols);
}

void TerminalSession::hostReplayDone() {
    m_replaying = false;
    m_lastOutput.restart();
    // The host's Size reply to our attach can arrive after the view already resized us (a fresh
    // split): it reports the stale spawn size and would leave the emulator narrower than the pty.
    if (m_wantRows > 0) resize(m_wantRows, m_wantCols);
    emit updated();
}

void TerminalSession::hostExit(int) {
    if (!m_alive) return;
    m_alive = false;
    emit finished();
}

// Not an exit: closing the pane here would close every pane (and save an empty session) whenever the host died.
void TerminalSession::hostGone() {
    if (!m_alive || m_terminated) return;
    m_alive = false;
    m_hostLost = true;
    const QByteArray note = "\r\n\x1b[2m[nebula] the terminal host stopped; starting this pane again...\x1b[0m\r\n";
    vterm_input_write(m_vt, note.constData(), size_t(note.size()));
    m_repaint.start();
}

void TerminalSession::respawn() {
    if (!m_hostLost || m_terminated) return;
    m_hostLost = false;
    m_alive = true;
    m_prefill = resumeCommand();   // what was running: an agent in its conversation, an editor, a monitor...
    m_autorun = resumeAutorun();
    m_pendingRestore.clear();
    start(m_cwd, false);
}

void TerminalSession::writeOut(const char *s, size_t len) {
    // Replies to queries found in replayed history (a reattach) are stale: the program that asked
    // is long past them, and typing them into the pty would corrupt whatever runs there now.
    if (m_alive && !m_replaying) HostClient::instance()->input(m_id, QByteArray(s, qsizetype(len)));
}

void TerminalSession::resize(int rows, int cols) {
    rows = qMax(1, rows);
    cols = qMax(2, cols);
    m_wantRows = rows;
    m_wantCols = cols;
    if (rows == m_rows && cols == m_cols) return;
    m_rows = rows;
    m_cols = cols;
    vterm_set_size(m_vt, rows, cols);
    if (m_alive) HostClient::instance()->resize(m_id, rows, cols);
    vterm_screen_flush_damage(m_screen);
    emit updated();
}

void TerminalSession::cellAt(int absRow, int col, VTermScreenCell &cell) const {
    const int sb = int(m_sb.size());
    if (absRow < sb) {
        const auto &line = m_sb[size_t(absRow)];
        if (col < int(line.size())) { cell = line[size_t(col)]; return; }
        memset(&cell, 0, sizeof cell);
        cell.width = 1;
        cell.fg.type = VTERM_COLOR_DEFAULT_FG;
        cell.bg.type = VTERM_COLOR_DEFAULT_BG;
        return;
    }
    vterm_screen_get_cell(m_screen, VTermPos{absRow - sb, col}, &cell);
}

QString TerminalSession::textRange(int r0, int c0, int r1, int c1) const {
    QString out;
    const int total = int(m_sb.size()) + m_rows;
    r0 = qBound(0, r0, total - 1);
    r1 = qBound(0, r1, total - 1);
    for (int r = r0; r <= r1; ++r) {
        int a = r == r0 ? c0 : 0, b = r == r1 ? c1 : m_cols - 1;
        QString line;
        VTermScreenCell cell;
        for (int c = a; c <= b && c < m_cols; ++c) {
            cellAt(r, c, cell);
            if (cell.chars[0] == uint32_t(-1)) continue;
            if (!cell.chars[0]) { line += ' '; continue; }
            for (int i = 0; i < VTERM_MAX_CHARS_PER_CELL && cell.chars[i]; ++i) line += QString::fromUcs4(reinterpret_cast<const char32_t *>(&cell.chars[i]), 1);
        }
        while (line.endsWith(' ')) line.chop(1);
        out += line;
        if (r != r1) out += '\n';
    }
    return out;
}

QString TerminalSession::tailText(int maxLines) const {
    QStringList lines;
    for (int r = m_rows - 1; r >= 0 && lines.size() < maxLines; --r) {
        const QString l = textRange(int(m_sb.size()) + r, 0, int(m_sb.size()) + r, m_cols - 1);
        if (!l.trimmed().isEmpty()) lines.prepend(l);
    }
    return lines.join('\n');
}

QString TerminalSession::readText(int lines, bool scrollback) const {
    const int sb = int(m_sb.size());
    int start = scrollback ? (lines > 0 ? qMax(0, sb + m_rows - lines) : 0) : sb;
    QString t = textRange(start, 0, sb + m_rows - 1, m_cols - 1);
    while (t.endsWith('\n')) t.chop(1);
    if (!scrollback && lines > 0 && lines < m_rows) {
        QStringList l = t.split('\n');
        t = l.mid(qMax(0, int(l.size()) - lines)).join('\n');
    }
    return t;
}

void TerminalSession::injectKey(int key, int qtMods, const QString &text) {
    m_pendingRestore.clear();
    QKeyEvent e(QEvent::KeyPress, key, Qt::KeyboardModifiers(qtMods), text);
    keyPress(&e);
}

void TerminalSession::reportState(const QString &state, int ttlSeconds) {
    m_reportedByTui = false;
    if (state.isEmpty()) { m_reported.clear(); return; }
    m_reported = state;
    m_reportTtl = ttlSeconds;
    m_reportAge.start();
    poll();
}

int TerminalSession::cbDamage(VTermRect, void *u) {
    auto *s = static_cast<TerminalSession *>(u);
    if (!s->m_repaint.isActive()) s->m_repaint.start();
    return 1;
}
int TerminalSession::cbMoveCursor(VTermPos pos, VTermPos, int visible, void *u) {
    auto *s = static_cast<TerminalSession *>(u);
    s->m_cursor = pos;
    s->m_cursorVisible = visible;
    return 1;
}
int TerminalSession::cbSetProp(VTermProp p, VTermValue *v, void *u) {
    auto *s = static_cast<TerminalSession *>(u);
    switch (p) {
    case VTERM_PROP_CURSORVISIBLE: s->m_cursorVisible = v->boolean; break;
    case VTERM_PROP_ALTSCREEN: s->m_altScreen = v->boolean; break;
    case VTERM_PROP_MOUSE: s->m_mouse = v->number; break;
    case VTERM_PROP_CURSORSHAPE: s->m_cursorShape = v->number; break;
    case VTERM_PROP_TITLE:
        if (v->string.initial) s->m_title.clear();
        s->m_title.append(v->string.str, qsizetype(v->string.len));
        break;
    default: break;
    }
    return 1;
}
int TerminalSession::cbBell(void *) { return 1; }
int TerminalSession::cbPush(int cols, const VTermScreenCell *cells, void *u) {
    auto *s = static_cast<TerminalSession *>(u);
    s->m_sb.emplace_back(cells, cells + cols);
    const size_t limit = size_t(Settings::instance() ? Settings::instance()->scrollback() : 10000);
    while (s->m_sb.size() > limit) s->m_sb.pop_front();
    return 1;
}
int TerminalSession::cbPop(int, VTermScreenCell *, void *) { return 0; }
int TerminalSession::cbSbClear(void *u) {
    static_cast<TerminalSession *>(u)->m_sb.clear();
    return 1;
}
int TerminalSession::cbCsi(const char *leader, const long args[], int argcount, const char *intermed, char command, void *u) {
    auto *t = static_cast<TerminalSession *>(u);
    const bool zero = argcount == 0 || args[0] == CSI_ARG_MISSING || args[0] == 0;
    if (!intermed && command == 'c' && zero) {
        if (!leader) t->reply("\x1b[?62;22c");             // primary DA: VT220 with color
        else if (leader[0] == '>' && !leader[1]) t->reply("\x1b[>1;10;0c");   // secondary DA
        else return 0;
        return 1;
    }
    return 0;
}

void TerminalSession::reply(const char *s) { writeOut(s, strlen(s)); }

void TerminalSession::cbOutput(const char *s, size_t len, void *u) { static_cast<TerminalSession *>(u)->writeOut(s, len); }

// ---- input ----

static VTermModifier vmods(int qtMods) {
    int m = 0;
    if (qtMods & Qt::ShiftModifier) m |= VTERM_MOD_SHIFT;
    if (qtMods & Qt::AltModifier) m |= VTERM_MOD_ALT;
    if (qtMods & Qt::ControlModifier) m |= VTERM_MOD_CTRL;
    return VTermModifier(m);
}

void TerminalSession::keyPress(QKeyEvent *e) {
    m_pendingRestore.clear();
    const int key = e->key();
    const Qt::KeyboardModifiers qm = e->modifiers();
    VTermModifier mod = vmods(int(qm));
    VTermKey vk = VTERM_KEY_NONE;
    switch (key) {
    case Qt::Key_Return: case Qt::Key_Enter: vk = VTERM_KEY_ENTER; break;
    case Qt::Key_Tab: vk = VTERM_KEY_TAB; break;
    case Qt::Key_Backtab: vk = VTERM_KEY_TAB; mod = VTermModifier(mod | VTERM_MOD_SHIFT); break;
    case Qt::Key_Backspace: vk = VTERM_KEY_BACKSPACE; break;
    case Qt::Key_Escape: vk = VTERM_KEY_ESCAPE; break;
    case Qt::Key_Up: vk = VTERM_KEY_UP; break;
    case Qt::Key_Down: vk = VTERM_KEY_DOWN; break;
    case Qt::Key_Left: vk = VTERM_KEY_LEFT; break;
    case Qt::Key_Right: vk = VTERM_KEY_RIGHT; break;
    case Qt::Key_Insert: vk = VTERM_KEY_INS; break;
    case Qt::Key_Delete: vk = VTERM_KEY_DEL; break;
    case Qt::Key_Home: vk = VTERM_KEY_HOME; break;
    case Qt::Key_End: vk = VTERM_KEY_END; break;
    case Qt::Key_PageUp: vk = VTERM_KEY_PAGEUP; break;
    case Qt::Key_PageDown: vk = VTERM_KEY_PAGEDOWN; break;
    default:
        if (key >= Qt::Key_F1 && key <= Qt::Key_F35) vk = VTermKey(VTERM_KEY_FUNCTION(key - Qt::Key_F1 + 1));
    }
    if (vk != VTERM_KEY_NONE) { vterm_keyboard_key(m_vt, vk, mod); return; }

    if (qm & (Qt::ControlModifier | Qt::AltModifier)) {
        if (key >= 0x20 && key <= 0x7e) {
            uint32_t c = uint32_t(key);
            if (c >= 'A' && c <= 'Z' && !(qm & Qt::ShiftModifier)) c += 32;
            int m = mod;
            if (c >= 'a' && c <= 'z') m &= ~VTERM_MOD_SHIFT;
            vterm_keyboard_unichar(m_vt, c, VTermModifier(m));
            return;
        }
    }
    const QString t = e->text();
    for (char32_t c : t.toUcs4())
        if (c >= 0x20 && c != 0x7f) vterm_keyboard_unichar(m_vt, c, (qm & Qt::AltModifier) ? VTERM_MOD_ALT : VTERM_MOD_NONE);
}

void TerminalSession::sendText(const QString &text) {
    m_pendingRestore.clear();
    for (char32_t c : text.toUcs4()) vterm_keyboard_unichar(m_vt, c, VTERM_MOD_NONE);
}

void TerminalSession::paste(const QString &text) {
    m_pendingRestore.clear();
    if (text.isEmpty()) return;
    vterm_keyboard_start_paste(m_vt);
    const QByteArray b = QString(text).replace("\r\n", "\n").replace('\n', '\r').toUtf8();
    writeOut(b.constData(), size_t(b.size()));
    vterm_keyboard_end_paste(m_vt);
}

void TerminalSession::mouseMove(int row, int col, int mods) { vterm_mouse_move(m_vt, row, col, vmods(mods)); }
void TerminalSession::mouseButton(int button, bool pressed, int mods) { vterm_mouse_button(m_vt, button, pressed, vmods(mods)); }

// ---- metadata / agent detection ----

QString TerminalSession::label() const { return m_agent.isEmpty() ? m_proc : m_agent; }

void TerminalSession::setActive(bool active) {
    if (m_active == active) return;
    m_active = active;
    if (active && m_state == "done") { m_sawWorking = false; setState("idle"); }
}

void TerminalSession::setState(const QString &s) {
    if (s == m_state) return;
    const QString prev = m_state;
    m_state = s;
    m_stateSince = QDateTime::currentMSecsSinceEpoch();
    if (s == "working") m_summary.clear();
    if (!m_active && !m_agent.isEmpty() && (s == "blocked" || s == "done") && prev != s) emit attention(s);
    emit metaChanged();
}

static QString readFirstLine(const QString &path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readLine()).trimmed() : QString();
}

static QString gitBranch(QString dir) {
    while (!dir.isEmpty()) {
        const QString head = dir + "/.git/HEAD";
        if (QFileInfo::exists(head)) {
            const QString l = readFirstLine(head);
            if (l.startsWith("ref: refs/heads/")) return l.mid(16);
            return l.left(7);
        }
        const QString parent = QFileInfo(dir).absolutePath();
        if (parent.isEmpty() || parent == dir || parent == "/") break;   // the root of the drive or filesystem
        dir = parent;
    }
    return {};
}

void TerminalSession::poll() {
    if (m_alive && !m_replaying) HostClient::instance()->requestInfo(m_id);
}

QString TerminalSession::resumeCommand() const {
    if (m_fgArgs.isEmpty() && m_agent.isEmpty() && !m_pendingRestore.isEmpty()) return m_pendingRestore;
    const QStringList args = m_fgArgs.isEmpty() && !m_agent.isEmpty() ? QStringList{m_agent} : m_fgArgs;
    const Platform::ShellKind kind = Platform::paneShellKind();
    if (kind == Platform::ShellKind::Posix) return Restore::plan(m_agent, args, m_agentSession).command;
    const QString cmd = Restore::plan(m_agent, args, m_agentSession, [kind](const QString &a) { return Platform::quote(a, kind); }).command;
    // every word is quoted, and a line that starts with a quoted word is a string to PowerShell: & makes it a call
    return kind == Platform::ShellKind::PowerShell && !cmd.isEmpty() ? "& " + cmd : cmd;
}

bool TerminalSession::resumeAutorun() const {
    if (m_fgArgs.isEmpty() && m_agent.isEmpty() && !m_pendingRestore.isEmpty()) return false;
    const QStringList args = m_fgArgs.isEmpty() && !m_agent.isEmpty() ? QStringList{m_agent} : m_fgArgs;
    return Restore::plan(m_agent, args, m_agentSession).autorun;
}

void TerminalSession::setAgentSession(const QString &id) {
    if (id.isEmpty() || id == m_agentSession) return;
    m_agentSession = id;
    emit metaChanged();   // saved with the layout
}

void TerminalSession::hostInfo(qint64 pid, qint64 fg) {
    if (!m_alive) return;
    m_pid = pid;
    bool changed = false;
    // Windows shells that report their directory (PowerShell, through nebula's prompt hook) are believed over the
    // process's own directory, which PowerShell never changes
    QString cwd = Platform::isWindows && !m_reportedCwd.isEmpty() ? m_reportedCwd : ProcInfo::cwd(m_pid);
    if (cwd.isEmpty()) cwd = m_reportedCwd;
    if (!cwd.isEmpty() && cwd != m_cwd) { m_cwd = cwd; changed = true; }
    const QString branch = gitBranch(m_cwd);
    if (branch != m_branch) { m_branch = branch; changed = true; }

    QString proc, agent;
    QStringList fgArgs;
    if (fg > 0) {
        const QStringList args = ProcInfo::arguments(fg);
        if (fg != m_pid) fgArgs = args;   // the shell itself at its prompt is not a program to restore
        const QString comm = ProcInfo::name(fg);
        proc = comm.isEmpty() ? (args.isEmpty() ? QString() : QFileInfo(args[0]).fileName()) : comm;
        agent = AgentDetect::identify(args, comm);
    }
    if (proc != m_proc) { m_proc = proc; changed = true; }
    if (fgArgs != m_fgArgs) { m_fgArgs = fgArgs; changed = true; }
    if (agent != m_agent) {
        m_agent = agent;
        // its hook may report the session before this poll notices the agent: keep that, unless the agent left
        // or its arguments name the session
        const QString fromArgs = Restore::sessionFromArgs(agent, fgArgs);
        if (agent.isEmpty() || !fromArgs.isEmpty()) m_agentSession = fromArgs;
        m_sawWorking = false;
        m_notWorkingPolls = 0;
        // opencode's TUI reports as soon as it starts, often before this poll sees it: those reports are kept
        const bool tuiSpoke = agent == "opencode" && m_reportedByTui;
        if (!tuiSpoke) {
            m_reported.clear();
            m_reportedByTui = false;
        }
        if (agent != "opencode") {
            m_oscReports = false;
            m_seenSessions.clear();
        }
        m_state = agent.isEmpty() ? QString() : "idle";
        m_stateSince = QDateTime::currentMSecsSinceEpoch();
        changed = true;
    }
    if (!m_agent.isEmpty()) {
        QString raw;
        if (!m_reported.isEmpty() && m_reportAge.isValid() && m_reportAge.elapsed() < qint64(m_reportTtl) * 1000) raw = m_reported;
        else raw = AgentDetect::classify({m_agent, tailText(14), title(), m_lastOutput.elapsed() < 1500, m_active});

        // hysteresis: a spinner can vanish for a frame or two; only leave "working" after two quiet polls
        if (raw == "done") setState("done");
        else if (raw == "working") { m_sawWorking = true; m_notWorkingPolls = 0; setState("working"); }
        else if (m_state == "working" && ++m_notWorkingPolls < 2 && raw != "blocked") {}
        else if (raw == "blocked") setState("blocked");
        else if (m_sawWorking && !m_active) { setState("done"); }
        else if (m_state != "done") { m_sawWorking = false; setState("idle"); }
    }
    if (changed) emit metaChanged();
}
