#pragma once
#include "fx.h"
#include <QByteArray>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QPair>
#include <QString>
#include <QStringList>

// Observation of running apps with Frida, and recording of traffic with mitmproxy. The methods (frida.*, proxy.*)
// come from instrumentMethods(); these are the pure parts they are made of, apart so they can be tested without a
// device, a proxy or a browser.
namespace Fx::Instrument {

// mitmproxy's --allow-hosts regex for a list of scope hosts. mitmproxy searches it (case-insensitively) in "host:port":
//   example.com   -> ^example\.com(:\d+)?$
//   *.example.com -> ^(?:[^.]+\.)+example\.com(:\d+)?$   (subdomains only, as in the scope)
//   10.0.0.7      -> ^10\.0\.0\.7(:\d+)?$
// It is the outer limit of what mitmproxy may decrypt; mitmproxy matches it against any name of a connection
// (address, SNI, Host header), so the capture addon (forensics/mitm/nebula_capture.py) decides within it by the
// real destination and the server's certificate. A CIDR range cannot be written as a host regex: it lands in
// notIntercepted. Empty when nothing is left, which the caller must refuse: mitmproxy without --allow-hosts would
// leave the whole decision to the addon.
QString allowHostsRegex(const QStringList &hosts, QStringList *notIntercepted = nullptr);

// The built-in observation scripts (forensics/frida/<name>.js, compiled in). builtinScript gives the resource path
// of a name ("trace-java" or "trace-java.js") and throws on anything else: a path, "..", an unknown name.
QStringList builtinScriptNames();
QString builtinScript(const QString &name);
// The header comment of a script: {name, description (its first line), params: [{name, description, required}]}
QJsonObject scriptHeader(const QString &name, const QString &source);
// What frida loads: "const NEBULA_PARAMS = <params>;\n" followed by the script
QByteArray wrapScript(const QJsonObject &params, const QByteArray &source);

// Command lines, without the program. Paths are relative: the panes run in the derived folder they write into.
QStringList fridaPsArgs(const QString &device, bool apps, bool json);
// mode: spawn (-f) or attach (-N). Frida before 16 left a spawned app paused without --no-pause.
QStringList fridaRunArgs(const QString &device, const QString &package, const QString &mode, const QString &script,
                         const QString &log, int fridaMajor);
// java: "class!method" globs; native: function globs; modules: module names. With both modules and native globs,
// each glob is limited to each module (-i module!glob); modules alone trace whole modules (-I).
QStringList fridaTraceArgs(const QString &device, const QString &package, const QString &mode, const QStringList &java,
                           const QStringList &native, const QStringList &modules, const QString &log);
// mode "scope": --allow-hosts allowHosts and connection_strategy eager (the server's certificate is known before the
// client's TLS is answered, so the addon can check it); mode "observe": no --allow-hosts and connection_strategy lazy
// (the addon lets no connection reach a server). Both: only flows the addon marks are shown (dumper_filter=~marked),
// and the addon reads its configuration from nebula-capture.json in the working folder. mitmproxy itself writes no
// file: flows.jsonl, flows.mitm and capture.json are the addon's.
QStringList mitmdumpArgs(const QString &listenHost, int port, const QString &mode, const QString &allowHosts);

// Tool output
QJsonArray parseFridaDevices(const QString &text);   // frida-ls-devices table -> [{id, type, name, os}]
QJsonArray parseFridaPs(const QString &text);        // frida-ps -j JSON or its table -> [{pid, name, identifier}]
int majorVersion(const QString &versionText);        // "Mitmproxy: 11.0.2" -> 11, "16.5.2" -> 16, -1 without one
QString fridaArch(const QString &abi);               // arm64-v8a -> arm64, armeabi-v7a -> arm; "" when unknown
// frida-server-16.5.2-android-arm64: the server build that talks to this frida, "" when either part is unknown
QString fridaServerName(const QString &fridaVersion, const QString &abi);

// A certificate (PEM or DER): {sha256_fingerprint ("AB:CD:..."), spki_sha256_base64 (what Chromium's
// --ignore-certificate-errors-spki-list takes), subject_hash_old (OpenSSL's, which names Android's system CA files),
// android_name ("<hash>.0"), subject, issuer, not_before, not_after}. Throws Error when it is not one.
QJsonObject certificateInfo(const QByteArray &pemOrDer);

// A HAR 1.2 document from the capture addon's flows.jsonl. Bodies come from bodiesDir/<sha256>, inlined up to
// maxBody bytes each (text, else base64); only a hash of 64 hex digits names a body file, and links (the folder or a
// body) are not followed, so nothing outside bodiesDir reaches the HAR. A flow recorded more than once (a
// WebSocket's upgrade, then its end) keeps its last record. Each entry's request URL is the one mitmproxy sent the
// request to; its _nebula object adds the destination, the names the client gave (Host header, SNI, CONNECT target)
// and which of them did not match the destination ("mismatch").
QJsonObject harFromFlows(const QByteArray &jsonl, const QString &bodiesDir, qint64 maxBody = 1 << 20);

// Session logs. frida.stop keeps a log as frida wrote it as evidence, and leaves in the session folder a copy in
// which no credential is in clear (fingerprints are those of the case's key while a call runs):
// Is a method or function named for a credential, so that its arguments and return value are one?
// "com.example.Auth.login(java.lang.String)", "getAccessToken", "verifyPin", "javax.crypto.spec.SecretKeySpec.$init(...)"
// (a constructor: the class's name), "Java_com_example_Native_getApiKey". Not "SSL_write" or "checkPinning".
bool credentialMethod(const QString &signature);
// One line of a log: a script's {t, kind, data} JSON object with Patterns::redactJson (which masks header values
// given as [name, value] pairs, as observe-http and the capture addon write them), and the arguments and return value
// of a "call" to a credentialMethod masked whole (in a native trace, pointers stay); any other line with
// Patterns::redactText, after what LogRedactor masks in frida-trace's text. Returns the line as it was when nothing is
// masked. A line alone has no call before it: a return value line ("<= ...") is masked.
QByteArray redactLogLine(const QByteArray &line, bool *changed = nullptr);

// redactLogLine for a whole log, line after line, which also knows which call a return value belongs to. frida-trace
// writes text, not JSON: "Auth.login(\"alice\", \"pw\")" when a method is entered and "<= \"token\"" when it returns
// (its -o file), or the same after "  1203 ms  " with "   | " per call depth and "/* TID 0x... */" lines between
// threads (what it prints). The arguments of a call to a credentialMethod are masked (JSON values, or the values of
// native "name=value" arguments; pointers stay), and so is a return value that may be one's: in the plain form, every
// "<= " while a credential call of the last calls has not returned (methods without a return value log none, so
// the line cannot be told apart more closely); with depths, the return of the call at the same depth on the same thread.
class LogRedactor {
public:
    QByteArray line(const QByteArray &line, bool *changed = nullptr);

private:
    QList<bool> m_open;                                // plain form: calls not yet returned, credential or not, last last
    QHash<QString, QList<QPair<int, bool>>> m_stacks;   // with depths: per thread, (depth, credential) of open calls
    QString m_thread;
};

// What the text of the pane a frida tool runs in says about it (tool: frida or frida-trace): "ended" when, after
// frida's last prompt or banner, the tool said goodbye, failed or was killed ("Thank you for using Frida!",
// "Failed to spawn: ...", a Python traceback, "command not found"); "running" when frida's REPL prompt
// ("[Device::app ]-> ") or frida-trace's "Started tracing" is the last thing of its own it showed; "unknown" otherwise
// (still starting, or nothing of frida's). The shell prompt that follows a tool's end cannot be recognized in general,
// so "running" is a reading of text, not a proof: the pane's foreground process says more, when nebula tells it.
QString fridaPaneState(const QString &text, const QString &tool);

} // namespace Fx::Instrument
