#pragma once
// What the tests share where systems differ: the home folder a test may write in, and real symbolic links.
#include "paths.h"
#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QString>
#include <cstdio>
#include <cstdlib>
#include <exception>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace TestEnv {

// Points the home folder at `dir` for this process: HOME, and on Windows also USERPROFILE (where Paths::home() looks
// there), APPDATA and LOCALAPPDATA (nebula's config and state folders there). A test that writes ~/.ssh or ~/.config
// must never reach the real ones, so the test ends here when the home or nebula's config folder did not move.
inline void setHome(const QString &dir) {
    QDir().mkpath(dir);
    qputenv("HOME", QFile::encodeName(dir));
#ifdef Q_OS_WIN
    qputenv("USERPROFILE", QDir::toNativeSeparators(dir).toLocal8Bit());
    qputenv("APPDATA", QDir::toNativeSeparators(dir + "/AppData/Roaming").toLocal8Bit());
    qputenv("LOCALAPPDATA", QDir::toNativeSeparators(dir + "/AppData/Local").toLocal8Bit());
#endif
    const QString root = QDir(dir).canonicalPath();
    if (QDir(Paths::home()).canonicalPath() != root || !QDir::cleanPath(Paths::configDir()).startsWith(QDir::cleanPath(Paths::home()) + "/")) {
        std::fprintf(stderr, "FATAL: the home folder did not move to %s (it is %s, nebula's config %s): stopping before anything is written there\n",
                     qPrintable(dir), qPrintable(Paths::home()), qPrintable(Paths::configDir()));
        std::exit(2);
    }
}

// An exception no check caught ends the test with its message on stdout (on Windows abort() says only 0xc0000409)
inline void reportUncaught() {
    std::set_terminate([] {
        try {
            if (const std::exception_ptr e = std::current_exception()) std::rethrow_exception(e);
        } catch (const std::exception &e) {
            std::printf("FAIL uncaught exception: %s\n", e.what());
        } catch (...) {
            std::printf("FAIL uncaught exception\n");
        }
        std::fflush(stdout);
        std::abort();
    });
}

// The home folder as setHome left it, to put back after a part of a test that moved it
struct SavedHome {
    QByteArray home, userProfile, appData, localAppData;
};
inline SavedHome saveHome() {
    return {qgetenv("HOME"), qgetenv("USERPROFILE"), qgetenv("APPDATA"), qgetenv("LOCALAPPDATA")};
}
inline void restoreHome(const SavedHome &s) {
    const auto put = [](const char *name, const QByteArray &v) {
        if (v.isEmpty()) qunsetenv(name);
        else qputenv(name, v);
    };
    put("HOME", s.home);
#ifdef Q_OS_WIN
    put("USERPROFILE", s.userProfile);
    put("APPDATA", s.appData);
    put("LOCALAPPDATA", s.localAppData);
#endif
}

// A symbolic link at `path` to `target`, as `ln -s` makes one: a folder link when the target is a folder, a file
// link otherwise (a missing target included). On Windows QFile::link makes a .lnk shortcut instead, an ordinary file
// to everything but Explorer, and a symbolic link needs Developer Mode or an elevated process: false without them,
// and the caller skips its link checks.
inline bool link(const QString &target, const QString &path) {
#ifdef Q_OS_WIN
    DWORD flags = SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE;
    if (QFileInfo(QFileInfo(path).absoluteDir(), target).isDir()) flags |= SYMBOLIC_LINK_FLAG_DIRECTORY;
    const QString to = QDir::toNativeSeparators(target), at = QDir::toNativeSeparators(path);
    return CreateSymbolicLinkW(reinterpret_cast<LPCWSTR>(at.utf16()), reinterpret_cast<LPCWSTR>(to.utf16()), flags) != 0;
#else
    return QFile::link(target, path);
#endif
}

// Removes a link (or a file) without following it. On Windows a folder link is removed as a folder, which QFile
// does not do.
inline bool unlink(const QString &path) {
#ifdef Q_OS_WIN
    const QFileInfo fi(path);
    if (fi.isSymbolicLink() || fi.isJunction()) {
        const QString at = QDir::toNativeSeparators(path);
        const DWORD attrs = GetFileAttributesW(reinterpret_cast<LPCWSTR>(at.utf16()));
        if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY)) return RemoveDirectoryW(reinterpret_cast<LPCWSTR>(at.utf16())) != 0;
    }
#endif
    return QFile::remove(path);
}

// Whether the tests run on a system with POSIX file modes (owner, group and others) and a /bin/sh
constexpr bool posix =
#ifdef Q_OS_WIN
    false;
#else
    true;
#endif

// NEBULA_FX_TOOL_DIRS naming no folder, so tools come from PATH (and forensics.json) alone. Empty on POSIX; Windows
// drops a variable set to nothing, so there it names a folder that does not exist.
inline void noToolDirs() {
    qputenv("NEBULA_FX_TOOL_DIRS", posix ? QByteArray("") : QDir::toNativeSeparators(QDir::tempPath() + "/nebula-test-no-tool-dirs").toLocal8Bit());
}

} // namespace TestEnv
