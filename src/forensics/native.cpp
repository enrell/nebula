#include "native.h"
#include "case.h"
#include "patterns.h"
#include "runner.h"
#include <QByteArrayView>
#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>
#include <QSysInfo>
#include <QTemporaryDir>
#include <QThread>
#include <QVersionNumber>
#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <optional>

namespace Fx::Native {

// --- the ELF parser ---------------------------------------------------------------------------------------------

namespace {

// What one file can make the parser do. A hostile header can declare billions of entries; past these limits the
// rest is skipped and said so in "problems".
constexpr quint64 kMaxTable = 65536;       // program or section headers
constexpr quint64 kMaxSymbols = 2000000;   // entries of one symbol table
constexpr quint64 kMaxDynamic = 20000;     // dynamic entries
constexpr quint64 kMaxString = 4096;       // one name
constexpr int kMaxListed = 20000;          // exports, imports, JNI entry points, NEEDED and sections kept in the full record
constexpr int kMaxProblems = 200;
constexpr int kMaxNameChars = 300;         // of one listed name; its full length is kept beside it
constexpr qint64 kNameBudget = 4 << 20;    // characters of names in all the lists together
constexpr int kMaxNotes = 4096;            // notes read from all note areas together
constexpr int kMaxProperties = 1024;       // GNU properties read from all notes together
// Code is around 5.5 to 6.5 bits per byte and text far less; compressed or encrypted bytes come close to 8.
constexpr double kHighEntropy = 7.2;
constexpr quint64 kEntropyMinSize = 512;   // smaller regions say little either way

// The ELF constants used here (System V ABI, GNU and Android extensions)
constexpr quint32 PT_LOAD = 1, PT_DYNAMIC = 2, PT_INTERP = 3, PT_NOTE = 4, PT_GNU_STACK = 0x6474e551, PT_GNU_RELRO = 0x6474e552;
constexpr quint32 SHT_SYMTAB = 2, SHT_STRTAB = 3, SHT_DYNAMIC = 6, SHT_NOTE = 7, SHT_NOBITS = 8, SHT_DYNSYM = 11;
constexpr quint64 SHF_ALLOC = 0x2, SHF_EXECINSTR = 0x4, SHF_COMPRESSED = 0x800;
constexpr quint64 DT_NULL = 0, DT_NEEDED = 1, DT_HASH = 4, DT_STRTAB = 5, DT_SYMTAB = 6, DT_STRSZ = 10, DT_SYMENT = 11, DT_SONAME = 14,
                  DT_RPATH = 15, DT_TEXTREL = 22, DT_BIND_NOW = 24, DT_RUNPATH = 29, DT_FLAGS = 30, DT_GNU_HASH = 0x6ffffef5,
                  DT_FLAGS_1 = 0x6ffffffb;
constexpr quint64 DF_TEXTREL = 0x4, DF_BIND_NOW = 0x8, DF_1_NOW = 0x1, DF_1_PIE = 0x08000000;
constexpr int ET_REL = 1, ET_EXEC = 2, ET_DYN = 3, ET_CORE = 4;
constexpr int EM_386 = 3, EM_ARM = 40, EM_X86_64 = 62, EM_AARCH64 = 183, EM_RISCV = 243;

// A read outside the data. Thrown by Bytes, caught where a structure is read, so one bad table costs only that table.
struct Bad {
    QString why;
};

class Bytes {
public:
    Bytes(const QByteArray &d, bool big) : m_p(reinterpret_cast<const uchar *>(d.constData())), m_n(quint64(d.size())), m_big(big) {}
    quint64 size() const { return m_n; }
    bool has(quint64 off, quint64 len) const { return off <= m_n && len <= m_n - off; }
    quint64 u(quint64 off, int width) const {
        if (!has(off, quint64(width)))
            throw Bad{QString("a %1-byte read at offset %2 is past the end of the file (%3 bytes)").arg(width).arg(off).arg(m_n)};
        quint64 v = 0;
        for (int i = 0; i < width; ++i) v |= quint64(m_p[off + i]) << (8 * (m_big ? width - 1 - i : i));
        return v;
    }
    quint32 u8(quint64 off) const { return quint32(u(off, 1)); }
    quint32 u16(quint64 off) const { return quint32(u(off, 2)); }
    quint32 u32(quint64 off) const { return quint32(u(off, 4)); }
    quint64 u64(quint64 off) const { return u(off, 8); }
    // A NUL-terminated string starting at off, cut at end (or at kMaxString)
    QString cstr(quint64 off, quint64 end) const {
        end = std::min(end, m_n);
        if (off >= end) return {};
        const quint64 stop = std::min(end, off + kMaxString);
        quint64 i = off;
        while (i < stop && m_p[i]) ++i;
        return QString::fromUtf8(reinterpret_cast<const char *>(m_p + off), qsizetype(i - off));
    }
    QByteArray slice(quint64 off, quint64 len) const {
        if (!has(off, len)) return {};
        return QByteArray(reinterpret_cast<const char *>(m_p + off), qsizetype(len));
    }
    double entropyOf(quint64 off, quint64 len) const {
        if (!has(off, len)) return 0;
        return entropy(reinterpret_cast<const char *>(m_p + off), qint64(len));
    }

private:
    const uchar *m_p;
    quint64 m_n;
    bool m_big;
};

QString hex(quint64 v) { return "0x" + QString::number(v, 16); }
// Offsets and sizes from a hostile file can be any 64-bit value; JSON numbers stay exact only up to 2^53.
QJsonValue jnum(quint64 v) { return v <= (quint64(1) << 53) ? QJsonValue(qint64(v)) : QJsonValue(hex(v)); }
double round3(double x) { return std::round(x * 1000) / 1000; }
quint64 alignUp(quint64 v, quint64 a) { return (v + a - 1) & ~(a - 1); }

QString machineName(int m) {
    switch (m) {
    case 0: return "none";
    case 2: return "SPARC";
    case 3: return "x86";
    case 4: return "m68k";
    case 8: return "MIPS";
    case 10: return "MIPS RS3000 LE";
    case 15: return "PA-RISC";
    case 18: return "SPARC32+";
    case 20: return "PowerPC";
    case 21: return "PowerPC64";
    case 22: return "S/390";
    case 40: return "ARM";
    case 42: return "SuperH";
    case 43: return "SPARC V9";
    case 50: return "IA-64";
    case 62: return "x86-64";
    case 83: return "AVR";
    case 93: return "ARCompact";
    case 94: return "Xtensa";
    case 105: return "MSP430";
    case 164: return "Hexagon";
    case 183: return "AArch64";
    case 189: return "MicroBlaze";
    case 195: return "ARCv2";
    case 243: return "RISC-V";
    case 247: return "BPF";
    case 258: return "LoongArch";
    }
    return QString("unknown (%1)").arg(m);
}

QString androidAbiOf(int machine, bool is64) {
    switch (machine) {
    case EM_AARCH64: return "arm64-v8a";
    case EM_ARM: return "armeabi-v7a";
    case EM_386: return "x86";
    case EM_X86_64: return "x86_64";
    case EM_RISCV: return is64 ? "riscv64" : QString();
    }
    return {};
}

QString osabiName(int v) {
    switch (v) {
    case 0: return "SYSV";
    case 1: return "HP-UX";
    case 2: return "NetBSD";
    case 3: return "GNU/Linux";
    case 6: return "Solaris";
    case 7: return "AIX";
    case 8: return "IRIX";
    case 9: return "FreeBSD";
    case 12: return "OpenBSD";
    case 64: return "ARM EABI";
    case 97: return "ARM";
    case 255: return "standalone";
    }
    return QString::number(v);
}

QString typeName(int t) {
    switch (t) {
    case 0: return "NONE";
    case ET_REL: return "REL";
    case ET_EXEC: return "EXEC";
    case ET_DYN: return "DYN";
    case ET_CORE: return "CORE";
    }
    return hex(quint64(t));
}

QString segTypeName(quint32 t, int machine) {
    switch (t) {
    case 0: return "NULL";
    case PT_LOAD: return "LOAD";
    case PT_DYNAMIC: return "DYNAMIC";
    case PT_INTERP: return "INTERP";
    case PT_NOTE: return "NOTE";
    case 5: return "SHLIB";
    case 6: return "PHDR";
    case 7: return "TLS";
    case 0x6474e550: return "GNU_EH_FRAME";
    case PT_GNU_STACK: return "GNU_STACK";
    case PT_GNU_RELRO: return "GNU_RELRO";
    case 0x6474e553: return "GNU_PROPERTY";
    case 0x6474e554: return "GNU_SFRAME";
    }
    if (t == 0x70000001 && machine == EM_ARM) return "ARM_EXIDX";
    return hex(t);
}

QString secTypeName(quint32 t) {
    switch (t) {
    case 0: return "NULL";
    case 1: return "PROGBITS";
    case SHT_SYMTAB: return "SYMTAB";
    case SHT_STRTAB: return "STRTAB";
    case 4: return "RELA";
    case 5: return "HASH";
    case SHT_DYNAMIC: return "DYNAMIC";
    case SHT_NOTE: return "NOTE";
    case SHT_NOBITS: return "NOBITS";
    case 9: return "REL";
    case 10: return "SHLIB";
    case SHT_DYNSYM: return "DYNSYM";
    case 14: return "INIT_ARRAY";
    case 15: return "FINI_ARRAY";
    case 16: return "PREINIT_ARRAY";
    case 17: return "GROUP";
    case 18: return "SYMTAB_SHNDX";
    case 19: return "RELR";
    case 0x60000001: return "ANDROID_REL";
    case 0x60000002: return "ANDROID_RELA";
    case 0x6fffff00: return "ANDROID_RELR";
    case 0x6ffffff6: return "GNU_HASH";
    case 0x6ffffffd: return "VERDEF";
    case 0x6ffffffe: return "VERNEED";
    case 0x6fffffff: return "VERSYM";
    case 0x70000001: return "ARM_EXIDX";
    case 0x70000003: return "ARM_ATTRIBUTES";
    }
    return hex(t);
}

QString symTypeName(int t) {
    switch (t) {
    case 0: return "NOTYPE";
    case 1: return "OBJECT";
    case 2: return "FUNC";
    case 3: return "SECTION";
    case 4: return "FILE";
    case 5: return "COMMON";
    case 6: return "TLS";
    case 10: return "IFUNC";
    }
    return QString::number(t);
}

QString segFlags(quint32 f) { return QString(f & 4 ? "r" : "-") + (f & 2 ? "w" : "-") + (f & 1 ? "x" : "-"); }

QString secFlags(quint64 f) {
    static const std::array<std::pair<quint64, char>, 10> letters{
        {{0x1, 'W'}, {0x2, 'A'}, {0x4, 'X'}, {0x10, 'M'}, {0x20, 'S'}, {0x40, 'I'}, {0x80, 'L'}, {0x200, 'G'}, {0x400, 'T'}, {0x800, 'C'}}};
    QString s;
    for (const auto &[bit, c] : letters)
        if (f & bit) s += QChar(c);
    return s;
}

QJsonArray flagNames(quint64 v, const std::initializer_list<std::pair<quint64, const char *>> &names) {
    QJsonArray out;
    for (const auto &[bit, name] : names)
        if (v & bit) out << QString(name);
    return out;
}

struct Seg {
    quint32 type = 0, flags = 0;
    quint64 offset = 0, vaddr = 0, filesz = 0, memsz = 0, align = 0;
};

struct Sec {
    QString name;
    quint32 nameOff = 0, type = 0, link = 0, info = 0;
    quint64 flags = 0, addr = 0, offset = 0, size = 0, align = 0, entsize = 0;
};

struct Sym {
    QString name;
    quint64 value = 0, size = 0;
    quint32 info = 0, other = 0, shndx = 0;
};

struct Dyn {
    quint64 tag, val;
};

class Elf {
public:
    Elf(const QByteArray &data, bool is64, bool big)
        : m_data(data), b(data, big), is64(is64), big(big), m_budget(4 * quint64(data.size()) + (quint64(64) << 20)) {}
    QJsonObject parse();

private:
    const QByteArray &m_data;
    Bytes b;
    bool is64, big;
    int type = 0, machine = 0;
    quint64 phoff = 0, shoff = 0, phentsize = 0, shentsize = 0, phnum = 0, shnum = 0, shstrndx = 0;
    QList<Seg> segs;
    QList<Sec> secs;
    QStringList problems;
    // Bytes the parser may still go over (entropy, the .comment strings, note areas): headers can point every
    // section and segment at the whole file, which would make the work grow with their number times its size
    quint64 m_budget;
    bool m_budgetNoted = false;
    qint64 m_names = kNameBudget;   // characters of names the lists may still hold
    bool m_namesNoted = false;
    int m_notes = 0, m_properties = 0;
    QSet<QPair<quint64, quint64>> m_noteAreas;   // (offset, size) of the note areas read: each is read once

