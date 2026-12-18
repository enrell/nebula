#!/bin/sh
# A stand-in for gdb, lldb, rizin and analyzeHeadless in the native tests. The tests check how these are started in a
# pane (the pane is recorded, never run), so all it does is answer a version query.
echo "fake 1.0"
