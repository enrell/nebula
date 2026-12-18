#pragma once
#include "fx.h"
#include <QByteArray>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QMap>
#include <QString>
#include <QStringList>

// Static examination of Android packages (OWASP MASTG static analysis, mapped to MASVS v2):
//
//   apk.triage     structure and identity without decompiling (ZIP directory, DEX headers, native libraries,
//                  frameworks, protectors, aapt2 badging, apksigner verification)
//   apk.extract    entries as evidence of their own, children of the APK (for native.* and web.*), with a listing of
//                  what was extracted, refused and not read (derived kind apk-extract)
//   apk.decode     apktool: manifest, resources, smali; or decoder=nebula: nebula's own readers (manifest,
//                  resources, DEX string tables; derived kind apk-decode)
//   apk.decompile  jadx: Java sources
//   apk.manifest   the decoded manifest and network security config, with MASVS-referenced observations
//   apk.strings    addresses and secrets (masked) in resources, assets and code, with file:line
//
// They only read the case's evidence and write derived artifacts (Method::Write): nothing reaches a host or a device.
// Without force=true a step reuses the newest usable artifact made from the same input the same way, older ones
// included (Case::latestDerived with a condition): with the same options, by the same nebula version and build
// (NEBULA_BUILD) for what nebula reads itself, under the same scope hosts for apk.strings, and for apk.triage only while
// the tools it could not run still cannot. A tool that cannot run at all (Runner's probeTool) stops a step before an
// artifact is begun; one that runs and fails, or exits with an error, leaves a failed artifact (Case::failDerived) that
// nothing reuses (an apktool decode sealed by an older version after a non-zero exit is not read either). A tool's
// message kept in a record names no folder outside the case: those paths become <path>. apk.manifest
// and apk.strings do not depend on apktool: when it cannot run, or failed on this APK, they read the binary manifest,
// resources.arsc and the DEX string tables with nebula's own readers (an apk-decode artifact), and say so. A refusal
// stays a refusal (Fx::Refused). Secrets are shown masked with the case-keyed fingerprint (Patterns), never a plain
// hash, and what a tool wrote is read only through regular files: never through a link it left, nor from a FIFO,
// socket or device. The methods are declared in apkMethods() (fx.h). What is declared here is the parsing they share,
// public so the tests can run it on fixtures without a case or any external tool.
namespace Fx::Apk {

// One entry of a ZIP central directory. The values are what the archive claims: `problem` says why the entry cannot
// be read (an offset or size that points outside the entries area, or data that overlaps another entry's), and
// readZipEntry refuses those entries.
struct ZipEntry {
    QString name;
    quint64 compressedSize = 0, size = 0, localOffset = 0;
    quint32 crc32 = 0;
    quint16 method = 0, flags = 0, dosTime = 0, dosDate = 0;
    int index = 0;      // position in the central directory
    QString problem;
    bool encrypted() const { return flags & 1; }
    bool isDir() const { return name.endsWith('/'); }
    // A directory entry holds no data; one that does hides it under a folder name (ZipFile still reads it)
    bool holdsData() const { return size > 0 || compressedSize > 0; }
    QString modified() const;   // the DOS time as ISO 8601 without a zone (ZIP stores local time); "" when invalid
};

struct ZipDirectory {
    QList<ZipEntry> entries;
    quint64 fileSize = 0, cdOffset = 0, cdSize = 0;
    quint64 prefix = 0;              // bytes found before the archive (offsets were shifted by this much)
    bool zip64 = false;
    QString comment;
    QStringList warnings;            // what did not add up but did not stop the reading
    bool signingBlock = false;       // an APK Signing Block sits right before the central directory
    QList<quint32> signingBlockIds;  // the ids of its pairs (see signingBlockIdName)
};

// Reads the central directory of a ZIP container (APK, AAB, JAR) from disk: end record search (with the comment and
// ZIP64), every directory record, and the APK Signing Block. Throws Error on anything malformed; never reads past
// the end of the file and never trusts an offset it has not checked against it. Entries whose data runs into another
// entry's local header, or that share one, get a `problem`: overlapping entries are how a small archive inflates to
// terabytes (a "zip bomb"), and no packager writes them.
ZipDirectory readZipDirectory(const QString &path);
// The bytes of one entry (stored or deflated). maxBytes > 0 reads at most that many from its start (for magic
// numbers); 0 reads the whole entry, checks its size and CRC-32 against the directory, and refuses entries larger
// than 512 MiB. Throws Error.
QByteArray readZipEntry(const QString &path, const ZipEntry &e, qint64 maxBytes = 0);
// Raw DEFLATE (RFC 1951) to at most maxOut bytes. complete is false when maxOut stopped it. Throws Error on corrupt
// or truncated input.
QByteArray inflateRaw(const QByteArray &deflated, qint64 maxOut, bool *complete = nullptr);
quint32 crc32(const QByteArray &data);
// "v2", "v3", "v3.1", "padding", "source stamp", ... for an APK Signing Block pair id; "0x…" when unknown
QString signingBlockIdName(quint32 id);

// What entry names alone say: type (apk, aab, apk-bundle, jar, zip), DEX files, native libraries by ABI, signature
// files, frameworks, commercial protectors (identification notes only), notable assets and suspicious names.
QJsonObject classifyEntries(const QStringList &names);
// Why an entry name (or a pattern) is unsafe to use as a path: "" when it is not (no "..", not absolute).
QString unsafeEntryName(const QString &name);
// Entry globs: * and ? stay within a folder, ** crosses folders; a pattern without "/" matches file names anywhere. A
// directory entry ("assets/x/") has no file name, and data under one is hidden on purpose: only its exact name matches.
bool entryMatches(const QString &pattern, const QString &name);

// A value from the evidence (an entry name, an attribute) as one field of a TSV line: backslash, tab, line breaks and
// other control characters are written as \\, \t, \n, \r and \xHH (\uHHHH for Unicode line separators), so a name
// cannot add a column or a row
QString escapeTsv(const QString &value);

// `aapt2 dump badging` and `apksigner verify --verbose --print-certs` output, as JSON
QJsonObject parseBadging(const QString &text);
QJsonObject parseApksigner(const QString &text);

// Parses an apktool output folder: AndroidManifest.xml (text), apktool.yml and the resources it points to (network
// security config, backup rules, FileProvider paths, strings). Returns package, versions, SDK levels, permissions,
// application flags, components with their effective export state, deep links, the network security config and
// "observations": facts with a MASVS v2 reference for the analyst to verify, not findings. Meta-data values that look
// like credentials come back masked. Nothing is read through a link (a symbolic link, a junction or a shortcut a
// decoder left could lead anywhere on this machine): not the folder itself, not a folder in it, not a file. Throws
// Refused when the folder or its AndroidManifest.xml is reached through a link, or the manifest is not a regular file
// (a FIFO is never opened), and Error for anything else. The folder can also be nebula's own decode (apk-decode's
// decoded/), which has the same layout.
QJsonObject parseDecodedManifest(const QString &apktoolDir);

// --- nebula's own readers: binary XML, the resource table, DEX string tables ---
//
// What apk.manifest and apk.strings use when apktool cannot run or failed on an APK. They read hostile input: every
// offset and length is checked against the data before it is used, counts are capped, and anything malformed ends in
// an Error (or a warning, for a part that can be skipped), never a read outside the buffer.

// One value of resources.arsc
struct ResourceValue {
    quint32 id = 0;          // 0xPPTTEEEE
    QString type, name;      // "string", "app_name". A name that is not [A-Za-z0-9_.]+, or that several ids share
                             // (obfuscated tables), becomes unique: the name with the id ("0x7f0e0001" when unusable)
    QString config;          // "" for the default configuration, else qualifiers: "pt", "pt-rBR", "night", "v24", "other"
    QString value;           // a simple value as text: the string, true/false, a number, "@type/name", a file's path
    bool isString = false;   // value is a string from the table's pool (strings and file paths)
    bool bag = false;        // a complex value (style, array, plurals); items holds its string items
    QStringList items;
};

struct ResourceTable {
    quint32 packageId = 0;
    QString packageName;
    QList<ResourceValue> values;   // in table order (capped)
    QHash<quint32, int> preferred; // id -> its value in the default configuration, else its first one (index in values)
    QStringList warnings;          // what was skipped or did not add up
    // "@string/app_name" for an id the table names; "" otherwise
    QString reference(quint32 id) const;
};

// Reads resources.arsc: its package, the names of its resources and their values per configuration. Throws Error
// when the data is not a resource table.
ResourceTable readResourceTable(const QByteArray &arsc);

// A binary XML document (AndroidManifest.xml or a res/xml file in an APK) as text XML in the form apktool writes:
// attributes in the android namespace as android:name, references resolved through `table` ("@string/app_name";
// "@0x7f0e0001" when it cannot name them), one element per line. The text says what Android reads: an attribute with
// a resource id is read by that id (its typed value), so a framework id names it whatever its name string says, and
// an attribute Android would not take for an android one (an android:name without a framework id, or another id
// under a known name) is written as unread:name in its own namespace. One without an id is read by name (its raw
// string). Renamed attributes, duplicates, values XML cannot hold and other oddities are listed in `warnings`.
// Throws Error when the data is not binary XML.
QString binaryXmlToText(const QByteArray &axml, const ResourceTable &table = {}, QStringList *warnings = nullptr);

// The string table of a DEX file (string_ids, MUTF-8 decoded), in index order: what the code holds as constants, class,
// method and field names included. Throws Error when the data does not start with a DEX header or its table does not
// fit in it; damaged entries come back empty and are counted in `warnings`.
QStringList dexStrings(const QByteArray &dex, QStringList *warnings = nullptr);

// nebula's own decode of an APK, in the layout apktool writes and parseDecodedManifest reads: AndroidManifest.xml as
// text, res/values/strings.xml, bools.xml and arrays.xml (and values-<qualifiers>/strings.xml) from resources.arsc,
// every res/xml file the table names as text and every res/raw file as it is, under the name the table gives it,
// and the string table of each DEX file as dex/<entry>.txt (one string per line, escaped as in entries.tsv: line N
// is string N-1). Paths are relative and made only of names the readers checked (no "..", no separator from the
// evidence). Assets and other files are not copied: apk.strings reads them from the archive. What one decode
// writes is capped (64 MiB a file, 256 MiB in all), and what was left out is in `warnings`.
struct DecodedTree {
    QMap<QString, QByteArray> files;
    QMap<QString, QString> sources;   // file -> the archive entry it was decoded from
    QString package;                  // the resource table's package name ("" without a table)
    QStringList warnings;             // what did not add up, by file
    QJsonObject counts;               // strings, bools, arrays, configs, xml_files, raw_files, dex_files, dex_strings, files, bytes
};
// Throws Error when the archive cannot be read or its AndroidManifest.xml is not binary (or text) XML; a damaged
// resources.arsc, res/xml file or DEX file is a warning (references then stay ids).
DecodedTree decodeApk(const QString &path);

} // namespace Fx::Apk
