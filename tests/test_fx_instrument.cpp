#include "forensics/case.h"
#include "forensics/fx.h"
#include "forensics/instrument.h"
#include "forensics/web.h"
#include "forensics/runner.h"
#include "platform.h"
#include "paths.h"
#include "testenv.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QHash>
#include <QSet>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTemporaryDir>
#include <cstdio>
#include <functional>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)
#define CHECK_EQ(a, b) do { const QString _a = (a), _b = (b); if (_a != _b) { std::printf("FAIL %s:%d  [%s] != [%s]\n", __FILE__, __LINE__, qPrintable(_a), qPrintable(_b)); ++failures; } } while (0)
#define CHECK_THROWS(expr, needle) do { bool _t = false; try { expr; } catch (const Fx::Error &e) { _t = true; if (!e.message().contains(needle)) { std::printf("FAIL %s:%d  error [%s] lacks [%s]\n", __FILE__, __LINE__, qPrintable(e.message()), needle); ++failures; } } \
    if (!_t) { std::printf("FAIL %s:%d  %s did not throw\n", __FILE__, __LINE__, #expr); ++failures; } } while (0)
// a policy refusal (Fx::Refused), not a failure: Read methods leave no custody entry to tell them apart
#define CHECK_REFUSED(expr, needle) do { bool _t = false; try { expr; } catch (const Fx::Error &e) { _t = true; \
    if (!dynamic_cast<const Fx::Refused *>(&e)) { std::printf("FAIL %s:%d  [%s] is not a refusal\n", __FILE__, __LINE__, qPrintable(e.message())); ++failures; } \
    if (!e.message().contains(needle)) { std::printf("FAIL %s:%d  error [%s] lacks [%s]\n", __FILE__, __LINE__, qPrintable(e.message()), needle); ++failures; } } \
    if (!_t) { std::printf("FAIL %s:%d  %s did not throw\n", __FILE__, __LINE__, #expr); ++failures; } } while (0)

using namespace Fx;
using namespace Fx::Instrument;

static void write(const QString &path, const QByteArray &data) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly)) return;
    f.write(data);
}

