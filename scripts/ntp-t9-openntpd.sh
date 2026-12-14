#!/bin/sh
# Copyright 2026 ByteWheel
# SPDX-License-Identifier: Apache-2.0
#
# T9 portable-openntpd rollover test (QEMU only). Mirrors OpenBSD ntpd
# daemon class (portable-openntpd). Server: chronyd at 2036. Client:
# openntpd -d -s at correct/dead RTC.
set -u
cd "$(dirname "$0")/.."

PASS=0 FAIL=0 SKIP=0
step() { printf '\n== %s\n' "$1"; }
ok()   { printf '   [ok]   %s\n' "$1"; PASS=$((PASS + 1)); }
bad()  { printf '   [FAIL] %s\n' "$1"; FAIL=$((FAIL + 1)); }
skip() { printf '   [skip] %s\n' "$1"; SKIP=$((SKIP + 1)); }
info() { printf '   info   %s\n' "$1"; }

QEMU_X86=$(command -v qemu-system-x86_64 2>/dev/null || true)
KERNEL=""
for k in /boot/vmlinuz-*; do [ -f "$k" ] || continue; cfg="/boot/config-$(basename "$k" | sed 's/vmlinuz-//')"; if [ -f "$cfg" ] && grep -q "CONFIG_VIRTIO_NET=y" "$cfg" 2>/dev/null; then KERNEL="$k"; break; fi; done
[ -z "$KERNEL" ] && for k in /boot/vmlinuz-*; do [ -f "$k" ] && KERNEL="$k" && break; done
A1="-D_TIME_BITS=64 -D_FILE_OFFSET_BITS=64 -Iinclude"
W="-Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion"
d=$(mktemp -d)
trap 'rm -rf "$d"' EXIT

step "T9 openntpd QEMU: prerequisites"
if [ -z "$QEMU_X86" ] || [ -z "$KERNEL" ]; then skip "needs qemu+kernel"; printf '\nntp-t9-openntpd: %d ok, %d fail, %d skip\n' "$PASS" "$FAIL" "$SKIP"; exit 0; fi
if ! command -v curl >/dev/null 2>&1; then skip "needs curl"; printf '\nntp-t9-openntpd: %d ok, %d fail, %d skip\n' "$PASS" "$FAIL" "$SKIP"; exit 0; fi
ok "qemu=$QEMU_X86 kernel=$KERNEL"

step "T9 openntpd QEMU: build image"
mkdir -p "$d/rootfs/usr/local/bin" "$d/rootfs/etc" "$d/rootfs/var/lib/chrony" "$d/rootfs/run/chrony" "$d/rootfs/var/empty" "$d/rootfs/proc" "$d/rootfs/sys" "$d/rootfs/dev"
chmod 0755 "$d/rootfs/var/empty"
ALPINE_BASE="https://dl-cdn.alpinelinux.org/alpine/latest-stable"
curl -fsSL -o "$d/alpine.tar.gz" "$ALPINE_BASE/releases/x86_64/alpine-minirootfs-3.25.0-x86_64.tar.gz" || { skip "fetch alpine failed"; printf '\nntp-t9-openntpd: %d ok, %d fail, %d skip\n' "$PASS" "$FAIL" "$SKIP"; exit 0; }
tar -xzf "$d/alpine.tar.gz" -C "$d/rootfs"
extract_apk() {
  apk="$1"; out="$2"
  python3 - "$apk" "$out" <<'PY'
import io, tarfile, sys, zlib
data=open(sys.argv[1],'rb').read(); pos=0; streams=[]
while pos < len(data):
    if data[pos:pos+2] != b'\x1f\x8b':
        pos+=1; continue
    decomp=zlib.decompressobj(wbits=15+16)
    try: outb=decomp.decompress(data[pos:])
    except: pos+=1; continue
    streams.append(outb); consumed=len(data[pos:])-len(decomp.unused_data)
    if consumed<=0: break
    pos+=consumed
ok=False
for s in reversed(streams):
    try:
        tf=tarfile.open(fileobj=io.BytesIO(s)); tf.extractall(sys.argv[2]); ok=True; break
    except Exception: pass
sys.exit(0 if ok else 1)
PY
}
pkg_url() { curl -fsSL "$ALPINE_BASE/main/x86_64/" | grep -o "href=\"${1}-[0-9][^\"]*\\.apk\"" | head -1 | sed 's/href="//;s/"//'; }
for pkg in chrony chrony-common libcap2 libseccomp musl openntpd; do
  url=$(pkg_url "$pkg")
  [ -z "$url" ] && { skip "resolve $pkg failed"; printf '\nntp-t9-openntpd: %d ok, %d fail, %d skip\n' "$PASS" "$FAIL" "$SKIP"; exit 0; }
  curl -fsSL -o "$d/$pkg.apk" "$ALPINE_BASE/main/x86_64/$url" || { skip "fetch $pkg failed"; printf '\nntp-t9-openntpd: %d ok, %d fail, %d skip\n' "$PASS" "$FAIL" "$SKIP"; exit 0; }
  extract_apk "$d/$pkg.apk" "$d/rootfs" >/dev/null || { skip "extract $pkg failed"; printf '\nntp-t9-openntpd: %d ok, %d fail, %d skip\n' "$PASS" "$FAIL" "$SKIP"; exit 0; }
