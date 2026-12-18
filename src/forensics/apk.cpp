#include "apk.h"
#include "case.h"
#include "patterns.h"
#include "runner.h"
#include <QDate>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>
#include <QStorageInfo>
#include <QTime>
#include <QUrl>
#include <QXmlStreamReader>
#include <algorithm>
#include <array>
#include <cstring>
#include <utility>

namespace Fx::Apk {

// --- ZIP --------------------------------------------------------------------------------------------------------

namespace {

quint16 le16(const char *p) {
    const auto *u = reinterpret_cast<const uchar *>(p);
    return quint16(u[0] | (u[1] << 8));
}
quint32 le32(const char *p) {
    const auto *u = reinterpret_cast<const uchar *>(p);
    return quint32(u[0]) | (quint32(u[1]) << 8) | (quint32(u[2]) << 16) | (quint32(u[3]) << 24);
}
quint64 le64(const char *p) { return quint64(le32(p)) | (quint64(le32(p + 4)) << 32); }

QString hex32(quint32 v) { return QString("%1").arg(v, 8, 16, QChar('0')); }

constexpr quint32 kLocalSig = 0x04034b50, kCentralSig = 0x02014b50, kEndSig = 0x06054b50;
constexpr quint32 kZip64EndSig = 0x06064b50, kZip64LocatorSig = 0x07064b50;
constexpr quint64 kMaxCentralDirectory = 256ull << 20;
constexpr int kMaxEntries = 500000;
constexpr qint64 kMaxEntryBytes = 512ll << 20;   // whole entries are held in memory

// Exactly n bytes at offset, or an Error: nothing is read past the end of the file, whatever the archive claims
QByteArray readAt(QFile &f, quint64 offset, quint64 n, const QString &what) {
    const quint64 size = quint64(f.size());
    if (offset > size || n > size - offset) throw Error(what + " lies beyond the end of the file");
    if (!f.seek(qint64(offset))) throw Error("cannot seek in " + f.fileName() + ": " + f.errorString());
    const QByteArray b = f.read(qint64(n));
    if (quint64(b.size()) != n) throw Error("cannot read " + what + " from " + f.fileName() + ": " + f.errorString());
    return b;
}

// RFC 1951 inflate after Mark Adler's puff.c: small and careful rather than fast. Every table index and back
// reference is checked, so corrupt or hostile input ends in an Error, never outside the buffers.
class Inflater {
public:
    enum Result { Done, Full, NeedInput };

    Inflater(const QByteArray &in, qint64 maxOut, QByteArray &out)
        : m_in(reinterpret_cast<const uchar *>(in.constData())), m_len(in.size()), m_max(maxOut), m_out(out) {}

    Result run() {
        try {
            int last = 0;
            do {
                last = bits(1);
                switch (bits(2)) {
                case 0: stored(); break;
                case 1: fixed(); break;
                case 2: dynamic(); break;
                default: throw Error("corrupt deflate data: invalid block type");
                }
            } while (!last);
            return Done;
        } catch (const NeedInputSignal &) {
            return NeedInput;
        } catch (const FullSignal &) {
            return Full;
        }
    }

private:
    struct NeedInputSignal {};
    struct FullSignal {};
    static constexpr int kMaxBits = 15;
    struct Huffman {
        short count[kMaxBits + 1];
        short symbol[288];
    };

    int bits(int need) {
        quint32 val = m_bitbuf;
        while (m_bitcnt < need) {
            if (m_pos >= m_len) throw NeedInputSignal{};
            val |= quint32(m_in[m_pos++]) << m_bitcnt;
            m_bitcnt += 8;
        }
        m_bitbuf = val >> need;
        m_bitcnt -= need;
        return int(val & ((1u << need) - 1));
    }

    void put(char c) {
        if (m_out.size() >= m_max) throw FullSignal{};
        m_out.append(c);
    }

    void stored() {
        m_bitbuf = 0;
        m_bitcnt = 0;
        if (m_len - m_pos < 4) throw NeedInputSignal{};
        const unsigned len = m_in[m_pos] | (m_in[m_pos + 1] << 8);
        const unsigned nlen = m_in[m_pos + 2] | (m_in[m_pos + 3] << 8);
        m_pos += 4;
        if (len != (~nlen & 0xffffu)) throw Error("corrupt deflate data: stored block length");
        qint64 left = len;
        while (left > 0) {
            if (m_pos >= m_len) throw NeedInputSignal{};
            if (m_out.size() >= m_max) throw FullSignal{};
            const qint64 n = std::min({left, m_len - m_pos, m_max - qint64(m_out.size())});
            m_out.append(reinterpret_cast<const char *>(m_in + m_pos), n);
            m_pos += n;
            left -= n;
        }
    }

    int decode(const Huffman &h) {
        int code = 0, first = 0, index = 0;
        for (int len = 1; len <= kMaxBits; ++len) {
            code |= bits(1);
            const int count = h.count[len];
            if (code - count < first) return h.symbol[index + (code - first)];
            index += count;
            first += count;
            first <<= 1;
            code <<= 1;
        }
        throw Error("corrupt deflate data: invalid code");
    }

    // 0: complete code; > 0: incomplete; < 0: over-subscribed. Lengths are 0..15 by construction of the callers.
    static int construct(Huffman &h, const short *length, int n) {
        for (int len = 0; len <= kMaxBits; ++len) h.count[len] = 0;
        for (int s = 0; s < n; ++s) ++h.count[length[s]];
        if (h.count[0] == n) return 0;
        int left = 1;
        for (int len = 1; len <= kMaxBits; ++len) {
            left <<= 1;
            left -= h.count[len];
            if (left < 0) return left;
        }
        short offs[kMaxBits + 1];
        offs[1] = 0;
        for (int len = 1; len < kMaxBits; ++len) offs[len + 1] = short(offs[len] + h.count[len]);
        for (int s = 0; s < n; ++s)
            if (length[s] != 0) h.symbol[offs[length[s]]++] = short(s);
        return left;
    }

