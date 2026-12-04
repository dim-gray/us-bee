#!/bin/sh
# Builds the FAT32 core natively and validates it with dosfstools' fsck.fat
set -e
cd "$(dirname "$0")"
g++ -O2 -std=c++11 fat32_test.cpp -o /tmp/fat32_test
for cfg in "33 512 MYUSB 0" "40 512 - 0" "64 4096 FOURK 0" "1 512 SMALL 1" "500 512 HUGE 0"; do
  set -- $cfg
  rm -f /tmp/img.bin
  /tmp/fat32_test /tmp/img.bin "$1" "$2" "$3" "$4"
  fsck.fat -n /tmp/img.bin > /tmp/fsck.log 2>&1 || { cat /tmp/fsck.log; echo "FAILED: $cfg"; exit 1; }
  echo "ok: $cfg"
done
rm -f /tmp/img.bin
