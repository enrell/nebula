#pragma once
#include "fx.h"
#include <QByteArray>
#include <QJsonObject>
#include <QString>

// Native code: Android .so libraries, ELF executables and firmware images. They are examined without being run (an
// ELF parser of our own, file, strings, rz-bin, binwalk and YARA), and with the native debuggers and disassemblers in
// panes: gdb against QEMU's gdbstub, a gdbserver or a core file; lldb against a debuggable Android app; rizin; Ghidra.
namespace Fx::Native {

// Parses an ELF image without trusting any of it. Every offset, size and count is checked against the data, so a
// truncated or hostile file gives a clean error or a partial result listing its "problems", never a crash.
// Returns {} and sets *error when the data is not ELF or its header cannot be read. Otherwise:
//   class (32|64), endian, osabi, type (EXEC, DYN, ...), kind, machine, machine_id, android_abi, entry, linking,
//   interpreter, segments [{type, flags, offset, vaddr, filesz, memsz, align, entropy}],
//   sections [{index, name, type, flags, offset, addr, size, entropy, high_entropy}],
//   dynamic {needed, soname, rpath, runpath, flags, flags_1, bind_now, textrel},
//   symbols {dynamic, exported, imported, symtab, jni [{symbol, java}], exports [{name, type, value, size}], imports},
//   notes {build_id, gnu_abi, android_api, android_ndk, go_build_id, properties}, comment [],
//   hardening {pie, nx, relro, bind_now, canary, fortify, fortified, stripped, textrel, rpath, runpath, ...},
//   high_entropy [], packer_hints [], problems []
// Addresses are hex strings; offsets and sizes are numbers.
QJsonObject parseElf(const QByteArray &data, QString *error = nullptr);

// Shannon entropy in bits per byte, 0 (one repeated byte) to 8 (uniformly random)
double entropy(const char *data, qint64 size);
inline double entropy(const QByteArray &data) { return entropy(data.constData(), data.size()); }

// "Java_com_example_Native_hello" -> "com.example.Native.hello" (JNI's escapes _1 _2 _3 _0xxxx decoded; an
// overloaded name keeps only its method part). "" when the symbol is not a JNI export.
QString jniJavaName(const QString &symbol);

// The directory name the NDK uses for an Android ABI: arm64-v8a -> aarch64, armeabi-v7a -> arm, x86 -> i386,
// x86_64 -> x86_64, riscv64 -> riscv64. "" when unknown.
QString ndkArch(const QString &abi);
// The NDK's lldb-server for an ABI (newest NDK and clang first, from $ANDROID_NDK_HOME, $ANDROID_NDK_ROOT or the
// SDK's ndk/ folder). "" with *why when there is none.
QString findLldbServer(const QString &abi, QString *why = nullptr);

} // namespace Fx::Native
