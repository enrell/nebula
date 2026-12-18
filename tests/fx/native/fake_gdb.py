#!/usr/bin/env python3
"""A stand-in for gdb in the native tests. In a pane it is only recorded. Run as a batch (gdb -batch) it prints each
command given with -ex as gdb's "set trace-commands on" does ("+COMMAND"), and its working directory; the commands
given with -iex are printed as "+iex COMMAND". FAKE_GDB_SLEEP makes it wait that many seconds first (the timeout test);
FAKE_GDB_EXIT sets its exit status (gdb -batch exits 1 when the last command failed)."""
import os
import sys
import time

args = sys.argv[1:]
if args == ["--version"]:
    print("GNU gdb (fake) 1.0")
    sys.exit(0)
if os.environ.get("FAKE_GDB_SLEEP"):
    time.sleep(float(os.environ["FAKE_GDB_SLEEP"]))
i = 0
while i < len(args):
    if args[i] in ("-ex", "-iex") and i + 1 < len(args):
        print(("+" if args[i] == "-ex" else "+iex ") + args[i + 1])
        i += 2
    else:
        i += 1
print("cwd " + os.getcwd())
print("lc_all " + os.environ.get("LC_ALL", "") + " tz " + os.environ.get("TZ", "") + " debuginfod [" + os.environ.get("DEBUGINFOD_URLS", "unset") + "]")
sys.stdout.flush()
sys.exit(int(os.environ.get("FAKE_GDB_EXIT", "0")))