static QByteArray read(const QString &path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

static QString json(const QJsonValue &v) {
    if (v.isObject()) return QString::fromUtf8(QJsonDocument(v.toObject()).toJson(QJsonDocument::Compact));
    if (v.isArray()) return QString::fromUtf8(QJsonDocument(v.toArray()).toJson(QJsonDocument::Compact));
    return v.toVariant().toString();
}

// node and python may be shims (mise, pyenv) that need the real HOME, not the test's throw-away one
static RunOptions realHome() {
    RunOptions o;
    o.env << "HOME=" + qEnvironmentVariable("NEBULA_TEST_REAL_HOME");
    return o;
}

// the in-scope / out-of-scope host strings mitmproxy would test the regex against ("host:port")
static const QStringList kIntercepted{"example.com:443", "EXAMPLE.com:80", "example.com", "v2.api.example.com:443", "a.b.api.example.com:8443", "10.1.2.3:443"};
static const QStringList kPassedThrough{"example.com.evil.net:443", "evil-example.com:443", "notexample.com:443", "x.example.com:443",
                                        "api.example.com:443", "evilapi.example.com:443", "10.1.2.30:443", "10.0.0.5:443", "example.com:443.evil.net"};

static void pureHelpers(const QString &fixtures, const QString &tmp) {
    // --allow-hosts: in-scope hosts match, lookalikes do not, CIDR ranges are reported
    QStringList skipped;
    const QString re = allowHostsRegex({"example.com", "*.api.example.com", "10.0.0.0/24", "10.1.2.3", "Example.com"}, &skipped);
    CHECK_EQ(re, "^example\\.com(:\\d+)?$|^(?:[^.]+\\.)+api\\.example\\.com(:\\d+)?$|^10\\.1\\.2\\.3(:\\d+)?$");
    CHECK_EQ(skipped.join(","), "10.0.0.0/24");
    const QRegularExpression rx(re, QRegularExpression::CaseInsensitiveOption);
    for (const QString &h : kIntercepted) if (!rx.match(h).hasMatch()) { std::printf("FAIL regex does not match %s\n", qPrintable(h)); ++failures; }
    for (const QString &h : kPassedThrough) if (rx.match(h).hasMatch()) { std::printf("FAIL regex matches lookalike %s\n", qPrintable(h)); ++failures; }
    CHECK(allowHostsRegex({"10.0.0.0/8"}).isEmpty());
    CHECK(allowHostsRegex({}).isEmpty());
    // and with the engine mitmproxy uses: Python's re.search, case-insensitive, on "host:port"
    const RunOptions withHome = realHome();
    QString python = findTool("python3");
    if (!python.isEmpty() && !run(python, {"--version"}, withHome).ok()) python.clear();
    if (!python.isEmpty()) {
        QStringList args{"-I", "-c", "import json, re, sys; rx = sys.argv[1]; print(json.dumps([bool(re.search(rx, h, re.IGNORECASE)) for h in sys.argv[2:]]))", re};
        args += kIntercepted;
        args += kPassedThrough;
        const RunResult r = run(python, args, withHome);
        CHECK(r.ok());
        const QJsonArray verdict = QJsonDocument::fromJson(r.out).array();
        CHECK(verdict.size() == kIntercepted.size() + kPassedThrough.size());
        for (int i = 0; i < verdict.size(); ++i) {
            const bool want = i < kIntercepted.size();
            if (verdict[i].toBool() != want) {
                std::printf("FAIL python re: %s %s\n", qPrintable(i < kIntercepted.size() ? kIntercepted[i] : kPassedThrough[i - kIntercepted.size()]), want ? "not matched" : "matched");
                ++failures;
            }
        }
    } else {
        std::printf("skip: python3 not found, --allow-hosts checked with Qt's regex engine only\n");
    }

    // built-in scripts: exactly the five, only by plain name
    CHECK_EQ(builtinScriptNames().join(","), "enumerate-classes,enumerate-modules,observe-http,trace-java,trace-native");
    CHECK_EQ(builtinScript("trace-java"), ":/nebula/forensics/frida/trace-java.js");
    CHECK_EQ(builtinScript("trace-java.js"), ":/nebula/forensics/frida/trace-java.js");
    CHECK_THROWS(builtinScript("../mitm/nebula_capture.py"), "not a built-in script name");
    CHECK_THROWS(builtinScript("frida/trace-java"), "not a built-in script name");
    CHECK_THROWS(builtinScript(".."), "not a built-in script name");
    CHECK_THROWS(builtinScript("..\\x"), "not a built-in script name");
    CHECK_THROWS(builtinScript("nope"), "no built-in script");
    CHECK_THROWS(builtinScript("Trace-Java"), "no built-in script");
    CHECK(QFile::exists(":/nebula/forensics/mitm/nebula_capture.py"));
    QString node = findTool("node");
    if (!node.isEmpty() && !run(node, {"--version"}, withHome).ok()) node.clear();
    for (const QString &n : builtinScriptNames()) {
        const QByteArray src = read(builtinScript(n));
        CHECK(src.contains("NEBULA_PARAMS"));
        CHECK(src.contains("emit("));
        // observation only: nothing that replaces code, return values or memory
        for (const char *banned : {"Interceptor.replace", "retval.replace", "Memory.patchCode", "Memory.protect", ".writeByteArray", ".writePointer",
                                   "writeUtf8String", "Java.choose", "$dispose", "Interceptor.revert"})
            if (src.contains(banned)) { std::printf("FAIL %s uses %s\n", qPrintable(n), banned); ++failures; }
        const QJsonObject h = scriptHeader(n, QString::fromUtf8(src));
        CHECK(!h["description"].toString().isEmpty());
        CHECK(!h["description"].toString().startsWith(n));
        CHECK(!h["params"].toArray().isEmpty());
        // the frida CLI provides the Java bridge; scripts that use it must check it is there
        if (src.contains("Java.perform")) CHECK(src.contains("typeof Java === 'undefined' || !Java.available"));
        if (!node.isEmpty()) {
            const QString file = tmp + "/syntax/" + n + ".js";
            write(file, wrapScript({{"pattern", "x"}}, src));
            const RunResult r = run(node, {"--check", file}, withHome);
            if (!r.ok()) { std::printf("FAIL node --check %s: %s\n", qPrintable(n), qPrintable(r.errText())); ++failures; }
        }
    }
    if (node.isEmpty()) std::printf("skip: node not found (or not working), no syntax check of the Frida scripts\n");
    {
        const QJsonObject tj = scriptHeader("trace-java", QString::fromUtf8(read(builtinScript("trace-java"))));
        bool classesRequired = false;
        for (const QJsonValue &p : tj["params"].toArray())
            if (p.toObject()["name"].toString() == "classes") classesRequired = p.toObject()["required"].toBool();
        CHECK(classesRequired);
    }
    // the addon compiles
    if (!python.isEmpty()) {
        const QString addon = tmp + "/addon/nebula_capture.py";
        write(addon, read(":/nebula/forensics/mitm/nebula_capture.py"));
        const RunResult r = run(python, {"-I", "-m", "py_compile", addon}, withHome);
        if (!r.ok()) { std::printf("FAIL py_compile nebula_capture.py: %s\n", qPrintable(r.errText())); ++failures; }
    } else {
        std::printf("skip: python3 not found, the mitmproxy addon is not compiled\n");
    }

    // the script wrapper: parameters as a constant, then the script as it is
    CHECK_EQ(QString::fromUtf8(wrapScript({{"a", 1}}, "main();\n")), "const NEBULA_PARAMS = {\"a\":1};\nmain();\n");
    CHECK(wrapScript({{"s", QString(QChar(0x2028))}}, "").contains("\\u2028"));

    // command lines
    CHECK_EQ(fridaRunArgs("emulator-5554", "com.example.app", "spawn", "script.js", "session.log", 16).join(' '),
             "-D emulator-5554 -f com.example.app -l script.js -o session.log");
    CHECK_EQ(fridaRunArgs("emulator-5554", "com.example.app", "spawn", "script.js", "session.log", 15).join(' '),
             "-D emulator-5554 -f com.example.app -l script.js -o session.log --no-pause");
    CHECK_EQ(fridaRunArgs("local", "com.example.app", "attach", "s.js", "l.log", 15).join(' '), "-D local -N com.example.app -l s.js -o l.log");
    CHECK_EQ(fridaTraceArgs("emulator-5554", "com.example.app", "spawn", {"com.example.*!*login*"}, {"SSL_*"}, {"libfoo.so", "libbar.so"}, "trace.log").join(' '),
             "-D emulator-5554 -f com.example.app -j com.example.*!*login* -i libfoo.so!SSL_* -i libbar.so!SSL_* -o trace.log");
    CHECK_EQ(fridaTraceArgs("emulator-5554", "com.example.app", "attach", {}, {}, {"libfoo.so"}, "trace.log").join(' '),
             "-D emulator-5554 -N com.example.app -I libfoo.so -o trace.log");
    CHECK_EQ(fridaTraceArgs("d", "p", "spawn", {}, {"open*"}, {}, "t.log").join(' '), "-D d -f p -i open* -o t.log");
    CHECK_EQ(fridaPsArgs("emulator-5554", true, true).join(' '), "-D emulator-5554 -a -i -j");
    CHECK_EQ(fridaPsArgs("local", false, false).join(' '), "-D local");
    // the addon decides and records (INS-1): mitmproxy itself writes nothing (no -w, no hardump), shows only what the
    // addon marked, and in scope mode connects to the server first so the addon can read its certificate
    CHECK_EQ(mitmdumpArgs("127.0.0.1", 8080, "scope", "^a$").join(' '),
             "--listen-host 127.0.0.1 -p 8080 --allow-hosts ^a$ --set connection_strategy=eager --set dumper_filter=~marked "
             "-s nebula_capture.py --set nebula_config=nebula-capture.json");
    // observe mode: no host is intercepted, and no connection is opened before the addon has refused it
    CHECK_EQ(mitmdumpArgs("127.0.0.1", 8081, "observe", QString()).join(' '),
             "--listen-host 127.0.0.1 -p 8081 --set connection_strategy=lazy --set dumper_filter=~marked "
             "-s nebula_capture.py --set nebula_config=nebula-capture.json");

    // tool output
    const QJsonArray devices = parseFridaDevices("Id             Type    Name              OS\n-------------  ------  ----------------  ----------\n"
                                                 "local          local   Local System      Arch Linux\nsocket         remote  Local Socket\n"
                                                 "emulator-5554  usb     Android Emulator  Android 14\n");
    CHECK(devices.size() == 3);
    CHECK_EQ(devices[2].toObject()["id"].toString(), "emulator-5554");
    CHECK_EQ(devices[2].toObject()["name"].toString(), "Android Emulator");
    CHECK_EQ(devices[2].toObject()["os"].toString(), "Android 14");
    CHECK_EQ(devices[1].toObject()["os"].toString(), "");
    const QJsonArray psJson = parseFridaPs("[{\"pid\": 1234, \"name\": \"Example\", \"identifier\": \"com.example.app\"}, {\"pid\": null, \"name\": \"C\", \"identifier\": \"com.android.chrome\"}]");
    CHECK(psJson.size() == 2 && psJson[0].toObject()["pid"].toInt() == 1234 && psJson[1].toObject()["pid"].isNull());
    const QJsonArray psTable = parseFridaPs(" PID  Name          Identifier\n----  ------------  ------------------\n1234  Example App   com.example.app\n   -  Chrome        com.android.chrome\n");
    CHECK(psTable.size() == 2);
    CHECK_EQ(psTable[0].toObject()["name"].toString(), "Example App");
    CHECK_EQ(psTable[0].toObject()["identifier"].toString(), "com.example.app");
    CHECK(psTable[1].toObject()["pid"].isNull());
    const QJsonArray procs = parseFridaPs(" PID  Name\n----  ---------------\n   1  init\n1234  com.example.app\n");
    CHECK(procs.size() == 2 && procs[1].toObject()["pid"].toInt() == 1234 && !procs[1].toObject().contains("identifier"));
    CHECK(majorVersion("Mitmproxy: 11.0.2\nPython: 3.12") == 11);
    CHECK(majorVersion("16.5.2") == 16);
    CHECK(majorVersion("") == -1);
    CHECK_EQ(fridaArch("arm64-v8a"), "arm64");
    CHECK_EQ(fridaArch("armeabi-v7a"), "arm");
    CHECK_EQ(fridaArch("x86_64"), "x86_64");
    CHECK_EQ(fridaArch("mips"), "");
    CHECK_EQ(fridaServerName("16.5.2", "arm64-v8a"), "frida-server-16.5.2-android-arm64");
    CHECK_EQ(fridaServerName("frida 17.0.1", "x86"), "frida-server-17.0.1-android-x86");
    CHECK_EQ(fridaServerName("", "x86"), "");

    // a certificate, against what openssl says about the same file
    const QJsonObject ca = certificateInfo(read(fixtures + "/ca-cert.pem"));
    CHECK_EQ(ca["subject_hash_old"].toString(), "2d08c70d");
    CHECK_EQ(ca["android_name"].toString(), "2d08c70d.0");
    CHECK_EQ(ca["sha256_fingerprint"].toString(), "A0:60:14:20:9E:CE:23:DD:5C:0C:2A:91:05:B7:FD:DF:A4:33:A8:B2:7B:26:38:4E:46:88:EF:91:A5:93:E2:C8");
    CHECK_EQ(ca["spki_sha256_base64"].toString(), "lHd1c2XMwERDVqyTwOKbmep8m1q9COkrAZxrojr0rmU=");
    CHECK_EQ(ca["subject"].toString(), "CN=nebula test CA, O=nebula tests");
    CHECK_EQ(ca["not_before"].toString(), "2026-12-17T06:00:10Z");
    CHECK_EQ(ca["not_after"].toString(), "2126-11-23T06:00:10Z");
    CHECK_THROWS(certificateInfo("hello"), "not a certificate");
    CHECK_THROWS(certificateInfo("-----BEGIN CERTIFICATE-----\nAAAA\n"), "not a certificate");

    // a HAR from the addon's flows: one entry per flow (a WebSocket's upgrade and end are one), bodies inlined
    const QString bodies = tmp + "/har/bodies";
    const QByteArray html = "<html>hi</html>", bin("\x00\x01\x02\xff", 4);
    write(bodies + "/" + sha256Hex(html), html);
    write(bodies + "/" + sha256Hex(bin), bin);
    const QByteArray jsonl =
        "{\"id\":\"f1\",\"event\":\"response\",\"time\":\"2026-12-17T12:00:00.000Z\",\"duration_ms\":12.5,\"server\":\"93.184.216.34:443\",\"method\":\"GET\","
        "\"destination\":\"example.com:443\",\"host_header\":\"evil.example.net\",\"mismatch\":[\"host_header\"],"
        "\"url\":\"https://example.com/a?x=1&y=2\",\"host\":\"example.com\",\"http_version\":\"HTTP/2.0\",\"request\":{\"headers\":[[\"host\",\"example.com\"]],\"size\":0},"
        "\"response\":{\"status\":200,\"reason\":\"OK\",\"http_version\":\"HTTP/2.0\",\"headers\":[[\"content-type\",\"text/html\"]],\"content_type\":\"text/html\","
        "\"size\":15,\"sha256\":\"" + sha256Hex(html).toUtf8() + "\"},\"tls\":{\"server\":{\"version\":\"TLSv1.3\"}}}\n"
        "{\"id\":\"f2\",\"event\":\"response\",\"time\":\"2026-12-17T12:00:01.000Z\",\"duration_ms\":3,\"method\":\"GET\",\"url\":\"wss://example.com/ws\","
        "\"request\":{\"headers\":[],\"size\":0},\"response\":{\"status\":101,\"headers\":[],\"size\":0}}\n"
        "not json\n"
        "{\"id\":\"f3\",\"event\":\"error\",\"time\":\"2026-12-17T12:00:02.000Z\",\"method\":\"POST\",\"url\":\"https://example.com/b\","
        "\"request\":{\"headers\":[],\"size\":4,\"sha256\":\"" + sha256Hex(bin).toUtf8() + "\"},\"response\":null,\"error\":\"connection reset\"}\n"
        "{\"id\":\"f2\",\"event\":\"websocket_end\",\"time\":\"2026-12-17T12:00:01.000Z\",\"duration_ms\":900,\"method\":\"GET\",\"url\":\"wss://example.com/ws\","
        "\"request\":{\"headers\":[],\"size\":0},\"response\":{\"status\":101,\"headers\":[],\"size\":0},\"websocket\":{\"messages_from_client\":2}}\n";
    const QJsonArray entries = harFromFlows(jsonl, bodies)["log"].toObject()["entries"].toArray();
    CHECK(entries.size() == 3);
    const QJsonObject e1 = entries[0].toObject();
    CHECK_EQ(e1["response"].toObject()["content"].toObject()["text"].toString(), "<html>hi</html>");
    CHECK_EQ(e1["serverIPAddress"].toString(), "93.184.216.34");
    // the request is shown where it went; the name the client gave instead is kept beside it (INS-2)
    CHECK_EQ(e1["request"].toObject()["url"].toString(), "https://example.com/a?x=1&y=2");
    CHECK_EQ(e1["_nebula"].toObject()["destination"].toString(), "example.com:443");
    CHECK_EQ(e1["_nebula"].toObject()["host_header"].toString(), "evil.example.net");
    CHECK_EQ(json(e1["_nebula"].toObject()["mismatch"]), "[\"host_header\"]");
    CHECK(e1["request"].toObject()["queryString"].toArray().size() == 2);
    CHECK(entries[1].toObject()["time"].toDouble() == 900);   // the later record of f2 won
    CHECK(entries[1].toObject()["_nebula"].toObject()["websocket"].toObject()["messages_from_client"].toInt() == 2);
    const QJsonObject e3 = entries[2].toObject();
    CHECK(e3["response"].toObject()["status"].toInt() == 0);
    CHECK_EQ(e3["response"].toObject()["_error"].toString(), "connection reset");
    CHECK_EQ(e3["request"].toObject()["postData"].toObject()["text"].toString(), QString::fromLatin1(bin.toBase64()));

    // a body is named by its SHA-256 only: a hash from flows.jsonl cannot lead out of bodies/, and a link there is not followed
    {
        write(tmp + "/har/outside.txt", "OUTSIDE-SECRET");
        const QString outsideSha = sha256Hex("OUTSIDE-SECRET");
        TestEnv::link(tmp + "/har/outside.txt", bodies + "/" + outsideSha);
        const QByteArray escape =
            "{\"id\":\"t1\",\"method\":\"GET\",\"url\":\"https://example.com/t\",\"request\":{\"headers\":[],\"size\":0},"
            "\"response\":{\"status\":200,\"headers\":[],\"size\":14,\"sha256\":\"../outside.txt\"}}\n"
            "{\"id\":\"t2\",\"method\":\"GET\",\"url\":\"https://example.com/u\",\"request\":{\"headers\":[],\"size\":0},"
            "\"response\":{\"status\":200,\"headers\":[],\"size\":14,\"sha256\":\"" + outsideSha.toUtf8() + "\"}}\n";
        const QJsonObject har = harFromFlows(escape, bodies);
        CHECK(har["log"].toObject()["entries"].toArray().size() == 2);
        CHECK(!json(har).contains("OUTSIDE-SECRET"));
        CHECK(!json(har).contains("outside.txt"));
    }

    // session logs: which calls are calls with a credential, and what of a line may stay in the session folder
    for (const char *yes : {"com.example.Auth.login(java.lang.String, java.lang.String)", "com.example.Session.getAccessToken()", "setPassword",
                            "verifyPin", "checkOtp", "onSignIn", "authenticateUser", "javax.crypto.spec.SecretKeySpec.$init(byte[], java.lang.String)",
                            "Java_com_example_Native_getApiKey"})
        if (!credentialMethod(yes)) { std::printf("FAIL credentialMethod(%s) is false\n", yes); ++failures; }
    for (const char *no : {"SSL_write", "com.example.Net.checkPinning()", "spinLock", "okhttp3.OkHttpClient.newCall(okhttp3.Request)",
                           "com.example.Api.getUser(int)", "getKeyboardType", "open", ""})
        if (credentialMethod(no)) { std::printf("FAIL credentialMethod(%s) is true\n", no); ++failures; }
    {
        const QByteArray jwt = "eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiJhbGljZSJ9.c2lnbmF0dXJlLXZhbHVl";
        bool changed = false;
        const QByteArray http = "{\"t\":\"x\",\"kind\":\"http\",\"data\":{\"via\":\"okhttp3\",\"method\":\"GET\","
                                "\"url\":\"https://api.example.com/v1/me?access_token=tok9f8e7d6c5b4a&page=2\","
                                "\"headers\":[[\"Authorization\",\"Bearer " + jwt + "\"],[\"Accept\",\"application/json\"],[\"Cookie\",\"sid=ck5e6f7a8b9c0d\"]]}}\n";
        const QByteArray h = redactLogLine(http, &changed);
        CHECK(changed);
        CHECK(h.endsWith("\n") && !h.endsWith("\n\n"));
        for (const char *gone : {"eyJhbGciOiJIUzI1NiJ9", "tok9f8e7d6c5b4a", "ck5e6f7a8b9c0d"})
            if (h.contains(gone)) { std::printf("FAIL redacted log line still holds %s: %s\n", gone, h.constData()); ++failures; }
        for (const char *kept : {"\"Authorization\"", "\"Accept\"", "application/json", "\"Cookie\"", "api.example.com/v1/me", "\"kind\":\"http\""})
            if (!h.contains(kept)) { std::printf("FAIL redacted log line lost %s: %s\n", kept, h.constData()); ++failures; }
        const QByteArray login = redactLogLine("{\"t\":\"x\",\"kind\":\"call\",\"data\":{\"method\":\"com.example.Auth.login(java.lang.String, java.lang.String)\","
                                               "\"thread\":\"main\",\"args\":[\"alice\",\"hunter2\"],\"ret\":true}}\r\n", &changed);
        CHECK(changed && login.endsWith("\r\n"));
        CHECK(!login.contains("hunter2") && !login.contains("alice") && login.contains("(7 chars, fp ") && login.contains("Auth.login("));
        const QByteArray pin = redactLogLine("{\"kind\":\"call\",\"data\":{\"method\":\"a.B.verifyPin(int)\",\"args\":[4711],\"ret\":{\"array\":4,\"hex\":\"00112233\"}}}");
        CHECK(!pin.contains("4711") && !pin.contains("00112233") && pin.contains("\"array\":4"));
        const QByteArray native = redactLogLine("{\"kind\":\"call\",\"data\":{\"fn\":\"Java_com_example_Native_getApiKey\",\"args\":[{\"ptr\":\"0x7f001234\","
                                                "\"str\":\"AKIAQ3EGRZK5ZNEXAMPL\"}],\"ret\":\"0x7f00abcd\"}}\n");
        CHECK(!native.contains("AKIAQ3EGRZK5ZNEXAMPL") && native.contains("0x7f001234") && native.contains("0x7f00abcd"));
        // in a Java call "0x..." is a value, not an address
        const QByteArray javaHex = redactLogLine("{\"kind\":\"call\",\"data\":{\"method\":\"a.B.getSessionKey()\",\"args\":[],\"ret\":\"0xc0ffee1234abcd99\"}}");
        CHECK(!javaHex.contains("c0ffee1234abcd99"));
        // a call to anything else keeps its values; a line with nothing to mask is kept byte for byte
        const QByteArray plain = "{\"t\":\"x\",\"kind\":\"call\",\"data\":{\"method\":\"com.example.Api.getUser(int)\",\"args\":[42],\"ret\":\"Alice\"}}\n";
        CHECK(redactLogLine(plain, &changed) == plain && !changed);
        CHECK(redactLogLine("  \n", &changed) == "  \n" && !changed);
        const QByteArray text = redactLogLine("  1234 ms  login ok, password=hunter2 for alice\n", &changed);
        CHECK(changed && !text.contains("hunter2") && text.endsWith("\n"));
    }

    // frida-trace's text (INS-4): the arguments of a credential method and what it gives back are masked like the
    // JSON log's, in the plain form of its -o file and in the form it prints (time, depth, threads)
    {
        const auto redactAll = [](const QByteArray &log, int *changedLines) {
            LogRedactor r;
            QByteArray out;
            *changedLines = 0;
            for (const QByteArray &l : log.split('\n')) {
                if (l.isEmpty()) continue;
                bool changed = false;
                out += r.line(l + "\n", &changed);
                if (changed) ++*changedLines;
            }
            return out;
        };
        int changedLines = 0;
        const QByteArray plain =
            "Api.getUser(42)\n"
            "<= \"Alice\"\n"
            "Auth.login(\"alice\", \"hunter2pass\")\n"
            "Http.post(\"https://example.com/login\")\n"
            "<= 200\n"
            "<= true\n"
            "Session.getAccessToken()\n"
            "<= \"a8f5f167f44f4964e6c998dee827110c\"\n"
            "Vault.verifyPin(4711)\n"
            "Api.getItems(\"books\")\n"
            "<= \"[3 items]\"\n"
            "open(path=\"/data/user/0/com.example.app/x\", oflag=0x0)\n"
            "Java_com_example_Native_getApiKey(env=0x7f001234, key=\"AKIAQ3EGRZK5ZNEXAMPL\")\n";
        const QByteArray masked = redactAll(plain, &changedLines);
        for (const char *gone : {"hunter2pass", "\"alice\"", "a8f5f167f44f4964e6c998dee827110c", "4711", "AKIAQ3EGRZK5ZNEXAMPL"})
            if (masked.contains(gone)) { std::printf("FAIL frida-trace text still holds %s:\n%s\n", gone, masked.constData()); ++failures; }
        for (const char *kept : {"Api.getUser(42)\n<= \"Alice\"\n", "Auth.login(", "Session.getAccessToken()\n", "Vault.verifyPin(",
                                 "open(path=\"/data/user/0/com.example.app/x\", oflag=0x0)", "env=0x7f001234", "key=\""})
            if (!masked.contains(kept)) { std::printf("FAIL frida-trace text lost %s:\n%s\n", kept, masked.constData()); ++failures; }
        // login, the value under it (200; true stays true), the token, the PIN, the value after the PIN call (verifyPin
        // returns nothing, so it may still be open), the native key
        CHECK(changedLines == 6);
        // printed form: depths say which call a value returns from, thread by thread
        const QByteArray printed =
            "           /* TID 0x1a2b */\n"
            "  1203 ms  Auth.login(\"alice\", \"hunter2pass\")\n"
            "  1204 ms     | Api.getUser(7)\n"
            "  1205 ms     | <= \"Bob\"\n"
            "  1206 ms  <= \"tok-9f8e7d6c5b4a3f2e1d0c\"\n"
            "  1300 ms  Api.getUser(8)\n"
            "  1301 ms  <= \"Carol\"\n";
        const QByteArray printedMasked = redactAll(printed, &changedLines);
        CHECK(!printedMasked.contains("hunter2pass") && !printedMasked.contains("tok-9f8e7d6c5b4a3f2e1d0c"));
        CHECK(printedMasked.contains("  1204 ms     | Api.getUser(7)\n  1205 ms     | <= \"Bob\"\n"));
        CHECK(printedMasked.contains("  1300 ms  Api.getUser(8)\n  1301 ms  <= \"Carol\"\n"));
        CHECK(printedMasked.contains("/* TID 0x1a2b */"));
        // alone, a return value has no call before it: masked
        bool changed = false;
        CHECK(!redactLogLine("<= \"s3cr3t-value-123\"\n", &changed).contains("s3cr3t-value-123") && changed);
    }

    // what a frida pane shows (INS-9): exit goes only to a frida that still runs
    CHECK_EQ(fridaPaneState("     ____\n    / _  |   Frida 16.5.2 - A world-class dynamic instrumentation toolkit\nSpawned `com.example.app`. Resuming main thread!\n"
                            "[Android Emulator 5554::com.example.app ]-> ", "frida"), "running");
    CHECK_EQ(fridaPaneState("Spawned `com.example.app`. Resuming main thread!\n[Android Emulator 5554::com.example.app ]-> exit\n\nThank you for using Frida!\n$ ", "frida"),
             "ended");
    CHECK_EQ(fridaPaneState("$ frida -D emulator-5554 -f com.example.app -l script.js -o session.log\nFailed to spawn: unable to find application with identifier "
                            "'com.example.app'\n$ ", "frida"), "ended");
    CHECK_EQ(fridaPaneState("$ frida -D x\nfish: Unknown command: frida\nbash: frida: command not found\n$ ", "frida"), "ended");
    CHECK_EQ(fridaPaneState("[Local::app ]-> console output\nProcess terminated\n\nThank you for using Frida!\n", "frida"), "ended");
    // an error the script printed while frida keeps running: the prompt under it is what counts
    CHECK_EQ(fridaPaneState("[Local::app ]-> \nError: something in the script\n[Local::app ]-> ", "frida"), "running");
    CHECK_EQ(fridaPaneState("$ ls\nfoo bar\n$ ", "frida"), "unknown");
    CHECK_EQ(fridaPaneState("Spawning `com.example.app`...\n", "frida"), "unknown");
    CHECK_EQ(fridaPaneState("Instrumenting...\nStarted tracing 3 functions. Web UI available at http://localhost:1234/\n", "frida-trace"), "running");
    CHECK_EQ(fridaPaneState("Started tracing 3 functions.\nFailed to attach: unable to connect\n$ ", "frida-trace"), "ended");

    // header values as nebula's own tools write them, [name, value] pairs, are masked in the copy agents read, and the
    // names stay: a flow of the capture addon (flows.jsonl), and observe-http's log
    {
        const QByteArray jwt = "eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiJib2IifQ.c2lnbmF0dXJlLXR3bw";
        const QByteArray flow = "{\"id\":\"f9\",\"url\":\"https://example.com/api\",\"request\":{\"headers\":[[\"Authorization\",\"Bearer " + jwt +
                                "\"],[\"Cookie\",\"sid=ck1a2b3c4d5e6f\"],[\"Accept\",\"*/*\"]],\"size\":0},\"response\":{\"status\":200,\"headers\":"
                                "[[\"Set-Cookie\",\"sid=ck9z8y7x6w5v; Path=/; HttpOnly\"],[\"Content-Type\",\"application/json\"]]}}\n";
        bool changed = false;
        const QByteArray f = redactLogLine(flow, &changed);
        CHECK(changed);
        for (const char *gone : {"eyJhbGciOiJIUzI1NiJ9", "ck1a2b3c4d5e6f", "ck9z8y7x6w5v"})
            if (f.contains(gone)) { std::printf("FAIL redacted flow still holds %s: %s\n", gone, f.constData()); ++failures; }
        for (const char *kept : {"[\"Authorization\",\"Bearer ", "[\"Cookie\",", "[\"Set-Cookie\",", "[\"Accept\",\"*/*\"]",
                                 "[\"Content-Type\",\"application/json\"]", "\"status\":200"})
            if (!f.contains(kept)) { std::printf("FAIL redacted flow lost %s: %s\n", kept, f.constData()); ++failures; }

        // observe-http as it runs, under a stand-in for Frida's Java bridge that has OkHttp only: one request with an
        // Authorization header. Names alone go under header_names (two names under headers would read as one
        // [name, value] pair, and the second name would be masked as a value); with values=true the pairs go under
        // headers.
        if (!node.isEmpty()) {
            const QByteArray bridge = R"JS(
const okhttpNewCall = { apply: function () { return 'call'; } };
const knownClasses = {
    'java.lang.System': { identityHashCode: function () { return 1; } },
    'okhttp3.OkHttpClient': { newCall: { overloads: [okhttpNewCall] } },
};
globalThis.Java = {
    available: true,
    perform: function (fn) { fn(); },
    use: function (name) { if (!(name in knownClasses)) throw new Error('no class ' + name); return knownClasses[name]; },
    cast: function (x) { return x; },
};
)JS";
            const QByteArray request = R"JS(
const sentHeaders = [['Authorization', 'Bearer JWT'], ['Accept', 'application/json']];
okhttpNewCall.implementation.call({}, {
    method: function () { return 'GET'; },
    url: function () { return { toString: function () { return 'https://api.example.com/v1/me'; } }; },
    headers: function () {
        return { size: function () { return sentHeaders.length; }, name: function (i) { return sentHeaders[i][0]; },
                 value: function (i) { return sentHeaders[i][1]; } };
    },
});
)JS";
            for (const bool values : {false, true}) {
                const QString file = tmp + "/observe/" + (values ? "values" : "names") + ".js";
                write(file, bridge + wrapScript({{"values", values}}, read(builtinScript("observe-http"))) + QByteArray(request).replace("JWT", jwt));
                const RunResult r = run(node, {file}, withHome);
                if (!r.ok()) { std::printf("FAIL observe-http under node: %s\n", qPrintable(r.errText())); ++failures; }
                QByteArray http;
                for (const QByteArray &l : r.out.split('\n'))
                    if (QJsonDocument::fromJson(l).object()["kind"].toString() == "http") http = l + "\n";
                const QJsonObject data = QJsonDocument::fromJson(http).object()["data"].toObject();
                CHECK_EQ(data["url"].toString(), "https://api.example.com/v1/me");
                const QByteArray kept = redactLogLine(http, &changed);
                if (!values) {
                    CHECK_EQ(json(data["header_names"]), "[\"Authorization\",\"Accept\"]");
                    CHECK(!data.contains("headers"));
                    CHECK(!changed && kept == http);
                } else {
                    CHECK_EQ(json(data["headers"]), "[[\"Authorization\",\"Bearer " + QString::fromUtf8(jwt) + "\"],[\"Accept\",\"application/json\"]]");
                    CHECK(!data.contains("header_names"));
                    CHECK(changed && !kept.contains(jwt) && kept.contains("[\"Authorization\",\"Bearer ") && kept.contains("[\"Accept\",\"application/json\"]"));
                }
            }
        }

        // trace-java as it runs (INS-7), under a stand-in for the Java bridge that notes every piece of the app's code
        // the script runs: describing arguments and results never calls an app's toString() or size() (an app's list
        // and an app's enum included), and the calls the script itself makes while it describes one (here
        // Thread.currentThread() and getName(), traced too) are let through without being logged or describing again
        if (!node.isEmpty()) {
            const QByteArray bridge = R"JS(
globalThis.Process = { getCurrentThreadId: function () { return 1; } };
const ran = [];
const JDK = /^java\./;
function jobj(cls, extra) { return Object.assign({ $className: cls, _cls: cls }, extra || {}); }
function makeClass(name, methods) {
    const w = { $className: name, class: { getDeclaredMethods: function () { return Object.keys(methods).map(function (n) { return { getName: function () { return n; } }; }); } } };
    Object.keys(methods).forEach(function (n) {
        const m = methods[n];
        const ov = { argumentTypes: m.args.map(function (c) { return { className: c }; }), returnType: { className: m.ret }, implementation: null,
                     apply: function (self, args) { return m.fn.apply(self, args); } };
        const f = function () { return ov.implementation ? ov.implementation.apply(this, arguments) : m.fn.apply(this, arguments); };
        f.overloads = [ov];
        w[n] = f;
    });
    return w;
}
const knownClasses = {};
const thread = jobj('java.lang.Thread', { getName: function () { return knownClasses['java.lang.Thread'].getName.apply(this, arguments); } });
knownClasses['java.lang.Thread'] = makeClass('java.lang.Thread', {
    currentThread: { args: [], ret: 'java.lang.Thread', fn: function () { return thread; } },
    getName: { args: [], ret: 'java.lang.String', fn: function () { return 'main'; } },
});
knownClasses['com.example.Shop'] = makeClass('com.example.Shop', {
    checkout: { args: ['java.util.List', 'java.lang.String', 'com.example.PayMethod', 'com.example.Item', 'java.util.List'], ret: 'java.math.BigDecimal',
                fn: function () { return jobj('java.math.BigDecimal', { _str: '19.90' }); } },
});
knownClasses['java.lang.Enum'] = { class: { isInstance: function (v) { return v._enum !== undefined; } } };
globalThis.Java = {
    available: true,
    perform: function (fn) { fn(); },
    use: function (name) {
        if (name in knownClasses) return knownClasses[name];
        if (JDK.test(name)) return { $className: name };
        throw new Error('no class ' + name);
    },
    cast: function (v) {
        return {
            getClass: function () { return { getName: function () { return v._cls; } }; },
            toString: function () { if (!JDK.test(v._cls)) ran.push(v._cls + '.toString'); return v._str; },
            name: function () { return v._enum; },
            size: function () { if (!JDK.test(v._cls)) ran.push(v._cls + '.size'); return v._items.length; },
        };
    },
    enumerateLoadedClasses: function (cb) { ['com.example.Shop', 'java.lang.Thread', 'com.example.Item'].forEach(cb.onMatch); cb.onComplete(); },
    enumerateClassLoadersSync: function () { return []; },
};
)JS";
            const QByteArray app = R"JS(
const appList = jobj('com.example.ItemList', { _items: [1, 2, 3], _str: 'ItemList(sku-1, sku-2, sku-3)' });
knownClasses['com.example.Shop'].checkout.call(jobj('com.example.Shop'), jobj('java.util.ArrayList', { _items: [1, 2], _str: '[Item(a), Item(b)]' }), 'coupon-1',
    jobj('com.example.PayMethod', { _enum: 'CARD', _str: 'PayMethod(card 4111)' }), jobj('com.example.Item', { _str: 'Item(sku-9)' }), appList);
knownClasses['java.lang.Thread'].currentThread();
console.log('RAN ' + JSON.stringify(ran));
)JS";
            const QString file = tmp + "/trace-java/run.js";
            write(file, bridge + wrapScript({{"classes", QJsonArray{"com.example.Shop", "java.lang.Thread"}}, {"rescan", 0}, {"tostring", true}},
                                            read(builtinScript("trace-java"))) + app);
            RunOptions o = withHome;
            o.timeoutMs = 30000;   // the script before INS-7 looped for ever here
            const RunResult r = run(node, {file}, o);
            if (!r.ok()) { std::printf("FAIL trace-java under node: %s\n", qPrintable(r.errText())); ++failures; }
            QList<QJsonObject> traced;
            bool warned = false;
            QByteArray ranLine;
            for (const QByteArray &l : r.out.split('\n')) {
                if (l.startsWith("RAN ")) ranLine = l.mid(4);
                const QJsonObject o = QJsonDocument::fromJson(l).object();
                if (o["kind"].toString() == "call") traced << o["data"].toObject();
                if (o["kind"].toString() == "warning" && o["data"].toObject()["message"].toString().contains("tostring is not supported")) warned = true;
            }
            CHECK_EQ(QString::fromUtf8(ranLine), "[]");
            CHECK(warned);
            CHECK(traced.size() == 2);
            if (traced.size() == 2) {
                const QJsonObject checkout = traced[0];
                CHECK_EQ(checkout["method"].toString(), "com.example.Shop.checkout(java.util.List, java.lang.String, com.example.PayMethod, com.example.Item, java.util.List)");
                CHECK_EQ(checkout["thread"].toString(), "main");
                CHECK_EQ(json(checkout["args"]), "[{\"class\":\"java.util.ArrayList\",\"size\":2},\"coupon-1\",{\"class\":\"com.example.PayMethod\",\"name\":\"CARD\"},"
                                                 "\"<com.example.Item>\",\"<com.example.ItemList>\"]");
                CHECK_EQ(checkout["ret"].toString(), "19.90");
                // the app's own call is traced; the script's calls to the same methods are not
                CHECK_EQ(traced[1]["method"].toString(), "java.lang.Thread.currentThread()");
                CHECK_EQ(traced[1]["ret"].toString(), "<java.lang.Thread>");
            }
            for (const char *app : {"sku-", "card 4111", "Item(a)"})
                if (r.out.contains(app)) { std::printf("FAIL trace-java ran the app's code to describe a value: %s\n", app); ++failures; }
        }
    }
}