done
# openntpd apk ships ntpd as hardlink to ntpctl; ensure it replaces busybox symlink
if [ -f "$d/rootfs/usr/sbin/ntpctl" ] && [ ! -L "$d/rootfs/usr/sbin/ntpctl" ]; then
  rm -f "$d/rootfs/usr/sbin/ntpd"
  cp -f "$d/rootfs/usr/sbin/ntpctl" "$d/rootfs/usr/sbin/ntpd"
fi
ok "chrony+openntpd+deps extracted"
if cc -std=c11 $W -O2 $A1 -static -o "$d/rootfs/usr/local/bin/ntp_era_observe" tests/ntp_era_observe.c src/hot.c >/dev/null 2>&1; then ok "built ntp_era_observe"; else bad "build failed"; exit 1; fi

cat > "$d/rootfs/etc/chrony-server.conf" << 'CONF'
local stratum 8
bindaddress 10.0.2.1
port 123
allow 10.0.2.0/24
cmdport 0
driftfile /var/lib/chrony/chrony.drift
makestep 1.0 3
CONF
cat > "$d/rootfs/etc/ntpd.conf" << 'CONF'
# OpenNTPD client config for T9
# 'trusted' allows setting time without constraint (test network, no DNS).
server 10.0.2.1 trusted
CONF
cat > "$d/rootfs/etc/passwd" << 'EOF'
root:x:0:0:root:/root:/bin/sh
chrony:x:100:100:chrony:/var/lib/chrony:/sbin/nologin
ntp:x:101:101:OpenNTPD:/var/empty:/sbin/nologin
EOF
cat > "$d/rootfs/etc/group" << 'EOF'
root:x:0:
chrony:x:100:
ntp:x:101:
EOF

cat > "$d/rootfs/init-server" << 'SH'
#!/bin/sh
mount -t proc proc /proc
mount -t sysfs sys /sys
mount -t devtmpfs dev /dev 2>/dev/null || true
[ -e /dev/urandom ] || mknod -m 666 /dev/urandom c 1 9
mkdir -p /var/log/chrony /var/lib/chrony /run/chrony
ip link set lo up 2>/dev/null || true
NIC=""; for n in eth0 eth1 enp0s3 ens3 ens4; do [ -d "/sys/class/net/$n" ] && NIC=$n && break; done
if [ -z "$NIC" ]; then for n in /sys/class/net/*; do n=${n##*/}; [ "$n" = lo ] && continue; case "$n" in erspan*|gre*|gretap*|sit*|ip6*|tunl*|ip_vti*|ip6tnl*) continue;; esac; NIC=$n; break; done; fi
ip addr add 10.0.2.1/24 dev "$NIC" 2>/dev/null || true
ip link set "$NIC" up 2>/dev/null || true
echo "=== T9 OPENNTPD SERVER ==="
date -u
chronyd -u root -d -f /etc/chrony-server.conf 2>&1 &
sleep 60
echo "=== T9 OPENNTPD SERVER DONE ==="
poweroff -f 2>/dev/null || echo o > /proc/sysrq-trigger 2>/dev/null || true
sleep 5
SH

