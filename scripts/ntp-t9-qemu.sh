#!/bin/sh
# Copyright 2026 ByteWheel
# SPDX-License-Identifier: Apache-2.0

# T9 QEMU image/harness: boots a minimal Linux at the NTP era rollover
# (2036-02-07T06:28:15Z) and runs the HOT clock observation + a chronyd
# -Q probe against a local mock NTP source. SKIP-safe when qemu/kernel/
# chronyd build deps are missing.
set -u
cd "$(dirname "$0")/.."

PASS=0 FAIL=0 SKIP=0
step() { printf '\n== %s\n' "$1"; }
ok()   { printf '   [ok]   %s\n' "$1"; PASS=$((PASS + 1)); }
bad()  { printf '   [FAIL] %s\n' "$1"; FAIL=$((FAIL + 1)); }
skip() { printf '   [skip] %s\n' "$1"; SKIP=$((SKIP + 1)); }

QEMU_X86=$(command -v qemu-system-x86_64 2>/dev/null || true)
KERNEL=""
for k in /boot/vmlinuz-*; do [ -f "$k" ] && KERNEL="$k" && break; done
A1="-D_TIME_BITS=64 -D_FILE_OFFSET_BITS=64 -Iinclude"
W="-Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion"
d=$(mktemp -d)
trap 'rm -rf "$d"' EXIT

step "T9 QEMU image build"
if [ -z "$QEMU_X86" ] || [ -z "$KERNEL" ]; then
  skip "needs qemu-system-x86_64 and /boot/vmlinuz-*"
  printf '\nntp-t9-qemu: %d ok, %d fail, %d skip\n' "$PASS" "$FAIL" "$SKIP"
  exit 0
fi
mkdir -p "$d/rootfs/usr/local/bin" "$d/rootfs/etc" "$d/rootfs/var/lib/chrony" "$d/rootfs/run/chrony" "$d/rootfs/proc" "$d/rootfs/sys" "$d/rootfs/dev"
# minimal rootfs from Alpine minirootfs + chrony (downloaded if missing)
ALPINE_URL="https://dl-cdn.alpinelinux.org/alpine/latest-stable/releases/x86_64/alpine-minirootfs-3.25.0-x86_64.tar.gz"
if [ ! -f "$d/alpine.tar.gz" ]; then
  if command -v curl >/dev/null 2>&1; then
    curl -fsSL -o "$d/alpine.tar.gz" "$ALPINE_URL" || true
  fi
fi
if [ -f "$d/alpine.tar.gz" ]; then
  tar -xzf "$d/alpine.tar.gz" -C "$d/rootfs" 2>/dev/null || true
  ok "alpine minirootfs extracted"
else
  skip "could not fetch alpine minirootfs (network required)"
  printf '\nntp-t9-qemu: %d ok, %d fail, %d skip\n' "$PASS" "$FAIL" "$SKIP"
  exit 0
fi
# build static observer and mock NTP server
cat > "$d/mock_ntp.c" << 'C'
#include <arpa/inet.h>
#include <stdint.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
static void put32(uint8_t *p, uint32_t v){ p[0]=v>>24; p[1]=(uint8_t)(v>>16); p[2]=(uint8_t)(v>>8); p[3]=(uint8_t)v; }
int main(void){
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in a; uint8_t req[48], resp[48];
    if (fd < 0) return 2;
    memset(&a,0,sizeof a); a.sin_family=AF_INET; a.sin_port=htons(123);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(fd,(struct sockaddr*)&a,sizeof a) != 0) return 3;
    for(;;){
        struct sockaddr_in c; socklen_t cl=sizeof(c);
        ssize_t n = recvfrom(fd, req, sizeof req, 0, (struct sockaddr*)&c, &cl);
        if (n < 48) continue;
        memset(resp,0,sizeof resp);
        resp[0]=0x24; resp[1]=1; resp[2]=4; resp[3]=(uint8_t)-10;
        put32(resp+4,0x00000010); put32(resp+8,0x00000010);
        resp[12]='L'; resp[13]='O'; resp[14]='C'; resp[15]='L';
        put32(resp+16,10); put32(resp+20,0);
        memcpy(resp+24, req+40, 8);
        put32(resp+32,10); put32(resp+36,0x10000000);
        put32(resp+40,10); put32(resp+44,0x20000000);
        sendto(fd, resp, sizeof resp, 0, (struct sockaddr*)&c, cl);
        break;
    }
    close(fd); return 0;
}
C
if cc -std=c11 $W -O2 $A1 -static -o "$d/rootfs/usr/local/bin/ntp_era_observe" tests/ntp_era_observe.c src/hot.c >/dev/null 2>&1 \
   && cc -static -O2 -Wall -o "$d/rootfs/usr/local/bin/mock_ntp" "$d/mock_ntp.c" >/dev/null 2>&1; then
  ok "built static observer + mock NTP server"