    void codes(const Huffman &lencode, const Huffman &distcode) {
        static const short lens[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
        static const short lext[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
        static const short dists[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073,
                                        4097, 6145, 8193, 12289, 16385, 24577};
        static const short dext[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
        for (;;) {
            int symbol = decode(lencode);
            if (symbol < 256) {
                put(char(symbol));
                continue;
            }
            if (symbol == 256) return;
            symbol -= 257;
            if (symbol >= 29) throw Error("corrupt deflate data: invalid length code");
            const int len = lens[symbol] + bits(lext[symbol]);
            const int dsym = decode(distcode);
            if (dsym >= 30) throw Error("corrupt deflate data: invalid distance code");
            const qint64 dist = dists[dsym] + bits(dext[dsym]);
            if (dist > m_out.size()) throw Error("corrupt deflate data: distance too far back");
            for (int i = 0; i < len; ++i) put(m_out.at(m_out.size() - dist));
        }
    }

    void fixed() {
        static const std::pair<Huffman, Huffman> tables = [] {
            std::pair<Huffman, Huffman> t{};
            short lengths[288];
            int s = 0;
            for (; s < 144; ++s) lengths[s] = 8;
            for (; s < 256; ++s) lengths[s] = 9;
            for (; s < 280; ++s) lengths[s] = 7;
            for (; s < 288; ++s) lengths[s] = 8;
            construct(t.first, lengths, 288);
            for (s = 0; s < 30; ++s) lengths[s] = 5;
            construct(t.second, lengths, 30);
            return t;
        }();
        codes(tables.first, tables.second);
    }

    void dynamic() {
        static const short order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
        short lengths[286 + 30] = {};
        const int nlen = bits(5) + 257, ndist = bits(5) + 1, ncode = bits(4) + 4;
        if (nlen > 286 || ndist > 30) throw Error("corrupt deflate data: bad code counts");
        int index = 0;
        for (; index < ncode; ++index) lengths[order[index]] = short(bits(3));
        for (; index < 19; ++index) lengths[order[index]] = 0;
        Huffman lencode{}, distcode{};
        if (construct(lencode, lengths, 19) != 0) throw Error("corrupt deflate data: incomplete code-length code");
        index = 0;
        while (index < nlen + ndist) {
            int symbol = decode(lencode);
            if (symbol < 16) {
                lengths[index++] = short(symbol);
                continue;
            }
            short len = 0;
            if (symbol == 16) {
                if (index == 0) throw Error("corrupt deflate data: repeat with no previous length");
                len = lengths[index - 1];
                symbol = 3 + bits(2);
            } else if (symbol == 17) {
                symbol = 3 + bits(3);
            } else {
                symbol = 11 + bits(7);
            }
            if (index + symbol > nlen + ndist) throw Error("corrupt deflate data: too many lengths");
            while (symbol--) lengths[index++] = len;
        }
        if (lengths[256] == 0) throw Error("corrupt deflate data: no end-of-block code");
        int err = construct(lencode, lengths, nlen);
        if (err && (err < 0 || nlen != lencode.count[0] + lencode.count[1])) throw Error("corrupt deflate data: bad literal/length code");
        err = construct(distcode, lengths + nlen, ndist);
        if (err && (err < 0 || ndist != distcode.count[0] + distcode.count[1])) throw Error("corrupt deflate data: bad distance code");
        codes(lencode, distcode);
    }

    const uchar *m_in;
    qint64 m_len, m_pos = 0, m_max;
    QByteArray &m_out;
    quint32 m_bitbuf = 0;
    int m_bitcnt = 0;
};

} // namespace

quint32 crc32(const QByteArray &data) {
    static const std::array<quint32, 256> table = [] {
        std::array<quint32, 256> t{};
        for (quint32 i = 0; i < 256; ++i) {
            quint32 c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t[i] = c;
        }
        return t;
    }();
    quint32 c = 0xFFFFFFFFu;
    for (const char ch : data) c = table[(c ^ uchar(ch)) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

QByteArray inflateRaw(const QByteArray &deflated, qint64 maxOut, bool *complete) {
    QByteArray out;
    if (complete) *complete = false;
    if (maxOut <= 0) return out;
    out.reserve(qsizetype(std::min<qint64>(maxOut, 64ll << 20)));
    const Inflater::Result r = Inflater(deflated, maxOut, out).run();
    if (r == Inflater::NeedInput) throw Error("corrupt deflate data: the stream ends early");
    if (complete) *complete = r == Inflater::Done;
    return out;
}

QString ZipEntry::modified() const {
    const QDate date(1980 + (dosDate >> 9), (dosDate >> 5) & 0xF, dosDate & 0x1F);
    const QTime time(dosTime >> 11, (dosTime >> 5) & 0x3F, (dosTime & 0x1F) * 2);
    if (!date.isValid() || !time.isValid()) return {};
    return date.toString(Qt::ISODate) + "T" + time.toString("HH:mm:ss");
}

QString signingBlockIdName(quint32 id) {
    switch (id) {
    case 0x7109871a: return "v2";
    case 0xf05368c0: return "v3";
    case 0x1b93ad61: return "v3.1";
    case 0x42726577: return "padding";
    case 0x2b09189e: return "source stamp v1";
    case 0x6dff800d: return "source stamp v2";
    case 0x504b4453: return "dependency info";
    case 0x71777777: return "channel info";
    case 0x2146444e: return "Google Play frosting";
    default: return "0x" + hex32(id);
    }
}

ZipDirectory readZipDirectory(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) throw Error("cannot read " + path + ": " + f.errorString());
    ZipDirectory d;
    d.fileSize = quint64(f.size());
    if (d.fileSize < 22) throw Error(QString("not a ZIP archive: %1 bytes is too small for an end record").arg(d.fileSize));

    // the end record: 22 bytes plus a comment of up to 64 KiB, at the very end unless something was appended
    const quint64 tailLen = std::min<quint64>(d.fileSize, 22 + 0xFFFF);
    const quint64 tailStart = d.fileSize - tailLen;
    const QByteArray tail = readAt(f, tailStart, tailLen, "the end of the archive");
    qint64 eocd = -1, loose = -1;
    for (qint64 i = qint64(tailLen) - 22; i >= 0; --i) {
        if (le32(tail.constData() + i) != kEndSig) continue;
        const quint64 commentLen = le16(tail.constData() + i + 20);
        if (quint64(i) + 22 + commentLen == tailLen) {
            eocd = i;
            break;
        }
        if (loose < 0 && quint64(i) + 22 + commentLen <= tailLen) loose = i;
    }
    if (eocd < 0 && loose >= 0) {
        eocd = loose;
        d.warnings << QString("%1 bytes follow the end record (data appended to the archive)")
                          .arg(tailLen - quint64(loose) - 22 - le16(tail.constData() + loose + 20));
    }
    if (eocd < 0) throw Error("not a ZIP archive: no end of central directory record");
    const char *e = tail.constData() + eocd;
    const quint64 eocdOffset = tailStart + quint64(eocd);
    const quint16 disk = le16(e + 4), cdDisk = le16(e + 6);
    quint64 total = le16(e + 10), cdSize = le32(e + 12), cdOffset = le32(e + 16);
    d.comment = QString::fromUtf8(tail.mid(eocd + 22, le16(e + 20)));
    quint64 cdLimit = eocdOffset;   // where the central directory has to end

    if (total == 0xFFFF || cdSize == 0xFFFFFFFFull || cdOffset == 0xFFFFFFFFull) {
        if (eocdOffset >= 20) {
            const QByteArray loc = readAt(f, eocdOffset - 20, 20, "the ZIP64 locator");
            if (le32(loc.constData()) == kZip64LocatorSig) {
                const quint64 z64 = le64(loc.constData() + 8);
                if (z64 > eocdOffset - 20 || eocdOffset - 20 - z64 < 56) throw Error("the ZIP64 end record offset points outside the archive");
                const QByteArray rec = readAt(f, z64, 56, "the ZIP64 end record");
                if (le32(rec.constData()) != kZip64EndSig) throw Error("no ZIP64 end record where its locator points");
                total = le64(rec.constData() + 32);
                cdSize = le64(rec.constData() + 40);
                cdOffset = le64(rec.constData() + 48);
                cdLimit = z64;
                d.zip64 = true;
            }
        }
    }
    if (!d.zip64 && (disk != 0 || cdDisk != 0)) throw Error("multi-disk (spanned) archives are not supported");
    if (cdSize > kMaxCentralDirectory) throw Error(QString("the central directory claims %1 bytes (more than 256 MiB)").arg(cdSize));
    if (cdOffset > cdLimit || cdSize > cdLimit - cdOffset)
        throw Error(QString("the central directory (offset %1, size %2) runs past its end record at %3").arg(cdOffset).arg(cdSize).arg(cdLimit));

    quint64 cdStart = cdOffset;
    if (cdSize > 0 && cdOffset + cdSize < cdLimit) {
        const bool atOffset = le32(readAt(f, cdOffset, 4, "the central directory").constData()) == kCentralSig;
        const quint64 actual = cdLimit - cdSize;
        if (!atOffset && le32(readAt(f, actual, 4, "the central directory").constData()) == kCentralSig) {
            // data in front of the archive (a self-extractor stub, a prepended header) shifts every offset by its size
            d.prefix = actual - cdOffset;
            cdStart = actual;
            d.warnings << QString("%1 bytes precede the archive; offsets were shifted by that much").arg(d.prefix);
        } else if (atOffset) {
            d.warnings << QString("%1 bytes lie between the central directory and its end record").arg(cdLimit - cdOffset - cdSize);
        } else {
            throw Error(QString("no central directory at offset %1").arg(cdOffset));
        }
    }
    d.cdOffset = cdStart;
    d.cdSize = cdSize;

    const QByteArray cd = readAt(f, cdStart, cdSize, "the central directory");
    quint64 pos = 0;
    while (pos < cdSize) {
        const int n0 = int(d.entries.size()) + 1;
        if (cdSize - pos < 46) throw Error(QString("the central directory is truncated in entry %1").arg(n0));
        const char *c = cd.constData() + pos;
        if (le32(c) != kCentralSig) throw Error(QString("bad central directory record %1 at byte %2 of the directory").arg(n0).arg(pos));
        const quint64 n = le16(c + 28), m = le16(c + 30), k = le16(c + 32);
        if (46 + n + m + k > cdSize - pos) throw Error(QString("central directory entry %1 runs past the directory").arg(n0));
        if (d.entries.size() >= kMaxEntries) throw Error(QString("more than %1 entries").arg(kMaxEntries));
        ZipEntry z;
        z.index = n0 - 1;
        z.flags = le16(c + 8);
        z.method = le16(c + 10);
        z.dosTime = le16(c + 12);
        z.dosDate = le16(c + 14);
        z.crc32 = le32(c + 16);
        z.compressedSize = le32(c + 20);
        z.size = le32(c + 24);
        z.localOffset = le32(c + 42);
        z.name = QString::fromUtf8(c + 46, qsizetype(n));
        // ZIP64 extra field: the 64-bit values of the fields that hold 0xFFFFFFFF, in this order
        const char *x = c + 46 + n;
        quint64 q = 0;
        while (q + 4 <= m) {
            const quint64 id = le16(x + q), len = le16(x + q + 2);
            if (q + 4 + len > m) {
                d.warnings << z.name + ": malformed extra field";
                break;
            }
            if (id == 0x0001) {
                quint64 r = 0;
                for (quint64 *field : {&z.size, &z.compressedSize, &z.localOffset}) {
                    if (*field != 0xFFFFFFFFull) continue;
                    if (r + 8 > len) break;
                    *field = le64(x + q + 4 + r);
                    r += 8;
                }
            }
            q += 4 + len;
        }
        d.entries << z;
        pos += 46 + n + m + k;
    }
    if (quint64(d.entries.size()) != total)
        d.warnings << QString("the end record counts %1 entries, the directory holds %2").arg(total).arg(d.entries.size());

    // The APK Signing Block (v2+) sits right before the central directory: size, id-value pairs, size, magic
    quint64 dataEnd = cdStart;
    if (cdStart >= 32) {
        const QByteArray foot = readAt(f, cdStart - 24, 24, "the APK Signing Block footer");
        if (foot.mid(8) == "APK Sig Block 42") {
            const quint64 sz = le64(foot.constData());
            if (sz < 24 || sz > cdStart - 8) {
                d.warnings << "the APK Signing Block declares an impossible size";
            } else {
                const quint64 start = cdStart - sz - 8;
                if (le64(readAt(f, start, 8, "the APK Signing Block").constData()) != sz) {
                    d.warnings << "the two sizes of the APK Signing Block differ";
                } else if (sz - 24 > (64ull << 20)) {
                    d.signingBlock = true;
                    dataEnd = start;
                    d.warnings << "the APK Signing Block is larger than 64 MiB; its pairs were not read";
                } else {
                    d.signingBlock = true;
                    dataEnd = start;
                    const QByteArray pairs = readAt(f, start + 8, sz - 24, "the APK Signing Block pairs");
                    quint64 p = 0;
                    while (p + 12 <= quint64(pairs.size())) {
                        const quint64 len = le64(pairs.constData() + p);
                        if (len < 4 || len > quint64(pairs.size()) - p - 8) {
                            d.warnings << "malformed pair in the APK Signing Block";
                            break;
                        }
                        d.signingBlockIds << le32(pairs.constData() + p + 8);
                        p += 8 + len;
                    }
                }
            }
        }
    }

    // entries have to lie before the signing block and the directory; anything else cannot be read
    for (ZipEntry &z : d.entries) {
        if (z.localOffset >= d.fileSize) {
            z.problem = QString("its local header offset %1 is beyond the end of the file").arg(z.localOffset);
            continue;
        }
        z.localOffset += d.prefix;
        if (z.localOffset > dataEnd || dataEnd - z.localOffset < 30)
            z.problem = QString("its local header offset %1 is outside the entries area").arg(z.localOffset);
        else if (z.compressedSize > dataEnd - z.localOffset - 30)
            z.problem = QString("its compressed size (%1) runs past the entries area").arg(z.compressedSize);
    }

    // Entries that share bytes: an entry starts inside the space another one takes (its local header and data; the
    // name and extra field only add to that, so this never flags a sound archive). A small archive whose entries all
    // reuse one compressed kernel inflates to terabytes (a "zip bomb"), and no packager writes such entries: none of
    // them is read.
    QList<int> order;
    for (int i = 0; i < d.entries.size(); ++i)
        if (d.entries[i].problem.isEmpty()) order << i;
    std::sort(order.begin(), order.end(), [&d](int a, int b) {
        const quint64 x = d.entries[a].localOffset, y = d.entries[b].localOffset;
        return x != y ? x < y : a < b;
    });
    int owner = -1;   // the entry that reaches furthest so far
    quint64 reach = 0;
    for (const int i : std::as_const(order)) {
        ZipEntry &z = d.entries[i];
        if (owner >= 0 && z.localOffset < reach) {
            ZipEntry &o = d.entries[owner];
            const auto shortName = [](const QString &n) { return n.size() > 80 ? n.left(n.at(79).isHighSurrogate() ? 79 : 80) + "…" : n; };
            z.problem = QString("its local header lies inside the space of entry %1 (\"%2\"): overlapping entries share data (a zip bomb, or "
                                "an archive made for tools to read differently); not read")
                            .arg(o.index)
                            .arg(shortName(o.name));
            if (!o.problem.startsWith("its data overlaps"))
                o.problem = QString("its data overlaps entry %1 (\"%2\") and maybe others: overlapping entries share data (a zip bomb, or an "
                                    "archive made for tools to read differently); not read")
                                .arg(z.index)
                                .arg(shortName(z.name));
        }
        const quint64 end = z.localOffset + 30 + z.compressedSize;   // checked above: within the entries area
        if (owner < 0 || end > reach) {
            owner = i;
            reach = end;
        }
    }
    return d;
}

QByteArray readZipEntry(const QString &path, const ZipEntry &e, qint64 maxBytes) {
    if (!e.problem.isEmpty()) throw Error(e.name + ": " + e.problem);
    if (e.method != 0 && e.method != 8)
        throw Error(QString("%1: compression method %2 is not supported (stored and deflate are, as on Android)").arg(e.name).arg(e.method));
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) throw Error("cannot read " + path + ": " + f.errorString());
    const QByteArray lh = readAt(f, e.localOffset, 30, e.name + ": its local header");
    if (le32(lh.constData()) != kLocalSig) throw Error(QString("%1: no local file header at offset %2").arg(e.name).arg(e.localOffset));
    const quint64 start = e.localOffset + 30 + le16(lh.constData() + 26) + le16(lh.constData() + 28);
    const quint64 fileSize = quint64(f.size());
    if (start > fileSize || e.compressedSize > fileSize - start) throw Error(e.name + ": its data runs past the end of the file");
    const bool whole = maxBytes <= 0;
    if (whole && (e.size > quint64(kMaxEntryBytes) || e.compressedSize > quint64(kMaxEntryBytes)))
        throw Error(QString("%1: %2 bytes is more than this reader holds in memory (512 MiB)").arg(e.name).arg(std::max(e.size, e.compressedSize)));

    QByteArray out;
    if (e.method == 0) {
        out = readAt(f, start, whole ? e.compressedSize : std::min<quint64>(e.compressedSize, quint64(maxBytes)), e.name);
    } else if (whole) {
        // one byte more than declared shows an entry that inflates beyond its size, without inflating all of it
        out = inflateRaw(readAt(f, start, e.compressedSize, e.name), qint64(e.size) + 1);
    } else {
        // a short prefix needs only the start of the stream; read more only when it was not enough
        quint64 chunk = std::min<quint64>(e.compressedSize, 256 * 1024);
        for (;;) {
            out.clear();
            const QByteArray raw = readAt(f, start, chunk, e.name);
            if (Inflater(raw, maxBytes, out).run() != Inflater::NeedInput) break;
            const quint64 next = std::min<quint64>(e.compressedSize, std::min<quint64>(chunk * 8, quint64(kMaxEntryBytes)));
            if (next == chunk) throw Error(e.name + ": corrupt deflate data: the stream ends early");
            chunk = next;
        }
    }
    if (whole) {
        if (quint64(out.size()) != e.size)
            throw Error(QString("%1: %2 bytes of data, the directory says %3").arg(e.name).arg(out.size()).arg(e.size));
        const quint32 crc = crc32(out);
        if (crc != e.crc32) throw Error(QString("%1: CRC-32 mismatch (directory %2, data %3)").arg(e.name, hex32(e.crc32), hex32(crc)));
    }
    return out;
}

// --- what the names say -----------------------------------------------------------------------------------------

namespace {

struct NameRule {
    QString name;
    QRegularExpression re;
    QString note;
};

QList<NameRule> compileRules(std::initializer_list<std::array<const char *, 3>> rows) {
    QList<NameRule> out;
    for (const auto &r : rows) out << NameRule{QString::fromUtf8(r[0]), QRegularExpression(QString::fromUtf8(r[1])), QString::fromUtf8(r[2])};
    return out;
}

const QList<NameRule> &frameworkRules() {
    static const QList<NameRule> r = compileRules({
        {"Flutter", "^lib/[^/]+/libflutter\\.so$", "Flutter engine"},
        {"Flutter", "^lib/[^/]+/libapp\\.so$", "libapp.so holds the Dart AOT snapshot: the app's own code"},
        {"Flutter", "^assets/flutter_assets/", "Flutter assets"},
        {"Flutter", "^assets/flutter_assets/kernel_blob\\.bin$", "kernel_blob.bin: a debug (JIT) build with readable Dart kernel"},
        {"React Native", "^assets/index\\.android\\.bundle$", "the JavaScript bundle (assets/index.android.bundle)"},
        {"React Native", "^lib/[^/]+/libreactnativejni\\.so$", "React Native bridge"},
        {"React Native", "^lib/[^/]+/libreactnative\\.so$", "React Native (merged native library)"},
        {"React Native", "^lib/[^/]+/libhermes\\.so$", "Hermes JavaScript engine"},
        {"React Native", "^lib/[^/]+/libjsc\\.so$", "JavaScriptCore engine"},
        {"Xamarin / .NET for Android", "^assemblies/.+\\.(?:dll|blob)$", "managed .NET assemblies"},
        {"Xamarin / .NET for Android", "^lib/[^/]+/libmonodroid\\.so$", "Mono runtime host"},
        {"Xamarin / .NET for Android", "^lib/[^/]+/libmonosgen-2\\.0\\.so$", "Mono runtime"},
        {"Xamarin / .NET for Android", "^lib/[^/]+/libxamarin-app\\.so$", "app configuration"},
        {"Xamarin / .NET for Android", "^lib/[^/]+/libassembl(?:y|ies)[^/]*\\.so$", "assembly store packed as a native library (.NET 9+)"},
        {"Unity", "^lib/[^/]+/libunity\\.so$", "Unity engine"},
        {"Unity", "^lib/[^/]+/libil2cpp\\.so$", "IL2CPP: C# compiled to native code"},
        {"Unity", "global-metadata\\.dat$", "IL2CPP metadata (names of the C# types and methods)"},
        {"Unity", "^lib/[^/]+/libmono(?:bdwgc-2\\.0)?\\.so$", "Mono scripting backend (C# as IL)"},
        {"Unity", "^assets/bin/Data/Managed/[^/]+\\.dll$", "managed assemblies (Mono backend)"},
        {"Cordova", "^assets/www/cordova(?:_plugins)?\\.js$", "Cordova runtime in assets/www"},
        {"Capacitor", "^assets/capacitor\\.(?:config|plugins)\\.json$", "Capacitor configuration"},
        {"Capacitor", "^assets/public/index\\.html$", "web app in assets/public"},
        {"Ionic", "^assets/(?:public|www)/[^/]*ionic[^/]*$", "Ionic files in the web assets"},
        {"NativeScript", "^lib/[^/]+/libNativeScript\\.so$", "NativeScript runtime"},
        {"NativeScript", "^assets/app/(?:bundle|vendor|runtime)\\.js$", "NativeScript app bundle"},
        {"NativeScript", "^assets/internal/ts_helpers\\.js$", "NativeScript helpers"},
        {"Kotlin", "^kotlin/", "Kotlin standard library metadata"},
        {"Kotlin", "\\.kotlin_module$", "Kotlin module metadata"},
        {"Jetpack Compose", "^META-INF/androidx\\.compose\\.[^/]+\\.version$", "Compose library versions"},
        {"Qt", "^lib/[^/]+/libQt[56]Core[^/]*\\.so$", "Qt for Android"},
        {"Godot", "^lib/[^/]+/libgodot_android\\.so$", "Godot engine"},
        {"Unreal Engine", "^lib/[^/]+/lib(?:UE4|Unreal)\\.so$", "Unreal Engine"},
        {"Cocos2d-x", "^lib/[^/]+/libcocos2d(?:cpp|js|lua)?\\.so$", "Cocos2d-x engine"},
        {"Solar2D (Corona)", "^lib/[^/]+/libcorona\\.so$", "Solar2D runtime"},
        {"Python runtime", "^lib/[^/]+/libpython3\\.\\d+\\.so$", "embedded CPython (Kivy, BeeWare, Chaquopy)"},
        {"Python runtime", "^assets/chaquopy/", "Chaquopy assets"},
        {"Go (gomobile)", "^lib/[^/]+/libgojni\\.so$", "gomobile bindings"},
    });
    return r;
}

// Commercial protectors and packers by the names of their files. An identification note only: names can be copied.
const QList<NameRule> &protectorRules() {
    static const QList<NameRule> r = compileRules({
        {"Qihoo 360 Jiagu", "libjiagu[^/]*\\.so$", ""},
        {"Bangcle (SecNeo)", "(?:libsecexe|libsecmain|libSecShell)[^/]*\\.so$|bangcle_classes", ""},
        {"SecNeo DexHelper", "libDexHelper[^/]*\\.so$", ""},
        {"Ijiami", "libexecmain\\.so$|ijiami\\.(?:dat|ajm)$", ""},
        {"Tencent Legu", "libshell[ax]-[^/]*\\.so$|tencent_stub", ""},
        {"Baidu protection", "libbaiduprotect[^/]*\\.so$|baiduprotect[^/]*\\.jar$", ""},
        {"Alibaba mobisec", "libmobisec[^/]*\\.so$|aliprotector", ""},
        {"Alibaba Security Guard SDK", "lib(?:sgmain|sgsecuritybody)[^/]*\\.so$", ""},
        {"NetEase Yidun", "libnesec[^/]*\\.so$", ""},
        {"Naga", "lib(?:chaosvmp|ddog)[^/]*\\.so$", ""},
        {"DexProtector (Licel)", "dexprotector|libdpboot[^/]*\\.so$", ""},
        {"AppSealing", "libcovault[^/]*\\.so$|^assets/AppSealing/", ""},
        {"KiwiSec", "libkws[a-z]+\\.so$", ""},
        {"Dingxiang", "libx3g\\.so$", ""},
        {"APKProtect", "libAPKProtect[^/]*\\.so$", ""},
    });
    return r;
}

QJsonArray matchRules(const QList<NameRule> &rules, const QStringList &names, const QString &extraNote) {
    QJsonArray out;
    QHash<QString, int> at;
    QHash<QString, QStringList> indicators, notes;
    QStringList order;
    for (const NameRule &r : rules)
        for (const QString &n : names) {
            if (!r.re.match(n).hasMatch()) continue;
            if (!order.contains(r.name)) order << r.name;
            QStringList &ind = indicators[r.name];
            if (ind.size() < 8 && !ind.contains(n)) ind << n;
            if (!r.note.isEmpty() && !notes[r.name].contains(r.note)) notes[r.name] << r.note;
        }
    for (const QString &name : order) {
        QJsonObject o{{"name", name}, {"indicators", QJsonArray::fromStringList(indicators[name])}};
        QStringList n = notes[name];
        if (!extraNote.isEmpty()) n << extraNote;
        if (!n.isEmpty()) o["notes"] = QJsonArray::fromStringList(n);
        out << o;
    }
    return out;
}

int dexNumber(const QString &name) {
    static const QRegularExpression re("^classes(\\d*)\\.dex$");
    const auto m = re.match(name);
    return m.captured(1).isEmpty() ? 1 : m.captured(1).toInt();
}

} // namespace

QString unsafeEntryName(const QString &name) {
    for (const QChar ch : name)
        if (ch.unicode() < 0x20 || ch.unicode() == 0x7f) return "control characters in the name";
    if (name.startsWith('/') || name.startsWith('\\')) return "absolute path";
    static const QRegularExpression drive("^[A-Za-z]:");
    if (drive.match(name).hasMatch()) return "drive-letter path";
    static const QRegularExpression sep("[/\\\\]");
    if (name.split(sep).contains("..")) return "climbs out of the archive (..)";
    return {};
}

bool entryMatches(const QString &pattern, const QString &name) {
    // a directory entry has no file name (its last segment is empty), and data under one is hidden there on purpose:
    // no glob takes it, only its exact name
    if (name.endsWith('/')) return pattern == name;
    // per thread (steps can run at once), and bounded
    thread_local QHash<QString, QRegularExpression> cache;
    auto it = cache.find(pattern);
    if (it == cache.end()) {
        if (cache.size() > 256) cache.clear();
        QString re;
        for (int i = 0; i < pattern.size(); ++i) {
            const QChar ch = pattern[i];
            if (ch == '*' && i + 1 < pattern.size() && pattern[i + 1] == '*') {
                re += ".*";
                ++i;
            } else if (ch == '*') {
                re += "[^/]*";
            } else if (ch == '?') {
                re += "[^/]";
            } else {
                re += QRegularExpression::escape(QString(ch));
            }
        }
        // "." takes line breaks too: a name with one is still matched, and then refused and listed
        it = cache.insert(pattern, QRegularExpression(QRegularExpression::anchoredPattern(re), QRegularExpression::DotMatchesEverythingOption));
    }
    if (it->match(name).hasMatch()) return true;
    return !pattern.contains('/') && it->match(name.section('/', -1)).hasMatch();
}

QString escapeTsv(const QString &value) {
    QString out;
    out.reserve(value.size());
    for (const QChar ch : value) {
        const char16_t u = ch.unicode();
        if (u == '\\') out += QStringLiteral("\\\\");
        else if (u == '\t') out += QStringLiteral("\\t");
        else if (u == '\n') out += QStringLiteral("\\n");
        else if (u == '\r') out += QStringLiteral("\\r");
        else if (u < 0x20 || (u >= 0x7f && u <= 0x9f)) out += QString("\\x%1").arg(uint(u), 2, 16, QChar('0'));
        else if (u == 0x2028 || u == 0x2029) out += QString("\\u%1").arg(uint(u), 4, 16, QChar('0'));
        else out += ch;
    }
    return out;
}

QJsonObject classifyEntries(const QStringList &names) {
    QJsonObject o;
    const QSet<QString> set(names.begin(), names.end());

    QString type = "zip";
    int rootApks = 0;
    for (const QString &n : names)
        if (!n.contains('/') && n.endsWith(".apk", Qt::CaseInsensitive)) ++rootApks;
    if (set.contains("AndroidManifest.xml")) type = "apk";
    else if (set.contains("base/manifest/AndroidManifest.xml")) type = "aab";
    else if (rootApks > 0) type = "apk-bundle";
    else if (set.contains("META-INF/MANIFEST.MF")) type = "jar";
    o["type"] = type;

    QStringList dex, dexElsewhere, signatures;
    QMap<QString, QStringList> libs;
    QJsonArray notable, anomalies;
    static const QRegularExpression rootDex("^classes\\d*\\.dex$");
    static const QRegularExpression lib("^lib/([^/]+)/([^/]+)$");
    static const QRegularExpression sig("^META-INF/[^/]+\\.(?:SF|RSA|DSA|EC)$|^META-INF/MANIFEST\\.MF$|^stamp-cert-sha256$");
    static const QRegularExpression code("\\.(?:dex|jar|apk|odex|vdex|oat)$", QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression keys("\\.(?:pem|crt|cer|der|p12|pfx|bks|jks|keystore|p7b|key)$", QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression db("\\.(?:db|sqlite3?|realm)$", QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression config("\\.(?:json|xml|properties|ya?ml|ini|conf|cfg|plist|env|txt)$", QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression script("\\.(?:js|html?|bundle|hbc)$", QRegularExpression::CaseInsensitiveOption);
    const auto note = [&](const QString &entry, const QString &why) {
        if (notable.size() < 2000) notable << QJsonObject{{"entry", entry}, {"why", why}};
    };
    for (const QString &n : names) {
        if (n.endsWith('/')) continue;
        if (rootDex.match(n).hasMatch()) {
            dex << n;
            continue;
        }
        const auto lm = lib.match(n);
        if (lm.hasMatch()) {
            if (lm.captured(2).endsWith(".so")) libs[lm.captured(1)] << lm.captured(2);
            else if (lm.captured(2) == "wrap.sh") note(n, "wrap shell script: runs before the app process starts (debugging and memory tools)");
            else note(n, "non-library file among the native libraries");
            continue;
        }
        if (sig.match(n).hasMatch()) {
            signatures << n;
            continue;
        }
        const bool inAssets = n.startsWith("assets/") || n.startsWith("res/raw/");
        const bool flutterAssets = n.startsWith("assets/flutter_assets/");
        if (code.match(n).hasMatch()) {
            if (n.endsWith(".dex", Qt::CaseInsensitive)) dexElsewhere << n;
            note(n, "code or package outside the usual places (can be loaded at run time)");
        } else if (n.endsWith(".so") && !n.startsWith("lib/")) {
            note(n, "native library outside lib/ (loaded by hand?)");
        } else if (keys.match(n).hasMatch()) {
            note(n, "certificate or key material");
        } else if (inAssets && db.match(n).hasMatch()) {
            note(n, "database");
        } else if (inAssets && !flutterAssets && config.match(n).hasMatch()) {
            note(n, "configuration or data file");
        } else if (inAssets && !flutterAssets && script.match(n).hasMatch()) {
            note(n, "web or JavaScript code");
        }
    }
    std::sort(dex.begin(), dex.end(), [](const QString &a, const QString &b) { return dexNumber(a) < dexNumber(b); });
    o["dex"] = QJsonArray::fromStringList(dex);
    if (!dexElsewhere.isEmpty()) o["dex_elsewhere"] = QJsonArray::fromStringList(dexElsewhere);
    QJsonObject libsJson;
    for (auto it = libs.begin(); it != libs.end(); ++it) libsJson[it.key()] = QJsonArray::fromStringList(it.value());
    o["native_libs"] = libsJson;
    o["signature_files"] = QJsonArray::fromStringList(signatures);
    o["notable"] = notable;
    o["frameworks"] = matchRules(frameworkRules(), names, {});
    o["protectors"] = matchRules(protectorRules(), names, "identified by file names only; confirm by examining the libraries (native.triage)");
    bool kotlin = false;
    for (const QJsonValue &f : o["frameworks"].toArray()) kotlin |= f.toObject()["name"].toString() == "Kotlin";
    o["kotlin"] = kotlin;
    if (type == "apk-bundle") {
        QStringList splits;
        for (const QString &n : names)
            if (!n.contains('/') && n.endsWith(".apk", Qt::CaseInsensitive)) splits << n;
        o["split_apks"] = QJsonArray::fromStringList(splits);
    }

    QHash<QString, int> seen;
    for (const QString &n : names) ++seen[n];
    // a hostile archive can name every one of its entries badly: the list stays readable, the rest is counted
    constexpr int kMaxNameAnomalies = 5000;
    int unlisted = 0;
    const auto anomaly = [&](const QString &text) {
        if (anomalies.size() < kMaxNameAnomalies) anomalies << text;
        else ++unlisted;
    };
    for (const QString &n : names) {
        const QString why = unsafeEntryName(n);
        if (!why.isEmpty()) anomaly(n + ": " + why);
        if (n.size() > 512) anomaly(n.left(80) + "…: a name of " + QString::number(n.size()) + " characters");
    }
    QStringList dups;
    for (auto it = seen.begin(); it != seen.end(); ++it)
        if (it.value() > 1) dups << it.key();
    std::sort(dups.begin(), dups.end());
    for (const QString &n : dups)
        anomaly(QString("%1 appears %2 times (tools and Android may read different copies)").arg(n).arg(seen[n]));
    if (unlisted > 0) anomalies << QString("%1 more anomalies of entry names not listed").arg(unlisted);
    o["anomalies"] = anomalies;
    return o;
}

// --- tool output ------------------------------------------------------------------------------------------------

QJsonObject parseBadging(const QString &text) {
    QJsonObject o;
    QJsonArray perms, nativeCode;
    QJsonObject labels;
    static const QRegularExpression kv("([\\w-]+)='([^']*)'");
    static const QRegularExpression quoted("'([^']*)'");
    const auto pairs = [](const QString &s) {
        QJsonObject p;
        for (auto it = kv.globalMatch(s); it.hasNext();) {
            const auto m = it.next();
            p[m.captured(1)] = m.captured(2);
        }
        return p;
    };
    const auto unquote = [](QString s) {
        s = s.trimmed();
        if (s.size() >= 2 && s.startsWith('\'') && s.endsWith('\'')) s = s.mid(1, s.size() - 2);
        return s;
    };
    for (const QString &raw : text.split('\n')) {
        const QString line = raw.trimmed();
        if (line.isEmpty() || raw.startsWith(' ')) continue;
        const QString key = line.section(':', 0, 0);
        const QString rest = line.section(':', 1);
        if (key == "package") {
            const QJsonObject p = pairs(rest);
            o["package"] = p["name"];
            o["version_code"] = p["versionCode"];
            o["version_name"] = p["versionName"];
            if (p.contains("compileSdkVersion")) o["compile_sdk"] = p["compileSdkVersion"];
            if (p.contains("platformBuildVersionCode")) o["platform_build"] = p["platformBuildVersionCode"];
        } else if (key == "sdkVersion" || key == "minSdkVersion") {   // aapt2 2.20 says minSdkVersion, older ones sdkVersion
            o["min_sdk"] = unquote(rest);
        } else if (key == "targetSdkVersion") {
            o["target_sdk"] = unquote(rest);
        } else if (key == "maxSdkVersion") {
            o["max_sdk"] = unquote(rest);
        } else if (key == "uses-permission" || key == "uses-permission-sdk-23") {
            perms << pairs(rest)["name"];
        } else if (key == "application-label") {
            o["label"] = unquote(rest);
        } else if (key.startsWith("application-label-")) {
            labels[key.mid(18)] = unquote(rest);
        } else if (key == "launchable-activity") {
            o["launchable_activity"] = pairs(rest)["name"];
        } else if (key == "application-debuggable") {
            o["debuggable"] = true;
        } else if (key == "testOnly") {
            o["test_only"] = unquote(rest) != "0";
        } else if (key == "native-code" || key == "alt-native-code") {
            for (auto it = quoted.globalMatch(rest); it.hasNext();) nativeCode << it.next().captured(1);
        }
    }
    o["permissions"] = perms;
    if (!labels.isEmpty()) o["labels"] = labels;
    if (!nativeCode.isEmpty()) o["native_code"] = nativeCode;
    return o;
}

QJsonObject parseApksigner(const QString &text) {
    QJsonObject o, schemes;
    QJsonArray warnings, errors;
    QStringList order;
    QHash<QString, QJsonObject> signers;
    static const QRegularExpression scheme("^Verified using (v[\\d.]+) scheme \\([^)]*\\): (true|false)$");
    // "Signer #1 certificate DN: …" (older apksigner), "V3.0 Signer: certificate DN: …" and
    // "V3.1 Signer (minSdkVersion=33, …): …" (current ones, one block per scheme), "Source Stamp Signer: …"
    static const QRegularExpression signer("^((?:V[\\d.]+ |Source Stamp )?Signer(?: #\\d+)?(?: \\([^)]*\\))?):? (certificate DN|certificate SHA-256 digest|"
                                           "certificate SHA-1 digest|certificate MD5 digest|key algorithm|key size \\(bits\\)|"
                                           "public key SHA-256 digest): (.*)$");
    static const QHash<QString, QString> field{{"certificate DN", "dn"}, {"certificate SHA-256 digest", "sha256"}, {"certificate SHA-1 digest", "sha1"},
                                               {"certificate MD5 digest", "md5"}, {"key algorithm", "key_algorithm"}, {"key size (bits)", "key_size"},
                                               {"public key SHA-256 digest", "public_key_sha256"}};
    for (const QString &raw : text.split('\n')) {
        const QString line = raw.trimmed();
        if (line == "Verifies") o["verified"] = true;
        else if (line == "DOES NOT VERIFY") o["verified"] = false;
        else if (line.startsWith("Verified for SourceStamp:")) o["source_stamp"] = line.endsWith("true");
        else if (line.startsWith("Number of signers:")) o["signers_count"] = line.section(':', 1).trimmed().toInt();
        else if (line.startsWith("WARNING:")) { if (warnings.size() < 20) warnings << line.mid(8).trimmed(); }
        else if (line.startsWith("ERROR:")) { if (errors.size() < 20) errors << line.mid(6).trimmed(); }
        else if (const auto m = scheme.match(line); m.hasMatch()) schemes[m.captured(1)] = m.captured(2) == "true";
        else if (const auto s = signer.match(line); s.hasMatch()) {
            if (!order.contains(s.captured(1))) order << s.captured(1);
            signers[s.captured(1)][field.value(s.captured(2))] = s.captured(3).trimmed();
        }
    }
    QJsonArray list;
    QSet<QString> certificates;
    bool debug = false;
    for (const QString &k : order) {
        QJsonObject s = signers[k];
        QString label = QString(k).replace("Signer", " ").simplified();
        s["signer"] = label.isEmpty() ? QStringLiteral("#1") : label;
        if (k.startsWith("Source Stamp")) {
            o["source_stamp_signer"] = s;
            continue;
        }
        debug |= s["dn"].toString().contains("Android Debug");   // the certificate the SDK makes for debug builds
        if (!s["sha256"].toString().isEmpty()) certificates.insert(s["sha256"].toString());
        list << s;
    }
    o["schemes"] = schemes;
    o["signers"] = list;
    // more than one certificate across the schemes is key rotation (v3.1) or a lineage: worth a look
    if (certificates.size() > 1) o["distinct_certificates"] = int(certificates.size());
    o["debug_certificate"] = debug;
    if (!warnings.isEmpty()) o["warnings"] = warnings;
    if (!errors.isEmpty()) o["errors"] = errors;
    return o;
}

// --- the decoded manifest ---------------------------------------------------------------------------------------

namespace {

const QString kAndroidNs = QStringLiteral("http://schemas.android.com/apk/res/android");
// where nebula's own decode puts attributes Android does not read as android attributes (see binaryXmlToText)
const QString kUnreadNs = QStringLiteral("urn:nebula:not-read-by-android");

// What a tool wrote from the package is read only through regular files and folders. A link in its output (a
// symbolic link; on Windows also a junction or a shortcut) can lead anywhere on this machine, and what it leads to is
// not part of the evidence. The case store records such links without following them (Case::sealDerived); this is
// the same rule for apk's own reads, which the store cannot see.
bool isLink(const QFileInfo &fi) { return fi.isSymLink() || fi.isJunction(); }

// Whether `path` (base itself, or inside it) is reached from `base` without passing a link: not base, not path and no
// folder between them is one. A path that leaves base ("..") is not reached.
bool reachable(const QString &base, const QString &path) {
    const QString b = QDir::cleanPath(QFileInfo(base).absoluteFilePath());
    QString p = QDir::cleanPath(QFileInfo(path).absoluteFilePath());
    if (p != b && !p.startsWith(b + '/')) return false;
    for (;;) {
        if (isLink(QFileInfo(p))) return false;
        if (p == b) return true;
        p.truncate(p.lastIndexOf('/'));
    }
}

// A file a tool wrote, read only when it is a regular file reached without a link. Not a FIFO, a socket or a device
// either: opening one can block or read hardware.
bool plainFile(const QString &base, const QString &path) { return reachable(base, path) && QFileInfo(path).isFile(); }

// The regular files under `root` (reached from `base` without a link), hidden ones included, sorted. Links are not
// listed and linked folders are not entered, nor is anything that is not a regular file listed. filters: file name
// globs, as QDir reads them ({} = every file). Iterative, so a deep tree from a hostile package cannot exhaust the
// stack.
QStringList regularFiles(const QString &base, const QString &root, const QStringList &filters = {}) {
    QStringList out;
    if (!reachable(base, root) || !QFileInfo(root).isDir()) return out;
    QStringList pending{root};
    while (!pending.isEmpty()) {
        const QDir d(pending.takeLast());
        for (const QFileInfo &fi : d.entryInfoList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot)) {
            if (isLink(fi)) continue;
            if (fi.isDir()) pending << fi.filePath();
            else if (fi.isFile() && (filters.isEmpty() || QDir::match(filters, fi.fileName()))) out << fi.filePath();
        }
    }
    out.sort();
    return out;
}

// The folders right inside `dir` whose names match `filters` (reached from `base` without a link), links left out,
// sorted by name
QStringList plainDirs(const QString &base, const QString &dir, const QStringList &filters = {}) {
    QStringList out;
    if (!reachable(base, dir)) return out;
    for (const QFileInfo &fi : QDir(dir).entryInfoList(filters, QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot, QDir::Name))
        if (!isLink(fi)) out << fi.fileName();
    return out;
}

// Values and files of an apktool resources folder: @string/x, @bool/x (default locale) and @xml/x, @raw/x files
class Resources {
public:
    explicit Resources(const QString &dir) : m_dir(dir) {
        load("strings.xml", "string");
        load("bools.xml", "bool");
    }
    QString value(const QString &v) const {
        static const QRegularExpression ref("^@(string|bool)/(.+)$");
        const auto m = ref.match(v);
        return m.hasMatch() ? m_values.value(m.captured(1) + "/" + m.captured(2), v) : v;
    }
    // every file a reference names, the default folder first (res/xml before res/xml-v24)
    QStringList files(const QString &ref) const {
        static const QRegularExpression re("^@\\+?([a-z]+)/([A-Za-z0-9_.]+)$");
        const auto m = re.match(ref);
        if (!m.hasMatch()) return {};
        const QString type = m.captured(1), name = m.captured(2);
        QStringList out;
        for (const QString &d : plainDirs(m_dir, m_dir + "/res", {type, type + "-*"}))
            for (const QFileInfo &f : QDir(m_dir + "/res/" + d).entryInfoList(QDir::Files, QDir::Name))
                if (!isLink(f) && f.isFile() && f.completeBaseName() == name) out << f.filePath();
        return out;
    }
    QString file(const QString &ref) const {
        const QStringList f = files(ref);
        return f.isEmpty() ? QString() : f.first();
    }
    QString rel(const QString &abs) const { return QDir(m_dir).relativeFilePath(abs); }

private:
    void load(const QString &file, const QString &tag) {
        QFile f(m_dir + "/res/values/" + file);
        if (!plainFile(m_dir, f.fileName()) || !f.open(QIODevice::ReadOnly)) return;
        QXmlStreamReader r(&f);
        if (!r.readNextStartElement()) return;
        while (r.readNextStartElement()) {
            if (r.name() == tag) {
                const QString n = r.attributes().value("name").toString();
                m_values.insert(tag + "/" + n, r.readElementText(QXmlStreamReader::IncludeChildElements));
            } else {
                r.skipCurrentElement();
            }
        }
    }
    QString m_dir;
    QHash<QString, QString> m_values;
};

QJsonObject readApktoolYml(const QString &dir) {
    QJsonObject o;
    const QString path = dir + "/apktool.yml";
    if (!plainFile(dir, path)) return o;
    const QString text = QString::fromUtf8(readCapped(path, 1 << 20));
    static const QRegularExpression kv("^\\s*(minSdkVersion|targetSdkVersion|maxSdkVersion|compileSdkVersion|versionCode|versionName|version|apkFileName)"
                                       "\\s*:\\s*(.*?)\\s*$",
                                       QRegularExpression::MultilineOption);
    for (auto it = kv.globalMatch(text); it.hasNext();) {
        const auto m = it.next();
        QString v = m.captured(2);
        if (v.size() >= 2 && ((v.startsWith('\'') && v.endsWith('\'')) || (v.startsWith('"') && v.endsWith('"')))) v = v.mid(1, v.size() - 2);
        if (v.isEmpty() || v == "null") continue;
        o[m.captured(1)] = v;
    }
    return o;
}

// SDK levels may be codenames for previews ("VanillaIceCream"): newer than any number
int sdkLevel(const QString &v, int fallback) {
    if (v.isEmpty()) return fallback;
    bool ok = false;
    const int n = v.toInt(&ok);
    return ok ? n : 10000;
}

QJsonArray readTrustAnchors(QXmlStreamReader &r, const Resources &res) {
    QJsonArray out;
    while (r.readNextStartElement()) {
        if (r.name() == u"certificates") {
            const QString src = r.attributes().value("src").toString().trimmed();
            QJsonObject c{{"src", src}};
            if (r.attributes().value("overridePins").trimmed() == u"true") c["override_pins"] = true;
            if (src.startsWith('@')) {
                QJsonArray files;
                for (const QString &f : res.files(src)) files << res.rel(f);
                c["files"] = files;
            }
            out << c;
        }
        r.skipCurrentElement();
    }
    return out;
}

QJsonObject readNscConfig(QXmlStreamReader &r, const Resources &res, int depth) {
    QJsonObject c;
    const auto clear = r.attributes().value("cleartextTrafficPermitted").trimmed();
    if (!clear.isEmpty()) c["cleartext"] = clear == u"true";
    QJsonArray domains, children;
    while (r.readNextStartElement()) {
        if (r.name() == u"domain") {
            const bool sub = r.attributes().value("includeSubdomains").trimmed() == u"true";
            domains << QJsonObject{{"name", r.readElementText().trimmed().toLower()}, {"include_subdomains", sub}};
        } else if (r.name() == u"trust-anchors") {
            c["trust_anchors"] = readTrustAnchors(r, res);
        } else if (r.name() == u"pin-set") {
            QJsonObject ps{{"expiration", r.attributes().value("expiration").toString().trimmed()}};
            QJsonArray pins;
            while (r.readNextStartElement()) {
                if (r.name() == u"pin") {
                    const QString digest = r.attributes().value("digest").toString();
                    pins << QJsonObject{{"digest", digest}, {"value", r.readElementText().trimmed()}};
                } else {
                    r.skipCurrentElement();
                }
            }
            ps["pins"] = pins;
            c["pin_set"] = ps;
        } else if (r.name() == u"domain-config" && depth < 16) {
            children << readNscConfig(r, res, depth + 1);
        } else {
            r.skipCurrentElement();
        }
    }
    if (!domains.isEmpty()) c["domains"] = domains;
    if (!children.isEmpty()) c["children"] = children;
    return c;
}

// Nested domain-configs inherit what they do not set from their parent, and the top ones from base-config
void flattenNsc(const QJsonObject &node, const QJsonObject &inherited, int parent, QJsonArray &out) {
    QJsonObject d;
    d["domains"] = node["domains"].toArray();
    d["cleartext"] = node.contains("cleartext") ? node["cleartext"] : inherited["cleartext"];
    d["cleartext_explicit"] = node.contains("cleartext");
    d["trust_anchors"] = node.contains("trust_anchors") ? node["trust_anchors"] : inherited["trust_anchors"];
    if (node.contains("pin_set")) d["pin_set"] = node["pin_set"];
    else if (inherited.contains("pin_set")) d["pin_set"] = inherited["pin_set"];
    if (parent >= 0) d["nested_in"] = parent;
    const int me = int(out.size());
    out << d;
    for (const QJsonValue &c : node["children"].toArray()) flattenNsc(c.toObject(), d, me, out);
}

QJsonObject parseNsc(const QString &file, int targetSdk, const Resources &res) {
    QFile f(file);
    QJsonObject out{{"file", res.rel(file)}};
    if (!f.open(QIODevice::ReadOnly)) {
        out["error"] = "cannot read it";
        return out;
    }
    QXmlStreamReader r(&f);
    QJsonObject base, debug;
    QJsonArray trees;
    bool hasBase = false, hasDebug = false;
    if (r.readNextStartElement() && r.name() == u"network-security-config") {
        while (r.readNextStartElement()) {
            if (r.name() == u"base-config") {
                base = readNscConfig(r, res, 0);
                hasBase = true;
            } else if (r.name() == u"domain-config") {
                trees << readNscConfig(r, res, 0);
            } else if (r.name() == u"debug-overrides") {
                debug = readNscConfig(r, res, 0);
                hasDebug = true;
            } else {
                r.skipCurrentElement();
            }
        }
    }
    if (r.hasError()) out["error"] = r.errorString() + " at line " + QString::number(r.lineNumber());
    QJsonArray defaultAnchors{QJsonObject{{"src", "system"}}};
    if (targetSdk < 24) defaultAnchors << QJsonObject{{"src", "user"}};
    QJsonObject b{{"cleartext", base.contains("cleartext") ? base["cleartext"] : QJsonValue(targetSdk < 28)},
                  {"cleartext_explicit", base.contains("cleartext")},
                  {"trust_anchors", base.contains("trust_anchors") ? base["trust_anchors"] : QJsonValue(defaultAnchors)},
                  {"declared", hasBase}};
    out["base_config"] = b;
    QJsonArray flat;
    for (const QJsonValue &t : trees) flattenNsc(t.toObject(), b, -1, flat);
    out["domain_configs"] = flat;
    if (hasDebug) out["debug_overrides"] = QJsonObject{{"trust_anchors", debug["trust_anchors"].toArray()}};
    return out;
}

bool anchorsInclude(const QJsonValue &anchors, const QString &src) {
    for (const QJsonValue &a : anchors.toArray())
        if (a.toObject()["src"].toString() == src) return true;
    return false;
}

QStringList domainNames(const QJsonObject &cfg) {
    QStringList out;
    for (const QJsonValue &d : cfg["domains"].toArray()) {
        const QJsonObject o = d.toObject();
        out << (o["include_subdomains"].toBool() ? "*." : "") + o["name"].toString();
    }
    return out;
}

// include/exclude rules of a backup configuration (full-backup-content or data-extraction-rules)
QJsonObject parseBackupRules(const QString &file, const Resources &res) {
    QJsonObject out{{"file", res.rel(file)}};
    QFile f(file);
    if (!f.open(QIODevice::ReadOnly)) return out;
    QXmlStreamReader r(&f);
    QJsonArray rules;
    QString section;
    while (!r.atEnd()) {
        r.readNext();
        if (!r.isStartElement()) continue;
        const QString n = r.name().toString();
        if (n == "cloud-backup" || n == "device-transfer" || n == "cross-platform-transfer") section = n;
        else if ((n == "include" || n == "exclude") && rules.size() < 200)
            rules << QJsonObject{{"section", section.isEmpty() ? QString("full-backup") : section}, {"rule", n},
                                 {"domain", r.attributes().value("domain").toString()}, {"path", r.attributes().value("path").toString()}};
    }
    out["rules"] = rules;
    return out;
}

QJsonArray parseFileProviderPaths(const QString &file, const Resources &res) {
    QJsonArray out;
    QFile f(file);
    if (!f.open(QIODevice::ReadOnly)) return out;
    QXmlStreamReader r(&f);
    while (!r.atEnd()) {
        r.readNext();
        if (!r.isStartElement() || r.name() == u"paths") continue;
        out << QJsonObject{{"element", r.name().toString()}, {"name", r.attributes().value("name").toString()},
                           {"path", r.attributes().value("path").toString()}, {"file", res.rel(file)}};
        if (out.size() >= 100) break;
    }
    return out;
}

// Permissions the platform grants only at run time with the user's consent (protection level "dangerous")
const QSet<QString> &dangerousPermissions() {
    static const QSet<QString> s = [] {
        QSet<QString> out;
        for (const char *p : {"READ_CALENDAR", "WRITE_CALENDAR", "CAMERA", "READ_CONTACTS", "WRITE_CONTACTS", "GET_ACCOUNTS", "ACCESS_FINE_LOCATION",
                              "ACCESS_COARSE_LOCATION", "ACCESS_BACKGROUND_LOCATION", "ACCESS_MEDIA_LOCATION", "RECORD_AUDIO", "READ_PHONE_STATE",
                              "READ_PHONE_NUMBERS", "CALL_PHONE", "ANSWER_PHONE_CALLS", "READ_CALL_LOG", "WRITE_CALL_LOG", "USE_SIP",
                              "PROCESS_OUTGOING_CALLS", "ACCEPT_HANDOVER", "BODY_SENSORS", "BODY_SENSORS_BACKGROUND", "ACTIVITY_RECOGNITION",
                              "SEND_SMS", "RECEIVE_SMS", "READ_SMS", "RECEIVE_WAP_PUSH", "RECEIVE_MMS", "READ_EXTERNAL_STORAGE",
                              "WRITE_EXTERNAL_STORAGE", "READ_MEDIA_IMAGES", "READ_MEDIA_VIDEO", "READ_MEDIA_AUDIO",
                              "READ_MEDIA_VISUAL_USER_SELECTED", "POST_NOTIFICATIONS", "NEARBY_WIFI_DEVICES", "BLUETOOTH_SCAN",
                              "BLUETOOTH_CONNECT", "BLUETOOTH_ADVERTISE", "UWB_RANGING"})
            out.insert(QStringLiteral("android.permission.") + QLatin1String(p));
        out.insert("com.android.voicemail.permission.ADD_VOICEMAIL");
        return out;
    }();
    return s;
}

// Special access the user grants in Settings, or that reaches across apps
const QSet<QString> &specialPermissions() {
    static const QSet<QString> s = [] {
        QSet<QString> out;
        for (const char *p : {"SYSTEM_ALERT_WINDOW", "WRITE_SETTINGS", "REQUEST_INSTALL_PACKAGES", "MANAGE_EXTERNAL_STORAGE", "PACKAGE_USAGE_STATS",
                              "QUERY_ALL_PACKAGES", "SCHEDULE_EXACT_ALARM", "USE_FULL_SCREEN_INTENT", "REQUEST_DELETE_PACKAGES",
                              "ACCESS_NOTIFICATION_POLICY", "READ_LOGS", "MANAGE_ACCOUNTS", "INSTALL_PACKAGES", "WRITE_SECURE_SETTINGS"})
            out.insert(QStringLiteral("android.permission.") + QLatin1String(p));
        return out;
    }();
    return s;
}

// What a service or receiver is when the system binds it with one of these permissions
const QHash<QString, QString> &systemBindings() {
    static const QHash<QString, QString> h{
        {"android.permission.BIND_ACCESSIBILITY_SERVICE", "accessibility service (reads and acts on the screen of other apps)"},
        {"android.permission.BIND_DEVICE_ADMIN", "device administrator"},
        {"android.permission.BIND_NOTIFICATION_LISTENER_SERVICE", "notification listener (reads every notification)"},
        {"android.permission.BIND_VPN_SERVICE", "VPN service (sees the device's traffic)"},
        {"android.permission.BIND_INPUT_METHOD", "input method (sees what the user types)"},
        {"android.permission.BIND_AUTOFILL_SERVICE", "autofill service"},
        {"android.permission.BIND_CARRIER_SERVICES", "carrier service"},
    };
    return h;
}

struct IntentFilter {
    QStringList actions, categories;
    QList<QHash<QString, QString>> data;
    bool autoVerify = false;
    QString priority;
};

struct Component {
    QString type, name, exported, permission, readPermission, writePermission, authorities, grantUriPermissions, enabled, process, targetActivity;
    QList<IntentFilter> filters;
    QJsonArray metaData, uriGrants;
    int line = 0;
};

struct RawManifest {
    QHash<QString, QString> manifest, usesSdk, app;
    QJsonArray usesPermissions, declaredPermissions, features, libraries, appMeta;
    QStringList queriedPackages;
    int queriedIntents = 0;
    QList<Component> components;
};

QString metaValue(const QString &name, const QString &value) {
    // values that look like credentials stay in the evidence; manifest.json and the report show them masked the way
    // every record masks a value (Patterns::redactJson): the whole value when its name says it is a credential
    // (api_key, token, password: short ones too), and otherwise what the text rules find in it (a key, URL user info and
    // query values, "password=..."). A reference to a resource (@string/x) and a boolean name no secret.
    if (value.startsWith('@') || value == "true" || value == "false") return value;
    static const QRegularExpression secretName("(?i)(?:secret|token|passw|api[_.-]?key|apikey|private[_.-]?key|access[_.-]?key|credential)");
    // a name redactJson would not read as a credential's (com.example.AccessKey) still is one here
    const QString key = secretName.match(name).hasMatch() ? QStringLiteral("secret") : name;
    return Patterns::redactJson(QJsonValue(value), key).toString();
}

RawManifest readManifestXml(const QByteArray &xml, bool namespaces, QString *error) {
    RawManifest m;
    QXmlStreamReader r(xml);
    r.setNamespaceProcessing(namespaces);
    const auto attr = [&r](const char *name) -> QString {
        const QXmlStreamAttributes a = r.attributes();
        QString v = a.value(kAndroidNs, QString::fromLatin1(name)).toString();
        if (v.isEmpty()) v = a.value(QStringLiteral("android:") + QLatin1String(name)).toString();
        return v.trimmed();
    };
    const auto plain = [&r](const char *name) { return r.attributes().value(QString::fromLatin1(name)).toString().trimmed(); };
    static const QStringList componentTags{"activity", "activity-alias", "service", "receiver", "provider"};
    Component cur;
    IntentFilter filter;
    bool inApp = false, inComponent = false, inFilter = false, inQueries = false;
    int depth = 0;
    while (!r.atEnd()) {
        r.readNext();
        if (r.isStartElement()) {
            ++depth;
            const QString n = r.name().toString();
            if (n == "manifest" && depth == 1) {
                m.manifest["package"] = plain("package");
                for (const char *k : {"versionCode", "versionName", "compileSdkVersion", "sharedUserId", "installLocation"})
                    m.manifest[k] = attr(k);
                m.manifest["platformBuildVersionCode"] = plain("platformBuildVersionCode");
                m.manifest["platformBuildVersionName"] = plain("platformBuildVersionName");
            } else if (n == "uses-sdk" && depth == 2) {
                for (const char *k : {"minSdkVersion", "targetSdkVersion", "maxSdkVersion"}) m.usesSdk[k] = attr(k);
            } else if (n.startsWith("uses-permission") && depth == 2) {
                QJsonObject p{{"name", attr("name")}};
                if (!attr("maxSdkVersion").isEmpty()) p["max_sdk"] = attr("maxSdkVersion");
                if (n != "uses-permission") p["element"] = n;
                m.usesPermissions << p;
            } else if (n == "permission" && depth == 2) {
                m.declaredPermissions << QJsonObject{{"name", attr("name")}, {"protection_level", attr("protectionLevel").isEmpty() ? "normal" : attr("protectionLevel")}};
            } else if (n == "uses-feature" && depth == 2) {
                if (!attr("name").isEmpty()) m.features << QJsonObject{{"name", attr("name")}, {"required", attr("required") != "false"}};
            } else if (n == "queries" && depth == 2) {
                inQueries = true;
            } else if (inQueries && n == "package") {
                m.queriedPackages << attr("name");
            } else if (inQueries && (n == "intent" || n == "provider") && depth == 3) {
                ++m.queriedIntents;
            } else if (n == "application" && depth == 2) {
                inApp = true;
                for (const char *k : {"name", "label", "debuggable", "allowBackup", "usesCleartextTraffic", "networkSecurityConfig", "dataExtractionRules",
                                      "fullBackupContent", "extractNativeLibs", "testOnly", "requestLegacyExternalStorage", "hasFragileUserData",
                                      "appComponentFactory", "process", "allowClearUserData", "usesNonSdkApi"})
                    m.app[k] = attr(k);
            } else if (inApp && !inComponent && depth == 3 && componentTags.contains(n)) {
                inComponent = true;
                cur = Component{};
                cur.type = n;
                cur.name = attr("name");
                cur.exported = attr("exported");
                cur.permission = attr("permission");
                cur.readPermission = attr("readPermission");
                cur.writePermission = attr("writePermission");
                cur.authorities = attr("authorities");
                cur.grantUriPermissions = attr("grantUriPermissions");
                cur.enabled = attr("enabled");
                cur.process = attr("process");
                cur.targetActivity = attr("targetActivity");
                cur.line = int(r.lineNumber());
            } else if (inComponent && n == "intent-filter") {
                inFilter = true;
                filter = IntentFilter{};
                filter.autoVerify = attr("autoVerify") == "true";
                filter.priority = attr("priority");
            } else if (inFilter && n == "action") {
                filter.actions << attr("name");
            } else if (inFilter && n == "category") {
                filter.categories << attr("name");
            } else if (inFilter && n == "data") {
                QHash<QString, QString> d;
                for (const char *k : {"scheme", "host", "port", "path", "pathPrefix", "pathPattern", "pathSuffix", "pathAdvancedPattern", "mimeType"})
                    if (!attr(k).isEmpty()) d[k] = attr(k);
                filter.data << d;
            } else if (n == "meta-data" && inApp) {
                QJsonObject md{{"name", attr("name")}};
                if (!attr("value").isEmpty()) md["value"] = metaValue(attr("name"), attr("value"));
                if (!attr("resource").isEmpty()) md["resource"] = attr("resource");
                if (inComponent) cur.metaData << md;
                else if (m.appMeta.size() < 200) m.appMeta << md;
            } else if (inComponent && (n == "grant-uri-permission" || n == "path-permission")) {
                QJsonObject g{{"element", n}};
                for (const char *k : {"path", "pathPrefix", "pathPattern", "permission", "readPermission", "writePermission"})
                    if (!attr(k).isEmpty()) g[k] = attr(k);
                cur.uriGrants << g;
            } else if (n == "uses-library" && inApp && !inComponent) {
                m.libraries << QJsonObject{{"name", attr("name")}, {"required", attr("required") != "false"}};
            }
        } else if (r.isEndElement()) {
            const QString n = r.name().toString();
            if (inFilter && n == "intent-filter") {
                cur.filters << filter;
                inFilter = false;
            } else if (inComponent && depth == 3 && n == cur.type) {
                m.components << cur;
                inComponent = false;
            } else if (n == "application" && depth == 2) {
                inApp = false;
            } else if (n == "queries" && depth == 2) {
                inQueries = false;
            }
            --depth;
        }
    }
    if (r.hasError()) *error = r.errorString() + " at line " + QString::number(r.lineNumber());
    return m;
}

QString verifyHint(const QString &ref) {
    if (ref == "MASVS-NETWORK-1") return "Observe the app's traffic through the case proxy (proxy.start) and record what travels in clear or is accepted with a user CA.";
    if (ref == "MASVS-NETWORK-2") return "Check which hosts the pins cover and whether they are enforced, from a capture through the case proxy.";
    if (ref == "MASVS-PLATFORM-1") return "Read the component's code (apk.decompile) for the input it accepts, then confirm on a lab device within scope.";
    if (ref == "MASVS-STORAGE-2") return "Check what the backup rules include and whether sensitive files land in them.";
    if (ref == "MASVS-RESILIENCE-2") return "Confirm with aapt2 badging (application-debuggable) and the signing certificate (debug or release).";
    if (ref == "MASVS-PRIVACY-1") return "Compare each permission with the features that need it; trace its use in the code.";
    if (ref == "MASVS-CODE-1") return "Compare the minimum Android version with the platform versions that still receive security updates.";
    return {};
}

} // namespace

QJsonObject parseDecodedManifest(const QString &apktoolDir) {
    const QString dir = QDir(apktoolDir).absolutePath();
    QFile f(dir + "/AndroidManifest.xml");
    // refused on principle, like any read through a link: what the link leads to is not what the decoder wrote
    if (!reachable(dir, f.fileName()))
        throw Refused("refused: AndroidManifest.xml in " + dir + " is reached through a link (the folder or the file), which is not followed: not read");
    const QFileInfo fi(f.fileName());
    if (fi.exists() && !fi.isFile() && !fi.isDir())
        throw Refused("refused: AndroidManifest.xml in " + dir + " is not a regular file (a FIFO, a socket or a device): not opened");
    if (!fi.isFile() || !f.open(QIODevice::ReadOnly)) throw Error("no AndroidManifest.xml in " + dir + " (decode the APK with apk.decode first)");
    const QByteArray xml = f.read(64 << 20);
    if (xml.startsWith(QByteArray("\x03\x00\x08\x00", 4)))
        throw Error("AndroidManifest.xml in " + dir + " is binary XML: the APK was decoded without its resources");
    const Resources res(dir);
    const QJsonObject yml = readApktoolYml(dir);

    QString error;
    RawManifest m = readManifestXml(xml, true, &error);
    if (!error.isEmpty()) {
        // a manifest whose namespace prefixes do not resolve still parses without namespace processing
        QString again;
        m = readManifestXml(xml, false, &again);
        if (!again.isEmpty()) throw Error("AndroidManifest.xml is not well-formed: " + error);
    }

    QJsonObject out;
    const QString pkg = m.manifest["package"];
    const auto full = [&pkg](const QString &n) {
        if (n.startsWith('.')) return pkg + n;
        if (!n.isEmpty() && !n.contains('.')) return pkg + "." + n;
        return n;
    };
    const auto pick = [&](const QString &a, const QString &b) { return a.isEmpty() ? b : a; };
    const QString minSdk = pick(m.usesSdk["minSdkVersion"], yml["minSdkVersion"].toString());
    QString targetSdk = pick(m.usesSdk["targetSdkVersion"], yml["targetSdkVersion"].toString());
    // without a targetSdkVersion the platform takes the minimum, and without that, 1
    const bool targetAssumed = targetSdk.isEmpty();
    const int target = sdkLevel(targetSdk, sdkLevel(minSdk, 1));
    out["package"] = pkg;
    out["version_code"] = pick(m.manifest["versionCode"], yml["versionCode"].toString());
    out["version_name"] = pick(m.manifest["versionName"], yml["versionName"].toString());
    out["min_sdk"] = minSdk;
    out["target_sdk"] = targetSdk.isEmpty() ? QString::number(target) : targetSdk;
    if (targetAssumed) out["target_sdk_assumed"] = true;
    if (!m.usesSdk["maxSdkVersion"].isEmpty()) out["max_sdk"] = m.usesSdk["maxSdkVersion"];
    out["compile_sdk"] = pick(m.manifest["compileSdkVersion"], m.manifest["platformBuildVersionCode"]);
    if (!m.manifest["sharedUserId"].isEmpty()) out["shared_user_id"] = m.manifest["sharedUserId"];
    if (yml.contains("version")) out["apktool_version"] = yml["version"];
    out["label"] = res.value(m.app["label"]);

    QJsonArray observations;
    const auto observe = [&](const QString &ref, const QString &fact, const QString &where, const QJsonObject &detail = {}) {
        QJsonObject o{{"ref", ref}, {"fact", fact}, {"where", where}, {"verify", verifyHint(ref)}};
        if (!detail.isEmpty()) o["detail"] = detail;
        observations << o;
    };
    const QString manifestFile = "AndroidManifest.xml";

    // application flags, with the platform defaults when an attribute is absent
    const auto flag = [&](const QString &k) { return res.value(m.app[k]); };
    QJsonObject app;
    if (!m.app["name"].isEmpty()) app["name"] = full(m.app["name"]);
    const bool debuggable = flag("debuggable") == "true";
    app["debuggable"] = debuggable;
    const bool allowBackup = flag("allowBackup") != "false";
    app["allow_backup"] = allowBackup;
    app["allow_backup_source"] = m.app["allowBackup"].isEmpty() ? "default" : "explicit";
    const QString nscRef = m.app["networkSecurityConfig"];
    bool cleartext = false;
    QString cleartextSource;
    if (!m.app["usesCleartextTraffic"].isEmpty()) {
        cleartext = flag("usesCleartextTraffic") == "true";
        cleartextSource = "explicit";
    } else {
        cleartext = target < 28;
        cleartextSource = "default for targetSdk " + QString::number(target);
    }
    app["uses_cleartext_traffic"] = cleartext;
    app["uses_cleartext_traffic_source"] = cleartextSource;
    for (const auto &[key, attr] : {std::pair{"network_security_config", "networkSecurityConfig"}, std::pair{"data_extraction_rules", "dataExtractionRules"},
                                    std::pair{"full_backup_content", "fullBackupContent"}, std::pair{"extract_native_libs", "extractNativeLibs"},
                                    std::pair{"test_only", "testOnly"}, std::pair{"request_legacy_external_storage", "requestLegacyExternalStorage"},
                                    std::pair{"has_fragile_user_data", "hasFragileUserData"}, std::pair{"app_component_factory", "appComponentFactory"},
                                    std::pair{"process", "process"}})
        if (!m.app[attr].isEmpty()) app[key] = m.app[attr];
    out["application"] = app;

    if (debuggable)
        observe("MASVS-RESILIENCE-2", "android:debuggable is true: any process on the device can attach a debugger (JDWP) to the app and run code as it",
                manifestFile);
    if (allowBackup) {
        QString fact = QString("android:allowBackup is true (%1): app data can leave the device through backups (adb backup for targetSdk < 31, "
                               "cloud and device-to-device transfer)")
                           .arg(m.app["allowBackup"].isEmpty() ? "by default" : "explicitly");
        QJsonObject detail;
        QJsonArray rules;
        for (const char *k : {"dataExtractionRules", "fullBackupContent"}) {
            const QString ref = m.app[k];
            if (ref.isEmpty()) continue;
            const QString file = res.file(ref);
            if (file.isEmpty()) rules << QJsonObject{{"attribute", k}, {"value", ref}};
            else {
                QJsonObject r = parseBackupRules(file, res);
                r["attribute"] = k;
                rules << r;
            }
        }
        if (!rules.isEmpty()) {
            fact += "; backup rules limit what is included";
            detail["rules"] = rules;
            out["backup_rules"] = rules;
        }
        observe("MASVS-STORAGE-2", fact, manifestFile, detail);
    }
    if (flag("requestLegacyExternalStorage") == "true")
        observe("MASVS-STORAGE-2", "android:requestLegacyExternalStorage is true: on Android 10 the app keeps the shared-storage access model "
                                   "where other apps read the files it writes there",
                manifestFile);

    // network security config
    QJsonObject nsc;
    if (!nscRef.isEmpty()) {
        const QString file = res.file(nscRef);
        if (file.isEmpty()) {
            nsc = QJsonObject{{"reference", nscRef}, {"error", "not found among the decoded resources"}};
        } else {
            nsc = parseNsc(file, target, res);
            nsc["reference"] = nscRef;
        }
        out["network_security_config"] = nsc;
    }
    const bool nscOk = !nsc.isEmpty() && !nsc.contains("error") && nsc.contains("base_config");
    if (cleartext && !nscOk)
        observe("MASVS-NETWORK-1",
                QString("cleartext traffic is permitted (android:usesCleartextTraffic, %1): HTTP and other plaintext connections are allowed").arg(cleartextSource),
                manifestFile);
    else if (cleartextSource == "explicit" && cleartext && nscOk)
        observe("MASVS-NETWORK-1", "android:usesCleartextTraffic is true, but a network security config is present: on Android 7+ the config decides "
                                   "(the attribute still applies on older versions)",
                manifestFile);
    if (nscOk) {
        const QString where = nsc["file"].toString();
        const QJsonObject base = nsc["base_config"].toObject();
        if (base["cleartext"].toBool())
            observe("MASVS-NETWORK-1",
                    QString("the network security config permits cleartext traffic for every domain (base-config, %1)")
                        .arg(base["cleartext_explicit"].toBool() ? "explicit" : "default for targetSdk " + QString::number(target)),
                    where);
        if (anchorsInclude(base["trust_anchors"], "user"))
            observe("MASVS-NETWORK-1", "base-config trusts user-installed CA certificates: anyone who adds a CA to the device can intercept TLS",
                    where);
        const QJsonArray domains = nsc["domain_configs"].toArray();
        for (const QJsonValue &v : domains) {
            const QJsonObject d = v.toObject();
            const QStringList names = domainNames(d);
            const QJsonObject detail{{"domains", QJsonArray::fromStringList(names)}};
            if (d["cleartext"].toBool() && (d["cleartext_explicit"].toBool() || !base["cleartext"].toBool()))
                observe("MASVS-NETWORK-1", "cleartext traffic is permitted for " + names.join(", "), where, detail);
            if (anchorsInclude(d["trust_anchors"], "user") && !anchorsInclude(base["trust_anchors"], "user"))
                observe("MASVS-NETWORK-1", "user-installed CA certificates are trusted for " + names.join(", "), where, detail);
            for (const QJsonValue &a : d["trust_anchors"].toArray())
                if (a.toObject()["override_pins"].toBool())
                    observe("MASVS-NETWORK-2", "trust anchors with overridePins=\"true\" bypass the pins for " + names.join(", "), where, detail);
            if (d.contains("pin_set")) {
                const QJsonObject ps = d["pin_set"].toObject();
                const QString exp = ps["expiration"].toString();
                const QDate date = QDate::fromString(exp, Qt::ISODate);
                QString fact = QString("certificate pinning is declared for %1 (%2 pins%3)")
                                   .arg(names.join(", "))
                                   .arg(ps["pins"].toArray().size())
                                   .arg(exp.isEmpty() ? QString(", no expiration") : ", expires " + exp);
                if (date.isValid() && date < QDate::currentDate()) fact += "; the pin set has expired, so Android no longer enforces it";
                observe("MASVS-NETWORK-2", fact, where, detail);
            }
        }
        if (nsc.contains("debug_overrides") && debuggable)
            observe("MASVS-NETWORK-1", "debug-overrides apply because the app is debuggable"
                                       + QString(anchorsInclude(nsc["debug_overrides"].toObject()["trust_anchors"], "user") ? ": user CAs are trusted" : ""),
                    where);
    } else if (target < 24) {
        observe("MASVS-NETWORK-1", QString("no network security config and targetSdk %1 (< 24): user-installed CA certificates are trusted").arg(target),
                manifestFile);
    }

    // permissions
    QHash<QString, QString> declared;
    for (const QJsonValue &v : m.declaredPermissions) declared[v.toObject()["name"].toString()] = v.toObject()["protection_level"].toString();
    QJsonArray requested;
    QStringList dangerous, special;
    for (const QJsonValue &v : m.usesPermissions) {
        QJsonObject p = v.toObject();
        const QString n = p["name"].toString();
        if (dangerousPermissions().contains(n)) {
            p["dangerous"] = true;
            dangerous << n;
        }
        if (specialPermissions().contains(n)) {
            p["special"] = true;
            special << n;
        }
        requested << p;
    }
    out["permissions"] = QJsonObject{{"requested", requested}, {"declared", m.declaredPermissions},
                                     {"dangerous", QJsonArray::fromStringList(dangerous)}, {"special", QJsonArray::fromStringList(special)}};
    if (!dangerous.isEmpty())
        observe("MASVS-PRIVACY-1", QString("requests %1 dangerous (run-time) permissions: %2").arg(dangerous.size()).arg(dangerous.join(", ")), manifestFile);
    if (!special.isEmpty())
        observe("MASVS-PRIVACY-1", QString("requests %1 special-access permissions: %2").arg(special.size()).arg(special.join(", ")), manifestFile);
    if (!m.features.isEmpty()) out["features"] = m.features;
    if (!m.libraries.isEmpty()) out["libraries"] = m.libraries;
    if (!m.queriedPackages.isEmpty() || m.queriedIntents > 0)
        out["queries"] = QJsonObject{{"packages", QJsonArray::fromStringList(m.queriedPackages)}, {"intents_and_providers", m.queriedIntents}};
    if (sdkLevel(minSdk, 1) < 24)
        observe("MASVS-CODE-1", QString("minSdkVersion %1: the app installs on Android versions before 7.0 that no longer receive security updates")
                                    .arg(minSdk.isEmpty() ? QString("not declared") : minSdk),
                manifestFile);

    // a component's permission and how strong it is
    const auto permissionStrength = [&](const QString &perm) -> QString {
        if (perm.isEmpty()) return {};
        if (declared.contains(perm)) {
            const QString level = declared[perm];
            return level.contains("signature") ? QString() : "its protectionLevel is " + level + ": any app can obtain it";
        }
        if (perm.startsWith("android.permission.")) return {};
        return "it is not declared by this app: whichever app declares it first decides who holds it";
    };

    // components
    QJsonArray components, deepLinks, exportedNames, fileProviders;
    QString launcher;
    QJsonObject counts;
    int exportedCount = 0, unprotected = 0;
    for (const Component &c : m.components) {
        QJsonObject o{{"type", c.type}, {"name", full(c.name)}, {"line", c.line}};
        bool exported = false;
        QString why;
        const QString explicitExported = res.value(c.exported);
        if (explicitExported == "true" || explicitExported == "false") {
            exported = explicitExported == "true";
            why = "explicit";
        } else if (c.type == "provider") {
            exported = target < 17;
            why = exported ? "default for providers when targetSdk < 17" : "default (not exported)";
        } else if (!c.filters.isEmpty()) {
            if (target < 31) {
                exported = true;
                why = "implicit: it has intent filters and targetSdk < 31";
            } else {
                why = "android:exported is missing on a component with intent filters: targetSdk >= 31 refuses to install it";
            }
        } else {
            why = "default (no intent filters)";
        }
        if (!c.exported.isEmpty() && why == "explicit" && c.exported.startsWith('@')) why += " (" + c.exported + ")";
        o["exported"] = exported;
        o["exported_reason"] = why;
        if (c.enabled == "false") o["enabled"] = false;
        if (!c.permission.isEmpty()) o["permission"] = c.permission;
        if (!c.process.isEmpty()) o["process"] = c.process;
        if (!c.targetActivity.isEmpty()) o["target_activity"] = full(c.targetActivity);
        if (c.type == "provider") {
            o["authorities"] = QJsonArray::fromStringList(c.authorities.split(';', Qt::SkipEmptyParts));
            o["grant_uri_permissions"] = res.value(c.grantUriPermissions) == "true";
            if (!c.readPermission.isEmpty()) o["read_permission"] = c.readPermission;
            if (!c.writePermission.isEmpty()) o["write_permission"] = c.writePermission;
            if (!c.uriGrants.isEmpty()) o["uri_permissions"] = c.uriGrants;
        }
        if (!c.metaData.isEmpty()) o["meta_data"] = c.metaData;
        if (systemBindings().contains(c.permission)) o["binding"] = systemBindings()[c.permission];

        QJsonArray filters;
        bool isLauncher = false;
        for (const IntentFilter &fl : c.filters) {
            QJsonArray data;
            for (const auto &d : fl.data) {
                QJsonObject x;
                for (auto it = d.begin(); it != d.end(); ++it) x[it.key()] = it.value();
                data << x;
            }
            QJsonObject fo{{"actions", QJsonArray::fromStringList(fl.actions)}, {"categories", QJsonArray::fromStringList(fl.categories)}};
            if (!data.isEmpty()) fo["data"] = data;
            if (fl.autoVerify) fo["auto_verify"] = true;
            if (!fl.priority.isEmpty()) fo["priority"] = fl.priority;
            filters << fo;
            if (fl.actions.contains("android.intent.action.MAIN") &&
                (fl.categories.contains("android.intent.category.LAUNCHER") || fl.categories.contains("android.intent.category.LEANBACK_LAUNCHER")))
                isLauncher = true;
            // deep links: VIEW + BROWSABLE; every scheme combines with every host and path of the filter
            if (!fl.actions.contains("android.intent.action.VIEW") || !fl.categories.contains("android.intent.category.BROWSABLE")) continue;
            QStringList schemes, hosts, paths;
            for (const auto &d : fl.data) {
                if (d.contains("scheme") && !schemes.contains(d["scheme"])) schemes << d["scheme"];
                if (d.contains("host")) {
                    const QString h = d["host"] + (d.contains("port") ? ":" + d["port"] : QString());
                    if (!hosts.contains(h)) hosts << h;
                }
                if (d.contains("path")) paths << d["path"];
                if (d.contains("pathPrefix")) paths << d["pathPrefix"] + "*";
                if (d.contains("pathPattern")) paths << d["pathPattern"];
                if (d.contains("pathAdvancedPattern")) paths << d["pathAdvancedPattern"];
                if (d.contains("pathSuffix")) paths << "*" + d["pathSuffix"];
            }
            if (schemes.isEmpty()) continue;
            if (hosts.isEmpty()) hosts << QString();
            if (paths.isEmpty()) paths << QString();
            int made = 0;
            for (const QString &s : schemes)
                for (const QString &h : hosts)
                    for (const QString &p : paths) {
                        if (made++ >= 50) break;
                        const bool web = s == "http" || s == "https";
                        deepLinks << QJsonObject{{"component", full(c.name)}, {"uri", s + "://" + (h.isEmpty() ? (web ? "*" : "") : h) + p},
                                                 {"scheme", s}, {"host", h}, {"path", p}, {"auto_verify", fl.autoVerify},
                                                 {"kind", web ? (fl.autoVerify ? "app-link" : "web-link") : "custom-scheme"}, {"exported", exported}};
                    }
        }
        if (!filters.isEmpty()) o["intent_filters"] = filters;
        if (isLauncher && (c.type == "activity" || c.type == "activity-alias") && launcher.isEmpty()) launcher = full(c.name);
        components << o;
        counts[c.type] = counts[c.type].toInt() + 1;
        if (!exported) continue;
        ++exportedCount;
        exportedNames << full(c.name);

        // observations on what other apps can reach
        const bool providerProtected = c.type == "provider" && !c.readPermission.isEmpty() && !c.writePermission.isEmpty();
        const QString where = QString("%1:%2").arg(manifestFile).arg(c.line);
        const QJsonObject detail{{"component", full(c.name)}, {"type", c.type}, {"exported_reason", why}};
        if (c.permission.isEmpty() && !providerProtected) {
            ++unprotected;
            if (!isLauncher)
                observe("MASVS-PLATFORM-1",
                        QString("%1 %2 is exported without a permission (%3): any app on the device can start or call it").arg(c.type, full(c.name), why),
                        where, detail);
        } else {
            const QString weak = permissionStrength(c.permission);
            if (!weak.isEmpty())
                observe("MASVS-PLATFORM-1", QString("%1 %2 is protected by %3, but %4").arg(c.type, full(c.name), c.permission, weak), where, detail);
        }
        if (c.type == "provider" && res.value(c.grantUriPermissions) == "true")
            observe("MASVS-PLATFORM-1", QString("provider %1 is exported and grants URI permissions").arg(full(c.name)), where, detail);
        if (systemBindings().contains(c.permission))
            observe("MASVS-PRIVACY-1", QString("%1 declares a %2").arg(full(c.name), systemBindings()[c.permission]), where, detail);
    }
    // FileProvider paths: what the app can hand out through content:// URIs
    for (const Component &c : m.components) {
        if (c.type != "provider") continue;
        for (const QJsonValue &v : c.metaData) {
            const QJsonObject md = v.toObject();
            if (md["name"].toString() != "android.support.FILE_PROVIDER_PATHS") continue;
            const QString file = res.file(md["resource"].toString());
            if (file.isEmpty()) continue;
            const QJsonArray paths = parseFileProviderPaths(file, res);
            QStringList broad;
            for (const QJsonValue &pv : paths) {
                const QJsonObject p = pv.toObject();
                const QString path = p["path"].toString();
                if (p["element"].toString() == "root-path" || ((path.isEmpty() || path == "." || path == "/") && p["element"].toString().startsWith("external")))
                    broad << p["element"].toString() + " path=\"" + path + "\"";
            }
            fileProviders << QJsonObject{{"provider", full(c.name)}, {"paths", paths}};
            if (!broad.isEmpty())
                observe("MASVS-PLATFORM-1", QString("FileProvider %1 can share broad locations: %2").arg(full(c.name), broad.join(", ")), res.rel(file),
                        QJsonObject{{"provider", full(c.name)}});
        }
    }
    // deep links: entry points that take data from links any app or web page can send
    QStringList customSchemes, webLinks;
    for (const QJsonValue &v : deepLinks) {
        const QJsonObject d = v.toObject();
        if (!d["exported"].toBool()) continue;
        if (d["kind"].toString() == "custom-scheme" && !customSchemes.contains(d["uri"].toString())) customSchemes << d["uri"].toString();
        if (d["kind"].toString() == "web-link" && !webLinks.contains(d["uri"].toString())) webLinks << d["uri"].toString();
    }
    if (!customSchemes.isEmpty())
        observe("MASVS-PLATFORM-1", "custom URL schemes open the app with data from any app or web page, and another app can claim the same scheme: " +
                                        customSchemes.mid(0, 20).join(", "),
                manifestFile);
    if (!webLinks.isEmpty())
        observe("MASVS-PLATFORM-1", "web links without android:autoVerify are not App Links: the user (or another app) can pick another handler: " +
                                        webLinks.mid(0, 20).join(", "),
                manifestFile);

    counts["exported"] = exportedCount;
    counts["exported_without_permission"] = unprotected;
    counts["deep_links"] = int(deepLinks.size());
    counts["permissions_requested"] = int(requested.size());
    out["components"] = components;
    out["counts"] = counts;
    out["exported"] = exportedNames;
    out["launcher"] = launcher;
    out["deep_links"] = deepLinks;
    if (!fileProviders.isEmpty()) out["file_providers"] = fileProviders;
    if (!m.appMeta.isEmpty()) out["meta_data"] = m.appMeta;
    out["observations"] = observations;
    return out;
}

// --- binary XML, resource tables and DEX string tables -----------------------------------------------------------

namespace {

constexpr quint16 kChunkStringPool = 0x0001, kChunkTable = 0x0002, kChunkXml = 0x0003;
constexpr quint16 kChunkXmlStartNamespace = 0x0100, kChunkXmlStartElement = 0x0102, kChunkXmlEndElement = 0x0103, kChunkXmlCdata = 0x0104,
                  kChunkXmlResourceMap = 0x0180;
constexpr quint16 kChunkTablePackage = 0x0200, kChunkTableType = 0x0201;
constexpr quint32 kNoIndex = 0xFFFFFFFFu;
constexpr quint32 kMaxPoolStrings = 2000000;
constexpr int kMaxWarnings = 200;

// Res_value data types
constexpr quint8 kTypeNull = 0x00, kTypeReference = 0x01, kTypeAttribute = 0x02, kTypeString = 0x03, kTypeFloat = 0x04, kTypeDimension = 0x05,
                 kTypeFraction = 0x06, kTypeDynamicReference = 0x07, kTypeDynamicAttribute = 0x08, kTypeIntDec = 0x10, kTypeIntHex = 0x11,
                 kTypeIntBoolean = 0x12, kTypeColorFirst = 0x1c, kTypeColorLast = 0x1f;

void warn(QStringList &w, const QString &text) {
    if (w.size() < kMaxWarnings) w << text;
    else if (w.size() == kMaxWarnings) w << "more warnings not listed";
}

// A chunk of Android's resource formats (ResChunk_header): type, header size, total size
struct Chunk {
    qsizetype at = 0;
    quint16 type = 0, headerSize = 0;
    quint32 size = 0;
    qsizetype end() const { return at + qsizetype(size); }
    qsizetype body() const { return at + qsizetype(headerSize); }
};

// The chunk whose header starts at `at`; all of it has to lie within [at, limit). Throws Error otherwise.
Chunk chunkAt(const QByteArray &b, qsizetype at, qsizetype limit, const QString &what) {
    if (at < 0 || limit > b.size() || at > limit || limit - at < 8)
        throw Error(QString("%1: a chunk header at byte %2 runs past its container").arg(what).arg(at));
    Chunk c;
    c.at = at;
    c.type = le16(b.constData() + at);
    c.headerSize = le16(b.constData() + at + 2);
    c.size = le32(b.constData() + at + 4);
    if (c.headerSize < 8 || c.size < c.headerSize || qint64(c.size) > qint64(limit - at))
        throw Error(QString("%1: the chunk at byte %2 (type 0x%3) has an impossible size (header %4 bytes, size %5, %6 bytes left)")
                        .arg(what)
                        .arg(at)
                        .arg(c.type, 4, 16, QChar('0'))
                        .arg(c.headerSize)
                        .arg(c.size)
                        .arg(limit - at));
    return c;
}

struct StringPool {
    QStringList strings;
    int damaged = 0;   // strings whose offset or length lies outside the pool: read as ""
    int shared = 0;    // strings past the pool's own size in all (offsets that reuse the same bytes): read as ""
    QString at(quint32 i) const { return i < quint32(strings.size()) ? strings.at(qsizetype(i)) : QString(); }
    bool has(quint32 i) const { return i < quint32(strings.size()); }
};

// ResStringPool: UTF-8 or UTF-16 strings by index
StringPool readStringPool(const QByteArray &b, const Chunk &c, const QString &what) {
    if (c.type != kChunkStringPool || c.headerSize < 28) throw Error(QString("%1: no string pool at byte %2").arg(what).arg(c.at));
    const char *h = b.constData() + c.at;
    const quint32 count = le32(h + 8), styles = le32(h + 12), flags = le32(h + 16), stringsStart = le32(h + 20);
    if (count > kMaxPoolStrings) throw Error(QString("%1: a string pool of %2 strings (more than %3)").arg(what).arg(count).arg(kMaxPoolStrings));
    if (quint64(c.headerSize) + 4ull * count + 4ull * styles > c.size) throw Error(QString("%1: the string pool's offsets run past it").arg(what));
    const bool utf8 = flags & (1u << 8);
    const qsizetype end = c.end();
    StringPool p;
    p.strings.reserve(qsizetype(count));
    // Packagers store each string once, so the strings take no more bytes than the pool holds. Offsets that all point
    // at the same long string would make a small pool take gigabytes once decoded: past twice the pool's size (and a
    // little room), strings are read as "" and counted.
    qint64 budget = 2 * qint64(c.size) + (1 << 20);
    const auto len8 = [&b, end](qsizetype &pos, quint32 &n) {
        if (pos >= end) return false;
        const uchar b0 = uchar(b[pos++]);
        if (!(b0 & 0x80)) {
            n = b0;
            return true;
        }
        if (pos >= end) return false;
        n = (quint32(b0 & 0x7f) << 8) | uchar(b[pos++]);
        return true;
    };
    for (quint32 i = 0; i < count; ++i) {
        const quint64 at = quint64(c.at) + stringsStart + le32(h + c.headerSize + 4 * i);
        QString s;
        bool ok = false;
        if (stringsStart <= c.size && at < quint64(end)) {
            qsizetype pos = qsizetype(at);
            if (utf8) {
                quint32 chars = 0, bytes = 0;
                if (len8(pos, chars) && len8(pos, bytes) && qint64(bytes) <= qint64(end - pos)) {
                    if ((budget -= qint64(bytes)) < 0) {
                        ++p.shared;
                        p.strings << QString();
                        continue;
                    }
                    s = QString::fromUtf8(b.constData() + pos, qsizetype(bytes));
                    ok = true;
                }
            } else if (end - pos >= 2) {
                quint32 n = le16(b.constData() + pos);
                pos += 2;
                bool sized = true;
                if (n & 0x8000) {
                    if (end - pos < 2) sized = false;
                    else {
                        n = ((n & 0x7fffu) << 16) | le16(b.constData() + pos);
                        pos += 2;
                    }
                }
                if (sized && qint64(n) * 2 <= qint64(end - pos)) {
                    if ((budget -= 2 * qint64(n)) < 0) {
                        ++p.shared;
                        p.strings << QString();
                        continue;
                    }
                    s.resize(qsizetype(n));
                    for (quint32 k = 0; k < n; ++k) s[qsizetype(k)] = QChar(le16(b.constData() + pos + 2 * qsizetype(k)));
                    ok = true;
                }
            }
        }
        if (!ok) ++p.damaged;
        p.strings << s;
    }
    return p;
}

void poolWarnings(const StringPool &p, const QString &what, QStringList &warnings) {
    if (p.damaged) warn(warnings, QString("%1 strings of %2 lie outside it (read as empty)").arg(p.damaged).arg(what));
    if (p.shared) warn(warnings, QString("%1 strings of %2 reuse its bytes past twice its size (read as empty)").arg(p.shared).arg(what));
}

// Res_value's complex unit (dimensions and fractions): a 24-bit mantissa and a radix
double complexValue(quint32 data) {
    static const double radix[4] = {1.0 / (1 << 8), 1.0 / (1 << 15), 1.0 / (1 << 23), 1.0 / 2147483648.0};
    return double(qint32(data & 0xffffff00u)) * radix[(data >> 4) & 3];
}

// android:protectionLevel as the manifest writes it (signature|privileged)
QString protectionLevelName(quint32 v) {
    static const char *base[] = {"normal", "dangerous", "signature", "signatureOrSystem", "internal"};
    static const std::pair<quint32, const char *> flags[] = {{0x10, "privileged"}, {0x20, "development"}, {0x40, "appop"}, {0x80, "pre23"},
                                                             {0x100, "installer"}, {0x200, "verifier"}, {0x400, "preinstalled"}, {0x800, "setup"},
                                                             {0x1000, "instant"}, {0x2000, "runtime"}, {0x4000, "oem"}, {0x8000, "vendorPrivileged"}};
    QStringList parts;
    const quint32 b = v & 0xf;
    parts << (b < 5 ? QString::fromLatin1(base[b]) : QString("0x%1").arg(b, 0, 16));
    quint32 rest = v & ~0xfu;
    for (const auto &[bit, name] : flags)
        if (rest & bit) {
            parts << QString::fromLatin1(name);
            rest &= ~bit;
        }
    if (rest) parts << QString("0x%1").arg(rest, 0, 16);
    return parts.join('|');
}

// A Res_value as text. attrId: the attribute it belongs to (0 when none), for values whose meaning depends on it.
QString valueText(quint8 type, quint32 data, const StringPool &pool, const ResourceTable &table, quint32 attrId = 0) {
    const auto hex8 = [](quint32 v) { return QString("0x%1").arg(v, 8, 16, QChar('0')); };
    switch (type) {
    case kTypeNull: return {};
    case kTypeReference:
    case kTypeDynamicReference: {
        if (data == 0) return QStringLiteral("@null");
        const QString named = table.reference(data);
        if (!named.isEmpty()) return named;
        return (data >> 24 == 0x01 ? QStringLiteral("@android:") : QStringLiteral("@")) + hex8(data);
    }
    case kTypeAttribute:
    case kTypeDynamicAttribute: return (data >> 24 == 0x01 ? QStringLiteral("?android:") : QStringLiteral("?")) + hex8(data);
    case kTypeString: return pool.at(data);
    case kTypeFloat: {
        float f = 0;
        std::memcpy(&f, &data, sizeof f);
        return QString::number(double(f), 'g', 9);
    }
    case kTypeDimension: {
        static const char *units[] = {"px", "dip", "sp", "pt", "in", "mm"};
        const quint32 u = data & 0xf;
        return QString::number(complexValue(data), 'g', 9) + (u < 6 ? QString::fromLatin1(units[u]) : QString());
    }
    case kTypeFraction: return QString::number(complexValue(data) * 100, 'g', 9) + ((data & 0xf) == 1 ? "%p" : "%");
    case kTypeIntDec: return QString::number(qint32(data));
    case kTypeIntHex: return attrId == 0x01010009 ? protectionLevelName(data) : QString("0x%1").arg(data, 0, 16);
    case kTypeIntBoolean: return data ? QStringLiteral("true") : QStringLiteral("false");
    default:
        if (type >= kTypeColorFirst && type <= kTypeColorLast) return QString("#%1").arg(data, 8, 16, QChar('0'));
        return QString("0x%1").arg(data, 0, 16);
    }
}

// The framework attributes Android reads from a manifest and the files it names, by resource id (android.R.attr)
const QHash<quint32, QString> &androidAttributes() {
    static const QHash<quint32, QString> h{
        {0x01010000, "theme"}, {0x01010001, "label"}, {0x01010002, "icon"}, {0x01010003, "name"}, {0x01010005, "allowClearUserData"},
        {0x01010006, "permission"}, {0x01010007, "readPermission"}, {0x01010008, "writePermission"}, {0x01010009, "protectionLevel"},
        {0x0101000b, "sharedUserId"}, {0x0101000e, "enabled"}, {0x0101000f, "debuggable"}, {0x01010010, "exported"}, {0x01010011, "process"},
        {0x01010018, "authorities"}, {0x0101001b, "grantUriPermissions"}, {0x0101001c, "priority"}, {0x01010024, "value"},
        {0x01010025, "resource"}, {0x01010026, "mimeType"}, {0x01010027, "scheme"}, {0x01010028, "host"}, {0x01010029, "port"},
        {0x0101002a, "path"}, {0x0101002b, "pathPrefix"}, {0x0101002c, "pathPattern"}, {0x01010202, "targetActivity"},
        {0x0101020c, "minSdkVersion"}, {0x0101021b, "versionCode"}, {0x0101021c, "versionName"}, {0x01010270, "targetSdkVersion"},
        {0x01010271, "maxSdkVersion"}, {0x01010272, "testOnly"}, {0x01010280, "allowBackup"}, {0x0101028e, "required"},
        {0x010102b7, "installLocation"}, {0x010104ea, "extractNativeLibs"}, {0x010104eb, "fullBackupContent"},
        {0x010104ec, "usesCleartextTraffic"}, {0x010104ee, "autoVerify"}, {0x01010527, "networkSecurityConfig"}, {0x0101052c, "roundIcon"},
        {0x01010572, "compileSdkVersion"}, {0x01010573, "compileSdkVersionCodename"}, {0x0101057a, "appComponentFactory"},
        {0x0101058e, "usesNonSdkApi"}, {0x0101059a, "hasFragileUserData"}, {0x01010603, "requestLegacyExternalStorage"},
        {0x0101061e, "pathSuffix"}, {0x01010620, "pathAdvancedPattern"}, {0x0101063e, "dataExtractionRules"},
    };
    return h;
}

bool xmlNameOk(const QString &n) {
    static const QRegularExpression re("^[A-Za-z_][A-Za-z0-9_.-]{0,199}$");
    return re.match(n).hasMatch();
}

// Text for XML: markup escaped, and what XML 1.0 cannot hold (control characters, lone surrogates) as U+FFFD
QString xmlEscaped(const QString &s, bool attribute, int *replaced) {
    QString o;
    o.reserve(s.size() + 8);
    for (qsizetype i = 0; i < s.size(); ++i) {
        const QChar ch = s[i];
        const char16_t u = ch.unicode();
        if (ch.isHighSurrogate() && i + 1 < s.size() && s[i + 1].isLowSurrogate()) {
            o += ch;
            o += s[++i];
        } else if (ch.isSurrogate() || (u < 0x20 && u != '\t' && u != '\n' && u != '\r') || u == 0xfffe || u == 0xffff) {
            o += QChar(0xfffd);
            ++*replaced;
        } else if (u == '&') o += QStringLiteral("&amp;");
        else if (u == '<') o += QStringLiteral("&lt;");
        else if (u == '>') o += QStringLiteral("&gt;");
        else if (attribute && u == '"') o += QStringLiteral("&quot;");
        else if (attribute && u == '\n') o += QStringLiteral("&#10;");
        else if (attribute && u == '\r') o += QStringLiteral("&#13;");
        else if (attribute && u == '\t') o += QStringLiteral("&#9;");
        else o += ch;
    }
    return o;
}

QString configQualifier(const QByteArray &b, qsizetype at, quint32 size) {
    // ResTable_config: size, mcc, mnc, language[2], country[2], orientation, touchscreen, density, keyboard, navigation,
    // inputFlags, pad, screenWidth, screenHeight, sdkVersion, minorVersion, screenLayout, uiMode, ...
    bool any = false;
    for (quint32 i = 4; i < size; ++i) any |= b[at + qsizetype(i)] != 0;
    if (!any) return {};
    QStringList parts;
    const auto lower = [](char c) { return c >= 'a' && c <= 'z'; };
    const auto upper = [](char c) { return c >= 'A' && c <= 'Z'; };
    if (size >= 12) {
        const char l0 = b[at + 8], l1 = b[at + 9], c0 = b[at + 10], c1 = b[at + 11];
        if (lower(l0) && lower(l1)) {
            parts << QString(QChar::fromLatin1(l0)) + QChar::fromLatin1(l1);
            if (upper(c0) && upper(c1)) parts << QStringLiteral("r") + QChar::fromLatin1(c0) + QChar::fromLatin1(c1);
        }
    }
    if (size >= 30 && (uchar(b[at + 29]) & 0x30) == 0x20) parts << "night";
    if (size >= 16) {
        const quint16 density = le16(b.constData() + at + 14);
        static const QHash<quint16, QString> named{{120, "ldpi"}, {160, "mdpi"}, {213, "tvdpi"}, {240, "hdpi"}, {320, "xhdpi"},
                                                   {480, "xxhdpi"}, {640, "xxxhdpi"}, {0xfffe, "anydpi"}, {0xffff, "nodpi"}};
        if (density) parts << named.value(density, QString::number(density) + "dpi");
    }
    if (size >= 26) {
        const quint16 sdk = le16(b.constData() + at + 24);
        if (sdk) parts << "v" + QString::number(sdk);
    }
    return parts.isEmpty() ? QStringLiteral("other") : parts.join('-');
}

// What the table holds before references are named: the data type and value of each entry (or of each bag item)
struct RawValue {
    quint32 id = 0;
    QString type, key, config;
    bool bag = false;
    quint8 dataType = 0;
    quint32 data = 0;
    QList<std::pair<quint8, quint32>> items;
};

void readTypeChunk(const QByteArray &b, const Chunk &c, quint32 pkgId, const StringPool &types, const StringPool &keys, quint32 typeIdOffset,
                   QList<RawValue> &raw, QStringList &warnings, qint64 &budget) {
    if (c.headerSize < 24) {
        warn(warnings, QString("a type chunk at byte %1 has a header of %2 bytes: skipped").arg(c.at).arg(c.headerSize));
        return;
    }
    const char *h = b.constData() + c.at;
    const quint8 typeId = uchar(h[8]), flags = uchar(h[9]);
    const quint32 count = le32(h + 12), entriesStart = le32(h + 16);
    const quint32 cfgSize = std::min<quint32>(le32(h + 20), quint32(c.headerSize) - 20);
    if (typeId == 0 || typeId <= typeIdOffset || count > 0x10000 || entriesStart < c.headerSize || entriesStart > c.size) {
        warn(warnings, QString("a type chunk at byte %1 is malformed (type %2, %3 entries): skipped").arg(c.at).arg(typeId).arg(count));
        return;
    }
    QString typeName = types.at(typeId - 1 - typeIdOffset);
    static const QRegularExpression typeRe("^[a-z][a-z0-9]{0,63}$");
    if (!typeRe.match(typeName).hasMatch()) typeName = QString("type%1").arg(typeId);
    const QString config = configQualifier(b, c.at + 20, cfgSize);
    const bool sparse = flags & 0x01, offset16 = flags & 0x02;
    const quint32 width = sparse ? 4 : offset16 ? 2 : 4;
    if (quint64(c.headerSize) + quint64(width) * count > entriesStart) {
        warn(warnings, QString("the entry offsets of a type chunk at byte %1 run into its entries: skipped").arg(c.at));
        return;
    }
    const qsizetype offsets = c.body(), entries = c.at + qsizetype(entriesStart), end = c.end();
    for (quint32 i = 0; i < count; ++i) {
        if (--budget < 0) return;
        quint32 index = i, offset = 0;
        if (sparse) {
            index = le16(b.constData() + offsets + 4 * qsizetype(i));
            offset = quint32(le16(b.constData() + offsets + 4 * qsizetype(i) + 2)) * 4;
        } else if (offset16) {
            const quint16 o = le16(b.constData() + offsets + 2 * qsizetype(i));
            if (o == 0xffff) continue;
            offset = quint32(o) * 4;
        } else {
            offset = le32(b.constData() + offsets + 4 * qsizetype(i));
            if (offset == kNoIndex) continue;
        }
        const qint64 e = qint64(entries) + offset;
        if (e + 8 > end) {
            warn(warnings, QString("an entry of type %1 lies outside its chunk: skipped").arg(typeName));
            continue;
        }
        const quint16 entrySize = le16(b.constData() + e), entryFlags = le16(b.constData() + e + 2);
        RawValue v;
        v.id = (pkgId << 24) | (quint32(typeId) << 16) | (index & 0xffff);
        v.type = typeName;
        v.config = config;
        quint32 key = 0;
        if (entryFlags & 0x0008) {   // compact: key, flags (type in the high byte), data
            key = entrySize;
            v.dataType = quint8(entryFlags >> 8);
            v.data = le32(b.constData() + e + 4);
        } else {
            key = le32(b.constData() + e + 4);
            if (entryFlags & 0x0001) {   // a bag: parent, count, then name + Res_value pairs
                if (entrySize < 16 || e + 16 > end) continue;
                v.bag = true;
                const quint32 n = std::min<quint32>(le32(b.constData() + e + 12), 4096);
                qint64 m = e + entrySize;
                for (quint32 k = 0; k < n && m + 12 <= end; ++k, m += 12) v.items << std::pair{quint8(b[m + 7]), le32(b.constData() + m + 8)};
            } else {
                const qint64 val = e + entrySize;
                if (entrySize < 8 || val + 8 > end) continue;
                v.dataType = quint8(b[val + 3]);
                v.data = le32(b.constData() + val + 4);
            }
        }
        v.key = keys.at(key);
        raw << v;
    }
}

} // namespace

QString ResourceTable::reference(quint32 id) const {
    const auto it = preferred.find(id);
    if (it == preferred.end()) return {};
    const ResourceValue &v = values.at(it.value());
    return "@" + v.type + "/" + v.name;
}

ResourceTable readResourceTable(const QByteArray &b) {
    ResourceTable t;
    const Chunk top = chunkAt(b, 0, b.size(), "resources.arsc");
    if (top.type != kChunkTable || top.headerSize < 12)
        throw Error(QString("resources.arsc is not a resource table (its first chunk has type 0x%1)").arg(top.type, 4, 16, QChar('0')));
    if (top.end() < b.size()) warn(t.warnings, QString("%1 bytes follow the resource table").arg(b.size() - top.end()));
    StringPool global;
    bool haveGlobal = false;
    QList<RawValue> raw;
    qint64 budget = 1000000;   // entries read in all (a large app has a few hundred thousand, with its translations)
    int packages = 0;
    for (qsizetype pos = top.body(); pos < top.end();) {
        const Chunk c = chunkAt(b, pos, top.end(), "resources.arsc");
        pos = c.end();
        if (c.type == kChunkStringPool && !haveGlobal) {
            global = readStringPool(b, c, "resources.arsc");
            haveGlobal = true;
            poolWarnings(global, "the value pool", t.warnings);
        } else if (c.type == kChunkTablePackage) {
            if (++packages > 8) {
                warn(t.warnings, "more than 8 packages: the rest were not read");
                continue;
            }
            if (c.headerSize < 284) {
                warn(t.warnings, QString("a package header of %1 bytes: skipped").arg(c.headerSize));
                continue;
            }
            const char *h = b.constData() + c.at;
            const quint32 pkgId = le32(h + 8);
            QString name;
            for (int k = 0; k < 128; ++k) {
                const quint16 ch = le16(h + 12 + 2 * k);
                if (!ch) break;
                name += QChar(ch);
            }
            const quint32 typeStrings = le32(h + 268), keyStrings = le32(h + 276);
            const quint32 typeIdOffset = c.headerSize >= 288 ? le32(h + 284) : 0;
            if (pkgId > 0xff || typeStrings < c.headerSize || keyStrings < c.headerSize || typeStrings >= c.size || keyStrings >= c.size) {
                warn(t.warnings, QString("package %1 (id 0x%2) is malformed: skipped").arg(name).arg(pkgId, 0, 16));
                continue;
            }
            const StringPool types = readStringPool(b, chunkAt(b, c.at + typeStrings, c.end(), "resources.arsc types"), "resources.arsc types");
            const StringPool keys = readStringPool(b, chunkAt(b, c.at + keyStrings, c.end(), "resources.arsc keys"), "resources.arsc keys");
            poolWarnings(types, "the type names of package " + name, t.warnings);
            poolWarnings(keys, "the resource names of package " + name, t.warnings);
            if (t.packageName.isEmpty()) {
                t.packageId = pkgId;
                t.packageName = name;
            }
            for (qsizetype p = c.body(); p < c.end();) {
                const Chunk tc = chunkAt(b, p, c.end(), "resources.arsc package " + name);
                p = tc.end();
                if (tc.type == kChunkTableType) readTypeChunk(b, tc, pkgId, types, keys, typeIdOffset, raw, t.warnings, budget);
            }
            if (budget < 0) warn(t.warnings, "more than 1000000 entries: the rest were not read");
        }
    }
    if (!haveGlobal) throw Error("resources.arsc has no value string pool");

    // names: usable ones as they are; one shared by several ids (an obfuscated table) or unusable gets the id with it
    static const QRegularExpression nameRe("^[A-Za-z0-9_.]{1,200}$");
    QHash<QString, QSet<quint32>> idsOf;
    for (const RawValue &v : std::as_const(raw)) idsOf[v.type + "/" + v.key].insert(v.id);
    const auto nameOf = [&](const RawValue &v) {
        const QString hex = QString("0x%1").arg(v.id, 8, 16, QChar('0'));
        if (!nameRe.match(v.key).hasMatch() || v.key.startsWith('.')) return hex;
        return idsOf[v.type + "/" + v.key].size() > 1 ? v.key + "_" + hex : v.key;
    };
    t.values.reserve(raw.size());
    for (const RawValue &v : std::as_const(raw)) {
        ResourceValue r;
        r.id = v.id;
        r.type = v.type;
        r.name = nameOf(v);
        r.config = v.config;
        r.bag = v.bag;
        const int index = int(t.values.size());
        t.values << r;
        const auto it = t.preferred.find(v.id);
        if (it == t.preferred.end() || (!t.values.at(it.value()).config.isEmpty() && v.config.isEmpty())) t.preferred.insert(v.id, index);
    }
    // values, now that every id the table defines has a name
    for (qsizetype i = 0; i < raw.size(); ++i) {
        const RawValue &v = raw.at(i);
        ResourceValue &r = t.values[i];
        if (v.bag) {
            for (const auto &[type, data] : v.items)
                if (r.items.size() < 1000) r.items << valueText(type, data, global, t);
        } else {
            r.isString = v.dataType == kTypeString;
            r.value = valueText(v.dataType, v.data, global, t);
        }
    }
    return t;
}

QString binaryXmlToText(const QByteArray &b, const ResourceTable &table, QStringList *warningsOut) {
    QStringList warnings;
    const Chunk top = chunkAt(b, 0, b.size(), "binary XML");
    if (top.type != kChunkXml)
        throw Error(QString("not binary XML (its first chunk has type 0x%1; binary XML starts with 0x0003)").arg(top.type, 4, 16, QChar('0')));
    if (top.end() < b.size()) warn(warnings, QString("%1 bytes follow the XML document").arg(b.size() - top.end()));

    StringPool pool;
    bool havePool = false;
    QList<quint32> resourceIds;
    // One prefix per namespace for the whole document, declared on each element where it is used and not already in
    // scope, so the text is well-formed however the binary document declared (or did not declare) its namespaces
    QHash<QString, QString> prefixOf{{kAndroidNs, QStringLiteral("android")}, {kUnreadNs, QStringLiteral("unread")}};
    QHash<QString, QString> uriOf{{QStringLiteral("android"), kAndroidNs}, {QStringLiteral("unread"), kUnreadNs}};
    QHash<QString, int> inScope;                  // prefix -> how many open elements declare it
    QList<std::pair<QString, QString>> pending;   // namespaces declared before the next element: prefix, uri
    struct Open {
        QString name;
        bool children = false;
        QStringList declared;
    };
    QList<Open> stack;
    QString out = QStringLiteral("<?xml version=\"1.0\" encoding=\"utf-8\"?>");
    int elements = 0, replaced = 0, unknownChunks = 0;
    bool root = false, rootClosed = false;
    const auto prefixFor = [&](const QString &uri, const QString &wanted) {
        const auto it = prefixOf.find(uri);
        if (it != prefixOf.end()) return it.value();
        QString p = wanted;
        if (!xmlNameOk(p) || p.contains('.') || p.startsWith("xml", Qt::CaseInsensitive) || uriOf.contains(p)) {
            int n = int(prefixOf.size());
            do p = QString("ns%1").arg(n++);
            while (uriOf.contains(p));
        }
        prefixOf.insert(uri, p);
        uriOf.insert(p, uri);
        return p;
    };
    // the names this reader gives framework attributes: another id under one of them is not that attribute
    static const QSet<QString> knownNames = [] {
        QSet<QString> s;
        for (const QString &n : androidAttributes()) s.insert(n);
        return s;
    }();

    for (qsizetype pos = top.body(); pos < top.end();) {
        const Chunk c = chunkAt(b, pos, top.end(), "binary XML");
        pos = c.end();
        const char *h = b.constData() + c.at;
        if (c.type == kChunkStringPool) {
            if (havePool) {
                warn(warnings, "a second string pool (ignored)");
                continue;
            }
            pool = readStringPool(b, c, "binary XML");
            havePool = true;
            poolWarnings(pool, "the string pool", warnings);
        } else if (c.type == kChunkXmlResourceMap) {
            const quint32 n = std::min<quint32>((c.size - c.headerSize) / 4, 65536);
            for (quint32 i = 0; i < n; ++i) resourceIds << le32(h + c.headerSize + 4 * i);
        } else if (c.type == kChunkXmlStartNamespace) {
            if (c.size < quint32(c.headerSize) + 8) throw Error("binary XML: a namespace chunk is too short");
            pending << std::pair{pool.at(le32(h + c.headerSize)), pool.at(le32(h + c.headerSize + 4))};
        } else if (c.type == kChunkXmlStartElement) {
            if (!havePool) throw Error("binary XML: an element before the string pool");
            if (c.size < quint32(c.headerSize) + 20) throw Error("binary XML: an element chunk is too short");
            if (rootClosed) warn(warnings, "elements after the root element (kept)");
            if (++elements > 200000) throw Error("binary XML: more than 200000 elements");
            if (stack.size() >= 256) throw Error("binary XML: elements nested more than 256 deep");
            const char *x = h + c.headerSize;
            QString name = pool.at(le32(x + 4));
            if (!xmlNameOk(name)) {
                warn(warnings, "an element named \"" + name.left(80) + "\", not a valid XML name: written as x-invalid-name");
                name = QStringLiteral("x-invalid-name");
            }
            const quint16 attrStart = le16(x + 8), attrSize = le16(x + 10), attrCount = le16(x + 12);
            const qint64 base = qint64(c.headerSize) + attrStart;
            if (attrCount > 0 && (attrSize < 20 || base + qint64(attrSize) * attrCount > qint64(c.size)))
                throw Error(QString("binary XML: the attributes of <%1> run past their chunk").arg(name));
            QStringList used;   // prefixes this element needs in scope
            if (!root) used << QStringLiteral("android");
            for (const auto &[prefix, uri] : std::as_const(pending))
                if (!uri.isEmpty()) used << prefixFor(uri, prefix);
            pending.clear();

            // Android reads attributes that have a resource id by that id, through the typed value, and the others by
            // name (package on <manifest>), through the raw string when there is one. The text says what Android
            // reads: an attribute is android:<name> only when its id is that attribute's id, and one Android does
            // not read as an android attribute (no framework id, or another id under a known name) is written as
            // unread:<name>, which no parser of the text takes for the real one.
            struct Attr {
                QString qname, value;
                int rank = 0;   // 2: a framework id this reader names; 1: others Android reads; 0: written as unread:
            };
            QList<Attr> attrs;
            QHash<QString, int> byName;
            for (quint16 k = 0; k < attrCount; ++k) {
                const char *a = h + base + qint64(attrSize) * k;
                const quint32 ns = le32(a), nameIndex = le32(a + 4), raw = le32(a + 8);
                const quint8 type = quint8(a[15]);
                const quint32 data = le32(a + 16);
                const QString given = pool.at(nameIndex);
                const QString uri = ns == kNoIndex ? QString() : pool.at(ns);
                const quint32 rid = nameIndex < quint32(resourceIds.size()) ? resourceIds.at(qsizetype(nameIndex)) : 0;
                QString local = given;
                if (!xmlNameOk(local)) {
                    warn(warnings, QString("<%1>: an attribute named \"%2\", not a valid XML name: written as x-invalid-name").arg(name, given.left(80)));
                    local = QStringLiteral("x-invalid-name");
                }
                Attr at;
                const auto known = androidAttributes().find(rid);
                if (known != androidAttributes().end()) {
                    at.qname = "android:" + known.value();
                    at.rank = 2;
                    if (uri != kAndroidNs)
                        warn(warnings, QString("<%1>: the attribute \"%2\" is not in the android namespace but has the id of android:%3, which "
                                               "is how Android reads it")
                                           .arg(name, given.left(80), known.value()));
                    else if (given != known.value())
                        warn(warnings, QString("<%1>: the attribute named \"%2\" has the id of android:%3, which is how Android reads it")
                                           .arg(name, given.left(80), known.value()));
                } else if (rid >> 24 == 0x01) {
                    // a framework attribute this reader does not name: its own name, unless that is the name of
                    // another one, which Android would not take it for
                    if (knownNames.contains(local)) {
                        at.qname = "unread:" + local;
                        warn(warnings, QString("<%1>: the attribute named \"%2\" has the id 0x%3, not android:%2's: Android does not read it "
                                               "as android:%2 (written as unread:%2)")
                                           .arg(name, local)
                                           .arg(rid, 8, 16, QChar('0')));
                    } else {
                        at.qname = "android:" + local;
                        at.rank = 1;
                    }
                } else if (uri == kAndroidNs) {
                    at.qname = "unread:" + local;
                    warn(warnings, QString("<%1>: android:%2 has no framework resource id, so Android does not read it (written as unread:%2)")
                                       .arg(name, local));
                } else {
                    at.qname = uri.isEmpty() ? local : prefixFor(uri, QString()) + ":" + local;
                    at.rank = 1;
                }
                // read by id (TypedArray): the typed value; by name (no id): the raw string when there is one
                at.value = rid == 0 && raw != kNoIndex && pool.has(raw) ? pool.at(raw) : valueText(type, data, pool, table, rid);
                const auto dup = byName.find(at.qname);
                if (dup == byName.end()) {
                    byName.insert(at.qname, int(attrs.size()));
                    attrs << at;
                } else if (at.rank > attrs[dup.value()].rank) {
                    warn(warnings, QString("<%1>: %2 appears more than once; the one Android reads (by its id) is kept").arg(name, at.qname));
                    attrs[dup.value()] = at;
                } else {
                    warn(warnings, QString("<%1>: %2 appears more than once; the first one is kept").arg(name, at.qname));
                }
            }
            for (const Attr &at : std::as_const(attrs))
                if (at.qname.contains(':')) used << at.qname.section(':', 0, 0);
            Open open;
            open.name = name;
            QString declare;
            for (const QString &prefix : std::as_const(used)) {
                if (inScope.value(prefix) > 0 || open.declared.contains(prefix)) continue;
                declare += " xmlns:" + prefix + "=\"" + xmlEscaped(uriOf.value(prefix), true, &replaced) + "\"";
                open.declared << prefix;
            }
            for (const QString &prefix : std::as_const(open.declared)) ++inScope[prefix];
            QString attrText;
            for (const Attr &at : std::as_const(attrs)) attrText += " " + at.qname + "=\"" + xmlEscaped(at.value, true, &replaced) + "\"";
            if (!stack.isEmpty()) stack.last().children = true;
            out += "\n" + QString(stack.size() * 2, ' ') + "<" + name + declare + attrText + ">";
            stack << open;
            root = true;
        } else if (c.type == kChunkXmlEndElement) {
            if (stack.isEmpty()) {
                warn(warnings, "an element ends that never started (ignored)");
                continue;
            }
            if (c.size >= quint32(c.headerSize) + 8) {
                const QString ended = pool.at(le32(h + c.headerSize + 4));
                if (ended != stack.last().name && xmlNameOk(ended)) warn(warnings, "<" + stack.last().name + "> ends as </" + ended + ">");
            }
            const Open o = stack.takeLast();
            for (const QString &prefix : o.declared) --inScope[prefix];
            if (o.children) out += "\n" + QString(stack.size() * 2, ' ');
            out += "</" + o.name + ">";
            if (stack.isEmpty()) rootClosed = true;
        } else if (c.type == kChunkXmlCdata) {
            if (c.size < quint32(c.headerSize) + 4 || stack.isEmpty()) continue;
            out += xmlEscaped(pool.at(le32(h + c.headerSize)), false, &replaced);
        } else if (c.type != 0x0101) {   // the end of a namespace says nothing
            ++unknownChunks;
        }
        if (out.size() > (64 << 20)) throw Error("binary XML: the text form is larger than 64 MiB");
    }
    if (!root) throw Error("binary XML without any element");
    if (!stack.isEmpty()) warn(warnings, QString("%1 elements were not closed").arg(stack.size()));
    while (!stack.isEmpty()) {
        const Open o = stack.takeLast();
        out += (o.children ? "\n" + QString(stack.size() * 2, ' ') : QString()) + "</" + o.name + ">";
    }
    if (replaced) warn(warnings, QString("%1 characters XML cannot hold were written as U+FFFD").arg(replaced));
    if (unknownChunks) warn(warnings, QString("%1 chunks of unknown types were skipped").arg(unknownChunks));
    if (warningsOut) *warningsOut += warnings;
    return out + "\n";
}

QStringList dexStrings(const QByteArray &dex, QStringList *warnings) {
    if (dex.size() < 112 || !dex.startsWith("dex\n") || dex[7] != '\0') throw Error("not a DEX file (no DEX header)");
    const quint32 count = le32(dex.constData() + 56), off = le32(dex.constData() + 60);
    const quint64 size = quint64(dex.size());
    if (count > 0 && (off < 112 || quint64(off) + 4ull * count > size))
        throw Error(QString("the DEX string table (%1 strings at offset %2) runs past the end of the file").arg(count).arg(off));
    QStringList out;
    out.reserve(qsizetype(count));
    int bad = 0, shared = 0;
    // string_data items do not overlap in a DEX a compiler wrote: every offset pointing at one long string would
    // make a small file take gigabytes once decoded. Past twice the file's size in all, strings are read as "".
    qint64 budget = 2 * qint64(size) + (1 << 20);
    const auto *d = reinterpret_cast<const uchar *>(dex.constData());
    for (quint32 i = 0; i < count; ++i) {
        quint64 p = le32(dex.constData() + off + 4ull * i);
        // uleb128 length in UTF-16 units (not needed: the string ends at its NUL), then MUTF-8
        int k = 0;
        while (k < 5 && p < size && (d[p] & 0x80)) {
            ++p;
            ++k;
        }
        if (k == 5 || p >= size) {
            ++bad;
            out << QString();
            continue;
        }
        ++p;
        if (budget <= 0) {
            ++shared;
            out << QString();
            continue;
        }
        QString s;
        while (p < size && d[p] != 0 && s.size() < (1 << 20) && --budget >= 0) {
            const uchar c0 = d[p];
            if (c0 < 0x80) {
                s += QChar(c0);
                p += 1;
            } else if ((c0 & 0xe0) == 0xc0 && p + 1 < size && (d[p + 1] & 0xc0) == 0x80) {
                s += QChar(char16_t(((c0 & 0x1f) << 6) | (d[p + 1] & 0x3f)));
                p += 2;
            } else if ((c0 & 0xf0) == 0xe0 && p + 2 < size && (d[p + 1] & 0xc0) == 0x80 && (d[p + 2] & 0xc0) == 0x80) {
                // surrogate halves come one by one (MUTF-8 encodes them separately): they pair up in the QString
                s += QChar(char16_t(((c0 & 0x0f) << 12) | ((d[p + 1] & 0x3f) << 6) | (d[p + 2] & 0x3f)));
                p += 3;
            } else {
                s += QChar(0xfffd);
                p += 1;
            }
        }
        if (p >= size) ++bad;
        out << s;
    }
    if (bad && warnings) *warnings << QString("%1 strings of the DEX string table are damaged (offsets or ends outside the file)").arg(bad);
    if (shared && warnings) *warnings << QString("%1 strings of the DEX string table were not read: the table reuses its bytes past twice the file's size").arg(shared);
    return out;
}

namespace {

// A name from the evidence as one segment of a decoded file's path: ASCII letters, digits, ".", "_" and "-", not
// starting with ".", at most 100 characters
QString plainSegment(const QString &s) {
    QString o;
    for (const QChar ch : s) {
        const char16_t u = ch.unicode();
        const bool ok = (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z') || (u >= '0' && u <= '9') || u == '.' || u == '_' || u == '-';
        o += ok ? ch : QChar('_');
    }
    if (o.startsWith('.')) o[0] = '_';
    o = o.left(100);
    return o.isEmpty() ? QStringLiteral("_") : o;
}

} // namespace

DecodedTree decodeApk(const QString &path) {
    DecodedTree t;
    const ZipDirectory zd = readZipDirectory(path);
    QHash<QString, int> byName;
    QSet<QString> repeated;
    for (int i = 0; i < zd.entries.size(); ++i) {
        const QString &n = zd.entries[i].name;
        if (byName.contains(n)) repeated.insert(n);
        else byName.insert(n, i);
    }
    // what one decode writes: a hostile table can name the same long value a million times
    constexpr qint64 kMaxTree = 256ll << 20, kMaxFile = 64ll << 20, kMaxXmlEntry = 16ll << 20, kMaxRaw = 16ll << 20, kMaxDex = 256ll << 20;
    qint64 total = 0;
    const auto put = [&](const QString &rel, const QByteArray &data, const QString &from) {
        if (t.files.contains(rel)) {
            warn(t.warnings, rel + ": written already; " + from + " was not kept under the same name");
            return false;
        }
        if (data.size() > kMaxFile || total + data.size() > kMaxTree) {
            warn(t.warnings, QString("%1 (%2 bytes, from %3): not written, the decode would pass %4 MiB for one file or %5 MiB in all")
                                 .arg(rel)
                                 .arg(data.size())
                                 .arg(from)
                                 .arg(kMaxFile >> 20)
                                 .arg(kMaxTree >> 20));
            return false;
        }
        total += data.size();
        t.files.insert(rel, data);
        t.sources.insert(rel, from);
        return true;
    };
    const auto entry = [&](const QString &name) -> const ZipEntry * {
        const auto it = byName.constFind(name);
        if (it == byName.constEnd()) return nullptr;
        if (repeated.contains(name)) warn(t.warnings, name + " appears more than once in the archive: the first one was read");
        return &zd.entries[it.value()];
    };
    const auto read = [&](const ZipEntry &e, qint64 cap) {
        if (e.size > quint64(cap))
            throw Error(QString("%1: %2 bytes, more than the %3 MiB this decoder reads of it").arg(e.name).arg(e.size).arg(cap >> 20));
        return readZipEntry(path, e);   // whole: size and CRC-32 checked against the directory
    };
    const auto isBinaryXml = [](const QByteArray &d) { return d.size() >= 8 && le16(d.constData()) == kChunkXml; };

    // the resource table first: the manifest's references are named through it
    ResourceTable table;
    if (const ZipEntry *a = entry("resources.arsc")) {
        try {
            table = readResourceTable(read(*a, 256ll << 20));
            t.package = table.packageName;
            for (const QString &w : std::as_const(table.warnings)) warn(t.warnings, "resources.arsc: " + w);
        } catch (const Error &e) {
            warn(t.warnings, "resources.arsc: " + e.message() + " (references stay resource ids)");
        }
    } else {
        warn(t.warnings, "no resources.arsc: references stay resource ids");
    }

    const ZipEntry *m = entry("AndroidManifest.xml");
    if (!m) throw Error("the archive has no AndroidManifest.xml");
    const QByteArray manifest = read(*m, kMaxXmlEntry);
    QString manifestText;
    QStringList mw;
    if (isBinaryXml(manifest)) {
        try {
            manifestText = binaryXmlToText(manifest, table, &mw);
        } catch (const Error &e) {
            throw Error("AndroidManifest.xml: " + e.message());
        }
    } else {
        // Android installs only from binary XML: a text manifest is kept as it is, and said
        manifestText = QString::fromUtf8(manifest);
        if (manifest.contains('\0') || !manifestText.trimmed().startsWith('<'))
            throw Error("AndroidManifest.xml is neither binary XML nor text XML");
        warn(t.warnings, "AndroidManifest.xml is text XML, not the binary XML Android installs from");
    }
    for (const QString &w : std::as_const(mw)) warn(t.warnings, "AndroidManifest.xml: " + w);
    put("AndroidManifest.xml", manifestText.toUtf8(), "AndroidManifest.xml");

    // values: the strings of every configuration, the default booleans and arrays
    int replaced = 0, strings = 0, bools = 0, arrays = 0, xmlFiles = 0, rawFiles = 0, valuesCut = 0;
    qint64 valueChars = 0;
    QMap<QString, QString> valueFiles;   // res/values[-q]/strings.xml, bools.xml, arrays.xml -> body
    QHash<QString, QSet<QString>> namesIn;
    QSet<QString> configs;
    QList<const ResourceValue *> files;
    for (const ResourceValue &v : std::as_const(table.values)) {
        QString file, body;
        if (v.type == "string" && !v.bag) {
            file = "res/values" + (v.config.isEmpty() ? QString() : "-" + v.config) + "/strings.xml";
            body = "    <string name=\"" + v.name + "\">" + xmlEscaped(v.value, false, &replaced) + "</string>\n";
        } else if (v.type == "bool" && !v.bag && v.config.isEmpty()) {
            file = "res/values/bools.xml";
            body = "    <bool name=\"" + v.name + "\">" + xmlEscaped(v.value, false, &replaced) + "</bool>\n";
        } else if ((v.type == "array" || v.type == "string-array") && v.bag && v.config.isEmpty()) {
            file = "res/values/arrays.xml";
            // items holds the string items: apktool writes such an array as a string-array
            body = "    <string-array name=\"" + v.name + "\">\n";
            for (const QString &item : v.items) body += "        <item>" + xmlEscaped(item, false, &replaced) + "</item>\n";
            body += "    </string-array>\n";
        } else if ((v.type == "xml" || v.type == "raw") && v.isString && !v.bag) {
            files << &v;
            continue;
        } else {
            continue;
        }
        QSet<QString> &names = namesIn[file];
        if (names.contains(v.name)) continue;   // another configuration with the same qualifiers ("other")
        if ((valueChars += body.size()) > (kMaxTree >> 1)) {
            ++valuesCut;
            continue;
        }
        names.insert(v.name);
        valueFiles[file] += body;
        if (v.type == "string") {
            ++strings;
            if (!v.config.isEmpty()) configs.insert(v.config);
        } else if (v.type == "bool") {
            ++bools;
        } else {
            ++arrays;
        }
    }
    if (valuesCut) warn(t.warnings, QString("%1 values were not written: the values files would pass %2 MiB").arg(valuesCut).arg(kMaxTree >> 21));
    for (auto it = valueFiles.cbegin(); it != valueFiles.cend(); ++it)
        put(it.key(), ("<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<resources>\n" + it.value() + "</resources>\n").toUtf8(), "resources.arsc");

    // the files the table names (res/xml as text, res/raw as they are), under the names the table gives them: an
    // obfuscated package stores res/xml/network_security_config.xml as res/a1.xml, and the manifest names it by id
    for (const ResourceValue *v : std::as_const(files)) {
        const QString dir = "res/" + v->type + (v->config.isEmpty() ? QString() : "-" + v->config);
        const ZipEntry *e = entry(v->value);
        if (!e) {
            warn(t.warnings, "@" + v->type + "/" + v->name + " names " + v->value.left(200) + ", which the archive does not hold");
            continue;
        }
        try {
            if (v->type == "xml") {
                const QByteArray data = read(*e, kMaxXmlEntry);
                QStringList xw;
                QString text;
                if (isBinaryXml(data)) text = binaryXmlToText(data, table, &xw);
                else if (!data.contains('\0') && QString::fromUtf8(data).trimmed().startsWith('<')) text = QString::fromUtf8(data);
                else throw Error(e->name + ": neither binary XML nor text XML");
                for (const QString &w : std::as_const(xw)) warn(t.warnings, e->name + ": " + w);
                xmlFiles += put(dir + "/" + v->name + ".xml", text.toUtf8(), e->name);
            } else {
                const QString last = e->name.section('/', -1);
                const QString ext = last.contains('.') ? "." + plainSegment(last.section('.', -1)).left(10) : QString();
                rawFiles += put(dir + "/" + v->name + ext, read(*e, kMaxRaw), e->name);
            }
        } catch (const Error &err) {
            warn(t.warnings, err.message() + " (not decoded)");
        }
    }

    // the string tables of the code: one string per line, escaped as in entries.tsv, so line N is string N-1
    static const QRegularExpression rootDex("^classes\\d*\\.dex$");
    int dexFiles = 0;
    qint64 dexCount = 0;
    for (int i = 0; i < zd.entries.size() && dexFiles < 64; ++i) {
        const ZipEntry &e = zd.entries[i];
        if (e.isDir() || !e.name.endsWith(".dex", Qt::CaseInsensitive) || byName.value(e.name) != i) continue;
        const QString rel = rootDex.match(e.name).hasMatch() ? "dex/" + e.name + ".txt"
                                                             : QString("dex/other/%1-%2.txt").arg(e.index).arg(plainSegment(e.name.section('/', -1)));
        try {
            QStringList dw;
            const QStringList strs = dexStrings(read(e, kMaxDex), &dw);
            for (const QString &w : std::as_const(dw)) warn(t.warnings, e.name + ": " + w);
            QByteArray text;
            qsizetype kept = 0;
            for (const QString &s : strs) {
                const QByteArray line = escapeTsv(s).toUtf8() + '\n';
                if (text.size() + line.size() > kMaxFile) break;
                text += line;
                ++kept;
            }
            if (kept < strs.size())
                warn(t.warnings, QString("%1: the first %2 of %3 strings were written (%4 MiB per file)").arg(e.name).arg(kept).arg(strs.size()).arg(kMaxFile >> 20));
            if (put(rel, text, e.name)) {
                ++dexFiles;
                dexCount += kept;
            }
        } catch (const Error &err) {
            warn(t.warnings, err.message() + " (its strings were not read)");
        }
    }
    if (replaced) warn(t.warnings, QString("%1 characters XML cannot hold were written as U+FFFD in the values files").arg(replaced));
    t.counts = QJsonObject{{"strings", strings},      {"bools", bools},         {"arrays", arrays},     {"configs", int(configs.size())},
                           {"xml_files", xmlFiles},   {"raw_files", rawFiles},  {"dex_files", dexFiles}, {"dex_strings", qint64(dexCount)},
                           {"files", int(t.files.size())}, {"bytes", qint64(total)}};
    return t;
}

} // namespace Fx::Apk

// --- methods ----------------------------------------------------------------------------------------------------

namespace Fx {

namespace {

using namespace Apk;

constexpr int kListCap = 100;

QString nebulaVersion() { return QString::fromLatin1(NEBULA_VERSION); }

// An "evidence" parameter: an id, or a path (relative to the caller, "~/" for the home folder) that is acquired
// first. A file inside one of the case's derived artifacts keeps that origin (Case::resolveEvidence).
QString evidenceParam(const QJsonObject &p, Ctx &ctx, const QString &method) {
    const QString v = reqStr(p, "evidence");
    static const QRegularExpression idRe("^E-\\d+$");
    return ctx.kase().resolveEvidence(idRe.match(v).hasMatch() ? v : absPath(ctx, v), {{"description", "Android package (acquired for " + method + ")"}},
                                      ctx.actor, ctx.cwd);
}

QString derivedIdOf(const QString &dir) { return QFileInfo(dir).fileName().section('-', 0, 1); }

// The exact source of this binary (git describe; "unknown" outside a checkout): two builds of one version can read
// the same input differently
QString nebulaBuild() { return QString::fromLatin1(NEBULA_BUILD); }

// What an artifact nebula makes itself records about its tool, next to the step's own meta
QJsonObject byNebula(QJsonObject meta) {
    meta["tool"] = "nebula";
    meta["tool_version"] = nebulaVersion();
    meta["tool_build"] = nebulaBuild();
    return meta;
}

// Reuse: a step without force=true returns the newest usable artifact (sealed, not failed) made from the same input
// the same way, older ones included (Case::latestDerived with a condition). "The same way" is everything besides the
// input that changes the output: each step's options, and for what nebula reads itself (apk-triage, apk-decode,
// manifest, strings) the nebula version and build, since another build reads the same input differently (an older
// one masked less, or missed what this one reports). The versions of apktool and jadx are not compared: an upgrade
// does not make a decode wrong, and force=true redoes it.
bool sameNebula(const QJsonObject &d) {
    return d["tool"].toString() == "nebula" && d["tool_version"].toString() == nebulaVersion() && d["tool_build"].toString() == nebulaBuild();
}

QJsonObject readJsonFile(const QString &path) { return QJsonDocument::fromJson(readCapped(path, 256ll << 20)).object(); }
void writeJson(const QString &path, const QJsonObject &o) { writeFile(path, QJsonDocument(o).toJson(QJsonDocument::Indented)); }

// The first `cap` items for a result; what was cut is named in `truncated` with the file that has it all
QJsonArray capped(const QJsonArray &all, int cap, const QString &key, const QString &file, QJsonObject &truncated) {
    if (all.size() <= cap) return all;
    QJsonArray a;
    for (int i = 0; i < cap; ++i) a << all[i];
    truncated[key] = QString("%1 more, see %2").arg(all.size() - cap).arg(file);
    return a;
}

// A step stopped by a rule (Refused), as opposed to one that failed: the custody log records it as "refused"
bool refusal(const std::exception &e) { return dynamic_cast<const Refused *>(&e) != nullptr; }

// Ends a step whose artifact was begun, and throws its error (Refused when `refused`). A step that ran its tool, or
// wrote anything, leaves a failed artifact (Case::failDerived: its command and the tool's output stay part of the
// record, and nothing reuses it). One that stopped before that has nothing to keep: its folder is discarded
// (Case::discardDerived, recorded too, and the id is not given out again).
[[noreturn]] void abandon(Case &c, const QString &dir, const QString &actor, const QString &why, const QJsonObject &meta = {}, bool ran = true,
                          bool refused = false) {
    // derived.json is the case's own record of the open artifact, not something the step wrote
    const QStringList left = QDir(dir).entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System);
    const bool keep = ran || !(left.isEmpty() || left == QStringList{"derived.json"});
    QString recorded;
    try {
        if (keep) {
            c.failDerived(dir, why.left(1000), meta, actor);
            recorded = " (the attempt is recorded in " + derivedIdOf(dir) + ", failed)";
        } else {
            c.discardDerived(dir, actor);
        }
    } catch (const Error &e) {
        recorded = " (and the attempt could not be recorded: " + e.message() + ")";
    }
    if (refused) throw Refused(why + recorded);
    throw Error(why + recorded);
}

// Seals a finished artifact. A seal that cannot be made (a file that cannot be hashed, a custody log that refuses the
// entry) leaves the artifact failed rather than open, when the case can still record that.
QJsonObject sealOrAbandon(Case &c, const QString &dir, const QJsonObject &meta, const QString &actor) {
    try {
        return c.sealDerived(dir, meta, actor);
    } catch (const std::exception &e) {
        abandon(c, dir, actor, "cannot seal " + derivedIdOf(dir) + ": " + QString::fromUtf8(e.what()), meta, true, refusal(e));
    }
}

QString installHint(const QString &tool) {
    const Tool *t = toolInfo(tool);
    return t ? t->install : QStringLiteral("see toolkit.doctor");
}

// A tool's message as a record keeps it (G13): credentials masked, and no place outside the case named, since even a
// path under the home folder can name a client (a wrapper's jar under ~/Work/<client>/). The tool's own path stays,
// paths in the case become relative to it, and any other absolute path becomes <path>.
QString toolText(const QString &text, const Case &c, const QString &toolPath = {}) {
    static const QRegularExpression pathRe(R"((?<![^\s'"(=,\[])(?:~|[A-Za-z]:)?[/\\][^\s'"()\[\],;]*)");
    const QString caseDir = QDir::cleanPath(c.dir());
    const QString in = Patterns::redactText(text);
    QString out;
    qsizetype last = 0;
    for (auto it = pathRe.globalMatch(in); it.hasNext();) {
        const QRegularExpressionMatch m = it.next();
        const QString found = m.captured(0);
        QString shown = found;
        if (found.size() <= 1 || (!toolPath.isEmpty() && found == toolPath)) shown = found;
        else if (found == caseDir) shown = QStringLiteral("<case>");
        else if (found.startsWith(caseDir + '/')) shown = found.mid(caseDir.size() + 1);
        else shown = QStringLiteral("<path>");
        out += in.mid(last, m.capturedStart() - last) + shown;
        last = m.capturedEnd();
    }
    return out + in.mid(last);
}

// Why a part of a result that needs `tool` was not checked: the tool is missing, its forensics.json pin leads nowhere,
// or it is there but cannot run (probeTool: its version query fails)
QString notChecked(const QString &tool, const ToolProbe &probe, const Case &c) {
    const QString problem = toolText(probe.problem, c, probe.path);
    if (probe.broken) return QString("not checked (%1; reinstall %2: %3)").arg(problem, tool, installHint(tool));
    if (!probe.problem.isEmpty()) return QString("not checked (%1; install %2: %3)").arg(problem, tool, installHint(tool));
    return QString("not checked (install %1: %2)").arg(tool, installHint(tool));
}

// The tool a step runs, asked first whether it can run at all (probeTool): a broken install (a wrapper whose jar is
// gone) is reported before an artifact is begun, rather than left as a failed attempt that says nothing about the
// evidence. Throws Error saying how to install or reinstall it.
ToolProbe usableTool(const QString &tool, const Case &c) {
    requireTool(tool);
    const ToolProbe p = probeTool(tool);
    if (p.broken) throw Error(toolText(p.problem, c, p.path) + "; reinstall " + tool + ": " + installHint(tool));
    return p;
}

// The first line a tool printed about its failure (a Java tool's exception, not its stack trace)
QString firstLine(const RunResult &r) {
    if (!r.error.isEmpty()) return r.error;
    for (const QByteArray &stream : {r.err, r.out})
        for (const QString &line : QString::fromUtf8(stream).split('\n'))
            if (!line.trimmed().isEmpty()) return line.trimmed().left(300);
    return r.timedOut ? QStringLiteral("timed out") : QString("exit %1").arg(r.exitCode);
}

bool looksText(const QByteArray &b) {
    if (b.isEmpty() || b.contains('\0')) return false;
    int printable = 0;
    for (const char ch : b) {
        const uchar u = uchar(ch);
        if (u >= 0x20 || u == '\n' || u == '\r' || u == '\t') ++printable;
    }
    return printable * 10 >= b.size() * 9;
}

void addFrameworkNote(QJsonObject &t, const QString &framework, const QString &note) {
    QJsonArray fw = t["frameworks"].toArray();
    for (int i = 0; i < fw.size(); ++i) {
        QJsonObject f = fw[i].toObject();
        if (f["name"].toString() != framework) continue;
        QJsonArray notes = f["notes"].toArray();
        notes << note;
        f["notes"] = notes;
        fw[i] = f;
        t["frameworks"] = fw;
        return;
    }
}

QStringList listOf(const QJsonValue &v) {
    QStringList out;
    for (const QJsonValue &x : v.toArray()) out << (x.isObject() ? x.toObject()["name"].toString() : x.toString());
    return out;
}

// --- text from the evidence in the reports ---
//
// Entry names, labels, attribute values and the lines a scan found are the APK author's text. In a report they stay
// on their line and in their cell: control characters and line breaks are escaped as in entries.tsv (escapeTsv), so a
// name cannot start a heading, a finding or a table row of its own, and "<" is written as an entity so no HTML runs.

// Running text and list items
QString mdText(const QString &s) { return escapeTsv(s).replace('<', QStringLiteral("&lt;")); }
QString mdText(const QStringList &l, const QString &sep) {
    QStringList out;
    for (const QString &s : l) out << mdText(s);
    return out.join(sep);
}
// A table cell: also no "|"
QString mdCell(const QString &s) { return mdText(s).replace('|', QStringLiteral("\\|")); }
// Inline code that holds any backticks: a run of backticks longer than any inside it (CommonMark)
QString mdCode(const QString &s, bool inTable = false) {
    QString v = escapeTsv(s);
    if (inTable) v.replace('|', QStringLiteral("\\|"));
    int longest = 0, run = 0;
    for (const QChar ch : v) {
        run = ch == '`' ? run + 1 : 0;
        longest = std::max(longest, run);
    }
    const QString fence(longest + 1, '`');
    const bool pad = v.startsWith('`') || v.endsWith('`') || v.isEmpty();
    return fence + (pad ? " " : "") + v + (pad ? " " : "") + fence;
}
// A fenced block for text with lines: a fence longer than any run of backticks in it
QString mdBlock(const QString &s) {
    int longest = 0, run = 0;
    for (const QChar ch : s) {
        run = ch == '`' ? run + 1 : 0;
        longest = std::max(longest, run);
    }
    const QString fence(std::max(3, longest + 1), '`');
    QString body = s;
    body.replace('\r', QStringLiteral("\\r"));
    return fence + "\n" + body + (body.endsWith('\n') ? "" : "\n") + fence + "\n";
}

// --- apk.triage ---

void describeDex(const QByteArray &h, QJsonObject &d, bool sizeKnown, quint64 entrySize, QJsonArray &anomalies) {
    const QString name = d["entry"].toString();
    if (h.size() < 8) {
        d["version"] = "unread";
        return;
    }
    if (!h.startsWith("dex\n") || h[7] != '\0') {
        d["version"] = "not a DEX header";
        anomalies << name + ": does not start with the DEX magic (packed or encrypted code?)";
        return;
    }
    d["version"] = QString::fromLatin1(h.mid(4, 3));
    if (h.size() < 112) return;
    const char *p = h.constData();
    d["strings"] = qint64(le32(p + 56));
    d["types"] = qint64(le32(p + 64));
    d["methods"] = qint64(le32(p + 88));
    d["classes"] = qint64(le32(p + 96));
    if (le32(p + 40) != 0x12345678) anomalies << name + ": the DEX endian tag is not the standard one";
    const quint32 declared = le32(p + 32);
    if (sizeKnown && declared != entrySize)
        anomalies << QString("%1: the DEX header says %2 bytes, the entry holds %3 (data appended or cut)").arg(name).arg(declared).arg(entrySize);
}

QString triageMarkdown(const QJsonObject &t) {
    QString md = "# APK triage: " + mdText(t["file"].toString()) + "\n\n";
    md += "Entry names and other text from the APK are escaped as in entries.tsv (\\t, \\n, \\xHH).\n\n";
    md += QString("- Evidence: %1, %2 bytes, SHA-256 `%3`\n").arg(t["evidence"].toString()).arg(qint64(t["size"].toDouble())).arg(t["sha256"].toString());
    const QJsonObject zip = t["zip"].toObject();
    md += QString("- Container: %1, %2 entries (%3), %4 bytes uncompressed\n")
              .arg(t["type"].toString())
              .arg(zip["entries"].toInt())
              .arg(zip["reader"].toString())
              .arg(qint64(zip["uncompressed_bytes"].toDouble()));
    md += "- Derived: " + t["derived"].toString() + " (nebula " + nebulaVersion() + ")\n\n";
    md += "## Identity\n\n";
    if (t["identity"].isObject() && t["identity"].toObject()["package"].toString().isEmpty()) {
        md += "aapt2 could not read the package: " + mdText(t["identity"].toObject()["error"].toString()) + "\n";
    } else if (t["identity"].isObject()) {
        const QJsonObject i = t["identity"].toObject();
        md += QString("- Package: %1, version %2 (%3)\n- SDK: min %4, target %5\n- Label: %6\n- Launchable activity: %7\n- Permissions: %8\n")
                  .arg(mdText(i["package"].toString()), mdText(i["version_name"].toString()), mdText(i["version_code"].toString()),
                       mdText(i["min_sdk"].toString()), mdText(i["target_sdk"].toString()), mdText(i["label"].toString()),
                       mdText(i["launchable_activity"].toString()))
                  .arg(i["permissions"].toArray().size());
        if (i["debuggable"].toBool()) md += "- **application-debuggable**\n";
        if (i.contains("error")) md += "- aapt2 reported: " + mdText(i["error"].toString()) + "\n";
    } else {
        md += mdText(t["identity"].toString()) + "\n";
    }
    md += "\n## Signing\n\n";
    const QJsonObject s = t["signing"].toObject();
    md += "- Schemes present in the file: " + listOf(s["schemes_present"]).join(", ") + "\n";
    if (s.contains("block_ids")) md += "- APK Signing Block pairs: " + listOf(s["block_ids"]).join(", ") + "\n";
    if (s.contains("note")) md += "- " + mdText(s["note"].toString()) + "\n";
    if (s.contains("error")) md += "- apksigner: " + mdText(s["verified"].toString()) + " (" + mdText(s["error"].toString()) + ")\n";
    else if (s["verified"].isBool()) {
        md += QString("- apksigner: %1\n").arg(s["verified"].toBool() ? "verifies" : "**does not verify**");
        const QJsonObject schemes = s["schemes"].toObject();
        for (auto it = schemes.begin(); it != schemes.end(); ++it) md += QString("  - %1: %2\n").arg(mdText(it.key()), it.value().toBool() ? "true" : "false");
        for (const QJsonValue &v : s["signers"].toArray()) {
            const QJsonObject g = v.toObject();
            md += QString("- Signer %1: %2, SHA-256 %3, %4 %5 bits\n")
                      .arg(mdText(g["signer"].toString()), mdText(g["dn"].toString()), mdCode(g["sha256"].toString()), mdText(g["key_algorithm"].toString()),
                           mdText(g["key_size"].toString()));
        }
        if (s["debug_certificate"].toBool()) md += "- **Signed with an Android debug certificate**\n";
        for (const QJsonValue &v : s["errors"].toArray()) md += "- error: " + mdText(v.toString()) + "\n";
    } else {
        md += "- apksigner: " + mdText(s["verified"].toString()) + "\n";
    }
    md += "\n## Frameworks\n\n";
    const QJsonArray fw = t["frameworks"].toArray();
    if (fw.isEmpty()) md += "None recognised from the entry names.\n";
    for (const QJsonValue &v : fw) {
        const QJsonObject f = v.toObject();
        md += "- **" + mdText(f["name"].toString()) + "**: " + mdText(listOf(f["notes"]), "; ") + " (" + mdText(listOf(f["indicators"]), ", ") + ")\n";
    }
    const QJsonArray prot = t["protectors"].toArray();
    if (!prot.isEmpty()) {
        md += "\n## Protectors and packers (identification notes)\n\n";
        for (const QJsonValue &v : prot)
            md += "- " + mdText(v.toObject()["name"].toString()) + ": " + mdText(listOf(v.toObject()["indicators"]), ", ") + "\n";
    }
    md += "\n## DEX\n\n| Entry | Version | Classes | Methods | Size |\n|---|---|---|---|---|\n";
    for (const QJsonValue &v : t["dex"].toArray()) {
        const QJsonObject d = v.toObject();
        md += QString("| %1 | %2 | %3 | %4 | %5 |\n")
                  .arg(mdCell(d["entry"].toString()), mdCell(d["version"].toString()))
                  .arg(d.contains("classes") ? QString::number(qint64(d["classes"].toDouble())) : QString("?"))
                  .arg(d.contains("methods") ? QString::number(qint64(d["methods"].toDouble())) : QString("?"))
                  .arg(d.contains("size") ? QString::number(qint64(d["size"].toDouble())) : QString("?"));
    }
    md += "\n## Native libraries\n\n";
    const QJsonObject libs = t["native_libs"].toObject();
    if (libs.isEmpty()) md += "None.\n";
    for (auto it = libs.begin(); it != libs.end(); ++it) md += "- " + mdText(it.key()) + ": " + mdText(listOf(it.value()), ", ") + "\n";
    const QJsonArray notable = t["notable"].toArray();
    if (!notable.isEmpty()) {
        md += "\n## Notable entries\n\n";
        for (int i = 0; i < notable.size() && i < 300; ++i)
            md += "- " + mdCode(notable[i].toObject()["entry"].toString()) + ": " + mdText(notable[i].toObject()["why"].toString()) + "\n";
        if (notable.size() > 300) md += QString("- … %1 more in triage.json\n").arg(notable.size() - 300);
    }
    const QJsonArray anomalies = zip["anomalies"].toArray();
    if (!anomalies.isEmpty() || !zip["warnings"].toArray().isEmpty()) {
        md += "\n## Container anomalies\n\n";
        for (const QJsonValue &v : zip["warnings"].toArray()) md += "- " + mdText(v.toString()) + "\n";
        for (int i = 0; i < anomalies.size() && i < 1000; ++i) md += "- " + mdText(anomalies[i].toString()) + "\n";
        if (anomalies.size() > 1000) md += QString("- … %1 more in triage.json\n").arg(anomalies.size() - 1000);
    }
    const QJsonObject times = zip["entry_times"].toObject();
    if (!times.isEmpty())
        md += "\nEntry times (local time of the packager, as stored): " + mdText(times["first"].toString()) + " to " + mdText(times["last"].toString()) +
              "." + (times.contains("note") ? " " + mdText(times["note"].toString()) : QString()) + "\n";
    if (t.contains("build_metadata")) {
        md += "\n## Build metadata\n\n";
        const QJsonObject b = t["build_metadata"].toObject();
        for (auto it = b.begin(); it != b.end(); ++it)
            md += mdCode(it.key()) + ":\n\n" +
                  mdBlock(it.value().isString() ? it.value().toString() : QString::fromUtf8(QJsonDocument(it.value().toObject()).toJson())) + "\n";
    }
    return md;
}

QJsonObject compactTriage(const QJsonObject &full, const QString &dir) {
    QJsonObject out, truncated;
    const QString json = dir + "/triage.json";
    for (const char *k : {"evidence", "derived", "file", "size", "sha256", "type", "kotlin", "frameworks", "protectors", "js_bundles", "build_metadata",
                          "split_apks", "il2cpp", "dotnet"})
        if (full.contains(k)) out[k] = full[k];
    QJsonObject zip = full["zip"].toObject();
    zip["anomalies"] = capped(zip["anomalies"].toArray(), 50, "zip.anomalies", json, truncated);
    zip["warnings"] = capped(zip["warnings"].toArray(), 20, "zip.warnings", json, truncated);
    out["zip"] = zip;
    out["dex"] = capped(full["dex"].toArray(), kListCap, "dex", json, truncated);
    const QJsonObject libs = full["native_libs"].toObject();
    QJsonObject kept;
    int budget = kListCap, cut = 0;
    for (auto it = libs.begin(); it != libs.end(); ++it) {
        QJsonArray a;
        for (const QJsonValue &v : it.value().toArray()) {
            if (budget > 0) {
                a << v;
                --budget;
            } else {
                ++cut;
            }
        }
        kept[it.key()] = a;
    }
    if (cut > 0) truncated["native_libs"] = QString("%1 more, see %2").arg(cut).arg(json);
    out["native_libs"] = kept;
    out["abis"] = QJsonArray::fromStringList(libs.keys());
    out["notable"] = capped(full["notable"].toArray(), kListCap, "notable", json, truncated);
    out["signature_files"] = capped(full["signature_files"].toArray(), 20, "signature_files", json, truncated);
    QJsonValue identity = full["identity"];
    if (identity.isObject()) {
        QJsonObject i = identity.toObject();
        i["permissions"] = capped(i["permissions"].toArray(), kListCap, "identity.permissions", json, truncated);
        identity = i;
    }
    out["identity"] = identity;
    out["signing"] = full["signing"];
    out["files"] = QJsonObject{{"json", json}, {"md", dir + "/triage.md"}, {"entries", dir + "/entries.tsv"}};
    if (!truncated.isEmpty()) out["truncated"] = truncated;
    return out;
}

// The tools a triage runs when it can (aapt2 for the identity, apksigner for the signature). A triage made while one
// of them was missing or could not run says "not checked" for its part, so it is not reused once the tool can run.
bool sameTriageTools(const QJsonObject &d) {
    if (!d["tools_unavailable"].isObject()) return false;   // made before this was recorded: not known
    const QJsonObject unavailable = d["tools_unavailable"].toObject();
    for (auto it = unavailable.begin(); it != unavailable.end(); ++it) {
        if (it.value().toString() == "missing" && !findTool(it.key()).isEmpty()) return false;
        if (it.value().toString() == "broken") {
            const ToolProbe now = probeTool(it.key());
            if (!now.path.isEmpty() && !now.broken) return false;
        }
    }
    return true;
}

QJsonValue runTriage(const QJsonObject &p, Ctx &ctx) {
    Case &c = ctx.kase();
    const QString id = evidenceParam(p, ctx, "apk.triage");
    if (!p["force"].toBool()) {
        const QJsonObject prev = c.latestDerived("apk-triage", id, [](const QJsonObject &d) { return sameNebula(d) && sameTriageTools(d); });
        if (!prev.isEmpty()) {
            const QString dir = c.derivedDir(prev["id"].toString());
            const QJsonObject full = readJsonFile(dir + "/triage.json");
            if (!full.isEmpty()) {
                QJsonObject out = compactTriage(full, dir);
                out["reused"] = true;
                return out;
            }
        }
    }
    const QString file = c.evidenceFile(id);
    const QJsonObject item = c.evidenceItem(id);

    // the listing: the central directory, or unzip when the reader refuses the container
    ZipDirectory zd;
    bool ours = true;
    QString reader = "nebula ZIP reader";
    QStringList names;
    try {
        zd = readZipDirectory(file);
        for (const ZipEntry &e : std::as_const(zd.entries)) names << e.name;
    } catch (const Error &e) {
        ours = false;
        if (findTool("unzip").isEmpty())
            throw Error(id + " is not a readable ZIP archive: " + e.message() + ". unzip, a second reader, is not installed");
        RunOptions o;
        o.timeoutMs = 120000;
        const RunResult r = runTool(ctx, "unzip", {"-Z1", file}, o);
        for (QString n : QString::fromUtf8(r.out).split('\n', Qt::SkipEmptyParts)) {
            if (n.endsWith('\r')) n.chop(1);
            if (!n.isEmpty()) names << n;
        }
        if (names.isEmpty()) throw Error(id + " is not a readable ZIP archive: " + e.message() + "; unzip: " + toolText(r.errText(300), c));
        reader = "unzip -Z1 (the nebula reader refused it: " + e.message() + ")";
    }
    QHash<QString, int> byName;
    for (int i = 0; i < names.size(); ++i)
        if (!byName.contains(names[i])) byName.insert(names[i], i);

    const QString dir = c.beginDerived("apk-triage", byNebula({{"inputs", QJsonArray{id}}, {"command", "apk.triage evidence=" + id}}));
    try {
        QJsonObject t = classifyEntries(names);
        t["evidence"] = id;
        t["derived"] = derivedIdOf(dir);
        t["file"] = item["name"];
        t["size"] = item["size"];
        t["sha256"] = item["sha256"];
        const QString type = t["type"].toString();
        QJsonArray anomalies = t["anomalies"].toArray();
        t.remove("anomalies");

        // the first bytes of an entry, for magic numbers and headers
        const auto peek = [&](const QString &name, qint64 n) -> QByteArray {
            if (ours) {
                const int i = byName.value(name, -1);
                if (i < 0) return {};
                try {
                    return readZipEntry(file, zd.entries[i], n);
                } catch (const Error &e) {
                    anomalies << e.message();
                    return {};
                }
            }
            // unzip would take these as a pattern, and a name starting with '-' as an option
            static const QRegularExpression wildcard("[*?\\[\\]\\\\]");
            if (name.contains(wildcard) || name.startsWith('-') || findTool("unzip").isEmpty()) return {};
            RunOptions o;
            o.timeoutMs = 120000;
            o.maxCapture = n;
            return runTool(ctx, "unzip", {"-p", file, name}, o).out.left(n);
        };

        QJsonObject zip{{"reader", reader}, {"entries", int(names.size())}};
        if (ours) {
            quint64 total = 0;
            QStringList times;
            int localChecked = 0;
            QFile f(file);
            const bool open = f.open(QIODevice::ReadOnly);
            // an archive made to break tools can give every entry a problem: the list stays readable, the rest is counted
            constexpr int kMaxEntryAnomalies = 5000;
            int unlisted = 0;
            const auto anomaly = [&](const QString &text) {
                if (anomalies.size() < kMaxEntryAnomalies) anomalies << text;
                else ++unlisted;
            };
            for (const ZipEntry &e : std::as_const(zd.entries)) {
                total += e.size;
                const QString m = e.modified();
                if (!m.isEmpty()) times << m;
                if (!e.problem.isEmpty()) anomaly(e.name + ": " + e.problem);
                if (e.encrypted()) anomaly(e.name + ": flagged as encrypted (Android ignores the flag; other tools may refuse the entry)");
                if (e.method != 0 && e.method != 8) anomaly(QString("%1: compression method %2 (Android reads only stored and deflate)").arg(e.name).arg(e.method));
                if (e.size > (64ull << 20) && e.compressedSize > 0 && e.size / e.compressedSize > 1000)
                    anomaly(QString("%1: inflates %2 times (a decompression bomb?)").arg(e.name).arg(e.size / e.compressedSize));
                // a folder name with data under it: ZipFile reads it like any file, and tools that list or extract
                // folders skip it
                if (e.isDir() && e.holdsData())
                    anomaly(QString("%1: a directory entry that holds %2 bytes (%3 compressed): data hidden under a folder name; apk.extract "
                                    "takes it by its exact name")
                                .arg(e.name)
                                .arg(e.size)
                                .arg(e.compressedSize));
                // the local header repeats the name and method: a mismatch makes tools and Android read different things
                if (open && e.problem.isEmpty() && localChecked++ < 20000) {
                    try {
                        const QByteArray lh = readAt(f, e.localOffset, 30, e.name);
                        const quint64 n = le16(lh.constData() + 26);
                        const QString local = QString::fromUtf8(readAt(f, e.localOffset + 30, n, e.name));
                        if (le32(lh.constData()) != kLocalSig) anomaly(e.name + ": no local header where the directory points");
                        else if (local != e.name) anomaly(e.name + ": the local header names it \"" + local + "\"");
                        else if (le16(lh.constData() + 8) != e.method)
                            anomaly(QString("%1: the local header says compression method %2, the directory %3").arg(e.name).arg(le16(lh.constData() + 8)).arg(e.method));
                    } catch (const Error &err) {
                        anomaly(err.message());
                    }
                }
            }
            if (unlisted > 0) anomalies << QString("%1 more anomalies of single entries not listed (entries.tsv has every entry)").arg(unlisted);
            // what extracting everything would write, against what the file holds
            const quint64 fileSize = quint64(std::max<qint64>(1, QFileInfo(file).size()));
            if (total > (1ull << 30) && total / fileSize >= 100)
                anomalies << QString("the entries claim %1 bytes uncompressed in all, %2 times the size of the file (a decompression bomb?); "
                                     "apk.extract stops at its max_bytes")
                                 .arg(total)
                                 .arg(total / fileSize);
            zip["uncompressed_bytes"] = qint64(total);
            zip["zip64"] = zd.zip64;
            // the comment and the build metadata are text the packager chose: whatever looks like a credential in
            // them (a repository URL with its token, a key) is masked like everything else taken from evidence
            if (!zd.comment.isEmpty()) zip["comment"] = Patterns::redactText(zd.comment.left(500));
            if (zd.prefix > 0) zip["prefix_bytes"] = qint64(zd.prefix);
            zip["warnings"] = QJsonArray::fromStringList(zd.warnings);
            if (!times.isEmpty()) {
                std::sort(times.begin(), times.end());
                QJsonObject et{{"first", times.first()}, {"last", times.last()}, {"distinct", int(QSet<QString>(times.begin(), times.end()).size())}};
                if (times.first() == times.last() && (times.first().startsWith("1981-01-01") || times.first().startsWith("1980-01-01")))
                    et["note"] = "every entry has the fixed time build tools write for reproducible builds: not a build date";
                zip["entry_times"] = et;
            }
        }
        zip["anomalies"] = anomalies;

        // DEX headers
        QJsonArray dex;
        int read = 0;
        for (const QString &name : listOf(t["dex"]) + listOf(t["dex_elsewhere"])) {
            QJsonObject d{{"entry", name}};
            const bool known = ours && byName.contains(name);
            if (known) d["size"] = qint64(zd.entries[byName[name]].size);
            if (read++ < 64) {
                QJsonArray a;
                describeDex(peek(name, 112), d, known, known ? zd.entries[byName[name]].size : 0, a);
                for (const QJsonValue &v : a) anomalies << v;
            }
            dex << d;
        }
        t["dex"] = dex;
        t.remove("dex_elsewhere");

        // JavaScript bundles: Hermes bytecode or text
        static const QByteArray hermes = QByteArray::fromHex("c61fbc03c103191f");
        static const QRegularExpression bundleRe("^assets/.*\\.(?:bundle|hbc)$");
        QJsonArray bundles;
        for (const QString &n : names) {
            if (!bundleRe.match(n).hasMatch() || bundles.size() >= 10) continue;
            const QByteArray h = peek(n, 512);
            QJsonObject b{{"entry", n}};
            if (h.startsWith(hermes) && h.size() >= 12) {
                b["format"] = "Hermes bytecode";
                b["bytecode_version"] = qint64(le32(h.constData() + 8));
                addFrameworkNote(t, "React Native", QString("Hermes bytecode version %1 in %2 (decompile with a Hermes disassembler)").arg(le32(h.constData() + 8)).arg(n));
            } else if (looksText(h)) {
                b["format"] = "JavaScript text";
                addFrameworkNote(t, "React Native", n + " is plain JavaScript: extract it (apk.extract) and examine it with web.bundle");
            } else {
                b["format"] = h.isEmpty() ? "unread" : "binary (not Hermes)";
            }
            bundles << b;
        }
        if (!bundles.isEmpty()) t["js_bundles"] = bundles;

        // IL2CPP metadata and .NET assemblies: whether they are readable as they are
        for (const QString &n : names) {
            if (!n.endsWith("global-metadata.dat")) continue;
            const QByteArray h = peek(n, 8);
            QJsonObject il{{"entry", n}};
            if (h.size() >= 8 && le32(h.constData()) == 0xFAB11BAF) {
                il["metadata_version"] = qint64(le32(h.constData() + 4));
                addFrameworkNote(t, "Unity", QString("IL2CPP metadata version %1").arg(le32(h.constData() + 4)));
            } else if (!h.isEmpty()) {
                il["note"] = "does not start with the IL2CPP magic (encrypted or altered; an identification note)";
                anomalies << n + ": does not start with the IL2CPP metadata magic";
            }
            t["il2cpp"] = il;
            break;
        }
        for (const QString &n : names) {
            if (!n.startsWith("assemblies/") || !(n.endsWith(".dll") || n.endsWith(".blob"))) continue;
            const QByteArray h = peek(n, 4);
            const QString what = h == "XALZ" ? "LZ4-compressed assemblies (XALZ): decompress before examining"
                                 : h == "XABA" ? "assembly store (XABA)"
                                 : h.startsWith("MZ") ? "plain .NET assemblies (PE)" : "unrecognised assembly format";
            t["dotnet"] = QJsonObject{{"entry", n}, {"format", what}};
            addFrameworkNote(t, "Xamarin / .NET for Android", what);
            break;
        }

        // build tool metadata (Android Gradle Plugin version, version control revision)
        QJsonObject build;
        for (const QString &n : {QStringLiteral("META-INF/com/android/build/gradle/app-metadata.properties"), QStringLiteral("META-INF/version-control-info.textproto")}) {
            if (!byName.contains(n)) continue;
            const QByteArray text = peek(n, 8192);
            if (!looksText(text)) continue;
            if (n.endsWith(".properties")) {
                QJsonObject props;
                for (const QString &line : QString::fromUtf8(text).split('\n')) {
                    const int eq = line.indexOf('=');
                    if (eq <= 0) continue;
                    const QString key = line.left(eq).trimmed(), value = line.mid(eq + 1).trimmed();
                    props[key] = Patterns::sensitiveName(key) && !value.isEmpty() ? Patterns::mask(value) : Patterns::redactText(value);
                }
                build[n] = props;
            } else {
                build[n] = Patterns::redactText(QString::fromUtf8(text).trimmed().left(4000));
            }
        }
        if (!build.isEmpty()) t["build_metadata"] = build;

        // signing: what the file holds, then what apksigner verifies
        QJsonObject signing;
        QStringList present;
        bool sf = false, block = false;
        for (const QString &n : listOf(t["signature_files"])) {
            sf |= n.endsWith(".SF");
            block |= n.endsWith(".RSA") || n.endsWith(".DSA") || n.endsWith(".EC");
        }
        if (sf && block) present << "v1";
        QJsonArray ids;
        for (const quint32 sid : std::as_const(zd.signingBlockIds)) {
            const QString name = signingBlockIdName(sid);
            ids << name;
            if (name.startsWith('v') && !present.contains(name)) present << name;
        }
        signing["schemes_present"] = QJsonArray::fromStringList(present);
        if (ours) {
            signing["signing_block"] = zd.signingBlock;
            if (!ids.isEmpty()) signing["block_ids"] = ids;
        }
        QJsonArray tools;
        QJsonObject unavailable;   // the tools that could not run, and why: missing or broken (see sameTriageTools)
        const bool apkLike = type == "apk";
        const auto usable = [&](const QString &tool) {
            const ToolProbe probe = probeTool(tool);
            if (probe.path.isEmpty() || probe.broken) unavailable[tool] = probe.broken ? "broken" : "missing";
            return probe;
        };
        QJsonValue identity;
        const ToolProbe aapt2 = apkLike ? usable("aapt2") : ToolProbe();
        if (!apkLike) {
            identity = "not applicable to a " + type;
        } else if (unavailable.contains("aapt2")) {
            identity = notChecked("aapt2", aapt2, c);
        } else {
            RunOptions o;
            o.timeoutMs = 180000;
            const RunResult r = runTool(ctx, "aapt2", {"dump", "badging", file}, o, dir);
            QJsonObject b = parseBadging(QString::fromUtf8(r.out));
            if (!r.ok()) b["error"] = toolText(r.errText(500), c, aapt2.path);
            identity = b;
            tools << QJsonObject{{"tool", "aapt2"}, {"version", aapt2.version}, {"command", r.commandLine()}, {"exit", r.exitCode}};
        }
        const ToolProbe apksigner = apkLike ? usable("apksigner") : ToolProbe();
        if (!apkLike) {
            signing["verified"] = "not applicable to a " + type;
        } else if (unavailable.contains("apksigner")) {
            signing["verified"] = notChecked("apksigner", apksigner, c);
        } else {
            RunOptions o;
            o.timeoutMs = 180000;
            const auto verify = [&](const QStringList &extra, const QString &outDir) {
                const RunResult r = runTool(ctx, "apksigner", QStringList{"verify", "--verbose", "--print-certs"} + extra + QStringList{file}, o, outDir);
                tools << QJsonObject{{"tool", "apksigner"}, {"version", apksigner.version}, {"command", r.commandLine()}, {"exit", r.exitCode}};
                return r;
            };
            RunResult r = verify({}, dir);
            QJsonObject v = parseApksigner(QString::fromUtf8(r.out + "\n" + r.err));
            // apksigner reads the minimum SDK from the binary manifest to know which schemes have to verify; a manifest it
            // cannot parse (damaged, or made to break tools) stops it before any verdict. The signer is still worth
            // knowing, so verify again with the minimum SDK aapt2 read, else 24 (the first release that checks v2), and say so.
            if (!v.contains("verified") && (r.out + r.err).contains("MinSdkVersionException")) {
                bool known = false;
                const int fromBadging = identity.toObject()["min_sdk"].toString().toInt(&known);
                const int minSdk = known ? fromBadging : 24;
                signing["assumed_min_sdk"] = minSdk;
                signing["note"] = QString("apksigner could not read the minimum SDK from the manifest; verified assuming minSdkVersion %1").arg(minSdk);
                r = verify({"--min-sdk-version", QString::number(minSdk)}, dir + "/apksigner-retry");
                v = parseApksigner(QString::fromUtf8(r.out + "\n" + r.err));
            }
            for (auto it = v.begin(); it != v.end(); ++it) signing[it.key()] = it.value();
            if (!v.contains("verified")) {
                signing["verified"] = "not determined";
                signing["error"] = toolText(firstLine(r), c, apksigner.path);
            }
        }
        t["identity"] = identity;
        t["signing"] = signing;
        if (!tools.isEmpty()) t["tools"] = tools;
        zip["anomalies"] = anomalies;
        t["zip"] = zip;

        // the full listing, for whoever needs more than the summary
        // names are the APK author's text: escaped (escapeTsv), so a tab or a line break in one cannot add a column or a row
        QString tsv = ours ? "name\tsize\tcompressed\tmethod\tcrc32\tmodified\n" : "name\n";
        for (int i = 0; i < names.size(); ++i) {
            if (!ours) {
                tsv += escapeTsv(names[i]) + "\n";
                continue;
            }
            const ZipEntry &e = zd.entries[i];
            tsv += QString("%1\t%2\t%3\t%4\t%5\t%6\n").arg(escapeTsv(e.name)).arg(e.size).arg(e.compressedSize).arg(e.method).arg(hex32(e.crc32), e.modified());
        }
        writeFile(dir + "/entries.tsv", tsv.toUtf8());
        writeJson(dir + "/triage.json", t);
        writeFile(dir + "/triage.md", triageMarkdown(t).toUtf8());

        QStringList summary{QString("%1, %2 entries").arg(type).arg(names.size())};
        QStringList dexVersions;
        for (const QJsonValue &v : dex) dexVersions << v.toObject()["version"].toString();
        dexVersions.removeDuplicates();
        if (!dex.isEmpty()) summary << QString("%1 DEX (%2)").arg(dex.size()).arg(dexVersions.join("/"));
        if (!t["native_libs"].toObject().isEmpty()) summary << "ABIs " + t["native_libs"].toObject().keys().join(", ");
        if (!t["frameworks"].toArray().isEmpty()) summary << listOf(t["frameworks"]).join(", ");
        if (!t["protectors"].toArray().isEmpty()) summary << "protector names: " + listOf(t["protectors"]).join(", ");
        if (!present.isEmpty()) summary << "signed " + present.join("+");
        QStringList commands;
        for (const QJsonValue &v : tools) commands << v.toObject()["command"].toString();
        c.sealDerived(dir,
                      {{"summary", summary.join("; ")},
                       {"tools", tools},
                       {"tools_unavailable", unavailable},
                       {"command", "apk.triage evidence=" + id + (commands.isEmpty() ? QString() : "; " + commands.join("; "))}},
                      ctx.actor);
        return compactTriage(t, dir);
    } catch (const std::exception &e) {
        abandon(c, dir, ctx.actor, "apk.triage: " + QString::fromUtf8(e.what()), {}, false, refusal(e));
    }
}

// --- apk.extract ---

// The file name an extracted entry is stored under: its last segment (a directory entry's last folder name, with
// .dirdata), never one the case keeps for itself (.evidence.json, evidence.json) nor one Case::safeName would turn into
// it (" .evidence.json": dots go after the spaces, not only before), and short enough in UTF-8 for any file system
// (a name of 180 characters can be 720 bytes; most systems take 255), cut between characters, keeping a short extension
QString storageName(const ZipEntry &e) {
    QString n = e.isDir() ? e.name.section('/', -1, -1, QString::SectionSkipEmpty) : e.name.section('/', -1);
    if (e.isDir()) n += ".dirdata";
    for (QString before; before != n;) {
        before = n;
        n = n.trimmed();
        while (n.startsWith('.')) n.remove(0, 1);
    }
    constexpr int kMaxNameBytes = 150;
    if (n.toUtf8().size() > kMaxNameBytes) {
        const qsizetype dot = n.lastIndexOf('.');
        const QString ext = dot > 0 && n.size() - dot <= 16 ? n.mid(dot) : QString();
        QString head = n.left(n.size() - ext.size());
        const int room = kMaxNameBytes - int(ext.toUtf8().size()) - 1;
        while (!head.isEmpty() && head.toUtf8().size() > room) {
            head.chop(1);
            if (!head.isEmpty() && head.back().isHighSurrogate()) head.chop(1);   // never half a character
        }
        n = head + "~" + ext;
    }
    static const QRegularExpression reserved("^(?:evidence\\.json|\\.evidence\\.json)$", QRegularExpression::CaseInsensitiveOption);
    if (n.isEmpty() || reserved.match(n).hasMatch()) n = QString("entry-%1%2").arg(e.index).arg(n.isEmpty() ? QString() : "-" + n);
    return n;
}

QJsonValue runExtract(const QJsonObject &p, Ctx &ctx) {
    Case &c = ctx.kase();
    const QStringList patterns = strList(p, "entries");
    if (patterns.isEmpty()) throw Error("missing parameter: entries");
    for (const QString &pat : patterns) {
        const QString why = unsafeEntryName(pat);
        // a pattern that names a place outside the archive is refused on principle (the custody log says "refused")
        if (!why.isEmpty()) throw Refused("refused: the entry pattern \"" + pat + "\" is unsafe (" + why + ")");
    }
    constexpr qint64 kDefaultMaxBytes = 2ll << 30;
    const double maxIn = p["max_bytes"].toDouble(double(kDefaultMaxBytes));
    if (!(maxIn >= 1) || maxIn > 9e15) throw Error("max_bytes is a number of bytes above 0");
    const qint64 maxBytes = qint64(maxIn);
    const QString id = evidenceParam(p, ctx, "apk.extract");
    const QString file = c.evidenceFile(id);
    const QString parentName = c.evidenceItem(id)["name"].toString();
    ZipDirectory zd;
    try {
        zd = readZipDirectory(file);
    } catch (const Error &e) {
        throw Error(id + " is not a readable ZIP archive: " + toolText(e.message(), c) + ". apk.extract needs a sound central directory (apk.triage says more)");
    }
    QList<int> matched;
    for (int i = 0; i < zd.entries.size(); ++i) {
        // a folder holds nothing to extract, unless the archive put data under a folder name (apk.triage reports it)
        if (zd.entries[i].isDir() && !zd.entries[i].holdsData()) continue;
        for (const QString &pat : patterns)
            if (entryMatches(pat, zd.entries[i].name)) {
                matched << i;
                break;
            }
    }
    constexpr int kCap = 200;
    const int start = std::max(0, p["start"].toInt(0));
    QJsonObject out{{"evidence", id}, {"patterns", QJsonArray::fromStringList(patterns)}, {"matched", int(matched.size())}};
    if (matched.isEmpty() || start >= matched.size()) {
        out["extracted_count"] = 0;
        out["note"] = matched.isEmpty() ? QStringLiteral("no entry matched; apk.triage lists them (entries.tsv)")
                                        : QString("start=%1 is past the %2 matching entries").arg(start).arg(matched.size());
        return out;
    }

    // the listing of this call: what was extracted, refused and not read, and why (extract.json), so a refusal or a
    // failure stays part of the case and not only of this answer
    QString command = "apk.extract evidence=" + id + " entries=" + patterns.join(',');
    if (start > 0) command += " start=" + QString::number(start);
    if (maxBytes != kDefaultMaxBytes) command += " max_bytes=" + QString::number(maxBytes);
    const QString dir = c.beginDerived("apk-extract", byNebula({{"inputs", QJsonArray{id}}, {"command", command}}));
    // a message kept in the listing, the result or custody names the case's own files from the case folder, and no
    // other place on this machine (G13: a link's target, a folder outside the case become <path>)
    const auto shown = [&c](const QString &m) { return toolText(m, c); };
    QJsonArray extracted, refused, failed;
    int handled = 0;
    qint64 written = 0;
    QJsonObject stopped;
    try {
        for (int k = start; k < matched.size() && handled < kCap; ++k, ++handled) {
            const ZipEntry &e = zd.entries[matched[k]];
            const QString why = unsafeEntryName(e.name);
            if (!why.isEmpty()) {
                // a name made to escape an extraction folder is itself a sign of tampering: report it, never use it
                refused << QJsonObject{{"entry", e.name}, {"index", e.index}, {"reason", why}};
                continue;
            }
            if (!e.problem.isEmpty()) {
                // what the directory claims does not hold (out of bounds, or data shared with another entry): not read
                refused << QJsonObject{{"entry", e.name}, {"index", e.index}, {"reason", e.problem}};
                continue;
            }
            // what this call may write in all, and what the disk can take: checked before an entry is inflated, from the
            // size the directory claims (a whole read is checked against it, so nothing larger is ever stored)
            QString stop;
            if (written + qint64(std::min<quint64>(e.size, quint64(1) << 62)) > maxBytes)
                stop = QString("the next entry (%1 bytes) would take this call past max_bytes=%2 (%3 bytes written)").arg(e.size).arg(maxBytes).arg(written);
            const QStorageInfo disk(c.path("evidence"));
            constexpr qint64 kKeepFree = 256ll << 20;
            if (stop.isEmpty() && disk.isValid() && disk.bytesAvailable() >= 0 && qint64(std::min<quint64>(e.size, quint64(1) << 62)) > disk.bytesAvailable() - kKeepFree)
                stop = QString("the next entry (%1 bytes) would leave less than %2 MiB free where the case is (%3 bytes free)")
                           .arg(e.size)
                           .arg(kKeepFree >> 20)
                           .arg(disk.bytesAvailable());
            if (!stop.isEmpty()) {
                stopped = QJsonObject{{"reason", stop}, {"at", e.name}, {"start", start + handled}};
                break;
            }
            QByteArray data;
            try {
                data = readZipEntry(file, e);
            } catch (const Error &err) {
                failed << QJsonObject{{"entry", e.name}, {"index", e.index}, {"error", shown(err.message())}};
                continue;
            }
            QJsonObject meta{{"source", id + "!/" + e.name},
                             {"method", "extracted from " + id + " (nebula ZIP reader, size and CRC-32 checked against the central directory)"},
                             {"tool", "nebula"},
                             {"tool_version", nebulaVersion()},
                             {"acquired_from", id},
                             {"parent", id},
                             {"description", "entry " + e.name + " of " + parentName},
                             {"zip_entry", e.name},
                             {"zip_index", e.index},
                             {"zip_crc32", hex32(e.crc32)},
                             {"zip_modified", e.modified()},
                             {"listing", derivedIdOf(dir)}};
            if (e.isDir()) {
                meta["directory_entry"] = true;
                meta["description"] = "data stored under the directory entry " + e.name + " of " + parentName;
            }
            QJsonObject rec;
            try {
                rec = c.addEvidenceData(data, storageName(e), meta, ctx.actor);
            } catch (const std::exception &err) {
                // one entry the case cannot store (a name, a full disk) is reported; the others still are
                failed << QJsonObject{{"entry", e.name}, {"index", e.index}, {"error", "not stored: " + shown(QString::fromUtf8(err.what()))}};
                continue;
            }
            written += data.size();
            QJsonObject x{{"id", rec["id"]}, {"entry", e.name}, {"size", rec["size"]}, {"sha256", rec["sha256"]}};
            if (rec["duplicate"].toBool()) x["duplicate"] = true;
            if (e.isDir()) x["directory_entry"] = true;
            extracted << x;
        }
        const int remaining = int(matched.size()) - start - handled;
        QJsonObject listing{{"evidence", id},
                            {"patterns", QJsonArray::fromStringList(patterns)},
                            {"start", start},
                            {"max_bytes", maxBytes},
                            {"matched", int(matched.size())},
                            {"bytes_written", written},
                            {"extracted", extracted},
                            {"refused", refused},
                            {"failed", failed}};
        if (remaining > 0) listing["remaining"] = remaining;
        if (!stopped.isEmpty()) listing["stopped"] = stopped;
        writeJson(dir + "/extract.json", listing);
        QString tsv = "status\tentry\tevidence_or_reason\n";
        for (const QJsonValue &v : std::as_const(extracted))
            tsv += "extracted\t" + escapeTsv(v.toObject()["entry"].toString()) + "\t" + v.toObject()["id"].toString() + "\n";
        for (const QJsonValue &v : std::as_const(refused))
            tsv += "refused\t" + escapeTsv(v.toObject()["entry"].toString()) + "\t" + escapeTsv(v.toObject()["reason"].toString()) + "\n";
        for (const QJsonValue &v : std::as_const(failed))
            tsv += "failed\t" + escapeTsv(v.toObject()["entry"].toString()) + "\t" + escapeTsv(v.toObject()["error"].toString()) + "\n";
        writeFile(dir + "/extract.tsv", tsv.toUtf8());
        QString summary = QString("%1 of %2 matching entries extracted, %3 refused, %4 failed").arg(extracted.size()).arg(matched.size()).arg(refused.size()).arg(failed.size());
        if (!stopped.isEmpty()) summary += "; stopped: " + stopped["reason"].toString();
        c.sealDerived(dir, {{"summary", summary}}, ctx.actor);

        const QString listingFile = dir + "/extract.json";
        out["derived"] = derivedIdOf(dir);
        out["listing"] = listingFile;
        out["extracted_count"] = int(extracted.size());
        out["refused_count"] = int(refused.size());
        out["failed_count"] = int(failed.size());
        out["bytes_written"] = written;
        QJsonObject truncated;
        out["extracted"] = capped(extracted, kListCap, "extracted", listingFile, truncated);
        if (!refused.isEmpty()) out["refused"] = capped(refused, kListCap, "refused", listingFile, truncated);
        if (!failed.isEmpty()) out["failed"] = capped(failed, kListCap, "failed", listingFile, truncated);
        if (remaining > 0) {
            out["remaining"] = remaining;
            out["next"] = !stopped.isEmpty()
                              ? QString("%1: call again with start=%2 (and a larger max_bytes, or after freeing space), or narrow the patterns")
                                    .arg(stopped["reason"].toString())
                                    .arg(start + handled)
                              : QString("at most %1 entries per call: call again with start=%2, or narrow the patterns").arg(kCap).arg(start + handled);
        }
        if (!truncated.isEmpty()) out["truncated"] = truncated;
        return out;
    } catch (const std::exception &e) {
        // what was extracted before the error is evidence already: the failed listing still says which entries
        try {
            writeJson(dir + "/extract.json", QJsonObject{{"evidence", id}, {"extracted", extracted}, {"refused", refused}, {"failed", failed},
                                                         {"error", shown(QString::fromUtf8(e.what()))}});
        } catch (...) {
        }
        abandon(c, dir, ctx.actor, "apk.extract: " + shown(QString::fromUtf8(e.what())), {}, true, refusal(e));
    }
}

// --- apk.decode ---

// What apktool wrote, in regular files: links it left are counted nowhere (the artifact's record counts them)
QJsonObject countApktool(const QString &root) {
    int files = 0, smali = 0, res = 0, assets = 0, libs = 0, unknown = 0, dex = 0;
    QSet<QString> smaliDirs;
    const QDir base(root);
    for (const QString &file : regularFiles(root, root)) {
        const QString rel = base.relativeFilePath(file);
        ++files;
        const QString top = rel.section('/', 0, 0);
        if (top.startsWith("smali")) {
            smaliDirs.insert(top);
            if (rel.endsWith(".smali")) ++smali;
        } else if (top == "res") {
            ++res;
        } else if (top == "assets") {
            ++assets;
        } else if (top == "lib") {
            ++libs;
        } else if (top == "unknown") {
            ++unknown;
        } else if (!rel.contains('/') && rel.endsWith(".dex")) {
            ++dex;
        }
    }
    QStringList dirs(smaliDirs.begin(), smaliDirs.end());
    dirs.sort();
    return {{"files", files}, {"smali_files", smali}, {"smali_dirs", QJsonArray::fromStringList(dirs)}, {"res_files", res}, {"assets", assets},
            {"libs", libs}, {"unknown", unknown}, {"dex_files", dex}, {"manifest", plainFile(root, root + "/AndroidManifest.xml")}};
}

// What a decode answers: apktool's folder, or nebula's own (kind apk-decode)
QJsonObject decodeResult(Case &c, const QJsonObject &rec, bool reused) {
    const QString dir = c.derivedDir(rec["id"].toString());
    if (rec["kind"].toString() == "apk-decode") {
        QJsonObject out{{"evidence", rec["inputs"].toArray().first()}, {"derived", rec["id"]}, {"decoder", "nebula"}, {"dir", dir + "/decoded"},
                        {"package", rec["package"]}, {"counts", rec["counts"]}, {"warnings", rec["warnings"]}, {"tool_version", rec["tool_version"]},
                        {"reused", reused}, {"files", QJsonObject{{"decode", dir + "/decode.json"}}}};
        if (rec["warnings_count"].toInt() > rec["warnings"].toArray().size())
            out["truncated"] = QJsonObject{{"warnings", QString("%1 more, see %2/decode.json").arg(rec["warnings_count"].toInt() - rec["warnings"].toArray().size()).arg(dir)}};
        return out;
    }
    return {{"evidence", rec["inputs"].toArray().first()}, {"derived", rec["id"]}, {"decoder", "apktool"}, {"dir", dir + "/apktool"}, {"smali", rec["smali"]},
            {"counts", rec["counts"]}, {"tool_version", rec["tool_version"]}, {"reused", reused}};
}

// An apktool decode that can be read: sealed (Case::latestDerived) and ended without an error. Decodes sealed by
// older versions with a non-zero exit are partial: they are not reused or read.
bool cleanApktool(const QJsonObject &d) { return d["exit"].toInt() == 0; }

// nebula's own decode (Apk::decodeApk): the manifest and resources as text, res/xml files under their table names,
// the DEX string tables. What apk.manifest and apk.strings read when apktool cannot run, or failed on this APK.
QJsonObject nebulaDecode(Case &c, const QString &id, Ctx &ctx, bool force) {
    if (!force) {
        const QJsonObject prev = c.latestDerived("apk-decode", id, sameNebula);
        if (!prev.isEmpty()) return decodeResult(c, prev, true);
    }
    const QString file = c.evidenceFile(id);
    const QString dir = c.beginDerived("apk-decode", byNebula({{"inputs", QJsonArray{id}}, {"command", "apk.decode evidence=" + id + " decoder=nebula"}}));
    QJsonObject meta;
    try {
        const DecodedTree t = decodeApk(file);
        for (auto it = t.files.cbegin(); it != t.files.cend(); ++it) writeFile(dir + "/decoded/" + it.key(), it.value());
        QJsonObject sources;
        for (auto it = t.sources.cbegin(); it != t.sources.cend(); ++it) sources[it.key()] = it.value();
        writeJson(dir + "/decode.json",
                  {{"evidence", id},
                   {"derived", derivedIdOf(dir)},
                   {"decoder", "nebula " + nebulaVersion() + " (" + nebulaBuild() + "): binary XML, resource table and DEX string table readers"},
                   {"layout", "decoded/ as apktool lays it out: AndroidManifest.xml and res/xml files as text XML (attributes as Android reads "
                              "them, by resource id; unread:name for ones it does not), res/values*/ from resources.arsc, res/raw files, and "
                              "dex/<entry>.txt with each DEX string table, one string per line (line N is string N-1, escaped as in "
                              "entries.tsv). Assets are not copied."},
                   {"package", t.package},
                   {"counts", t.counts},
                   {"warnings", QJsonArray::fromStringList(t.warnings)},
                   {"sources", sources}});
        const QJsonObject n = t.counts;
        meta = QJsonObject{{"package", t.package},
                           {"counts", n},
                           {"warnings", QJsonArray::fromStringList(t.warnings.mid(0, 20))},
                           {"warnings_count", int(t.warnings.size())},
                           {"summary", QString("nebula decode: manifest, %1 strings in %2 other configurations, %3 res/xml and %4 res/raw files, %5 DEX "
                                               "string tables (%6 strings); %7 warnings")
                                           .arg(n["strings"].toInt())
                                           .arg(n["configs"].toInt())
                                           .arg(n["xml_files"].toInt())
                                           .arg(n["raw_files"].toInt())
                                           .arg(n["dex_files"].toInt())
                                           .arg(qint64(n["dex_strings"].toDouble()))
                                           .arg(t.warnings.size())}};
    } catch (const std::exception &e) {
        // nebula read the evidence and could not decode it: the attempt is kept, failed, with the reason
        abandon(c, dir, ctx.actor, "apk.decode decoder=nebula: " + toolText(QString::fromUtf8(e.what()), c), {}, true, refusal(e));
    }
    return decodeResult(c, sealOrAbandon(c, dir, meta, ctx.actor), false);
}

QJsonValue runDecode(const QJsonObject &p, Ctx &ctx) {
    Case &c = ctx.kase();
    const QString decoder = p["decoder"].toString().trimmed().isEmpty() ? QStringLiteral("apktool") : p["decoder"].toString().trimmed();
    if (decoder != "apktool" && decoder != "nebula") throw Error("decoder is apktool (the default) or nebula, not " + decoder.left(40));
    const QString id = evidenceParam(p, ctx, "apk.decode");
    if (decoder == "nebula") return nebulaDecode(c, id, ctx, p["force"].toBool());
    const bool smali = p["smali"].toBool(true);
    if (!p["force"].toBool()) {
        // a decode with smali serves a request without it too
        const QJsonObject prev = c.latestDerived("apktool", id, [&](const QJsonObject &d) { return (!smali || d["smali"].toBool()) && cleanApktool(d); });
        if (!prev.isEmpty()) return decodeResult(c, prev, true);
    }
    const ToolProbe apktool = usableTool("apktool", c);
    const QString file = c.evidenceFile(id);
    const QString dir = c.beginDerived("apktool", {{"inputs", QJsonArray{id}}, {"tool", "apktool"}, {"tool_version", apktool.version}});
    QStringList args{"d", "-f"};
    if (!smali) args << "-s";
    args << "-o" << dir + "/apktool" << file;
    RunOptions o;
    o.timeoutMs = 20 * 60 * 1000;
    o.cwd = dir;
    RunResult r;
    try {
        r = runTool(ctx, "apktool", args, o, dir);
    } catch (const std::exception &e) {
        abandon(c, dir, ctx.actor, "apk.decode: " + toolText(QString::fromUtf8(e.what()), c, apktool.path), {{"command", commandLine(apktool.path, args)}}, false,
                refusal(e));
    }
    const QJsonObject counts = countApktool(dir + "/apktool");
    QJsonObject meta{{"command", r.commandLine()}, {"smali", smali}, {"counts", counts}, {"exit", r.exitCode}};
    if (!r.started || r.timedOut || !counts["manifest"].toBool()) {
        // a manifest that is there only as a link (or a FIFO) is no decoded manifest: nothing will read it
        const QFileInfo manifest(dir + "/apktool/AndroidManifest.xml");
        const bool unreadable = isLink(manifest) || (manifest.exists() && !manifest.isFile());
        abandon(c, dir, ctx.actor,
                QString("apktool did not decode %1 (exit %2)%3: %4")
                    .arg(id)
                    .arg(r.exitCode)
                    .arg(unreadable ? QStringLiteral("; its AndroidManifest.xml is not a regular file, and a link is not followed") : QString(),
                         toolText(r.errText(800), c, apktool.path)),
                meta);
    }
    if (r.exitCode != 0) {
        // apktool stops at the first exception, after the manifest but before resources or code it had yet to write:
        // what it left is a partial decode, kept as failed (its output stays in the record) and read by nothing
        abandon(c, dir, ctx.actor,
                QString("apktool exited with code %1 on %2 after writing part of the decode: a decode that ends in an error can lack whole parts "
                        "(resources, code), so nothing reads it (apk.manifest and apk.strings use nebula's own decode instead): %3")
                    .arg(r.exitCode)
                    .arg(id, toolText(r.errText(800), c, apktool.path)),
                meta);
    }
    meta["summary"] = QString("apktool %1: %2 files, %3 smali files in %4 folders, %5 resources, %6 assets")
                          .arg(smali ? "with smali" : "resources only")
                          .arg(counts["files"].toInt())
                          .arg(counts["smali_files"].toInt())
                          .arg(counts["smali_dirs"].toArray().size())
                          .arg(counts["res_files"].toInt())
                          .arg(counts["assets"].toInt());
    return decodeResult(c, sealOrAbandon(c, dir, meta, ctx.actor), false);
}

// --- apk.decompile ---

QString packageRoot(const QStringList &segments) {
    static const QSet<QString> tlds{"com", "org", "net", "io", "de", "ru", "cn", "uk", "fr", "br", "me", "co", "app", "dev", "jp", "kr", "in", "nl",
                                    "it", "es", "pl", "info", "edu", "gov", "tv", "us", "ca", "au", "ch", "se", "id", "vn", "tw", "hk", "eu"};
    if (segments.isEmpty()) return "(default package)";
    if (segments.size() >= 2 && tlds.contains(segments[0])) return segments[0] + "." + segments[1];
    return segments[0];
}

QJsonValue runDecompile(const QJsonObject &p, Ctx &ctx) {
    Case &c = ctx.kase();
    const QString id = evidenceParam(p, ctx, "apk.decompile");
    const bool deobf = p["deobf"].toBool(false);
    const auto result = [&c](const QJsonObject &rec, bool reused) {
        const QString dir = c.derivedDir(rec["id"].toString());
        return QJsonObject{{"evidence", rec["inputs"].toArray().first()}, {"derived", rec["id"]}, {"dir", dir + "/jadx"}, {"sources", dir + "/jadx/sources"},
                           {"deobf", rec["deobf"]}, {"java_files", rec["java_files"]}, {"packages", rec["packages"]}, {"errors", rec["errors"]},
                           {"tool_version", rec["tool_version"]}, {"reused", reused}, {"files", QJsonObject{{"packages", dir + "/packages.json"}}}};
    };
    if (!p["force"].toBool()) {
        const QJsonObject prev = c.latestDerived("jadx", id, [&](const QJsonObject &d) { return d["deobf"].toBool() == deobf; });
        if (!prev.isEmpty()) return result(prev, true);
    }
    const ToolProbe jadx = usableTool("jadx", c);
    const QString file = c.evidenceFile(id);
    const QString dir = c.beginDerived("jadx", {{"inputs", QJsonArray{id}}, {"tool", "jadx"}, {"tool_version", jadx.version}});
    QStringList args{"-d", dir + "/jadx", "--show-bad-code"};
    if (deobf) args << "--deobf";
    args << file;
    RunOptions o;
    o.timeoutMs = 30 * 60 * 1000;
    o.cwd = dir;
    RunResult r;
    try {
        r = runTool(ctx, "jadx", args, o, dir);
    } catch (const std::exception &e) {
        abandon(c, dir, ctx.actor, "apk.decompile: " + toolText(QString::fromUtf8(e.what()), c, jadx.path), {{"command", commandLine(jadx.path, args)}}, false,
                refusal(e));
    }

    // what jadx wrote, in regular files: links it left are counted nowhere (the artifact's record counts them)
    QHash<QString, int> packages;
    int java = 0;
    const QString sources = dir + "/jadx/sources";
    const QDir srcDir(sources);
    for (const QString &f : regularFiles(dir, sources, {"*.java"})) {
        QStringList segs = srcDir.relativeFilePath(f).split('/');
        segs.removeLast();
        ++java;
        ++packages[packageRoot(segs)];
    }
    const int resources = int(regularFiles(dir, dir + "/jadx/resources").size());
    QList<std::pair<QString, int>> sorted;
    for (auto it = packages.begin(); it != packages.end(); ++it) sorted << std::pair{it.key(), it.value()};
    std::sort(sorted.begin(), sorted.end(), [](const auto &a, const auto &b) { return a.second != b.second ? a.second > b.second : a.first < b.first; });
    QJsonArray all, top;
    for (const auto &[name, count] : sorted) {
        all << QJsonObject{{"package", name}, {"java_files", count}};
        if (top.size() < 30) top << QJsonObject{{"package", name}, {"java_files", count}};
    }
    try {
        writeJson(dir + "/packages.json", QJsonObject{{"packages", all}});
    } catch (const std::exception &e) {
        abandon(c, dir, ctx.actor, "apk.decompile: " + QString::fromUtf8(e.what()), {{"command", r.commandLine()}, {"exit", r.exitCode}}, true, refusal(e));
    }
    // jadx ends with "finished with errors, count: N" when some methods did not decompile
    const QString log = QString::fromUtf8(r.out + "\n" + r.err);
    static const QRegularExpression errCount("errors?,?\\s+count:\\s*(\\d+)", QRegularExpression::CaseInsensitiveOption);
    const auto em = errCount.match(log);
    int errors = em.hasMatch() ? em.captured(1).toInt() : 0;
    if (!em.hasMatch())
        for (const QString &line : log.split('\n'))
            if (line.startsWith("ERROR")) ++errors;
    QJsonObject meta{{"command", r.commandLine()}, {"deobf", deobf}, {"java_files", java}, {"resources", resources}, {"packages", top},
                     {"errors", errors}, {"exit", r.exitCode}};
    if (!r.started || r.timedOut || java == 0)
        abandon(c, dir, ctx.actor, QString("jadx produced no Java sources for %1 (exit %2): %3").arg(id).arg(r.exitCode).arg(toolText(r.errText(800), c, jadx.path)),
                meta);
    QStringList topNames;
    for (int i = 0; i < top.size() && i < 5; ++i) topNames << top[i].toObject()["package"].toString();
    meta["summary"] = QString("jadx%1: %2 Java files, %3 decompilation errors; largest packages %4").arg(deobf ? " --deobf" : "").arg(java).arg(errors).arg(topNames.join(", "));
    return result(sealOrAbandon(c, dir, meta, ctx.actor), false);
}

// --- apk.manifest ---

// The decode apk.manifest and apk.strings read, and how it was chosen
struct Decoded {
    QJsonObject rec;   // its derived record
    QString dir;       // the folder in apktool's layout (apktool/ or decoded/)
    QString decoder;   // "apktool" or "nebula"
    QString note;      // why nebula's own decode was read: apktool cannot run, or failed on this APK
    QString id() const { return rec["id"].toString(); }
    bool empty() const { return rec.isEmpty(); }
};

Decoded decodedOf(Case &c, const QJsonObject &rec, const QString &note = {}) {
    const bool nebula = rec["kind"].toString() == "apk-decode";
    return {rec, c.derivedDir(rec["id"].toString()) + (nebula ? "/decoded" : "/apktool"), nebula ? "nebula" : "apktool", note};
}

// The newest apktool attempt on this evidence, whatever became of it
QJsonObject newestApktool(Case &c, const QString &id) {
    QJsonObject best;
    int newest = -1;
    for (const QJsonValue &v : c.derived()) {
        const QJsonObject d = v.toObject();
        if (d["kind"].toString() != "apktool" || d["inputs"].toArray() != QJsonArray{id}) continue;
        const int n = d["id"].toString().mid(2).toInt();
        if (n > newest) {
            newest = n;
            best = d;
        }
    }
    return best;
}

// nebula's own decode of this evidence: the newest one this build made, or a new one (through the dispatcher, which
// records the call like any other)
Decoded nebulaDecodeFor(Case &c, const QString &id, Ctx &ctx, const QString &note) {
    QJsonObject rec = c.latestDerived("apk-decode", id, sameNebula);
    if (rec.isEmpty()) rec = c.derivedItem(Fx::call("apk.decode", {{"evidence", id}, {"decoder", "nebula"}}, ctx).toObject()["derived"].toString());
    return decodedOf(c, rec, note);
}

// What apk.manifest and apk.strings read: the newest apktool decode that ended cleanly, or a new one without smali;
// nebula's own decode when apktool is not installed, cannot run, or failed on this APK (with the same apktool: it is
// not run again on every call, and apk.decode force=true tries it again). A refusal stays a refusal.
Decoded decodedFor(Case &c, const QString &id, Ctx &ctx) {
    const QJsonObject prev = c.latestDerived("apktool", id, cleanApktool);
    if (!prev.isEmpty()) return decodedOf(c, prev);
    QString why;
    const ToolProbe apktool = probeTool("apktool");
    const QJsonObject last = newestApktool(c, id);
    if (apktool.path.isEmpty()) {
        why = "apktool is not installed";
    } else if (apktool.broken) {
        why = "apktool is installed but cannot run (toolkit.doctor says why)";
    } else if (!last.isEmpty() && last["tool_version"].toString() == apktool.version && (last["status"].toString() == "failed" || !cleanApktool(last))) {
        why = QString("apktool %1 failed on this APK (%2)").arg(apktool.version, last["id"].toString());
    } else {
        try {
            // resources are enough here
            const QJsonObject r = Fx::call("apk.decode", {{"evidence", id}, {"smali", false}}, ctx).toObject();
            return decodedOf(c, c.derivedItem(r["derived"].toString()));
        } catch (const Refused &) {
            throw;
        } catch (const Error &) {
            const QJsonObject failed = newestApktool(c, id);
            why = "apktool failed on this APK" + (failed["status"].toString() == "failed" ? " (" + failed["id"].toString() + ")" : QString());
        }
    }
    try {
        return nebulaDecodeFor(c, id, ctx, why);
    } catch (const Refused &) {
        throw;
    } catch (const Error &e) {
        throw Error(why + ", and nebula's own decode failed too: " + e.message());
    }
}

QString manifestMarkdown(const QJsonObject &m) {
    // every value but the counts is the APK author's text: escaped (mdText, mdCell, mdCode), so none starts a heading,
    // a list item or a table row of its own
    const auto v = [&m](const char *k) { return mdText(m[k].toString()); };
    QString md = "# Manifest: " + v("package") + "\n\n";
    md += "Text from the APK is escaped as in entries.tsv (\\t, \\n, \\xHH).\n\n";
    md += QString("- Evidence %1, decoded in %2 by %3\n").arg(m["evidence"].toString(), m["decoded_from"].toString(), v("decoder"));
    if (m.contains("decoder_note")) md += "- nebula's own decode was read: " + v("decoder_note") + "\n";
    md += QString("- Version %1 (%2), min SDK %3, target SDK %4%5, compile SDK %6\n")
              .arg(v("version_name"), v("version_code"), v("min_sdk"), v("target_sdk"), m["target_sdk_assumed"].toBool() ? " (assumed)" : "", v("compile_sdk"));
    md += "- Label: " + v("label") + "\n- Launcher: " + v("launcher") + "\n";
    if (m.contains("shared_user_id")) md += "- sharedUserId: " + v("shared_user_id") + "\n";
    md += "\n## Application\n\n";
    const QJsonObject app = m["application"].toObject();
    for (auto it = app.begin(); it != app.end(); ++it)
        md += "- " + mdText(it.key()) + ": " + (it.value().isBool() ? QString(it.value().toBool() ? "true" : "false") : mdText(it.value().toString())) + "\n";
    md += "\n## Observations (to verify; not findings)\n\n";
    const QJsonArray obs = m["observations"].toArray();
    if (obs.isEmpty()) md += "None.\n";
    for (const QJsonValue &x : obs) {
        const QJsonObject o = x.toObject();
        md += "- **" + mdText(o["ref"].toString()) + "** " + mdText(o["fact"].toString()) + " (" + mdCode(o["where"].toString()) + ")\n";
    }
    const QJsonObject perms = m["permissions"].toObject();
    const QString dangerous = mdText(listOf(perms["dangerous"]), ", "), special = mdText(listOf(perms["special"]), ", ");
    md += QString("\n## Permissions\n\n%1 requested. Dangerous: %2. Special: %3.\n\n")
              .arg(perms["requested"].toArray().size())
              .arg(dangerous.isEmpty() ? QString("none") : dangerous, special.isEmpty() ? QString("none") : special);
    for (const QJsonValue &x : perms["declared"].toArray())
        md += "- declares " + mdText(x.toObject()["name"].toString()) + " (" + mdText(x.toObject()["protection_level"].toString()) + ")\n";
    md += "\n## Components\n\n| Type | Name | Exported | Why | Permission |\n|---|---|---|---|---|\n";
    for (const QJsonValue &x : m["components"].toArray()) {
        const QJsonObject c = x.toObject();
        md += QString("| %1 | %2 | %3 | %4 | %5 |\n")
                  .arg(mdCell(c["type"].toString()), mdCell(c["name"].toString()), c["exported"].toBool() ? "**yes**" : "no", mdCell(c["exported_reason"].toString()),
                       mdCell(c["permission"].toString()));
    }
    const QJsonArray links = m["deep_links"].toArray();
    if (!links.isEmpty()) {
        md += "\n## Deep links\n\n";
        for (const QJsonValue &x : links)
            md += "- " + mdCode(x.toObject()["uri"].toString()) + " → " + mdText(x.toObject()["component"].toString()) + " (" +
                  mdText(x.toObject()["kind"].toString()) + ")\n";
    }
    if (m.contains("network_security_config")) {
        const QJsonObject n = m["network_security_config"].toObject();
        md += "\n## Network security config (" + mdCode(n["file"].toString()) + ")\n\n";
        if (n.contains("error")) md += "- " + mdText(n["error"].toString()) + "\n";
        const QJsonObject b = n["base_config"].toObject();
        md += QString("- base-config: cleartext %1, trust anchors %2\n")
                  .arg(b["cleartext"].toBool() ? "permitted" : "not permitted", mdText(listOf(b["trust_anchors"]), ", "));
        for (const QJsonValue &x : n["domain_configs"].toArray()) {
            const QJsonObject d = x.toObject();
            QStringList anchors;
            for (const QJsonValue &a : d["trust_anchors"].toArray()) anchors << a.toObject()["src"].toString();
            md += QString("- %1: cleartext %2, trust anchors %3%4\n")
                      .arg(mdText(domainNames(d), ", "), d["cleartext"].toBool() ? "permitted" : "not permitted", mdText(anchors, ", "))
                      .arg(d.contains("pin_set") ? QString(", %1 pins (expires %2)")
                                                       .arg(d["pin_set"].toObject()["pins"].toArray().size())
                                                       .arg(mdText(d["pin_set"].toObject()["expiration"].toString()))
                                                 : QString());
        }
        if (n.contains("debug_overrides")) md += "- debug-overrides present\n";
    }
    return md;
}

QJsonObject compactManifest(const QJsonObject &m, const QString &dir) {
    QJsonObject out, truncated;
    const QString json = dir + "/manifest.json";
    for (const char *k : {"evidence", "derived", "decoded_from", "decoder", "decoder_note", "package", "version_code", "version_name", "min_sdk", "target_sdk",
                          "target_sdk_assumed", "max_sdk", "compile_sdk", "label", "shared_user_id", "application", "launcher", "counts", "backup_rules"})
        if (m.contains(k)) out[k] = m[k];
    const QJsonObject perms = m["permissions"].toObject();
    out["permissions"] = QJsonObject{{"requested", int(perms["requested"].toArray().size())}, {"dangerous", perms["dangerous"]}, {"special", perms["special"]},
                                     {"declared", capped(perms["declared"].toArray(), 20, "permissions.declared", json, truncated)}};
    out["exported"] = capped(m["exported"].toArray(), kListCap, "exported", json, truncated);
    QJsonArray links;
    for (const QJsonValue &v : m["deep_links"].toArray())
        links << QJsonObject{{"uri", v.toObject()["uri"]}, {"component", v.toObject()["component"]}, {"kind", v.toObject()["kind"]}};
    out["deep_links"] = capped(links, 50, "deep_links", json, truncated);
    if (m.contains("network_security_config")) {
        const QJsonObject n = m["network_security_config"].toObject();
        QJsonArray domains;
        for (const QJsonValue &v : n["domain_configs"].toArray()) {
            const QJsonObject d = v.toObject();
            QStringList anchors;
            for (const QJsonValue &a : d["trust_anchors"].toArray()) anchors << a.toObject()["src"].toString();
            QJsonObject x{{"domains", QJsonArray::fromStringList(domainNames(d))}, {"cleartext", d["cleartext"]}, {"trust_anchors", QJsonArray::fromStringList(anchors)}};
            if (d.contains("pin_set"))
                x["pins"] = QJsonObject{{"count", int(d["pin_set"].toObject()["pins"].toArray().size())}, {"expiration", d["pin_set"].toObject()["expiration"]}};
            domains << x;
        }
        QJsonObject b = n["base_config"].toObject();
        QStringList anchors;
        for (const QJsonValue &a : b["trust_anchors"].toArray()) anchors << a.toObject()["src"].toString();
        b["trust_anchors"] = QJsonArray::fromStringList(anchors);
        QJsonObject nsc{{"file", n["file"]}, {"base_config", b}, {"domain_configs", capped(domains, 30, "network_security_config.domain_configs", json, truncated)},
                        {"debug_overrides", n.contains("debug_overrides")}};
        if (n.contains("error")) nsc["error"] = n["error"];
        out["network_security_config"] = nsc;
    }
    out["observations"] = capped(m["observations"].toArray(), kListCap, "observations", json, truncated);
    out["files"] = QJsonObject{{"json", json}, {"md", dir + "/manifest.md"}};
    if (!truncated.isEmpty()) out["truncated"] = truncated;
    return out;
}

QJsonValue runManifest(const QJsonObject &p, Ctx &ctx) {
    Case &c = ctx.kase();
    const QString id = evidenceParam(p, ctx, "apk.manifest");
    const Decoded decoded = decodedFor(c, id, ctx);
    const QString decodedId = decoded.id();
    if (!p["force"].toBool()) {
        // the manifest read from this very decode: Case::latestDerived takes a derived input as well as evidence
        const QJsonObject prev = c.latestDerived("manifest", decodedId, [&](const QJsonObject &d) { return sameNebula(d) && d["inputs"].toArray() == QJsonArray{id, decodedId}; });
        if (!prev.isEmpty()) {
            const QString dir = c.derivedDir(prev["id"].toString());
            const QJsonObject m = readJsonFile(dir + "/manifest.json");
            if (!m.isEmpty()) {
                QJsonObject out = compactManifest(m, dir);
                out["reused"] = true;
                return out;
            }
        }
    }
    QJsonObject m = parseDecodedManifest(decoded.dir);
    const QString by = decoded.decoder == "apktool" ? "apktool " + decoded.rec["tool_version"].toString()
                                                    : "nebula's own decode (binary XML and resource table readers, nebula " + decoded.rec["tool_version"].toString() + ")";
    QJsonObject meta{{"inputs", QJsonArray{id, decodedId}},
                     {"decoder", decoded.decoder},
                     {"command", "parse AndroidManifest.xml" + QString(decoded.decoder == "apktool" ? ", apktool.yml" : "") + " and the resources they name, from " +
                                     decodedId + " (" + by + ")"}};
    if (!decoded.note.isEmpty()) meta["decoder_note"] = decoded.note;
    const QString dir = c.beginDerived("manifest", byNebula(meta));
    m["evidence"] = id;
    m["decoded_from"] = decodedId;
    m["decoder"] = by;
    if (!decoded.note.isEmpty()) m["decoder_note"] = decoded.note;
    m["derived"] = derivedIdOf(dir);
    try {
        writeJson(dir + "/manifest.json", m);
        writeFile(dir + "/manifest.md", manifestMarkdown(m).toUtf8());
    } catch (const std::exception &e) {
        abandon(c, dir, ctx.actor, "apk.manifest: " + QString::fromUtf8(e.what()), {}, false, refusal(e));
    }
    const QJsonObject counts = m["counts"].toObject();
    sealOrAbandon(c, dir,
                  {{"summary", QString("%1 %2: %3 exported components (%4 without a permission), %5 deep links, %6 observations; read from %7 (%8)")
                                   .arg(m["package"].toString(), m["version_name"].toString())
                                   .arg(counts["exported"].toInt())
                                   .arg(counts["exported_without_permission"].toInt())
                                   .arg(counts["deep_links"].toInt())
                                   .arg(m["observations"].toArray().size())
                                   .arg(decodedId, decoded.decoder)}},
                  ctx.actor);
    return compactManifest(m, dir);
}

// --- apk.strings ---

// Well-known libraries: their URLs and constants are the library's, not the app's; skipped unless asked for
const QStringList &libraryPrefixes() {
    static const QStringList l{"android/", "androidx/", "kotlin/", "kotlinx/", "com/google/android/material/", "com/google/android/gms/",
                               "com/google/firebase/", "com/google/gson/", "com/google/protobuf/", "com/google/common/", "com/google/errorprone/",
                               "com/google/crypto/tink/", "com/google/android/datatransport/", "com/google/android/play/", "com/google/zxing/",
                               "okhttp3/", "okio/", "retrofit2/", "com/squareup/", "io/reactivex/", "rx/", "dagger/", "javax/", "org/jetbrains/",
                               "org/intellij/", "com/facebook/", "org/apache/", "org/json/", "io/flutter/", "com/fasterxml/", "org/bouncycastle/",
                               "org/slf4j/", "ch/qos/", "com/bumptech/glide/", "coil/", "io/grpc/", "j$/", "_COROUTINE/", "com/airbnb/lottie/",
                               "io/sentry/", "com/microsoft/appcenter/", "org/greenrobot/", "com/jakewharton/", "timber/", "io/ktor/",
                               "org/chromium/", "org/webrtc/", "com/journeyapps/"};
    return l;
}

// A file apk.strings reads: one in an artifact folder (path), or an entry of the evidence itself (entry >= 0), read
// from the archive when nebula's own decode, which copies no assets, is what was read
struct ScanFile {
    QString path, source;
    int entry = -1;     // index in the evidence's ZIP directory
    QString display;    // what the hits name as their file: relative to the case, or "E-0001!/assets/config.json"
};

// The entries apktool copies to assets/ and unknown/: what nebula's own decode leaves in the archive
QString archiveSource(const ZipEntry &e) {
    if (e.isDir()) return {};
    const QString n = e.name;
    if (n.startsWith("assets/")) return "assets";
    static const QRegularExpression rootDex("^classes\\d*\\.dex$");
    if (n == "AndroidManifest.xml" || n == "resources.arsc" || rootDex.match(n).hasMatch() || n.startsWith("res/") || n.startsWith("lib/") ||
        n.startsWith("META-INF/"))
        return {};
    return "unknown";
}

// <string name="client_secret">…</string>: a value named like a credential, which the text rules cannot see. The
// hit is built like the ones Patterns::secrets makes: masked value, the case-keyed fingerprint, and where the value
// sits in `text` (offset and length; -1 when entities make the text differ from the value).
QList<Patterns::Hit> resourceSecrets(const QString &text) {
    QList<Patterns::Hit> out;
    static const QRegularExpression secretName("(?i)(?:secret|token|passw(?:or)?d|api_?key|apikey|private_?key|access_?key|auth_?key|signing_?key|"
                                               "encryption_?key|credential)");
    QXmlStreamReader r(text);
    while (!r.atEnd()) {
        r.readNext();
        if (!r.isStartElement() || r.name() != u"string") continue;
        const QString name = r.attributes().value("name").toString();
        const int line = int(r.lineNumber());
        const qsizetype start = qsizetype(r.characterOffset());   // just after the start tag
        const QString value = r.readElementText(QXmlStreamReader::IncludeChildElements).trimmed();
        if (!secretName.match(name).hasMatch() || value.size() < 12 || value.contains(' ') || value.startsWith('@') || Patterns::entropy(value) < 3.0)
            continue;
        Patterns::Hit h;
        h.kind = "secret";
        h.rule = "resource-secret";
        h.value = Patterns::mask(value);
        h.fingerprint = Patterns::fingerprint(value);
        h.line = line;
        const qsizetype at = text.indexOf(value, start);
        if (at >= 0 && at + value.size() <= qsizetype(r.characterOffset())) {
            h.offset = int(at);
            h.length = int(value.size());
            h.column = int(at - (at > 0 ? text.lastIndexOf('\n', at - 1) : -1));
        }
        out << h;
    }
    return out;
}

QString stringsMarkdown(const QJsonObject &s) {
    // values and file names are the APK's text: escaped like entries.tsv (mdText, mdCell, mdCode)
    QString md = "# Strings: addresses and secrets in " + mdText(s["evidence"].toString()) + "\n\n";
    md += "Inputs: " + mdText(listOf(s["inputs"]), ", ") + ". Resources from: " + mdText(s["resources_source"].toString()) +
          ". Code from: " + mdText(s["code_source"].toString()) + ". Secret values are masked; the evidence holds them. Text from the APK is escaped as "
          "in entries.tsv (\\t, \\n, \\xHH).\n\n";
    if (s.contains("decoder_note")) md += "nebula's own decode was read: " + mdText(s["decoder_note"].toString()) + ".\n\n";
    const QJsonObject counts = s["counts"].toObject();
    md += "| Kind | Hits |\n|---|---|\n";
    for (auto it = counts.begin(); it != counts.end(); ++it) md += QString("| %1 | %2 |\n").arg(mdCell(it.key())).arg(it.value().toInt());
    md += "\n## Hosts\n\n| Host | Hits | In scope |\n|---|---|---|\n";
    for (const QJsonValue &v : s["hosts"].toArray())
        md += QString("| %1 | %2 | %3 |\n").arg(mdCode(v.toObject()["host"].toString(), true)).arg(v.toObject()["count"].toInt()).arg(v.toObject()["in_scope"].toBool() ? "yes" : "no");
    md += "\n## Secrets (masked)\n\n";
    int n = 0;
    for (const QJsonValue &v : s["hits"].toArray()) {
        const QJsonObject h = v.toObject();
        if (h["kind"].toString() != "secret") continue;
        if (n++ >= 500) break;
        md += QString("- %1 %2 at %3\n").arg(mdText(h["rule"].toString()), mdCode(h["value"].toString()), mdCode(h["file"].toString() + ":" + QString::number(h["line"].toInt())));
    }
    if (n == 0) md += "None.\n";
    md += "\n## URLs and endpoints\n\n";
    n = 0;
    for (const QJsonValue &v : s["hits"].toArray()) {
        const QJsonObject h = v.toObject();
        if (h["kind"].toString() == "secret") continue;
        if (n++ >= 2000) {
            md += "- … more in strings.json\n";
            break;
        }
        md += QString("- %1 %2 at %3\n").arg(mdText(h["kind"].toString()), mdCode(h["value"].toString()), mdCode(h["file"].toString() + ":" + QString::number(h["line"].toInt())));
    }
    return md;
}

// The scope's hosts as Case::hostInScope applies them now (none while scope.json does not match the custody log): what
// the in_scope flags of apk.strings stand on, so a result made under another scope is not reused
QJsonArray scopeHosts(const Case &c) {
    QStringList out;
    for (const QJsonValue &v : c.scope()["targets"].toObject()["hosts"].toArray())
        if (c.hostInScope(v.toString())) out << v.toString();
    out.sort();
    out.removeDuplicates();
    return QJsonArray::fromStringList(out);
}

QJsonValue runStrings(const QJsonObject &p, Ctx &ctx) {
    Case &c = ctx.kase();
    const QString id = evidenceParam(p, ctx, "apk.strings");
    const bool libraries = p["libraries"].toBool(false);
    const int maxFiles = std::clamp(p["max_files"].toInt(20000), 1, 200000);
    const QJsonObject jadx = c.latestDerived("jadx", id);
    // without jadx output the code is read from smali: an older decode with smali serves better than a newer one without
    Decoded decoded;
    if (jadx.isEmpty()) {
        const QJsonObject smali = c.latestDerived("apktool", id, [](const QJsonObject &d) { return d["smali"].toBool() && cleanApktool(d); });
        if (!smali.isEmpty()) decoded = decodedOf(c, smali);
    }
    if (decoded.empty()) decoded = decodedFor(c, id, ctx);
    const bool nebula = decoded.decoder == "nebula";
    QJsonArray inputs{id, decoded.id()};
    if (!jadx.isEmpty()) inputs << jadx["id"];
    const QJsonArray scope = scopeHosts(c);
    if (!p["force"].toBool()) {
        // read from the same decode and decompilation, with the same options, under the same scope
        const QJsonObject prev = c.latestDerived("strings", id, [&](const QJsonObject &d) {
            return sameNebula(d) && d["inputs"].toArray() == inputs && d["libraries"].toBool() == libraries && d["max_files"].toInt() == maxFiles &&
                   d["scope_hosts"].toArray() == scope;
        });
        if (!prev.isEmpty()) {
            const QString dir = c.derivedDir(prev["id"].toString());
            QJsonObject out = readJsonFile(dir + "/result.json");
            if (!out.isEmpty()) {
                out["reused"] = true;
                return out;
            }
        }
    }

    // what to read: resources and assets from the decode, then the app's code (jadx, else smali, else the DEX string
    // tables of nebula's own decode). Regular files only, reached without a link (regularFiles): a link in a tool's
    // output can lead anywhere on this machine.
    const QString tree = decoded.dir;
    const QDir caseDir(c.dir());
    QList<ScanFile> files;
    const auto addFile = [&files, &caseDir](const QString &path, const QString &source) { files << ScanFile{path, source, -1, caseDir.relativeFilePath(path)}; };
    const auto addTree = [&](const QString &root, const QString &source, const QStringList &filters = {}) {
        for (const QString &f : regularFiles(tree, root, filters)) addFile(f, source);
    };
    if (plainFile(tree, tree + "/AndroidManifest.xml")) addFile(tree + "/AndroidManifest.xml", "manifest");
    const QString resDir = tree + "/res";
    for (const QString &d : plainDirs(tree, resDir)) {
        if (d == "values") addTree(resDir + "/" + d, "resources", {"*.xml"});
        else if (d.startsWith("values-")) addTree(resDir + "/" + d, "resources", {"strings.xml"});
        else if (d == "xml" || d.startsWith("xml-") || d == "raw" || d.startsWith("raw-")) addTree(resDir + "/" + d, "resources");
    }
    const QString evidenceFile = c.evidenceFile(id);
    ZipDirectory zip;
    int entriesNotRead = 0;
    if (nebula) {
        // nebula's decode copies no assets: they are read from the archive, and the hits name them as E-0001!/<entry>
        try {
            zip = readZipDirectory(evidenceFile);
        } catch (const Error &e) {
            throw Error(id + " is not a readable ZIP archive: " + e.message());
        }
        QSet<QString> decodedEntries;
        for (const QJsonValue &v : readJsonFile(c.derivedDir(decoded.id()) + "/decode.json")["sources"].toObject()) decodedEntries.insert(v.toString());
        for (const QString &source : {QStringLiteral("assets"), QStringLiteral("unknown")})
            for (const ZipEntry &e : std::as_const(zip.entries)) {
                if (archiveSource(e) != source || decodedEntries.contains(e.name)) continue;
                if (!e.problem.isEmpty() || e.encrypted()) {
                    ++entriesNotRead;
                    continue;
                }
                files << ScanFile{{}, source, e.index, id + "!/" + e.name};
            }
    } else {
        addTree(tree + "/assets", "assets");
        addTree(tree + "/unknown", "unknown");
    }
    QString codeSource = "none";
    int librariesSkipped = 0;
    const auto addCode = [&](const QString &base, const QString &root, const QString &relTo, const QStringList &filters) {
        const QDir relDir(relTo);
        for (const QString &f : regularFiles(base, root, filters)) {
            QString rel = relDir.relativeFilePath(f);
            if (relTo == tree) rel = rel.section('/', 1);   // smali_classes2/okhttp3/... -> okhttp3/...
            bool lib = false;
            for (const QString &prefix : libraryPrefixes()) lib |= rel.startsWith(prefix);
            if (lib && !libraries) {
                ++librariesSkipped;
                continue;
            }
            addFile(f, "code");
        }
    };
    QString codeNote;
    if (!jadx.isEmpty()) {
        codeSource = "jadx " + jadx["id"].toString();
        const QString jadxDir = c.derivedDir(jadx["id"].toString());
        addCode(jadxDir, jadxDir + "/jadx/sources", jadxDir + "/jadx/sources", {"*.java"});
    } else if (nebula) {
        const QStringList dex = regularFiles(tree, tree + "/dex", {"*.txt"});
        if (!dex.isEmpty()) {
            codeSource = "DEX string tables in " + decoded.id() + " (nebula's own decode; apk.decompile gives Java sources)";
            for (const QString &f : dex) addFile(f, "code");
            // every class's constants share one table: there is no package to leave a library out by
            if (!libraries) codeNote = "the DEX string tables hold the constants of every class, libraries included: libraries=false cannot leave them out";
        }
    } else {
        for (const QString &d : plainDirs(tree, tree, {"smali*"})) {
            codeSource = "smali in " + decoded.id() + " (no jadx output: apk.decompile gives Java sources)";
            addCode(tree, tree + "/" + d, tree, {"*.smali"});
        }
    }

    constexpr qint64 kMaxRead = 4ll << 20;
    constexpr qint64 kMaxDexRead = 64ll << 20;   // a DEX string table is the whole of the code's text: read in 4 MiB pieces
    constexpr int kMaxHits = 20000;
    QJsonArray hits;
    QJsonObject counts;
    QMap<QString, QJsonObject> hosts;
    int scanned = 0, binary = 0, cutFiles = 0, hitsDropped = 0, unreadable = 0;
    QJsonObject bySource;
    const auto record = [&](const Patterns::Hit &h, const ScanFile &sf) {
        counts[h.kind] = counts[h.kind].toInt() + 1;
        QJsonObject o = Patterns::toJson(h);
        o["file"] = sf.display;
        o["source"] = sf.source;
        // the host as the case's scope reads it (Case::normalizedHost): one that parsers could read differently
        // is listed as QUrl sees it, and never as in scope
        QString host;
        if (h.kind == "url") host = QUrl(h.value).host().toLower();
        else if (h.kind == "ip") host = h.value;
        const QString normal = Case::normalizedHost(host);
        if (!normal.isEmpty()) host = normal;
        if (!host.isEmpty()) {
            const bool in = !normal.isEmpty() && c.hostInScope(normal);
            o["host"] = host;
            o["in_scope"] = in;
            QJsonObject &e = hosts[host];
            e["host"] = host;
            e["count"] = e["count"].toInt() + 1;
            e["in_scope"] = in;
            QJsonArray where = e["files"].toArray();
            if (where.size() < 5 && !where.contains(sf.display)) where << sf.display;
            e["files"] = where;
        }
        if (hits.size() < kMaxHits) hits << o;
        else ++hitsDropped;
    };
    // one piece of a file's text: lineBase lines and offsetBase characters come before it
    const auto scan = [&](const QString &text, const ScanFile &sf, int lineBase, int offsetBase) {
        QList<Patterns::Hit> found = Patterns::addresses(text, 2000);
        QList<Patterns::Hit> secrets = Patterns::secrets(text, 500);
        if (sf.source == "resources" && sf.display.endsWith("/strings.xml")) {
            // a value the text rules already found is reported once (the same value has the same fingerprint)
            QSet<QString> known;
            for (const Patterns::Hit &h : std::as_const(secrets)) known.insert(h.fingerprint);
            for (const Patterns::Hit &h : resourceSecrets(text))
                if (!known.contains(h.fingerprint)) secrets << h;
        }
        found += secrets;
        for (Patterns::Hit h : std::as_const(found)) {
            if (h.line > 0) h.line += lineBase;
            if (h.offset >= 0) h.offset += offsetBase;
            record(h, sf);
        }
    };
    const int notRead = std::max(0, int(files.size()) - maxFiles);
    for (int i = 0; i < files.size() && i < maxFiles; ++i) {
        const ScanFile &sf = files[i];
        const bool dexTable = nebula && sf.source == "code";
        const qint64 cap = dexTable ? kMaxDexRead : kMaxRead;
        QByteArray data;
        if (sf.entry >= 0) {
            try {
                data = readZipEntry(evidenceFile, zip.entries[sf.entry], cap + 1);
            } catch (const Error &) {
                ++unreadable;
                continue;
            }
        } else {
            data = readCapped(sf.path, cap + 1);
        }
        if (data.size() > cap) {
            data.truncate(cap);
            ++cutFiles;
        }
        if (data.left(8192).contains('\0')) {
            ++binary;
            continue;
        }
        ++scanned;
        bySource[sf.source] = bySource[sf.source].toInt() + 1;
        if (!dexTable) {
            scan(QString::fromUtf8(data), sf, 0, 0);
            continue;
        }
        // pieces end at a line break, so every string is read whole and its line stays its index + 1
        int lineBase = 0, offsetBase = 0;
        for (qsizetype at = 0; at < data.size();) {
            qsizetype end = std::min<qsizetype>(data.size(), at + kMaxRead);
            if (end < data.size()) {
                const qsizetype nl = data.lastIndexOf('\n', end - 1);
                if (nl >= at) end = nl + 1;
            }
            const QByteArray piece = data.mid(at, end - at);
            const QString text = QString::fromUtf8(piece);
            scan(text, sf, lineBase, offsetBase);
            lineBase += int(piece.count('\n'));
            offsetBase += int(text.size());
            at = end;
        }
    }

    QJsonArray hostList;
    QList<QJsonObject> hostsSorted = hosts.values();
    std::sort(hostsSorted.begin(), hostsSorted.end(), [](const QJsonObject &a, const QJsonObject &b) {
        return a["count"].toInt() != b["count"].toInt() ? a["count"].toInt() > b["count"].toInt() : a["host"].toString() < b["host"].toString();
    });
    int inScope = 0;
    for (const QJsonObject &h : std::as_const(hostsSorted)) {
        hostList << h;
        if (h["in_scope"].toBool()) ++inScope;
    }

    const QString resourcesSource = nebula ? decoded.id() + " (nebula's own decode; assets read from the archive)" : decoded.id() + " (apktool)";
    QJsonObject meta{{"inputs", inputs},
                     {"decoder", decoded.decoder},
                     {"command", "Patterns::addresses and Patterns::secrets over the resources, assets and code of " + id + ", from " + resourcesSource}};
    if (!decoded.note.isEmpty()) meta["decoder_note"] = decoded.note;
    const QString dir = c.beginDerived("strings", byNebula(meta));
    QJsonObject limits{{"files_listed", int(files.size())}, {"files_not_read", notRead}, {"max_files", maxFiles}, {"files_cut", cutFiles},
                       {"hits_dropped", hitsDropped}, {"libraries_skipped", librariesSkipped}, {"binary_skipped", binary}};
    if (nebula) {
        limits["entries_not_read"] = entriesNotRead;   // entries with a problem (overlapping, out of bounds) or encrypted
        limits["entries_unreadable"] = unreadable;
    }
    QJsonObject full{{"evidence", id},          {"derived", derivedIdOf(dir)},     {"inputs", inputs},         {"resources_source", resourcesSource},
                     {"code_source", codeSource}, {"counts", counts},               {"files_scanned", scanned}, {"files_by_source", bySource},
                     {"limits", limits},         {"hosts", hostList},               {"hits", hits}};
    if (!decoded.note.isEmpty()) full["decoder_note"] = decoded.note;
    QString hostsTxt;
    for (const QJsonValue &v : hostList)
        hostsTxt += QString("%1\t%2\t%3\n")
                        .arg(escapeTsv(v.toObject()["host"].toString()))
                        .arg(v.toObject()["count"].toInt())
                        .arg(v.toObject()["in_scope"].toBool() ? "in-scope" : "out-of-scope");

    // the result: secrets first, then what is in scope, then the rest
    const QString json = dir + "/strings.json";
    const auto rank = [](const QJsonObject &h) {
        if (h["kind"].toString() == "secret") return 0;
        if (h["in_scope"].toBool()) return 1;
        if (h["kind"].toString() == "endpoint") return 2;
        return 3;
    };
    QList<QJsonObject> ordered;
    for (const QJsonValue &v : std::as_const(hits)) ordered << v.toObject();
    std::stable_sort(ordered.begin(), ordered.end(), [&](const QJsonObject &a, const QJsonObject &b) { return rank(a) < rank(b); });
    QJsonArray top, secretsOut;
    for (const QJsonObject &h : std::as_const(ordered)) {
        if (h["kind"].toString() == "secret" && secretsOut.size() < kListCap) secretsOut << h;
        if (top.size() < kListCap) top << h;
    }
    QJsonObject out{{"evidence", id},
                    {"derived", derivedIdOf(dir)},
                    {"inputs", inputs},
                    {"decoder", decoded.decoder},
                    {"resources_source", resourcesSource},
                    {"code_source", codeSource},
                    {"counts", counts},
                    {"files_scanned", scanned},
                    {"files_by_source", bySource},
                    {"limits", limits},
                    {"hosts_in_scope", inScope},
                    {"hosts_out_of_scope", int(hostList.size()) - inScope},
                    {"reused", false}};
    if (!decoded.note.isEmpty()) out["decoder_note"] = decoded.note;
    QJsonObject truncated;
    out["hosts"] = capped(hostList, kListCap, "hosts", dir + "/hosts.txt", truncated);
    out["secrets"] = secretsOut;
    out["hits"] = top;
    if (hits.size() > top.size()) truncated["hits"] = QString("%1 more, see %2").arg(hits.size() - top.size()).arg(json);
    if (hitsDropped > 0) truncated["hits_not_kept"] = QString("%1 beyond the %2 kept in %3").arg(hitsDropped).arg(kMaxHits).arg(json);
    if (notRead > 0) truncated["files"] = QString("%1 files not read (max_files=%2)").arg(notRead).arg(maxFiles);
    QStringList notes;
    if (librariesSkipped > 0 && !libraries) notes << QString("%1 files of well-known libraries were skipped (libraries=true reads them)").arg(librariesSkipped);
    if (!codeNote.isEmpty()) notes << codeNote;
    if (codeSource == "none")
        notes << "no code was read: apk.decompile gives Java sources, apk.decode smali=true gives smali, apk.decode decoder=nebula the DEX string tables";
    if (!notes.isEmpty()) out["note"] = notes.join("; ");
    if (!truncated.isEmpty()) out["truncated"] = truncated;
    out["files"] = QJsonObject{{"json", json}, {"md", dir + "/strings.md"}, {"hosts", dir + "/hosts.txt"}};
    try {
        writeJson(json, full);
        writeFile(dir + "/strings.md", stringsMarkdown(full).toUtf8());
        writeFile(dir + "/hosts.txt", hostsTxt.toUtf8());
        writeJson(dir + "/result.json", out);
    } catch (const std::exception &e) {
        abandon(c, dir, ctx.actor, "apk.strings: " + QString::fromUtf8(e.what()), {}, false, refusal(e));
    }
    sealOrAbandon(c, dir,
                  {{"summary", QString("%1 files: %2 URLs, %3 endpoints, %4 IPs, %5 secrets (masked); %6 hosts, %7 in scope; read from %8")
                                   .arg(scanned)
                                   .arg(counts["url"].toInt())
                                   .arg(counts["endpoint"].toInt())
                                   .arg(counts["ip"].toInt())
                                   .arg(counts["secret"].toInt())
                                   .arg(hostList.size())
                                   .arg(inScope)
                                   .arg(decoded.id() + " (" + decoded.decoder + ")")},
                   {"libraries", libraries},
                   {"max_files", maxFiles},
                   {"scope_hosts", scope}},
                  ctx.actor);
    return out;
}

} // namespace

QList<Method> apkMethods() {
    const QJsonObject evidence = str("the APK: an evidence id (E-0001) or a path, which is acquired as evidence first");
    const QJsonObject force = boolean("do the work again even if this evidence was already examined the same way");
    QList<Method> m;
    m << Method{"apk.triage",
                "Structure and identity of an APK without decompiling it (MASTG static analysis): the ZIP central directory read and checked "
                "by nebula (unzip when it refuses the file), DEX files with their version and counts, native libraries by ABI, frameworks "
                "(Flutter, React Native and Hermes, Xamarin/.NET, Unity/IL2CPP, Cordova, Capacitor, NativeScript, Kotlin, ...), commercial "
                "protector names (identification only), notable assets, container anomalies, build metadata, the package identity "
                "(aapt2 badging) and the signature (signing block, apksigner: schemes v1-v4, signer certificates, debug certificate). Missing "
                "tools, and tools that cannot run, are reported as not checked (a later call redoes the triage once they can). Writes derived "
                "kind apk-triage (triage.json, triage.md, entries.tsv).",
                schema({{"evidence", evidence}, {"force", force}}, {"evidence"}), Method::Write, true, runTriage};
    m << Method{"apk.extract",
                "Extracts entries of an APK as new evidence, children of the APK (parent, source E-0001!/entry), so native.* and web.* can "
                "examine them: native libraries, JavaScript bundles, embedded DEX or APKs. Each entry's size and CRC-32 are checked against "
                "the central directory. Entry names that climb out of the archive or are absolute, and entries that overlap another or "
                "point outside the archive, are refused; an entry that cannot be read or stored is reported and the others go on. A "
                "directory entry that holds data is extracted only by its exact name. At most 200 entries and max_bytes per call (start= "
                "pages on; it also stops while the case's disk has less than 256 MiB free). Writes derived kind apk-extract with the "
                "listing of every entry extracted, refused, failed or not reached (extract.json, extract.tsv), and custody points to it.",
                schema({{"evidence", evidence},
                        {"entries", arr("entry globs: lib/*/*.so, assets/*.bundle, classes*.dex; * and ? stay within a folder, ** crosses folders, "
                                        "a pattern without / matches file names anywhere; a directory entry only by its exact name")},
                        {"start", num("skip this many matching entries (to page past the 200-entry cap)")},
                        {"max_bytes", num("write at most this many bytes of entries in this call (default 2147483648, 2 GiB)")}},
                       {"evidence", "entries"}),
                Method::Write, true, runExtract};
    m << Method{"apk.decode",
                "Decodes an APK with apktool (apktool d -f [-s] -o <derived>/apktool): the manifest and resources as text, assets, native "
                "libraries and, unless smali=false, smali code. Returns the folder and counts. Derived kind apktool; up to 20 minutes. "
                "An apktool run that exits with an error is a failed artifact (its output kept), never a decode. decoder=nebula decodes "
                "with nebula's own readers instead, no tool needed: the manifest and res/xml files as text, values from resources.arsc, "
                "res/raw files and the DEX string tables (derived kind apk-decode: decoded/, decode.json with what did not add up).",
                schema({{"evidence", evidence},
                        {"decoder", str("apktool (default) or nebula")},
                        {"smali", boolean("apktool: decode DEX to smali (default true); false keeps resources only, faster")},
                        {"force", force}},
                       {"evidence"}),
                Method::Write, true, runDecode};
    m << Method{"apk.decompile",
                "Decompiles an APK's DEX to Java with jadx (jadx -d <derived>/jadx --show-bad-code [--deobf]). Returns the number of Java "
                "files, the largest top-level packages and how many methods jadx could not decompile. Derived kind jadx; up to 30 minutes.",
                schema({{"evidence", evidence}, {"deobf", boolean("rename obfuscated identifiers (jadx --deobf)")}, {"force", force}}, {"evidence"}),
                Method::Write, true, runDecompile};
    m << Method{"apk.manifest",
                "Reads the decoded manifest (an apktool decode is reused, or made without smali; when apktool is missing, cannot run or "
                "fails on the APK, nebula's own decode, and the result says which in decoder and decoder_note): package, versions, SDK "
                "levels, permissions "
                "(dangerous and special ones flagged, custom ones with their protection level), application flags (debuggable, allowBackup, "
                "cleartext, backup rules, extractNativeLibs), every component with its effective export state (explicit, or implicit through "
                "intent filters before targetSdk 31, providers before 17), permissions, intent filters, deep links and App Links, provider "
                "authorities, FileProvider paths, and the network security config (cleartext per domain, trust anchors, pin sets with "
                "expiration, debug-overrides). Returns observations: facts with a MASVS v2 reference for the analyst to verify and turn "
                "into findings. Derived kind manifest (manifest.json, manifest.md).",
                schema({{"evidence", evidence}, {"force", force}}, {"evidence"}), Method::Write, true, runManifest};
    m << Method{"apk.strings",
                "Finds addresses (URLs, API paths, IPs) and secrets (masked; the evidence holds them) in the decoded manifest, resources "
                "(strings, xml, raw), assets and the app's code (jadx sources when apk.decompile ran, else smali, else the DEX string tables of "
                "nebula's own decode when apktool cannot decode the APK), with file:line for each hit, "
                "hosts with whether they are in the case scope, and counts per kind. Well-known library packages are skipped unless "
                "libraries=true. Files read and hits kept are capped, and the result says what was cut. A result made under other scope "
                "hosts is not reused. Derived kind strings (strings.json, strings.md, hosts.txt).",
                schema({{"evidence", evidence}, {"libraries", boolean("also read well-known library packages in the code (default false)")},
                        {"max_files", num("read at most this many files (default 20000)")}, {"force", force}},
                       {"evidence"}),
                Method::Write, true, runStrings};
    return m;
}

} // namespace Fx