int main(int argc, char **argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);   // the FAIL lines before an uncaught exception still show
    QCoreApplication app(argc, argv);
    const QString fixtures = (argc > 1 ? QString::fromLocal8Bit(argv[1]) : QStringLiteral("tests/fx")) + "/instrument";
    QTemporaryDir tmp;
    qputenv("NEBULA_TEST_REAL_HOME", qgetenv("HOME"));
    // a throw-away HOME: the fake tools' config, the mitmproxy CA and nebula's settings all live under it
    TestEnv::setHome(tmp.path());
    qputenv("NEBULA_SOCKET", (tmp.path() + "/no-nebula.sock").toUtf8());
    // the text typed into panes is quoted for the pane's shell: pin a POSIX one, so the checks below hold whatever the
    // login shell of whoever runs the test (fish quotes differently)
    write(Paths::configDir() + "/settings.json", "{\"shell\": \"/bin/sh\"}");
    if (!QFile::exists(fixtures + "/ca-cert.pem")) {
        std::printf("FAIL fixtures not found in %s (pass the tests/fx folder as the first argument)\n", qPrintable(fixtures));
        return 1;
    }

    pureHelpers(fixtures, tmp.path());

    // methods that need no case
    Ctx bare;
    bare.cwd = tmp.path();
    bare.actor = "examiner";
    {
        const QJsonObject none = call("proxy.ca", {}, bare).toObject();
        CHECK(!none["exists"].toBool());
        CHECK(none["note"].toString().contains("proxy.start"));
        write(tmp.path() + "/.mitmproxy/mitmproxy-ca-cert.pem", read(fixtures + "/ca-cert.pem"));
        const QJsonObject ca = call("proxy.ca", {}, bare).toObject();
        CHECK(ca["exists"].toBool());
        CHECK_EQ(ca["android_name"].toString(), "2d08c70d.0");
        CHECK_EQ(ca["browser_flag"].toString(), "--ignore-certificate-errors-spki-list=lHd1c2XMwERDVqyTwOKbmep8m1q9COkrAZxrojr0rmU=");
        if (ca.contains("openssl_agrees")) {
            CHECK(ca["openssl_agrees"].toObject()["subject_hash_old"].toBool());
            CHECK(ca["openssl_agrees"].toObject()["spki_sha256_base64"].toBool());
        } else {
            std::printf("skip: openssl not found, the CA values are not cross-checked\n");
        }
        const QJsonArray scripts = call("frida.scripts", {}, bare).toObject()["scripts"].toArray();
        CHECK(scripts.size() == 5);
    }

    // everything below drives fake tools (Python scripts with a shebang): POSIX only
    const QString python = QStandardPaths::findExecutable("python3");
    if (Platform::isWindows || python.isEmpty()) {
        std::printf("skip: the tool adapters are tested with fake tools that need a POSIX system and python3\n");
        std::printf(failures ? "%d failure(s)\n" : "ok\n", failures);
        return failures ? 1 : 0;
    }
    const QString bin = tmp.path() + "/bin";
    QDir().mkpath(bin);
    QJsonObject toolsConf;
    for (const QString &t : QStringList{"adb", "frida", "frida-ps", "frida-ls-devices", "frida-trace", "mitmdump", "chromium"}) {
        QFile::copy(fixtures + "/fake_tool.py", bin + "/" + t);
        QFile::setPermissions(bin + "/" + t, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        toolsConf[t] = bin + "/" + t;
    }
    const QString forensicsConf = Paths::configDir() + "/forensics.json";
    write(forensicsConf, QJsonDocument(QJsonObject{{"tools", toolsConf}}).toJson());
    // only the fake tools and PATH: no Android SDK or ~/.local/bin of this machine
    qputenv("NEBULA_FX_TOOL_DIRS", bin.toUtf8());
    const QString callsLog = bin + "/calls.log";
    const auto calls = [&] { return QString::fromUtf8(read(callsLog)); };

    const QString dir = tmp.path() + "/case";
    auto c = Case::create(dir, {{"title", "Example app, dynamic"}, {"examiner", "enrell"}},
                          {{"authorization", QJsonObject{{"authorized_by", "Ana Lima (CISO, Example Ltd)"}, {"reference", "ENG-2026-041"}}},
                           {"targets", QJsonObject{{"hosts", QJsonArray{"example.com", "*.api.example.com", "10.0.0.0/24"}},
                                                   {"packages", QJsonArray{"com.example.app", "com.example.labs.*"}}}}},
                          "lead");

    // a context that records what would be asked of the nebula window, with a stand-in for the window's panes: what
    // runs in a pane's foreground (its label) and what it shows; a tool quits when it is told to (exit, Ctrl+C) unless
    // toolIgnoresQuit, and a pane in closedPanes is gone
    QList<QPair<QString, QJsonObject>> api;
    bool paneFails = false, windowDown = false, toolIgnoresQuit = false, windowReportsProcess = true;
    QHash<int, QString> paneLabel, paneText;
    QSet<int> closedPanes;
    std::function<void()> whileSplitting;   // runs while nebula opens a pane (another call arriving meanwhile)
    std::function<void()> onQuit;           // what the tool does as it quits (mitmdump's addon writes its last report)
    Ctx ctx;
    ctx.actor = "mobile-dynamic";
    ctx.cwd = dir;
    ctx.callerPane = 3;
    ctx.api = [&](const QString &method, const QJsonObject &params) -> QJsonValue {
        api << qMakePair(method, params);
        const int pane = params["pane"].toInt();
        if (paneFails && method == "pane.split") throw Error("nebula could not split pane 3 (test)");
        if (method == "pane.split" || method == "agent.launch") {
            if (whileSplitting) {
                const std::function<void()> f = whileSplitting;
                whileSplitting = nullptr;
                f();
            }
            return QJsonObject{{"pane", 7}};
        }
        if (windowDown) throw Error("nebula is not running (test)");
        if (method.startsWith("pane.") && closedPanes.contains(pane)) throw Error("no such pane");
        if (method == "pane.get") {
            QJsonObject info{{"id", pane}, {"label", paneLabel.value(pane)}, {"agent", ""}};
            if (windowReportsProcess) info["process"] = paneLabel.value(pane);
            return info;
        }
        if (method == "pane.read") return paneText.value(pane);
        const bool quit = (method == "pane.send_text" && params["text"].toString() == "exit") || method == "pane.send_keys";
        if (quit && !toolIgnoresQuit && paneLabel.value(pane) != "sh") {
            paneText[pane] += method == "pane.send_text" ? "exit\n\nThank you for using Frida!\n$ " : "^C\n$ ";
            paneLabel[pane] = "sh";
            if (onQuit) onQuit();
        }
        return QJsonObject();
    };
    // what pane 7 runs and shows now
    const auto paneRuns = [&](const QString &label, const QString &text) {
        paneLabel[7] = label;
        paneText[7] = text;
    };
    const QString fridaPrompt = "Spawned `com.example.app`. Resuming main thread!\n[Android Emulator 5554::com.example.app ]-> ";
    const auto sentText = [&] {
        for (int i = api.size() - 1; i >= 0; --i)
            if (api[i].first == "pane.send_text") return api[i].second["text"].toString();
        return QString();
    };
    // what was typed or pressed in panes since api was cleared
    const auto typed = [&] {
        QStringList out;
        for (const auto &a : api)
            if (a.first == "pane.send_text") out << a.second["text"].toString();
            else if (a.first == "pane.send_keys") out << json(a.second["keys"]);
        return out;
    };
    // what the custody log recorded for a method's calls ("ok", "error", "refused"), oldest first; an Active step's
    // "started" entry, written before it reaches anything, is left out
    const auto outcomes = [&](const QString &action) {
        QStringList out;
        for (const QJsonValue &e : c->custody(0))
            if (e.toObject()["action"].toString() == action && e.toObject()["details"].toObject()["outcome"].toString() != "started")
                out << e.toObject()["details"].toObject()["outcome"].toString();
        return out;
    };
    const auto lastEntry = [&](const QString &action) {
        const QJsonArray all = c->custody(0);
        for (int i = all.size() - 1; i >= 0; --i)
            if (all[i].toObject()["action"].toString() == action) return all[i].toObject();
        return QJsonObject();
    };

    // another case on this machine: its .nebula folder is no more a method's to read than this case's own
    const QString otherDir = tmp.path() + "/other-case";
    Case::create(otherDir, {{"title", "Another case"}, {"examiner", "enrell"}}, {}, "lead")->secretKey();
    c->secretKey();

    // proxy.ca reads whatever file it is pointed at, but never one in a case's .nebula folder (the case's secret key):
    // from inside a case or not, by its path or through a link, there or not
    {
        QDir().mkpath(dir + "/notes");
        TestEnv::link(dir + "/.nebula/secret.key", tmp.path() + "/innocent.pem");
        TestEnv::link(dir + "/.nebula", tmp.path() + "/innocent-dir");
        const int custodyBefore = c->custody(0).size();
        CHECK_REFUSED(call("proxy.ca", {{"path", dir + "/.nebula/secret.key"}}, bare), ".nebula folder");
        CHECK_REFUSED(call("proxy.ca", {{"path", tmp.path() + "/innocent.pem"}}, bare), ".nebula folder");
        CHECK_REFUSED(call("proxy.ca", {{"path", tmp.path() + "/innocent-dir/secret.key"}}, bare), ".nebula folder");
        CHECK_REFUSED(call("proxy.ca", {{"path", dir + "/.nebula/not-there.pem"}}, bare), ".nebula folder");
        CHECK_REFUSED(call("proxy.ca", {{"path", ".nebula/secret.key"}}, ctx), ".nebula folder");
        CHECK_REFUSED(call("proxy.ca", {{"path", otherDir + "/.nebula/secret.key"}}, ctx), ".nebula folder");
        CHECK_REFUSED(call("proxy.ca", {{"path", otherDir + "/.nebula"}}, ctx), ".nebula folder");
        // a certificate anywhere else, inside a case too, is read
        write(dir + "/notes/ca.pem", read(fixtures + "/ca-cert.pem"));
        CHECK_EQ(call("proxy.ca", {{"path", "notes/ca.pem"}}, ctx).toObject()["android_name"].toString(), "2d08c70d.0");
        CHECK(call("proxy.ca", {{"path", tmp.path() + "/no-such.pem"}}, bare).toObject()["exists"] == false);
        CHECK(c->custody(0).size() == custodyBefore);   // a Read method: nothing to record
    }

    // frida.devices: parsed, each with its scope
    {
        const QJsonArray devs = call("frida.devices", {}, ctx).toObject()["devices"].toArray();
        CHECK(devs.size() == 4);
        QHash<QString, bool> scope;
        for (const QJsonValue &d : devs) scope[d.toObject()["id"].toString()] = d.toObject()["in_scope"].toBool();
        CHECK(scope["local"] && scope["emulator-5554"] && !scope["R58M1234567"] && !scope["socket"]);
    }

    // frida.ps: refused for a device outside the scope before anything runs
    {
        const QString before = calls();
        CHECK_THROWS(call("frida.ps", {{"device", "R58M1234567"}}, ctx), "out of scope");
        CHECK_THROWS(call("frida.ps", {{"device", "socket"}}, ctx), "out of scope");
        CHECK_EQ(calls(), before);
        // a target outside the scope is a refusal in the record, not a failure
        CHECK_EQ(outcomes("frida.ps").join(","), "refused,refused");
        const QJsonObject ps = call("frida.ps", {{"device", "emulator-5554"}}, ctx).toObject();
        CHECK(ps["count"].toInt() == 3);
        CHECK(ps["in_scope"].toInt() == 2);
        const QJsonArray items = ps["items"].toArray();
        CHECK(items[0].toObject()["in_scope"].toBool() && items[1].toObject()["in_scope"].toBool() && !items[2].toObject()["in_scope"].toBool());
        CHECK(calls().contains("[\"frida-ps\", \"-D\", \"emulator-5554\", \"-a\", \"-i\", \"-j\"]"));
        const QJsonObject limited = call("frida.ps", {{"device", "emulator-5554"}, {"limit", "1"}}, ctx).toObject();
        CHECK(limited["items"].toArray().size() == 1 && limited["truncated"].toString().startsWith("2 more"));
        CHECK(call("frida.ps", {{"device", "emulator-5554"}, {"in_scope_only", "true"}}, ctx).toObject()["items"].toArray().size() == 2);
        CHECK_THROWS(call("frida.ps", {{"device", "emulator-5554"}, {"limit", "many"}}, ctx), "number");
        const QJsonArray procs = call("frida.ps", {{"device", "emulator-5554"}, {"apps", false}}, ctx).toObject()["items"].toArray();
        CHECK(procs.size() == 3 && procs[0].toObject()["name"].toString() == "com.example.app");
    }

    // frida.server: refused off scope; reports the build; pushes and starts what the examiner supplies
    {
        const QString before = calls();
        CHECK_THROWS(call("frida.server", {{"serial", "R58M1234567"}}, ctx), "out of scope");
        CHECK_EQ(calls(), before);
        const QJsonObject info = call("frida.server", {{"serial", "emulator-5554"}}, ctx).toObject();
        CHECK_EQ(info["server_file"].toString(), "frida-server-16.5.2-android-x86_64");
        CHECK_EQ(info["release_asset"].toString(), "frida-server-16.5.2-android-x86_64.xz");
        CHECK(info["next"].toString().contains("path="));
        CHECK(!calls().contains("push"));
        // the file is checked with the device, before adb runs at all; the case's .nebula folder is never pushed
        const QString beforePath = calls();
        write(tmp.path() + "/frida-server.xz", QByteArray::fromHex("fd377a585a000004"));
        CHECK_THROWS(call("frida.server", {{"serial", "emulator-5554"}, {"path", tmp.path() + "/frida-server.xz"}}, ctx), "xz");
        c->secretKey();
        CHECK_THROWS(call("frida.server", {{"serial", "emulator-5554"}, {"path", ".nebula/secret.key"}}, ctx), ".nebula folder");
        CHECK_THROWS(call("frida.server", {{"serial", "emulator-5554"}, {"path", otherDir + "/.nebula/secret.key"}}, ctx), ".nebula folder");
        CHECK_EQ(calls(), beforePath);
        CHECK_EQ(outcomes("frida.server").join(","), "refused,ok,error,refused,refused");
        write(tmp.path() + "/frida-server-16.5.2-android-x86_64", QByteArray("\x7f" "ELF") + QByteArray(64, '\x01'));
        const QJsonObject started = call("frida.server", {{"serial", "emulator-5554"}, {"path", tmp.path() + "/frida-server-16.5.2-android-x86_64"}}, ctx).toObject();
        CHECK(started["pushed"].toBool());
        CHECK(started["confirmed"].toBool());
        CHECK_EQ(started["started_as"].toString(), "root (adb root)");
        CHECK(!started.contains("warning"));
        CHECK(calls().contains("[\"adb\", \"-s\", \"emulator-5554\", \"shell\", \"/data/local/tmp/frida-server\", \"-D\"]"));
        CHECK(call("frida.server", {{"serial", "emulator-5554"}, {"path", tmp.path() + "/frida-server-16.5.2-android-x86_64"}}, ctx).toObject()["already_running"].toString() == "4242");
    }

    // frida.run: scope first, then the pane
    {
        const int derivedBefore = c->derived().size();
        CHECK_THROWS(call("frida.run", {{"device", "emulator-5554"}, {"package", "com.other.app"}, {"script", "enumerate-classes"}}, ctx), "out of scope");
        CHECK_THROWS(call("frida.run", {{"device", "R58M1234567"}, {"package", "com.example.app"}, {"script", "enumerate-classes"}}, ctx), "out of scope");
        CHECK_THROWS(call("frida.run", {{"device", "emulator-5554"}, {"package", "com.example.app"}, {"script", "../mitm/nebula_capture.py"}}, ctx), "not a built-in script name");
        CHECK_THROWS(call("frida.run", {{"device", "emulator-5554"}, {"package", "com.example.app"}, {"script", "trace-java"}}, ctx), "needs params.classes");
        CHECK_THROWS(call("frida.run", {{"device", "emulator-5554"}, {"package", "com.example.app"}, {"script", "enumerate-classes"}, {"mode", "inject"}}, ctx), "mode");
        // parameters are written into script.js: a credential among them is refused, and kept out of custody too
        const QString ghToken = "ghp_Z4x8Qm2Lk7Rt1Vb6Np3Hs9Wc5Jd0Fy2Ge4Ua";
        CHECK_THROWS(call("frida.run", {{"device", "emulator-5554"}, {"package", "com.example.app"}, {"script", "enumerate-classes"},
                                        {"params", QJsonObject{{"pattern", "okhttp"}, {"token", ghToken}}}}, ctx), "params.token looks like a credential");
        // the case's own .nebula folder (its secret key) is never handed to a tool, directly or through a link
        c->secretKey();
        write(dir + "/.nebula/evil.js", "console.log(1);\n");
        QDir().mkpath(dir + "/notes");
        TestEnv::link(dir + "/.nebula/secret.key", dir + "/notes/key.js");
        CHECK_THROWS(call("frida.run", {{"device", "emulator-5554"}, {"package", "com.example.app"}, {"script", ".nebula/evil.js"}}, ctx), ".nebula folder");
        CHECK_THROWS(call("frida.run", {{"device", "emulator-5554"}, {"package", "com.example.app"}, {"script", "notes/key.js"}}, ctx), ".nebula folder");
        CHECK_THROWS(call("frida.run", {{"device", "emulator-5554"}, {"package", "com.example.app"}, {"script", otherDir + "/.nebula/secret.key"}}, ctx), ".nebula folder");
        // what is not an Android package name never reaches frida's command line: refused like an app out of scope
        CHECK_THROWS(call("frida.run", {{"device", "emulator-5554"}, {"package", "--help"}, {"script", "enumerate-classes"}}, ctx), "not an Android package name");
        CHECK_THROWS(call("frida.run", {{"device", "emulator-5554"}, {"package", "com.example.app;id"}, {"script", "enumerate-classes"}}, ctx), "not an Android package name");
        CHECK(api.isEmpty());
        CHECK(c->derived().size() == derivedBefore);
        CHECK_EQ(outcomes("frida.run").join(","), "refused,refused,error,error,error,refused,refused,refused,refused,refused,refused");
        CHECK(!read(dir + "/custody.log").contains(ghToken.toUtf8()));

        // a pane that cannot open: the step never ran, so its artifact is discarded (recorded, its id not given again)
        paneFails = true;
        CHECK_THROWS(call("frida.run", {{"device", "emulator-5554"}, {"package", "com.example.app"}, {"script", "enumerate-classes"}}, ctx), "could not split");
        paneFails = false;
        CHECK(c->derived().size() == derivedBefore);
        const QString discarded = lastEntry("derived.discarded")["details"].toObject()["id"].toString();
        CHECK(discarded.startsWith("D-"));
        CHECK(!c->state().contains("frida"));
        api.clear();

        const QJsonObject r = call("frida.run", {{"device", "emulator-5554"}, {"package", "com.example.app"}, {"script", "enumerate-classes"},
                                                 {"params", QJsonObject{{"pattern", "okhttp"}}}}, ctx).toObject();
        CHECK(r["pane"].toInt() == 7);
        CHECK(r["derived"].toString() != discarded);
        CHECK(api.size() == 2 && api[0].first == "pane.split" && api[0].second["pane"].toInt() == 3);
        const QString text = sentText();
        CHECK(text.contains("-D emulator-5554 -f com.example.app -l script.js -o session.log"));
        CHECK(text.contains("cd "));
        const QString d = c->derivedDir(r["derived"].toString());
        CHECK(read(d + "/script.js").startsWith("const NEBULA_PARAMS = {\"pattern\":\"okhttp\"};\n// enumerate-classes:"));
        CHECK(QFile::exists(d + "/launch.json") && QFile::exists(d + "/README.md"));
        const QJsonObject meta = c->derivedItem(r["derived"].toString());
        CHECK_EQ(meta["status"].toString(), "open");
        CHECK_EQ(meta["tool_version"].toString(), "16.5.2");
        CHECK_EQ(meta["script"].toString(), "built-in enumerate-classes");
        CHECK(c->state()["frida"].toObject()["pane"].toInt() == 7);

        // one open session at a time
        CHECK_THROWS(call("frida.run", {{"device", "emulator-5554"}, {"package", "com.example.app"}, {"script", "observe-http"}}, ctx), "still open");

        // frida.stop: quits frida (it runs at its prompt), acquires the log as written as evidence, writes a masked copy
        // beside it and leaves the tool's file as it was (INS-3), summarizes, seals
        const QByteArray bearer = "eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiJhbGljZSJ9.c2lnbmF0dXJlLXZhbHVl";
        const QByteArray sessionLog =
            "{\"t\":\"x\",\"kind\":\"class\",\"data\":{}}\n{\"t\":\"x\",\"kind\":\"class\",\"data\":{}}\nplain line\n"
            "{\"t\":\"x\",\"kind\":\"http\",\"data\":{\"url\":\"https://example.com/me\",\"headers\":[[\"Authorization\",\"Bearer " + bearer + "\"]]}}\n"
            "{\"t\":\"x\",\"kind\":\"call\",\"data\":{\"method\":\"com.example.Auth.login(java.lang.String, java.lang.String)\",\"args\":[\"alice\",\"Hunter2Hunter2\"]}}\n";
        write(d + "/session.log", sessionLog);
        paneRuns("frida", fridaPrompt);
        api.clear();
        const QJsonObject stopped = call("frida.stop", {{"summary", "classes of okhttp, 12:00-12:05Z"}}, ctx).toObject();
        CHECK(stopped["sealed"].toBool());
        CHECK_EQ(typed().join("|"), "exit");
        CHECK(stopped["stop"].toString().contains("said in pane 7 that it ended"));
        CHECK_EQ(stopped["pane_check"].toString(), "the pane's foreground program (pane.get process)");
        CHECK(stopped["entries"].toObject()["by_kind"].toObject()["class"].toInt() == 2);
        CHECK(stopped["entries"].toObject()["by_kind"].toObject()["call"].toInt() == 1);
        CHECK(stopped["entries"].toObject()["other_lines"].toInt() == 1);
        CHECK(stopped["entries"].toObject()["masked_lines"].toInt() == 2);
        // the evidence is the log byte for byte, and so is the tool's file; the copy agents read has the credentials
        // masked, and nothing else does either
        const QString logEvidence = stopped["evidence"].toString();
        CHECK(logEvidence.startsWith("E-"));
        CHECK(read(c->evidenceFile(logEvidence)) == sessionLog);
        CHECK(read(d + "/session.log") == sessionLog);
        CHECK_EQ(c->evidenceItem(logEvidence)["sha256"].toString(), sha256Hex(sessionLog));
        CHECK_EQ(c->evidenceItem(logEvidence)["tool"].toString(), "frida");
        CHECK_EQ(stopped["log"].toString(), d + "/session.masked.log");
        const QByteArray masked = read(d + "/session.masked.log");
        CHECK(masked.contains("\"kind\":\"class\"") && masked.contains("plain line\n") && masked.contains("Auth.login("));
        for (const QByteArray &secret : {bearer, QByteArray("Hunter2Hunter2")}) {
            if (masked.contains(secret)) { std::printf("FAIL the masked log still holds %s\n", secret.constData()); ++failures; }
            if (json(stopped).toUtf8().contains(secret) || read(dir + "/custody.log").contains(secret) || read(d + "/summary.md").contains(secret))
                { std::printf("FAIL %s reached a result, the summary or custody\n", secret.constData()); ++failures; }
        }
        CHECK_EQ(c->derivedItem(r["derived"].toString())["status"].toString(), "sealed");
        CHECK_EQ(c->derivedItem(r["derived"].toString())["summary"].toString(), "classes of okhttp, 12:00-12:05Z");
        CHECK_EQ(c->derivedItem(r["derived"].toString())["evidence_out"].toString(), logEvidence);
        CHECK(QFile::exists(d + "/summary.json") && QFile::exists(d + "/summary.md"));
        CHECK(!c->state().contains("frida"));
        CHECK_THROWS(call("frida.stop", {{"session", "frida"}}, ctx), "no frida session");

        // your own script, by path; a session sealed by hand (derived.seal) no longer blocks the next one
        write(dir + "/notes/mine.js", "console.log('hi');\n");
        api.clear();
        const QJsonObject own = call("frida.run", {{"device", "local"}, {"package", "com.example.app"}, {"script", "notes/mine.js"}, {"mode", "attach"}}, ctx).toObject();
        CHECK(sentText().contains("-D local -N com.example.app"));
        CHECK(c->derivedItem(own["derived"].toString())["script"].toString().startsWith("file "));
        call("derived.seal", {{"id", own["derived"]}}, ctx);
        const QJsonObject http = call("frida.run", {{"device", "emulator-5554"}, {"package", "com.example.app"}, {"script", "observe-http"},
                                                    {"params", "{\"values\": false}"}}, ctx).toObject();
        CHECK(http["pane"].toInt() == 7);
        CHECK_THROWS(call("frida.run", {{"device", "emulator-5554"}, {"package", "com.example.app"}, {"script", "observe-http"}, {"params", "[1]"}}, ctx), "JSON object");

        // frida that has already quit (it failed to spawn): nothing is typed into the shell it left, which would end the
        // shell and close the pane (INS-9); the session ends as a failure that keeps what the pane said
        paneRuns("sh", "$ frida -D emulator-5554 -f com.example.app -l script.js -o session.log\n"
                       "Failed to spawn: unable to find application with identifier 'com.example.app'\n$ ");
        api.clear();
        const QJsonObject never = call("frida.stop", {}, ctx).toObject();
        CHECK(typed().isEmpty());
        CHECK(never["not_sent"].toString().contains("nothing was typed into pane 7"));
        CHECK(never["failed"].toBool() && !never["sealed"].toBool());
        CHECK(never["reason"].toString().contains("wrote no session.log"));
        CHECK(never["reason"].toString().contains("pane.txt") && !never["reason"].toString().contains("Pane 7 shows"));
        CHECK(read(c->derivedDir(http["derived"].toString()) + "/pane.txt").contains("Failed to spawn"));
        CHECK_EQ(c->derivedItem(http["derived"].toString())["status"].toString(), "failed");
        CHECK(!c->state().contains("frida"));
        CHECK(c->latestDerived("frida", QString())["id"].toString() != http["derived"].toString());

        // frida that does not quit when told: nothing is acquired, the session stays open, and the next stop works once
        // it has quit (INS-3)
        {
            const QJsonObject stubborn = call("frida.run", {{"device", "emulator-5554"}, {"package", "com.example.app"}, {"script", "enumerate-classes"}}, ctx).toObject();
            const QString sd = c->derivedDir(stubborn["derived"].toString());
            write(sd + "/session.log", "{\"t\":\"s\",\"kind\":\"class\",\"data\":{}}\n");
            paneRuns("frida", fridaPrompt);
            toolIgnoresQuit = true;
            const int evidenceBefore = c->evidence().size();
            api.clear();
            CHECK_THROWS(call("frida.stop", {{"wait", 1}}, ctx), "still runs in pane 7");
            CHECK_EQ(typed().join("|"), "exit");
            CHECK(c->evidence().size() == evidenceBefore);
            CHECK_EQ(c->derivedItem(stubborn["derived"].toString())["status"].toString(), "open");
            CHECK(c->state().contains("frida") && !QFile::exists(sd + "/session.masked.log"));
            // stopped=true does not override a frida that is plainly still there
            CHECK_THROWS(call("frida.stop", {{"wait", 0}, {"stopped", true}}, ctx), "still runs");
            // the window cannot be asked: nothing is typed, nothing acquired, until the caller says it has seen frida quit
            windowDown = true;
            api.clear();
            CHECK_THROWS(call("frida.stop", {}, ctx), "stopped=true");
            CHECK(typed().isEmpty());
            CHECK(c->evidence().size() == evidenceBefore);
            const QJsonObject confirmed = call("frida.stop", {{"stopped", true}}, ctx).toObject();
            windowDown = false;
            toolIgnoresQuit = false;
            CHECK(confirmed["sealed"].toBool());
            CHECK(confirmed["stop"].toString().contains("stopped=true"));
            CHECK(c->evidence().size() == evidenceBefore + 1);
        }

        // nothing in the pane says frida runs there: nothing is typed, the session stays open; a closed pane took frida
        // with it, and the session ends
        {
            const QJsonObject quiet = call("frida.run", {{"device", "emulator-5554"}, {"package", "com.example.app"}, {"script", "enumerate-classes"}}, ctx).toObject();
            write(c->derivedDir(quiet["derived"].toString()) + "/session.log", "{\"t\":\"q\",\"kind\":\"class\",\"data\":{}}\n");
            paneRuns("", "some output\n");
            api.clear();
            CHECK_THROWS(call("frida.stop", {}, ctx), "cannot tell whether frida still runs in pane 7");
            CHECK(typed().isEmpty());
            closedPanes.insert(7);
            const QJsonObject closed = call("frida.stop", {}, ctx).toObject();
            closedPanes.remove(7);
            CHECK(closed["sealed"].toBool() && closed["stop"].toString().contains("pane 7 is closed"));
        }

        // `exit` goes only to a pane whose foreground program the window reports as frida (INS-9): an interpreter there,
        // even with frida's prompt on the screen, gets nothing; a window that does not report the program falls back to
        // the pane's label and text, and the result says so
        {
            const QJsonObject py = call("frida.run", {{"device", "emulator-5554"}, {"package", "com.example.app"}, {"script", "enumerate-classes"}}, ctx).toObject();
            write(c->derivedDir(py["derived"].toString()) + "/session.log", "{\"t\":\"p\",\"kind\":\"class\",\"data\":{}}\n");
            paneRuns("python3", fridaPrompt);
            api.clear();
            CHECK_THROWS(call("frida.stop", {{"wait", 1}}, ctx), "may or may not be frida");
            CHECK(typed().isEmpty());
            CHECK_EQ(c->derivedItem(py["derived"].toString())["status"].toString(), "open");
            windowReportsProcess = false;
            const QJsonObject fallback = call("frida.stop", {{"wait", 1}}, ctx).toObject();
            windowReportsProcess = true;
            CHECK_EQ(typed().join("|"), "exit");
            CHECK(fallback["sealed"].toBool());
            CHECK(fallback["pane_check"].toString().contains("does not report a pane's foreground program"));
        }

        // one session of a kind, also when two starts arrive at once (INS-8): the second, arriving while the first opens
        // its pane, is refused, and a stop at that moment waits for the start
        {
            bool refusedMeanwhile = false;
            whileSplitting = [&] {
                Ctx other = ctx;
                try {
                    call("frida.run", {{"device", "emulator-5554"}, {"package", "com.example.app"}, {"script", "enumerate-classes"}}, other);
                } catch (const Error &e) {
                    refusedMeanwhile = e.message().contains("still open") && e.message().contains("still starting");
                }
                CHECK_THROWS(call("frida.stop", {}, other), "still starting");
            };
            const QJsonObject first = call("frida.run", {{"device", "emulator-5554"}, {"package", "com.example.app"}, {"script", "enumerate-classes"}}, ctx).toObject();
            CHECK(refusedMeanwhile);
            CHECK(c->state()["frida"].toObject()["pane"].toInt() == 7 && !c->state()["frida"].toObject().contains("starting"));
            int open = 0;
            for (const QJsonValue &v : c->derived())
                if (v.toObject()["kind"].toString() == "frida" && v.toObject()["status"].toString() == "open") ++open;
            CHECK(open == 1);
            // a start that claimed the session and then died without opening its pane: after a while its claim is let go
            QJsonObject claim = c->state()["frida"].toObject();
            claim.remove("pane");
            claim["starting"] = true;
            claim["started"] = "2026-01-01T00:00:00.000Z";
            c->setState("frida", claim);
            const QJsonObject lost = call("frida.stop", {}, ctx).toObject();
            CHECK(lost["failed"].toBool() && lost["reason"].toString().contains("never opened its pane"));
            CHECK_EQ(c->derivedItem(first["derived"].toString())["status"].toString(), "failed");
            CHECK(!c->state().contains("frida"));
        }

        // a log that is a link elsewhere is not the session's log: not acquired, not followed
        write(tmp.path() + "/elsewhere.txt", "{\"kind\":\"call\",\"data\":{\"args\":[\"ELSEWHERE\"]}}\n");
        const QJsonObject linked = call("frida.run", {{"device", "emulator-5554"}, {"package", "com.example.app"}, {"script", "enumerate-classes"}}, ctx).toObject();
        TestEnv::link(tmp.path() + "/elsewhere.txt", c->derivedDir(linked["derived"].toString()) + "/session.log");
        const int evidenceBefore = c->evidence().size();
        paneRuns("frida", fridaPrompt);
        const QJsonObject refusedLog = call("frida.stop", {}, ctx).toObject();
        CHECK(refusedLog["failed"].toBool() && refusedLog["reason"].toString().contains("symbolic link"));
        CHECK(c->evidence().size() == evidenceBefore);
        CHECK(read(tmp.path() + "/elsewhere.txt").contains("ELSEWHERE"));

        // a link where nebula is about to write its summary: refused before anything is acquired, so once the link is
        // gone the same stop works, and the log becomes evidence once
        const QJsonObject held = call("frida.run", {{"device", "emulator-5554"}, {"package", "com.example.app"}, {"script", "enumerate-classes"}}, ctx).toObject();
        const QString hd = c->derivedDir(held["derived"].toString());
        write(hd + "/session.log", "{\"t\":\"held\",\"kind\":\"class\",\"data\":{}}\n");
        write(tmp.path() + "/summary-target.json", "UNTOUCHED");
        TestEnv::link(tmp.path() + "/summary-target.json", hd + "/summary.json");
        const int evidenceHeld = c->evidence().size();
        paneRuns("frida", fridaPrompt);
        CHECK_THROWS(call("frida.stop", {}, ctx), "symbolic link");
        CHECK_EQ(outcomes("frida.stop").last(), "refused");
        CHECK(c->evidence().size() == evidenceHeld);
        CHECK(read(tmp.path() + "/summary-target.json") == "UNTOUCHED");
        CHECK(c->state().contains("frida"));
        TestEnv::unlink(hd + "/summary.json");
        const QJsonObject released = call("frida.stop", {}, ctx).toObject();
        CHECK(released["sealed"].toBool());
        CHECK(c->evidence().size() == evidenceHeld + 1);
        CHECK(!c->state().contains("frida"));
    }

    // frida.trace
    {
        api.clear();
        CHECK_THROWS(call("frida.trace", {{"device", "emulator-5554"}, {"package", "com.example.app"}}, ctx), "nothing to trace");
        CHECK_THROWS(call("frida.trace", {{"device", "emulator-5554"}, {"package", "com.example.app"}, {"java", QJsonArray{"login"}}}, ctx), "class!method");
        CHECK_THROWS(call("frida.trace", {{"device", "emulator-5554"}, {"package", "com.evil.app"}, {"java", QJsonArray{"a!b"}}}, ctx), "out of scope");
        CHECK(api.isEmpty());
        const QJsonObject t = call("frida.trace", {{"device", "emulator-5554"}, {"package", "com.example.labs.beta"}, {"java", QJsonArray{"com.example.*!*login*"}},
                                                   {"native", "SSL_read,SSL_write"}, {"modules", QJsonArray{"libssl.so"}}}, ctx).toObject();
        const QString text = sentText();
        CHECK(text.contains("-j 'com.example.*!*login*'"));
        CHECK(text.contains("-i 'libssl.so!SSL_read' -i 'libssl.so!SSL_write'") || text.contains("-i libssl.so!SSL_read -i libssl.so!SSL_write"));
        CHECK(text.contains("-o trace.log"));
        const QString td = c->derivedDir(t["derived"].toString());
        CHECK(text.contains("cd " + td));
        CHECK_EQ(c->derivedItem(t["derived"].toString())["kind"].toString(), "frida-trace");
        CHECK(read(td + "/README.md").contains("frida.stop acquires it as"));
        CHECK(t["finish"].toString().contains("frida.stop session=frida-trace"));
        // frida-trace writes text: the evidence and the tool's file keep it, the copy agents read has the credential masked
        // (INS-4), here in the form frida-trace prints and in the plain form of its -o file
        const QByteArray traceLog = "           /* TID 0x1a2b */\n  1203 ms  Auth.login(\"alice\", \"hunter2pass\")\n  1210 ms  SSL_write()\n"
                                    "Session.getAccessToken()\n<= \"tok-9f8e7d6c5b4a3f2e1d0c\"\n";
        write(td + "/trace.log", traceLog);
        // the app left the scope while it was traced: the stop says so, and so does the evidence (INS-5)
        c->patchScope({{"remove_packages", "com.example.labs.*"}}, "lead");
        paneRuns("frida-trace", "Instrumenting...\nStarted tracing 3 functions. Web UI available at http://localhost:1234/\n");
        api.clear();
        const QJsonObject ts = call("frida.stop", {{"session", "frida-trace"}}, ctx).toObject();
        CHECK_EQ(typed().join("|"), "[\"Ctrl+C\"]");
        CHECK(ts["sealed"].toBool());
        CHECK(read(c->evidenceFile(ts["evidence"].toString())) == traceLog);
        CHECK(read(td + "/trace.log") == traceLog);
        const QByteArray traceMasked = read(td + "/trace.masked.log");
        CHECK(!traceMasked.contains("hunter2pass") && !traceMasked.contains("tok-9f8e7d6c5b4a3f2e1d0c") && traceMasked.contains("SSL_write()"));
        CHECK(ts["entries"].toObject()["other_lines"].toInt() == 5);
        CHECK_EQ(json(ts["scope"].toObject()["no_longer_in_scope"]), "[\"app com.example.labs.beta\"]");
        CHECK(c->evidenceItem(ts["evidence"].toString())["description"].toString().contains("no longer in the case's scope at the stop: app com.example.labs.beta"));
        CHECK(!c->state().contains("frida-trace"));
    }

    // proxy.start: what this machine lacks is said first, then the scope; never an empty allow list, and a refusal
    // never says how to widen the scope (G1)
    int port = 0;
    {
        QTcpServer probe;
        probe.listen(QHostAddress::LocalHost, 0);
        port = probe.serverPort();
    }
    // capture.json as the addon keeps it while mitmdump runs (a report every 2 s), and its last report as mitmdump stops
    const auto writeCapture = [&](const QString &d, const QJsonObject &extra) {
        QJsonObject cap{{"addon", "nebula_capture"}, {"addon_version", "2"}, {"pid", 4242}, {"mode", "scope"}, {"started", "2026-12-17T12:00:00.000Z"},
                        {"heartbeat", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)}, {"heartbeat_every", 2.0}, {"flows", 0}};
        for (auto it = extra.begin(); it != extra.end(); ++it) cap[it.key()] = it.value();
        write(d + "/capture.json", QJsonDocument(cap).toJson(QJsonDocument::Compact) + "\n");
    };
    QString capturing;   // the capture whose addon reports that mitmdump stopped when it is told to quit
    onQuit = [&] {
        if (capturing.isEmpty() || !QFile::exists(capturing + "/capture.json")) return;
        QJsonObject cap = QJsonDocument::fromJson(read(capturing + "/capture.json")).object();
        cap["stopped"] = "2026-12-17T12:10:00.000Z";
        write(capturing + "/capture.json", QJsonDocument(cap).toJson(QJsonDocument::Compact) + "\n");
    };
    const QString mitmdumpRuns = "[12:00:00.000] Loading script nebula_capture.py\n[12:00:00.100] HTTP(S) proxy listening at *:8080.\n";
    QString captureDir;
    {
        api.clear();
        QFile::rename(bin + "/mitmdump", bin + "/mitmdump.off");
        CHECK_THROWS(call("proxy.start", {{"hosts", QJsonArray{"evil.com"}}}, ctx), "mitmdump");
        QFile::rename(bin + "/mitmdump.off", bin + "/mitmdump");
        CHECK_THROWS(call("proxy.start", {{"hosts", QJsonArray{"example.com", "evil.com"}}}, ctx), "out of scope");
        try {
            call("proxy.start", {{"hosts", QJsonArray{"10.0.0.0/24"}}}, ctx);
            std::printf("FAIL proxy.start with only a CIDR range did not throw\n");
            ++failures;
        } catch (const Error &e) {
            CHECK(dynamic_cast<const Refused *>(&e));
            CHECK(e.message().contains("nothing to intercept") && e.message().contains("mode=observe") && e.message().contains("lead"));
            CHECK(!e.message().contains("add_hosts") && !e.message().contains("case.scope"));
        }
        // a host that tools could read two ways is not a host at all
        CHECK_THROWS(call("proxy.start", {{"hosts", QJsonArray{"user@example.com"}}}, ctx), "every tool reads the same way");
        CHECK_THROWS(call("proxy.start", {{"mode", "observe"}, {"hosts", QJsonArray{"example.com"}}}, ctx), "observe mode intercepts no host");
        CHECK_THROWS(call("proxy.start", {{"mode", "everything"}}, ctx), "mode is scope");
        CHECK(api.isEmpty());
        CHECK_EQ(outcomes("proxy.start").join(","), "error,refused,refused,refused,error,error");
        const QJsonObject r = call("proxy.start", {{"port", port}}, ctx).toObject();
        CHECK_EQ(r["proxy"].toString(), "http://127.0.0.1:" + QString::number(port));
        CHECK_EQ(r["mode"].toString(), "scope");
        CHECK_EQ(json(r["intercepted"]), "[\"example.com\",\"*.api.example.com\"]");
        CHECK_EQ(json(r["not_intercepted"]), "[\"10.0.0.0/24\"]");
        const QString text = sentText();
        CHECK(text.contains("--allow-hosts '^example\\.com(:\\d+)?$|^(?:[^.]+\\.)+api\\.example\\.com(:\\d+)?$'"));
        // in scope mode mitmproxy reaches the server before the client's TLS, so the addon judges its certificate
        CHECK(text.contains("--set connection_strategy=eager"));
        CHECK(text.contains("--set 'dumper_filter=~marked' -s nebula_capture.py --set nebula_config=nebula-capture.json"));
        // mitmproxy itself writes nothing: what is kept is what the addon decided to keep (INS-1)
        CHECK(!text.contains(" -w ") && !text.contains("hardump") && !text.contains("save_stream_filter") && !r.contains("har_dump"));
        CHECK(text.contains("--listen-host 127.0.0.1 -p " + QString::number(port)));
        captureDir = c->derivedDir(r["derived"].toString());
        CHECK(read(captureDir + "/nebula_capture.py") == read(":/nebula/forensics/mitm/nebula_capture.py"));
        CHECK_EQ(c->derivedItem(r["derived"].toString())["addon_sha256"].toString(), sha256Hex(read(":/nebula/forensics/mitm/nebula_capture.py")));
        // the addon is told the hosts as checked, and where to read the scope again while it runs (INS-5)
        const QJsonObject conf = QJsonDocument::fromJson(read(captureDir + "/nebula-capture.json")).object();
        CHECK_EQ(conf["mode"].toString(), "scope");
        CHECK_EQ(json(conf["hosts"]), "[\"example.com\",\"*.api.example.com\"]");
        CHECK(QFile::exists(conf["scope_file"].toString()) && conf["scope_file"].toString().endsWith("scope.json"));
        CHECK(QFile::exists(conf["case_file"].toString()));
        CHECK(c->state()["proxy"].toObject()["port"].toInt() == port);
        CHECK_THROWS(call("proxy.start", {{"port", port + 1}}, ctx), "already recording");
        paneRuns("mitmdump", mitmdumpRuns);
        capturing = captureDir;
    }

    // proxy.status, as flows arrive: what is recorded, what is not (INS-6), flows that named another host (INS-2)
    {
        const QJsonObject before = call("proxy.status", {}, ctx).toObject();
        CHECK(before["flows"].toInt() == 0);
        CHECK(before["addon"].toObject()["note"].toString().contains("no capture.json yet"));
        CHECK(!before["addon"].toObject()["running"].toBool());
        writeCapture(captureDir, {{"flows", 3}});
        write(captureDir + "/flows.jsonl",
              "{\"id\":\"a\",\"time\":\"2026-12-17T12:00:00Z\",\"method\":\"GET\",\"url\":\"https://example.com/login?token=s3cr3t\",\"host\":\"example.com\","
              "\"destination\":\"example.com:443\",\"request\":{\"headers\":[[\"Authorization\",\"Bearer hdrTok7c1e9a2b\"],[\"Cookie\",\"sid=hdrCk4f8d2e6a\"]]},"
              "\"response\":{\"status\":200,\"headers\":[[\"Set-Cookie\",\"sid=hdrSet9b3c5d7e; Path=/\"]]}}\n"
              "{\"id\":\"b\",\"time\":\"2026-12-17T12:00:01Z\",\"method\":\"POST\",\"url\":\"https://bob:pw4711x@v2.api.example.com/api/v1/users\",\"host\":\"v2.api.example.com\",\"response\":{\"status\":201}}\n"
              "{\"id\":\"c\",\"time\":\"2026-12-17T12:00:02Z\",\"method\":\"GET\",\"url\":\"https://example.com/admin\",\"host\":\"example.com\","
              "\"destination\":\"example.com:443\",\"host_header\":\"admin.internal\",\"mismatch\":[\"host_header\"],\"request\":{\"headers\":[[\"Host\",\"admin.internal\"]]},"
              "\"response\":{\"status\":404}}\n");
        write(captureDir + "/unrecorded.jsonl",
              "{\"time\":\"2026-12-17T12:00:03.000Z\",\"conn\":\"k1\",\"kind\":\"connect\",\"destination\":\"tracker.example.net:443\",\"connect_target\":\"tracker.example.net:443\","
              "\"reason\":\"not one of the capture's hosts\",\"action\":\"passed through, not decrypted\"}\n"
              "{\"time\":\"2026-12-17T12:00:04.000Z\",\"conn\":\"k2\",\"kind\":\"tls\",\"destination\":\"203.0.113.9:443\",\"sni\":\"example.com\","
              "\"reason\":\"the destination is not one of the capture's hosts\",\"action\":\"passed through, not decrypted\"}\n"
              "{\"time\":\"2026-12-17T12:00:05.000Z\",\"conn\":\"k3\",\"kind\":\"connect\",\"destination\":\"tracker.example.net:443\",\"connect_target\":\"tracker.example.net:443\","
              "\"reason\":\"not one of the capture's hosts\",\"action\":\"passed through, not decrypted\"}\n");
        const QJsonObject st = call("proxy.status", {}, ctx).toObject();
        CHECK(st["recording"].toBool());
        CHECK_EQ(st["mode"].toString(), "scope");
        CHECK(st["flows"].toInt() == 3);
        CHECK(st["hosts"].toArray().size() == 2);
        CHECK(st["addon"].toObject()["running"].toBool());
        // query strings and user info stay out of what agents see
        CHECK(!json(st).contains("s3cr3t") && !json(st).contains("pw4711x"));
        for (const char *h : {"hdrTok7c1e9a2b", "hdrCk4f8d2e6a", "hdrSet9b3c5d7e"})
            if (json(st).contains(h)) { std::printf("FAIL proxy.status shows the header value %s\n", h); ++failures; }
        CHECK_EQ(st["recent"].toArray()[0].toObject()["url"].toString(), "https://example.com/login");
        CHECK_EQ(st["recent"].toArray()[1].toObject()["url"].toString(), "https://v2.api.example.com/api/v1/users");
        CHECK(st["mismatches"].toInt() == 1);
        CHECK_EQ(st["mismatched"].toArray()[0].toObject()["host_header"].toString(), "admin.internal");
        CHECK_EQ(st["mismatched"].toArray()[0].toObject()["destination"].toString(), "example.com:443");
        CHECK(st["not_recorded_total"].toInt() == 3);
        const QJsonArray skipped = st["not_recorded"].toArray();
        CHECK(skipped.size() == 2);
        CHECK_EQ(skipped[0].toObject()["destination"].toString(), "tracker.example.net:443");
        CHECK(skipped[0].toObject()["count"].toInt() == 2);
        CHECK_EQ(json(skipped[1].toObject()["names"]), "[\"example.com\"]");
        CHECK(!st.contains("scope"));
        CHECK_THROWS(call("proxy.status", {{"recent", "many"}}, ctx), "number");
    }

    // proxy.browser: url in scope, through the proxy, a clean profile trusting the proxy's CA key
    {
        api.clear();
        CHECK_THROWS(call("proxy.browser", {{"url", "https://example.com.evil.net/"}}, ctx), "out of scope");
        // a URL that carries a credential would be typed into the shell and kept in history; other schemes and user info are refused
        const QString pwToken = "Tk7mQ2vX9pL4sR8w";
        CHECK_THROWS(call("proxy.browser", {{"url", "https://example.com/cb?access_token=" + pwToken}}, ctx), "carries a credential");
        CHECK_THROWS(call("proxy.browser", {{"url", "https://example.com/reset/ghp_Z4x8Qm2Lk7Rt1Vb6Np3Hs9Wc5Jd0Fy2Ge4Ua"}}, ctx), "carries a credential");
        CHECK_THROWS(call("proxy.browser", {{"url", "https://admin:" + pwToken + "@example.com/"}}, ctx), "out of scope");
        CHECK_THROWS(call("proxy.browser", {{"url", "javascript:alert(1)"}}, ctx), "not an http");
        CHECK_THROWS(call("proxy.browser", {{"url", "file:///etc/passwd"}}, ctx), "not an http");
        // lab run 3: the page it opens is a request like web.acquire's, so a lead (an address no record shows the client
        // requesting or linking) is refused until a scope rule allows leads; a host's root is not a lead
        CHECK_THROWS(call("proxy.browser", {{"url", "https://example.com/login?next=%2Fhome"}}, ctx), "is a lead");
        CHECK(api.isEmpty());
        CHECK_EQ(outcomes("proxy.browser").join(","), "refused,refused,refused,refused,refused,refused,refused");
        CHECK(!read(dir + "/custody.log").contains(pwToken.toUtf8()) && !read(dir + "/custody.log").contains("ghp_Z4x8Qm2Lk7Rt1Vb6Np3Hs9Wc5Jd0Fy2Ge4Ua"));
        CHECK(Fx::Web::observedBasis(*c, QUrl("https://example.com/")) == "the root of an in-scope host");
        c->patchScope({{"add_rules", "Leads may be requested: the login page, for the browser session"}}, "examiner");
        // the URL opened is the one checked: lowercase host, no fragment
        const QJsonObject b = call("proxy.browser", {{"url", "https://EXAMPLE.com/login?next=%2Fhome#section"}}, ctx).toObject();
        const QString text = sentText();
        CHECK(text.contains("--proxy-server=http://127.0.0.1:" + QString::number(port)));
        CHECK(text.contains("--user-data-dir=" + c->derivedDir(b["derived"].toString()) + "/profile"));
        CHECK(text.contains("--ignore-certificate-errors-spki-list=lHd1c2XMwERDVqyTwOKbmep8m1q9COkrAZxrojr0rmU="));
        CHECK(text.contains("'https://example.com/login?next=%2Fhome'"));
        CHECK(!text.contains("EXAMPLE") && !text.contains("#section"));
        // the record keeps the address; query values are masked there like everywhere in the record
        CHECK(c->derivedItem(b["derived"].toString())["url"].toString().startsWith("https://example.com/login?next="));
        CHECK(!c->derivedItem(b["derived"].toString())["url"].toString().contains("%2Fhome"));
        CHECK_EQ(c->derivedItem(b["derived"].toString())["kind"].toString(), "browser-profile");
        CHECK(c->state()["browser"].toObject()["pane"].toInt() == 7);
        paneRuns("mitmdump", mitmdumpRuns);
    }

    // proxy.stop: Ctrl+C, then only once the addon has said that mitmdump stopped (INS-3) is the HAR nebula builds from
    // flows.jsonl acquired as evidence, with where each request went and the names it gave (INS-2)
    {
        api.clear();
        const QJsonObject r = call("proxy.stop", {{"wait", 5}}, ctx).toObject();
        CHECK_EQ(typed().join("|"), "[\"Ctrl+C\"]");
        CHECK(r["sealed"].toBool());
        CHECK(r["stop"].toString().contains("mitmdump stopped at 2026-12-17T12:10:00.000Z"));
        CHECK_EQ(r["har"].toString(), "built by nebula from flows.jsonl");
        const QJsonObject ev = c->evidenceItem(r["evidence"].toString());
        CHECK_EQ(ev["method"].toString(), "proxy capture (mitmproxy)");
        CHECK_EQ(ev["tool"].toString(), "mitmdump");
        CHECK_EQ(ev["sha256"].toString(), sha256Hex(read(c->evidenceFile(r["evidence"].toString()))));
        const QJsonArray entries = QJsonDocument::fromJson(read(c->evidenceFile(r["evidence"].toString()))).object()["log"].toObject()["entries"].toArray();
        CHECK(entries.size() == 3);
        CHECK_EQ(entries[2].toObject()["_nebula"].toObject()["host_header"].toString(), "admin.internal");
        CHECK_EQ(entries[2].toObject()["_nebula"].toObject()["destination"].toString(), "example.com:443");
        CHECK(r.contains("routes") || r.contains("routes_error"));
        CHECK(r["browser"].toString().contains("derived.seal"));
        CHECK(r["flows"].toInt() == 3);
        CHECK(r["mismatches"].toInt() == 1);
        CHECK(r["not_recorded_total"].toInt() == 3);
        CHECK_EQ(r["not_recorded"].toArray()[0].toObject()["destination"].toString(), "tracker.example.net:443");
        const QByteArray md = read(captureDir + "/summary.md");
        CHECK(md.contains("## Not recorded") && md.contains("203.0.113.9:443") && md.contains("1 with a Host header or SNI naming another host"));
        CHECK(QJsonDocument::fromJson(read(captureDir + "/summary.json")).object()["not_recorded_total"].toInt() == 3);
        CHECK_EQ(c->derivedItem(QFileInfo(captureDir).fileName().left(6))["status"].toString(), "sealed");
        CHECK(c->derivedItem(QFileInfo(captureDir).fileName().left(6))["summary"].toString().contains("3 connections not recorded"));
        for (const char *h : {"hdrTok7c1e9a2b", "hdrCk4f8d2e6a", "hdrSet9b3c5d7e", "s3cr3t", "pw4711x"})
            if (json(r).contains(h) || read(captureDir + "/summary.json").contains(h) || read(captureDir + "/summary.md").contains(h) || read(dir + "/custody.log").contains(h))
                { std::printf("FAIL %s from the capture reached proxy.stop's result, its summary or custody\n", h); ++failures; }
        CHECK(!c->state().contains("proxy"));
        CHECK_THROWS(call("proxy.stop", {}, ctx), "no proxy is recording");
        CHECK(!call("proxy.status", {}, ctx).toObject()["recording"].toBool());
    }

    // a host leaves the scope while it is captured: the addon stops recording it, and status, stop, the summary and the
    // evidence say so (INS-5)
    {
        // mitmproxy and the addon are told the host as the scope check read it
        api.clear();
        const QJsonObject r = call("proxy.start", {{"port", port}, {"hosts", QJsonArray{"EXAMPLE.com", "example.com"}}}, ctx).toObject();
        CHECK_EQ(json(r["intercepted"]), "[\"example.com\"]");
        CHECK(sentText().contains("--allow-hosts '^example\\.com(:\\d+)?$'"));
        const QString d = c->derivedDir(r["derived"].toString());
        capturing = d;
        paneRuns("mitmdump", mitmdumpRuns);
        const QByteArray body = "{\"ok\":true}";
        write(d + "/bodies/" + sha256Hex(body), body);
        write(d + "/flows.jsonl", "{\"id\":\"z\",\"event\":\"response\",\"time\":\"2026-12-17T13:00:00.000Z\",\"duration_ms\":5,\"method\":\"GET\",\"url\":\"https://example.com/api/me\","
                                  "\"host\":\"example.com\",\"destination\":\"example.com:443\",\"http_version\":\"HTTP/1.1\",\"request\":{\"headers\":[[\"Host\",\"example.com\"],"
                                  "[\"Authorization\",\"Bearer harTok2d4f6a8c\"]],\"size\":0},"
                                  "\"response\":{\"status\":200,\"reason\":\"OK\",\"headers\":[[\"Set-Cookie\",\"sid=harCk1e3g5i7k\"]],\"content_type\":\"application/json\",\"size\":11,\"sha256\":\"" +
                                      sha256Hex(body).toUtf8() + "\"}}\n");
        writeCapture(d, {{"flows", 1}, {"scope_events", QJsonArray{QJsonObject{{"event", "hosts_left_scope"}, {"hosts", QJsonArray{"example.com"}}, {"time", "2026-12-17T13:01:00.000Z"}}}}});
        c->patchScope({{"remove_hosts", "example.com"}}, "lead");
        const QJsonObject st = call("proxy.status", {}, ctx).toObject();
        CHECK_EQ(json(st["scope"].toObject()["no_longer_in_scope"]), "[\"example.com\"]");
        CHECK(st["next"].toString().contains("proxy.stop now"));
        CHECK(json(st["addon"].toObject()["scope_events"]).contains("hosts_left_scope"));
        const QJsonObject s = call("proxy.stop", {{"wait", 5}}, ctx).toObject();
        CHECK_EQ(s["har"].toString(), "built by nebula from flows.jsonl");
        CHECK_EQ(json(s["scope"].toObject()["no_longer_in_scope"]), "[\"example.com\"]");
        CHECK(json(s["scope_events"]).contains("hosts_left_scope"));
        const QString description = c->evidenceItem(s["evidence"].toString())["description"].toString();
        CHECK(description.contains("example.com left the scope at 2026-12-17T13:01:00.000Z"));
        CHECK(description.contains("no longer in the case's scope at the stop: example.com"));
        CHECK(description.contains("built by nebula"));
        CHECK(read(d + "/summary.md").contains("## While it ran") && read(d + "/summary.md").contains("## Scope at the stop"));
        const QJsonObject har = QJsonDocument::fromJson(read(c->evidenceFile(s["evidence"].toString()))).object();
        const QJsonArray entries = har["log"].toObject()["entries"].toArray();
        CHECK(entries.size() == 1);
        CHECK_EQ(entries[0].toObject()["response"].toObject()["content"].toObject()["text"].toString(), "{\"ok\":true}");
        // the HAR is the acquisition as it was, credentials included; what agents are given of it is not
        CHECK(read(c->evidenceFile(s["evidence"].toString())).contains("harTok2d4f6a8c"));
        for (const char *h : {"harTok2d4f6a8c", "harCk1e3g5i7k"})
            if (json(s).contains(h) || read(d + "/summary.json").contains(h) || read(d + "/summary.md").contains(h) || read(dir + "/custody.log").contains(h))
                { std::printf("FAIL %s from the capture reached proxy.stop's result, its summary or custody\n", h); ++failures; }
        c->patchScope({{"add_hosts", "example.com"}}, "lead");
    }

    // observe mode (P08): nothing forwarded; the hosts the client tried to reach are the evidence
    {
        api.clear();
        const QJsonObject r = call("proxy.start", {{"port", port}, {"mode", "observe"}}, ctx).toObject();
        CHECK_EQ(r["mode"].toString(), "observe");
        CHECK(r["intercepted"].toArray().isEmpty() && !r.contains("allow_hosts"));
        const QString text = sentText();
        CHECK(text.contains("--set connection_strategy=lazy") && !text.contains("--allow-hosts"));
        const QString d = c->derivedDir(r["derived"].toString());
        capturing = d;
        CHECK_EQ(QJsonDocument::fromJson(read(d + "/nebula-capture.json")).object()["mode"].toString(), "observe");
        paneRuns("mitmdump", mitmdumpRuns);
        CHECK_THROWS(call("proxy.browser", {}, ctx), "observe mode");
        const QByteArray tried =
            "{\"time\":\"2026-12-17T14:00:00.000Z\",\"conn\":\"o1\",\"kind\":\"connect\",\"destination\":\"cdn.example.org:443\",\"connect_target\":\"cdn.example.org:443\","
            "\"reason\":\"observe mode\",\"action\":\"not forwarded\"}\n"
            "{\"time\":\"2026-12-17T14:00:01.000Z\",\"conn\":\"o2\",\"kind\":\"http\",\"destination\":\"203.0.113.7:80\",\"host_header\":\"api.example.org\",\"method\":\"GET\","
            "\"reason\":\"observe mode\",\"action\":\"not forwarded\"}\n";
        write(d + "/unrecorded.jsonl", tried);
        writeCapture(d, {{"mode", "observe"}});
        const QJsonObject st = call("proxy.status", {}, ctx).toObject();
        CHECK_EQ(st["mode"].toString(), "observe");
        CHECK(st["not_recorded_total"].toInt() == 2);
        const QJsonObject s = call("proxy.stop", {{"wait", 5}}, ctx).toObject();
        CHECK(s["sealed"].toBool() && !s.contains("har") && !s.contains("routes"));
        CHECK(read(c->evidenceFile(s["evidence"].toString())) == tried);
        CHECK_EQ(c->evidenceItem(s["evidence"].toString())["method"].toString(), "proxy observation (mitmproxy, observe mode)");
        CHECK(read(d + "/summary.md").contains("## Hosts the client tried to reach") && read(d + "/summary.md").contains("api.example.org"));
        CHECK(c->derivedItem(r["derived"].toString())["summary"].toString().contains("2 connection attempts to 2 destinations"));
    }

    // a mitmdump whose end is not confirmed: nothing is acquired and the capture stays open (INS-3)
    {
        const QJsonObject r = call("proxy.start", {{"port", port}}, ctx).toObject();
        const QString d = c->derivedDir(r["derived"].toString());
        capturing = d;
        writeCapture(d, {});
        paneRuns("mitmdump", mitmdumpRuns);
        toolIgnoresQuit = true;
        const int evidenceBefore = c->evidence().size();
        api.clear();
        CHECK_THROWS(call("proxy.stop", {{"wait", 1}}, ctx), "its addon still reports in");
        CHECK_EQ(typed().join("|"), "[\"Ctrl+C\"]");
        CHECK(c->evidence().size() == evidenceBefore && c->state().contains("proxy"));
        CHECK_EQ(c->derivedItem(r["derived"].toString())["status"].toString(), "open");
        // its addon went quiet (no "stopped": killed?), but mitmdump is still what the pane runs: not ended
        writeCapture(d, {{"heartbeat", "2026-12-17T12:00:00.000Z"}});
        CHECK_THROWS(call("proxy.stop", {{"wait", 0}}, ctx), "still runs mitmdump");
        CHECK(c->evidence().size() == evidenceBefore && c->state().contains("proxy"));
        // the pane is back at its shell and the addon is silent: mitmdump has ended, and nothing is typed into the shell
        toolIgnoresQuit = false;
        paneRuns("sh", mitmdumpRuns + "Killed\n$ ");
        api.clear();
        const QJsonObject s = call("proxy.stop", {{"wait", 0}}, ctx).toObject();
        CHECK(typed().isEmpty());
        CHECK(s["sealed"].toBool() && s["stop"].toString().contains("no longer runs"));
        CHECK(s["evidence"].isNull());
    }

    // a capture that ran but saw no traffic acquires nothing and is still sealed
    QString emptyCapture;
    {
        const QJsonObject r = call("proxy.start", {{"port", port}}, ctx).toObject();
        emptyCapture = r["derived"].toString();
        capturing = c->derivedDir(emptyCapture);
        writeCapture(capturing, {{"stopped", "2026-12-17T15:00:00.000Z"}});
        paneRuns("sh", "$ ");
        // as with frida.stop: a link where the summary goes stops the step before it acquires or seals anything
        TestEnv::link(tmp.path() + "/summary-target.json", c->derivedDir(emptyCapture) + "/summary.md");
        CHECK_THROWS(call("proxy.stop", {{"wait", 0}}, ctx), "symbolic link");
        CHECK_EQ(outcomes("proxy.stop").last(), "refused");
        CHECK(c->state().contains("proxy") && read(tmp.path() + "/summary-target.json") == "UNTOUCHED");
        CHECK_EQ(c->derivedItem(emptyCapture)["status"].toString(), "open");
        TestEnv::unlink(c->derivedDir(emptyCapture) + "/summary.md");
        const QJsonObject s = call("proxy.stop", {{"wait", 0}}, ctx).toObject();
        CHECK(s["evidence"].isNull());
        CHECK(s["note"].toString().contains("no flows"));
        CHECK(s["sealed"].toBool());
    }

    // two starts at once (INS-8): the second, arriving while the first opens its pane, is refused; status and stop say
    // the capture is still starting
    {
        bool refusedMeanwhile = false;
        QJsonObject statusMeanwhile;
        whileSplitting = [&] {
            Ctx other = ctx;
            try {
                call("proxy.start", {{"port", port}}, other);
            } catch (const Error &e) {
                refusedMeanwhile = e.message().contains("already recording") && e.message().contains("still starting");
            }
            statusMeanwhile = call("proxy.status", {}, other).toObject();
            CHECK_THROWS(call("proxy.stop", {}, other), "still starting");
            CHECK_THROWS(call("proxy.browser", {}, other), "still starting");
        };
        const QJsonObject r = call("proxy.start", {{"port", port}}, ctx).toObject();
        CHECK(refusedMeanwhile);
        CHECK(statusMeanwhile["starting"].toBool() && !statusMeanwhile["recording"].toBool());
        CHECK(c->state()["proxy"].toObject()["pane"].toInt() == 7);
        int open = 0;
        for (const QJsonValue &v : c->derived())
            if (v.toObject()["kind"].toString() == "proxy-capture" && v.toObject()["status"].toString() == "open") ++open;
        CHECK(open == 1);
        // a capture in which mitmdump never loaded the addon (here: the port was taken) is closed as failed; what its pane
        // showed is kept, nothing is typed into the shell it left, and proxy.status still names the last real capture
        capturing = c->derivedDir(r["derived"].toString());
        paneRuns("mitmdump", "[12:00:00.000] Loading script nebula_capture.py\n");
        toolIgnoresQuit = true;
        CHECK_THROWS(call("proxy.stop", {{"wait", 0}}, ctx), "has not written capture.json");
        toolIgnoresQuit = false;
        paneRuns("sh", "$ mitmdump --listen-host 127.0.0.1\nError: [Errno 98] Address already in use\n$ ");
        api.clear();
        const QJsonObject s = call("proxy.stop", {{"wait", 0}}, ctx).toObject();
        CHECK(typed().isEmpty());
        CHECK(s["failed"].toBool() && !s["sealed"].toBool());
        CHECK(s["reason"].toString().contains("never started the capture addon"));
        CHECK(read(capturing + "/pane.txt").contains("Address already in use"));
        CHECK_EQ(c->derivedItem(r["derived"].toString())["status"].toString(), "failed");
        CHECK(!c->state().contains("proxy"));
        CHECK_EQ(call("proxy.status", {}, ctx).toObject()["last_capture"].toObject()["derived"].toString(), emptyCapture);
    }

    // proxy.ca reads a certificate only from a regular file of at most 1 MiB: a FIFO, a device or a folder would block
    // or never end (INS-10)
    {
        const QString odd = tmp.path() + "/odd";
        QDir().mkpath(odd + "/folder.pem");
        CHECK_THROWS(call("proxy.ca", {{"path", odd + "/folder.pem"}}, ctx), "not a regular file");
        if (QFile::exists("/dev/zero")) CHECK_THROWS(call("proxy.ca", {{"path", "/dev/zero"}}, ctx), "not a regular file");
        const QString mkfifo = QStandardPaths::findExecutable("mkfifo");
        if (!mkfifo.isEmpty() && run(mkfifo, {odd + "/fifo.pem"}).ok()) {
            CHECK_THROWS(call("proxy.ca", {{"path", odd + "/fifo.pem"}}, ctx), "not a regular file");
            TestEnv::link(odd + "/fifo.pem", odd + "/link.pem");
            CHECK_THROWS(call("proxy.ca", {{"path", odd + "/link.pem"}}, ctx), "not a regular file");
        }
        write(odd + "/big.pem", read(fixtures + "/ca-cert.pem") + QByteArray(2 << 20, 'A'));
        CHECK_THROWS(call("proxy.ca", {{"path", odd + "/big.pem"}}, ctx), "larger than 1 MiB");
        CHECK_EQ(call("proxy.ca", {{"path", fixtures + "/ca-cert.pem"}}, ctx).toObject()["spki_sha256_base64"].toString(), "lHd1c2XMwERDVqyTwOKbmep8m1q9COkrAZxrojr0rmU=");
    }

    // every step is in the custody log, and the case still verifies
    {
        const QString custody = json(c->custody(0));
        for (const char *a : {"frida.ps", "frida.server", "frida.run", "frida.stop", "frida.trace", "proxy.start", "proxy.stop", "proxy.browser", "pane.opened", "tool.run"})
            if (!custody.contains(QString("\"action\":\"%1\"").arg(a))) { std::printf("FAIL custody has no %s\n", a); ++failures; }
        const QJsonObject v = c->verify();
        if (!v["ok"].toBool()) std::printf("verify: %s\n", qPrintable(json(v)));
        // the browser profile is still open (its pane would still run): everything sealed or failed verifies
        CHECK(v["chain"].toObject()["ok"].toBool());
        CHECK(v["ok"].toBool());
    }

    std::printf(failures ? "%d failure(s)\n" : "ok\n", failures);
    return failures ? 1 : 0;
}
