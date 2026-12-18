#!/bin/sh
# A stand-in for file(1) in the native tests: its answer carries a credential-looking value, which nebula must mask
# in everything it writes and returns.
if [ "$1" = "--version" ]; then echo "file-5.46 (fake)"; exit 0; fi
echo "ELF 64-bit LSB shared object, ARM aarch64, comment: password=Hunter2Hunter2Hunter2"
