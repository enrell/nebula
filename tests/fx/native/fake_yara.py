#!/usr/bin/env python3
"""A stand-in for yara in the native tests. Prints what `yara -s -r -w RULES... TARGET` prints for the rules in
rules/native.yar (the ELF magic; an AWS access key id as text, as hex bytes and as UTF-16 text), found by plain byte
search, in yara's own forms: hex strings as "41 4B", other strings with non-printable bytes as \\xNN. With a rule file
named creds.yar it also prints what creds.yar finds (a password assignment, an Authorization header, a cookie;
the first also as hex bytes), under string ids that say nothing of credentials. A rule file named broken.yar fails to
compile, as a rule with a syntax error does. FAKE_YARA_STOP=exit makes it stop with exit status 1 after printing its
matches, as yara does when it cannot read a file; FAKE_YARA_STOP=signal makes it kill itself after them."""
import os
import re
import signal
import sys

args = sys.argv[1:]
if args == ["--version"]:
    print("4.5.2")
    sys.exit(0)
rules = [a for a in args[:-1] if not a.startswith("-")]
broken = [r for r in rules if os.path.basename(r) == "broken.yar"]
creds = any(os.path.basename(r) == "creds.yar" for r in rules)
if broken:
    print(f"{broken[0]}(1): error: syntax error, unexpected end of file", file=sys.stderr)
    sys.exit(1)
target = args[-1]
if os.path.isfile(target):
    files = [target]
else:
    files = sorted(os.path.join(d, n) for d, _, names in os.walk(target) for n in names)
key = b"AKIAIOSFODNN7EXAMPLE"
wide = key.decode().encode("utf-16-le")


def escaped(data):
    return "".join(chr(b) if 32 <= b < 127 and b not in b'\\"' else f"\\x{b:02X}" for b in data)


for path in files:
    with open(path, "rb") as f:
        data = f.read()
    if data.startswith(b"\x7fELF"):
        print(f"Elf_File {path}")
        print("0x0:$magic: 7F 45 4C 46")
    at, wat = data.find(key), data.find(wide)
    if at >= 0 or wat >= 0:
        print(f"Aws_Access_Key_Id {path}")
        if at >= 0:
            print(f"0x{at:x}:$key: {key.decode()}")
            print(f"0x{at:x}:$blob: " + " ".join(f"{b:02X}" for b in key))
        if wat >= 0:
            print(f"0x{wat:x}:$w: {escaped(wide)}")
    if creds:
        found = [(m.start(), m.group()) for m in re.finditer(rb"password=[^\s\x00]+|Authorization: Basic [A-Za-z0-9+/=]+|Cookie: session=[^\s\x00;]+", data)]
        if found:
            print(f"Credentials {path}")
            for n, (at, text) in enumerate(found):
                print(f"0x{at:x}:$s{n}: {escaped(text)}")
                if text.startswith(b"password="):
                    print(f"0x{at:x}:$h{n}: " + " ".join(f"{b:02X}" for b in text))

sys.stdout.flush()
stop = os.environ.get("FAKE_YARA_STOP", "")
if stop == "exit":
    print("error scanning " + target + ": could not open file", file=sys.stderr)
    sys.exit(1)
if stop == "signal":
    os.kill(os.getpid(), signal.SIGKILL)