    quint64 w() const { return is64 ? 8 : 4; }   // an address or offset
    quint64 word(quint64 off) const { return b.u(off, int(w())); }
    void problem(const QString &p) {
        if (problems.size() < kMaxProblems) problems << p;
    }
    // Runs one step; a read past the end makes it a problem instead of the end of the parse.
    void guarded(const QString &what, const std::function<void()> &fn) {
        try {
            fn();
        } catch (const Bad &e) {
            problem(what + ": " + e.why);
        }
    }
    bool span(quint64 off, quint64 size, quint64 *end, const QString &what);
    bool charge(quint64 len);
    std::optional<double> measure(quint64 off, quint64 len);
    QString listed(const QString &name);
    bool listable(const QString &name);
    std::optional<quint64> fileOffset(quint64 vaddr) const;
    Sec readSec(quint64 e) const;
    void readSectionTable();
    void readSegments();
    void nameSections();
    void noteArea(quint64 off, quint64 size, quint64 align, QJsonObject &notes);
    void note(const QString &name, quint64 type, quint64 desc, quint64 size, QJsonObject &notes);
    void properties(quint64 desc, quint64 size, QJsonObject &notes);
    QList<Dyn> readDynamic();
    bool dynstr(const QList<Dyn> &dyn, quint64 *start, quint64 *end);
    bool strtabOf(const Sec &s, quint64 *start, quint64 *end);
    void forSymbols(quint64 off, quint64 count, quint64 entsize, quint64 strStart, quint64 strEnd, bool haveStr, const QString &what,
                    const std::function<void(const Sym &)> &fn);
    quint64 gnuHashCount(quint64 off) const;
};

// [off, off + size) clipped to the file. False (with a problem) when it starts past the end.
bool Elf::span(quint64 off, quint64 size, quint64 *end, const QString &what) {
    if (off > b.size()) {
        problem(QString("%1 at offset %2 is past the end of the file (%3 bytes)").arg(what).arg(off).arg(b.size()));
        return false;
    }
    if (size > b.size() - off) {
        problem(QString("%1 (%2 bytes at offset %3) is cut short by the end of the file").arg(what).arg(size).arg(off));
        *end = b.size();
        return true;
    }
    *end = off + size;
    return true;
}

// Takes len bytes of work from the budget; false (said once in problems) when it is spent
bool Elf::charge(quint64 len) {
    if (len > m_budget) {
        if (!m_budgetNoted)
            problem("work budget spent: entropy, .comment and notes not read for every region (the headers describe many times more data than the file holds)");
        m_budgetNoted = true;
        return false;
    }
    m_budget -= len;
    return true;
}

std::optional<double> Elf::measure(quint64 off, quint64 len) {
    if (!charge(len)) return std::nullopt;
    return round3(b.entropyOf(off, len));
}

// A name as a list holds it: at most kMaxNameChars, with its full length said when cut
QString Elf::listed(const QString &name) {
    if (name.size() <= kMaxNameChars) return name;
    return name.left(kMaxNameChars) + QString("…(%1 chars)").arg(name.size());
}

// Whether the lists may hold one more name: false (said once) when the names already listed fill the budget
bool Elf::listable(const QString &name) {
    const qint64 n = std::min<qint64>(name.size(), kMaxNameChars + 16);
    if (n > m_names) {
        if (!m_namesNoted) problem(QString("names past %1 characters in all are counted, not listed").arg(kNameBudget));
        m_namesNoted = true;
        return false;
    }
    m_names -= n;
    return true;
}

// Where a virtual address lives in the file, through the PT_LOAD segments (what the loader maps)
std::optional<quint64> Elf::fileOffset(quint64 vaddr) const {
    for (const Seg &s : segs) {
        if (s.type != PT_LOAD || vaddr < s.vaddr || vaddr - s.vaddr >= s.filesz) continue;
        const quint64 off = s.offset + (vaddr - s.vaddr);
        if (off >= s.offset) return off;   // else it wrapped around
    }
    return std::nullopt;
}

Sec Elf::readSec(quint64 e) const {
    Sec s;
    s.nameOff = b.u32(e);
    s.type = b.u32(e + 4);
    if (is64) {
        s.flags = b.u64(e + 8);
        s.addr = b.u64(e + 16);
        s.offset = b.u64(e + 24);
        s.size = b.u64(e + 32);
        s.link = b.u32(e + 40);
        s.info = b.u32(e + 44);
        s.align = b.u64(e + 48);
        s.entsize = b.u64(e + 56);
    } else {
        s.flags = b.u32(e + 8);
        s.addr = b.u32(e + 12);
        s.offset = b.u32(e + 16);
        s.size = b.u32(e + 20);
        s.link = b.u32(e + 24);
        s.info = b.u32(e + 28);
        s.align = b.u32(e + 32);
        s.entsize = b.u32(e + 36);
    }
    return s;
}

void Elf::readSectionTable() {
    if (shoff == 0) {
        if (shnum) problem(QString("%1 section headers declared but e_shoff is 0").arg(shnum));
        return;
    }
    const quint64 need = is64 ? 64 : 40;
    if (shentsize < need) {
        problem(QString("section header size %1 is smaller than %2: section headers skipped").arg(shentsize).arg(need));
        return;
    }
    if (!b.has(shoff, need)) {
        problem(QString("the section header table at offset %1 is past the end of the file (%2 bytes)").arg(shoff).arg(b.size()));
        return;
    }
    // Extended numbering: when the counts do not fit the header, section 0 holds them.
    const Sec s0 = readSec(shoff);
    if (shnum == 0) shnum = s0.size;
    if (shstrndx == 0xffff) shstrndx = s0.link;
    if (phnum == 0xffff) phnum = s0.info;
    const quint64 fits = (b.size() - shoff) / shentsize;
    quint64 n = shnum;
    if (n > fits) {
        problem(QString("%1 section headers declared at offset %2, only %3 fit in the file").arg(shnum).arg(shoff).arg(fits));
        n = fits;
    }
    if (n > kMaxTable) {
        problem(QString("%1 section headers: only the first %2 examined").arg(n).arg(kMaxTable));
        n = kMaxTable;
    }
    for (quint64 i = 0; i < n; ++i) secs << readSec(shoff + i * shentsize);
}

void Elf::readSegments() {
    if (phoff == 0 || phnum == 0) return;
    const quint64 need = is64 ? 56 : 32;
    if (phentsize < need) {
        problem(QString("program header size %1 is smaller than %2: program headers skipped").arg(phentsize).arg(need));
        return;
    }
    if (!b.has(phoff, need)) {
        problem(QString("the program header table at offset %1 is past the end of the file (%2 bytes)").arg(phoff).arg(b.size()));
        return;
    }
    const quint64 fits = (b.size() - phoff) / phentsize;
    quint64 n = phnum;
    if (n > fits) {
        problem(QString("%1 program headers declared at offset %2, only %3 fit in the file").arg(phnum).arg(phoff).arg(fits));
        n = fits;
    }
    if (n > kMaxTable) {
        problem(QString("%1 program headers: only the first %2 examined").arg(n).arg(kMaxTable));
        n = kMaxTable;
    }
    for (quint64 i = 0; i < n; ++i) {
        const quint64 e = phoff + i * phentsize;
        Seg s;
        s.type = b.u32(e);
        if (is64) {
            s.flags = b.u32(e + 4);
            s.offset = b.u64(e + 8);
            s.vaddr = b.u64(e + 16);
            s.filesz = b.u64(e + 32);
            s.memsz = b.u64(e + 40);
            s.align = b.u64(e + 48);
        } else {
            s.offset = b.u32(e + 4);
            s.vaddr = b.u32(e + 8);
            s.filesz = b.u32(e + 16);
            s.memsz = b.u32(e + 20);
            s.flags = b.u32(e + 24);
            s.align = b.u32(e + 28);
        }
        segs << s;
    }
}

void Elf::nameSections() {
    if (secs.isEmpty() || shstrndx == 0) return;
    if (shstrndx >= quint64(secs.size())) {
        problem(QString("the section name table index %1 is out of range (%2 sections)").arg(shstrndx).arg(secs.size()));
        return;
    }
    const Sec st = secs[qsizetype(shstrndx)];
    quint64 end = 0;
    if (!span(st.offset, st.size, &end, "the section name table")) return;
    int bad = 0;
    for (Sec &s : secs) {
        if (s.nameOff >= end - st.offset) {
            if (s.nameOff) ++bad;
            continue;
        }
        s.name = b.cstr(st.offset + s.nameOff, end);
    }
    if (bad) problem(QString("%1 section names point outside the section name table").arg(bad));
}

void Elf::noteArea(quint64 off, quint64 size, quint64 align, QJsonObject &notes) {
    // the same area named by many headers is read once
    if (m_noteAreas.contains(qMakePair(off, size))) return;
    if (m_noteAreas.size() < int(kMaxTable)) m_noteAreas.insert(qMakePair(off, size));
    quint64 end = 0;
    if (!span(off, size, &end, "a note area")) return;
    if (!charge(end - off)) return;
    // Padding aligns positions within the area, not the name's length: with 8-byte notes (GNU properties) the
    // 12-byte header and a 4-byte name already end on a boundary.
    quint64 p = off;
    for (int n = 0; n < 512 && p < end && end - p >= 12; ++n) {
        if (m_notes >= kMaxNotes) {
            problem(QString("more than %1 notes: the rest not read").arg(kMaxNotes));
            return;
        }
        ++m_notes;
        const quint64 namesz = b.u32(p), descsz = b.u32(p + 4), ntype = b.u32(p + 8);
        const quint64 nameOff = p + 12;
        const quint64 descOff = off + alignUp(nameOff + namesz - off, align);
        if (descOff > end || descsz > end - descOff) {
            problem(QString("the note at offset %1 runs past its area").arg(p));
            return;
        }
        note(b.cstr(nameOff, std::min(nameOff + namesz, end)), ntype, descOff, descsz, notes);
        p = off + alignUp(descOff + descsz - off, align);
    }
}

void Elf::note(const QString &name, quint64 ntype, quint64 desc, quint64 size, QJsonObject &notes) {
    if (name == "GNU" && ntype == 3) {
        notes["build_id"] = QString::fromLatin1(b.slice(desc, std::min<quint64>(size, 64)).toHex());
    } else if (name == "GNU" && ntype == 1 && size >= 16) {
        static const char *os[] = {"Linux", "Hurd", "Solaris", "FreeBSD"};
        const quint32 o = b.u32(desc);
        notes["gnu_abi"] = QString("%1 %2.%3.%4").arg(o < 4 ? QString(os[o]) : QString::number(o)).arg(b.u32(desc + 4)).arg(b.u32(desc + 8)).arg(b.u32(desc + 12));
    } else if (name == "GNU" && ntype == 5) {
        properties(desc, size, notes);
    } else if (name == "Android" && ntype == 1 && size >= 4) {
        notes["android_api"] = qint64(b.u32(desc));
        if (size >= 132) notes["android_ndk"] = (b.cstr(desc + 4, desc + 68) + " " + b.cstr(desc + 68, desc + 132)).trimmed();
    } else if (name == "Go" && ntype == 4) {
        notes["go_build_id"] = b.cstr(desc, desc + size);
    }
}

// GNU property notes say whether the code was built for control-flow protection: Intel CET (IBT, shadow stack) and
// Arm BTI and pointer authentication.
void Elf::properties(quint64 desc, quint64 size, QJsonObject &notes) {
    const quint64 end = desc + size, a = is64 ? 8 : 4;
    QJsonObject props = notes["properties"].toObject();
    quint64 p = desc;
    for (int n = 0; n < 64 && p < end && end - p >= 8; ++n) {
        if (m_properties >= kMaxProperties) {
            problem(QString("more than %1 GNU properties: the rest not read").arg(kMaxProperties));
            break;
        }
        ++m_properties;
        const quint32 t = b.u32(p), sz = b.u32(p + 4);
        const quint64 data = p + 8;
        if (sz > end - data) {
            problem("a GNU property runs past its note");
            break;
        }
        if (sz >= 4) {
            const quint32 bits = b.u32(data);
            if (t == 0xc0000002 && (machine == EM_X86_64 || machine == EM_386)) {
                props["ibt"] = bool(bits & 1);
                props["shstk"] = bool(bits & 2);
            } else if (t == 0xc0000000 && machine == EM_AARCH64) {
                props["bti"] = bool(bits & 1);
                props["pac"] = bool(bits & 2);
            }
        }
        p = data + alignUp(sz, a);
    }
    if (!props.isEmpty()) notes["properties"] = props;
}

QList<Dyn> Elf::readDynamic() {
    QList<Dyn> out;
    quint64 off = 0, size = 0;
    bool have = false;
    for (const Seg &s : segs)
        if (s.type == PT_DYNAMIC) {
            if (b.has(s.offset, 1)) {
                off = s.offset, size = s.filesz, have = true;
                break;
            }
            problem(QString("PT_DYNAMIC at offset %1 is past the end of the file").arg(s.offset));
        }
    if (!have)
        for (const Sec &s : secs)
            if (s.type == SHT_DYNAMIC) {
                if (b.has(s.offset, 1)) {
                    off = s.offset, size = s.size, have = true;
                    break;
                }
                problem(QString("the dynamic section at offset %1 is past the end of the file").arg(s.offset));
            }
    if (!have) return out;
    quint64 end = 0;
    if (!span(off, size, &end, "the dynamic table")) return out;
    const quint64 ent = 2 * w();
    for (quint64 p = off; p < end && end - p >= ent && quint64(out.size()) < kMaxDynamic; p += ent) {
        const quint64 tag = word(p), val = word(p + w());
        if (tag == DT_NULL) break;
        out << Dyn{tag, val};
    }
    return out;
}

bool Elf::strtabOf(const Sec &s, quint64 *start, quint64 *end) {
    if (s.link == 0 || s.link >= quint32(secs.size())) return false;
    const Sec &st = secs[qsizetype(s.link)];
    if (!span(st.offset, st.size, end, "the string table of " + (s.name.isEmpty() ? QString("a symbol table") : listed(s.name).left(80)))) return false;
    *start = st.offset;
    return true;
}

// The dynamic strings: DT_STRTAB (what the loader uses) mapped through the PT_LOAD segments, else the string table
// the dynamic section links to. Packers often strip the section headers, so the first is the one that matters.
bool Elf::dynstr(const QList<Dyn> &dyn, quint64 *start, quint64 *end) {
    quint64 addr = 0, sz = 0;
    bool hasAddr = false;
    for (const Dyn &d : dyn) {
        if (d.tag == DT_STRTAB) addr = d.val, hasAddr = true;
        else if (d.tag == DT_STRSZ) sz = d.val;
    }
    if (hasAddr) {
        if (const auto off = fileOffset(addr)) {
            if (sz == 0) sz = b.size() - *off;
            if (span(*off, sz, end, "the dynamic string table")) {
                *start = *off;
                return true;
            }
        }
    }
    for (const Sec &s : secs)
        if (s.type == SHT_DYNAMIC && strtabOf(s, start, end)) return true;
    if (hasAddr) problem("the dynamic string table (DT_STRTAB " + hex(addr) + ") is not inside any loaded segment");
    return false;
}

void Elf::forSymbols(quint64 off, quint64 count, quint64 entsize, quint64 strStart, quint64 strEnd, bool haveStr, const QString &what,
                     const std::function<void(const Sym &)> &fn) {
    const quint64 need = is64 ? 24 : 16;
    if (entsize == 0) entsize = need;
    if (entsize < need) {
        problem(QString("%1: entry size %2 is smaller than %3").arg(what).arg(entsize).arg(need));
        return;
    }
    if (off >= b.size()) {
        problem(QString("%1 at offset %2 is past the end of the file").arg(what).arg(off));
        return;
    }
    const quint64 fits = (b.size() - off) / entsize;
    if (count > fits) {
        problem(QString("%1 declares %2 symbols, only %3 fit in the file").arg(what).arg(count).arg(fits));
        count = fits;
    }
    if (count > kMaxSymbols) {
        problem(QString("%1 has %2 symbols: only the first %3 examined").arg(what).arg(count).arg(kMaxSymbols));
        count = kMaxSymbols;
    }
    quint64 bad = 0;
    for (quint64 i = 0; i < count; ++i) {
        const quint64 e = off + i * entsize;
        Sym s;
        const quint32 nameOff = b.u32(e);
        if (is64) {
            s.info = b.u8(e + 4);
            s.other = b.u8(e + 5);
            s.shndx = b.u16(e + 6);
            s.value = b.u64(e + 8);
            s.size = b.u64(e + 16);
        } else {
            s.value = b.u32(e + 4);
            s.size = b.u32(e + 8);
            s.info = b.u8(e + 12);
            s.other = b.u8(e + 13);
            s.shndx = b.u16(e + 14);
        }
        if (nameOff) {
            if (haveStr && nameOff < strEnd - strStart) s.name = b.cstr(strStart + nameOff, strEnd);
            else ++bad;
        }
        fn(s);
    }
    if (bad) problem(QString("%1: %2 symbol names point outside the string table").arg(what).arg(bad));
}

// The number of dynamic symbols from a GNU hash table: one past the last symbol any bucket chain reaches.
quint64 Elf::gnuHashCount(quint64 off) const {
    const quint64 nbuckets = b.u32(off), symoffset = b.u32(off + 4), bloom = b.u32(off + 8);
    const quint64 buckets = off + 16 + bloom * w();
    if (!b.has(buckets, nbuckets * 4)) throw Bad{"the GNU hash buckets are past the end of the file"};
    quint64 last = 0;
    for (quint64 i = 0; i < nbuckets; ++i) last = std::max<quint64>(last, b.u32(buckets + 4 * i));
    if (last < symoffset) return symoffset;
    const quint64 chain = buckets + 4 * nbuckets;
    for (quint64 idx = last; idx - last < kMaxSymbols; ++idx)
        if (b.u32(chain + 4 * (idx - symoffset)) & 1) return idx + 1;
    throw Bad{"a GNU hash chain does not end"};
}

QJsonObject Elf::parse() {
    QJsonObject o{{"format", "elf"}, {"class", is64 ? 64 : 32}, {"endian", big ? "big" : "little"}};
    o["osabi"] = osabiName(int(b.u8(7)));
    o["abi_version"] = int(b.u8(8));
    type = int(b.u16(16));
    machine = int(b.u16(18));
    if (const quint32 v = b.u32(20); v != 1) problem(QString("e_version is %1, not 1").arg(v));
    quint64 entry = 0, flags = 0;
    if (is64) {
        entry = b.u64(24), phoff = b.u64(32), shoff = b.u64(40), flags = b.u32(48);
        phentsize = b.u16(54), phnum = b.u16(56), shentsize = b.u16(58), shnum = b.u16(60), shstrndx = b.u16(62);
    } else {
        entry = b.u32(24), phoff = b.u32(28), shoff = b.u32(32), flags = b.u32(36);
        phentsize = b.u16(42), phnum = b.u16(44), shentsize = b.u16(46), shnum = b.u16(48), shstrndx = b.u16(50);
    }
    guarded("section headers", [&] { readSectionTable(); });
    guarded("program headers", [&] { readSegments(); });
    guarded("section names", [&] { nameSections(); });

    o["type"] = typeName(type);
    o["machine"] = machineName(machine);
    o["machine_id"] = machine;
    o["entry"] = hex(entry);
    o["flags"] = hex(flags);

    // segments, the interpreter, the stack and RELRO
    QString interp;
    bool gnuStack = false, stackExec = false, relro = false, hasDynamicSeg = false;
    QStringList highEntropy, hints;
    QJsonArray segsJ;
    for (const Seg &s : segs) {
        QJsonObject j{{"type", segTypeName(s.type, machine)}, {"flags", segFlags(s.flags)}, {"offset", jnum(s.offset)}, {"vaddr", hex(s.vaddr)},
                      {"filesz", jnum(s.filesz)}, {"memsz", jnum(s.memsz)}, {"align", jnum(s.align)}};
        if (s.type == PT_LOAD && s.filesz >= kEntropyMinSize) {
            quint64 end = 0;
            const auto e = span(s.offset, s.filesz, &end, "a PT_LOAD segment") ? measure(s.offset, end - s.offset) : std::nullopt;
            if (e) {
                j["entropy"] = *e;
                if (*e >= kHighEntropy && highEntropy.size() < kMaxProblems)
                    highEntropy << QString("%1 segment at %2 (%3 bits/byte)").arg((s.flags & 1) ? "executable" : "loaded", hex(s.offset)).arg(*e);
            }
        }
        if (s.type == PT_INTERP && interp.isEmpty()) {
            quint64 end = 0;
            if (span(s.offset, s.filesz, &end, "PT_INTERP")) interp = b.cstr(s.offset, end);
        }
        if (s.type == PT_GNU_STACK) gnuStack = true, stackExec = s.flags & 1;
        if (s.type == PT_GNU_RELRO) relro = true;
        if (s.type == PT_DYNAMIC) hasDynamicSeg = true;
        segsJ << j;
    }
    o["segments"] = segsJ;
    o["segment_count"] = qint64(segs.size());
    if (!interp.isEmpty()) o["interpreter"] = listed(interp);

    // sections, with the entropy of what each holds in the file
    bool hasSymtab = false, upxNames = false, commentRead = false;
    QJsonArray secsJ;
    QStringList comment;
    for (int i = 0; i < secs.size(); ++i) {
        const Sec &s = secs[i];
        QJsonObject j{{"index", i}, {"name", listed(s.name)}, {"type", secTypeName(s.type)}, {"flags", secFlags(s.flags)}, {"offset", jnum(s.offset)},
                      {"addr", hex(s.addr)}, {"size", jnum(s.size)}};
        if (s.name.size() > kMaxNameChars) j["name_length"] = qint64(s.name.size());
        if (s.type != SHT_NOBITS && s.type != 0 && s.size > 0) {
            quint64 end = 0;
            if (span(s.offset, s.size, &end, QString("section %1 (%2)").arg(i).arg(s.name.isEmpty() ? QString("unnamed") : listed(s.name).left(80)))) {
                if (end - s.offset < s.size) j["truncated"] = true;
                const double e = measure(s.offset, end - s.offset).value_or(0);
                if (j.contains("truncated") || e > 0) j["entropy"] = e;
                if (e >= kHighEntropy && end - s.offset >= kEntropyMinSize && (s.flags & SHF_ALLOC) && !(s.flags & SHF_COMPRESSED)) {
                    j["high_entropy"] = true;
                    if (highEntropy.size() < kMaxProblems)
                        highEntropy << QString("section %1 (%2, %3 bits/byte)").arg(s.name.isEmpty() ? QString::number(i) : listed(s.name).left(80),
                                                                                (s.flags & SHF_EXECINSTR) ? "code" : "data").arg(e);
                }
                // the first .comment only: a header can name thousands of sections .comment, all over the whole file
                if (s.name == ".comment" && !commentRead) {
                    commentRead = true;
                    if (charge(end - s.offset))
                        for (const QByteArray &part : b.slice(s.offset, end - s.offset).split('\0')) {
                            const QString t = QString::fromUtf8(part).trimmed().left(200);
                            if (!t.isEmpty() && !comment.contains(t) && comment.size() < 10) comment << t;
                            if (comment.size() >= 10) break;
                        }
                }
            } else {
                j["truncated"] = true;
            }
        }
        if (s.type == SHT_SYMTAB) hasSymtab = true;
        if (s.name.startsWith("UPX") || s.name.startsWith(".upx")) upxNames = true;
        if (secsJ.size() < kMaxListed && listable(s.name)) secsJ << j;
    }
    o["sections"] = secsJ;
    o["section_count"] = qint64(secs.size());
    if (secsJ.size() < secs.size()) o["sections_listed"] = qint64(secsJ.size());
    if (!comment.isEmpty()) o["comment"] = QJsonArray::fromStringList(comment);

    // notes: build id, Android API level and NDK, Go build id, control-flow protection
    QJsonObject notes;
    guarded("notes", [&] {
        bool any = false;
        for (const Seg &s : segs)
            if (s.type == PT_NOTE) {
                any = true;
                noteArea(s.offset, s.filesz, s.align == 8 ? 8 : 4, notes);
            }
        if (!any)
            for (const Sec &s : secs)
                if (s.type == SHT_NOTE) noteArea(s.offset, s.size, s.align == 8 ? 8 : 4, notes);
    });
    if (!notes.isEmpty()) o["notes"] = notes;

    // the dynamic section
    QList<Dyn> dyn;
    guarded("dynamic section", [&] { dyn = readDynamic(); });
    quint64 strStart = 0, strEnd = 0;
    bool haveStr = false;
    guarded("dynamic strings", [&] { haveStr = dynstr(dyn, &strStart, &strEnd); });
    QStringList needed;
    qint64 neededCount = 0;
    QString soname, rpath, runpath;
    quint64 dflags = 0, dflags1 = 0;
    bool bindNow = false, textrel = false;
    int badStrings = 0;
    const auto dstr = [&](quint64 v) -> QString {
        if (!haveStr || v >= strEnd - strStart) {
            ++badStrings;
            return "<string " + hex(v) + ">";
        }
        return b.cstr(strStart + v, strEnd);
    };
    for (const Dyn &d : dyn) {
        switch (d.tag) {
        case DT_NEEDED: {
            const QString n = dstr(d.val);
            ++neededCount;
            if (needed.size() < kMaxListed && listable(n)) needed << listed(n);
            break;
        }
        case DT_SONAME: soname = dstr(d.val); break;
        case DT_RPATH: rpath = dstr(d.val); break;
        case DT_RUNPATH: runpath = dstr(d.val); break;
        case DT_FLAGS: dflags |= d.val; break;
        case DT_FLAGS_1: dflags1 |= d.val; break;
        case DT_BIND_NOW: bindNow = true; break;
        case DT_TEXTREL: textrel = true; break;
        default: break;
        }
    }
    if (badStrings) problem(QString("%1 dynamic entries name strings that cannot be read").arg(badStrings));
    bindNow = bindNow || (dflags & DF_BIND_NOW) || (dflags1 & DF_1_NOW);
    textrel = textrel || (dflags & DF_TEXTREL);
    QJsonObject dynJ{{"entries", qint64(dyn.size())}, {"needed", QJsonArray::fromStringList(needed)}, {"bind_now", bindNow}, {"textrel", textrel}};
    if (neededCount > needed.size()) dynJ["needed_count"] = neededCount;
    if (!soname.isEmpty()) dynJ["soname"] = listed(soname);
    if (!rpath.isEmpty()) dynJ["rpath"] = listed(rpath);
    if (!runpath.isEmpty()) dynJ["runpath"] = listed(runpath);
    if (dflags) dynJ["flags"] = flagNames(dflags, {{0x1, "ORIGIN"}, {0x2, "SYMBOLIC"}, {0x4, "TEXTREL"}, {0x8, "BIND_NOW"}, {0x10, "STATIC_TLS"}});
    if (dflags1)
        dynJ["flags_1"] = flagNames(dflags1, {{0x1, "NOW"}, {0x2, "GLOBAL"}, {0x4, "GROUP"}, {0x8, "NODELETE"}, {0x10, "LOADFLTR"}, {0x20, "INITFIRST"},
                                              {0x40, "NOOPEN"}, {0x80, "ORIGIN"}, {0x100, "DIRECT"}, {0x400, "INTERPOSE"}, {0x800, "NODEFLIB"},
                                              {0x1000, "NODUMP"}, {0x8000, "DISPRELDNE"}, {0x10000, "DISPRELPND"}, {0x20000, "NODIRECT"},
                                              {0x08000000, "PIE"}});
    o["dynamic"] = dynJ;

    // symbols: what the library offers (exports, JNI entry points) and what it takes (imports)
    quint64 dynCount = 0, exported = 0, imported = 0, symtabCount = 0, jniCount = 0;
    QJsonArray exportsJ, jniJ;
    QStringList imports;
    QSet<QString> fortified;
    bool canary = false;
    static const QRegularExpression fortifyRe("^__\\w+_chk$");
    const auto checkName = [&](const QString &n) {
        if (n == "__stack_chk_fail" || n == "__stack_chk_guard" || n == "__stack_chk_fail_local") canary = true;
        else if (n == "__chk_fail" || fortifyRe.match(n).hasMatch()) fortified.insert(n);
    };
    const auto onDynSym = [&](const Sym &s) {
        ++dynCount;
        if (s.name.isEmpty()) return;
        const quint32 bind = s.info >> 4, stype = s.info & 0xf, vis = s.other & 3;
        if (s.shndx == 0) {
            ++imported;
            if (imports.size() < kMaxListed && listable(s.name)) imports << listed(s.name);
            checkName(s.name);
        } else if ((bind == 1 || bind == 2 || bind == 10) && stype != 3 && stype != 4 && (vis == 0 || vis == 3)) {
            ++exported;
            // the C library defines the canary's failure handler instead of importing it (checksec counts it too)
            if (s.name.startsWith("__stack_chk_")) canary = true;
            if (exportsJ.size() < kMaxListed && listable(s.name)) {
                QJsonObject e{{"name", listed(s.name)}, {"type", symTypeName(int(stype))}, {"value", hex(s.value)}, {"size", jnum(s.size)}};
                if (s.name.size() > kMaxNameChars) e["name_length"] = qint64(s.name.size());
                exportsJ << e;
            }
            if (s.name.startsWith("Java_") || s.name == "JNI_OnLoad" || s.name == "JNI_OnUnload") {
                ++jniCount;
                if (jniJ.size() < kMaxListed && listable(s.name)) {
                    QJsonObject j{{"symbol", listed(s.name)}};
                    if (s.name.size() > kMaxNameChars) j["symbol_length"] = qint64(s.name.size());
                    if (const QString java = jniJavaName(s.name); !java.isEmpty()) j["java"] = listed(java);
                    jniJ << j;
                }
            }
        }
    };
    guarded("dynamic symbols", [&] {
        const Sec *dynsym = nullptr;
        for (const Sec &s : secs)
            if (s.type == SHT_DYNSYM) {
                dynsym = &s;
                break;
            }
        if (dynsym) {
            quint64 st = strStart, se = strEnd;
            const bool have = strtabOf(*dynsym, &st, &se) || haveStr;
            const quint64 es = dynsym->entsize ? dynsym->entsize : (is64 ? 24 : 16);
            forSymbols(dynsym->offset, dynsym->size / es, es, st, se, have, "the dynamic symbol table", onDynSym);
            return;
        }
        // no section headers: the table the loader uses, sized by its hash table
        quint64 symAddr = 0, symEnt = 0, hashAddr = 0, gnuHashAddr = 0;
        bool hasSym = false, hasHash = false, hasGnu = false;
        for (const Dyn &d : dyn) {
            if (d.tag == DT_SYMTAB) symAddr = d.val, hasSym = true;
            else if (d.tag == DT_SYMENT) symEnt = d.val;
            else if (d.tag == DT_HASH) hashAddr = d.val, hasHash = true;
            else if (d.tag == DT_GNU_HASH) gnuHashAddr = d.val, hasGnu = true;
        }
        if (!hasSym) return;
        const auto symOff = fileOffset(symAddr);
        if (!symOff) {
            problem("the dynamic symbol table (DT_SYMTAB " + hex(symAddr) + ") is not inside any loaded segment");
            return;
        }
        std::optional<quint64> count;
        if (hasHash) {
            if (const auto h = fileOffset(hashAddr)) count = b.u32(*h + 4);
        }
        if (!count && hasGnu) {
            if (const auto h = fileOffset(gnuHashAddr)) count = gnuHashCount(*h);
        }
        if (!count) {
            problem("the number of dynamic symbols is unknown (no section headers and no readable DT_HASH or DT_GNU_HASH)");
            return;
        }
        forSymbols(*symOff, *count, symEnt, strStart, strEnd, haveStr, "the dynamic symbol table", onDynSym);
    });
    guarded("symbol table", [&] {
        for (const Sec &s : secs) {
            if (s.type != SHT_SYMTAB) continue;
            quint64 st = 0, se = 0;
            const bool have = strtabOf(s, &st, &se);
            const quint64 es = s.entsize ? s.entsize : (is64 ? 24 : 16);
            forSymbols(s.offset, s.size / es, es, st, se, have, "the symbol table", [&](const Sym &sym) {
                ++symtabCount;
                if (!sym.name.isEmpty()) checkName(sym.name);
            });
            break;
        }
    });
    QStringList fortifiedList(fortified.begin(), fortified.end());
    fortifiedList.sort();
    o["symbols"] = QJsonObject{{"dynamic", jnum(dynCount)}, {"exported", jnum(exported)}, {"imported", jnum(imported)}, {"symtab", jnum(symtabCount)},
                               {"jni_count", jnum(jniCount)}, {"jni", jniJ}, {"exports", exportsJ}, {"imports", QJsonArray::fromStringList(imports)}};

    // the Android ABI of the machine, only for a file built for Android: the NDK's Android note, Android's linker as
    // the interpreter, or Bionic's libraries (a GNU/Linux program for the same machine is not an Android one)
    {
        static const QSet<QString> bionic{"libc.so", "libdl.so", "libm.so", "liblog.so", "libandroid.so", "libbinder.so", "libutils.so",
                                          "libcutils.so", "libbinder_ndk.so", "libmediandk.so"};
        bool android = notes.contains("android_api") || interp.startsWith("/system/bin/linker");
        for (const QString &n : std::as_const(needed)) android = android || bionic.contains(n);
        if (interp.startsWith("/lib/ld-musl") || interp.startsWith("/lib/ld-linux") || interp.startsWith("/lib64/ld-linux") || notes.contains("gnu_abi"))
            android = notes.contains("android_api");
        if (const QString abi = androidAbiOf(machine, is64); android && !abi.isEmpty()) o["android_abi"] = abi;
    }

    // the hardening a reviewer asks about first (the checks of checksec, from the same headers)
    const bool pieFlag = dflags1 & DF_1_PIE;
    QString kind, pie;
    switch (type) {
    case ET_REL: kind = "relocatable object", pie = "n/a"; break;
    case ET_EXEC: kind = "executable", pie = "no"; break;
    case ET_DYN:
        // an interpreter makes a DYN file runnable, but glibc's libc.so.6 has one too and is still a library (its SONAME says so)
        if (pieFlag || (!interp.isEmpty() && soname.isEmpty())) kind = "position-independent executable", pie = "yes";
        else if (!interp.isEmpty()) kind = "shared object (also runnable: it has an interpreter)", pie = "dso";
        else kind = "shared object", pie = "dso";
        break;
    case ET_CORE: kind = "core dump", pie = "n/a"; break;
    default: kind = "unknown", pie = "n/a";
    }
    o["kind"] = kind;
    QString linking = "dynamic";
    if (type == ET_REL || type == ET_CORE) linking = "n/a";
    else if (interp.isEmpty() && !hasDynamicSeg && dyn.isEmpty()) linking = "static";
    else if (interp.isEmpty() && pieFlag && needed.isEmpty()) linking = "static-pie";   // relocates itself, loads nothing
    o["linking"] = linking;
    QJsonObject hard{{"pie", pie}, {"nx", gnuStack && !stackExec}, {"relro", relro ? (bindNow ? "full" : "partial") : "none"}, {"bind_now", bindNow},
                     {"canary", canary}, {"fortify", !fortified.isEmpty()}, {"stripped", !hasSymtab}, {"textrel", textrel}};
    if (!fortifiedList.isEmpty()) hard["fortified"] = QJsonArray::fromStringList(fortifiedList.mid(0, 40));
    if (!gnuStack && type != ET_REL && type != ET_CORE) hard["nx_note"] = "no PT_GNU_STACK: the loader may make the stack executable";
    if (stackExec) hard["nx_note"] = "PT_GNU_STACK asks for an executable stack";
    if (!rpath.isEmpty()) hard["rpath"] = listed(rpath);
    if (!runpath.isEmpty()) hard["runpath"] = listed(runpath);
    const QJsonObject props = notes["properties"].toObject();
    if (machine == EM_X86_64 || machine == EM_386) {
        hard["cet_ibt"] = props["ibt"].toBool();
        hard["cet_shstk"] = props["shstk"].toBool();
    } else if (machine == EM_AARCH64) {
        hard["bti"] = props["bti"].toBool();
        hard["pac"] = props["pac"].toBool();
    }
    o["hardening"] = hard;

    // what suggests packing or deliberate obstruction of analysis
    if (upxNames) hints << "UPX section names (UPX0/UPX1)";
    const QByteArrayView all(m_data);
    const qsizetype head = all.first(std::min<qsizetype>(65536, all.size())).indexOf(QByteArrayView("UPX!"));
    const qsizetype tail = all.size() > 65536 ? all.last(65536).indexOf(QByteArrayView("UPX!")) : -1;
    if (head >= 0) hints << QString("UPX! signature at offset %1").arg(head);
    else if (tail >= 0) hints << QString("UPX! signature at offset %1").arg(all.size() - 65536 + tail);
    if (secs.isEmpty() && (type == ET_EXEC || type == ET_DYN))
        hints << "no section headers: removed by a packer or a tool such as sstrip, often to hinder analysis";
    if (!highEntropy.isEmpty()) hints << "high-entropy code or data: compressed or encrypted content, possibly packed";
    o["high_entropy"] = QJsonArray::fromStringList(highEntropy);
    o["packer_hints"] = QJsonArray::fromStringList(hints);
    o["problems"] = QJsonArray::fromStringList(problems);
    return o;
}

} // namespace

QJsonObject parseElf(const QByteArray &data, QString *error) {
    const auto fail = [&](const QString &why) {
        if (error) *error = why;
        return QJsonObject();
    };
    if (data.size() < 16 || !data.startsWith("\x7f" "ELF")) return fail("not an ELF file (no \\x7fELF magic)");
    const int cls = uchar(data[4]), enc = uchar(data[5]);
    if (cls != 1 && cls != 2) return fail(QString("malformed ELF: unknown class %1 (1 is 32-bit, 2 is 64-bit)").arg(cls));
    if (enc != 1 && enc != 2) return fail(QString("malformed ELF: unknown data encoding %1 (1 is little-endian, 2 is big-endian)").arg(enc));
    const qsizetype header = cls == 2 ? 64 : 52;
    if (data.size() < header)
        return fail(QString("truncated ELF header: %1 bytes, a %2-bit header needs %3").arg(data.size()).arg(cls == 2 ? 64 : 32).arg(header));
    try {
        Elf e(data, cls == 2, enc == 2);
        return e.parse();
    } catch (const Bad &b) {
        return fail("malformed ELF: " + b.why);
    }
}

double entropy(const char *data, qint64 size) {
    if (!data || size <= 0) return 0;
    std::array<quint64, 256> counts{};
    const auto *p = reinterpret_cast<const uchar *>(data);
    for (qint64 i = 0; i < size; ++i) ++counts[p[i]];
    double h = 0;
    for (const quint64 c : counts)
        if (c) {
            const double q = double(c) / double(size);
            h -= q * std::log2(q);
        }
    return h;
}

QString jniJavaName(const QString &symbol) {
    if (!symbol.startsWith("Java_") || symbol.size() <= 5) return {};
    const QString s = symbol.mid(5);
    QString out;
    for (qsizetype i = 0; i < s.size(); ++i) {
        const QChar ch = s[i];
        if (ch != '_') {
            out += ch;
            continue;
        }
        if (i + 1 >= s.size()) break;
        const QChar n = s[i + 1];
        if (n == '1') out += '_', ++i;
        else if (n == '2') out += ';', ++i;
        else if (n == '3') out += '[', ++i;
        else if (n == '0' && i + 5 < s.size()) {
            bool ok = false;
            const ushort u = s.mid(i + 2, 4).toUShort(&ok, 16);
            if (ok) out += QChar(u), i += 5;
            else out += '.';
        } else if (n == '_') break;   // "__" starts the argument signature of an overloaded method
        else out += '.';
    }
    return out;
}

QString ndkArch(const QString &abi) {
    const QString a = abi.trimmed().toLower();
    if (a == "arm64-v8a" || a == "aarch64" || a == "arm64") return "aarch64";
    if (a == "armeabi-v7a" || a == "armeabi" || a == "arm") return "arm";
    if (a == "x86" || a == "i386" || a == "i686") return "i386";
    if (a == "x86_64" || a == "x86-64") return "x86_64";
    if (a == "riscv64") return "riscv64";
    return {};
}

QString findLldbServer(const QString &abi, QString *why) {
    const auto fail = [&](const QString &w) {
        if (why) *why = w;
        return QString();
    };
    const QString arch = ndkArch(abi);
    if (arch.isEmpty()) return fail("unknown Android ABI '" + abi + "' (expected arm64-v8a, armeabi-v7a, x86, x86_64 or riscv64)");
    const auto byVersionDesc = [](QStringList l) {
        std::sort(l.begin(), l.end(), [](const QString &a, const QString &b) { return QVersionNumber::fromString(a) > QVersionNumber::fromString(b); });
        return l;
    };
    QStringList roots;
    for (const char *v : {"ANDROID_NDK_HOME", "ANDROID_NDK_ROOT", "ANDROID_NDK"}) {
        const QString d = qEnvironmentVariable(v);
        if (!d.isEmpty() && QFileInfo(d).isDir()) roots << d;
    }
    const QString sdk = androidSdk();
    if (!sdk.isEmpty()) {
        for (const QString &v : byVersionDesc(QDir(sdk + "/ndk").entryList(QDir::Dirs | QDir::NoDotAndDotDot))) roots << sdk + "/ndk/" + v;
        if (QFileInfo(sdk + "/ndk-bundle").isDir()) roots << sdk + "/ndk-bundle";
    }
    if (roots.isEmpty()) return fail("no Android NDK found: install one with sdkmanager \"ndk;27.2.12479018\" (or set ANDROID_NDK_HOME)");
    // the prebuilt folder of this machine first (linux-x86_64, darwin-x86_64, windows-x86_64)
    const QString kernel = QSysInfo::kernelType() == "winnt" ? QStringLiteral("windows") : QSysInfo::kernelType();
    for (const QString &root : roots) {
        const QString prebuilt = root + "/toolchains/llvm/prebuilt";
        QStringList hosts = QDir(prebuilt).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
        std::stable_partition(hosts.begin(), hosts.end(), [&](const QString &h) { return h.startsWith(kernel); });
        for (const QString &h : hosts)
            for (const char *lib : {"lib", "lib64"}) {
                const QString clang = prebuilt + "/" + h + "/" + lib + "/clang";
                for (const QString &v : byVersionDesc(QDir(clang).entryList(QDir::Dirs | QDir::NoDotAndDotDot))) {
                    const QString f = clang + "/" + v + "/lib/linux/" + arch + "/lldb-server";
                    if (QFileInfo(f).isFile()) return f;
                }
            }
    }
    return fail("no lldb-server for " + arch + " in the NDK (" + roots.join(", ") + "): install a current NDK with sdkmanager");
}

} // namespace Fx::Native

