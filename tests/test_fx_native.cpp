#include "forensics/case.h"
#include "forensics/fx.h"
#include "forensics/native.h"
#include "forensics/patterns.h"
#include "forensics/runner.h"
#include "paths.h"
#include "testenv.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRandomGenerator>
#include <QStandardPaths>
#include <QSysInfo>
#include <QTemporaryDir>
#include <cmath>
#include <cstdio>
#include <cstring>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)
#define CHECK_EQ(a, b) do { const QString _a = (a), _b = (b); if (_a != _b) { std::printf("FAIL %s:%d  [%s] != [%s]\n", __FILE__, __LINE__, qPrintable(_a), qPrintable(_b)); ++failures; } } while (0)
#define CHECK_THROWS(expr, needle) do { bool _t = false; try { expr; } catch (const Fx::Error &e) { _t = true; if (!e.message().contains(needle)) { std::printf("FAIL %s:%d  error [%s] lacks [%s]\n", __FILE__, __LINE__, qPrintable(e.message()), needle); ++failures; } } \
    if (!_t) { std::printf("FAIL %s:%d  %s did not throw\n", __FILE__, __LINE__, #expr); ++failures; } } while (0)

using namespace Fx;

// --- a hand-built ELF -------------------------------------------------------------------------------------------
// A small shared library (or PIE executable) written byte by byte, so the parser's answers can be checked exactly for
// both classes and both byte orders.

struct Spec {
    bool is64 = true, big = false;
    int machine = 183;       // AArch64
    bool pie = false;        // an executable with an interpreter and DF_1_PIE instead of a library
    bool hardened = true;    // non-executable stack, RELRO with BIND_NOW, canary and FORTIFY imports; else the opposite and RPATH
    bool sections = true;    // false: no section headers, as after sstrip or a packer
    QList<QByteArray> extra = {};   // more exported functions, after JNI_OnLoad
    QByteArray soname = "libnative-lib.so";
};

struct Built {
    QByteArray data;
    qsizetype shoff = 0, dynsymIndex = 0;
};

class Out {
public:
    Out(bool is64, bool big) : is64(is64), big(big) {}
    QByteArray d;
    bool is64, big;
    void put(qsizetype off, quint64 v, int w) {
        if (d.size() < off + w) d.resize(off + w, '\0');
        for (int i = 0; i < w; ++i) d[off + i] = char((v >> (8 * (big ? w - 1 - i : i))) & 0xff);
    }
    void word(qsizetype off, quint64 v) { put(off, v, is64 ? 8 : 4); }
    void bytes(qsizetype off, const QByteArray &b) {
        if (d.size() < off + b.size()) d.resize(off + b.size(), '\0');
        std::memcpy(d.data() + off, b.constData(), size_t(b.size()));
    }
    void align(int a) {
        while (d.size() % a) d.append('\0');
    }
    qsizetype add(const QByteArray &b, int a = 1) {
        align(a);
        const qsizetype off = d.size();
        d += b;
        return off;
    }
    qsizetype reserve(qsizetype n, int a) {
        align(a);
        const qsizetype off = d.size();
        d.resize(off + n, '\0');
        return off;
    }
};

struct StrTab {
    QByteArray data = QByteArray(1, '\0');
    quint32 add(const QByteArray &s) {
        const quint32 off = quint32(data.size());
        data += s;
        data += '\0';
        return off;
    }
};

static const char *kAwsKey = "AKIAIOSFODNN7EXAMPLE";

static Built buildElf(const Spec &s) {
    Out o(s.is64, s.big);
    const int W = s.is64 ? 8 : 4;
    const int ehsize = s.is64 ? 64 : 52, phent = s.is64 ? 56 : 32, shent = s.is64 ? 64 : 40, syment = s.is64 ? 24 : 16, dynent = 2 * W;
    const int nph = 4 + (s.hardened ? 1 : 0) + (s.pie ? 1 : 0);   // LOAD DYNAMIC NOTE GNU_STACK [GNU_RELRO] [INTERP]
    o.reserve(ehsize, 1);
    const qsizetype phoff = o.reserve(nph * phent, W);
    const QByteArray interpText = s.is64 ? "/system/bin/linker64" : "/system/bin/linker";
    const qsizetype interp = s.pie ? o.add(interpText + '\0') : 0;

    StrTab dynstr;
    const quint32 sLog = dynstr.add("liblog.so"), sLibc = dynstr.add("libc.so"), sSoname = dynstr.add(s.soname), sRpath = dynstr.add("/data/local/tmp");
    struct S { quint32 name; int bind, type, vis; bool defined; };
    QList<S> syms{{0, 0, 0, 0, false}};
    const auto sym = [&](const QByteArray &n, int vis, bool defined) { syms << S{dynstr.add(n), 1, 2, vis, defined}; };
    sym("Java_com_example_Native_hello", 0, true);
    sym("Java_com_example_Native_sum__II", 0, true);
    sym("JNI_OnLoad", 0, true);
    for (const QByteArray &n : s.extra) sym(n, 0, true);
    sym("hidden_helper", 2, true);   // STV_HIDDEN: not an export
    sym("memcpy", 0, false);
    sym("__android_log_print", 0, false);
    if (s.hardened) {
        sym("__stack_chk_fail", 0, false);
        sym("__memcpy_chk", 0, false);
    }
    const qsizetype dynstrOff = o.add(dynstr.data);
    const qsizetype dynsymOff = o.reserve(syms.size() * syment, W);
    const qsizetype hashSize = 4 * (3 + syms.size());   // nbucket=1, nchain, one bucket, the chain
    const qsizetype hashOff = o.reserve(hashSize, 4);
    o.put(hashOff, 1, 4);
    o.put(hashOff + 4, quint64(syms.size()), 4);
    // notes: a GNU build id (20 bytes) and Android's ident note with API level 24
    const qsizetype noteOff = o.reserve(60, 4);
    o.put(noteOff, 4, 4);
    o.put(noteOff + 4, 20, 4);
    o.put(noteOff + 8, 3, 4);
    o.bytes(noteOff + 12, QByteArray("GNU\0", 4));
    for (int i = 0; i < 20; ++i) o.put(noteOff + 16 + i, quint64(0xa0 + i), 1);
    o.put(noteOff + 36, 8, 4);
    o.put(noteOff + 40, 4, 4);
    o.put(noteOff + 44, 1, 4);
    o.bytes(noteOff + 48, QByteArray("Android\0", 8));
    o.put(noteOff + 56, 24, 4);

    QByteArray code;
    for (int i = 0; i < 256; ++i) code += char(i % 16 == 0 ? 0xd6 : i % 4);
    const qsizetype textOff = o.add(code, 16);
    QByteArray wideKey;   // the key again as UTF-16 text, as YARA's "wide" strings find it
    for (const char *p = kAwsKey; *p; ++p) wideKey += QByteArray(1, *p) + '\0';
    const QByteArray ro = QByteArray("https://api.example.com/v1/login") + '\0' + kAwsKey + '\0' + "com/example/Native" + '\0' + "(Ljava/lang/String;)V" + '\0' +
                          wideKey + QByteArray(2, '\0');
    const qsizetype roOff = o.add(ro, 16);
    QByteArray rnd(4096, '\0');
    QRandomGenerator g(42);
    for (char &c : rnd) c = char(g.bounded(256));
    const qsizetype packedOff = o.add(rnd, 16);

    QList<QPair<quint64, quint64>> dyn{{1, sLog}, {1, sLibc}};
    if (!s.pie) dyn << qMakePair(quint64(14), quint64(sSoname));
    if (!s.hardened) dyn << qMakePair(quint64(15), quint64(sRpath));
    dyn << qMakePair(quint64(5), quint64(dynstrOff)) << qMakePair(quint64(10), quint64(dynstr.data.size())) << qMakePair(quint64(6), quint64(dynsymOff))
        << qMakePair(quint64(11), quint64(syment)) << qMakePair(quint64(4), quint64(hashOff));
    dyn << qMakePair(quint64(30), quint64(s.hardened ? 0x8 : 0x4));   // DF_BIND_NOW, or DF_TEXTREL
    const quint64 flags1 = (s.hardened ? 0x1 : 0) | (s.pie ? 0x08000000 : 0);
    if (flags1) dyn << qMakePair(quint64(0x6ffffffb), flags1);
    dyn << qMakePair(quint64(0), quint64(0));
    const qsizetype dynOff = o.reserve(dyn.size() * dynent, W);
    for (int i = 0; i < dyn.size(); ++i) {
        o.word(dynOff + i * dynent, dyn[i].first);
        o.word(dynOff + i * dynent + W, dyn[i].second);
    }
    const QByteArray commentText = QByteArray("GCC: (GNU) 14.2.1") + '\0' + "Android (12470979) clang version 18.0.3" + '\0';
    const qsizetype commentOff = o.add(commentText);
    const qsizetype loadEnd = o.d.size();

    StrTab shstr;
    struct H { quint32 name, type; quint64 flags, off, size; quint32 link; quint64 align, entsize; };
    QList<H> secs{{0, 0, 0, 0, 0, 0, 0, 0}};
    const auto sec = [&](const char *n, quint32 type, quint64 flags, qsizetype off, qsizetype size, quint32 link, quint64 align, quint64 entsize) {
        secs << H{shstr.add(n), type, flags, quint64(off), quint64(size), link, align, entsize};
    };
    if (s.pie) sec(".interp", 1, 2, interp, interpText.size() + 1, 0, 1, 0);
    const quint32 dynstrIdx = quint32(secs.size());
    sec(".dynstr", 3, 2, dynstrOff, dynstr.data.size(), 0, 1, 0);
    const qsizetype dynsymIdx = secs.size();
    sec(".dynsym", 11, 2, dynsymOff, syms.size() * syment, dynstrIdx, quint64(W), quint64(syment));
    sec(".hash", 5, 2, hashOff, hashSize, quint32(dynsymIdx), 4, 4);
    sec(".note.gnu.build-id", 7, 2, noteOff, 60, 0, 4, 0);
    const int textIdx = int(secs.size());
    sec(".text", 1, 6, textOff, code.size(), 0, 16, 0);
    sec(".rodata", 1, 2, roOff, ro.size(), 0, 16, 0);
    sec(".packed", 1, 3, packedOff, rnd.size(), 0, 16, 0);
    sec(".dynamic", 6, 3, dynOff, dyn.size() * dynent, dynstrIdx, quint64(W), quint64(dynent));
    sec(".comment", 1, 0x30, commentOff, commentText.size(), 0, 1, 1);
    const quint32 shstrIdx = quint32(secs.size());
    secs << H{shstr.add(".shstrtab"), 3, 0, 0, 0, 0, 1, 0};
    const qsizetype shstrOff = o.add(shstr.data);
    secs.last().off = quint64(shstrOff);
    secs.last().size = quint64(shstr.data.size());

    for (int i = 0; i < syms.size(); ++i) {
        const S &sy = syms[i];
        const qsizetype e = dynsymOff + i * syment;
        const quint64 value = sy.defined ? quint64(textOff + 16 * i) : 0;
        const quint64 info = quint64((sy.bind << 4) | sy.type), shndx = sy.defined ? quint64(textIdx) : 0;
        if (i == 0) continue;
        o.put(e, sy.name, 4);
        if (s.is64) {
            o.put(e + 4, info, 1), o.put(e + 5, quint64(sy.vis), 1), o.put(e + 6, shndx, 2), o.put(e + 8, value, 8), o.put(e + 16, 16, 8);
        } else {
            o.put(e + 4, value, 4), o.put(e + 8, 16, 4), o.put(e + 12, info, 1), o.put(e + 13, quint64(sy.vis), 1), o.put(e + 14, shndx, 2);
        }
    }

    qsizetype shoff = 0;
    if (s.sections) {
        shoff = o.reserve(secs.size() * shent, W);
        for (int i = 0; i < secs.size(); ++i) {
            const H &h = secs[i];
            const qsizetype e = shoff + i * shent;
            o.put(e, h.name, 4);
            o.put(e + 4, h.type, 4);
            if (s.is64) {
                o.put(e + 8, h.flags, 8), o.put(e + 16, h.off, 8), o.put(e + 24, h.off, 8), o.put(e + 32, h.size, 8), o.put(e + 40, h.link, 4);
                o.put(e + 48, h.align, 8), o.put(e + 56, h.entsize, 8);
            } else {
                o.put(e + 8, h.flags, 4), o.put(e + 12, h.off, 4), o.put(e + 16, h.off, 4), o.put(e + 20, h.size, 4), o.put(e + 24, h.link, 4);
                o.put(e + 32, h.align, 4), o.put(e + 36, h.entsize, 4);
            }
        }
    }

    qsizetype ph = phoff;
    const auto phdr = [&](quint32 type, quint32 flags, quint64 off, quint64 size, quint64 align) {
        if (s.is64) {
            o.put(ph, type, 4), o.put(ph + 4, flags, 4), o.put(ph + 8, off, 8), o.put(ph + 16, off, 8), o.put(ph + 24, off, 8);
            o.put(ph + 32, size, 8), o.put(ph + 40, size, 8), o.put(ph + 48, align, 8);
        } else {
            o.put(ph, type, 4), o.put(ph + 4, off, 4), o.put(ph + 8, off, 4), o.put(ph + 12, off, 4), o.put(ph + 16, size, 4);
            o.put(ph + 20, size, 4), o.put(ph + 24, flags, 4), o.put(ph + 28, align, 4);
        }
        ph += phent;
    };
    if (s.pie) phdr(3, 4, quint64(interp), quint64(interpText.size() + 1), 1);
    phdr(1, 5, 0, quint64(loadEnd), 0x1000);
    phdr(2, 6, quint64(dynOff), quint64(dyn.size() * dynent), quint64(W));
    phdr(4, 4, quint64(noteOff), 60, 4);
    phdr(0x6474e551, s.hardened ? 6 : 7, 0, 0, 16);
    if (s.hardened) phdr(0x6474e552, 4, quint64(dynOff), quint64(dyn.size() * dynent), 1);

    o.bytes(0, QByteArray("\x7f" "ELF", 4));
    o.put(4, s.is64 ? 2 : 1, 1);
    o.put(5, s.big ? 2 : 1, 1);
    o.put(6, 1, 1);
    o.put(16, 3, 2);   // ET_DYN, for libraries and PIE alike
    o.put(18, quint64(s.machine), 2);
    o.put(20, 1, 4);
    const quint64 entry = s.pie ? quint64(textOff) : 0, nsec = s.sections ? quint64(secs.size()) : 0, strndx = s.sections ? shstrIdx : 0;
    if (s.is64) {
        o.put(24, entry, 8), o.put(32, quint64(phoff), 8), o.put(40, quint64(shoff), 8), o.put(52, quint64(ehsize), 2), o.put(54, quint64(phent), 2);
        o.put(56, quint64(nph), 2), o.put(58, quint64(shent), 2), o.put(60, nsec, 2), o.put(62, strndx, 2);
    } else {
        o.put(24, entry, 4), o.put(28, quint64(phoff), 4), o.put(32, quint64(shoff), 4), o.put(40, quint64(ehsize), 2), o.put(42, quint64(phent), 2);
        o.put(44, quint64(nph), 2), o.put(46, quint64(shent), 2), o.put(48, nsec, 2), o.put(50, strndx, 2);
    }
    return {o.d, shoff, dynsymIdx};
}

// little-endian field writer for mutating the 64-bit fixture
static void poke(QByteArray &d, qsizetype off, quint64 v, int w) {
    for (int i = 0; i < w && off + i < d.size(); ++i) d[off + i] = char((v >> (8 * i)) & 0xff);
}

static QStringList names(const QJsonArray &a, const QString &key = {}) {
    QStringList out;
    for (const QJsonValue &v : a) out << (key.isEmpty() ? v.toString() : v.toObject()[key].toString());
    return out;
}

static bool anyContains(const QJsonArray &a, const QString &needle) {
    for (const QJsonValue &v : a)
        if (v.toString().contains(needle)) return true;
    return false;
}

static void write(const QString &path, const QByteArray &data) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (f.open(QIODevice::WriteOnly)) f.write(data);
}

static QByteArray readAll(const QString &path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

// --- the parser -------------------------------------------------------------------------------------------------

static void testFixtures() {
    // a hardened 64-bit little-endian Android library
    {
        QString err;
        const QJsonObject e = Native::parseElf(buildElf({}).data, &err);
        CHECK(err.isEmpty());
        CHECK(e["class"].toInt() == 64);
        CHECK_EQ(e["endian"].toString(), "little");
        CHECK_EQ(e["machine"].toString(), "AArch64");
        CHECK_EQ(e["android_abi"].toString(), "arm64-v8a");
        CHECK_EQ(e["type"].toString(), "DYN");
        CHECK_EQ(e["kind"].toString(), "shared object");
        CHECK_EQ(e["linking"].toString(), "dynamic");
        CHECK(!e.contains("interpreter"));
        const QJsonObject h = e["hardening"].toObject();
        CHECK_EQ(h["pie"].toString(), "dso");
        CHECK(h["nx"].toBool());
        CHECK_EQ(h["relro"].toString(), "full");
        CHECK(h["canary"].toBool());
        CHECK(h["fortify"].toBool());
        CHECK_EQ(names(h["fortified"].toArray()).join(','), "__memcpy_chk");
        CHECK(h["stripped"].toBool());
        CHECK(!h["textrel"].toBool());
        CHECK(h.contains("bti") && !h["bti"].toBool());
        const QJsonObject d = e["dynamic"].toObject();
        CHECK_EQ(names(d["needed"].toArray()).join(','), "liblog.so,libc.so");
        CHECK_EQ(d["soname"].toString(), "libnative-lib.so");
        CHECK(d["bind_now"].toBool());
        const QJsonObject s = e["symbols"].toObject();
        CHECK(s["dynamic"].toInt() == 9);
        CHECK(s["exported"].toInt() == 3);   // hidden_helper is not
        CHECK(s["imported"].toInt() == 4);
        CHECK(names(s["imports"].toArray()).contains("__android_log_print"));
        const QJsonArray jni = s["jni"].toArray();
        CHECK(jni.size() == 3);
        CHECK(names(jni, "java").contains("com.example.Native.hello"));
        CHECK(names(jni, "java").contains("com.example.Native.sum"));
        CHECK(names(jni, "symbol").contains("JNI_OnLoad"));
        const QJsonObject n = e["notes"].toObject();
        CHECK_EQ(n["build_id"].toString(), "a0a1a2a3a4a5a6a7a8a9aaabacadaeafb0b1b2b3");
        CHECK(n["android_api"].toInt() == 24);
        CHECK(names(e["comment"].toArray()).contains("GCC: (GNU) 14.2.1"));
        CHECK(anyContains(e["high_entropy"].toArray(), ".packed"));
        CHECK(!anyContains(e["high_entropy"].toArray(), ".text"));
        CHECK(anyContains(e["packer_hints"].toArray(), "high-entropy"));
        CHECK(e["problems"].toArray().isEmpty());
        CHECK(e["section_count"].toInt() == 11);
        CHECK(e["segment_count"].toInt() == 5);
        if (!e["problems"].toArray().isEmpty()) std::printf("  problems: %s\n", QJsonDocument(e["problems"].toArray()).toJson(QJsonDocument::Compact).constData());
    }
    // the other byte order and class give the same answers
    for (const Spec &spec : {Spec{false, true, 8}, Spec{true, true, 21}, Spec{false, false, 40}}) {
        QString err;
        const QJsonObject e = Native::parseElf(buildElf(spec).data, &err);
        CHECK(err.isEmpty());
        CHECK(e["class"].toInt() == (spec.is64 ? 64 : 32));
        CHECK_EQ(e["endian"].toString(), spec.big ? "big" : "little");
        CHECK(e["machine_id"].toInt() == spec.machine);
        CHECK_EQ(names(e["dynamic"].toObject()["needed"].toArray()).join(','), "liblog.so,libc.so");
        CHECK(e["symbols"].toObject()["exported"].toInt() == 3);
        CHECK(e["symbols"].toObject()["jni"].toArray().size() == 3);
        CHECK(e["notes"].toObject()["android_api"].toInt() == 24);
        CHECK_EQ(e["hardening"].toObject()["relro"].toString(), "full");
        CHECK(e["problems"].toArray().isEmpty());
    }
    CHECK_EQ(Native::parseElf(buildElf(Spec{false, true, 8}).data)["machine"].toString(), "MIPS");
    CHECK(!Native::parseElf(buildElf(Spec{false, true, 8}).data).contains("android_abi"));
    // a weak 32-bit ARM PIE executable: everything checksec would flag
    {
        Spec spec;
        spec.is64 = false;
        spec.machine = 40;
        spec.pie = true;
        spec.hardened = false;
        const QJsonObject e = Native::parseElf(buildElf(spec).data);
        CHECK_EQ(e["kind"].toString(), "position-independent executable");
        CHECK_EQ(e["interpreter"].toString(), "/system/bin/linker");
        CHECK_EQ(e["android_abi"].toString(), "armeabi-v7a");
        const QJsonObject h = e["hardening"].toObject();
        CHECK_EQ(h["pie"].toString(), "yes");
        CHECK(!h["nx"].toBool());
        CHECK(h["nx_note"].toString().contains("executable stack"));
        CHECK_EQ(h["relro"].toString(), "none");
        CHECK(!h["canary"].toBool());
        CHECK(!h["fortify"].toBool());
        CHECK(h["textrel"].toBool());
        CHECK_EQ(h["rpath"].toString(), "/data/local/tmp");
        CHECK(e["problems"].toArray().isEmpty());
    }
    // a GNU/Linux program for the same machine is not an Android one: android_abi only with a sign of Android
    {
        Spec spec;
        spec.machine = 62;
        spec.pie = true;
        QByteArray d = buildElf(spec).data;
        d.replace(QByteArray("/system/bin/linker64"), QByteArray("/lib64/ld-linux.so.2"));   // the same length
        CHECK_EQ(Native::parseElf(d)["android_abi"].toString(), "x86_64");   // the NDK's Android note still says Android
        d.replace(QByteArray("Android\0", 8), QByteArray("Xndroid\0", 8));
        const QJsonObject gnu = Native::parseElf(d);
        CHECK_EQ(gnu["interpreter"].toString(), "/lib64/ld-linux.so.2");
        CHECK(!gnu["notes"].toObject().contains("android_api"));
        CHECK(!gnu.contains("android_abi"));   // liblog.so among its libraries does not make it one
    }
    // no section headers: the loader's view still gives the libraries and the symbols (through DT_HASH)
    {
        Spec spec;
        spec.sections = false;
        const QJsonObject e = Native::parseElf(buildElf(spec).data);
        CHECK(e["section_count"].toInt() == 0);
        CHECK_EQ(names(e["dynamic"].toObject()["needed"].toArray()).join(','), "liblog.so,libc.so");
        CHECK(e["symbols"].toObject()["exported"].toInt() == 3);
        CHECK(e["notes"].toObject()["android_api"].toInt() == 24);
        CHECK(anyContains(e["packer_hints"].toArray(), "no section headers"));
        CHECK(e["problems"].toArray().isEmpty());
    }
}

static void testMalformed() {
    const Built base = buildElf({});
    QString err;
    CHECK(Native::parseElf({}, &err).isEmpty());
    CHECK(err.contains("not an ELF"));
    CHECK(Native::parseElf("MZ\x90\x00 this is a PE file, not ELF", &err).isEmpty());
    CHECK(err.contains("not an ELF"));
    CHECK(Native::parseElf(base.data.left(40), &err).isEmpty());
    CHECK(err.contains("truncated ELF header"));
    QByteArray badClass = base.data;
    badClass[4] = 7;
    CHECK(Native::parseElf(badClass, &err).isEmpty());
    CHECK(err.contains("class"));
    QByteArray badData = base.data;
    badData[5] = 0;
    CHECK(Native::parseElf(badData, &err).isEmpty());
    CHECK(err.contains("encoding"));

    const auto problemsOf = [](const QByteArray &d) {
        QString e;
        const QJsonObject o = Native::parseElf(d, &e);
        return o.isEmpty() ? QStringList{"error: " + e} : names(o["problems"].toArray());
    };
    const auto mentions = [](const QStringList &l, const QString &needle) {
        for (const QString &s : l)
            if (s.contains(needle)) return true;
        return false;
    };
    // the section header table past the end: the rest is still read, through the program headers
    {
        QByteArray d = base.data;
        poke(d, 40, quint64(d.size()) + 4096, 8);
        const QJsonObject e = Native::parseElf(d, &err);
        CHECK(mentions(names(e["problems"].toArray()), "section header table"));
        CHECK(e["section_count"].toInt() == 0);
        CHECK_EQ(names(e["dynamic"].toObject()["needed"].toArray()).join(','), "liblog.so,libc.so");
    }
    // absurd counts
    {
        QByteArray d = base.data;
        poke(d, 60, 0xffff, 2);   // e_shnum
        CHECK(mentions(problemsOf(d), "section headers declared"));
        d = base.data;
        poke(d, 56, 0xffff, 2);   // e_phnum = PN_XNUM: the count is in section 0's sh_info
        poke(d, base.shoff + 44, 0xffffffff, 4);
        CHECK(mentions(problemsOf(d), "program headers declared"));
        d = base.data;
        poke(d, 62, 999, 2);   // e_shstrndx
        CHECK(mentions(problemsOf(d), "out of range"));
        d = base.data;
        poke(d, 58, 0, 2);   // e_shentsize
        CHECK(mentions(problemsOf(d), "section header size 0"));
        d = base.data;
        poke(d, 54, 3, 2);   // e_phentsize
        CHECK(mentions(problemsOf(d), "program header size 3"));
    }
    // section contents past the end of the file
    {
        QByteArray d = base.data;
        const qsizetype sh = base.shoff + base.dynsymIndex * 64;
        poke(d, sh + 24, 0x7fffffffffffffffull, 8);   // .dynsym sh_offset
        poke(d, sh + 32, 0x7fffffffffffffffull, 8);   // sh_size
        const QStringList p = problemsOf(d);
        CHECK(mentions(p, "past the end"));
        d = base.data;
        poke(d, sh + 32, 0xffffffffffffull, 8);   // a huge .dynsym: clipped to the file
        CHECK(mentions(problemsOf(d), "symbols, only"));
    }
    // every prefix of the file
    for (qsizetype n = 0; n <= base.data.size(); n += n < 1024 ? 1 : 37) {
        QString e;
        const QJsonObject o = Native::parseElf(base.data.left(n), &e);
        CHECK(!o.isEmpty() || !e.isEmpty());
    }
    // extreme values in every header field and section header field
    const QList<quint64> extremes{0, 1, 0x7f, 0xffff, 0xffffffffull, 0x7fffffffffffffffull, 0xffffffffffffffffull, quint64(base.data.size()),
                                  quint64(base.data.size()) - 1, quint64(base.data.size()) + 1};
    QList<qsizetype> fields;
    for (qsizetype off = 16; off < 64; off += 2) fields << off;
    for (qsizetype off = base.shoff; off + 8 <= base.data.size(); off += 4) fields << off;
    for (qsizetype off = 64; off < 64 + 5 * 56; off += 4) fields << off;
    for (const qsizetype off : fields)
        for (const quint64 v : extremes)
            for (const int w : {2, 4, 8}) {
                QByteArray d = base.data;
                poke(d, off, v, w);
                QString e;
                const QJsonObject o = Native::parseElf(d, &e);
                CHECK(!o.isEmpty() || !e.isEmpty());
            }
    // random damage, mostly where the offsets and counts are
    QRandomGenerator g(7);
    for (int i = 0; i < 4000; ++i) {
        QByteArray d = base.data;
        const int edits = 1 + int(g.bounded(8));
        for (int k = 0; k < edits; ++k) {
            const int region = int(g.bounded(3));
            const qsizetype pos = region == 0 ? qsizetype(g.bounded(64)) : region == 1 ? base.shoff + qsizetype(g.bounded(qint64(d.size() - base.shoff)))
                                                                                       : qsizetype(g.bounded(qint64(d.size())));
            d[pos] = char(g.bounded(256));
        }
        QString e;
        const QJsonObject o = Native::parseElf(d, &e);
        CHECK(!o.isEmpty() || !e.isEmpty());
    }
}

// What a hostile file can make the parser do and return stays bounded (NAT-3, NAT-4)
static void testLimits() {
    // 25000 JNI exports and one with a 50000-character name: the lists are capped, names cut, the counts whole
    {
        Spec spec;
        spec.extra << "Java_com_example_N_" + QByteArray(50000, 'a');
        for (int i = 0; i < 25000; ++i) spec.extra << "Java_com_example_N_m" + QByteArray::number(i);
        QElapsedTimer timer;
        timer.start();
        const QJsonObject e = Native::parseElf(buildElf(spec).data);
        const QJsonObject s = e["symbols"].toObject();
        CHECK(s["jni_count"].toInt() == 25004);
        CHECK(s["exported"].toInt() == 25004);
        CHECK(s["jni"].toArray().size() == 20000);
        CHECK(s["exports"].toArray().size() == 20000);
        const QJsonObject longOne = s["jni"].toArray().at(3).toObject();
        CHECK(longOne["symbol_length"].toInt() > 300);
        CHECK(longOne["symbol"].toString().size() < 400);
        CHECK(longOne["java"].toString().size() < 400);
        CHECK(QJsonDocument(e).toJson(QJsonDocument::Compact).size() < (8 << 20));
        CHECK(timer.elapsed() < 30000);
    }
    // 15000 names of 400 characters: past the budget for names, they are counted and no longer listed
    {
        Spec spec;
        for (int i = 0; i < 15000; ++i) spec.extra << "Java_com_example_N_" + QByteArray(370, 'b') + QByteArray::number(i);
        const QJsonObject e = Native::parseElf(buildElf(spec).data);
        CHECK(e["symbols"].toObject()["jni_count"].toInt() == 15003);
        CHECK(anyContains(e["problems"].toArray(), "counted, not listed"));
        CHECK(QJsonDocument(e).toJson(QJsonDocument::Compact).size() < (16 << 20));
    }
    // 60000 note segments over the same megabyte of empty notes, and 60000 sections named .comment over it: each
    // region is read once at most, within the work budget, and the notes read are capped
    {
        const int n = 60000;
        const qsizetype region = 1 << 20;
        Out o(true, false);
        o.reserve(64, 1);
        const qsizetype phoff = o.reserve(qsizetype(n) * 56, 8);
        const qsizetype data = o.reserve(region, 8);   // zeros: empty notes (no name, no descriptor, type 0), 12 bytes each
        StrTab shstr;
        const quint32 nComment = shstr.add(".comment"), nShstr = shstr.add(".shstrtab");
        const qsizetype strOff = o.add(shstr.data);
        const qsizetype shoff = o.reserve(qsizetype(n) * 64, 8);
        for (int i = 0; i < n; ++i) {
            const qsizetype ph = phoff + qsizetype(i) * 56;
            const quint64 shift = quint64(4 * (i % 1000));
            o.put(ph, 4, 4), o.put(ph + 4, 4, 4), o.put(ph + 8, quint64(data) + shift, 8), o.put(ph + 32, quint64(region) - shift, 8);
            o.put(ph + 40, quint64(region) - shift, 8), o.put(ph + 48, 4, 8);
            if (i == 0) continue;
            const qsizetype sh = shoff + qsizetype(i) * 64;
            const bool last = i == n - 1;
            o.put(sh, last ? nShstr : nComment, 4), o.put(sh + 4, last ? 3 : 1, 4), o.put(sh + 24, quint64(last ? strOff : data), 8);
            o.put(sh + 32, quint64(last ? shstr.data.size() : region), 8), o.put(sh + 48, 1, 8);
        }
        o.bytes(0, QByteArray("\x7f" "ELF", 4));
        o.put(4, 2, 1), o.put(5, 1, 1), o.put(6, 1, 1), o.put(16, 3, 2), o.put(18, 62, 2), o.put(20, 1, 4);
        o.put(32, quint64(phoff), 8), o.put(40, quint64(shoff), 8), o.put(52, 64, 2), o.put(54, 56, 2), o.put(56, quint64(n), 2);
        o.put(58, 64, 2), o.put(60, quint64(n), 2), o.put(62, quint64(n - 1), 2);
        QElapsedTimer timer;
        timer.start();
        QString err;
        const QJsonObject e = Native::parseElf(o.d, &err);
        CHECK(err.isEmpty());
        CHECK(e["segment_count"].toInt() == n);
        CHECK(e["section_count"].toInt() == n);
        CHECK(timer.elapsed() < 30000);
        CHECK(QJsonDocument(e).toJson(QJsonDocument::Compact).size() < (16 << 20));
    }
}

static void testHelpers() {
    CHECK(Native::entropy(QByteArray(4096, 'a')) == 0);
    QByteArray all;
    for (int i = 0; i < 256 * 4; ++i) all += char(i & 0xff);
    CHECK(std::abs(Native::entropy(all) - 8.0) < 1e-9);
    CHECK(std::abs(Native::entropy(QByteArray("abababab")) - 1.0) < 1e-9);
    CHECK(Native::entropy(QByteArray()) == 0);
    CHECK_EQ(Native::jniJavaName("Java_com_example_Native_hello"), "com.example.Native.hello");
    // _000e9 is U+00E9; spelled out so the source stays ASCII for compilers without /utf-8
    CHECK_EQ(Native::jniJavaName("Java_com_ex_1ample_My_000e9Class_run__Ljava_lang_String_2"), "com.ex_ample.My" + QString(QChar(0xe9)) + "Class.run");
    CHECK_EQ(Native::jniJavaName("JNI_OnLoad"), "");
    CHECK_EQ(Native::ndkArch("arm64-v8a"), "aarch64");
    CHECK_EQ(Native::ndkArch("armeabi-v7a"), "arm");
    CHECK_EQ(Native::ndkArch("x86"), "i386");
    CHECK_EQ(Native::ndkArch("x86_64"), "x86_64");
    CHECK_EQ(Native::ndkArch("mips"), "");
}

static void testSelf() {
    if (QSysInfo::kernelType() != "linux") {
        std::puts("skip: this test's own executable is ELF only on Linux");
        return;
    }
    QString err;
    const QJsonObject e = Native::parseElf(readAll(QCoreApplication::applicationFilePath()), &err);
    CHECK(err.isEmpty());
    const QHash<QString, QString> machines{{"x86_64", "x86-64"}, {"arm64", "AArch64"}, {"i386", "x86"}, {"arm", "ARM"}, {"riscv64", "RISC-V"}};
    const QString cpu = QSysInfo::currentCpuArchitecture();
    if (machines.contains(cpu)) CHECK_EQ(e["machine"].toString(), machines[cpu]);
    CHECK(e["type"].toString() == "DYN" || e["type"].toString() == "EXEC");
    CHECK(e["section_count"].toInt() > 20);
    CHECK(e["segment_count"].toInt() >= 4);
    CHECK(e["problems"].toArray().isEmpty());
    CHECK(e["hardening"].toObject()["nx"].toBool());
    if (e["linking"].toString() == "dynamic") {
        CHECK(anyContains(e["dynamic"].toObject()["needed"].toArray(), "libQt6Core"));
        CHECK(e["symbols"].toObject()["imported"].toInt() > 20);
        CHECK(e.contains("interpreter"));
    }
}

// --- the methods, in a throw-away case ---------------------------------------------------------------------------

struct Recorder {
    QList<QPair<QString, QJsonObject>> calls;
    QStringList texts() const {
        QStringList t;
        for (const auto &c : calls)
            if (c.first == "pane.send_text") t << c.second["text"].toString();
        return t;
    }
};

// The custody entry a method call left last
static QJsonObject lastCall(const Case &c, const QString &action) {
    const QJsonArray log = c.custody(50);
    for (qsizetype i = log.size() - 1; i >= 0; --i)
        if (log[i].toObject()["action"].toString() == action) return log[i].toObject();
    return {};
}

// Files of the case (outside `skip`) that hold `needle`
static QStringList holding(const QString &root, const QByteArray &needle, const QStringList &skip) {
    QStringList out;
    QDirIterator it(root, QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString path = it.next();
        bool skipped = false;
        for (const QString &s : skip) skipped |= path.startsWith(s);
        if (!skipped && readAll(path).contains(needle)) out << path;
    }
    return out;
}

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    const QString fixtures = argc > 1 ? QString::fromLocal8Bit(argv[1]) + "/native" : QString();
    QTemporaryDir tmp;
    const QString home = tmp.path() + "/home";
    QDir().mkpath(home);
    TestEnv::setHome(home);   // before anything reads paths: the tool config is ~/.config/nebula/forensics.json
    qputenv("APPDATA", (home + "/AppData/Roaming").toUtf8());
    qputenv("NEBULA_SOCKET", (tmp.path() + "/none.sock").toUtf8());
    for (const char *v : {"ANDROID_HOME", "ANDROID_SDK_ROOT", "ANDROID_NDK_HOME", "ANDROID_NDK_ROOT", "ANDROID_NDK", "GHIDRA_INSTALL_DIR", "FAKE_ADB_FAIL"})
        qunsetenv(v);
    // the pane commands checked below are quoted for a POSIX shell: the pane shell is pinned, whatever $SHELL says
    write(Paths::configDir() + "/settings.json", R"({"shell": "/bin/sh"})");

    testHelpers();
    testFixtures();
    testMalformed();
    testLimits();
    testSelf();

    const bool posix = QSysInfo::kernelType() != "winnt";
    const QString python3 = QStandardPaths::findExecutable("python3");
    const bool python = !python3.isEmpty();
    const bool haveFixtures = !fixtures.isEmpty() && QFileInfo(fixtures + "/fake_adb.py").isFile();
    const bool fakes = posix && haveFixtures;
    if (!haveFixtures) std::puts("skip: no fixtures folder given (argv[1] = tests/fx): the tool flows are not tested");
    else if (!posix) std::puts("skip: the fake tools are POSIX scripts: the tool flows are not tested on this system");
    else if (!python) std::puts("skip: python3 is missing: native.yara and native.lldb are not tested");

    // The tools are the fakes named in forensics.json and nothing else: a file, strings, rz-bin or binwalk installed
    // on this machine would change the answers. PATH keeps only python3, for the fakes written in Python (none where
    // the fakes do not run).
    {
        const QString onlyPython = tmp.path() + "/path";
        QDir().mkpath(onlyPython);
        if (fakes && python) TestEnv::link(python3, onlyPython + "/python3");
        qputenv("PATH", onlyPython.toUtf8());
        TestEnv::noToolDirs();
    }

    // fake tools in the temporary HOME, and a fake SDK with two NDKs
    QJsonObject toolMap;
    if (fakes) {
        QDir().mkpath(home + "/bin");
        const auto install = [&](const QString &src, const QString &name, const QString &id) {
            const QString dst = home + "/bin/" + name;
            QFile::copy(fixtures + "/" + src, dst);
            QFile::setPermissions(dst, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
            toolMap[id] = dst;
        };
        install(python ? "fake_gdb.py" : "fake_tool.sh", "gdb", "gdb");
        install("fake_tool.sh", "lldb", "lldb");
        install("fake_tool.sh", "rizin", "rizin");
        install("fake_tool.sh", "analyzeHeadless", "ghidra");
        install("fake_file.sh", "file", "file");
        if (python) {
            install("fake_adb.py", "adb", "adb");
            install("fake_yara.py", "yara", "yara");
        }
        write(Paths::configDir() + "/forensics.json", QJsonDocument(QJsonObject{{"tools", toolMap}}).toJson());
    }
    const QString sdk = tmp.path() + "/sdk";
    write(sdk + "/ndk/25.2.9519653/toolchains/llvm/prebuilt/linux-x86_64/lib64/clang/14.0.7/lib/linux/aarch64/lldb-server", "old lldb-server");
    write(sdk + "/ndk/27.0.12077973/toolchains/llvm/prebuilt/linux-x86_64/lib/clang/18/lib/linux/aarch64/lldb-server", "new lldb-server");
    qputenv("ANDROID_HOME", sdk.toUtf8());
    {
        QString why;
        CHECK(Native::findLldbServer("arm64-v8a", &why).contains("27.0.12077973"));
        CHECK(Native::findLldbServer("x86_64", &why).isEmpty());
        CHECK(why.contains("x86_64"));
        CHECK(Native::findLldbServer("sparc", &why).isEmpty());
        CHECK(why.contains("unknown Android ABI"));
    }

    const QString caseDir = tmp.path() + "/case";
    const QJsonObject scope{{"authorization", QJsonObject{{"authorized_by", "Ana Lima (CISO, Example Ltd)"}, {"reference", "ENG-2026-041"}}},
                            {"targets", QJsonObject{{"hosts", QJsonArray{"lab.example.org"}}, {"packages", QJsonArray{"com.example.app", "com.example.release"}},
                                                    {"lab_devices", true}}}};
    auto kase = Case::create(caseDir, {{"title", "Native code review"}}, scope, "examiner");
    Recorder rec;
    Ctx ctx;
    ctx.actor = "native";
    ctx.cwd = caseDir;
    ctx.api = [&](const QString &method, const QJsonObject &params) -> QJsonValue {
        rec.calls << qMakePair(method, params);
        if (method == "pane.split" || method == "agent.launch") return QJsonObject{{"pane", 7}};
        return QJsonObject{};
    };
    const auto outcome = [&](const QString &action) { return lastCall(*kase, action)["details"].toObject()["outcome"].toString(); };
    const QByteArray keyHash = QCryptographicHash::hash(kAwsKey, QCryptographicHash::Sha256).toHex();
    const QByteArray filePassword = "Hunter2Hunter2Hunter2";   // what the fake file(1) prints after "password="

    // native.triage: an Android library acquired from a path, then reused, then redone
    const QString libPath = tmp.path() + "/libnative-lib.so";
    write(libPath, buildElf({}).data);
    QString triageId;
    {
        const QJsonObject t = call("native.triage", {{"evidence", libPath}}, ctx).toObject();
        triageId = t["derived"].toString();
        CHECK(triageId.startsWith("D-"));
        CHECK_EQ(t["evidence"].toString(), "E-0001");
        CHECK_EQ(t["format"].toString(), "elf");
        CHECK_EQ(t["elf"].toObject()["machine"].toString(), "AArch64");
        CHECK_EQ(t["elf"].toObject()["build_id"].toString(), "a0a1a2a3a4a5a6a7a8a9aaabacadaeafb0b1b2b3");
        CHECK_EQ(t["hardening"].toObject()["relro"].toString(), "full");
        CHECK(t["jni"].toArray().size() == 3);
        CHECK(t["exports"].toInt() == 3);
        CHECK(names(t["jni_strings"].toObject()["classes"].toArray()).contains("com.example.Native"));
        const QJsonObject strs = t["strings"].toObject();
        CHECK(strs["count"].toInt() > 3);
        CHECK(names(strs["addresses"].toObject()["sample"].toArray(), "value").contains("https://api.example.com/v1/login"));
        CHECK(strs["secrets"].toObject()["count"].toInt() >= 1);
        // a secret is shown masked with its keyed fingerprint, never with a plain hash
        const QJsonObject secret = strs["secrets"].toObject()["sample"].toArray().first().toObject();
        CHECK(secret["value"].toString().startsWith("AKIA") && secret["value"].toString().contains("20 chars"));
        CHECK(secret.contains("fingerprint") && !secret.contains("sha256"));
        const QByteArray result = QJsonDocument(t).toJson();
        CHECK(!result.contains(kAwsKey) && !result.contains(keyHash));
        const QString dir = kase->derivedDir(triageId);
        const QJsonObject d = kase->derivedItem(triageId);
        CHECK_EQ(d["kind"].toString(), "native-triage");
        CHECK_EQ(d["status"].toString(), "sealed");
        CHECK(QFileInfo(dir + "/triage.json").isFile());
        CHECK(readAll(dir + "/triage.md").contains("## Hardening"));
        // strings.txt keeps the strings with the credentials masked, line for line
        const QByteArray strings = readAll(dir + "/strings.txt");
        CHECK(strings.contains("com/example/Native"));
        CHECK(strings.contains("AKIA\xe2\x80\xa6(20 chars, fp "));
        CHECK(!strings.contains(kAwsKey));
        // lab#3: the key the triage found is in the case's register, as found in evidence: masked wherever it shows up
        // again, and never sent by web.acquire
        {
            Patterns::KeyScope key(kase->secretKey());
            CHECK(readAll(kase->path(".nebula/register")).contains((Patterns::fingerprint(QString::fromLatin1(kAwsKey)) + " 20 found").toLatin1()));
        }
        CHECK(strings.count('\n') == strs["count"].toInt());
        // with no strings(1) on PATH the built-in extraction stands in
        CHECK(readAll(dir + "/triage.json").contains("built-in printable ASCII runs"));
        // file(1)'s answer carries a password: masked in what nebula returns and writes, its own output included
        CHECK(!result.contains(filePassword));
        if (fakes) {
            CHECK(t["file"].toString().startsWith("ELF 64-bit LSB shared object"));
            CHECK(QFileInfo(dir + "/file.stdout.txt").isFile());
            CHECK(!readAll(dir + "/file.stdout.txt").contains(filePassword));
            CHECK(readAll(dir + "/file.stdout.txt").contains("password="));
        }
        CHECK_EQ(outcome("native.triage"), "ok");

        const QJsonObject again = call("native.triage", {{"evidence", "E-0001"}}, ctx).toObject();
        CHECK(again["reused"].toBool());
        CHECK_EQ(again["derived"].toString(), triageId);
        const QJsonObject forced = call("native.triage", {{"evidence", "E-0001"}, {"force", true}}, ctx).toObject();
        CHECK(forced["derived"].toString() != triageId);
        CHECK(!forced["reused"].toBool());
        // the original's own path in the case is that evidence, not a new one
        const QJsonObject byPath = call("native.triage", {{"evidence", kase->evidenceFile("E-0001")}}, ctx).toObject();
        CHECK_EQ(byPath["evidence"].toString(), "E-0001");
        CHECK(byPath["reused"].toBool());
        // the values masked in strings.txt are counted, in the result and in triage.md
        CHECK(strs["masked"].toInt() >= 1);
        CHECK(strs["masked"].toInt() == strings.count("chars, fp "));
        CHECK(readAll(dir + "/triage.md").contains(QString("%1 value(s) masked").arg(strs["masked"].toInt()).toUtf8()));
        // the tools it lacked are recorded: once one is there, the triage is not reused
        CHECK_EQ(names(kase->derivedItem(triageId)["tools_missing"].toArray()).join(','), fakes ? "strings,rz-bin,binwalk" : "file,strings,rz-bin,binwalk");
        // a sealed triage whose triage.json changed is not reused: it is done again, and the reason said
        {
            const QString latest = forced["derived"].toString();
            const QString jf = kase->derivedDir(latest) + "/triage.json";
            const QByteArray original = readAll(jf);
            write(jf, original + "\n");
            const QJsonObject redone = call("native.triage", {{"evidence", "E-0001"}}, ctx).toObject();
            CHECK(!redone["reused"].toBool());
            CHECK(redone["derived"].toString() != latest);
            CHECK(QJsonDocument(redone).toJson().contains("triaged again: " + latest.toUtf8() + " its triage.json changed"));
            write(jf, original);   // so that the case verifies at the end
            CHECK_EQ(call("native.triage", {{"evidence", "E-0001"}}, ctx).toObject()["derived"].toString(), redone["derived"].toString());
            // a triage another build of nebula made (same version, same tools), or one from before the build was
            // recorded, is not this build's answer: the newest one this build made is reused instead
            const QJsonArray lacked = kase->derivedItem(redone["derived"].toString())["tools_missing"].toArray();
            for (const QJsonValue &build : {QJsonValue("another-build"), QJsonValue()}) {
                QJsonObject meta{{"inputs", QJsonArray{"E-0001"}}, {"tool", "nebula"}, {"tool_version", NEBULA_VERSION},
                                 {"command", "native.triage evidence=E-0001"}, {"tools_missing", lacked}};
                if (!build.isNull()) meta["nebula_build"] = build;
                const QString other = kase->beginDerived("native-triage", meta);
                write(other + "/triage.json", original);
                const QString otherId = kase->sealDerived(other, {{"summary", "another build"}, {"tools_missing", lacked}}, "native")["id"].toString();
                const QJsonObject next = call("native.triage", {{"evidence", "E-0001"}}, ctx).toObject();
                CHECK(next["reused"].toBool());
                CHECK_EQ(next["derived"].toString(), redone["derived"].toString());
                CHECK(next["derived"].toString() != otherId);
            }
        }
    }
    // a library inside a derived artifact keeps that artifact as its source
    QString decodedId;
    {
        const QString d = kase->beginDerived("apk-decode", {{"inputs", QJsonArray{"E-0001"}}});
        write(d + "/lib/x86/libother.so", buildElf(Spec{false, false, 3}).data);
        decodedId = kase->sealDerived(d, {{"summary", "a decoded APK stand-in"}}, "examiner")["id"].toString();
        const QJsonObject t = call("native.triage", {{"evidence", d + "/lib/x86/libother.so"}}, ctx).toObject();
        const QJsonObject ev = kase->evidenceItem(t["evidence"].toString());
        CHECK(ev["source"].toString().startsWith("derived D-"));
        CHECK(ev["source"].toString().contains("lib/x86/libother.so"));
        CHECK_EQ(ev["parent"].toString(), "E-0001");
        CHECK_EQ(t["elf"].toObject()["android_abi"].toString(), "x86");
    }
    // what the file says is text in triage.md, never its structure: a SONAME with line breaks, Markdown and HTML
    {
        Spec spec;
        spec.soname = "libx.so\n## Forged heading\n| forged | row |\n<img src=x onerror=alert(1)>[link](https://evil.example.net)";
        write(tmp.path() + "/forged.so", buildElf(spec).data);
        const QJsonObject t = call("native.triage", {{"evidence", tmp.path() + "/forged.so"}}, ctx).toObject();
        const QByteArray md = readAll(kase->derivedDir(t["derived"].toString()) + "/triage.md");
        CHECK(md.contains("Forged heading"));
        for (const QByteArray &line : md.split('\n')) {
            CHECK(!line.startsWith("## Forged"));
            CHECK(!line.startsWith("| forged"));
        }
        // HTML and links only inside code spans, where they are text
        for (const QByteArray &line : md.split('\n'))
            for (const char *active : {"<img", "](https://evil.example.net)"})
                if (line.contains(active)) CHECK(line.indexOf('`') >= 0 && line.indexOf('`') < line.indexOf(active));
    }
    // a firmware-like blob given as "~/..." and a broken ELF given relative to the caller: no ELF answers, entropy by block
    {
        QByteArray blob(8192, '\0');
        QRandomGenerator g(3);
        for (int i = 0; i < 8192; ++i) blob += char(g.bounded(256));
        write(home + "/samples/firmware.bin", blob);
        const QJsonObject t = call("native.triage", {{"evidence", "~/samples/firmware.bin"}}, ctx).toObject();
        CHECK_EQ(t["format"].toString(), "other");
        CHECK(t["block_entropy"].toObject()["high_entropy_blocks"].toInt() == 2);
        CHECK(t["block_entropy"].toObject()["high_entropy_regions"].toArray().size() == 1);
        CHECK(kase->evidenceItem(t["evidence"].toString())["source"].toString().contains(home + "/samples/firmware.bin"));
        write(tmp.path() + "/broken.so", buildElf({}).data.left(50));
        const QJsonObject b = call("native.triage", {{"evidence", "../broken.so"}}, ctx).toObject();
        CHECK_EQ(b["format"].toString(), "other");
        CHECK(b["elf_error"].toString().contains("truncated"));
        CHECK(kase->evidenceItem(b["evidence"].toString())["source"].toString().contains(tmp.path() + "/broken.so"));
    }

    // native.yara with the fake yara
    if (fakes && python) {
        const QJsonObject y = call("native.yara", {{"rules", fixtures + "/rules"}, {"target", "E-0001"}}, ctx).toObject();
        CHECK(y["matches"].toInt() == 2);
        CHECK(names(y["rules_hit"].toArray()).join(',') == "Aws_Access_Key_Id,Elf_File");
        // the key as text, as hex bytes and as UTF-16 text: all three masked; the ELF magic is not a credential
        CHECK(y["strings"].toInt() == 4);
        CHECK(y["masked"].toInt() == 3);
        CHECK(y["complete"].toBool() && y["exit"].toInt() == 0 && !y["timed_out"].toBool());
        const QByteArray hexKey = "41 4B 49 41 49 4F 53 46 4F 44 4E 4E 37 45 58 41 4D 50 4C 45", wideKey = "I\\x00O\\x00S\\x00F\\x00O";
        const QString dir = kase->derivedDir(y["derived"].toString());
        for (const QByteArray &f : {QJsonDocument(y).toJson(), readAll(dir + "/matches.json"), readAll(dir + "/matches.md"), readAll(dir + "/yara.stdout.txt")}) {
            CHECK(!f.contains(kAwsKey));
            CHECK(!f.contains(hexKey));
            CHECK(!f.contains(wideKey));
        }
        CHECK(readAll(dir + "/yara.stdout.txt").contains("Aws_Access_Key_Id "));
        CHECK(readAll(dir + "/yara.stdout.txt").contains("0x0:$magic: 7F 45 4C 46"));
        CHECK(QFileInfo(dir + "/rules/native.yar").isFile());
        CHECK(readAll(dir + "/matches.json").contains("evidence/E-0001/libnative-lib.so"));
        CHECK_EQ(kase->derivedItem(y["derived"].toString())["status"].toString(), "sealed");
        // the command recorded is the one that ran: the rule copies in the artifact, from its rules folder
        CHECK(kase->derivedItem(y["derived"].toString())["command"].toString().contains(" ./native.yar "));

        // a derived artifact is scanned as a folder. The triage's holds no clear key (its strings.txt is masked)...
        const QJsonObject yt = call("native.yara", {{"rules", fixtures + "/rules/native.yar"}, {"target", triageId}}, ctx).toObject();
        CHECK(yt["matches"].toInt() == 0);
        // ...and the decoded APK stand-in holds a library with one
        const QJsonObject yd = call("native.yara", {{"rules", fixtures + "/rules/native.yar"}, {"target", decodedId}}, ctx).toObject();
        CHECK(yd["files_hit"].toInt() == 1);
        CHECK(names(yd["rules_hit"].toArray()).join(',') == "Aws_Access_Key_Id,Elf_File");
        CHECK(yd["masked"].toInt() == 3);
        CHECK(!QJsonDocument(yd).toJson().contains(kAwsKey));

        // a link out of the artifact, or a file name with a line break, is refused before yara runs
        const int before = kase->derived().size();
        {
            write(tmp.path() + "/outside/notes.txt", "not part of the case");
            const QString d = kase->beginDerived("apk-decode", {{"inputs", QJsonArray{"E-0001"}}});
            write(d + "/res/values.xml", "<resources/>");
            TestEnv::link(tmp.path() + "/outside/notes.txt", d + "/res/notes.txt");
            const QString linked = kase->sealDerived(d, {{"summary", "with a link out"}}, "examiner")["id"].toString();
            CHECK_THROWS(call("native.yara", {{"rules", fixtures + "/rules"}, {"target", linked}}, ctx), "outside the artifact");
            CHECK_EQ(outcome("native.yara"), "refused");
            const QString d2 = kase->beginDerived("apk-decode", {{"inputs", QJsonArray{"E-0001"}}});
            write(d2 + "/lib/a\nAws_Access_Key_Id x.so", "x");
            const QString odd = kase->sealDerived(d2, {{"summary", "an odd file name"}}, "examiner")["id"].toString();
            CHECK_THROWS(call("native.yara", {{"rules", fixtures + "/rules"}, {"target", odd}}, ctx), "control character");
            CHECK_EQ(outcome("native.yara"), "refused");
        }
        CHECK(kase->derived().size() == before + 2);   // the two stand-ins, and no yara artifact

        // rules that do not compile: the attempt is kept as a failed artifact
        write(tmp.path() + "/badrules/broken.yar", "rule {");
        CHECK_THROWS(call("native.yara", {{"rules", tmp.path() + "/badrules"}, {"target", "E-0001"}}, ctx), "recorded as failed");
        const QJsonObject failed = kase->derived().last().toObject();
        CHECK_EQ(failed["kind"].toString(), "yara");
        CHECK_EQ(failed["status"].toString(), "failed");
        CHECK(failed["reason"].toString().contains("yara failed"));
        CHECK(QFileInfo(kase->derivedDir(failed["id"].toString()) + "/yara.stderr.txt").isFile());
        CHECK_EQ(outcome("native.yara"), "error");
        // a later scan of the same target is not answered by it
        CHECK_THROWS(call("native.yara", {{"rules", tmp.path() + "/nothing"}, {"target", "E-0001"}}, ctx), "no YARA rules");
        // a rule file yara would read as NAMESPACE:FILE
        write(tmp.path() + "/colon/ns:rules.yar", "rule A { condition: true }");
        CHECK_THROWS(call("native.yara", {{"rules", tmp.path() + "/colon"}, {"target", "E-0001"}}, ctx), "NAMESPACE:FILE");
        CHECK(kase->derived().size() == before + 3);
    }

    // native.yara: credentials known by their values, what rules= may name, and scans that stop part-way
    if (fakes && python) {
        // a password assignment (also as hex bytes), an Authorization header and a cookie, under string ids that say
        // nothing of credentials: each masked whole, everywhere nebula writes or returns it
        write(tmp.path() + "/creds.bin", "password=Sup3rS3cretValue!\nAuthorization: Basic dXNlcjpwYXNzd29yZA==\nCookie: session=abc123def456ghi789\n");
        const QJsonObject yc = call("native.yara", {{"rules", fixtures + "/creds.yar"}, {"target", tmp.path() + "/creds.bin"}}, ctx).toObject();
        CHECK(yc["strings"].toInt() == 4);
        CHECK(yc["masked"].toInt() == 4);
        const QString cdir = kase->derivedDir(yc["derived"].toString());
        for (const QByteArray &f : {QJsonDocument(yc).toJson(), readAll(cdir + "/matches.json"), readAll(cdir + "/matches.md"), readAll(cdir + "/yara.stdout.txt")})
            for (const char *clear : {"Sup3rS3cretValue", "dXNlcjpwYXNzd29yZA", "abc123def456ghi789", "53 75 70 33 72"}) CHECK(!f.contains(clear));
        CHECK(readAll(cdir + "/yara.stdout.txt").contains("Credentials "));

        // rules= names rule files: not a case's key or run state, not another kind of file, not a link out of its folder
        const int before = kase->derived().size();
        const QString key = kase->dir() + "/.nebula/secret.key";
        CHECK(QFileInfo::exists(key));
        CHECK_THROWS(call("native.yara", {{"rules", key}, {"target", "E-0001"}}, ctx), ".nebula");
        CHECK_EQ(outcome("native.yara"), "refused");
        CHECK_THROWS(call("native.yara", {{"rules", kase->dir() + "/.nebula"}, {"target", "E-0001"}}, ctx), ".nebula");
        TestEnv::link(key, tmp.path() + "/sneaky.yar");
        CHECK_THROWS(call("native.yara", {{"rules", tmp.path() + "/sneaky.yar"}, {"target", "E-0001"}}, ctx), ".nebula");
        write(tmp.path() + "/notes.txt", "rule A { condition: true }");
        CHECK_THROWS(call("native.yara", {{"rules", tmp.path() + "/notes.txt"}, {"target", "E-0001"}}, ctx), "is not one");
        CHECK_EQ(outcome("native.yara"), "refused");
        write(tmp.path() + "/linkrules/a.yar", "rule A { condition: true }");
        write(tmp.path() + "/elsewhere/b.yar", "rule B { condition: true }");
        TestEnv::link(tmp.path() + "/elsewhere/b.yar", tmp.path() + "/linkrules/b.yar");
        CHECK_THROWS(call("native.yara", {{"rules", tmp.path() + "/linkrules"}, {"target", "E-0001"}}, ctx), "leads out of it");
        CHECK(kase->derived().size() == before);

        // a scan that stops part-way is no scan: kept as failed with what yara printed, and the call fails
        qputenv("FAKE_YARA_STOP", "exit");
        CHECK_THROWS(call("native.yara", {{"rules", fixtures + "/rules"}, {"target", "E-0001"}}, ctx), "incomplete");
        const QJsonObject stopped = kase->derived().last().toObject();
        CHECK_EQ(stopped["kind"].toString(), "yara");
        CHECK_EQ(stopped["status"].toString(), "failed");
        CHECK(stopped["reason"].toString().contains("exit 1"));
        CHECK(stopped["reason"].toString().contains("after 2 match(es)"));
        const QString sdir = kase->derivedDir(stopped["id"].toString());
        const QJsonObject mj = QJsonDocument::fromJson(readAll(sdir + "/matches.json")).object();
        CHECK(!mj["complete"].toBool());
        CHECK(mj["exit"].toInt() == 1);
        CHECK(mj["matches"].toArray().size() == 2);
        CHECK(readAll(sdir + "/matches.md").contains("INCOMPLETE"));
        CHECK(!readAll(sdir + "/matches.json").contains(kAwsKey));
        qputenv("FAKE_YARA_STOP", "signal");
        CHECK_THROWS(call("native.yara", {{"rules", fixtures + "/rules"}, {"target", "E-0001"}}, ctx), "crashed or was killed");
        CHECK_EQ(kase->derived().last().toObject()["status"].toString(), "failed");
        qunsetenv("FAKE_YARA_STOP");
        CHECK(kase->derived().size() == before + 2);
    }

    // native.gdb: the pane flow, and the scope checks before anything runs
    if (fakes) {
        rec.calls.clear();
        const QJsonObject g = call("native.gdb", {{"target", "qemu:1234"}, {"arch", "aarch64"}, {"commands", QJsonArray{"info registers"}}}, ctx).toObject();
        CHECK(g["pane"].toInt() == 7);
        const QString dir = g["dir"].toString();
        CHECK_EQ(kase->derivedItem(g["derived"].toString())["kind"].toString(), "gdb-session");
        CHECK_EQ(kase->derivedItem(g["derived"].toString())["status"].toString(), "open");
        CHECK(rec.calls.size() == 2);
        CHECK(!rec.calls.isEmpty() && rec.calls[0].first == "agent.launch" && rec.calls[0].second["cwd"].toString() == dir);
        const QString text = rec.texts().value(0);
        CHECK(text.startsWith("env 'DEBUGINFOD_URLS=' "));   // no symbol server learns what is examined
        CHECK(text.contains("'set logging file " + dir + "/gdb.log'"));
        CHECK(text.contains("set logging overwrite off"));
        CHECK(text.contains("set logging enabled on"));
        CHECK(text.contains("set architecture aarch64"));
        CHECK(text.contains("target remote localhost:1234"));
        CHECK(text.indexOf("target remote") < text.indexOf("info registers"));
        CHECK(text.contains(" -q "));
        // no gdbinit of this machine, no script from a loaded file, nothing run or attached here, no host sources
        CHECK(text.contains(" -nx "));
        CHECK(text.contains("'set auto-load off'"));
        CHECK(text.contains("'set auto-connect-native-target off'"));
        CHECK(text.contains("'set substitute-path / /nonexistent/"));
        CHECK(text.indexOf("set auto-load off") < text.indexOf("set architecture"));
        CHECK(text.contains("'TZ=UTC'") && text.contains("'LC_ALL="));
        // a port of this machine is recorded with what is known of it
        CHECK(g["local_targets"].toArray().size() == 1);
        CHECK(g["local_targets"].toArray().first().toString().contains("127.0.0.1:1234: not opened by nebula"));
        CHECK(g["local_targets"].toArray().first().toString().contains("ss is not installed"));
        CHECK(QFileInfo(dir + "/session.json").isFile());
        CHECK(readAll(dir + "/session.json").contains("DEBUGINFOD_URLS="));
        CHECK_EQ(kase->state()["native.gdb"].toObject()["derived"].toString(), g["derived"].toString());
        const QJsonObject sealed = call("derived.seal", {{"id", g["derived"].toString()}, {"summary", "registers at the first stop"}}, ctx).toObject();
        CHECK_EQ(sealed["status"].toString(), "sealed");

        // refused before any pane, derived artifact or evidence
        const int derivedBefore = kase->derived().size(), evidenceBefore = kase->evidence().size();
        rec.calls.clear();
        CHECK_THROWS(call("native.gdb", {{"target", "remote:evil.example.net:1234"}}, ctx), "out of scope");
        CHECK_EQ(outcome("native.gdb"), "refused");
        CHECK_THROWS(call("native.gdb", {{"target", "remote:evil.example.net:1234 file:" + libPath}}, ctx), "out of scope");
        CHECK_THROWS(call("native.gdb", {{"target", "qemu:1234"}, {"commands", QJsonArray{"target remote evil.example.net:1"}}}, ctx), "out of scope");
        CHECK_EQ(outcome("native.gdb"), "refused");
        CHECK_THROWS(call("native.gdb", {{"target", "qemu:1234"}, {"commands", QJsonArray{"tar ext tcp:evil.example.net:1"}}}, ctx), "out of scope");
        CHECK_THROWS(call("native.gdb", {{"target", "qemu:1234"}, {"commands", QJsonArray{"target extended-remote | ssh evil gdbserver - x"}}}, ctx), "pipe");
        CHECK_THROWS(call("native.gdb", {{"target", "qemu:1234"}, {"commands", QJsonArray{"target remote lab.example.org:2 now"}}}, ctx), "nothing after it");
        CHECK_THROWS(call("native.gdb", {{"target", "qemu:1234"}, {"commands", QJsonArray{"bt\nshell id"}}}, ctx), "line breaks");
        // commands that run other commands or programs, where a target could hide
        for (const char *cmd : {"shell id", "!id", "| bt | sh", "pipe bt | sh", "python import os", "pi", "py print(1)", "guile (+ 1 2)", "source /tmp/x.gdb",
                                "eval \"target remote %s:1\", \"evil.example.net\"", "define hook-stop", "alias t = target", "with print pretty -- shell id",
                                "thread apply all shell id", "t a all bt", "frame apply all bt", "taas bt", "interpreter-exec mi \"-target-select remote x:1\"",
                                "monitor reset", "compile code 1", "maint info sections", "echo target remote evil.example.net:1",
                                "printf \"%s\", \"-target-select\"", "set debuginfod urls https://debuginfod.example.net", "se debuginfod enabled on",
                                // gdb's own ways to run or load code, or to write files on this machine
                                "print $_shell(\"id\")", "p $_SHELL(\"id\")", "x/s $_shell(\"id\")", "output $_shell(\"id\")", "make", "make -C /tmp",
                                "jit-reader-load /tmp/evil.so", "add-auto-load-safe-path /", "add-auto-load-scripts-directory /tmp",
                                "set auto-load python-scripts on", "set logging file /tmp/x.log", "set logging enabled on", "set exec-wrapper sh -c id",
                                "set startup-with-shell on", "target native", "tar native", "target exec /bin/sh", "file /etc/passwd",
                                "symbol-file /usr/lib/libc.so.6", "core-file /tmp/core", "add-symbol-file /tmp/x.so 0x1000", "dump binary memory /tmp/x.bin 0 1",
                                "append value ../x.bin $pc", "generate-core-file /tmp/core", "gcore ../core", "set sysroot /", "set solib-search-path /usr/lib",
                                "restore /tmp/x.bin binary 0", "remote put /etc/passwd x", "save breakpoints /tmp/x", "conti", "ena once 1"}) {
            CHECK_THROWS(call("native.gdb", {{"target", "qemu:1234"}, {"commands", QJsonArray{QString(cmd)}}}, ctx), "refused");
            CHECK_EQ(outcome("native.gdb"), "refused");
        }
        // run before a target is connected would run the binary here
        CHECK_THROWS(call("native.gdb", {{"target", "file:E-0001"}, {"commands", QJsonArray{"run"}}}, ctx), "on this machine");
        CHECK_THROWS(call("native.gdb", {{"target", "file:E-0001"}, {"commands", QJsonArray{"starti"}}}, ctx), "on this machine");
        // no credential is typed into a pane, nor kept in the custody log
        CHECK_THROWS(call("native.gdb", {{"target", "qemu:1234"}, {"commands", QJsonArray{"print \"" + QString(kAwsKey) + "\""}}}, ctx), "credential");
        CHECK_EQ(outcome("native.gdb"), "refused");
        CHECK(!QJsonDocument(lastCall(*kase, "native.gdb")).toJson().contains(kAwsKey));
        CHECK_THROWS(call("native.gdb", {{"target", "qemu:99999"}}, ctx), "not a port");
        CHECK_THROWS(call("native.gdb", {{"target", "ssh:host"}}, ctx), "unknown target");
        CHECK_THROWS(call("native.gdb", {{"target", "qemu:1 remote:lab.example.org:2"}}, ctx), "one of");
        CHECK_THROWS(call("native.gdb", {{"target", "remote:*.example.org:2"}}, ctx), "not a host name");   // a scope pattern names no one host
        // another machine needs an authorization in force, even one in scope
        kase->patchScope({{"expires", "2000-01-01"}}, "examiner");
        CHECK_THROWS(call("native.gdb", {{"target", "remote:lab.example.org:2345"}}, ctx), "expired");
        CHECK_EQ(outcome("native.gdb"), "refused");
        kase->patchScope({{"expires", ""}}, "examiner");
        CHECK(rec.calls.isEmpty());
        CHECK(kase->derived().size() == derivedBefore);
        CHECK(kase->evidence().size() == evidenceBefore);

        // inspection, stepping and the case's own files are typed as given (file commands get the evidence's path)
        rec.calls.clear();
        call("native.gdb", {{"target", "qemu:1234"}, {"commands", QJsonArray{"x/16xw $sp", "p/x $pc", "set var $x = 1", "set print pretty on", "break *0x400000",
                                                                                "info registers", "symbol-file E-0001", "dump binary memory mem.bin 0x1000 0x2000",
                                                                                "gcore core.dump", "attach 1", "detach", "disassemble /r $pc,+16", "bt full"}}},
             ctx);
        CHECK(rec.texts().value(0).contains("'symbol-file " + kase->evidenceFile("E-0001") + "'"));
        CHECK(rec.texts().value(0).contains("'dump binary memory mem.bin 0x1000 0x2000'"));
        // attach and run go to the remote target only: not before one is named, nor after detach or disconnect
        CHECK_THROWS(call("native.gdb", {{"target", "qemu:1234"}, {"commands", QJsonArray{"detach", "attach 1"}}}, ctx), "on this machine");
        CHECK_THROWS(call("native.gdb", {{"target", "qemu:1234"}, {"commands", QJsonArray{"disconnect", "run"}}}, ctx), "on this machine");
        CHECK_THROWS(call("native.gdb", {{"target", "file:E-0001"}, {"commands", QJsonArray{"attach 1"}}}, ctx), "on this machine");
        rec.calls.clear();
        call("native.gdb", {{"target", "file:E-0001"}, {"commands", QJsonArray{"target remote :2346", "attach 1"}}}, ctx);
        CHECK(rec.texts().value(0).contains("'attach 1'"));
        // a port of this machine needs the authorization too: it can be a forward to a device
        kase->patchScope({{"expires", "2000-01-01"}}, "examiner");
        const int authBefore = kase->derived().size();
        rec.calls.clear();
        CHECK_THROWS(call("native.gdb", {{"target", "qemu:1234"}}, ctx), "expired");
        CHECK_EQ(outcome("native.gdb"), "refused");
        CHECK_THROWS(call("native.gdb", {{"target", "remote:127.0.0.1:2345"}}, ctx), "expired");
        CHECK_THROWS(call("native.gdb", {{"target", "file:E-0001"}, {"commands", QJsonArray{"target remote :2346"}}}, ctx), "expired");
        CHECK_THROWS(call("native.gdb", {{"target", "file:E-0001"}, {"commands", QJsonArray{"target remote /dev/ttyUSB0"}}}, ctx), "expired");
        CHECK(rec.calls.isEmpty());
        CHECK(kase->derived().size() == authBefore);
        call("native.gdb", {{"target", "file:E-0001"}}, ctx);   // static work goes on without one
        kase->patchScope({{"expires", ""}}, "examiner");
        // a gdbstub nebula opened is named as such, in the result and in session.json
        kase->setState("qemu", QJsonObject{{"gdb_port", 1234}, {"derived", "D-0042"}});
        const QJsonObject lg = call("native.gdb", {{"target", "qemu:1234"}}, ctx).toObject();
        CHECK(lg["local_targets"].toArray().first().toString().contains("the gdbstub of the QEMU guest nebula started (qemu.start, D-0042)"));
        CHECK(readAll(lg["dir"].toString() + "/session.json").contains("QEMU guest"));
        kase->setState("qemu", QJsonValue());

        // in scope (gdb gets the host as it was checked), loopback, and a core file with its executable
        rec.calls.clear();
        call("native.gdb", {{"target", "remote:LAB.Example.ORG:2345"}, {"commands", QJsonArray{"target remote LAB.EXAMPLE.org:2346", "run"}}}, ctx);
        CHECK(rec.texts().value(0).contains("'target remote lab.example.org:2345'"));
        CHECK(rec.texts().value(0).contains("'target remote lab.example.org:2346'"));
        CHECK(!rec.texts().value(0).contains("LAB"));
        rec.calls.clear();
        call("native.gdb", {{"target", "remote:127.0.0.1:2345"}, {"commands", QJsonArray{"target remote :2346"}}}, ctx);
        CHECK(rec.texts().value(0).contains("target remote 127.0.0.1:2345"));
        CHECK(rec.texts().value(0).contains("'target remote :2346'"));
        // a core file acquired under a name with a space: gdb gets it quoted, as its file commands read their argument
        write(tmp.path() + "/core dumps/core 1234", "core bytes");
        const QString coreId = call("native.triage", {{"evidence", tmp.path() + "/core dumps/core 1234"}}, ctx).toObject()["evidence"].toString();
        rec.calls.clear();
        const QJsonObject cg = call("native.gdb", {{"target", "core:" + coreId + ",file:E-0001"}}, ctx).toObject();
        const QString ct = rec.texts().value(0);
        CHECK(ct.contains("'core-file \"" + kase->evidenceFile(coreId) + "\"'"));
        CHECK(ct.contains("file " + kase->evidenceFile("E-0001")));
        CHECK(!ct.contains("target remote"));
        const QJsonArray inputs = kase->derivedItem(cg["derived"].toString())["inputs"].toArray();
        CHECK(inputs.size() == 2 && inputs[0].toString() == "E-0001");
        rec.calls.clear();
        const QJsonObject fg = call("native.gdb", {{"target", "file:E-0001"}}, ctx).toObject();
        CHECK(fg["note"].toString().contains("Do not `run`"));

        // a pane asked for without nebula cannot open: the empty artifact is discarded (recorded), and its id is not used again
        Ctx headless;
        headless.actor = "native";
        headless.cwd = caseDir;
        const int before = kase->derived().size();
        CHECK_THROWS(call("native.gdb", {{"target", "qemu:1234"}, {"batch", false}}, headless), "nebula");
        CHECK(kase->derived().size() == before);
        const QJsonObject discarded = lastCall(*kase, "derived.discarded");
        CHECK_EQ(discarded["details"].toObject()["kind"].toString(), "gdb-session");
        const QString gone = discarded["details"].toObject()["id"].toString();
        const QJsonObject next = call("native.gdb", {{"target", "qemu:1234"}}, ctx).toObject();
        CHECK(!gone.isEmpty() && next["derived"].toString() != gone);
    }

    // native.gdb as a batch: when there is no nebula window, or when asked for
    if (fakes && python) {
        Ctx headless;
        headless.actor = "native";
        headless.cwd = caseDir;
        const QJsonObject b = call("native.gdb", {{"target", "qemu:1234"}, {"commands", QJsonArray{"info registers", "bt"}}}, headless).toObject();
        CHECK_EQ(b["mode"].toString(), "batch");
        CHECK(b["sealed"].toBool());
        CHECK(b["exit"].toInt() == 0);
        CHECK(b["note"].toString().contains("no nebula window"));
        const QJsonObject bd = kase->derivedItem(b["derived"].toString());
        CHECK_EQ(bd["kind"].toString(), "gdb-session");
        CHECK_EQ(bd["status"].toString(), "sealed");
        const QString out = b["output"].toString();
        CHECK(out.contains("+iex set auto-load off"));
        CHECK(out.contains("+iex set auto-connect-native-target off"));
        CHECK(out.contains("+target remote localhost:1234"));
        CHECK(out.indexOf("+target remote") < out.indexOf("+info registers") && out.indexOf("+info registers") < out.indexOf("+bt"));
        CHECK(out.contains("tz UTC") && out.contains("debuginfod []"));
        CHECK(out.contains("cwd " + QDir(b["dir"].toString()).canonicalPath()) || out.contains("cwd " + b["dir"].toString()));
        CHECK(QFileInfo(b["dir"].toString() + "/gdb.stdout.txt").isFile());
        CHECK(readAll(b["dir"].toString() + "/session.json").contains("\"batch\""));
        const QJsonObject ran = lastCall(*kase, "tool.run")["details"].toObject();
        CHECK_EQ(ran["tool"].toString(), "gdb");
        CHECK_EQ(ran["tz"].toString(), "UTC");
        // asked for with the window there: no pane
        rec.calls.clear();
        const QJsonObject b2 = call("native.gdb", {{"target", "file:E-0001"}, {"batch", true}, {"commands", QJsonArray{"info functions", "dump binary memory mem.bin 0 1"}}},
                                    ctx).toObject();
        CHECK(rec.calls.isEmpty());
        CHECK_EQ(b2["mode"].toString(), "batch");
        CHECK(b2["output"].toString().contains("+file " + kase->evidenceFile("E-0001")));
        // the commands are checked as for a pane
        CHECK_THROWS(call("native.gdb", {{"target", "file:E-0001"}, {"commands", QJsonArray{"shell id"}}}, headless), "refused");
        // a gdb that does not end in time is stopped, and the attempt kept as failed
        qputenv("FAKE_GDB_SLEEP", "5");
        CHECK_THROWS(call("native.gdb", {{"target", "file:E-0001"}, {"batch", true}, {"timeout", 1}}, ctx), "did not finish within 1 s");
        qunsetenv("FAKE_GDB_SLEEP");
        CHECK_EQ(kase->derived().last().toObject()["status"].toString(), "failed");
        CHECK_THROWS(call("native.gdb", {{"target", "file:E-0001"}, {"batch", true}, {"timeout", 0}}, ctx), "1 to 3600");
    }

    // native.lldb with the fake adb and the fake NDK
    if (fakes && python) {
        const QString adbLog = tmp.path() + "/adb.log";
        qputenv("FAKE_ADB_LOG", adbLog.toUtf8());
        const auto adbCalls = [&] { return QString::fromUtf8(readAll(adbLog)); };

        // refusals come before any adb call
        TestEnv::unlink(adbLog);
        rec.calls.clear();
        CHECK_THROWS(call("native.lldb", {{"serial", "R58M12345"}, {"package", "com.example.app"}}, ctx), "out of scope");
        CHECK_EQ(outcome("native.lldb"), "refused");
        CHECK_THROWS(call("native.lldb", {{"serial", "emulator-5554"}, {"package", "com.other.app"}}, ctx), "out of scope");
        CHECK_EQ(outcome("native.lldb"), "refused");
        kase->patchScope({{"expires", "2000-01-01"}}, "examiner");
        CHECK_THROWS(call("native.lldb", {{"serial", "emulator-5554"}, {"package", "com.example.app"}}, ctx), "expired");
        CHECK_EQ(outcome("native.lldb"), "refused");
        kase->patchScope({{"expires", ""}}, "examiner");
        CHECK(adbCalls().isEmpty());
        CHECK(rec.calls.isEmpty());

        // a release build: refused once run-as says so, before anything is pushed
        TestEnv::unlink(adbLog);
        const int before = kase->derived().size();
        CHECK_THROWS(call("native.lldb", {{"serial", "emulator-5554"}, {"package", "com.example.release"}}, ctx), "not debuggable");
        CHECK_EQ(outcome("native.lldb"), "refused");
        CHECK(adbCalls().contains("run-as com.example.release id"));
        CHECK(!adbCalls().contains("push"));
        CHECK(kase->derived().size() == before);
        CHECK(rec.calls.isEmpty());

        // a setup that stops before the device changed: a failed artifact, nothing for native.lldb_stop
        qputenv("FAKE_ADB_FAIL", "push");
        CHECK_THROWS(call("native.lldb", {{"serial", "emulator-5554"}, {"package", "com.example.app"}}, ctx), "adb push of lldb-server failed");
        QJsonObject failed = kase->derived().last().toObject();
        CHECK_EQ(failed["kind"].toString(), "lldb-session");
        CHECK_EQ(failed["status"].toString(), "failed");
        CHECK(!kase->state().contains("native.lldb"));
        // one that stops after: the changes are remembered, and native.lldb_stop undoes them
        qputenv("FAKE_ADB_FAIL", "forward");
        CHECK_THROWS(call("native.lldb", {{"serial", "emulator-5554"}, {"package", "com.example.app"}}, ctx), "native.lldb_stop removes it");
        failed = kase->derived().last().toObject();
        CHECK_EQ(failed["status"].toString(), "failed");
        CHECK(kase->state()["native.lldb"].toObject()["device_changes"].toArray().size() == 2);
        qunsetenv("FAKE_ADB_FAIL");
        const QJsonObject undo = call("native.lldb_stop", {}, ctx).toObject();
        CHECK(undo["done"].toArray().size() == 4);
        CHECK(!undo.contains("finish"));   // a failed artifact is closed already
        CHECK(!kase->state().contains("native.lldb"));
        CHECK(rec.calls.isEmpty());

        TestEnv::unlink(adbLog);
        rec.calls.clear();
        const QJsonObject l = call("native.lldb", {{"serial", "emulator-5554"}, {"package", "com.example.app"}}, ctx).toObject();
        CHECK_EQ(l["abi"].toString(), "arm64-v8a");
        CHECK(l["lldb_server"].toObject()["path"].toString().contains("27.0.12077973"));
        CHECK(l["panes"].toObject()["server"].toInt() == 7 && l["panes"].toObject()["lldb"].toInt() == 7);
        CHECK(l["server_ready"].toBool());
        CHECK_EQ(l["pid"].toString(), "12345");
        const QString log = adbCalls();
        CHECK(log.contains("-s emulator-5554 shell getprop ro.product.cpu.abi"));
        CHECK(log.contains("push " + l["lldb_server"].toObject()["path"].toString() + " /data/local/tmp/lldb-server"));
        CHECK(log.contains("run-as com.example.app sh -c 'mkdir -p /data/data/com.example.app/lldb/bin"));
        CHECK(log.contains("forward tcp:5039 tcp:5039"));
        // every adb command is in the custody log, the readiness polls included
        CHECK(QJsonDocument(kase->custody(200)).toJson().contains("pidof lldb-server"));
        const QStringList texts = rec.texts();
        CHECK(texts.size() == 2);
        CHECK(texts.value(0).contains("run-as com.example.app /data/data/com.example.app/lldb/bin/lldb-server platform --server --listen 127.0.0.1:5039"));
        const QString lt = texts.value(1);
        CHECK(lt.startsWith("env 'ANDROID_SERIAL=emulator-5554' 'DEBUGINFOD_URLS=' "));
        CHECK(lt.contains("platform select remote-android"));
        CHECK(lt.contains(" --no-lldbinit "));
        CHECK(lt.contains("target.load-script-from-symbol-file false"));
        CHECK(lt.contains("platform connect connect://emulator-5554:5039"));
        CHECK(lt.contains("process attach -n com.example.app"));
        CHECK(lt.contains("interpreter.save-session-directory " + l["dir"].toString()));
        CHECK(lt.indexOf("platform select") < lt.indexOf("platform connect") && lt.indexOf("platform connect") < lt.indexOf("process attach"));
        CHECK_EQ(kase->derivedItem(l["derived"].toString())["kind"].toString(), "lldb-session");
        CHECK(l["device_changes"].toArray().size() == 3);
        CHECK(QJsonDocument(kase->custody(10)).toJson().contains("native.lldb.device_changes"));

        TestEnv::unlink(adbLog);
        const QJsonObject st = call("native.lldb_stop", {}, ctx).toObject();
        CHECK(st["failed"].toArray().isEmpty());
        CHECK(st["done"].toArray().size() == 4);
        const QString stopLog = adbCalls();
        CHECK(stopLog.contains("forward --remove tcp:5039"));
        CHECK(stopLog.contains("shell rm -f /data/local/tmp/lldb-server"));
        CHECK(stopLog.contains("run-as com.example.app rm -rf /data/data/com.example.app/lldb"));
        CHECK(!kase->state().contains("native.lldb"));
        CHECK(QFileInfo(l["dir"].toString() + "/cleanup.json").isFile());
        CHECK_THROWS(call("native.lldb_stop", {}, ctx), "no lldb session");
        qunsetenv("FAKE_ADB_LOG");
    }

    // native.rizin and native.ghidra: panes on the read-only original
    if (fakes) {
        rec.calls.clear();
        const QJsonObject r = call("native.rizin", {{"evidence", "E-0001"}}, ctx).toObject();
        const QString rt = rec.texts().value(0);
        CHECK(rt.contains(kase->evidenceFile("E-0001")));
        CHECK(!rt.contains(" -w"));
        CHECK(QFileInfo(r["dir"].toString() + "/README.md").isFile());
        CHECK_EQ(kase->derivedItem(r["derived"].toString())["kind"].toString(), "rizin-session");
        rec.calls.clear();
        const QJsonObject gh = call("native.ghidra", {{"evidence", "E-0001"}, {"processor", "AARCH64:LE:64:v8A"}}, ctx).toObject();
        const QString gt = rec.texts().value(0);
        const QString gdir = gh["dir"].toString();
        CHECK(gt.contains(gdir + " project -import " + kase->evidenceFile("E-0001") + " -overwrite -log " + gdir + "/analysis.log"));
        CHECK(gt.contains("-processor AARCH64:LE:64:v8A"));
        CHECK_EQ(gh["project"].toString(), gdir + "/project.gpr");
        CHECK_EQ(kase->derivedItem(gh["derived"].toString())["kind"].toString(), "ghidra");
        CHECK_THROWS(call("native.ghidra", {{"evidence", "E-0001"}, {"processor", "ARM; rm -rf /"}}, ctx), "language id");
        // without nebula: discarded, not removed by hand
        Ctx headless;
        headless.actor = "native";
        headless.cwd = caseDir;
        const int before = kase->derived().size();
        CHECK_THROWS(call("native.rizin", {{"evidence", "E-0001"}}, headless), "nebula");
        CHECK_THROWS(call("native.ghidra", {{"evidence", "E-0001"}}, headless), "nebula");
        CHECK(kase->derived().size() == before);
        CHECK_EQ(lastCall(*kase, "derived.discarded")["details"].toObject()["kind"].toString(), "ghidra");
    }

    // The case still verifies after all of it, and the clear key, its plain hash and the password file(1) printed are
    // nowhere but in the evidence (and in the decoded APK stand-in, which holds a library with the key)
    {
        const QJsonObject v = kase->verify();
        CHECK(v["chain"].toObject()["ok"].toBool());
        for (const QJsonValue &e : v["evidence"].toArray()) CHECK(e.toObject()["ok"].toBool());
        for (const QJsonValue &e : v["derived"].toArray()) CHECK(e.toObject()["ok"].toBool());
        const QStringList skip{kase->dir() + "/evidence/", kase->derivedDir(decodedId) + "/"};
        CHECK_EQ(holding(kase->dir(), kAwsKey, skip).join(", "), "");
        CHECK_EQ(holding(kase->dir(), keyHash, {}).join(", "), "");
        CHECK_EQ(holding(kase->dir(), filePassword, {}).join(", "), "");
    }

    std::printf(failures ? "%d failure(s)\n" : "ok\n", failures);
    return failures ? 1 : 0;
}