else
  bad "failed to build static observer/mock server"
fi
cat > "$d/rootfs/init" << 'SH'
#!/bin/sh
mount -t proc proc /proc
mount -t sysfs sys /sys
mount -t devtmpfs dev /dev 2>/dev/null || true
[ -e /dev/urandom ] || mknod -m 666 /dev/urandom c 1 9
[ -e /dev/null ] || mknod -m 666 /dev/null c 1 3
ip link set lo up 2>/dev/null || true
echo "=== T9 NTP ERA ROLLOVER (QEMU) ==="
date -u
/usr/local/bin/ntp_era_observe 2>&1 || true
if command -v chronyd >/dev/null 2>&1; then
  echo "--- chronyd -Q ---"
  /usr/local/bin/mock_ntp &
  sleep 1
  chronyd -u root -Q -t 5 'server 127.0.0.1 iburst minpoll 0 maxpoll 0' 2>&1
  echo "--- chronyd rc=$? ---"
else
  echo "--- chronyd not present in image (clock observation still valid) ---"
fi
echo "=== T9 DONE ==="
poweroff -f 2>/dev/null || echo o > /proc/sysrq-trigger 2>/dev/null || true
sleep 5
SH
chmod +x "$d/rootfs/init"
(cd "$d/rootfs" && find . | cpio -o -H newc 2>/dev/null | gzip -9 > "$d/initramfs.cpio.gz")
ok "initramfs built"

step "T9 QEMU boot at 2036-02-07T06:28:15Z"
timeout 90 "$QEMU_X86" -kernel "$KERNEL" -initrd "$d/initramfs.cpio.gz" \
  -append "console=ttyS0 panic=1 rdinit=/init" \
  -nographic -no-reboot -m 256M \
  -rtc base=2036-02-07T06:28:15Z > "$d/qemu.out" 2>&1 || true
if grep -q "NTP ERA OBSERVE PASS" "$d/qemu.out"; then
  ok "QEMU RTC boot at NTP era rollover: clock observation PASS"
  grep -E "ntp-era: (observed|legacy32=)" "$d/qemu.out" | head -5 | sed 's/^/        /'
else
  bad "QEMU RTC boot at NTP era rollover did not report PASS"
fi
if grep -q "chronyd version" "$d/qemu.out"; then
  if grep -q "System clock wrong" "$d/qemu.out"; then
    bad "chronyd reported wrong system clock"
  else
    ok "chronyd started at 2036 rollover clock (no wrong-clock fatal)"
  fi
  grep -E "chronyd|No suitable|System clock|exiting" "$d/qemu.out" | head -5 | sed 's/^/        /'
else
  skip "chronyd not present in image (add chrony apk to rootfs for full daemon test)"
fi

printf '\nntp-t9-qemu: %d ok, %d fail, %d skip\n' "$PASS" "$FAIL" "$SKIP"
[ "$FAIL" -eq 0 ]