// --- methods ----------------------------------------------------------------------------------------------------

namespace Fx {

namespace {

using namespace Fx::Native;

constexpr int kListCap = 100;   // list entries returned to an agent; the rest is in the derived files

// An evidence id, or a path that becomes one ("~/" is the home folder, a relative path is relative to the caller).
// The case records where a file inside one of its derived artifacts came from (a library from a decoded APK keeps
// that artifact as its source and the APK as its parent), maps a path to an original back to its id, and refuses
// its own run state.
QString evidenceId(Ctx &ctx, const QString &idOrPath, const QString &description) {
    static const QRegularExpression idRe("^E-\\d+$");
    const QString ref = idRe.match(idOrPath).hasMatch() ? idOrPath : absPath(ctx, idOrPath);
    return ctx.kase().resolveEvidence(ref, {{"description", description}}, ctx.actor, ctx.cwd);
}

QString derivedIdOf(const QString &dir) { return QDir(dir).dirName().section('-', 0, 1); }

// A tool's own text (stderr, file(1)'s answer) as it goes into what nebula writes: records, reports, results and
// errors carry no credential in clear
QString errOf(const RunResult &r, int maxChars) { return Patterns::redactText(r.errText(maxChars)); }

// A command as records and results show it: quoted for a POSIX shell, credentials masked, its environment first.
// The pane gets the command itself; this is what the case keeps of it.
QString recordedCommand(const QStringList &argv, const QStringList &env = {}) {
    const QString line = commandLine(argv.first(), argv.mid(1));
    if (env.isEmpty()) return line;
    QStringList words{"env"};
    for (const QString &kv : redactEnv(env)) words << Platform::quote(kv, Platform::ShellKind::Posix);
    return words.join(' ') + " " + line;
}

// An artifact whose step stopped with an error is not left open: one that a tool ran into is kept as failed, with
// why (a failed attempt is part of the record); one whose step never started is discarded (recorded, and its id is
// never given out again). Whatever happens here, the caller sees the error that stopped the step.
void closeAfterError(Case &c, const QString &dir, bool ran, const QString &why, const QString &actor) {
    try {
        if (ran) c.failDerived(dir, Patterns::redactText(why).left(1000), {}, actor);
        else c.discardDerived(dir, actor);
    } catch (const std::exception &) {
        // it stays open: derived.list shows it, and derived.fail or derived.seal closes it
    }
}

// A name for messages: control characters shown as '?', so a hostile file name cannot break a line of output
QString printable(QString s) {
    for (QChar &ch : s)
        if (ch.unicode() < 0x20 || (ch.unicode() >= 0x7f && ch.unicode() <= 0x9f)) ch = '?';
    return s;
}

// gdb and lldb ask the debuginfod servers listed in DEBUGINFOD_URLS for symbols, sending the build ids of the binaries
// they load: an investigation does not tell a third party what it examines. An empty list turns that off in both.
const QStringList kNoSymbolServers{"DEBUGINFOD_URLS="};

// Text pulled from the evidence as an artifact keeps it: what the credential rules find is masked, line for line (a
// private key's block keeps its line breaks), so a line number into the clear text points to the same line here.
// masked (when given) grows by the number of values masked.
QString redactLines(const QString &text, qint64 *masked = nullptr) {
    QString t = text;
    qint64 n = 0;
    // values that span lines first, from the end so the earlier offsets stay where they were
    QList<Patterns::Hit> multi;
    for (const Patterns::Hit &h : Patterns::secrets(text, 1 << 20))
        if (h.offset >= 0 && h.length > 0 && QStringView(text).mid(h.offset, h.length).contains(u'\n')) multi << h;
    std::sort(multi.begin(), multi.end(), [](const Patterns::Hit &a, const Patterns::Hit &b) { return a.offset > b.offset; });
    qsizetype limit = t.size();
    for (const Patterns::Hit &h : std::as_const(multi)) {
        if (h.offset + h.length > limit) continue;   // inside one already masked
        const QString clear = t.mid(h.offset, h.length);
        t.replace(h.offset, h.length, Patterns::mask(clear) + QString(clear.count(u'\n'), u'\n'));
        limit = h.offset;
        ++n;
    }
    int found = 0;
    const QString r = Patterns::redactText(t, &found);
    if (r.count(u'\n') == t.count(u'\n')) {
        if (masked) *masked += n + found;
        return r;
    }
    QStringList lines = t.split(u'\n');   // something masked across a line break: one line at a time keeps them
    for (QString &line : lines) {
        line = Patterns::redactText(line, &found);
        n += found;
    }
    if (masked) *masked += n;
    return lines.join(u'\n');
}

// from (a tool's output in a scratch folder) -> to, through redactLines, a few MiB of whole lines at a time
void writeRedactedLines(const QString &from, const QString &to, qint64 *masked = nullptr) {
    QFile in(from), out(to);
    if (!in.open(QIODevice::ReadOnly)) throw Error("cannot read " + from + ": " + in.errorString());
    if (!out.open(QIODevice::WriteOnly)) throw Error("cannot write " + to + ": " + out.errorString());
    constexpr qsizetype kChunk = 4 << 20, kLongest = 64 << 20;
    QByteArray buf;
    while (!in.atEnd() || !buf.isEmpty()) {
        if (!in.atEnd()) buf += in.read(kChunk);
        qsizetype cut = buf.size();
        if (!in.atEnd()) {
            cut = buf.lastIndexOf('\n') + 1;
            // a private key's block is masked whole: the chunk ends before one that is still open
            const qsizetype begin = buf.lastIndexOf("-----BEGIN "), end = buf.lastIndexOf("-----END ");
            if (begin > end && begin > 0) cut = std::min(cut, buf.lastIndexOf('\n', begin) + 1);
            if (cut <= 0) {
                if (buf.size() < kLongest) continue;   // one long line: read on to its end
                cut = buf.size();
            }
        }
        if (out.write(redactLines(QString::fromUtf8(buf.left(cut)), masked).toUtf8()) < 0) throw Error("cannot write " + to + ": " + out.errorString());
        buf.remove(0, cut);
    }
}

// A tool's stdout and stderr, streamed to a scratch folder outside the case, kept in the artifact under the same names
// (<tool>.stdout.txt, <tool>.stderr.txt) with credentials masked: the clear values stay in the evidence
void keepRedacted(const QString &scratch, const QString &tool, const QString &dir) {
    for (const char *stream : {".stdout.txt", ".stderr.txt"}) {
        const QString from = scratch + "/" + tool + stream;
        if (QFileInfo(from).size() > 0) writeRedactedLines(from, dir + "/" + tool + stream);
    }
}

QJsonObject readJsonFile(const QString &path) { return QJsonDocument::fromJson(readCapped(path, 512ll << 20)).object(); }

void writeJsonFile(const QString &path, const QJsonObject &o) { writeFile(path, QJsonDocument(o).toJson(QJsonDocument::Indented)); }

// The first `max` entries of a list for an agent, and a note of what was left out and where it is
void putCapped(QJsonObject &o, const QString &key, const QJsonArray &a, int max, const QString &file) {
    QJsonArray head;
    for (int i = 0; i < a.size() && i < max; ++i) head << a[i];
    o[key] = head;
    if (a.size() > max) o[key + "_truncated"] = QString("%1 more, see %2").arg(a.size() - max).arg(file);
}

QJsonObject toolRun(const QString &tool, const RunResult &r) {
    return {{"tool", tool}, {"version", toolVersion(tool)}, {"command", r.commandLine()}, {"exit", r.exitCode}};
}

// --- Markdown from untrusted text ---------------------------------------------------------------------------------
// ELF strings, tool output and file names come from the evidence: in a report they must stay text, never become a
// link, an image, HTML, a table cell boundary or a new line of their own.

// Control characters as visible escapes (\n, \r, \t, \xNN): one value stays on one line
QString visibleControls(const QString &s) {
    QString out;
    out.reserve(s.size());
    for (const QChar ch : s) {
        const char16_t u = ch.unicode();
        if (u == '\n') out += QStringLiteral("\\n");
        else if (u == '\r') out += QStringLiteral("\\r");
        else if (u == '\t') out += QStringLiteral("\\t");
        else if (u < 0x20 || (u >= 0x7f && u <= 0x9f)) out += QString("\\x%1").arg(uint(u), 2, 16, QChar('0'));
        else out += ch;
    }
    return out;
}

// Plain text in a paragraph, a list item or a table cell: the characters Markdown reads as markup escaped
QString mdText(const QString &s) {
    QString out;
    for (const QChar ch : visibleControls(s)) {
        if (QStringLiteral("\\`*_[]<>|#!~").contains(ch)) out += '\\';
        out += ch;
    }
    return out;
}

int longestRun(const QString &s, QChar c) {
    int best = 0, run = 0;
    for (const QChar ch : s) {
        run = ch == c ? run + 1 : 0;
        best = std::max(best, run);
    }
    return best;
}

// Inline code: fenced by more backticks than any run inside it; in a table cell a '|' is escaped (GFM reads "\|" in a
// code span of a cell as the character)
QString mdCode(const QString &s, bool inTable = false) {
    QString t = visibleControls(s);
    if (inTable) t.replace('|', "\\|");
    const QString fence(longestRun(t, '`') + 1, '`');
    const bool pad = t.startsWith('`') || t.endsWith('`') || t.startsWith(' ') || t.endsWith(' ');
    return fence + (pad ? " " + t + " " : t) + fence;
}

// A fenced block: a fence longer than any backtick run in it, so nothing inside can close it
QString mdBlock(const QString &s, const QString &info = {}) {
    QString t;
    for (const QChar ch : s) {
        const char16_t u = ch.unicode();
        if (u == '\r' || (u < 0x20 && u != '\n' && u != '\t') || (u >= 0x7f && u <= 0x9f)) t += QString("\\x%1").arg(uint(u), 2, 16, QChar('0'));
        else t += ch;
    }
    if (!t.endsWith('\n')) t += '\n';
    const QString fence(std::max(3, longestRun(t, '`') + 1), '`');
    return fence + info + "\n" + t + fence + "\n";
}

QString cell(const QString &s) { return mdText(s); }

QString yesNo(const QJsonValue &v) { return v.toBool() ? "yes" : "no"; }

// Printable ASCII runs, as `strings -a -n N` prints them, for machines without binutils
QByteArray printableRuns(const QByteArray &data, int minLen) {
    QByteArray out;
    qsizetype start = -1;
    for (qsizetype i = 0; i <= data.size(); ++i) {
        const uchar ch = i < data.size() ? uchar(data[i]) : 0;
        const bool printable = (ch >= 0x20 && ch < 0x7f) || ch == '\t';
        if (printable) {
            if (start < 0) start = i;
            continue;
        }
        if (start >= 0 && i - start >= minLen) {
            out += data.mid(start, i - start);
            out += '\n';
        }
        start = -1;
    }
    return out;
}

// Entropy of 4 KiB blocks: firmware images show their compressed or encrypted regions this way.
QJsonObject blockEntropy(const QByteArray &data) {
    constexpr qsizetype bs = 4096;
    qsizetype high = 0, low = 0, blocks = 0;
    QJsonArray regions;
    qsizetype runStart = -1;
    const auto close = [&](qsizetype end) {
        if (runStart >= 0 && regions.size() < 100) regions << QJsonObject{{"offset", qint64(runStart)}, {"size", qint64(end - runStart)}};
        runStart = -1;
    };
    for (qsizetype off = 0; off < data.size(); off += bs) {
        const qsizetype n = std::min(bs, data.size() - off);
        const double e = entropy(data.constData() + off, n);
        ++blocks;
        if (e >= 7.5) {
            ++high;
            if (runStart < 0) runStart = off;
        } else {
            close(off);
            if (e <= 1.0) ++low;
        }
    }
    close(data.size());
    return {{"block_size", qint64(bs)}, {"blocks", qint64(blocks)}, {"high_entropy_blocks", qint64(high)}, {"low_entropy_blocks", qint64(low)},
            {"high_entropy_regions", regions}};
}

// Java class names and JNI signatures among the strings: a library that registers its natives with RegisterNatives
// has no Java_ exports, and these are what is left of them.
QJsonObject jniStrings(const QString &text) {
    static const QRegularExpression cls("^L?((?:[a-z][\\w]*/)+[A-Z][\\w$]*);?$");
    static const QRegularExpression sig("^\\([\\[\\w/;$]*\\)[\\[\\w/;$]+$");
    QStringList classes;
    int signatures = 0, classCount = 0;
    for (const QString &line : text.split('\n')) {
        const QString t = line.trimmed();
        if (t.size() > 300) continue;
        if (const auto m = cls.match(t); m.hasMatch()) {
            ++classCount;
            const QString name = m.captured(1).replace('/', '.');
            if (!classes.contains(name) && classes.size() < 200) classes << name;
        } else if (sig.match(t).hasMatch()) {
            ++signatures;
        }
    }
    return {{"classes", QJsonArray::fromStringList(classes)}, {"class_strings", classCount}, {"signatures", signatures}};
}

// --- native.triage ----------------------------------------------------------------------------------------------

QString triageLine(const QJsonObject &t) {
    const QJsonObject sj = t["strings"].toObject();
    // what strings.txt masks (every credential rule, assignments and headers included) and what the key-format rules
    // list as possible secrets are both said: the second leaves out values that look like placeholders
    const QString masked = sj.contains("masked") ? QString(", %1 value(s) masked in strings.txt").arg(sj["masked"].toInteger()) : QString();
    const QJsonObject elf = t["elf"].toObject();
    if (elf.isEmpty())
        return QString("%1; entropy %2; %3 possible secrets%4").arg(t["file"].toString().left(120)).arg(t["entropy"].toDouble()).arg(sj["secrets"].toArray().size()).arg(masked);
    const QJsonObject h = elf["hardening"].toObject();
    const QJsonObject sym = elf["symbols"].toObject();
    const qint64 jni = sym.contains("jni_count") ? sym["jni_count"].toInteger() : sym["jni"].toArray().size();
    return QString("ELF %1-bit %2 %3%4; PIE %5, NX %6, RELRO %7, canary %8, fortify %9; %10 JNI exports; %11 addresses, %12 possible secrets%13")
        .arg(elf["class"].toInt())
        .arg(elf["machine"].toString(), elf["kind"].toString(),
             elf.contains("android_abi") ? " (" + elf["android_abi"].toString() + ")" : QString(), h["pie"].toString(), yesNo(h["nx"]),
             h["relro"].toString(), yesNo(h["canary"]), yesNo(h["fortify"]))
        .arg(jni)
        .arg(sj["addresses"].toArray().size())
        .arg(sj["secrets"].toArray().size())
        .arg(masked);
}

// Everything in triage.md that comes from the file (names, strings, tool output) goes through mdText, mdCode or
// mdBlock: a hostile library cannot add a heading, a table or a line of its own to the report
QString triageMarkdown(const QJsonObject &t) {
    const QJsonObject ev = t["evidence"].toObject(), elf = t["elf"].toObject(), sj = t["strings"].toObject();
    QString md = QString("# Native triage: %1 (%2)\n\n").arg(mdText(ev["name"].toString()), mdText(ev["id"].toString()));
    md += "| | |\n|---|---|\n";
    md += "| SHA-256 | " + mdCode(ev["sha256"].toString(), true) + " |\n";
    md += QString("| Size | %1 bytes |\n").arg(ev["size"].toInteger());
    md += "| file(1) | " + cell(t["file"].toString()) + " |\n";
    md += QString("| Entropy | %1 bits/byte |\n").arg(t["entropy"].toDouble());
    if (!elf.isEmpty()) {
        md += QString("| ELF | %1-bit %2-endian, %3, %4 (%5) |\n")
                  .arg(elf["class"].toInt())
                  .arg(cell(elf["endian"].toString()), cell(elf["machine"].toString()), cell(elf["kind"].toString()), cell(elf["type"].toString()));
        if (elf.contains("android_abi")) md += "| Android ABI | " + cell(elf["android_abi"].toString()) + " |\n";
        if (elf.contains("interpreter")) md += "| Interpreter | " + mdCode(elf["interpreter"].toString(), true) + " |\n";
        md += "| Entry | " + cell(elf["entry"].toString()) + " |\n";
        const QJsonObject notes = elf["notes"].toObject();
        if (notes.contains("build_id")) md += "| Build ID | " + mdCode(notes["build_id"].toString(), true) + " |\n";
        if (notes.contains("android_api")) md += QString("| Android API (note) | %1 %2 |\n").arg(notes["android_api"].toInt()).arg(cell(notes["android_ndk"].toString()));
        for (const QJsonValue &c : elf["comment"].toArray()) md += "| Compiler (.comment) | " + cell(c.toString()) + " |\n";

        const QJsonObject h = elf["hardening"].toObject();
        md += "\n## Hardening\n\n| Check | Result |\n|---|---|\n";
        md += "| PIE | " + cell(h["pie"].toString()) + " |\n";
        md += "| NX (non-executable stack) | " + yesNo(h["nx"]) + (h.contains("nx_note") ? " (" + cell(h["nx_note"].toString()) + ")" : QString()) + " |\n";
        md += "| RELRO | " + cell(h["relro"].toString()) + " |\n";
        md += "| Stack canary | " + yesNo(h["canary"]) + " |\n";
        md += "| FORTIFY_SOURCE | " + yesNo(h["fortify"]) + " |\n";
        md += "| Stripped (no .symtab) | " + yesNo(h["stripped"]) + " |\n";
        md += "| Text relocations | " + yesNo(h["textrel"]) + " |\n";
        if (h.contains("rpath")) md += "| RPATH | " + mdCode(h["rpath"].toString(), true) + " |\n";
        if (h.contains("runpath")) md += "| RUNPATH | " + mdCode(h["runpath"].toString(), true) + " |\n";
        for (const auto &[k, label] : {std::pair{"cet_ibt", "Intel CET indirect branch tracking"}, std::pair{"cet_shstk", "Intel CET shadow stack"},
                                       std::pair{"bti", "Arm branch target identification"}, std::pair{"pac", "Arm pointer authentication"}})
            if (h.contains(k)) md += QString("| %1 | %2 |\n").arg(label, yesNo(h[k]));
        if (!h["fortified"].toArray().isEmpty()) {
            QStringList f;
            for (const QJsonValue &v : h["fortified"].toArray()) f << mdCode(v.toString());
            md += "\nFortified functions: " + f.join(", ") + "\n";
        }

        const QJsonObject d = elf["dynamic"].toObject();
        md += "\n## Dynamic linking\n\n";
        if (d.contains("soname")) md += "- SONAME: " + mdCode(d["soname"].toString()) + "\n";
        for (const QJsonValue &n : d["needed"].toArray()) md += "- NEEDED: " + mdCode(n.toString()) + "\n";
        if (d.contains("needed_count")) md += QString("- … %1 NEEDED entries in all\n").arg(d["needed_count"].toInteger());
        if (d["needed"].toArray().isEmpty() && !d.contains("soname")) md += elf["linking"].toString() == "static" ? "Statically linked.\n" : "No dynamic entries.\n";

        const QJsonObject s = elf["symbols"].toObject();
        md += QString("\n## Symbols\n\n%1 dynamic symbols: %2 exported, %3 imported; %4 in .symtab.\n")
                  .arg(s["dynamic"].toInteger()).arg(s["exported"].toInteger()).arg(s["imported"].toInteger()).arg(s["symtab"].toInteger());
        const QJsonArray jni = s["jni"].toArray();
        if (!jni.isEmpty()) {
            const qint64 jniCount = s.contains("jni_count") ? s["jni_count"].toInteger() : jni.size();
            md += QString("\n### JNI entry points (%1)\n\n").arg(jniCount);
            for (int i = 0; i < jni.size() && i < 500; ++i) {
                const QJsonObject j = jni[i].toObject();
                md += "- " + mdCode(j["symbol"].toString()) + (j.contains("java") ? " → " + mdCode(j["java"].toString()) : QString()) + "\n";
            }
            if (jniCount > 500) md += QString("- … %1 more%2\n").arg(jniCount - 500).arg(jni.size() > 500 ? " in triage.json" : "");
        }
        const QJsonObject js = t["jni_strings"].toObject();
        if (!js["classes"].toArray().isEmpty()) {
            md += QString("\n### Java classes named in strings (%1; %2 JNI signatures)\n\nNatives registered with RegisterNatives leave these behind.\n\n")
                      .arg(js["class_strings"].toInt()).arg(js["signatures"].toInt());
            const QJsonArray cl = js["classes"].toArray();
            for (int i = 0; i < cl.size() && i < 50; ++i) md += "- " + mdCode(cl[i].toString()) + "\n";
        }

        md += "\n## Sections\n\n| # | Name | Type | Flags | Size | Entropy |\n|---|---|---|---|---|---|\n";
        const QJsonArray secs = elf["sections"].toArray();
        for (int i = 0; i < secs.size() && i < 200; ++i) {
            const QJsonObject x = secs[i].toObject();
            md += QString("| %1 | %2 | %3 | %4 | %5 | %6%7 |\n")
                      .arg(x["index"].toInt())
                      .arg(cell(x["name"].toString()), cell(x["type"].toString()), cell(x["flags"].toString()), x["size"].toVariant().toString(),
                           x.contains("entropy") ? QString::number(x["entropy"].toDouble()) : QString("-"), x["high_entropy"].toBool() ? " **high**" : "");
        }
        const qint64 secCount = elf["section_count"].toInteger();
        if (secCount > 200) md += QString("\n%1 more sections%2.\n").arg(secCount - 200).arg(secs.size() > 200 ? " in triage.json" : "");
        if (secs.isEmpty()) md += "| | (no section headers) | | | | |\n";

        if (!elf["packer_hints"].toArray().isEmpty()) {
            md += "\n## Packing hints\n\n";
            for (const QJsonValue &v : elf["packer_hints"].toArray()) md += "- " + mdText(v.toString()) + "\n";
            for (const QJsonValue &v : elf["high_entropy"].toArray()) md += "  - " + mdText(v.toString()) + "\n";
        }
        if (!elf["problems"].toArray().isEmpty()) {
            md += "\n## Structural problems\n\nThe parser met these and went on; a malformed header can be damage or a deliberate obstacle.\n\n";
            for (const QJsonValue &v : elf["problems"].toArray()) md += "- " + mdText(v.toString()) + "\n";
        }
    } else {
        if (t.contains("elf_error")) md += "| ELF | " + cell(t["elf_error"].toString()) + " |\n";
        const QJsonObject be = t["block_entropy"].toObject();
        md += QString("\n## Entropy by block\n\n%1 blocks of %2 bytes: %3 high-entropy (compressed or encrypted), %4 near-empty.\n")
                  .arg(be["blocks"].toInteger()).arg(be["block_size"].toInt()).arg(be["high_entropy_blocks"].toInteger()).arg(be["low_entropy_blocks"].toInteger());
        for (const QJsonValue &v : be["high_entropy_regions"].toArray())
            md += QString("- high entropy at %1, %2 bytes\n").arg(v.toObject()["offset"].toInteger()).arg(v.toObject()["size"].toInteger());
        if (t.contains("rz_bin")) md += "\n## rz-bin -I\n\n" + mdBlock(QString::fromUtf8(QJsonDocument(t["rz_bin"].toObject()).toJson(QJsonDocument::Indented)), "json");
        if (!t["binwalk"].toArray().isEmpty()) {
            QString lines;
            for (const QJsonValue &v : t["binwalk"].toArray()) lines += v.toString() + "\n";
            md += "\n## binwalk (signatures)\n\n" + mdBlock(lines);
        }
    }

    const QJsonArray addrs = sj["addresses"].toArray(), secrets = sj["secrets"].toArray();
    md += QString("\n## Strings\n\n%1 strings of 6 or more printable characters in `strings.txt`%2, credentials masked there as here")
              .arg(sj["count"].toInteger()).arg(sj["truncated"].toBool() ? " (patterns searched in its first 16 MiB)" : "");
    md += sj.contains("masked") ? QString(" (%1 value(s) masked).\n").arg(sj["masked"].toInteger()) : QString(".\n");
    md += QString("\n### Addresses (%1)\n\n").arg(addrs.size());
    for (int i = 0; i < addrs.size() && i < 200; ++i) {
        const QJsonObject a = addrs[i].toObject();
        md += QString("- %1 %2 (strings.txt line %3)\n").arg(mdText(a["kind"].toString()), mdCode(a["value"].toString())).arg(a["line"].toInt());
    }
    if (addrs.size() > 200) md += QString("- … %1 more in triage.json\n").arg(addrs.size() - 200);
    md += QString("\n### Possible secrets (%1, masked)\n\nValues the key-format rules recognise; strings.txt also masks assignments, headers and "
                  "values that look like placeholders.\n\n").arg(secrets.size());
    for (int i = 0; i < secrets.size() && i < 200; ++i) {
        const QJsonObject s = secrets[i].toObject();
        md += QString("- %1: %2 (strings.txt line %3)\n").arg(mdText(s["rule"].toString()), mdCode(s["value"].toString())).arg(s["line"].toInt());
    }
    md += "\n## How this was made\n\nThe original was read, never run. ELF structures were parsed by nebula's own bounds-checked parser.\n\n";
    for (const QJsonValue &v : t["tools"].toArray()) {
        const QJsonObject r = v.toObject();
        md += "- " + mdText(r["tool"].toString()) + (r["version"].toString().isEmpty() ? QString() : " (" + mdText(r["version"].toString()) + ")") + ": " +
              mdCode(r["command"].toString()) + "\n";
    }
    return md;
}

QJsonObject compactTriage(const QJsonObject &t, const QString &id, const QString &dir) {
    QJsonObject out{{"derived", id}, {"dir", dir}, {"evidence", t["evidence"].toObject()["id"]}, {"format", t["format"]},
                    {"file", t["file"].toString().left(300)}, {"entropy", t["entropy"]}};
    const QJsonObject elf = t["elf"].toObject();
    if (!elf.isEmpty()) {
        const QJsonObject d = elf["dynamic"].toObject(), s = elf["symbols"].toObject(), notes = elf["notes"].toObject();
        QJsonObject e{{"class", elf["class"]}, {"endian", elf["endian"]}, {"type", elf["type"]}, {"kind", elf["kind"]}, {"machine", elf["machine"]},
                      {"entry", elf["entry"]}, {"linking", elf["linking"]}, {"sections", elf["section_count"]}, {"segments", elf["segment_count"]}};
        for (const char *k : {"android_abi", "interpreter"})
            if (elf.contains(k)) e[k] = elf[k];
        for (const char *k : {"soname", "runpath", "rpath"})
            if (d.contains(k)) e[k] = d[k];
        for (const char *k : {"build_id", "android_api", "android_ndk", "go_build_id"})
            if (notes.contains(k)) e[k] = notes[k];
        putCapped(e, "needed", d["needed"].toArray(), 50, "triage.json");
        out["elf"] = e;
        out["hardening"] = elf["hardening"];
        out["exports"] = s["exported"];
        out["imports"] = s["imported"];
        putCapped(out, "jni", s["jni"].toArray(), kListCap, "triage.json");
        if (s.contains("jni_count")) out["jni_count"] = s["jni_count"];
        const QJsonObject js = t["jni_strings"].toObject();
        if (!js["classes"].toArray().isEmpty()) {
            QJsonObject j{{"class_strings", js["class_strings"]}, {"signatures", js["signatures"]}};
            putCapped(j, "classes", js["classes"].toArray(), 30, "triage.md");
            out["jni_strings"] = j;
        }
        putCapped(out, "high_entropy", elf["high_entropy"].toArray(), 20, "triage.json");
        out["packer_hints"] = elf["packer_hints"];
        putCapped(out, "problems", elf["problems"].toArray(), 20, "triage.json");
    } else {
        if (t.contains("elf_error")) out["elf_error"] = t["elf_error"];
        if (t.contains("rz_bin")) out["rz_bin"] = t["rz_bin"];
        putCapped(out, "binwalk", t["binwalk"].toArray(), 30, "triage.json");
        QJsonObject be = t["block_entropy"].toObject();
        QJsonObject b{{"blocks", be["blocks"]}, {"high_entropy_blocks", be["high_entropy_blocks"]}, {"low_entropy_blocks", be["low_entropy_blocks"]}};
        putCapped(b, "high_entropy_regions", be["high_entropy_regions"].toArray(), 20, "triage.json");
        out["block_entropy"] = b;
    }
    const QJsonObject sj = t["strings"].toObject();
    QJsonObject a{{"count", sj["addresses"].toArray().size()}};
    putCapped(a, "sample", sj["addresses"].toArray(), kListCap, "triage.json");
    QJsonObject sec{{"count", sj["secrets"].toArray().size()}};
    putCapped(sec, "sample", sj["secrets"].toArray(), 50, "triage.json");
    QJsonObject strs{{"count", sj["count"]}, {"file", "strings.txt"}, {"addresses", a}, {"secrets", sec}};
    if (sj.contains("masked")) strs["masked"] = sj["masked"];   // values masked in strings.txt, all rules together
    out["strings"] = strs;
    out["files"] = QJsonArray{"triage.json", "triage.md", "strings.txt"};
    return out;
}

// The tools a triage uses when they are there. A triage made while one was missing is not reused once it is there:
// its part (libmagic's answer, the strings, rz-bin's and binwalk's view of a non-ELF file) would now be different.
const QStringList kTriageTools{"file", "strings", "rz-bin", "binwalk"};

// Whether an earlier triage can stand for a new one: made by this build of nebula (its version and nebula_build, as
// web.* and apk.* compare theirs: another build may parse the same bytes differently, and a triage made before the
// build was recorded is not known to be this one), with the tools that are there now, and with every tool it lacked
// still missing
bool sameTriage(const QJsonObject &d) {
    if (d["tool"].toString() != "nebula" || d["tool_version"].toString() != QString::fromLatin1(NEBULA_VERSION)) return false;
    if (d["nebula_build"].toString() != QString::fromLatin1(NEBULA_BUILD)) return false;
    if (!d["tools_missing"].isArray()) return false;   // made before this was recorded: not known
    for (const QJsonValue &t : d["tools_missing"].toArray())
        if (!findTool(t.toString()).isEmpty()) return false;
    return true;
}

// Why the sealed triage.json in dir cannot be trusted as it is, or "": the artifact's MANIFEST.sha256 must be the one
// its record names, and triage.json must hash to its line there (sealed files stay writable; case.verify says the
// same about the whole case)
QString triageChanged(const QJsonObject &rec, const QString &dir) {
    QFile mf(dir + "/MANIFEST.sha256");
    if (!mf.open(QIODevice::ReadOnly)) return "its MANIFEST.sha256 cannot be read";
    const QByteArray manifest = mf.read(64 << 20);
    if (QString::fromLatin1(QCryptographicHash::hash(manifest, QCryptographicHash::Sha256).toHex()) != rec["manifest_sha256"].toString())
        return "its MANIFEST.sha256 is not the one recorded when it was sealed";
    QString listed;
    for (const QByteArray &line : manifest.split('\n'))
        if (line.endsWith("  triage.json")) listed = QString::fromLatin1(line.left(64));
    if (listed.isEmpty()) return "its manifest does not list triage.json";
    if (hashFile(dir + "/triage.json")["sha256"].toString() != listed) return "its triage.json changed after it was sealed";
    return {};
}

QJsonValue triage(const QJsonObject &p, Ctx &ctx) {
    Case &c = ctx.kase();
    const QString id = evidenceId(ctx, reqStr(p, "evidence"), "native binary examined with native.triage");
    QString redoneBecause;
    if (!p["force"].toBool()) {
        // the last sealed triage of these bytes, made the same way: an open or failed one is no answer
        const QJsonObject prev = c.latestDerived("native-triage", id, sameTriage);
        if (!prev.isEmpty()) {
            const QString prevId = prev["id"].toString();
            const QString dir = c.derivedDir(prevId);
            const QString changed = triageChanged(c.derivedItem(prevId), dir);
            const QJsonObject full = changed.isEmpty() ? readJsonFile(dir + "/triage.json") : QJsonObject();
            if (!full.isEmpty()) {
                QJsonObject out = compactTriage(full, prevId, dir);
                out["reused"] = true;
                out["note"] = "already triaged in " + prevId + "; force=true does it again";
                return out;
            }
            redoneBecause = "triaged again: " + prevId + (changed.isEmpty() ? QString(" could not be read") : " " + changed) + " (case.verify shows the damage)";
        }
    }
    const QJsonObject ev = c.evidenceItem(id);
    const QString file = c.evidenceFile(id);
    const QString dir = c.beginDerived("native-triage", {{"inputs", QJsonArray{id}}, {"tool", "nebula"}, {"tool_version", NEBULA_VERSION},
                                                         {"nebula_build", NEBULA_BUILD}, {"command", "native.triage evidence=" + id}});
    bool ran = false;   // something was made in the artifact: if the triage stops, it is kept as failed
    try {
        QJsonArray toolsUsed{QJsonObject{{"tool", "nebula"}, {"version", NEBULA_VERSION}, {"command", "native.triage evidence=" + id + " (ELF parser, entropy)"}}};
        QJsonObject t{{"evidence", QJsonObject{{"id", id}, {"name", ev["name"]}, {"sha256", ev["sha256"]}, {"size", ev["size"]}}}};
        QStringList notes;
        if (!redoneBecause.isEmpty()) notes << redoneBecause;
        QStringList missing;   // kTriageTools this triage looked for and did not find
        for (const QString &tool : kTriageTools)
            if (findTool(tool).isEmpty()) missing << tool;
        RunOptions quick;
        quick.timeoutMs = 120000;

        // What comes from the file (file(1)'s answer, ELF strings such as .comment, rz-bin's fields, binwalk's
        // descriptions, the strings themselves) goes through the credential rules before nebula writes or returns it.
        // The tools write to a scratch folder outside the case; the artifact keeps their output with credentials
        // masked, and the clear values stay in the evidence.
        QTemporaryDir scratch;
        if (!scratch.isValid()) throw Error("cannot make a temporary folder for the tools' output: " + scratch.errorString());
        if (!findTool("file").isEmpty()) {
            ran = true;
            const RunResult r = runTool(ctx, "file", {"-b", file}, quick, scratch.path());
            keepRedacted(scratch.path(), "file", dir);
            t["file"] = Patterns::redactText(QString::fromUtf8(r.out).trimmed().left(1000));
            toolsUsed << toolRun("file", r);
        } else {
            notes << "file(1) is not installed: no libmagic identification";
        }

        QFile f(file);
        if (!f.open(QIODevice::ReadOnly)) throw Error("cannot read " + file + ": " + f.errorString());
        // mapped, not read: firmware images can be larger than memory would like
        const uchar *mapped = f.size() > 0 ? f.map(0, f.size()) : nullptr;
        const QByteArray data = mapped ? QByteArray::fromRawData(reinterpret_cast<const char *>(mapped), qsizetype(f.size())) : f.readAll();
        t["size"] = qint64(data.size());
        t["entropy"] = std::round(entropy(data) * 1000) / 1000;

        QString elfError;
        const QJsonObject elf = parseElf(data, &elfError);
        if (!elf.isEmpty()) {
            t["format"] = "elf";
            t["elf"] = Patterns::redactJson(elf);
        } else {
            t["format"] = "other";
            if (data.startsWith("\x7f" "ELF")) t["elf_error"] = Patterns::redactText(elfError);
            t["block_entropy"] = blockEntropy(data);
            if (!findTool("rz-bin").isEmpty()) {
                ran = true;
                const RunResult r = runTool(ctx, "rz-bin", {"-I", "-j", file}, quick, scratch.path());
                keepRedacted(scratch.path(), "rz-bin", dir);
                const QJsonObject j = QJsonDocument::fromJson(r.out).object();
                if (!j.isEmpty()) t["rz_bin"] = Patterns::redactJson(j.contains("info") ? j["info"].toObject() : j);
                toolsUsed << toolRun("rz-bin", r);
            }
            if (!findTool("binwalk").isEmpty()) {
                // a signature scan only (no -e): nothing is extracted or written next to the original
                RunOptions o;
                o.timeoutMs = 600000;
                ran = true;
                const RunResult r = runTool(ctx, "binwalk", {file}, o, scratch.path());
                keepRedacted(scratch.path(), "binwalk", dir);
                QJsonArray lines;
                for (const QByteArray &l : r.out.split('\n')) {
                    const QString s = QString::fromUtf8(l).trimmed();
                    if (!s.isEmpty() && s[0].isDigit() && lines.size() < 500) lines << Patterns::redactText(s.left(300));
                }
                t["binwalk"] = lines;
                toolsUsed << toolRun("binwalk", r);
            }
        }

        // strings, then the addresses and credentials they hold. They are found in the clear strings; strings.txt
        // keeps them masked, line for line, so the line numbers point into it.
        const QString rawStrings = scratch.filePath("strings.txt");
        bool haveStrings = false;
        ran = true;
        if (!findTool("strings").isEmpty()) {
            RunOptions o;
            o.timeoutMs = 900000;
            o.stdoutFile = rawStrings;
            const RunResult r = runTool(ctx, "strings", {"-a", "-n", "6", file}, o, scratch.path());
            keepRedacted(scratch.path(), "strings", dir);   // its stderr
            toolsUsed << toolRun("strings", r);
            haveStrings = r.ok();
            if (!haveStrings) notes << "strings failed (" + errOf(r, 300) + "): built-in extraction used";
        }
        if (!haveStrings) {
            writeFile(rawStrings, printableRuns(data, 6));
            toolsUsed << QJsonObject{{"tool", "nebula"}, {"version", NEBULA_VERSION}, {"command", "built-in printable ASCII runs of 6 or more (as strings -a -n 6)"}};
        }
        qint64 masked = 0;
        writeRedactedLines(rawStrings, dir + "/strings.txt", &masked);
        qint64 lines = 0;
        {
            QFile sf(rawStrings);
            if (sf.open(QIODevice::ReadOnly))
                while (!sf.atEnd()) lines += sf.read(1 << 20).count('\n');
        }
        constexpr qint64 kPatternCap = 16ll << 20;
        const QString text = QString::fromUtf8(readCapped(rawStrings, kPatternCap));
        // addresses come back sanitized and secrets masked, each with its keyed fingerprint (never a plain hash)
        t["strings"] = QJsonObject{{"count", lines}, {"file", "strings.txt"}, {"truncated", QFileInfo(rawStrings).size() > kPatternCap},
                                   {"masked", masked}, {"addresses", Patterns::toJson(Patterns::addresses(text, 5000))},
                                   {"secrets", Patterns::toJson(Patterns::secrets(text, 1000))}};
        if (!elf.isEmpty()) t["jni_strings"] = jniStrings(text);
        t["tools"] = toolsUsed;
        if (!notes.isEmpty()) t["notes"] = QJsonArray::fromStringList(notes);

        writeJsonFile(dir + "/triage.json", t);
        writeFile(dir + "/triage.md", triageMarkdown(t).toUtf8());
        const QJsonObject sealed =
            c.sealDerived(dir, {{"summary", triageLine(t)}, {"tools", toolsUsed}, {"tools_missing", QJsonArray::fromStringList(missing)}}, ctx.actor);
        QJsonObject out = compactTriage(t, sealed["id"].toString(), dir);
        if (!notes.isEmpty()) out["notes"] = QJsonArray::fromStringList(notes);
        return out;
    } catch (const std::exception &e) {
        closeAfterError(c, dir, ran, "native.triage stopped: " + QString::fromUtf8(e.what()), ctx.actor);
        throw;
    }
}

// --- native.yara ------------------------------------------------------------------------------------------------

// The bytes yara -s printed for a matched string: hex strings as "4B 45 59", other strings as text with C escapes
// (\xNN, \n, \r, \t, \\, \")
QByteArray yaraBytes(const QString &data) {
    static const QRegularExpression hexForm("^[0-9A-Fa-f]{2}(?: [0-9A-Fa-f]{2})*$");
    if (hexForm.match(data).hasMatch()) return QByteArray::fromHex(data.toLatin1());
    const QByteArray in = data.toLatin1();
    QByteArray out;
    for (qsizetype i = 0; i < in.size(); ++i) {
        if (in[i] != '\\' || i + 1 >= in.size()) {
            out += in[i];
            continue;
        }
        const char e = in[++i];
        bool ok = false;
        const int v = e == 'x' && i + 2 < in.size() ? in.mid(i + 1, 2).toInt(&ok, 16) : 0;
        if (ok) {
            out += char(v);
            i += 2;
        } else {
            out += e == 'n' ? '\n' : e == 'r' ? '\r' : e == 't' ? '\t' : e;
        }
    }
    return out;
}

// A matched string is masked when the rule's own name for it says it holds a credential, or when the credential rules
// (Patterns::redactText: key formats, assignments, headers, cookies, URL user info, ...) find one in any form yara
// prints it: as text, with its escapes decoded, as hex bytes, or as UTF-16 ("wide") text. The whole value is masked
// then: a part of it in clear can be the part that matters.
bool secretMatch(const QString &id, const QString &data) {
    static const QRegularExpression secretId("key|secret|token|pass|cred|auth|bearer|cookie|session", QRegularExpression::CaseInsensitiveOption);
    if (secretId.match(id).hasMatch()) return true;
    const auto finds = [](const QString &text) { return !Patterns::secrets(text, 1).isEmpty() || Patterns::redactText(text) != text; };
    if (finds(data)) return true;
    QByteArray bytes = yaraBytes(data);
    if (finds(QString::fromLatin1(bytes))) return true;
    bytes.removeIf([](char ch) { return ch == '\0'; });
    return finds(QString::fromLatin1(bytes));
}

// Why yara -r cannot be pointed at this folder, or "". It follows symbolic links, so a link that leads out of the
// folder would scan files the case does not hold; and it prints one line per match, so a file name with a line break
// (files in derived artifacts come from untrusted input) could pass for a match of its own.
QString scanProblem(const QString &root) {
    const QString base = QDir(root).canonicalPath();
    QDirIterator it(root, QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QFileInfo fi(it.next());
        const QString rel = printable(QDir(root).relativeFilePath(fi.filePath()));
        if (Platform::hasControlChars(fi.fileName())) return rel + " has a control character in its name";
        if (!fi.isSymLink()) continue;
        const QString to = fi.canonicalFilePath();   // "" for a link to nothing: yara cannot read through it either
        if (!to.isEmpty() && to != base && !to.startsWith(base + "/")) return rel + " is a link to " + printable(to) + ", outside the artifact";
    }
    return {};
}

// Whether a path (canonical) lies in a case's run-state folder: .nebula/ holds the case key and the lock
bool inNebulaFolder(const QString &canonical) {
    for (const QString &part : canonical.split('/', Qt::SkipEmptyParts))
        if (part == ".nebula") return true;
    return false;
}

bool ruleFileName(const QString &name) { return name.endsWith(".yar", Qt::CaseInsensitive) || name.endsWith(".yara", Qt::CaseInsensitive); }

// The rule files a rules= argument names, as regular files: one .yar/.yara file, or those in a folder (recursively).
// They are copied into the artifact and their hashes recorded, so nothing but rules may come in: no other file
// (a case's .nebula/secret.key, say), nothing in any case's .nebula/ folder, no link that leads out of the folder,
// no FIFO or device. A refusal is recorded as one.
QStringList ruleFilesOf(const QString &rules, QString *root) {
    const QFileInfo ri(rules);
    QStringList out;
    if (ri.isDir()) {
        const QString base = QDir(ri.absoluteFilePath()).canonicalPath();
        if (inNebulaFolder(base)) throw Refused("refused: " + printable(rules) + " is in a case's .nebula folder (its key and run state), not a rule set");
        *root = ri.absoluteFilePath();
        QDirIterator it(*root, QDir::Files | QDir::System | QDir::Hidden, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const QFileInfo fi(it.next());
            if (!ruleFileName(fi.fileName())) continue;
            const QString to = fi.canonicalFilePath();
            if (fi.isSymLink() && (to.isEmpty() || !to.startsWith(base + "/")))
                throw Refused("refused: " + printable(QDir(*root).relativeFilePath(fi.filePath())) + " in the rules folder is a link that leads out of it");
            if (inNebulaFolder(to)) throw Refused("refused: " + printable(fi.filePath()) + " is in a case's .nebula folder");
            if (!QFileInfo(to).isFile()) continue;   // a FIFO or a device named like a rule file is never opened
            out << fi.absoluteFilePath();
        }
        out.sort();
        if (out.isEmpty()) throw Error("no .yar or .yara files in " + printable(rules));
        return out;
    }
    if (!ri.exists()) throw Error("no YARA rules at " + printable(rules) + " (give a .yar file or a folder of them)");
    const QString to = ri.canonicalFilePath();
    if (inNebulaFolder(to) || inNebulaFolder(QDir::cleanPath(ri.absoluteFilePath())))
        throw Refused("refused: " + printable(rules) + " is in a case's .nebula folder (its key and run state), not a rule set");
    if (!QFileInfo(to).isFile()) throw Refused("refused: " + printable(rules) + " is not a regular file");
    if (!ruleFileName(ri.fileName()) || !ruleFileName(QFileInfo(to).fileName()))
        throw Refused("refused: rules= takes a .yar or .yara file, or a folder of them: " + printable(ri.fileName()) + " is not one");
    *root = ri.absolutePath();
    out << ri.absoluteFilePath();
    return out;
}

QJsonValue yaraScan(const QJsonObject &p, Ctx &ctx) {
    Case &c = ctx.kase();
    const QString rules = absPath(ctx, reqStr(p, "rules"));
    QString rulesRoot;
    const QStringList ruleFiles = ruleFilesOf(rules, &rulesRoot);
    QStringList rels;
    for (const QString &rf : ruleFiles) {
        const QString rel = QDir(rulesRoot).relativeFilePath(rf);
        if (rel.contains(':')) throw Error("yara reads a rule file argument with ':' as NAMESPACE:FILE: rename " + printable(rf));
        if (Platform::hasControlChars(rel)) throw Error("a rule file name has a control character: " + printable(rel));
        rels << rel;
    }
    const QString yara = requireTool("yara");

    const QString targetRef = reqStr(p, "target");
    static const QRegularExpression didRe("^D-\\d+$");
    QString input, target;
    if (didRe.match(targetRef).hasMatch()) {
        c.derivedItem(targetRef);
        input = targetRef;
        target = c.derivedDir(targetRef);
        const QString problem = scanProblem(target);
        if (!problem.isEmpty()) throw Refused("refused: " + problem + ". native.yara scans only what " + targetRef + " holds; scan its files one by one instead");
    } else {
        input = evidenceId(ctx, targetRef, "scanned with YARA");
        target = c.evidenceFile(input);
    }
    // yara reads the copies kept in the artifact, by their path from the artifact's rules folder: the hashes recorded
    // are those of the rules that ran, and "./" keeps a path from reading as NAMESPACE:FILE
    QStringList args{"-s", "-r", "-w"};
    for (const QString &rel : rels) args << "./" + rel;
    args << target;
    const QString dir = c.beginDerived("yara", {{"inputs", QJsonArray{input}}, {"tool", "yara"}, {"tool_version", toolVersion("yara")},
                                                {"command", commandLine(yara, args)}});
    bool open = true, ran = false;
    try {
        // the rule set is part of the method: a copy with its hashes, so the scan can be repeated and checked. The copy
        // is made from the file the check above accepted (its canonical path), never through a link.
        QJsonArray ruleRecs;
        for (int i = 0; i < ruleFiles.size(); ++i) {
            const QString copy = dir + "/rules/" + rels[i];
            QDir().mkpath(QFileInfo(copy).absolutePath());
            const QString from = QFileInfo(ruleFiles[i]).canonicalFilePath();
            if (from.isEmpty() || !QFile::copy(from, copy)) throw Error("cannot copy " + printable(ruleFiles[i]) + " into " + dir + "/rules");
            ruleRecs << QJsonObject{{"file", rels[i]}, {"source", ruleFiles[i]}, {"sha256", hashFile(copy)["sha256"]}};
        }

        // yara prints every matched string in clear. Its output goes to a scratch file outside the case and is read
        // from there; the artifact keeps it as yara.stdout.txt with the same strings masked as in matches.json.
        QTemporaryDir scratch;
        if (!scratch.isValid()) throw Error("cannot make a temporary folder for yara's output: " + scratch.errorString());
        RunOptions o;
        o.timeoutMs = 1800000;
        o.cwd = dir + "/rules";
        o.stdoutFile = scratch.filePath("matches.raw");
        ran = true;
        const RunResult r = runTool(ctx, "yara", args, o, scratch.path());
        keepRedacted(scratch.path(), "yara", dir);   // its stderr, which can quote what it read
        const QStringList errors = Patterns::redactText(r.errText(4000)).split('\n', Qt::SkipEmptyParts).mid(0, 50);

        const QDir caseDir(c.dir());
        const auto shown = [&](const QString &path) {
            const QString rel = caseDir.relativeFilePath(path);
            return Patterns::redactText(rel.startsWith("..") ? path : rel);
        };
        QJsonArray matches;
        QSet<QString> rulesHit, filesHit;
        int stringCount = 0, maskedCount = 0, unparsed = 0;
        QJsonObject cur;
        QJsonArray curStrings;
        int curDropped = 0;
        const auto flush = [&] {
            if (cur.isEmpty()) return;
            cur["strings"] = curStrings;
            if (curDropped) cur["strings_truncated"] = QString("%1 more, see yara.stdout.txt").arg(curDropped);
            matches << cur;
            cur = {};
            curStrings = {};
            curDropped = 0;
        };
        QFile kept(dir + "/yara.stdout.txt");
        if (!kept.open(QIODevice::WriteOnly)) throw Error("cannot write " + kept.fileName() + ": " + kept.errorString());
        QFile raw(o.stdoutFile);
        if (raw.open(QIODevice::ReadOnly)) {
            static const QRegularExpression strLine("^(0x[0-9a-fA-F]+):(\\$[^:]*):\\s?(.*)$");
            static const QRegularExpression ruleLine("^([A-Za-z_][A-Za-z0-9_]*) (.+)$");
            while (!raw.atEnd()) {
                QByteArray bytes = raw.readLine();
                while (bytes.endsWith('\n') || bytes.endsWith('\r')) bytes.chop(1);
                const QString line = QString::fromUtf8(bytes);
                if (line.trimmed().isEmpty()) continue;
                QString keptLine;
                if (const auto m = strLine.match(line); m.hasMatch()) {
                    const bool masked = secretMatch(m.captured(2), m.captured(3));
                    const QString data = masked ? Patterns::mask(m.captured(3)) : m.captured(3);
                    const QString sid = Patterns::redactText(m.captured(2));
                    keptLine = m.captured(1) + ":" + sid + ": " + data;
                    if (cur.isEmpty()) {
                        ++unparsed;   // a string with no rule line before it
                    } else {
                        ++stringCount;
                        if (masked) ++maskedCount;
                        if (curStrings.size() >= 1000) {
                            ++curDropped;
                        } else {
                            QJsonObject s{{"offset", m.captured(1)}, {"id", sid}, {"data", data.left(400)}};
                            if (masked) s["masked"] = true;
                            curStrings << s;
                        }
                    }
                } else if (const auto rm = ruleLine.match(line); rm.hasMatch()) {
                    flush();
                    const QString rule = rm.captured(1), path = rm.captured(2);
                    rulesHit.insert(rule);
                    filesHit.insert(path);
                    cur = QJsonObject{{"rule", rule}, {"file", shown(path)}};
                    keptLine = rule + " " + Patterns::redactText(path);
                } else {
                    flush();
                    ++unparsed;
                    keptLine = Patterns::redactText(line);
                }
                kept.write((keptLine + "\n").toUtf8());
            }
        }
        flush();
        kept.close();
        if (kept.size() == 0) kept.remove();   // as runTool does for a stream the tool left empty

        // A scan is complete only when yara ran to its end: exit 0, not stopped by its time limit or a signal. One
        // that stopped part-way may have printed some matches, and says nothing about the files it did not reach.
        const bool complete = r.ok();
        const QString stopped = r.timedOut ? QString("timed out after %1 s").arg(o.timeoutMs / 1000)
                                : !r.error.isEmpty() ? QStringLiteral("crashed or was killed")
                                                     : QString("exit %1").arg(r.exitCode);
        QStringList ruleList(rulesHit.begin(), rulesHit.end());
        ruleList.sort();
        QJsonObject full{{"target", shown(target)}, {"input", input}, {"rules", ruleRecs}, {"matches", matches}, {"rules_hit", QJsonArray::fromStringList(ruleList)},
                         {"files_hit", filesHit.size()}, {"strings", stringCount}, {"masked", maskedCount}, {"errors", QJsonArray::fromStringList(errors)},
                         {"exit", r.exitCode}, {"timed_out", r.timedOut}, {"complete", complete}};
        if (unparsed) full["unparsed_lines"] = unparsed;
        writeJsonFile(dir + "/matches.json", full);

        QStringList ruleNames;
        for (const QJsonValue &v : ruleRecs) ruleNames << v.toObject()["file"].toString();
        QString md = QString("# YARA: %1\n\nTarget %2 (%3), %4 rule file(s), yara %5.\n\n")
                         .arg(mdText(input), mdCode(shown(target)), mdText(input))
                         .arg(ruleFiles.size())
                         .arg(mdText(toolVersion("yara")));
        md += complete ? QString("The scan ran to its end (yara exited 0).\n\n")
                       : QString("**INCOMPLETE: yara stopped (%1) before the end of the scan.** The matches below are those it printed before it "
                                 "stopped; files it did not reach were not scanned, so no match there says nothing.\n\n").arg(mdText(stopped));
        md += QString("%1 match(es) of %2 rule(s) in %3 file(s). Matched strings that look like credentials are masked here and in yara.stdout.txt, "
                      "yara's output.\n")
                  .arg(matches.size())
                  .arg(ruleList.size())
                  .arg(filesHit.size());
        if (unparsed) md += QString("\n%1 line(s) of yara's output could not be read as a match; they are in yara.stdout.txt.\n").arg(unparsed);
        md += "\n## Rules\n\n";
        for (const QJsonValue &v : ruleRecs) md += "- " + mdCode(v.toObject()["file"].toString()) + " sha256 " + mdCode(v.toObject()["sha256"].toString()) + "\n";
        md += "\n## Matches\n\n";
        for (int i = 0; i < matches.size() && i < 500; ++i) {
            const QJsonObject m = matches[i].toObject();
            md += "### " + mdText(m["rule"].toString()) + " in " + mdCode(m["file"].toString()) + "\n\n";
            const QJsonArray ss = m["strings"].toArray();
            for (int j = 0; j < ss.size() && j < 20; ++j) {
                const QJsonObject s = ss[j].toObject();
                md += "- " + mdText(s["offset"].toString()) + " " + mdText(s["id"].toString()) + ": " + mdCode(s["data"].toString().left(160)) + "\n";
            }
            if (ss.size() > 20) md += QString("- … %1 more in matches.json\n").arg(ss.size() - 20);
            md += "\n";
        }
        if (!errors.isEmpty()) md += "## Errors\n\n" + mdBlock(errors.join("\n"));
        writeFile(dir + "/matches.md", md.toUtf8());

        if (!complete) {
            // kept as failed with what it found: a part of a scan is never sealed as the scan
            const QString why = matches.isEmpty() ? QString("yara failed (%1): %2").arg(stopped, errOf(r, 800))
                                                  : QString("incomplete: yara stopped (%1) after %2 match(es) of %3 rule(s); files it did not reach were not "
                                                            "scanned")
                                                        .arg(stopped)
                                                        .arg(matches.size())
                                                        .arg(ruleList.size());
            c.failDerived(dir, why, {{"rules", ruleRecs}, {"exit", r.exitCode}, {"timed_out", r.timedOut}, {"complete", false}}, ctx.actor);
            open = false;
            throw Error(why + ". The attempt is recorded as failed in " + derivedIdOf(dir) + (matches.isEmpty() ? QString() : " (matches.json lists what it printed)"));
        }

        const QString summary = QString("%1 YARA match(es) of %2 rule(s) in %3 file(s) of %4 (complete scan)").arg(matches.size()).arg(ruleList.size()).arg(filesHit.size()).arg(input);
        const QJsonObject sealed = c.sealDerived(dir, {{"summary", summary}, {"rules", ruleRecs}, {"exit", r.exitCode}, {"complete", true}}, ctx.actor);
        open = false;
        QJsonObject out{{"derived", sealed["id"]}, {"dir", dir}, {"target", input}, {"rule_files", ruleFiles.size()}, {"matches", matches.size()},
                        {"files_hit", filesHit.size()}, {"strings", stringCount}, {"masked", maskedCount}, {"exit", r.exitCode}, {"timed_out", r.timedOut},
                        {"complete", true}};
        if (unparsed) out["unparsed_lines"] = unparsed;
        putCapped(out, "rules_hit", QJsonArray::fromStringList(ruleList), kListCap, "matches.json");
        QJsonArray sample;
        for (int i = 0; i < matches.size() && i < 20; ++i) {
            QJsonObject m = matches[i].toObject();
            putCapped(m, "strings", m["strings"].toArray(), 5, "matches.json");
            m.remove("strings_truncated");
            sample << m;
        }
        out["sample"] = sample;
        if (matches.size() > 20) out["sample_truncated"] = QString("%1 more, see matches.json").arg(matches.size() - 20);
        if (!errors.isEmpty()) putCapped(out, "errors", QJsonArray::fromStringList(errors), 10, "matches.json");
        return out;
    } catch (const std::exception &e) {
        if (open) closeAfterError(c, dir, ran, "native.yara stopped: " + QString::fromUtf8(e.what()), ctx.actor);
        throw;
    }
}

// --- debugger sessions ------------------------------------------------------------------------------------------

bool isLocalHost(const QString &host) {
    const QString h = host.trimmed().toLower();
    if (h.isEmpty() || h == "localhost") return true;
    const QHostAddress a(h);
    return !a.isNull() && a.isLoopback();
}

// Every debugger target outside the case needs a recorded, current authorization, this machine's loopback included:
// a local port can be an adb forward, an ssh tunnel or a socat relay to a device, so where it leads cannot be told
// from its address (what listens there is recorded; see describeLocalPort)
void requireDebugAuthorization(const Case &c, const QString &what) {
    const QString problem = c.authorizationProblem();
    if (!problem.isEmpty())
        throw Refused("refused: " + problem + ". A debugger target (" + printable(what) + ") reaches outside the case, which needs a current "
                      "authorization: ask the lead to check the authorization. Static work (native.triage, native.gdb on file: and core:) "
                      "goes on without one.");
}

// The host a debugger connects to, as the debugger is given it. Another machine must also be in the case's scope,
// and the debugger gets the host in the form that was checked.
QString debugHost(const Case &c, const QString &host) {
    requireDebugAuthorization(c, host);
    if (isLocalHost(host)) {
        const QString h = host.trimmed().toLower();
        return h.isEmpty() || h == "localhost" ? QStringLiteral("localhost") : QHostAddress(h).toString();
    }
    // a scope pattern names no one host to connect to
    if (Case::normalizedHost(host).isEmpty()) throw Refused("out of scope: '" + printable(host) + "' is not one host that every tool reads the same way");
    return c.requireHost(host);
}

int parsePort(const QString &s, const QString &what) {
    bool ok = false;
    const int port = s.trimmed().toInt(&ok);
    if (!ok || port < 1 || port > 65535) throw Error("not a port in " + what + ": '" + printable(s) + "'");
    return port;
}

// "HOST:PORT" or "[v6]:PORT" -> host, port
void splitHostPort(const QString &s, const QString &what, QString *host, int *port) {
    if (s.startsWith('[')) {
        const qsizetype close = s.indexOf(']');
        if (close < 0 || s.mid(close + 1, 1) != ":") throw Error("expected [ADDRESS]:PORT in " + what);
        *host = s.mid(1, close - 1);
        *port = parsePort(s.mid(close + 2), what);
    } else {
        const qsizetype colon = s.lastIndexOf(':');
        if (colon <= 0) throw Error("expected HOST:PORT in " + what + ", got '" + printable(s) + "'");
        *host = s.left(colon);
        *port = parsePort(s.mid(colon + 1), what);
    }
    static const QRegularExpression hostRe("^[A-Za-z0-9._-]+$|^[0-9A-Fa-f:.]+$");
    if (!hostRe.match(*host).hasMatch()) throw Error("not a host name or address in " + what + ": '" + printable(*host) + "'");
}

QString withPort(const QString &host, int port) { return (host.contains(':') ? "[" + host + "]" : host) + ":" + QString::number(port); }

// What a debugger session reaches besides the case's own files, for the record: local ports and serial lines
struct DebugReach {
    QList<int> ports;      // ports of this machine (loopback)
    QStringList serial;    // serial lines (/dev/tty...)
    bool connected = false;   // a remote target was named: run, start and attach go to it, never to this machine
};

// A file argument for gdb's file and core-file commands, which split at spaces and read quotes and backslashes
QString gdbFileArg(const QString &path) {
    if (!path.contains(QRegularExpression("[\\s'\"\\\\]"))) return path;
    QString s = path;
    s.replace("\\", "\\\\").replace("\"", "\\\"");
    return "\"" + s + "\"";
}

// A file of the case for gdb's file commands: an evidence id (E-0001) or an absolute path inside the case, outside
// its .nebula folder. gdb loads nothing from this machine but the case's files: provenance, and no host binary's
// scripts (auto-load is off as well).
QString gdbCaseFile(const Case &c, const QString &arg, const QString &command) {
    static const QRegularExpression idRe("^E-\\d+$");
    if (idRe.match(arg).hasMatch()) return c.evidenceFile(arg);
    const QString base = QDir(c.dir()).canonicalPath();
    const QFileInfo fi(arg);
    const QString to = fi.isAbsolute() ? fi.canonicalFilePath() : QString();
    if (to.isEmpty() || !to.startsWith(base + "/") || to.startsWith(base + "/.nebula/") || !QFileInfo(to).isFile())
        throw Refused("refused: '" + printable(command.left(120)) + "' names a file that is not one of the case's (give an evidence id such as E-0001, "
                      "or the full path of a file in evidence/ or derived/)");
    return to;
}

// A file gdb writes (dump, append, gcore): one plain name, which lands in the session's derived folder (gdb's
// working directory), never a path elsewhere on this machine
QString gdbOutputName(const QString &name, const QString &command) {
    static const QRegularExpression plain("^[A-Za-z0-9][A-Za-z0-9._-]{0,120}$");
    if (!plain.match(name).hasMatch())
        throw Refused("refused: '" + printable(command.left(120)) + "' would write outside the session's folder: give a plain file name (mem.bin), "
                      "which gdb writes into the session's derived artifact");
    return name;
}

// The first word of rest (in double or single quotes, or up to a space), and what follows it
QPair<QString, QString> firstArg(const QString &rest) {
    const QString r = rest.trimmed();
    if (r.startsWith('"') || r.startsWith('\'')) {
        const qsizetype close = r.indexOf(r[0], 1);
        if (close > 0) return {r.mid(1, close - 1), r.mid(close + 1).trimmed()};
    }
    const qsizetype sp = r.indexOf(QRegularExpression("\\s"));
    return sp < 0 ? QPair<QString, QString>{r, QString()} : QPair<QString, QString>{r.left(sp), r.mid(sp + 1).trimmed()};
}

// The commands native.gdb types: inspection and stepping, nothing that reaches this machine. An allowlist: gdb has
// many ways to run a program or load code (shell, make, pipe, python, guile, source, jit-reader-load, auto-load
// scripts, the $_shell function, set exec-wrapper, target native, ...), and a list of what to refuse always misses one.
const QSet<QString> kGdbInspect{
    // read state
    "info", "i", "inf", "show", "x", "print", "p", "inspect", "output", "call", "printf", "echo", "display", "undisplay", "ptype", "whatis",
    "backtrace", "bt", "where", "frame", "f", "up", "down", "select-frame", "thread", "list", "l", "disassemble", "disas",
    // stop
    "break", "b", "br", "tbreak", "tb", "hbreak", "thbreak", "rbreak", "watch", "wa", "rwatch", "awatch", "delete", "d", "del", "disable", "dis",
    "disa", "enable", "en", "condition", "ignore", "clear", "catch", "tcatch", "handle",
    // move (on the target the session is connected to)
    "continue", "c", "cont", "step", "s", "stepi", "si", "next", "n", "nexti", "ni", "finish", "fin", "until", "u", "advance", "kill", "k",
    "interrupt", "sharedlibrary", "detach", "disconnect"};
// set: these settings only (how values print, the architecture, where the case's libraries are)
const QSet<QString> kGdbSettings{"var", "variable", "architecture", "arch", "print", "disassembly-flavor", "disassemble-next-line", "endian", "osabi",
                                 "language", "radix", "input-radix", "output-radix", "width", "height", "listsize", "confirm", "scheduler-locking",
                                 "step-mode", "breakpoint", "can-use-hw-watchpoints", "remotetimeout", "max-value-size", "charset", "verbose",
                                 "backtrace", "sysroot", "solib-search-path", "debug-file-directory"};

QString gdbRefusal(const QString &t, const QString &why) {
    return "refused: '" + printable(t.left(80)) + "' " + why +
           ". native.gdb types inspection and stepping commands only (info, x, print, bt, break, watch, continue, step, disassemble, set var, "
           "target remote, symbol-file, dump into the session's folder, ...)";
}

// One examiner command for gdb (native.gdb commands=), checked; returns the command to give gdb:
// - nothing that looks like a credential (typed into a pane, it stays in its scrollback; in a record, in the log);
// - $_shell nowhere in it; the command must be one of kGdbInspect, set with one of kGdbSettings or a $variable,
//   target remote / extended-remote, a file command naming a case file, or dump/append/gcore into a plain name;
// - target remote / extended-remote: the host must be in scope (this machine's ports and serial lines too need a
//   current authorization), gdb is given the host as it was checked, and nothing may follow the address;
// - run, start, starti and attach only after a remote target was named: gdb is also started with
//   auto-connect-native-target off, so it cannot run or attach to anything on this machine whatever the text said.
QString gdbCommand(const Case &c, const QString &cmd, DebugReach *reach) {
    if (cmd.contains('\n') || cmd.contains('\r')) throw Error("one gdb command per entry; no line breaks: " + printable(cmd.left(80)));
    if (Platform::hasControlChars(cmd)) throw Error("a control character in a gdb command: " + printable(cmd.left(80)));
    if (!Patterns::secrets(cmd, 1).isEmpty() || Patterns::redactText(cmd) != cmd)
        throw Refused("refused: the gdb command '" + Patterns::redactText(cmd).left(160) + "' holds what looks like a credential; nebula types none into a pane");
    const QString t = cmd.trimmed();
    // gdb >= 14 runs a shell command from any expression through $_shell (print, output, printf, set var, x, ...)
    if (t.contains(QLatin1String("$_shell"), Qt::CaseInsensitive)) throw Refused(gdbRefusal(t, "calls $_shell, which runs a command on this machine"));
    // the name: the first word, up to a /FMT suffix (x/16xw, p/x)
    static const QRegularExpression head("^([A-Za-z][A-Za-z0-9_-]*)(?:/\\S*)?(?:\\s+(.*))?$");
    const auto hm = head.match(t);
    if (!hm.hasMatch()) throw Refused(gdbRefusal(t, "runs other commands or programs"));
    const QString name = hm.captured(1).toLower(), rest = hm.captured(2).trimmed();
    const QString second = rest.section(QRegularExpression("\\s+"), 0, 0).toLower();

    // target remote / extended-remote (gdb takes "tar", "targ", ... for target, "rem", "ext", ... for the kinds)
    if (name.size() >= 3 && QStringLiteral("target").startsWith(name)) {
        static const QRegularExpression targetRe("^(\\S+)\\s*(.*)$");
        const auto m = targetRe.match(rest);
        const QString kind = m.captured(1).toLower();
        const bool extended = kind.size() >= 3 && QStringLiteral("extended-remote").startsWith(kind);
        if (!extended && !(kind.size() >= 3 && QStringLiteral("remote").startsWith(kind)))
            throw Refused(gdbRefusal(t, "is not a remote target (core files and executables go in target=core:E-xxxx file:E-yyyy; gdb never runs "
                                        "anything on this machine)"));
        const QString addr = m.captured(2).trimmed();
        if (addr.startsWith('|')) throw Refused("refused: a pipe target runs a program; connect to a gdbserver with target=remote:HOST:PORT instead");
        if (addr.isEmpty()) throw Error("give the target command an address (HOST:PORT, :PORT or a serial line): " + printable(t.left(80)));
        if (addr.contains(QRegularExpression("\\s")))
            throw Error("give a target command one address (HOST:PORT, :PORT or a serial device) and nothing after it: " + printable(t.left(80)));
        const QString verb = extended ? "extended-remote" : "remote";
        if (addr.startsWith('/')) {
            // a serial line of this machine, and whatever is at its other end
            if (!addr.startsWith("/dev/") || addr.contains("/../") || addr.contains("/./"))
                throw Refused(gdbRefusal(t, "names a file, not a serial line (/dev/tty...)"));
            requireDebugAuthorization(c, addr);
            reach->serial << addr;
            reach->connected = true;
            return QString("target %1 %2").arg(verb, addr);
        }
        static const QRegularExpression proto("^(?:tcp4?|tcp6|udp4?|udp6):");
        const QString prefix = proto.match(addr).captured(0);
        const QString hostPort = addr.mid(prefix.size());
        QString host;
        int port = 0;
        if (hostPort.startsWith(':')) {
            port = parsePort(hostPort.mid(1), "a gdb target command");   // ":PORT" is this machine
            host = "localhost";
        } else {
            splitHostPort(hostPort, "a gdb target command", &host, &port);
        }
        const QString checked = debugHost(c, host);
        if (isLocalHost(host)) reach->ports << port;
        reach->connected = true;
        return hostPort.startsWith(':') ? QString("target %1 %2:%3").arg(verb, prefix).arg(port)
                                        : QString("target %1 %2%3").arg(verb, prefix, withPort(checked, port));
    }
    // a target named inside another command (an echo that the old filter refused, printf "-target-select"): refused
    // as before, whatever the command
    static const QRegularExpression inner("(?:^|[^\\w-])tar\\w*\\s+(?:rem|ext)|target-select", QRegularExpression::CaseInsensitiveOption);
    if (inner.match(t).hasMatch()) throw Refused(gdbRefusal(t, "names a target inside another command; give targets with target= or as a command of their own"));

    static const QStringList runs{"run", "r", "start", "starti"};
    if (runs.contains(name) || name == "attach") {
        if (!reach->connected)
            throw Refused("refused: '" + printable(t.left(80)) + "' would " + (name == "attach" ? "attach to a process" : "run the binary") +
                          " on this machine. Run it in an emulator or VM and attach through its gdbserver or QEMU's gdbstub "
                          "(target=remote:HOST:PORT or qemu:PORT)");
        return t;
    }
    if (kGdbInspect.contains(name)) {
        // thread apply, frame apply: a command for every thread or frame
        if ((name == "thread" || name == "frame" || name == "f") && second.size() >= 1 && QStringLiteral("apply").startsWith(second))
            throw Refused(gdbRefusal(t, "runs a command for every thread or frame"));
        if (name == "detach" || name == "disconnect") reach->connected = false;
        return t;
    }
    if (name == "set" || name == "se") {
        if (name == "se") throw Refused(gdbRefusal(t, "abbreviates set: write it out"));
        if (second.startsWith('$')) return t;   // a convenience variable
        if (!kGdbSettings.contains(second)) throw Refused(gdbRefusal(t, "changes a setting native.gdb does not let a session change"));
        if (second == "sysroot" || second == "solib-search-path" || second == "debug-file-directory") {
            // where gdb reads libraries and symbols: the case's files, or the target's own (target:)
            const QString value = rest.section(QRegularExpression("\\s+"), 1).trimmed();
            for (const QString &part : value.split(':', Qt::SkipEmptyParts)) {
                if (part == "target" || part.startsWith("target")) continue;
                const QString canonical = QFileInfo(part).canonicalFilePath(), base = QDir(c.dir()).canonicalPath();
                if (canonical.isEmpty() || !(canonical == base || canonical.startsWith(base + "/")) || canonical.startsWith(base + "/.nebula"))
                    throw Refused(gdbRefusal(t, "points gdb at files that are not the case's (give folders in evidence/ or derived/, or target:)"));
            }
        }
        return t;
    }
    if (name == "file" || name == "exec-file" || name == "symbol-file" || name == "add-symbol-file" || name == "core-file" || name == "core") {
        if (rest.isEmpty()) return t;   // unloads
        const auto [path, more] = firstArg(rest);
        // what may follow: an address, -s SECTION ADDR, -o OFFSET, -readnow (no further files)
        static const QRegularExpression options("^[\\w\\s.$+*()-]*$");
        if (!options.match(more).hasMatch()) throw Refused(gdbRefusal(t, "has arguments native.gdb does not read"));
        const QString file = gdbCaseFile(c, path, t);
        return name + " " + gdbFileArg(file) + (more.isEmpty() ? QString() : " " + more);
    }
    if (name == "dump" || name == "append") {
        // dump [binary|ihex|srec|tekhex|verilog] memory|value FILE ...
        const QStringList words = rest.split(QRegularExpression("\\s+"), Qt::SkipEmptyParts);
        qsizetype at = -1;
        for (qsizetype i = 0; i < words.size() && i < 2; ++i)
            if (words[i] == "memory" || words[i] == "value") at = i + 1;
        if (at < 0 || at >= words.size()) throw Refused(gdbRefusal(t, "is not dump [FORMAT] memory|value FILE ..."));
        gdbOutputName(words[at], t);
        return t;
    }
    if (name == "generate-core-file" || name == "gcore") {
        if (!rest.isEmpty()) gdbOutputName(rest, t);
        return t;
    }
    // an abbreviation of an allowed command is not taken: what gdb makes of it depends on every command it knows
    QStringList meant;
    for (const QString &k : kGdbInspect)
        if (k.startsWith(name) && k.size() > 2) meant << k;
    meant.sort();
    if (!meant.isEmpty() && name.size() >= 3) throw Refused(gdbRefusal(t, "abbreviates a command: write it out (" + meant.join(", ") + ")"));
    throw Refused(gdbRefusal(t, "is not one of the commands native.gdb types (shell, python, source, make, pipe, eval, define, with, monitor, "
                                "jit-reader-load, add-auto-load-safe-path, set logging and the like run programs, load code or write files on this machine)"));
}

QStringList commandList(const QJsonValue &v) {
    QStringList out;
    if (v.isArray())
        for (const QJsonValue &x : v.toArray()) out << x.toString();
    else if (v.isString() && !v.toString().trimmed().isEmpty())
        out << v.toString();
    out.removeAll(QString());
    return out;
}

// What listens on a port of this machine, for the record. A port nebula opened itself (emulator.start's or
// qemu.start's gdbstub) is named as such; any port is described by ss(8) when it is installed ("qemu-system-x86
// pid 4242"), else "unknown".
QString describeLocalPort(Ctx &ctx, int port) {
    Case &c = ctx.kase();
    QStringList said;
    for (const char *key : {"emulator", "qemu"}) {
        const QJsonObject st = c.state()[QLatin1String(key)].toObject();
        if (st["gdb_port"].toInt() == port)
            said << QString("the gdbstub of the %1 nebula started (%2.start%3)")
                        .arg(QLatin1String(key) == QLatin1String("qemu") ? "QEMU guest" : "emulator", QLatin1String(key),
                             st.contains("derived") ? ", " + st["derived"].toString() : QString());
    }
    if (said.isEmpty()) said << "not opened by nebula";
    QString listener = "listener unknown (ss is not installed)";
    if (!findTool("ss").isEmpty()) {
        RunOptions o;
        o.timeoutMs = 10000;
        const RunResult r = runTool(ctx, "ss", {"-H", "-l", "-t", "-n", "-p"}, o);
        listener = "nothing listens there now";
        static const QRegularExpression user("users:\\(\\(\"([^\"]{1,64})\",pid=(\\d+)");
        for (const QString &line : QString::fromUtf8(r.out).split('\n', Qt::SkipEmptyParts)) {
            const QStringList cols = line.simplified().split(' ');
            if (cols.size() < 4 || !cols[3].endsWith(":" + QString::number(port))) continue;
            const auto m = user.match(line);
            listener = m.hasMatch() ? QString("listener %1 (pid %2)").arg(printable(m.captured(1)), m.captured(2)) : "listener of another user";
            break;
        }
        if (!r.ok()) listener = "listener unknown (ss failed)";
    }
    return QString("127.0.0.1:%1: %2; %3").arg(port).arg(said.join(", "), listener);
}

// gdb's own guards, before anything else it reads: no gdbinit of this machine (-nx), no scripts from the files it
// loads (auto-load off: an evidence binary's .debug_gdb_scripts would run on this machine), nothing run or attached
// on this machine (auto-connect-native-target off: run, start and attach need a remote target), and no source file of
// this machine shown as if it were the binary's (every absolute source path leads nowhere)
const QStringList kGdbGuards{"-nx", "-q", "-iex", "set auto-load off", "-iex", "set auto-connect-native-target off",
                             "-iex", "set substitute-path / /nonexistent/nebula-no-host-sources/"};

QJsonValue gdbSession(const QJsonObject &p, Ctx &ctx) {
    Case &c = ctx.kase();
    const QString targetText = reqStr(p, "target");
    QString host, fileRef, coreRef;
    int port = 0;
    QStringList kinds;
    for (const QString &part : targetText.split(QRegularExpression("[,\\s]+"), Qt::SkipEmptyParts)) {
        const QString kind = part.section(':', 0, 0).toLower(), rest = part.section(':', 1);
        if (kinds.contains(kind)) throw Error("the target names " + printable(kind) + ": twice");
        kinds << kind;
        if (kind == "qemu") {
            port = parsePort(rest, "qemu:PORT");
            host = "localhost";
        } else if (kind == "remote") {
            splitHostPort(rest, "remote:HOST:PORT", &host, &port);
        } else if (kind == "core") {
            coreRef = rest;
        } else if (kind == "file") {
            fileRef = rest;
        } else {
            throw Error("unknown target '" + printable(part) + "': use qemu:PORT, remote:HOST:PORT, core:E-xxxx with file:E-yyyy, or file:E-xxxx");
        }
    }
    if (int(kinds.contains("qemu")) + int(kinds.contains("remote")) + int(kinds.contains("core")) > 1)
        throw Error("one of qemu:, remote: or core: at a time (file: goes with any of them)");
    if (kinds.isEmpty()) throw Error("missing parameter: target");
    if ((kinds.contains("core") && coreRef.isEmpty()) || (kinds.contains("file") && fileRef.isEmpty()))
        throw Error("core: and file: need an evidence id or a path, e.g. core:E-0002 file:E-0001");
    // the scope and the authorization first: nothing below happens for a target the case does not cover, and gdb
    // gets the host as checked
    DebugReach reach;
    const QString endpoint = host.isEmpty() ? QString() : withPort(debugHost(c, host), port);
    if (!endpoint.isEmpty()) {
        reach.connected = true;
        if (isLocalHost(host)) reach.ports << port;
    }
    QStringList extra;
    for (const QString &cmd : commandList(p["commands"])) extra << gdbCommand(c, cmd, &reach);
    const QString arch = p["arch"].toString().trimmed();
    static const QRegularExpression archRe("^[A-Za-z0-9_:.+-]+$");
    if (!arch.isEmpty() && !archRe.match(arch).hasMatch()) throw Error("not a gdb architecture name: " + printable(arch));
    const bool batchAsked = p.contains("batch") && !p["batch"].isNull();
    bool batch = batchAsked ? p["batch"].toBool() : !ctx.api;   // no window: the commands run in a batch
    const int timeoutS = p.contains("timeout") ? p["timeout"].toVariant().toInt() : 300;
    if (timeoutS < 1 || timeoutS > 3600) throw Error("timeout is in seconds, 1 to 3600");
    const QString gdb = requireTool("gdb");

    QString fileId, coreId;
    QJsonArray inputs;
    if (!fileRef.isEmpty()) inputs << (fileId = evidenceId(ctx, fileRef, "binary loaded in gdb"));
    if (!coreRef.isEmpty()) inputs << (coreId = evidenceId(ctx, coreRef, "core file examined in gdb"));
    // what the session reaches on this machine, said in the record before anything connects
    QStringList local;
    for (const int lp : std::as_const(reach.ports)) local << describeLocalPort(ctx, lp);
    for (const QString &s : std::as_const(reach.serial)) local << "serial line " + s;
    const QString target = Patterns::redactText(targetText);
    QJsonObject meta{{"inputs", inputs}, {"tool", "gdb"}, {"tool_version", toolVersion("gdb")}, {"target", target}};
    if (!local.isEmpty()) meta["local_targets"] = QJsonArray::fromStringList(local);
    const QString dir = c.beginDerived("gdb-session", meta);
    const QString id = derivedIdOf(dir);
    // the commands that load the case's files and connect, then the examiner's
    QStringList load;
    if (!arch.isEmpty()) load << "set architecture " + arch;
    if (!fileId.isEmpty()) load << "file " + gdbFileArg(c.evidenceFile(fileId));
    if (!coreId.isEmpty()) load << "core-file " + gdbFileArg(c.evidenceFile(coreId));
    if (!endpoint.isEmpty()) load << "target remote " + endpoint;
    const QStringList env = kNoSymbolServers + QStringList{"LC_ALL=" + toolLocale(), "TZ=UTC"};

    QJsonObject out{{"derived", id}, {"dir", dir}};
    if (!local.isEmpty()) out["local_targets"] = QJsonArray::fromStringList(local);
    if (!batch) {
        QStringList argv{gdb};
        argv << kGdbGuards;
        argv << QStringList{"-ex", "set pagination off", "-ex", "set logging file " + dir + "/gdb.log", "-ex", "set logging overwrite off",
                            "-ex", "set logging enabled on", "-ex", "set history filename " + dir + "/gdb-history.txt", "-ex", "set history save on",
                            "-ex", "set trace-commands on"};
        for (const QString &cmd : std::as_const(load) + extra) argv << "-ex" << cmd;
        int pane = -1;
        try {
            pane = openPane(ctx, argv, dir, "right", env);
        } catch (const std::exception &e) {
            // no window reachable and no mode asked for: the commands run in a batch instead
            if (batchAsked || !QString::fromUtf8(e.what()).contains("not running")) {
                closeAfterError(c, dir, false, QString::fromUtf8(e.what()), ctx.actor);   // nothing ran in it
                throw;
            }
            batch = true;
        }
        if (!batch) {
            const QString command = recordedCommand(argv, env);
            QJsonObject session{{"tool", "gdb"}, {"tool_version", toolVersion("gdb")}, {"target", target}, {"command", command}, {"mode", "pane"},
                                {"pane", pane}, {"started_by", ctx.actor}};
            if (!local.isEmpty()) session["local_targets"] = QJsonArray::fromStringList(local);
            writeJsonFile(dir + "/session.json", session);
            c.setState("native.gdb", QJsonObject{{"derived", id}, {"pane", pane}, {"target", target}});
            out["mode"] = "pane";
            out["pane"] = pane;
            out["log"] = dir + "/gdb.log";
            out["history"] = dir + "/gdb-history.txt";
            out["command"] = command;
            out["finish"] = "quit gdb when done (its log and command history are in " + dir + "), then: nebula fx derived.seal id=" + id +
                            " summary='what the session showed'. Commands typed into the pane yourself are not checked: keep to inspection.";
            if (endpoint.isEmpty() && coreId.isEmpty())
                out["note"] = "gdb has only loaded the binary. Do not `run` untrusted code on this machine: run it in an emulator or VM and attach "
                              "through its gdbserver or QEMU gdbstub (target=remote:HOST:PORT or qemu:PORT).";
            return out;
        }
    }

    // batch: gdb -batch runs the commands in order and exits; its transcript is the artifact, sealed when it ends
    QStringList args = kGdbGuards;
    args << "-batch" << "-ex" << "set trace-commands on";
    for (const QString &cmd : std::as_const(load) + extra) args << "-ex" << cmd;
    RunOptions o;
    o.timeoutMs = timeoutS * 1000;
    o.cwd = dir;   // dump and gcore write here
    o.env = kNoSymbolServers;   // stdin is closed: gdb -batch reads nothing but the commands given
    RunResult r;
    try {
        r = runTool(ctx, "gdb", args, o, dir);
    } catch (const std::exception &e) {
        closeAfterError(c, dir, true, "gdb batch stopped: " + QString::fromUtf8(e.what()), ctx.actor);
        throw;
    }
    const QString command = recordedCommand(QStringList{gdb} + args, kNoSymbolServers);
    QJsonObject session{{"tool", "gdb"}, {"tool_version", toolVersion("gdb")}, {"target", target}, {"command", command}, {"mode", "batch"},
                        {"exit", r.exitCode}, {"timed_out", r.timedOut}, {"started_by", ctx.actor}};
    if (!local.isEmpty()) session["local_targets"] = QJsonArray::fromStringList(local);
    // the last lines gdb printed, for the caller; the whole transcript (in clear, as gdb showed it) stays in the artifact
    QString shown = QString::fromUtf8(r.out);
    if (shown.size() > 6000) shown = "…" + shown.right(6000);
    out["mode"] = "batch";
    out["command"] = command;
    out["exit"] = r.exitCode;
    out["timed_out"] = r.timedOut;
    out["output"] = Patterns::redactText(shown);
    QStringList transcript;
    for (const QString &f : {QStringLiteral("gdb.stdout.txt"), QStringLiteral("gdb.stderr.txt")})
        if (QFileInfo::exists(dir + "/" + f)) transcript << f;
    out["transcript"] = QJsonArray::fromStringList(transcript);
    if (!r.started || r.timedOut || !r.error.isEmpty()) {
        const QString why = r.timedOut ? QString("gdb did not finish within %1 s and was stopped (a continue that never stopped, say)").arg(timeoutS)
                                       : "gdb did not run to its end: " + errOf(r, 500);
        try {
            writeJsonFile(dir + "/session.json", session);
            c.failDerived(dir, why, {{"mode", "batch"}, {"exit", r.exitCode}, {"timed_out", r.timedOut}}, ctx.actor);
        } catch (const std::exception &) {
            closeAfterError(c, dir, true, why, ctx.actor);
        }
        throw Error(why + ". The transcript so far is kept in the failed artifact " + id + " (gdb.stdout.txt)");
    }
    writeJsonFile(dir + "/session.json", session);
    const QString summary = QString("gdb batch on %1: %2 command(s), exit %3%4")
                                .arg(target)
                                .arg(extra.size())
                                .arg(r.exitCode)
                                .arg(r.exitCode ? " (the last command failed; see gdb.stdout.txt)" : "");
    c.sealDerived(dir, {{"summary", summary}, {"mode", "batch"}, {"exit", r.exitCode}}, ctx.actor);
    out["sealed"] = true;
    if (!ctx.api && !batchAsked) out["note"] = "no nebula window: the commands ran in a batch (gdb -batch) and the session is sealed";
    return out;
}

QJsonValue lldbSession(const QJsonObject &p, Ctx &ctx) {
    Case &c = ctx.kase();
    const QString serial = reqStr(p, "serial"), pkg = reqStr(p, "package");
    c.requireDevice(serial);
    c.requirePackage(pkg);
    static const QRegularExpression pkgRe("^[A-Za-z][A-Za-z0-9_]*(\\.[A-Za-z][A-Za-z0-9_]*)+$"), serialRe("^[A-Za-z0-9._:-]+$");
    if (!pkgRe.match(pkg).hasMatch()) throw Error("not an Android package name: " + printable(pkg));
    if (!serialRe.match(serial).hasMatch()) throw Error("not a device serial: " + printable(serial));
    const int port = p.contains("port") ? p["port"].toVariant().toInt() : 5039;   // a number, or a string from the command line
    if (port < 1024 || port > 65535) throw Error("port must be between 1024 and 65535");
    if (!ctx.api) throw Error("native.lldb opens lldb and lldb-server in panes, which needs the nebula window, and nebula is not running");
    const QString adb = requireTool("adb"), lldb = requireTool("lldb");
    const auto adbRun = [&](const QStringList &args, int timeoutMs) {
        RunOptions o;
        o.timeoutMs = timeoutMs;
        return runTool(ctx, "adb", QStringList{"-s", serial} + args, o);
    };

    QString abi = p["abi"].toString().trimmed();
    if (abi.isEmpty()) {
        const RunResult r = adbRun({"shell", "getprop", "ro.product.cpu.abi"}, 30000);
        abi = QString::fromUtf8(r.out).trimmed();
        if (!r.ok() || abi.isEmpty()) throw Error("cannot read the ABI of " + serial + " (is it connected? adb devices): " + errOf(r, 500));
    }
    QString why;
    const QString server = findLldbServer(abi, &why);
    if (server.isEmpty()) throw Error(why);

    // run-as is how Android Studio reaches an app's process and files, and it works only for debuggable apps. That is
    // the line: a release build is not debugged here.
    {
        const RunResult r = adbRun({"shell", "run-as", pkg, "id"}, 30000);
        const QString text = Patterns::redactText(QString::fromUtf8(r.out + r.err).trimmed());
        if (!text.contains("uid=")) {
            if (text.contains("not debuggable"))
                throw Refused("refused: " + pkg + " is not debuggable on " + serial + " (run-as refuses it). Native debugging with lldb-server needs a debuggable build "
                              "of the app (android:debuggable=\"true\", such as a debug build from its developers); nebula does not work around this. "
                              "Static analysis still applies: native.triage, native.rizin, native.ghidra on the app's libraries.");
            if (text.contains("unknown package") || text.contains("is unknown")) throw Error(pkg + " is not installed on " + serial);
            throw Error("run-as " + pkg + " failed on " + serial + ": " + text.left(500));
        }
    }
    const RunResult pidr = adbRun({"shell", "pidof", pkg}, 30000);
    const QString pid = QString::fromUtf8(pidr.out).trimmed().section(' ', 0, 0);

    const QString appDir = "/data/data/" + pkg + "/lldb/bin";
    const QString remoteTmp = "/data/local/tmp/lldb-server";
    const QString portText = QString::number(port);
    const QJsonObject serverRec{{"path", server}, {"sha256", hashFile(server)["sha256"]}};
    const QString dir = c.beginDerived("lldb-session", {{"inputs", QJsonArray()}, {"tool", "lldb"}, {"tool_version", toolVersion("lldb")}, {"device", serial},
                                                        {"package", pkg}, {"abi", abi}, {"lldb_server", serverRec}});
    const QString id = derivedIdOf(dir);
    QStringList changes;
    QJsonObject panes;
    QJsonObject session{{"device", serial}, {"package", pkg}, {"abi", abi}, {"port", port}, {"pid", pid}, {"lldb_server", serverRec},
                        {"started_by", ctx.actor}};
    const auto writeSession = [&] {
        session["device_changes"] = QJsonArray::fromStringList(changes);
        session["panes"] = panes;
        writeJsonFile(dir + "/session.json", session);
    };
    // what native.lldb_stop undoes
    const auto remember = [&] {
        c.setState("native.lldb", QJsonObject{{"derived", id}, {"serial", serial}, {"package", pkg}, {"port", port}, {"panes", panes},
                                              {"device_changes", QJsonArray::fromStringList(changes)}});
    };
    const QStringList lldbEnv = QStringList{"ANDROID_SERIAL=" + serial} + kNoSymbolServers;
    QStringList serverArgv, lldbArgv;
    bool ready = false;
    try {
        RunResult r = adbRun({"push", server, remoteTmp}, 180000);
        if (!r.ok()) throw Error("adb push of lldb-server failed: " + errOf(r, 500));
        changes << "pushed lldb-server to " + remoteTmp;
        // through cat and run-as, as Android Studio does: the app's own user writes the copy into its data directory
        r = adbRun({"shell", "cat " + remoteTmp + " | run-as " + pkg + " sh -c 'mkdir -p " + appDir + " && cat > " + appDir + "/lldb-server && chmod 700 " +
                                 appDir + "/lldb-server'"},
                   60000);
        if (!r.ok()) throw Error("cannot copy lldb-server into the data directory of " + pkg + ": " + errOf(r, 500));
        changes << "copied lldb-server to " + appDir + "/lldb-server (the app's data directory)";
        r = adbRun({"forward", "tcp:" + portText, "tcp:" + portText}, 30000);
        if (!r.ok()) throw Error("adb forward failed: " + errOf(r, 500));
        changes << "adb forward tcp:" + portText + " tcp:" + portText + " (on this machine)";

        // lldb-server listens on the device's loopback only: lldb reaches it through adb, nothing else on the network can
        serverArgv = QStringList{adb, "-s", serial, "shell", "run-as", pkg, appDir + "/lldb-server", "platform", "--server", "--listen", "127.0.0.1:" + portText};
        panes["server"] = openPane(ctx, serverArgv, dir, "down");
        // every device command goes through runTool, so the custody log holds each one, these polls included
        for (int i = 0; i < 10 && !ready; ++i) {
            const RunResult w = adbRun({"shell", "run-as", pkg, "pidof", "lldb-server"}, 10000);
            ready = w.ok() && !QString::fromUtf8(w.out).trimmed().isEmpty();
            if (!ready) QThread::msleep(500);
        }
        // remote-android reads the device serial from the host part of the URL and connects through adb
        const QString hostPart = serial.contains(':') ? "[" + serial + "]" : serial;
        // no .lldbinit of this machine, and no Python a loaded library carries (load-script-from-symbol-file)
        lldbArgv = QStringList{lldb, "--no-lldbinit",
                               "-O", "settings set target.load-script-from-symbol-file false",
                               "-O", "settings set interpreter.save-session-on-quit true",
                               "-O", "settings set interpreter.save-session-directory " + dir,
                               "-o", "platform select remote-android",
                               "-o", "platform connect connect://" + hostPart + ":" + portText,
                               "-o", "process attach -n " + pkg};
        panes["lldb"] = openPane(ctx, lldbArgv, dir, "right", lldbEnv);
    } catch (const Error &e) {
        // a tool ran against the device: the artifact is kept as failed, and what stayed on the device is remembered
        // for native.lldb_stop
        session["outcome"] = "failed: " + Patterns::redactText(e.message());
        try {
            writeSession();
            if (!changes.isEmpty()) remember();
        } catch (const Error &) {
            // the failure itself is what the caller needs to see
        }
        closeAfterError(c, dir, true, "lldb session not started: " + e.message(), ctx.actor);
        if (changes.isEmpty()) throw;
        throw Error(e.message() + ". The device was changed (" + changes.join("; ") + "): native.lldb_stop removes it.");
    }
    session["commands"] = QJsonObject{{"server", recordedCommand(serverArgv)}, {"lldb", recordedCommand(lldbArgv, lldbEnv)}};
    session["server_ready"] = ready;
    writeSession();
    remember();
    c.log(ctx.actor, "native.lldb.device_changes", {{"device", serial}, {"package", pkg}, {"changes", QJsonArray::fromStringList(changes)}, {"derived", id}});

    QJsonObject out{{"derived", id}, {"dir", dir}, {"device", serial}, {"package", pkg}, {"abi", abi}, {"port", port}, {"panes", panes},
                    {"lldb_server", serverRec}, {"server_ready", ready}, {"device_changes", QJsonArray::fromStringList(changes)},
                    {"finish", "quit lldb when done (it saves the session transcript into " + dir + "), then run native.lldb_stop to stop lldb-server "
                               "and remove what was placed on the device, then nebula fx derived.seal id=" + id + " summary='...'"}};
    if (pid.isEmpty()) out["note"] = pkg + " is not running: start it on the device, then type `process attach -n " + pkg + "` in the lldb pane";
    else out["pid"] = pid;
    if (!ready) out["warning"] = "lldb-server did not show up within 5 s; if lldb cannot connect, watch its pane and retry `platform connect` in lldb";
    return out;
}

QJsonValue lldbStop(const QJsonObject &, Ctx &ctx) {
    Case &c = ctx.kase();
    const QJsonObject s = c.state()["native.lldb"].toObject();
    if (s.isEmpty()) throw Error("no lldb session to stop in this case (native.lldb starts one)");
    const QString serial = s["serial"].toString(), pkg = s["package"].toString(), port = QString::number(s["port"].toInt());
    // the state file is the case's, but it is read back as untrusted: the device and the app are checked again
    c.requireDevice(serial);
    c.requirePackage(pkg);
    static const QRegularExpression pkgRe("^[A-Za-z][A-Za-z0-9_]*(\\.[A-Za-z][A-Za-z0-9_]*)+$"), serialRe("^[A-Za-z0-9._:-]+$");
    // adb shell hands its words to the device's shell: a package that a wildcard of the scope covers is still checked
    if (!pkgRe.match(pkg).hasMatch() || !serialRe.match(serial).hasMatch())
        throw Error("the lldb session in the case's state names no valid package and device: " + printable(pkg) + " on " + printable(serial));
    requireTool("adb");
    QJsonArray done, failed;
    const auto step = [&](const QString &what, const QStringList &args) {
        RunOptions o;
        o.timeoutMs = 30000;
        const RunResult r = runTool(ctx, "adb", QStringList{"-s", serial} + args, o);
        if (r.ok()) done << what;
        else failed << what + ": " + errOf(r, 200);
    };
    step("stopped lldb-server", {"shell", "run-as", pkg, "pkill", "lldb-server"});
    step("removed the adb forward tcp:" + port, {"forward", "--remove", "tcp:" + port});
    step("removed lldb-server from the app's data directory", {"shell", "run-as", pkg, "rm", "-rf", "/data/data/" + pkg + "/lldb"});
    step("removed /data/local/tmp/lldb-server", {"shell", "rm", "-f", "/data/local/tmp/lldb-server"});
    const QString id = s["derived"].toString();
    QString dir;
    try {
        dir = c.derivedDir(id);
        if (c.derivedItem(id)["status"].toString() == "open")
            writeJsonFile(dir + "/cleanup.json", {{"by", ctx.actor}, {"done", done}, {"failed", failed}});
    } catch (const Error &) {
    }
    c.setState("native.lldb", QJsonValue());
    QJsonObject out{{"device", serial}, {"package", pkg}, {"done", done}, {"failed", failed}, {"derived", id}};
    if (!dir.isEmpty() && c.derivedItem(id)["status"].toString() == "open") out["finish"] = "nebula fx derived.seal id=" + id + " summary='...'";
    return out;
}

QJsonValue rizinSession(const QJsonObject &p, Ctx &ctx) {
    Case &c = ctx.kase();
    const QString rizin = requireTool("rizin");
    const QString id = evidenceId(ctx, reqStr(p, "evidence"), "binary opened in rizin");
    const QString file = c.evidenceFile(id);
    const QString dir = c.beginDerived("rizin-session", {{"inputs", QJsonArray{id}}, {"tool", "rizin"}, {"tool_version", toolVersion("rizin")}});
    // without -w rizin opens the file read-only, and the original is read-only on disk as well
    QStringList argv{rizin};
    if (p["analyze"].toBool()) argv << "-A";
    argv << file;
    const QString id2 = derivedIdOf(dir);
    int pane = -1;
    try {
        writeFile(dir + "/README.md", QString("# rizin session on %1\n\nThe original (`%2`) is open read-only. Keep what you find here:\n\n"
                                              "- save the project: `Ps %3/project.rzdb` (reopen it with `rizin -p %3/project.rzdb`)\n"
                                              "- write notes next to it (notes.md), and export listings with `pdf @ sym.fn > %3/fn.txt`\n\n"
                                              "Seal it when done: `nebula fx derived.seal id=%4 summary='...'`\n")
                                          .arg(id, file, dir, id2)
                                          .toUtf8());
        pane = openPane(ctx, argv, dir, "right");
    } catch (const std::exception &e) {
        closeAfterError(c, dir, false, QString::fromUtf8(e.what()), ctx.actor);   // nothing ran in it
        throw;
    }
    const QString command = recordedCommand(argv);
    writeJsonFile(dir + "/session.json", {{"tool", "rizin"}, {"tool_version", toolVersion("rizin")}, {"evidence", id}, {"command", command}, {"pane", pane},
                                          {"started_by", ctx.actor}});
    return QJsonObject{{"pane", pane}, {"derived", id2}, {"dir", dir}, {"evidence", id}, {"command", command},
                       {"project", "save it with: Ps " + dir + "/project.rzdb"},
                       {"finish", "quit rizin when done, then: nebula fx derived.seal id=" + id2 + " summary='...'"}};
}

QJsonValue ghidraImport(const QJsonObject &p, Ctx &ctx) {
    Case &c = ctx.kase();
    const QString headless = requireTool("ghidra");
    const QString processor = p["processor"].toString().trimmed();
    static const QRegularExpression procRe("^[A-Za-z0-9_]+:[A-Za-z0-9_]+:[0-9]+:[A-Za-z0-9_.-]+$");
    if (!processor.isEmpty() && !procRe.match(processor).hasMatch()) throw Error("not a Ghidra language id (such as ARM:LE:32:v8): " + printable(processor));
    const QString id = evidenceId(ctx, reqStr(p, "evidence"), "binary imported into Ghidra");
    const QString file = c.evidenceFile(id);
    const QString dir = c.beginDerived("ghidra", {{"inputs", QJsonArray{id}}, {"tool", "ghidra"}, {"tool_version", toolVersion("ghidra")}});
    QStringList argv{headless, dir, "project", "-import", file, "-overwrite", "-log", dir + "/analysis.log"};
    if (!processor.isEmpty()) argv << "-processor" << processor;
    const QString id2 = derivedIdOf(dir);
    int pane = -1;
    try {
        // in a pane: auto-analysis of a large library takes minutes to hours
        pane = openPane(ctx, argv, dir, "down");
    } catch (const std::exception &e) {
        closeAfterError(c, dir, false, QString::fromUtf8(e.what()), ctx.actor);   // nothing ran in it
        throw;
    }
    const QString command = recordedCommand(argv);
    writeJsonFile(dir + "/session.json", {{"tool", "ghidra"}, {"evidence", id}, {"command", command}, {"pane", pane}, {"started_by", ctx.actor}});
    return QJsonObject{
        {"pane", pane}, {"derived", id2}, {"dir", dir}, {"evidence", id}, {"project", dir + "/project.gpr"}, {"log", dir + "/analysis.log"}, {"command", command},
        {"open", "when the pane says the analysis is done: ghidraRun, File > Open Project, " + dir + "/project.gpr"},
        {"finish", "seal it when the headless analysis ends: nebula fx derived.seal id=" + id2 +
                       " summary='...'. Ghidra writes into a project it opens, so copy the folder out of the case before working on it in the GUI."}};
}

} // namespace

QList<Method> nativeMethods() {
    QList<Method> m;
    m << Method{"native.triage",
                "Identifies a native binary (Android .so, ELF executable, firmware image) without running it: file(1); for ELF, nebula's own "
                "bounds-checked parser (class, machine, Android ABI, interpreter, segments, sections with entropy, NEEDED/SONAME/RUNPATH, "
                "exports with the JNI entry points decoded to Java names, imports) and a hardening summary (PIE, NX, RELRO, canary, FORTIFY, "
                "stripped, text relocations, CET/BTI); for other files rz-bin -I, a binwalk signature scan and entropy by block. Strings go "
                "through the address and credential patterns (credentials masked, with a keyed fingerprint). Writes triage.json, triage.md "
                "and strings.txt into a derived artifact (kind native-triage) and returns a summary (strings.masked: values masked in "
                "strings.txt; strings.secrets: those the key-format rules name). Reuses the last sealed triage of the same evidence made by "
                "this nebula version with the same tools, after checking its triage.json against the artifact's manifest, unless force=true; "
                "a triage that stops is kept as a failed artifact.",
                schema({{"evidence", str("evidence id (E-0001) or a path (acquired first; a library inside a derived artifact keeps it as its source)")},
                        {"force", boolean("triage again even if it was done before")}},
                       {"evidence"}),
                Method::Write, true, triage};
    m << Method{"native.yara",
                "Scans evidence or a derived artifact (a decoded APK's folder, say) with YARA rules (yara -s -r -w). The rule files are copied "
                "into the artifact with their hashes and yara reads those copies; matches.json, matches.md and yara.stdout.txt list rule, file, "
                "offsets and matched strings, with every string the credential rules flag masked whole (as text, hex or wide: key formats, "
                "password=..., Authorization and Cookie values, URL user info). rules= is a .yar/.yara file or a folder of them, never in a "
                "case's .nebula folder, with no link out of the folder. A derived folder holding a link that leads out of it, or a file name "
                "with a control character, is refused. A scan that does not run to its end (an error, the 30-minute limit, a signal) is kept "
                "as a failed artifact, with the matches printed before it stopped, and the call fails. Returns counts, exit, timed_out, "
                "complete, the rules that hit and a sample.",
                schema({{"rules", str("a .yar or .yara file, or a folder of them (outside any case's .nebula folder)")},
                        {"target", str("evidence id (E-0001), derived id (D-0003, scanned recursively) or a path (acquired first)")}},
                       {"rules", "target"}),
                Method::Write, true, yaraScan};
    m << Method{"native.gdb",
                "Runs gdb on the case's binaries, core files or a remote target, into a derived artifact (kind gdb-session). In a pane when "
                "the nebula window is there (output logged, history saved; seal it with derived.seal when done), or as a batch (gdb -batch with "
                "the commands, its transcript kept and the artifact sealed) when there is no window or batch=true. target: qemu:PORT (QEMU's "
                "gdbstub), remote:HOST:PORT (a gdbserver), core:E-xxxx with file:E-yyyy (a core file and its executable), or file:E-xxxx (load "
                "a binary to read it). Every target besides files needs a current authorization, this machine's ports too (one can be a forward "
                "to a device), and another host must be in scope; what listens on a local port is recorded. gdb starts with -nx, auto-load off "
                "(no script in a binary runs) and auto-connect-native-target off (nothing runs or attaches on this machine), and shows no host "
                "source files. commands are gdb commands from an allowlist: inspection and stepping (info, x, print, bt, break, watch, continue, "
                "step, finish, disassemble, set var, set architecture, ...), target remote (checked like target=), symbol-file and the like on "
                "case files (E-xxxx or a path in the case), dump/gcore into a plain file name in the artifact; run, start and attach only after "
                "a remote target. Everything else (shell, make, python, source, $_shell, jit-reader-load, auto-load settings, set logging, "
                "monitor, ...) and credentials are refused. Symbol servers (debuginfod) are not asked.",
                schema({{"target", str("qemu:PORT | remote:HOST:PORT | core:E-xxxx file:E-yyyy | file:E-xxxx (combine with a space or a comma)")},
                        {"arch", str("gdb architecture, e.g. aarch64, arm, i386:x86-64")},
                        {"commands", arr("gdb commands, run after loading and connecting (one per entry)")},
                        {"batch", boolean("run the commands with gdb -batch and seal the transcript (default: only when there is no nebula window)")},
                        {"timeout", num("batch: seconds before gdb is stopped (default 300, at most 3600)")}},
                       {"target"}),
                Method::Write, true, gdbSession};
    m << Method{"native.lldb",
                "Debugs the native code of a debuggable Android app the way Android Studio does: finds the NDK's lldb-server for the device's "
                "ABI, pushes it to the device, copies it into the app's data directory with run-as, starts it there (listening on the device's "
                "loopback) in a pane, forwards the port with adb, and opens lldb in another pane (platform select remote-android, platform "
                "connect, process attach). The device and the package must be in scope. An app that is not debuggable is refused, with no "
                "workaround. Every change to the device is recorded; native.lldb_stop undoes them. A setup that fails is kept as a failed "
                "artifact.",
                schema({{"serial", str("device serial (adb devices); emulators are in scope while lab_devices is on")},
                        {"package", str("the app's package name")},
                        {"abi", str("arm64-v8a, armeabi-v7a, x86 or x86_64 (default: the device's)")},
                        {"port", num("port for lldb-server (default 5039)")}},
                       {"serial", "package"}),
                Method::Active, true, lldbSession};
    m << Method{"native.lldb_stop",
                "Ends what native.lldb set up on the device: stops lldb-server, removes the adb forward, and deletes the lldb-server copies "
                "from the app's data directory and /data/local/tmp. Quit lldb first so its transcript is saved; then seal the session.",
                schema({}), Method::Active, true, lldbStop};
    m << Method{"native.rizin",
                "Opens a binary in rizin in a pane, read-only on the original (never -w), with a derived artifact (kind rizin-session) as its "
                "working directory for projects and notes. analyze=true runs the initial analysis (-A).",
                schema({{"evidence", str("evidence id or path")}, {"analyze", boolean("run rizin's analysis on open (-A)")}}, {"evidence"}),
                Method::Write, true, rizinSession};
    m << Method{"native.ghidra",
                "Imports a binary into a Ghidra project inside a derived artifact (kind ghidra) and runs the headless auto-analysis in a pane "
                "(analyzeHeadless DIR project -import FILE -overwrite -log DIR/analysis.log). Returns the project to open in Ghidra; seal it "
                "when the analysis ends.",
                schema({{"evidence", str("evidence id or path")}, {"processor", str("Ghidra language id when auto-detection fails, e.g. ARM:LE:32:v8")}},
                       {"evidence"}),
                Method::Write, true, ghidraImport};
    return m;
}

} // namespace Fx
