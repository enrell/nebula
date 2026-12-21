#include "forensics/apk.h"
#include "forensics/case.h"
#include "forensics/fx.h"
#include "forensics/patterns.h"
#include "forensics/runner.h"
#include "platform.h"
#include "paths.h"
#include "testenv.h"
#include <QCoreApplication>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QXmlStreamReader>
#include <cstdio>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)
#define CHECK_EQ(a, b) do { const QString _a = (a), _b = (b); if (_a != _b) { std::printf("FAIL %s:%d  [%s] != [%s]\n", __FILE__, __LINE__, qPrintable(_a), qPrintable(_b)); ++failures; } } while (0)
#define CHECK_THROWS(expr, needle) do { bool _t = false; try { expr; } catch (const Fx::Error &e) { _t = true; if (!e.message().contains(needle)) { std::printf("FAIL %s:%d  error [%s] lacks [%s]\n", __FILE__, __LINE__, qPrintable(e.message()), needle); ++failures; } } \
    if (!_t) { std::printf("FAIL %s:%d  %s did not throw\n", __FILE__, __LINE__, #expr); ++failures; } } while (0)
// a refusal on principle (Fx::Refused), not a failure
#define CHECK_REFUSED(expr, needle) do { bool _t = false; try { expr; } catch (const Fx::Refused &e) { _t = true; if (!e.message().contains(needle)) { std::printf("FAIL %s:%d  refusal [%s] lacks [%s]\n", __FILE__, __LINE__, qPrintable(e.message()), needle); ++failures; } } \
    catch (const Fx::Error &e) { _t = true; std::printf("FAIL %s:%d  %s threw an Error, not a Refused: %s\n", __FILE__, __LINE__, #expr, qPrintable(e.message())); ++failures; } \
    if (!_t) { std::printf("FAIL %s:%d  %s did not throw\n", __FILE__, __LINE__, #expr); ++failures; } } while (0)
// a failure, not a refusal
#define CHECK_FAILS(expr, needle) do { bool _t = false; try { expr; } catch (const Fx::Refused &e) { _t = true; std::printf("FAIL %s:%d  %s was refused, not failed: %s\n", __FILE__, __LINE__, #expr, qPrintable(e.message())); ++failures; } \
    catch (const Fx::Error &e) { _t = true; if (!e.message().contains(needle)) { std::printf("FAIL %s:%d  error [%s] lacks [%s]\n", __FILE__, __LINE__, qPrintable(e.message()), needle); ++failures; } } \
    if (!_t) { std::printf("FAIL %s:%d  %s did not throw\n", __FILE__, __LINE__, #expr); ++failures; } } while (0)
// runs a call that must succeed, and reports the error instead of aborting the test when it does not
#define OK(expr) ([&]() -> QJsonObject { try { return (expr).toObject(); } catch (const Fx::Error &e) { std::printf("FAIL %s:%d  %s threw: %s\n", __FILE__, __LINE__, #expr, qPrintable(e.message())); ++failures; return {}; } }())

using namespace Fx;

static QByteArray readAll(const QString &path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

static void write(const QString &path, const QByteArray &data) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (f.open(QIODevice::WriteOnly)) f.write(data);
}

static QString dump(const QJsonValue &v) {
    if (v.isArray()) return QString::fromUtf8(QJsonDocument(v.toArray()).toJson(QJsonDocument::Compact));
    return QString::fromUtf8(QJsonDocument(v.toObject()).toJson(QJsonDocument::Compact));
}

static QStringList field(const QJsonValue &arr, const QString &key) {
    QStringList out;
    for (const QJsonValue &v : arr.toArray()) out << (key.isEmpty() ? v.toString() : v.toObject()[key].toString());
    return out;
}

static QJsonObject find(const QJsonValue &arr, const QString &key, const QString &value) {
    for (const QJsonValue &v : arr.toArray())
        if (v.toObject()[key].toString() == value) return v.toObject();
    return {};
}

static void patch16(QByteArray &b, qsizetype at, quint16 v) {
    b[at] = char(v & 0xff);
    b[at + 1] = char(v >> 8);
}
static void patch32(QByteArray &b, qsizetype at, quint32 v) {
    for (int i = 0; i < 4; ++i) b[at + i] = char((v >> (8 * i)) & 0xff);
}
static quint16 le16(const QByteArray &b, qsizetype at) { return quint16(uchar(b[at])) | quint16(uchar(b[at + 1])) << 8; }
static quint32 le32(const QByteArray &b, qsizetype at) {
    return quint32(uchar(b[at])) | quint32(uchar(b[at + 1])) << 8 | quint32(uchar(b[at + 2])) << 16 | quint32(uchar(b[at + 3])) << 24;
}

// Reads a (possibly broken) archive every way the methods do. Returns false when the reader refused it.
static bool survives(const QString &path) {
    try {
        const Apk::ZipDirectory d = Apk::readZipDirectory(path);
        for (const Apk::ZipEntry &e : d.entries) {
            try { Apk::readZipEntry(path, e); } catch (const Error &) {}
            try { Apk::readZipEntry(path, e, 16); } catch (const Error &) {}
        }
        return true;
    } catch (const Error &) {
        return false;
    }
}

// Every file of a case folder holding `needle`, as paths relative to it (evidence originals excepted: they are the
// evidence, and hold the clear values by definition)
static QStringList filesHolding(const QString &caseDir, const QByteArray &needle) {
    QStringList out;
    const QDir base(caseDir);
    for (QDirIterator it(caseDir, QDir::Files | QDir::Hidden | QDir::NoSymLinks, QDirIterator::Subdirectories); it.hasNext();) {
        const QString rel = base.relativeFilePath(it.next());
        if (rel.startsWith("evidence/") && !rel.endsWith("/.evidence.json")) continue;
        if (readAll(caseDir + "/" + rel).contains(needle)) out << rel;
    }
    return out;
}

static QJsonObject lastCustody(Case &c) { return c.custody(1).first().toObject(); }

static int countDerived(Case &c, const QString &status) {
    int n = 0;
    for (const QJsonValue &v : c.derived()) n += v.toObject()["status"].toString() == status;
    return n;
}

// An item of a JSON array, or {} past its end: a result whose shape changed fails a check instead of crashing the test
static QJsonObject item(const QJsonValue &arr, qsizetype i) { return arr.toArray().at(i).toObject(); }

// The full record a step wrote (its answer is capped): the json file it names
static QJsonObject fullRecord(const QJsonObject &answer) { return QJsonDocument::fromJson(readAll(answer["files"].toObject()["json"].toString())).object(); }

// A ZIP archive of stored entries, written here so a test can make what no packager writes: an entry whose central
// record points at another's local header (shared data, as zip bombs do), a CRC that does not match, any name.
struct ZipItem {
    QByteArray name, data;
    int sharesHeaderOf = -1;   // the central record points at this earlier item's local header (no local header of its own)
    bool badCrc = false;
};
static QByteArray le16b(quint16 v) { return QByteArray(1, char(v & 0xff)) + char(v >> 8); }
static QByteArray le32b(quint32 v) { return le16b(quint16(v & 0xffff)) + le16b(quint16(v >> 16)); }
static QByteArray makeZip(const QList<ZipItem> &items) {
    QByteArray out, cd;
    QList<quint32> offsets;
    for (const ZipItem &it : items) {
        const quint32 crc = Apk::crc32(it.data) ^ (it.badCrc ? 1u : 0u);
        quint32 offset = quint32(out.size());
        if (it.sharesHeaderOf >= 0) {
            offset = offsets[it.sharesHeaderOf];
        } else {
            out += le32b(0x04034b50) + le16b(20) + le16b(0) + le16b(0) + le16b(0x5000) + le16b(0x5d81) + le32b(crc) + le32b(quint32(it.data.size())) +
                   le32b(quint32(it.data.size())) + le16b(quint16(it.name.size())) + le16b(0) + it.name + it.data;
        }
        offsets << offset;
        const ZipItem &owner = it.sharesHeaderOf >= 0 ? items[it.sharesHeaderOf] : it;
        const quint32 ownerCrc = Apk::crc32(owner.data) ^ (owner.badCrc ? 1u : 0u);
        // a record sharing a header claims the owner's name length too: the reader finds the same local header
        cd += le32b(0x02014b50) + le16b(20) + le16b(20) + le16b(0) + le16b(0) + le16b(0x5000) + le16b(0x5d81) +
              le32b(it.sharesHeaderOf >= 0 ? ownerCrc : crc) + le32b(quint32(owner.data.size())) + le32b(quint32(owner.data.size())) +
              le16b(quint16(it.name.size())) + le16b(0) + le16b(0) + le16b(0) + le16b(0) + le32b(0) + le32b(offset) + it.name;
    }
    const quint32 cdOffset = quint32(out.size());
    out += cd;
    out += le32b(0x06054b50) + le16b(0) + le16b(0) + le16b(quint16(items.size())) + le16b(quint16(items.size())) + le32b(quint32(cd.size())) +
           le32b(cdOffset) + le16b(0);
    return out;
}

// A DEX file holding only a string table (the header, the string ids, the string data): what dexStrings reads
static QByteArray makeDex(const QList<QByteArray> &mutf8, const QList<int> &pointAt = {}) {
    QByteArray data;
    QList<quint32> at;
    const quint32 idsOff = 112, dataOff = idsOff + 4 * quint32(mutf8.size() + pointAt.size());
    for (const QByteArray &s : mutf8) {
        at << dataOff + quint32(data.size());
        data += char(std::min<qsizetype>(s.size(), 127)) + s + '\0';   // uleb128 length (UTF-16 units; not read)
    }
    for (int i : pointAt) at << at[i];
    QByteArray h = QByteArray("dex\n035\0", 8) + QByteArray(24, '\0');
    h += le32b(dataOff + quint32(data.size())) + le32b(112) + le32b(0x12345678) + QByteArray(12, '\0');
    h += le32b(quint32(at.size())) + le32b(idsOff);
    h += QByteArray(112 - h.size(), '\0');
    for (quint32 a : at) h += le32b(a);
    return h + data;
}

int main(int argc, char **argv) {
    // a throw-away HOME and PATH before anything reads them: no real tool, configuration or nebula window is reached
    QTemporaryDir tmpDir;
    const QString tmp = tmpDir.path();
    const QString python = QStandardPaths::findExecutable("python3");
    TestEnv::setHome(tmp);
    qputenv("NEBULA_SOCKET", "/nonexistent");
    qunsetenv("ANDROID_HOME");
    qunsetenv("ANDROID_SDK_ROOT");
    qunsetenv("GHIDRA_INSTALL_DIR");
    QDir().mkpath(tmp + "/bin");
    qputenv("PATH", QDir::toNativeSeparators(tmp + "/bin").toUtf8());
    // tools are looked for in PATH and in these folders only (not ~/.local/bin, an Android SDK or Ghidra on this machine)
    QDir().mkpath(tmp + "/no-tools");
    qputenv("NEBULA_FX_TOOL_DIRS", QDir::toNativeSeparators(tmp + "/no-tools").toUtf8());
    QCoreApplication app(argc, argv);
    // absolute: the steps run tools and resolve paths from other folders (the case's, a derived artifact's)
    const QString fixtures = QDir(argc > 1 ? QString::fromLocal8Bit(argv[1]) : QStringLiteral("tests/fx")).absolutePath() + "/apk";
    const QString sample = fixtures + "/sample.apk", evil = fixtures + "/evil.apk";
    if (!QFile::exists(sample)) {
        std::printf("FAIL fixtures not found in %s\n", qPrintable(fixtures));
        return 1;
    }

    // --- the ZIP reader on a sound archive ---
    {
        CHECK(Apk::crc32("123456789") == 0xCBF43926u);
        const Apk::ZipDirectory zd = Apk::readZipDirectory(sample);
        CHECK(zd.entries.size() == 19);
        CHECK(zd.signingBlock);
        CHECK(zd.signingBlockIds.contains(0x7109871au) && zd.signingBlockIds.contains(0xf05368c0u));
        CHECK(zd.warnings.isEmpty());
        CHECK(zd.prefix == 0);
        for (const Apk::ZipEntry &e : zd.entries) {
            try {
                const QByteArray data = Apk::readZipEntry(sample, e);   // size and CRC-32 checked inside
                if (e.name == "classes.dex") {
                    CHECK(data.startsWith(QByteArray("dex\n035\0", 8)));
                    CHECK(data.size() == 368);
                }
                if (e.name == "assets/www/index.html") CHECK(data.contains("item 119"));   // dynamic Huffman blocks
                if (e.name == "assets/payload.bin") CHECK(data.size() == 1500);           // stored blocks inside deflate
                if (e.name == "classes2.dex") CHECK(e.method == 0);
            } catch (const Error &err) {
                std::printf("FAIL reading %s: %s\n", qPrintable(e.name), qPrintable(err.message()));
                ++failures;
            }
            CHECK_EQ(e.modified(), "2026-12-01T10:30:00");
        }
        for (const Apk::ZipEntry &e : zd.entries)
            if (e.name == "assets/www/index.html") CHECK_EQ(QString::fromUtf8(Apk::readZipEntry(sample, e, 16)), "<div class='row'");
        CHECK_EQ(Apk::signingBlockIdName(0x1b93ad61), "v3.1");
        CHECK_EQ(Apk::signingBlockIdName(0x12345678), "0x12345678");
    }

    // --- the ZIP reader on broken and hostile archives: refused cleanly, never a crash or a read past the end ---
    {
        const QByteArray bytes = readAll(sample);
        const QString broken = tmp + "/broken.apk";
        int refused = 0;
        for (qsizetype len = 0; len < bytes.size(); ++len) {
            write(broken, bytes.left(len));
            refused += !survives(broken);
        }
        CHECK(refused == bytes.size());   // every truncation loses the end record

        const qsizetype eocd = bytes.lastIndexOf(QByteArray("PK\x05\x06", 4));
        const quint32 cdOffset = le32(bytes, eocd + 16);
        QByteArray b = bytes;
        patch32(b, eocd + 16, 0x7FFFFFF0u);
        write(broken, b);
        CHECK_THROWS(Apk::readZipDirectory(broken), "central directory");
        b = bytes;
        patch32(b, eocd + 12, 0xFFFFFF00u);
        write(broken, b);
        CHECK_THROWS(Apk::readZipDirectory(broken), "central directory");
        b = bytes;
        patch16(b, eocd + 20, 0x0100);   // a comment that is not there
        write(broken, b);
        CHECK_THROWS(Apk::readZipDirectory(broken), "no end of central directory");
        b = bytes;
        patch16(b, eocd + 10, 3);
        write(broken, b);
        CHECK(Apk::readZipDirectory(broken).warnings.join(" ").contains("counts 3 entries"));
        b = bytes;
        patch32(b, cdOffset + 42, 0x00FFFFFFu);   // the first entry's local header far beyond the file
        write(broken, b);
        {
            const Apk::ZipDirectory d = Apk::readZipDirectory(broken);
            CHECK(!d.entries[0].problem.isEmpty());
            CHECK_THROWS(Apk::readZipEntry(broken, d.entries[0]), "beyond the end of the file");
            CHECK(survives(broken));
        }
        b = bytes;
        patch16(b, cdOffset + 28, 0xFFFF);   // a name longer than the directory
        write(broken, b);
        CHECK_THROWS(Apk::readZipDirectory(broken), "runs past the directory");
        b = bytes;
        write(broken, QByteArray(1000, 'X') + bytes);   // a stub in front of the archive
        {
            const Apk::ZipDirectory d = Apk::readZipDirectory(broken);
            CHECK(d.prefix == 1000);
            CHECK(d.signingBlock);
            bool all = true;
            for (const Apk::ZipEntry &e : d.entries) {
                try { Apk::readZipEntry(broken, e); } catch (const Error &) { all = false; }
            }
            CHECK(all);
        }
        {
            // a deflated entry whose directory claims fewer compressed bytes than it has: refused, not misread
            const Apk::ZipDirectory d = Apk::readZipDirectory(sample);
            qsizetype rec = cdOffset;
            for (const Apk::ZipEntry &e : d.entries) {
                if (e.name == "assets/www/index.html") break;
                rec += 46 + (uchar(bytes[rec + 28]) | uchar(bytes[rec + 29]) << 8) + (uchar(bytes[rec + 30]) | uchar(bytes[rec + 31]) << 8) +
                       (uchar(bytes[rec + 32]) | uchar(bytes[rec + 33]) << 8);
            }
            b = bytes;
            patch32(b, rec + 20, 40);
            write(broken, b);
            for (const Apk::ZipEntry &e : Apk::readZipDirectory(broken).entries)
                if (e.name == "assets/www/index.html") CHECK_THROWS(Apk::readZipEntry(broken, e), "ends early");
            b = bytes;
            patch32(b, rec + 16, 0xDEADBEEFu);   // a CRC that does not match the data
            write(broken, b);
            for (const Apk::ZipEntry &e : Apk::readZipDirectory(broken).entries)
                if (e.name == "assets/www/index.html") CHECK_THROWS(Apk::readZipEntry(broken, e), "CRC-32 mismatch");
        }
        // random damage anywhere: whatever the reader makes of it, it ends in a result or an Error
        QRandomGenerator rng(20261217);
        for (int i = 0; i < 1500; ++i) {
            b = bytes;
            const int flips = 1 + int(rng.bounded(8));
            for (int k = 0; k < flips; ++k) {
                const qsizetype at = i % 2 ? cdOffset + qsizetype(rng.bounded(quint32(bytes.size() - cdOffset))) : qsizetype(rng.bounded(quint32(bytes.size())));
                b[at] = char(rng.bounded(256));
            }
            write(broken, b);
            survives(broken);
        }
        for (int i = 0; i < 1500; ++i) {
            QByteArray junk(int(rng.bounded(600)), Qt::Uninitialized);
            for (char &ch : junk) ch = char(rng.bounded(256));
            try { Apk::inflateRaw(junk, 1 << 16); } catch (const Error &) {}
        }
        CHECK_THROWS(Apk::inflateRaw(QByteArray("\x07", 1), 100), "corrupt deflate");   // block type 3
    }

    // --- names: frameworks, protectors, globs, unsafe names ---
    {
        QStringList names;
        for (const Apk::ZipEntry &e : Apk::readZipDirectory(sample).entries) names << e.name;
        const QJsonObject c = Apk::classifyEntries(names);
        CHECK_EQ(c["type"].toString(), "apk");
        CHECK_EQ(field(c["dex"], {}).join(","), "classes.dex,classes2.dex");
        const QStringList fw = field(c["frameworks"], "name");
        for (const char *f : {"Flutter", "React Native", "Cordova", "Kotlin"}) CHECK(fw.contains(f));
        CHECK(c["kotlin"].toBool());
        CHECK(field(c["protectors"], "name").contains("Qihoo 360 Jiagu"));
        CHECK(field(c["native_libs"].toObject()["arm64-v8a"], {}).contains("libflutter.so"));
        CHECK(field(c["native_libs"].toObject()["armeabi-v7a"], {}).contains("libapp.so"));
        CHECK(field(c["signature_files"], {}).contains("META-INF/CERT.RSA"));
        CHECK(field(c["notable"], "entry").contains("assets/certs/backend.pem"));
        CHECK(c["anomalies"].toArray().isEmpty());
        CHECK_EQ(Apk::classifyEntries({"base/manifest/AndroidManifest.xml", "BundleConfig.pb"})["type"].toString(), "aab");
        CHECK_EQ(Apk::classifyEntries({"base.apk", "split_config.arm64_v8a.apk", "toc.pb"})["type"].toString(), "apk-bundle");

        CHECK(Apk::entryMatches("lib/*/*.so", "lib/arm64-v8a/libapp.so"));
        CHECK(!Apk::entryMatches("lib/*.so", "lib/arm64-v8a/libapp.so"));
        CHECK(Apk::entryMatches("**/*.so", "lib/arm64-v8a/libapp.so"));
        CHECK(Apk::entryMatches("libapp.so", "lib/x86/libapp.so"));
        CHECK(Apk::entryMatches("assets/*.bundle", "assets/index.android.bundle"));
        CHECK(!Apk::entryMatches("assets/*.bundle", "assets/sub/index.android.bundle"));
        CHECK(Apk::entryMatches("classes?.dex", "classes2.dex"));
        // APK-6: data under a folder name is taken by that exact name only
        CHECK(!Apk::entryMatches("*", "assets/hidden/"));
        CHECK(!Apk::entryMatches("assets/**", "assets/hidden/"));
        CHECK(!Apk::entryMatches("assets/*/", "assets/hidden/"));
        CHECK(Apk::entryMatches("assets/**", "assets/line\nbreak.txt"));   // then refused for its name, and listed
        CHECK(Apk::entryMatches("*.txt", "assets/line\nbreak.txt"));
        CHECK(Apk::entryMatches("assets/hidden/", "assets/hidden/"));
        // APK-5: a name cannot add a column or a row to a listing
        CHECK_EQ(Apk::escapeTsv(QString("a\tb\nc\\d\x1b") + QChar(0x2028)), "a\\tb\\nc\\\\d\\x1b\\u2028");
        CHECK(!Apk::unsafeEntryName("../evil").isEmpty());
        CHECK(!Apk::unsafeEntryName("a/../../b").isEmpty());
        CHECK(!Apk::unsafeEntryName("/etc/passwd").isEmpty());
        CHECK(!Apk::unsafeEntryName("C:/Windows/x").isEmpty());
        CHECK(!Apk::unsafeEntryName("..\\evil").isEmpty());
        CHECK(Apk::unsafeEntryName("lib/a..b.so").isEmpty());
    }

    // --- tool output parsers ---
    {
        const QJsonObject b = Apk::parseBadging("package: name='com.example.app' versionCode='42' versionName='1.4.2' compileSdkVersion='34'\n"
                                                "sdkVersion:'21'\ntargetSdkVersion:'30'\nuses-permission: name='android.permission.INTERNET'\n"
                                                "application-label:'Ex: ample'\nlaunchable-activity: name='com.example.app.MainActivity'  label='' icon=''\n"
                                                "application-debuggable\nnative-code: 'arm64-v8a' 'x86_64'\n");
        CHECK_EQ(b["package"].toString(), "com.example.app");
        CHECK_EQ(b["version_code"].toString(), "42");
        CHECK_EQ(b["min_sdk"].toString(), "21");
        CHECK_EQ(b["target_sdk"].toString(), "30");
        CHECK_EQ(b["label"].toString(), "Ex: ample");
        CHECK(b["debuggable"].toBool());
        CHECK_EQ(field(b["native_code"], {}).join(","), "arm64-v8a,x86_64");
        CHECK_EQ(field(b["permissions"], {}).join(","), "android.permission.INTERNET");
        const QJsonObject s = Apk::parseApksigner("DOES NOT VERIFY\nERROR: APK Signature Scheme v2 signer #1: digest mismatch\n"
                                                  "Verified using v1 scheme (JAR signing): false\n"
                                                  "Signer (minSdkVersion=28, maxSdkVersion=2147483647) certificate DN: CN=Release, O=Example\n"
                                                  "Signer (minSdkVersion=28, maxSdkVersion=2147483647) certificate SHA-256 digest: ab12\n");
        CHECK(!s["verified"].toBool());
        CHECK(!s["debug_certificate"].toBool());
        CHECK_EQ(item(s["signers"], 0)["sha256"].toString(), "ab12");
        CHECK(s["errors"].toArray().size() == 1);
        CHECK_EQ(item(s["signers"], 0)["dn"].toString(), "CN=Release, O=Example");
        // current apksigner: one block per scheme, rotation in v3.1, and a source stamp signer kept apart
        const QJsonObject r = Apk::parseApksigner("Verifies\nVerified using v3.1 scheme (APK Signature Scheme v3.1): true\nNumber of signers: 1\n"
                                                  "V3.0 Signer: certificate DN: CN=Old\nV3.0 Signer: certificate SHA-256 digest: aa\n"
                                                  "V3.1 Signer (minSdkVersion=33, maxSdkVersion=2147483647): certificate DN: CN=New\n"
                                                  "V3.1 Signer (minSdkVersion=33, maxSdkVersion=2147483647): certificate SHA-256 digest: bb\n"
                                                  "Source Stamp Signer: certificate DN: CN=Stamp\n");
        CHECK(r["verified"].toBool());
        CHECK(r["schemes"].toObject()["v3.1"].toBool());
        CHECK_EQ(field(r["signers"], "signer").join("|"), "V3.0|V3.1 (minSdkVersion=33, maxSdkVersion=2147483647)");
        CHECK_EQ(field(r["signers"], "dn").join("|"), "CN=Old|CN=New");
        CHECK(r["distinct_certificates"].toInt() == 2);
        CHECK_EQ(r["source_stamp_signer"].toObject()["dn"].toString(), "CN=Stamp");
        CHECK_EQ(Apk::parseBadging("minSdkVersion:'23'\n")["min_sdk"].toString(), "23");   // aapt2 2.20
    }

    // --- the decoded manifest ---
    {
        const QJsonObject m = Apk::parseDecodedManifest(fixtures + "/decoded");
        CHECK_EQ(m["package"].toString(), "com.example.app");
        CHECK_EQ(m["version_code"].toString(), "42");
        CHECK_EQ(m["version_name"].toString(), "1.4.2");
        CHECK_EQ(m["min_sdk"].toString(), "21");
        CHECK_EQ(m["target_sdk"].toString(), "30");
        CHECK_EQ(m["label"].toString(), "Example");
        CHECK_EQ(m["launcher"].toString(), "com.example.app.MainActivity");
        const QJsonObject a = m["application"].toObject();
        CHECK(a["debuggable"].toBool());
        CHECK(a["allow_backup"].toBool());
        CHECK_EQ(a["name"].toString(), "com.example.app.App");
        const QJsonArray comps = m["components"].toArray();
        const QJsonObject link = find(comps, "name", "com.example.app.LinkActivity");
        CHECK(link["exported"].toBool());
        CHECK(link["exported_reason"].toString().contains("implicit"));
        CHECK(find(comps, "name", "com.example.app.BootReceiver")["exported"].toBool());
        CHECK(!find(comps, "name", "com.example.app.InternalProvider")["exported"].toBool());   // targetSdk >= 17
        CHECK(find(comps, "name", "com.example.app.FilesProvider")["exported"].toBool());
        CHECK(!find(comps, "name", "com.example.app.SettingsActivity")["exported"].toBool());
        CHECK_EQ(field(find(comps, "name", "com.example.app.FilesProvider")["authorities"], {}).join(";"), "com.example.app.files;com.example.app.legacy");
        CHECK_EQ(find(comps, "name", "com.example.app.Alias")["target_activity"].toString(), "com.example.app.MainActivity");
        CHECK(find(comps, "name", "com.example.app.ReaderService")["binding"].toString().contains("accessibility"));
        const QJsonObject appLink = find(m["deep_links"], "uri", "https://app.example.com/open*");
        CHECK_EQ(appLink["kind"].toString(), "app-link");
        CHECK_EQ(appLink["component"].toString(), "com.example.app.LinkActivity");
        CHECK_EQ(find(m["deep_links"], "uri", "exampleapp://pay")["kind"].toString(), "custom-scheme");
        const QJsonObject perms = m["permissions"].toObject();
        for (const char *p : {"CAMERA", "READ_CONTACTS", "ACCESS_FINE_LOCATION", "WRITE_EXTERNAL_STORAGE"})
            CHECK(field(perms["dangerous"], {}).contains(QStringLiteral("android.permission.") + p));
        CHECK(field(perms["special"], {}).contains("android.permission.SYSTEM_ALERT_WINDOW"));
        CHECK(!field(perms["dangerous"], {}).contains("android.permission.INTERNET"));

        const QJsonObject nsc = m["network_security_config"].toObject();
        CHECK_EQ(nsc["file"].toString(), "res/xml/network_security_config.xml");
        CHECK(!nsc["base_config"].toObject()["cleartext"].toBool());
        CHECK(field(nsc["base_config"].toObject()["trust_anchors"], "src").contains("user"));
        const QJsonArray dcs = nsc["domain_configs"].toArray();
        CHECK(dcs.size() == 3);
        CHECK(item(dcs, 0)["cleartext"].toBool());
        CHECK_EQ(item(dcs, 1)["pin_set"].toObject()["expiration"].toString(), "2025-01-01");
        CHECK(item(dcs, 1)["pin_set"].toObject()["pins"].toArray().size() == 2);
        CHECK_EQ(item(item(dcs, 1)["trust_anchors"], 0)["files"].toArray().at(0).toString(), "res/raw/extra_ca.pem");
        CHECK(item(dcs, 2)["nested_in"].toInt() == 1);
        CHECK(item(dcs, 2)["cleartext"].toBool());
        CHECK(item(dcs, 2).contains("pin_set"));   // inherited from its parent
        CHECK(nsc.contains("debug_overrides"));

        const QJsonArray obs = m["observations"].toArray();
        const QStringList refs = field(obs, "ref");
        for (const char *r : {"MASVS-RESILIENCE-2", "MASVS-STORAGE-2", "MASVS-NETWORK-1", "MASVS-NETWORK-2", "MASVS-PLATFORM-1", "MASVS-PRIVACY-1", "MASVS-CODE-1"})
            CHECK(refs.contains(r));
        const QString facts = field(obs, "fact").join("\n");
        CHECK(facts.contains("OpenService is exported without a permission"));
        CHECK(facts.contains("LinkActivity is exported without a permission (implicit"));
        CHECK(facts.contains("SyncService is protected by com.example.app.permission.SYNC, but its protectionLevel is normal"));
        CHECK(facts.contains("PushReceiver is protected by com.partner.permission.PUSH, but it is not declared by this app"));
        CHECK(!facts.contains("Alias"));          // a signature permission protects it
        CHECK(!facts.contains("MainActivity is exported"));   // the launcher has to be exported
        CHECK(facts.contains("legacy.example.com"));
        CHECK(facts.contains("has expired"));
        CHECK(facts.contains("root-path"));
        CHECK(facts.contains("exampleapp://pay"));
        CHECK(facts.contains("debug-overrides apply"));
        CHECK(m["backup_rules"].toArray().size() == 2);
        for (const QJsonValue &o : obs) CHECK(!o.toObject()["verify"].toString().isEmpty());
        // a credential in the manifest's meta-data is shown masked
        CHECK(!dump(m).contains("AIzaSyMANIFEST-key-0123456789abcdefghij"));
        CHECK(find(m["meta_data"], "name", "com.google.android.geo.API_KEY")["value"].toString().startsWith("AIza…"));

        CHECK_THROWS(Apk::parseDecodedManifest(tmp + "/nothing"), "no AndroidManifest.xml");
        write(tmp + "/binary/AndroidManifest.xml", QByteArray("\x03\x00\x08\x00", 4) + QByteArray(40, '\0'));
        CHECK_THROWS(Apk::parseDecodedManifest(tmp + "/binary"), "binary XML");
        write(tmp + "/bad/AndroidManifest.xml", "<manifest package=\"x\"><application></manifest>");
        CHECK_THROWS(Apk::parseDecodedManifest(tmp + "/bad"), "not well-formed");
        // without a targetSdkVersion the platform assumes the minimum: providers default to exported below 17
        write(tmp + "/old/AndroidManifest.xml", "<manifest xmlns:android=\"http://schemas.android.com/apk/res/android\" package=\"org.old\">"
                                                "<uses-sdk android:minSdkVersion=\"9\"/><application><provider android:name=\"P\" android:authorities=\"org.old.p\"/>"
                                                "</application></manifest>");
        const QJsonObject old = Apk::parseDecodedManifest(tmp + "/old");
        CHECK(old["target_sdk_assumed"].toBool());
        CHECK(find(old["components"], "name", "org.old.P")["exported"].toBool());
        CHECK(old["application"].toObject()["uses_cleartext_traffic"].toBool());
        CHECK(field(old["observations"], "fact").join("\n").contains("user-installed CA certificates are trusted"));

        // links a decoder left lead outside its output: nothing is read through them, whether the link is the file or
        // a folder on the way, and a manifest reached through one is refused (Fx::Refused, not a failure)
        const QString outsideRes = tmp + "/outside-res";
        write(outsideRes + "/values/strings.xml", "<resources><string name=\"app_name\">FromOutside</string></resources>");
        write(outsideRes + "/xml/network_security_config.xml", "<network-security-config><base-config cleartextTrafficPermitted=\"true\"/></network-security-config>");
        const QString linkedRes = tmp + "/linked-res";
        write(linkedRes + "/AndroidManifest.xml", readAll(fixtures + "/decoded/AndroidManifest.xml"));
        write(linkedRes + "/apktool.yml", readAll(fixtures + "/decoded/apktool.yml"));
        const QString decodedAbs = QDir(fixtures + "/decoded").absolutePath();
        QDir().mkpath(tmp + "/manifest-link");
        if (TestEnv::link(outsideRes, linkedRes + "/res") && QFileInfo(linkedRes + "/res").isSymbolicLink() &&
            TestEnv::link(decodedAbs + "/AndroidManifest.xml", tmp + "/manifest-link/AndroidManifest.xml") && TestEnv::link(decodedAbs, tmp + "/folder-link")) {
            const QJsonObject lm = Apk::parseDecodedManifest(linkedRes);
            CHECK_EQ(lm["package"].toString(), "com.example.app");
            CHECK(!dump(lm).contains("FromOutside"));
            CHECK_EQ(lm["label"].toString(), "@string/app_name");
            CHECK_EQ(lm["network_security_config"].toObject()["error"].toString(), "not found among the decoded resources");
            CHECK_REFUSED(Apk::parseDecodedManifest(tmp + "/manifest-link"), "reached through a link");
            CHECK_REFUSED(Apk::parseDecodedManifest(tmp + "/folder-link"), "reached through a link");
        } else {
            std::printf("skip: this platform made no symbolic link\n");
        }
        // a FIFO is never opened (it would block until something writes to it)
        const QString mkfifo = QStandardPaths::findExecutable("mkfifo", {"/usr/bin", "/bin"});
        QDir().mkpath(tmp + "/fifo");
        if (!mkfifo.isEmpty() && QProcess::execute(mkfifo, {tmp + "/fifo/AndroidManifest.xml"}) == 0)
            CHECK_REFUSED(Apk::parseDecodedManifest(tmp + "/fifo"), "not a regular file");
    }

    // --- nebula's own readers: binary XML, resources.arsc and DEX string tables (what apk.manifest and apk.strings
    // read when apktool cannot run), on an APK aapt2 and d8 built ---
    const QString decodable = fixtures + "/decodable.apk";
    {
        QHash<QString, QByteArray> entries;
        for (const Apk::ZipEntry &e : Apk::readZipDirectory(decodable).entries) entries[e.name] = Apk::readZipEntry(decodable, e);
        QStringList warnings;
        const Apk::ResourceTable table = Apk::readResourceTable(entries["resources.arsc"]);
        CHECK_EQ(table.packageName, "com.example.decodable");
        CHECK(table.warnings.isEmpty());
        QStringList names;
        for (const Apk::ResourceValue &v : table.values) {
            names << v.type + "/" + v.name + (v.config.isEmpty() ? QString() : "-" + v.config) + "=" + (v.bag ? v.items.join("|") : v.value);
            CHECK((v.id >> 24) == 0x7f);
        }
        for (const char *want : {"string/app_name=Decodable", "string/app_name-pt=Decodificável", "bool/use_staging=true",
                                 "array/mirrors=https://mirror1.example.com/|https://mirror2.example.com/", "xml/network_security_config=res/xml/network_security_config.xml",
                                 "raw/endpoints=res/raw/endpoints.txt", "string/client_secret=s3cr3tDecodableValue9876xyz"})
            CHECK(names.contains(want));
        if (!names.contains("string/app_name-pt=Decodificável")) std::printf("  table: %s\n", qPrintable(names.join(", ")));

        const QString manifest = Apk::binaryXmlToText(entries["AndroidManifest.xml"], table, &warnings);
        CHECK(warnings.isEmpty());
        CHECK(manifest.contains("package=\"com.example.decodable\""));
        CHECK(manifest.contains("android:label=\"@string/app_name\""));
        CHECK(manifest.contains("android:networkSecurityConfig=\"@xml/network_security_config\""));
        CHECK(manifest.contains("android:value=\"https://hooks.example.com/in?token=Zq9DecodableTok3n&amp;team=lab\""));
        CHECK(manifest.contains("<data android:scheme=\"decodable\" android:host=\"pay\">"));
        // the text is XML Qt reads (one element per line)
        QXmlStreamReader xr(manifest);
        while (!xr.atEnd()) xr.readNext();
        CHECK(!xr.hasError());

        const QStringList dex = Apk::dexStrings(entries["classes.dex"], &warnings);
        CHECK(dex.contains("https://code.example.com/api/v1/login"));
        CHECK(dex.contains("AKIACODEEXAMPLE00001"));
        CHECK(dex.contains("Lcom/example/decodable/MainActivity;"));
        CHECK(warnings.isEmpty());

        // the whole decode, written out, reads like an apktool folder
        const Apk::DecodedTree tree = Apk::decodeApk(decodable);
        CHECK_EQ(tree.package, "com.example.decodable");
        if (!tree.warnings.isEmpty()) std::printf("  decode warnings: %s\n", qPrintable(tree.warnings.join(" | ")));
        CHECK(tree.warnings.isEmpty());
        for (const char *f : {"AndroidManifest.xml", "res/values/strings.xml", "res/values-pt/strings.xml", "res/values/bools.xml", "res/values/arrays.xml",
                              "res/xml/network_security_config.xml", "res/xml/file_paths.xml", "res/raw/endpoints.txt", "dex/classes.dex.txt"})
            CHECK(tree.files.contains(f));
        CHECK_EQ(tree.sources.value("dex/classes.dex.txt"), "classes.dex");
        CHECK(tree.counts["configs"].toInt() == 1);
        CHECK(tree.counts["dex_files"].toInt() == 1);
        // line N of a DEX table is string N-1
        const QStringList lines = QString::fromUtf8(tree.files.value("dex/classes.dex.txt")).split('\n');
        CHECK(lines.indexOf("https://code.example.com/api/v1/login") == dex.indexOf("https://code.example.com/api/v1/login"));
        const QString out = tmp + "/nebula-decode";
        for (auto it = tree.files.cbegin(); it != tree.files.cend(); ++it) write(out + "/" + it.key(), it.value());
        const QJsonObject m = Apk::parseDecodedManifest(out);
        CHECK_EQ(m["package"].toString(), "com.example.decodable");
        CHECK_EQ(m["version_name"].toString(), "2.1.0");
        CHECK_EQ(m["target_sdk"].toString(), "33");
        CHECK_EQ(m["label"].toString(), "Decodable");
        CHECK_EQ(m["launcher"].toString(), "com.example.decodable.MainActivity");
        CHECK(m["application"].toObject()["debuggable"].toBool());
        CHECK_EQ(find(m["deep_links"], "uri", "https://app.example.com/pay*")["kind"].toString(), "app-link");
        CHECK_EQ(find(m["deep_links"], "uri", "decodable://pay")["kind"].toString(), "custom-scheme");
        CHECK(!find(m["components"], "name", "com.example.decodable.BootReceiver").isEmpty());
        CHECK(m["counts"].toObject()["exported"].toInt() == 4);
        const QJsonObject nsc = m["network_security_config"].toObject();
        CHECK(field(nsc["base_config"].toObject()["trust_anchors"], "src").contains("user"));
        CHECK_EQ(item(nsc["domain_configs"], 1)["pin_set"].toObject()["expiration"].toString(), "2025-01-01");
        const QString facts = field(m["observations"], "fact").join("\n");
        CHECK(facts.contains("root-path"));
        CHECK(facts.contains("SyncService is protected by com.example.decodable.permission.SYNC, but its protectionLevel is normal"));
        // APK-2: meta-data values go through the same masking as any text: a URL's query values, a key by its shape,
        // whatever the meta-data's name; plain values stay
        CHECK(find(m["meta_data"], "name", "com.google.android.geo.API_KEY")["value"].toString().startsWith("AIza…"));
        const QString hook = find(m["meta_data"], "name", "com.example.HOOK")["value"].toString();
        CHECK(hook.startsWith("https://hooks.example.com/in?token="));
        CHECK(!hook.contains("Zq9DecodableTok3n"));
        CHECK_EQ(find(m["meta_data"], "name", "com.example.FLAG")["value"].toString(), "true");
        CHECK(!dump(m).contains("Zq9DecodableTok3n") && !dump(m).contains("AIzaSyDECODABLE"));

        // an attribute is what Android reads by its resource id. A framework id under another name is read as that
        // attribute; an android:name with an app id (or none) is not an android attribute, and is not read as one.
        QByteArray x = entries["AndroidManifest.xml"];
        const qsizetype pool = 8, map = pool + qsizetype(le32(x, pool + 4));
        CHECK(le16(x, map) == 0x0180);
        const qsizetype mapEnd = map + qsizetype(le32(x, map + 4));
        qsizetype exportedAt = -1;
        for (qsizetype at = map + 8; at + 4 <= mapEnd; at += 4)
            if (le32(x, at) == 0x01010010u) exportedAt = at;   // android:exported
        CHECK(exportedAt > 0);
        if (exportedAt > 0) {
            QByteArray renamed = x;
            const QByteArray utf16 = QByteArray("e\0x\0p\0o\0r\0t\0e\0d\0", 16), utf8 = "exported";
            qsizetype nameAt = renamed.indexOf(utf16);
            if (nameAt >= 0) renamed.replace(nameAt, 16, QByteArray("e\0n\0a\0b\0l\0e\0d\0X\0", 16));
            else if ((nameAt = renamed.indexOf(utf8)) >= 0) renamed.replace(nameAt, 8, "enabledX");
            CHECK(nameAt >= 0);
            QStringList w;
            const QString text = Apk::binaryXmlToText(renamed, table, &w);
            CHECK(text.contains("android:exported=\"true\""));
            CHECK(!text.contains("enabledX"));
            CHECK(w.join(" ").contains("enabledX"));
            QByteArray appId = x;
            patch32(appId, exportedAt, 0x7f990001u);
            w.clear();
            const QString unread = Apk::binaryXmlToText(appId, table, &w);
            CHECK(!unread.contains("android:exported="));
            CHECK(unread.contains("unread:exported=\"true\""));
            CHECK(unread.contains("xmlns:unread="));
            CHECK(!w.isEmpty());
            write(tmp + "/unread/AndroidManifest.xml", unread.toUtf8());
            const QJsonObject um = Apk::parseDecodedManifest(tmp + "/unread");
            // no exported attribute Android would read: the receiver is exported only through its intent filter, if at all
            const QJsonObject receiver = find(um["components"], "name", "com.example.decodable.BootReceiver");
            CHECK(!receiver.isEmpty());
            CHECK(!receiver["exported_reason"].toString().contains("explicit"));
        }

        // DEX string tables: MUTF-8 (NUL as C0 80, characters outside the BMP as two surrogates), and a table whose
        // entries all point at one long string is read up to twice the file's size, not into gigabytes
        const QList<QByteArray> mutf8{"plain", QByteArray("a\xc0\x80" "b"), QByteArray("\xed\xa0\xbd\xed\xb8\x80"), QByteArray("caf\xc3\xa9")};
        QStringList dw;
        const QStringList ds = Apk::dexStrings(makeDex(mutf8), &dw);
        CHECK(ds.size() == 4);
        CHECK_EQ(ds.value(0), "plain");
        CHECK(ds.value(1) == QString("a") + QChar(0) + "b");
        CHECK(ds.value(2) == QString::fromUtf8("\xf0\x9f\x98\x80"));
        CHECK_EQ(ds.value(3), QString::fromUtf8("caf\xc3\xa9"));
        CHECK(dw.isEmpty());
        QList<int> again(20000, 0);
        const QByteArray amplified = makeDex({QByteArray(100, 'A')}, again);
        dw.clear();
        const QStringList big = Apk::dexStrings(amplified, &dw);
        qint64 chars = 0;
        for (const QString &v : big) chars += v.size();
        CHECK(chars <= 2 * amplified.size() + (1 << 20));
        CHECK(dw.join(" ").contains("were not read"));
        CHECK_THROWS(Apk::dexStrings(QByteArray("dex\n035\0", 8) + QByteArray(40, '\0')), "not a DEX file");
        QByteArray past = makeDex({"x"});
        patch32(past, 56, 0x40000000u);
        CHECK_THROWS(Apk::dexStrings(past), "runs past the end");

        // damage anywhere in what the readers take: a result with warnings, or an Error, never a crash or a hang
        QRandomGenerator rng(20261218);
        for (const char *name : {"AndroidManifest.xml", "resources.arsc", "classes.dex", "res/xml/network_security_config.xml"}) {
            const QByteArray good = entries[name];
            for (int i = 0; i < 600; ++i) {
                QByteArray b = i % 5 == 4 ? good.left(qsizetype(rng.bounded(quint32(good.size())))) : good;
                const int flips = 1 + int(rng.bounded(6));
                for (int k = 0; k < flips && !b.isEmpty(); ++k) b[qsizetype(rng.bounded(quint32(b.size())))] = char(rng.bounded(256));
                QStringList fw;
                try {
                    if (QByteArray(name) == "resources.arsc") Apk::readResourceTable(b);
                    else if (QByteArray(name) == "classes.dex") Apk::dexStrings(b, &fw);
                    else Apk::binaryXmlToText(b, table, &fw);
                } catch (const Error &) {
                }
            }
        }
        // and the whole decode of damaged packages (stored entries, so the damage reaches the readers)
        for (int i = 0; i < 150; ++i) {
            QList<ZipItem> items;
            for (const char *name : {"AndroidManifest.xml", "resources.arsc", "classes.dex", "res/xml/network_security_config.xml", "res/raw/endpoints.txt"}) {
                QByteArray b = entries[name];
                if (rng.bounded(2)) {
                    const int flips = 1 + int(rng.bounded(8));
                    for (int k = 0; k < flips; ++k) b[qsizetype(rng.bounded(quint32(b.size())))] = char(rng.bounded(256));
                }
                items << ZipItem{name, b};
            }
            write(tmp + "/damaged.apk", makeZip(items));
            try {
                const Apk::DecodedTree dt = Apk::decodeApk(tmp + "/damaged.apk");
                for (auto it = dt.files.cbegin(); it != dt.files.cend(); ++it) CHECK(Apk::unsafeEntryName(it.key()).isEmpty() && !it.key().startsWith('.'));
            } catch (const Error &) {
            }
        }
        CHECK_THROWS(Apk::decodeApk(sample), "AndroidManifest.xml");
        write(tmp + "/no-manifest.apk", makeZip({ZipItem{"classes.dex", entries["classes.dex"]}}));
        CHECK_THROWS(Apk::decodeApk(tmp + "/no-manifest.apk"), "no AndroidManifest.xml");
    }

    // --- the methods, against a throw-away case; first with no external tool at all ---
    const QString caseDir = tmp + "/case";
    auto kase = Case::create(caseDir, {{"title", "APK review"}, {"examiner", "test"}},
                             {{"authorization", QJsonObject{{"authorized_by", "Lab owner"}, {"reference", "LAB-1"}, {"expires", ""}}},
                              {"targets", QJsonObject{{"hosts", QJsonArray{"api.example.com", "app.example.com"}}, {"packages", QJsonArray{"com.example.app"}}}}},
                             "lead");
    Ctx ctx;
    ctx.actor = "mobile-static";
    ctx.cwd = caseDir;
    ctx.caseDir = caseDir;

    const QJsonObject t = OK(call("apk.triage", {{"evidence", sample}}, ctx));
    CHECK_EQ(t["evidence"].toString(), "E-0001");
    CHECK_EQ(t["derived"].toString(), "D-0001");
    CHECK_EQ(t["type"].toString(), "apk");
    CHECK(t["zip"].toObject()["entries"].toInt() == 19);
    CHECK_EQ(t["zip"].toObject()["reader"].toString(), "nebula ZIP reader");
    // the DEX details from triage.json, where all of them are whatever the answer keeps
    const QJsonObject tFull = fullRecord(t);
    CHECK_EQ(item(tFull["dex"], 0)["version"].toString(), "035");
    CHECK(item(tFull["dex"], 0)["classes"].toInt() == 56);
    CHECK(item(tFull["dex"], 0)["methods"].toInt() == 1234);
    CHECK_EQ(item(tFull["dex"], 1)["version"].toString(), "039");
    CHECK(dump(t["zip"].toObject()["anomalies"]).contains("classes2.dex: the DEX header says 4096 bytes"));
    CHECK(field(t["frameworks"], "name").contains("Flutter"));
    CHECK(dump(find(t["frameworks"], "name", "React Native")).contains("Hermes bytecode version 96"));
    CHECK_EQ(item(t["js_bundles"], 0)["format"].toString(), "Hermes bytecode");
    CHECK(field(t["protectors"], "name").contains("Qihoo 360 Jiagu"));
    // PATH and NEBULA_FX_TOOL_DIRS hold no tool: every one is missing
    for (const char *tool : {"aapt2", "apksigner", "unzip", "apktool", "jadx"}) CHECK(findTool(tool).isEmpty());
    CHECK(t["identity"].toString().startsWith("not checked (install aapt2"));
    CHECK(t["signing"].toObject()["verified"].toString().startsWith("not checked (install apksigner"));
    CHECK_EQ(field(t["signing"].toObject()["schemes_present"], {}).join(","), "v1,v2,v3");
    CHECK_EQ(t["build_metadata"].toObject()["META-INF/com/android/build/gradle/app-metadata.properties"].toObject()["androidGradlePluginVersion"].toString(), "8.7.3");
    CHECK(QFile::exists(t["files"].toObject()["json"].toString()));
    CHECK(readAll(t["files"].toObject()["md"].toString()).contains("Hermes"));
    CHECK(readAll(t["files"].toObject()["entries"].toString()).contains("lib/arm64-v8a/libflutter.so\t78\t"));
    CHECK_EQ(kase->derivedItem("D-0001")["status"].toString(), "sealed");
    CHECK_EQ(kase->evidenceItem("E-0001")["sha256"].toString(), hashFile(sample)["sha256"].toString());
    CHECK(OK(call("apk.triage", {{"evidence", "E-0001"}}, ctx))["reused"].toBool());
    CHECK_EQ(OK(call("apk.triage", {{"evidence", "E-0001"}, {"force", true}}, ctx))["derived"].toString(), "D-0002");
    // a path is taken relative to the caller, "~/" is the home folder; the same bytes are the same evidence
    QFile::copy(sample, tmp + "/sample-copy.apk");
    CHECK_EQ(OK(call("apk.triage", {{"evidence", "~/sample-copy.apk"}}, ctx))["evidence"].toString(), "E-0001");
    CHECK_EQ(OK(call("apk.triage", {{"evidence", "../sample-copy.apk"}}, ctx))["evidence"].toString(), "E-0001");
    CHECK(kase->evidenceItem("E-0001")["acquisitions"].toArray().size() >= 2);

    // extraction: children of the APK, byte for byte what the archive holds
    const QJsonObject x = OK(call("apk.extract", {{"evidence", "E-0001"}, {"entries", QJsonArray{"lib/*/*.so", "assets/*.bundle"}}}, ctx));
    CHECK(x["matched"].toInt() == 5);
    CHECK(x["extracted_count"].toInt() == 5);
    const QJsonObject flutter = find(x["extracted"], "entry", "lib/arm64-v8a/libflutter.so");
    CHECK(!flutter.isEmpty());
    if (!flutter.isEmpty()) {
        const QJsonObject ev = kase->evidenceItem(flutter["id"].toString());
        CHECK_EQ(ev["parent"].toString(), "E-0001");
        CHECK_EQ(ev["source"].toString(), "E-0001!/lib/arm64-v8a/libflutter.so");
        CHECK(ev["method"].toString().startsWith("extracted from E-0001"));
        CHECK_EQ(ev["name"].toString(), "libflutter.so");
        QByteArray original;
        for (const Apk::ZipEntry &e : Apk::readZipDirectory(sample).entries)
            if (e.name == "lib/arm64-v8a/libflutter.so") original = Apk::readZipEntry(sample, e);
        CHECK(readAll(kase->evidenceFile(flutter["id"].toString())) == original);
    }
    CHECK_REFUSED(call("apk.extract", {{"evidence", "E-0001"}, {"entries", "../evil"}}, ctx), "unsafe");
    // a refusal on principle, not a failure: the custody log says so
    CHECK_EQ(lastCustody(*kase)["action"].toString(), "apk.extract");
    CHECK_EQ(lastCustody(*kase)["details"].toObject()["outcome"].toString(), "refused");
    CHECK_REFUSED(call("apk.extract", {{"evidence", "E-0001"}, {"entries", "/etc/*"}}, ctx), "absolute");
    CHECK_EQ(lastCustody(*kase)["details"].toObject()["outcome"].toString(), "refused");
    // a path the case does not let anyone cite (its own run state) is refused before anything is read
    write(caseDir + "/.nebula/planted.apk", readAll(sample));
    CHECK_REFUSED(call("apk.triage", {{"evidence", caseDir + "/.nebula/planted.apk"}}, ctx), ".nebula/");
    CHECK_EQ(lastCustody(*kase)["action"].toString(), "apk.triage");
    CHECK_EQ(lastCustody(*kase)["details"].toObject()["outcome"].toString(), "refused");
    CHECK(OK(call("apk.extract", {{"evidence", "E-0001"}, {"entries", "nothing/*"}}, ctx))["matched"].toInt() == 0);
    // G13: what apk.extract keeps of a failure names no place outside the case. Here the case's evidence/ folder was
    // moved out of it and replaced by a link, so no entry can be stored: the link's target is <path> in the result,
    // the listing and custody, and paths in the case are relative to it
    {
        const QString movedOut = tmp + "/evidence-moved-out";
        if (QDir().rename(caseDir + "/evidence", movedOut) && TestEnv::link(movedOut, caseDir + "/evidence")) {
            const QJsonObject lx = OK(call("apk.extract", {{"evidence", "E-0001"}, {"entries", "assets/*.bundle"}}, ctx));
            const QString dir = kase->derivedDir(lx["derived"].toString());
            const QString kept = dump(lx) + readAll(dir + "/extract.json") + readAll(dir + "/extract.tsv") + dump(lastCustody(*kase));
            CHECK(lx["failed_count"].toInt() >= 1 && lx["extracted_count"].toInt() == 0);
            CHECK(dump(lx["failed"]).contains("is a link (to <path>)"));
            CHECK(!kept.contains(movedOut) && !readAll(dir + "/extract.json").contains(caseDir.toUtf8()));
            TestEnv::unlink(caseDir + "/evidence");
            CHECK(QDir().rename(movedOut, caseDir + "/evidence"));
        } else {
            std::printf("note: no symbolic links here; the apk.extract path check was skipped\n");
        }
    }

    // an archive with names made to escape: reported, never written anywhere
    const QJsonObject ex = OK(call("apk.extract", {{"evidence", evil}, {"entries", "*"}}, ctx));
    CHECK(field(ex["refused"], "entry").contains("../evil"));
    CHECK(field(ex["refused"], "entry").contains("/etc/abs.so"));
    CHECK(field(ex["extracted"], "entry").contains("lib/arm64-v8a/libok.so"));
    CHECK(field(ex["extracted"], "entry").count("classes.dex") == 2);
    CHECK(!QFile::exists(tmp + "/evil") && !QFile::exists(caseDir + "/evil") && !QFile::exists(caseDir + "/evidence/evil"));
    const QJsonObject et = OK(call("apk.triage", {{"evidence", ex["evidence"].toString()}}, ctx));
    CHECK(dump(et["zip"].toObject()["anomalies"]).contains("climbs out of the archive"));
    CHECK(dump(et["zip"].toObject()["anomalies"]).contains("classes.dex appears 2 times"));

    // what the packager wrote (the ZIP comment, build metadata, the version-control record) is shown with its
    // credentials masked, in the result and in every file the case keeps
    {
        const QJsonObject lt = OK(call("apk.triage", {{"evidence", fixtures + "/leaky.apk"}}, ctx));
        const QJsonObject meta = lt["build_metadata"].toObject();
        CHECK_EQ(meta["META-INF/com/android/build/gradle/app-metadata.properties"].toObject()["androidGradlePluginVersion"].toString(), "8.7.3");
        CHECK(meta["META-INF/com/android/build/gradle/app-metadata.properties"].toObject()["uploadToken"].toString().contains("chars, fp "));
        CHECK(meta["META-INF/version-control-info.textproto"].toString().contains("git.example.com"));
        CHECK(lt["zip"].toObject()["comment"].toString().contains("git.example.com"));
        for (const QByteArray &secret : {QByteArray("ghp_LEAKY0123456789"), QByteArray("abc123LeakyQueryValue"), QByteArray("Zq9LeakyT0kenValue123"),
                                        QByteArray("Hunter2LeakyPass")}) {
            CHECK(!dump(lt).toUtf8().contains(secret));
            const QStringList where = filesHolding(caseDir, secret);
            CHECK(where.isEmpty());
            if (!where.isEmpty()) std::printf("  %s found in %s\n", secret.constData(), qPrintable(where.join(", ")));
        }
    }

    // --- archives made to break extraction and reports ---
    {
        // APK-1: entries that share data (central records pointing at one local header, as zip bombs do) are refused,
        // and what one call writes is capped (max_bytes), with where to go on
        QList<ZipItem> bomb{ZipItem{"AndroidManifest.xml", QByteArray("\x03\x00\x08\x00", 4) + QByteArray(12, '\0')}, ZipItem{"assets/core.bin", QByteArray(4096, 'Z')}};
        for (int i = 0; i < 40; ++i) bomb << ZipItem{"assets/copy" + QByteArray::number(i) + ".bin", {}, 1};
        write(tmp + "/bomb.apk", makeZip(bomb));
        const Apk::ZipDirectory bd = Apk::readZipDirectory(tmp + "/bomb.apk");
        int flagged = 0;
        for (const Apk::ZipEntry &e : bd.entries) flagged += !e.problem.isEmpty();
        CHECK(flagged >= 40);
        const QJsonObject bx = OK(call("apk.extract", {{"evidence", tmp + "/bomb.apk"}, {"entries", QJsonArray{"assets/*"}}}, ctx));
        CHECK(bx["extracted_count"].toInt() <= 1);
        CHECK(bx["refused_count"].toInt() >= 40);
        CHECK(item(bx["refused"], 0)["reason"].toString().contains("overlap") || item(bx["refused"], 0)["reason"].toString().contains("inside"));
        const QJsonObject bt = OK(call("apk.triage", {{"evidence", bx["evidence"].toString()}}, ctx));
        CHECK(dump(fullRecord(bt)["zip"].toObject()["anomalies"]).contains("overlapping entries share data"));

        QList<ZipItem> three{ZipItem{"AndroidManifest.xml", QByteArray("\x03\x00\x08\x00", 4) + QByteArray(12, '\0')}};
        for (int i = 0; i < 3; ++i) three << ZipItem{"assets/part" + QByteArray::number(i) + ".bin", QByteArray(1000, char('a' + i))};
        write(tmp + "/three.apk", makeZip(three));
        const QJsonObject capx = OK(call("apk.extract", {{"evidence", tmp + "/three.apk"}, {"entries", "assets/*.bin"}, {"max_bytes", 1500}}, ctx));
        CHECK(capx["extracted_count"].toInt() == 1);
        CHECK(capx["bytes_written"].toInt() == 1000);
        CHECK(capx["remaining"].toInt() == 2);
        CHECK(capx["next"].toString().contains("max_bytes=1500") && capx["next"].toString().contains("start=1"));
        const QJsonObject capListing = QJsonDocument::fromJson(readAll(capx["listing"].toString())).object();
        CHECK(capListing["stopped"].toObject()["reason"].toString().contains("max_bytes"));
        CHECK(OK(call("apk.extract", {{"evidence", capx["evidence"].toString()}, {"entries", "assets/*.bin"}, {"start", 1}}, ctx))["extracted_count"].toInt() == 2);
        CHECK_FAILS(call("apk.extract", {{"evidence", capx["evidence"].toString()}, {"entries", "assets/*.bin"}, {"max_bytes", 0}}, ctx), "max_bytes");

        // APK-3, APK-5, APK-6, APK-7: one archive with names that try to add rows to a listing or headings to a report,
        // data hidden under a folder name, names the case keeps for itself, a long name in a 3-byte script, and an
        // entry whose CRC does not match. Every entry is reported in the listing the custody record points to.
        const QByteArray longName = "assets/" + QString(120, QChar(0x6587)).toUtf8() + ".txt";   // 120 x 3 bytes
        const QList<ZipItem> odd{ZipItem{"AndroidManifest.xml", QByteArray("\x03\x00\x08\x00", 4) + QByteArray(12, '\0')},
                                 ZipItem{"assets/line\nbreak.txt", "one"},
                                 ZipItem{"assets/tab\there.txt", "two"},
                                 ZipItem{"assets/x\n# Finding: forged\n| a | b |.txt", "three"},
                                 ZipItem{"assets/hidden/", "data under a folder name"},
                                 ZipItem{"assets/.evidence.json", "{\"id\": \"E-9999\"}"},
                                 ZipItem{"assets/ .evidence.json", "{\"id\": \"E-9998\"}"},
                                 ZipItem{"assets/evidence.json", "{}"},
                                 ZipItem{longName, "long"},
                                 ZipItem{"assets/badcrc.txt", "checked", -1, true},
                                 ZipItem{"../escape.txt", "no"}};
        write(tmp + "/odd.apk", makeZip(odd));
        const QJsonObject ot = OK(call("apk.triage", {{"evidence", tmp + "/odd.apk"}}, ctx));
        const QString oddId = ot["evidence"].toString();
        const QString tsv = QString::fromUtf8(readAll(ot["files"].toObject()["entries"].toString()));
        CHECK(tsv.split('\n', Qt::SkipEmptyParts).size() == odd.size() + 1);   // one row per entry, under the header
        for (const QString &row : tsv.split('\n', Qt::SkipEmptyParts)) CHECK(row.count('\t') == 5);
        CHECK(tsv.contains("assets/line\\nbreak.txt\t"));
        CHECK(tsv.contains("assets/tab\\there.txt\t"));
        const QString tmd = QString::fromUtf8(readAll(ot["files"].toObject()["md"].toString()));
        CHECK(!tmd.contains("\n# Finding: forged"));
        CHECK(!tmd.contains("\n| a | b |"));
        CHECK(dump(fullRecord(ot)["zip"].toObject()["anomalies"]).contains("assets/hidden/: a directory entry that holds"));
        CHECK(dump(fullRecord(ot)["zip"].toObject()["anomalies"]).contains("climbs out of the archive"));
        // "*" takes files, not a folder's hidden data; its exact name does
        const QJsonObject all = OK(call("apk.extract", {{"evidence", oddId}, {"entries", "assets/**"}}, ctx));
        CHECK(!field(all["extracted"], "entry").contains("assets/hidden/"));
        // a name with control characters is refused (it would be a file name no tool shows as it is), and listed
        CHECK(field(all["refused"], "entry").contains("assets/line\nbreak.txt"));
        CHECK(field(all["refused"], "entry").contains("assets/tab\there.txt"));
        CHECK(field(all["extracted"], "entry").contains("assets/.evidence.json"));
        CHECK(field(all["extracted"], "entry").contains("assets/ .evidence.json"));
        CHECK(field(all["extracted"], "entry").contains("assets/evidence.json"));
        CHECK(field(all["extracted"], "entry").contains(QString::fromUtf8(longName)));
        CHECK(field(all["failed"], "entry").contains("assets/badcrc.txt"));
        CHECK(item(all["failed"], 0)["error"].toString().contains("CRC-32"));
        CHECK(all["failed_count"].toInt() == 1);
        // the listing is a derived artifact of its own, sealed, and each extracted evidence names it
        CHECK_EQ(kase->derivedItem(all["derived"].toString())["status"].toString(), "sealed");
        CHECK_EQ(kase->derivedItem(all["derived"].toString())["kind"].toString(), "apk-extract");
        const QJsonObject listing = QJsonDocument::fromJson(readAll(all["listing"].toString())).object();
        CHECK(field(listing["failed"], "entry").contains("assets/badcrc.txt"));
        CHECK(listing["extracted"].toArray().size() == all["extracted_count"].toInt());
        for (const QJsonValue &v : all["extracted"].toArray()) CHECK_EQ(kase->evidenceItem(v.toObject()["id"].toString())["listing"].toString(), all["derived"].toString());
        const QString xtsv = QString::fromUtf8(readAll(kase->derivedDir(all["derived"].toString()) + "/extract.tsv"));
        for (const QString &row : xtsv.split('\n', Qt::SkipEmptyParts)) CHECK(row.count('\t') == 2);
        CHECK(xtsv.contains("refused\tassets/line\\nbreak.txt\tcontrol characters"));
        CHECK(xtsv.contains("refused\tassets/x\\n# Finding: forged\\n| a | b |.txt\t"));
        CHECK(xtsv.contains("failed\tassets/badcrc.txt\t"));
        const QJsonObject refusedListing = OK(call("apk.extract", {{"evidence", oddId}, {"entries", "*.txt"}}, ctx));
        CHECK(field(refusedListing["refused"], "entry").contains("../escape.txt"));
        CHECK(field(QJsonDocument::fromJson(readAll(refusedListing["listing"].toString())).object()["refused"], "entry").contains("../escape.txt"));
        const QJsonObject hidden = OK(call("apk.extract", {{"evidence", oddId}, {"entries", "assets/hidden/"}}, ctx));
        CHECK(hidden["extracted_count"].toInt() == 1);
        CHECK(item(hidden["extracted"], 0)["directory_entry"].toBool());
        const QString hiddenId = item(hidden["extracted"], 0)["id"].toString();
        CHECK(readAll(kase->evidenceFile(hiddenId)) == "data under a folder name");
        CHECK(kase->evidenceItem(hiddenId)["directory_entry"].toBool());
        // names the case keeps for itself are stored under other names, and the case still verifies
        for (const QJsonValue &v : all["extracted"].toArray()) {
            const QString file = QFileInfo(kase->evidenceFile(v.toObject()["id"].toString())).fileName();
            CHECK(file != ".evidence.json" && file != "evidence.json");
            CHECK(file.toUtf8().size() <= 180);
        }
        CHECK(kase->verify()["ok"].toBool());
    }

    // --- nebula's own decode: what apk.manifest and apk.strings read without apktool ---
    {
        const QJsonObject mn = OK(call("apk.manifest", {{"evidence", decodable}}, ctx));
        CHECK_EQ(mn["package"].toString(), "com.example.decodable");
        CHECK(mn["decoder"].toString().startsWith("nebula's own decode"));
        CHECK(mn["decoder_note"].toString().contains("apktool is not installed"));
        const QJsonObject dec = kase->derivedItem(mn["decoded_from"].toString());
        CHECK_EQ(dec["kind"].toString(), "apk-decode");
        CHECK_EQ(dec["status"].toString(), "sealed");
        CHECK_EQ(dec["tool"].toString(), "nebula");
        CHECK(dec.contains("tool_build"));
        CHECK(readAll(mn["files"].toObject()["md"].toString()).contains("nebula's own decode was read: apktool is not installed"));
        CHECK(!readAll(mn["files"].toObject()["json"].toString()).contains("Zq9DecodableTok3n"));
        CHECK(OK(call("apk.manifest", {{"evidence", mn["evidence"].toString()}}, ctx))["reused"].toBool());
        // asked for directly, the same decode is reused
        const QJsonObject nd = OK(call("apk.decode", {{"evidence", mn["evidence"].toString()}, {"decoder", "nebula"}}, ctx));
        CHECK(nd["reused"].toBool());
        CHECK_EQ(nd["derived"].toString(), mn["decoded_from"].toString());
        CHECK(nd["dir"].toString().endsWith("-apk-decode/decoded"));
        CHECK(QFile::exists(nd["dir"].toString() + "/dex/classes.dex.txt"));
        CHECK_THROWS(call("apk.decode", {{"evidence", mn["evidence"].toString()}, {"decoder", "jadx"}}, ctx), "decoder is apktool");

        const QJsonObject sn = OK(call("apk.strings", {{"evidence", mn["evidence"].toString()}}, ctx));
        CHECK(sn["code_source"].toString().startsWith("DEX string tables in " + mn["decoded_from"].toString()));
        CHECK(sn["resources_source"].toString().contains("nebula's own decode"));
        CHECK(sn["note"].toString().contains("libraries=false cannot leave them out"));
        bool dexLine = false, asset = false, unknown = false, raw = false;
        const QStringList dexLines = QString::fromUtf8(readAll(nd["dir"].toString() + "/dex/classes.dex.txt")).split('\n');
        for (const QJsonValue &v : fullRecord(sn)["hits"].toArray()) {
            const QJsonObject h = v.toObject();
            if (h["value"].toString() == "https://code.example.com/api/v1/login" && h["file"].toString().endsWith("dex/classes.dex.txt"))
                dexLine = h["line"].toInt() == dexLines.indexOf("https://code.example.com/api/v1/login") + 1;
            if (h["file"].toString() == mn["evidence"].toString() + "!/assets/config.json" && h["rule"].toString() == "aws-access-key") asset = true;
            if (h["file"].toString() == mn["evidence"].toString() + "!/kotlin/collections.kotlin_builtins") unknown = true;
            if (h["file"].toString().endsWith("res/raw/endpoints.txt")) raw = true;
        }
        CHECK(dexLine);
        CHECK(asset);
        CHECK(unknown);
        CHECK(raw);
        const QStringList rulesN = field(sn["secrets"], "rule");
        CHECK(rulesN.contains("aws-access-key"));
        CHECK(rulesN.contains("resource-secret"));
        for (const char *secret : {"AKIACODEEXAMPLE00001", "AKIADECODABLE0000001", "s3cr3tDecodableValue9876xyz", "AIzaSyDECODABLE"}) {
            CHECK(!dump(sn).contains(secret));
            CHECK(!readAll(sn["files"].toObject()["json"].toString()).contains(secret));
            CHECK(!readAll(sn["files"].toObject()["md"].toString()).contains(secret));
        }
        CHECK(!find(sn["hosts"], "host", "api.example.com").isEmpty());
        CHECK(find(sn["hosts"], "host", "api.example.com")["in_scope"].toBool());
        CHECK(OK(call("apk.strings", {{"evidence", mn["evidence"].toString()}}, ctx))["reused"].toBool());
    }

    // a damaged APK with no second reader: refused before anything is made
    write(tmp + "/trunc.apk", readAll(sample).left(3000));
    const int derivedBefore = int(kase->derived().size());
    CHECK_THROWS(call("apk.triage", {{"evidence", tmp + "/trunc.apk"}}, ctx), "unzip, a second reader, is not installed");
    CHECK(kase->derived().size() == derivedBefore);
    CHECK_THROWS(call("apk.decode", {{"evidence", "E-0001"}}, ctx), "apktool is not installed");
    CHECK_THROWS(call("apk.decompile", {{"evidence", "E-0001"}}, ctx), "jadx is not installed");
    CHECK(countDerived(*kase, "open") == 0);
    CHECK(kase->derived().size() == derivedBefore);
    // without apktool the manifest is read by nebula's own decode; sample.apk's manifest is no binary XML, so that
    // decode fails, and is kept as a failed attempt
    CHECK_FAILS(call("apk.manifest", {{"evidence", "E-0001"}}, ctx), "apktool is not installed, and nebula's own decode failed too");
    CHECK(kase->derived().size() == derivedBefore + 1);
    CHECK_EQ(kase->derived().last().toObject()["kind"].toString(), "apk-decode");
    CHECK_EQ(kase->derived().last().toObject()["status"].toString(), "failed");
    CHECK(countDerived(*kase, "open") == 0);

    // --- with stand-ins for aapt2, apksigner, apktool, jadx and unzip ---
    if (Platform::isWindows || python.isEmpty()) {
        std::printf("skip: the tool stand-ins need python3 and a POSIX system\n");
    } else {
        const QString fakes = tmp + "/fakes";
        QDir().mkpath(fakes);
        QJsonObject toolsCfg;
        for (const char *tool : {"aapt2", "apksigner", "apktool", "jadx", "unzip"}) {
            QByteArray script = readAll(fixtures + "/fake_" + tool + ".py");
            script = "#!" + python.toUtf8() + script.mid(script.indexOf('\n'));
            const QString path = fakes + "/" + tool;
            write(path, script);
            QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
            toolsCfg[tool] = path;
        }
        const auto configure = [&](const QJsonObject &cfg) { write(Paths::configDir() + "/forensics.json", QJsonDocument(QJsonObject{{"tools", cfg}}).toJson()); };
        configure(toolsCfg);
        qputenv("FAKE_APK_FIXTURES", fixtures.toUtf8());
        qputenv("FAKE_TOOL_LOG", (tmp + "/tools.log").toUtf8());

        const auto executable = [&](const QString &name, const QByteArray &script) {
            write(fakes + "/" + name, script);
            QFile::setPermissions(fakes + "/" + name, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
            return fakes + "/" + name;
        };

        // aapt2 and apksigner were missing when E-0001 was triaged: now that they are there, that triage is not reused
        const QJsonObject t2 = OK(call("apk.triage", {{"evidence", "E-0001"}}, ctx));
        CHECK(!t2["reused"].toBool());
        const QJsonObject id = t2["identity"].toObject();
        CHECK_EQ(id["package"].toString(), "com.example.app");
        CHECK_EQ(id["target_sdk"].toString(), "30");
        CHECK(id["debuggable"].toBool());
        const QJsonObject sg = t2["signing"].toObject();
        CHECK(sg["verified"].toBool());
        CHECK(sg["debug_certificate"].toBool());
        CHECK(sg["schemes"].toObject()["v3"].toBool());
        CHECK_EQ(item(sg["signers"], 0)["sha256"].toString(), "2f1c0e1d7a3b4c5d6e7f8091a2b3c4d5e6f708192a3b4c5d6e7f8091a2b3c4d5");
        CHECK(QFile::exists(kase->derivedDir(t2["derived"].toString()) + "/aapt2.stdout.txt"));
        CHECK(dump(kase->custody(0)).contains("\"tool\":\"apksigner\""));
        CHECK_EQ(OK(call("apk.triage", {{"evidence", "E-0001"}}, ctx))["derived"].toString(), t2["derived"].toString());
        // a tool that is there but cannot run (its version query fails: a wrapper whose jar is gone) is reported as
        // such; the triage made meanwhile is reused while it still cannot run, and not once it can (then the older
        // one made with every tool is)
        QJsonObject deadCfg = toolsCfg;
        deadCfg["aapt2"] = executable("dead_aapt2", "#!/bin/sh\necho 'Error: Unable to access jarfile /opt/aapt2.jar' >&2\nexit 1\n");
        configure(deadCfg);
        const QJsonObject t3 = OK(call("apk.triage", {{"evidence", "E-0001"}, {"force", true}}, ctx));
        CHECK(t3["identity"].toString().startsWith("not checked (" + fakes + "/dead_aapt2 cannot run"));
        CHECK(t3["identity"].toString().contains("reinstall aapt2: "));
        CHECK(t3["signing"].toObject()["verified"].toBool());
        CHECK_EQ(kase->derivedItem(t3["derived"].toString())["tools_unavailable"].toObject()["aapt2"].toString(), "broken");
        CHECK_EQ(OK(call("apk.triage", {{"evidence", "E-0001"}}, ctx))["derived"].toString(), t3["derived"].toString());
        configure(toolsCfg);
        const QJsonObject t4 = OK(call("apk.triage", {{"evidence", "E-0001"}}, ctx));
        CHECK(t4["reused"].toBool());
        CHECK_EQ(t4["derived"].toString(), t2["derived"].toString());
        CHECK_EQ(t4["identity"].toObject()["package"].toString(), "com.example.app");

        // apktool: decoded once, reused after; a decode with smali serves a request without it
        const QJsonObject d = OK(call("apk.decode", {{"evidence", "E-0001"}}, ctx));
        CHECK(d["dir"].toString().endsWith("-apktool/apktool"));
        CHECK(d["counts"].toObject()["smali_files"].toInt() == 2);
        CHECK(d["counts"].toObject()["manifest"].toBool());
        CHECK(!d["reused"].toBool());
        CHECK(readAll(tmp + "/tools.log").contains("apktool d -f -o "));
        CHECK(OK(call("apk.decode", {{"evidence", "E-0001"}}, ctx))["reused"].toBool());
        CHECK(OK(call("apk.decode", {{"evidence", "E-0001"}, {"smali", false}}, ctx))["reused"].toBool());

        // a tool that cannot run at all is reported before anything is begun: no artifact, a failure in custody
        QJsonObject brokenCfg = toolsCfg;
        brokenCfg["apktool"] = executable("dead_apktool", "#!/bin/sh\necho 'Error: Unable to access jarfile /opt/apktool.jar' >&2\nexit 1\n");
        configure(brokenCfg);
        int derivedCount = int(kase->derived().size());
        CHECK_FAILS(call("apk.decode", {{"evidence", "E-0001"}, {"force", true}}, ctx), "dead_apktool cannot run: its version query (--version) exited with code 1");
        CHECK(kase->derived().size() == derivedCount);
        CHECK_EQ(lastCustody(*kase)["details"].toObject()["outcome"].toString(), "error");
        // apk.manifest does not need it: it reads nebula's own decode, and says apktool cannot run
        const QJsonObject deadManifest = OK(call("apk.manifest", {{"evidence", decodable}, {"force", true}}, ctx));
        CHECK_EQ(deadManifest["package"].toString(), "com.example.decodable");
        CHECK(deadManifest["decoder_note"].toString().contains("apktool is installed but cannot run"));
        CHECK(!dump(deadManifest).contains("/opt/apktool.jar"));
        // a tool that runs but fails leaves a failed artifact (Case::failDerived) that keeps its output and that nothing reuses
        brokenCfg["apktool"] = executable("broken_apktool", "#!/bin/sh\nif [ \"$1\" = --version ]; then echo 2.9.3-broken; exit 0; fi\n"
                                                            "echo 'Exception in thread main' >&2\nexit 3\n");
        configure(brokenCfg);
        CHECK_FAILS(call("apk.decode", {{"evidence", "E-0001"}, {"force", true}}, ctx), "is recorded in D-");
        configure(toolsCfg);
        const QJsonObject failedDecode = kase->derived().last().toObject();
        CHECK_EQ(failedDecode["status"].toString(), "failed");
        CHECK(failedDecode["failed"].toBool());
        CHECK(failedDecode["reason"].toString().contains("apktool did not decode E-0001 (exit 3)"));
        CHECK_EQ(failedDecode["tool_version"].toString(), "2.9.3-broken");
        CHECK(QFile::exists(kase->derivedDir(failedDecode["id"].toString()) + "/apktool.stderr.txt"));
        // a manifest left as a link is no decoded manifest: failed too, and never read
        qputenv("FAKE_APKTOOL_MANIFEST_LINK", (QDir(fixtures).absolutePath() + "/decoded/AndroidManifest.xml").toUtf8());
        CHECK_FAILS(call("apk.decode", {{"evidence", "E-0001"}, {"force", true}}, ctx), "its AndroidManifest.xml is not a regular file");
        qunsetenv("FAKE_APKTOOL_MANIFEST_LINK");
        CHECK_EQ(kase->derived().last().toObject()["status"].toString(), "failed");
        CHECK_EQ(kase->latestDerived("apktool", "E-0001")["id"].toString(), d["derived"].toString());
        CHECK(OK(call("apk.decode", {{"evidence", "E-0001"}}, ctx))["reused"].toBool());

        // APK-4: an apktool that writes part of a decode and exits with an error leaves a failed artifact, never a
        // sealed decode; apk.manifest then reads nebula's own decode and says why, without running apktool again until
        // apk.decode force=true asks for it. The record names no folder outside the case (the jar's, in the trace).
        qputenv("FAKE_APKTOOL_EXIT", "2");
        CHECK_FAILS(call("apk.decode", {{"evidence", decodable}}, ctx), "apktool exited with code 2");
        qunsetenv("FAKE_APKTOOL_EXIT");
        const QJsonObject partial = kase->derived().last().toObject();
        CHECK_EQ(partial["kind"].toString(), "apktool");
        CHECK_EQ(partial["status"].toString(), "failed");
        CHECK(partial["exit"].toInt() == 2);
        CHECK(partial["reason"].toString().contains("Could not decode arsc file"));
        CHECK(!partial["reason"].toString().contains("/home/someone"));
        CHECK(!readAll(caseDir + "/custody.log").contains("/home/someone"));
        CHECK(QFile::exists(kase->derivedDir(partial["id"].toString()) + "/apktool/AndroidManifest.xml"));   // what it wrote stays
        CHECK(kase->latestDerived("apktool", partial["inputs"].toArray().at(0).toString()).isEmpty());
        const QByteArray logBefore = readAll(tmp + "/tools.log");
        const QJsonObject afterPartial = OK(call("apk.manifest", {{"evidence", decodable}, {"force", true}}, ctx));
        CHECK(afterPartial["decoder"].toString().startsWith("nebula's own decode"));
        CHECK(afterPartial["decoder_note"].toString().contains("failed on this APK (" + partial["id"].toString() + ")"));
        CHECK_EQ(afterPartial["package"].toString(), "com.example.decodable");
        CHECK(readAll(tmp + "/tools.log") == logBefore);
        const QJsonObject cleanDecode = OK(call("apk.decode", {{"evidence", decodable}, {"force", true}}, ctx));
        CHECK(!cleanDecode["reused"].toBool());
        const QJsonObject fromClean = OK(call("apk.manifest", {{"evidence", decodable}}, ctx));
        CHECK_EQ(fromClean["decoded_from"].toString(), cleanDecode["derived"].toString());
        CHECK_EQ(fromClean["decoder"].toString(), "apktool 2.9.3-fake");
        CHECK(!fromClean.contains("decoder_note"));

        // an older artifact made the way a call asks for is reused, one made another way is not: a decode without
        // smali is new, and the older one with smali still serves a request for smali
        const QJsonObject dn = OK(call("apk.decode", {{"evidence", "E-0001"}, {"smali", false}, {"force", true}}, ctx));
        CHECK(!dn["reused"].toBool());
        CHECK(!dn["smali"].toBool());
        CHECK(dn["counts"].toObject()["smali_files"].toInt() == 0);
        QJsonObject again = OK(call("apk.decode", {{"evidence", "E-0001"}}, ctx));
        CHECK(again["reused"].toBool());
        CHECK_EQ(again["derived"].toString(), d["derived"].toString());
        again = OK(call("apk.decode", {{"evidence", "E-0001"}, {"smali", false}}, ctx));
        CHECK(again["reused"].toBool());
        CHECK_EQ(again["derived"].toString(), dn["derived"].toString());

        // the manifest is read from the newest decode
        const QJsonObject m = OK(call("apk.manifest", {{"evidence", "E-0001"}}, ctx));
        CHECK(!m["reused"].toBool());
        CHECK_EQ(m["decoded_from"].toString(), dn["derived"].toString());
        CHECK_EQ(m["package"].toString(), "com.example.app");
        CHECK(m["observations"].toArray().size() >= 10);
        CHECK(m["counts"].toObject()["exported"].toInt() >= 6);
        CHECK(QFile::exists(m["files"].toObject()["md"].toString()));
        CHECK(OK(call("apk.manifest", {{"evidence", "E-0001"}}, ctx))["reused"].toBool());
        CHECK(!readAll(m["files"].toObject()["json"].toString()).contains("AIzaSyMANIFEST-key"));
        CHECK(!readAll(m["files"].toObject()["md"].toString()).isEmpty());

        // strings from resources, assets and smali (no jadx output yet): from the decode with smali, not the newer one without
        const QJsonObject s = OK(call("apk.strings", {{"evidence", "E-0001"}}, ctx));
        CHECK(s["code_source"].toString().startsWith("smali in " + d["derived"].toString()));
        CHECK(field(s["inputs"], {}).contains(d["derived"].toString()));
        const QJsonObject api = find(s["hosts"], "host", "api.example.com");
        CHECK(api["in_scope"].toBool());
        CHECK(!find(s["hosts"], "host", "collect.tracker-example.net")["in_scope"].toBool());
        CHECK(!find(s["hosts"], "host", "collect.tracker-example.net").isEmpty());
        CHECK(!find(s["hosts"], "host", "10.20.30.40").isEmpty());
        bool lineFound = false;
        for (const QJsonValue &v : s["hits"].toArray()) {
            const QJsonObject h = v.toObject();
            if (h["value"].toString() == "https://api.example.com/v1/" && h["file"].toString().endsWith("res/values/strings.xml")) lineFound = h["line"].toInt() == 4;
        }
        CHECK(lineFound);
        const QStringList rules = field(s["secrets"], "rule");
        CHECK(rules.contains("google-api-key"));
        CHECK(rules.contains("resource-secret"));
        CHECK(!dump(s).contains("AIzaSyFAKE-test-key-0123456789abcdefghi"));
        CHECK(!dump(s).contains("q8ZxT2mN5vR1wL7pK3sY9dF4"));
        const QByteArray stringsJson = readAll(s["files"].toObject()["json"].toString()) + readAll(s["files"].toObject()["md"].toString());
        CHECK(!stringsJson.isEmpty() && !stringsJson.contains("q8ZxT2mN5vR1wL7pK3sY9dF4") && !stringsJson.contains("AIzaSyFAKE-test-key"));
        // lab#3: what apk.strings masked is in the case's register, as found in evidence (fingerprint and length only)
        {
            Patterns::KeyScope key(kase->secretKey());
            const QByteArray reg = readAll(kase->path(".nebula/register"));
            CHECK(reg.contains((Patterns::fingerprint("q8ZxT2mN5vR1wL7pK3sY9dF4") + " 24 found").toLatin1()));
            CHECK(!reg.contains("q8ZxT2mN5vR1wL7pK3sY9dF4"));
        }
        CHECK(!dump(s).contains("square.github.io"));   // a library's own URL
        CHECK(s["note"].toString().contains("skipped"));
        CHECK(OK(call("apk.strings", {{"evidence", "E-0001"}}, ctx))["reused"].toBool());
        // in_scope stands on the scope: a result made under another scope is not reused, and the older one made under
        // this scope is again once the scope is back
        kase->patchScope({{"add_hosts", "*.tracker-example.net"}}, "lead");
        const QJsonObject sScope = OK(call("apk.strings", {{"evidence", "E-0001"}}, ctx));
        CHECK(!sScope["reused"].toBool());
        CHECK(find(sScope["hosts"], "host", "collect.tracker-example.net")["in_scope"].toBool());
        CHECK(field(kase->derivedItem(sScope["derived"].toString())["scope_hosts"], {}).contains("*.tracker-example.net"));
        kase->patchScope({{"remove_hosts", "*.tracker-example.net"}}, "lead");
        const QJsonObject sBack = OK(call("apk.strings", {{"evidence", "E-0001"}}, ctx));
        CHECK(sBack["reused"].toBool());
        CHECK_EQ(sBack["derived"].toString(), s["derived"].toString());
        CHECK(!find(sBack["hosts"], "host", "collect.tracker-example.net")["in_scope"].toBool());
        // secrets carry the case-keyed fingerprint, never a plain hash: not in the result, the files or the custody log
        static const QRegularExpression fp16("^[0-9a-f]{16}$");
        QString resourceFp;
        int googleKeyHits = 0;
        for (const QJsonValue &v : s["secrets"].toArray()) {
            const QJsonObject h = v.toObject();
            CHECK(!h.contains("sha256"));
            CHECK(fp16.match(h["fingerprint"].toString()).hasMatch());
            if (h["rule"].toString() == "resource-secret") {
                resourceFp = h["fingerprint"].toString();
                CHECK(h["line"].toInt() == 7);
                CHECK(h["column"].toInt() == 34);   // where the value starts in its line
            }
            if (h["file"].toString().endsWith("res/values/strings.xml") && h["line"].toInt() == 6) ++googleKeyHits;
        }
        CHECK(googleKeyHits == 1);   // found by the text rules and by its resource name: reported once
        CHECK(!resourceFp.isEmpty());
        for (const char *secret : {"q8ZxT2mN5vR1wL7pK3sY9dF4", "AIzaSyFAKE-test-key-0123456789abcdefghi", "AIzaSyMANIFEST-key-0123456789abcdefghij"}) {
            const QString plain = sha256Hex(QByteArray(secret));
            CHECK(!resourceFp.isEmpty() && !plain.startsWith(resourceFp));
            const QStringList where = filesHolding(caseDir, plain.toUtf8()) + filesHolding(caseDir, plain.left(16).toUtf8());
            CHECK(where.isEmpty());
            if (!where.isEmpty()) std::printf("  sha256 of %s found in %s\n", secret, qPrintable(where.join(", ")));
        }

        // links a decoder left in its output lead outside the case: nothing is read through them, whether a link is a
        // file, a folder inside the output or a whole folder apk reads (unknown/). The case records them as links.
        const QString outside = tmp + "/outside";
        write(outside + "/notes.txt", "https://outside-host.invalid/notes AKIAOUTSIDE0LINKED00\n");
        write(outside + "/Leak.smali", "const-string v0, \"https://outside-smali.invalid/x\"\n");
        write(outside + "/Leak.java", "class Leak { String u = \"https://outside-java.invalid/x\"; }\n");
        const auto outsideSeen = [](const QJsonObject &r) {
            const QByteArray seen = dump(r).toUtf8() + readAll(r["files"].toObject()["json"].toString()) + readAll(r["files"].toObject()["hosts"].toString());
            return seen.contains("outside-host.invalid") || seen.contains("outside-smali.invalid") || seen.contains("outside-java.invalid") ||
                   seen.contains("AKIAOUTSIDE");
        };
        {
            qputenv("FAKE_APKTOOL_LINK_TO", outside.toUtf8());
            const QJsonObject dl = OK(call("apk.decode", {{"evidence", "E-0001"}, {"force", true}}, ctx));
            qunsetenv("FAKE_APKTOOL_LINK_TO");
            CHECK(QFileInfo(dl["dir"].toString() + "/res/raw/linked.txt").isSymLink());
            CHECK(QFileInfo(dl["dir"].toString() + "/smali_classes9").isSymLink());
            CHECK(QFileInfo(dl["dir"].toString() + "/unknown").isSymLink());
            CHECK(dl["counts"].toObject()["files"].toInt() == d["counts"].toObject()["files"].toInt());   // links are not files
            CHECK(dl["counts"].toObject()["unknown"].toInt() == 0);
            CHECK(kase->derivedItem(dl["derived"].toString())["links"].toInt() == 4);
            CHECK(readAll(kase->derivedDir(dl["derived"].toString()) + "/MANIFEST.sha256").contains("# link \"apktool/unknown\" -> "));
            const QJsonObject sl = OK(call("apk.strings", {{"evidence", "E-0001"}}, ctx));
            CHECK(!sl["reused"].toBool());
            CHECK(sl["code_source"].toString().contains(dl["derived"].toString()));
            CHECK(!outsideSeen(sl));
            CHECK(!find(sl["hosts"], "host", "api.example.com").isEmpty());   // the real files are still read
            const QJsonObject ml = OK(call("apk.manifest", {{"evidence", "E-0001"}}, ctx));
            CHECK(!ml["reused"].toBool());   // a newer decode: a new reading
            CHECK_EQ(ml["decoded_from"].toString(), dl["derived"].toString());
            CHECK_EQ(ml["package"].toString(), "com.example.app");
        }

        // jadx
        const QJsonObject j = OK(call("apk.decompile", {{"evidence", "E-0001"}}, ctx));
        CHECK(j["java_files"].toInt() == 3);
        CHECK(j["errors"].toInt() == 2);
        CHECK(find(j["packages"], "package", "com.example")["java_files"].toInt() == 2);
        CHECK(readAll(tmp + "/tools.log").contains("--show-bad-code"));
        CHECK(OK(call("apk.decompile", {{"evidence", "E-0001"}}, ctx))["reused"].toBool());
        // a jadx that cannot run is reported before anything is begun; one that runs and writes no sources fails, and
        // the good decompilation is still the one reused
        brokenCfg = toolsCfg;
        brokenCfg["jadx"] = executable("dead_jadx", "#!/bin/sh\necho 'Error: Could not find or load main class jadx.cli.JadxCLI' >&2\nexit 1\n");
        configure(brokenCfg);
        derivedCount = int(kase->derived().size());
        CHECK_FAILS(call("apk.decompile", {{"evidence", "E-0001"}, {"force", true}}, ctx), "dead_jadx cannot run");
        CHECK(kase->derived().size() == derivedCount);
        brokenCfg["jadx"] = executable("broken_jadx", "#!/bin/sh\nif [ \"$1\" = --version ]; then echo 1.5.1-broken; exit 0; fi\n"
                                                      "echo 'ERROR - java.lang.OutOfMemoryError' >&2\nexit 1\n");
        configure(brokenCfg);
        CHECK_FAILS(call("apk.decompile", {{"evidence", "E-0001"}, {"force", true}}, ctx), "jadx produced no Java sources for E-0001");
        configure(toolsCfg);
        CHECK_EQ(kase->derived().last().toObject()["status"].toString(), "failed");
        again = OK(call("apk.decompile", {{"evidence", "E-0001"}}, ctx));
        CHECK(again["reused"].toBool());
        CHECK_EQ(again["derived"].toString(), j["derived"].toString());
        // --deobf is another decompilation (this one with a folder link among its sources, which is not counted or
        // read); the one without it is still the one a call without it reuses
        qputenv("FAKE_JADX_LINK_TO", outside.toUtf8());
        const QJsonObject jd = OK(call("apk.decompile", {{"evidence", "E-0001"}, {"deobf", true}}, ctx));
        qunsetenv("FAKE_JADX_LINK_TO");
        CHECK(!jd["reused"].toBool());
        CHECK(jd["deobf"].toBool());
        CHECK(jd["java_files"].toInt() == 3);
        CHECK(readAll(tmp + "/tools.log").contains("--deobf"));
        CHECK(QFileInfo(jd["sources"].toString() + "/linked").isSymLink());
        again = OK(call("apk.decompile", {{"evidence", "E-0001"}}, ctx));
        CHECK(again["reused"].toBool());
        CHECK_EQ(again["derived"].toString(), j["derived"].toString());
        again = OK(call("apk.decompile", {{"evidence", "E-0001"}, {"deobf", true}}, ctx));
        CHECK(again["reused"].toBool());
        CHECK_EQ(again["derived"].toString(), jd["derived"].toString());

        // strings again: the new jadx output makes it a new examination, now over Java sources (the newest decompilation)
        const QJsonObject s2 = OK(call("apk.strings", {{"evidence", "E-0001"}}, ctx));
        CHECK(!s2["reused"].toBool());
        CHECK(s2["code_source"].toString().startsWith("jadx " + jd["derived"].toString()));
        CHECK(!outsideSeen(s2));
        bool aws = false, endpoint = false;
        for (const QJsonValue &v : s2["hits"].toArray()) {
            const QJsonObject h = v.toObject();
            if (h["rule"].toString() == "aws-access-key" && h["file"].toString().endsWith("MainActivity.java") && h["line"].toInt() == 5) aws = true;
            if (h["kind"].toString() == "endpoint" && h["value"].toString() == "/api/v1/users/") endpoint = true;
        }
        CHECK(aws);
        CHECK(endpoint);
        CHECK(!dump(s2).contains("AKIAIOSFODNN7EXAMPLE"));
        // the case's key makes the same value the same fingerprint in every call of the case
        bool sameFp = false;
        for (const QJsonValue &v : s2["secrets"].toArray()) sameFp |= v.toObject()["rule"].toString() == "resource-secret" && v.toObject()["fingerprint"].toString() == resourceFp;
        CHECK(sameFp);
        // other options make another examination; an older one made with the options asked for is reused, and
        // force=true does the work again whatever there is
        const QJsonObject sLib = OK(call("apk.strings", {{"evidence", "E-0001"}, {"libraries", true}}, ctx));
        CHECK(!sLib["reused"].toBool());
        CHECK(dump(sLib).contains("square.github.io"));
        QJsonObject sAgain = OK(call("apk.strings", {{"evidence", "E-0001"}}, ctx));
        CHECK(sAgain["reused"].toBool());
        CHECK_EQ(sAgain["derived"].toString(), s2["derived"].toString());
        sAgain = OK(call("apk.strings", {{"evidence", "E-0001"}, {"libraries", true}}, ctx));
        CHECK(sAgain["reused"].toBool());
        CHECK_EQ(sAgain["derived"].toString(), sLib["derived"].toString());
        const QJsonObject sMax = OK(call("apk.strings", {{"evidence", "E-0001"}, {"max_files", 3}}, ctx));
        CHECK(!sMax["reused"].toBool());
        CHECK(sMax["limits"].toObject()["files_not_read"].toInt() > 0);
        const QJsonObject sForced = OK(call("apk.strings", {{"evidence", "E-0001"}, {"force", true}}, ctx));
        CHECK(!sForced["reused"].toBool());
        CHECK(sForced["derived"].toString() != s2["derived"].toString());
        CHECK_EQ(OK(call("apk.strings", {{"evidence", "E-0001"}}, ctx))["derived"].toString(), sForced["derived"].toString());

        // the second reader: unzip lists what the nebula reader refuses
        const QJsonObject tu = OK(call("apk.triage", {{"evidence", tmp + "/trunc.apk"}}, ctx));
        CHECK(tu["zip"].toObject()["reader"].toString().startsWith("unzip -Z1"));
        CHECK_EQ(item(fullRecord(tu)["dex"], 0)["version"].toString(), "038");
        CHECK(field(tu["frameworks"], "name").contains("Flutter"));
    }

    // every artifact is sealed (or failed, kept as it is) and the case verifies end to end; no credential reached the custody log
    CHECK(countDerived(*kase, "open") == 0);
    for (const char *secret : {"q8ZxT2mN5vR1wL7pK3sY9dF4", "AIzaSyFAKE-test-key", "AKIAIOSFODNN7EXAMPLE", "Hunter2LeakyPass", "ghp_LEAKY"})
        CHECK(!readAll(caseDir + "/custody.log").contains(secret));
    const QJsonObject v = kase->verify();
    CHECK(v["ok"].toBool());
    if (!v["ok"].toBool()) std::printf("%s\n", qPrintable(dump(v)));

    std::printf(failures ? "%d failure(s)\n" : "ok\n", failures);
    return failures ? 1 : 0;
}