cat > "$d/rootfs/init-client" << 'SH'
#!/bin/sh
mount -t proc proc /proc
mount -t sysfs sys /sys
mount -t devtmpfs dev /dev 2>/dev/null || true
[ -e /dev/urandom ] || mknod -m 666 /dev/urandom c 1 9
mkdir -p /var/empty /run/ntpd
chmod 0755 /var/empty
chown root:root /var/empty 2>/dev/null || true
ip link set lo up 2>/dev/null || true
NIC=""; for n in eth0 eth1 enp0s3 ens3 ens4; do [ -d "/sys/class/net/$n" ] && NIC=$n && break; done
if [ -z "$NIC" ]; then for n in /sys/class/net/*; do n=${n##*/}; [ "$n" = lo ] && continue; case "$n" in erspan*|gre*|gretap*|sit*|ip6*|tunl*|ip_vti*|ip6tnl*) continue;; esac; NIC=$n; break; done; fi
ip addr add 10.0.2.2/24 dev "$NIC" 2>/dev/null || true
ip link set "$NIC" up 2>/dev/null || true
echo "=== T9 OPENNTPD CLIENT ==="
echo "MODE=${MODE:-unknown}"
echo "--- before ---"
date -u
/usr/local/bin/ntp_era_observe 2>&1 || true
echo "--- openntpd -dvv -s -f /etc/ntpd.conf ---"
# -d debug foreground, -s set time at startup
timeout 40 /usr/sbin/ntpd -dvv -s -f /etc/ntpd.conf 2>&1 || true
echo "openntpd_exit=$?"
echo "--- after ---"
date -u
/usr/local/bin/ntp_era_observe 2>&1 || true
echo "=== T9 OPENNTPD CLIENT DONE ==="
poweroff -f 2>/dev/null || echo o > /proc/sysrq-trigger 2>/dev/null || true
sleep 5
SH
chmod +x "$d/rootfs/init-server" "$d/rootfs/init-client"

build_initrd() { role="$1"; out="$2"; cp "$d/rootfs/init-$role" "$d/rootfs/init"; chmod +x "$d/rootfs/init"; (cd "$d/rootfs" && find . | cpio -o -H newc 2>/dev/null | gzip -9 > "$out"); }
build_initrd server "$d/server.cpio.gz"
build_initrd client "$d/client.cpio.gz"
ok "initramfs images built"

run_server() { rtc="$1"; log="$2"; timeout 90 "$QEMU_X86" -kernel "$KERNEL" -initrd "$d/server.cpio.gz" -append "console=ttyS0 panic=1 rdinit=/init" -nographic -no-reboot -m 256M -rtc "base=$rtc" -netdev socket,id=net0,udp=127.0.0.1:19142,localaddr=127.0.0.1:19141 -device virtio-net-pci,netdev=net0,mac=52:54:00:12:34:01 > "$log" 2>&1 || true; }
run_client() { rtc="$1"; log="$2"; mode="$3"; timeout 90 "$QEMU_X86" -kernel "$KERNEL" -initrd "$d/client.cpio.gz" -append "console=ttyS0 panic=1 rdinit=/init MODE=$mode" -nographic -no-reboot -m 256M -rtc "base=$rtc" -netdev socket,id=net0,udp=127.0.0.1:19141,localaddr=127.0.0.1:19142 -device virtio-net-pci,netdev=net0,mac=52:54:00:12:34:02 > "$log" 2>&1 || true; }

check_result() {
  name="$1" log="$2"
  if grep -q "T9 OPENNTPD CLIENT DONE" "$log"; then ok "$name: client completed"; else bad "$name: client did not complete"; fi
  after_line=$(grep "observed time_t" "$log" | tail -1 || true)
  info "$name: $after_line"
  if echo "$after_line" | grep -q "2085978"; then
    ok "$name: clock near 2036 NTP era rollover after openntpd"
  else
    bad "$name: clock not near 2036 after openntpd"
  fi
  grep -E "ntp engine ready|reply from|adjusting local clock|clock is now|set local clock|bad|invalid|fatal|NTP ERA OBSERVE" "$log" | tail -15 | sed 's/^/        /'
}

step "T9 openntpd case 1: correct RTC (2036)"
run_server "2036-02-07T06:28:10Z" "$d/server-correct.out" & SRV=$!; sleep 8
run_client "2036-02-07T06:28:12Z" "$d/client-correct.out" "correct-rtc"
wait $SRV 2>/dev/null || true
check_result "correct-rtc" "$d/client-correct.out"

step "T9 openntpd case 2: dead RTC (2020)"
run_server "2036-02-07T06:28:10Z" "$d/server-dead.out" & SRV=$!; sleep 8
run_client "2020-01-01T00:00:00Z" "$d/client-dead.out" "dead-rtc-2020"
wait $SRV 2>/dev/null || true
check_result "dead-rtc-2020" "$d/client-dead.out"

step "T9 openntpd case 3: dead RTC epoch (1970)"
run_server "2036-02-07T06:28:10Z" "$d/server-epoch.out" & SRV=$!; sleep 8
run_client "1970-01-01T00:00:01Z" "$d/client-epoch.out" "dead-rtc-epoch"
wait $SRV 2>/dev/null || true
check_result "dead-rtc-epoch" "$d/client-epoch.out"

printf '\nntp-t9-openntpd: %d ok, %d fail, %d skip\n' "$PASS" "$FAIL" "$SKIP"
[ "$FAIL" -eq 0 ]
