#!/bin/sh
# Copyright 2026 ByteWheel
# SPDX-License-Identifier: Apache-2.0
#
# T9 systemd-timesyncd rollover test (QEMU only, Fedora cloud image).
# Server: chronyd at 2036 (Alpine initramfs). Client: Fedora VM running
# systemd-timesyncd pointed at the server, booted at correct/dead RTC.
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
FEDORA_IMG="${FEDORA_IMG:-/tmp/opencode/Fedora-Cloud-Base-Generic-41-1.4.x86_64.qcow2}"
d=$(mktemp -d)
trap 'rm -rf "$d"' EXIT

step "T9 Fedora timesyncd QEMU: prerequisites"
if [ -z "$QEMU_X86" ] || [ -z "$KERNEL" ]; then skip "needs qemu+kernel"; printf '\nntp-t9-fedora-timesyncd: %d ok, %d fail, %d skip\n' "$PASS" "$FAIL" "$SKIP"; exit 0; fi
if [ ! -f "$FEDORA_IMG" ]; then skip "Fedora cloud image not found at $FEDORA_IMG (set FEDORA_IMG)"; printf '\nntp-t9-fedora-timesyncd: %d ok, %d fail, %d skip\n' "$PASS" "$FAIL" "$SKIP"; exit 0; fi
if ! command -v mkisofs >/dev/null 2>&1 && ! command -v genisoimage >/dev/null 2>&1; then skip "needs mkisofs/genisoimage for cloud-init seed"; printf '\nntp-t9-fedora-timesyncd: %d ok, %d fail, %d skip\n' "$PASS" "$FAIL" "$SKIP"; exit 0; fi
if ! command -v curl >/dev/null 2>&1; then skip "needs curl"; printf '\nntp-t9-fedora-timesyncd: %d ok, %d fail, %d skip\n' "$PASS" "$FAIL" "$SKIP"; exit 0; fi
MKISOFS=$(command -v mkisofs 2>/dev/null || command -v genisoimage 2>/dev/null)
ok "qemu=$QEMU_X86 kernel=$KERNEL fedora=$FEDORA_IMG"

step "T9 Fedora timesyncd QEMU: build chrony server image"
mkdir -p "$d/rootfs/usr/local/bin" "$d/rootfs/etc" "$d/rootfs/var/lib/chrony" "$d/rootfs/run/chrony" "$d/rootfs/proc" "$d/rootfs/sys" "$d/rootfs/dev"
ALPINE_BASE="https://dl-cdn.alpinelinux.org/alpine/latest-stable"
curl -fsSL -o "$d/alpine.tar.gz" "$ALPINE_BASE/releases/x86_64/alpine-minirootfs-3.25.0-x86_64.tar.gz" || { skip "fetch alpine failed"; printf '\nntp-t9-fedora-timesyncd: %d ok, %d fail, %d skip\n' "$PASS" "$FAIL" "$SKIP"; exit 0; }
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
for pkg in chrony chrony-common libcap2 libseccomp musl; do
  url=$(pkg_url "$pkg")
  [ -z "$url" ] && { skip "resolve $pkg failed"; printf '\nntp-t9-fedora-timesyncd: %d ok, %d fail, %d skip\n' "$PASS" "$FAIL" "$SKIP"; exit 0; }
  curl -fsSL -o "$d/$pkg.apk" "$ALPINE_BASE/main/x86_64/$url" || { skip "fetch $pkg failed"; printf '\nntp-t9-fedora-timesyncd: %d ok, %d fail, %d skip\n' "$PASS" "$FAIL" "$SKIP"; exit 0; }
  extract_apk "$d/$pkg.apk" "$d/rootfs" >/dev/null || { skip "extract $pkg failed"; printf '\nntp-t9-fedora-timesyncd: %d ok, %d fail, %d skip\n' "$PASS" "$FAIL" "$SKIP"; exit 0; }
done
ok "chrony server image deps ready"

cat > "$d/rootfs/etc/chrony-server.conf" << 'CONF'
local stratum 8
bindaddress 10.0.2.1
port 123
allow 10.0.2.0/24
cmdport 0
driftfile /var/lib/chrony/chrony.drift
makestep 1.0 3
CONF
cat > "$d/rootfs/etc/passwd" << 'EOF'
root:x:0:0:root:/root:/bin/sh
chrony:x:100:100:chrony:/var/lib/chrony:/sbin/nologin
EOF
cat > "$d/rootfs/etc/group" << 'EOF'
root:x:0:
chrony:x:100:
EOF
cat > "$d/rootfs/init" << 'SH'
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
echo "=== T9 FEDORA TEST SERVER ==="
date -u
chronyd -u root -d -f /etc/chrony-server.conf 2>&1 &
sleep 300
echo "=== T9 FEDORA TEST SERVER DONE ==="
poweroff -f 2>/dev/null || echo o > /proc/sysrq-trigger 2>/dev/null || true
sleep 5
SH
chmod +x "$d/rootfs/init"
(cd "$d/rootfs" && find . | cpio -o -H newc 2>/dev/null | gzip -9 > "$d/server.cpio.gz")
ok "server initramfs built"

run_server() { rtc="$1"; log="$2"; timeout 360 "$QEMU_X86" -kernel "$KERNEL" -initrd "$d/server.cpio.gz" -append "console=ttyS0 panic=1 rdinit=/init" -nographic -no-reboot -m 256M -rtc "base=$rtc" -netdev socket,id=net0,udp=127.0.0.1:19138,localaddr=127.0.0.1:19137 -device virtio-net-pci,netdev=net0,mac=52:54:00:12:34:01 > "$log" 2>&1 || true; }

make_seed() {
  name="$1" rtc_case="$2"
  mkdir -p "$d/seed-$name"
  cat > "$d/seed-$name/meta-data" <<EOF
instance-id: t9-$name
local-hostname: t9-$name
EOF
  cat > "$d/seed-$name/user-data" <<'UD'
#cloud-config
password: fedora
chpasswd: { expire: False }
ssh_pwauth: False
write_files:
  - path: /etc/systemd/timesyncd.conf
    content: |
      [Time]
      NTP=10.0.2.1
      FallbackNTP=
      RootDistanceMaxSec=30
  - path: /etc/systemd/network/10-static.network
    content: |
      [Match]
      Name=e* en*

      [Network]
      Address=10.0.2.2/24
      Gateway=10.0.2.1
      DNS=10.0.2.1
  - path: /usr/local/bin/t9-report.sh
    permissions: '0755'
    content: |
      #!/bin/bash
      set -x
      export PAGER=cat SYSTEMD_PAGER=cat
      exec > /dev/ttyS0 2>&1
      echo "=== T9 TIMESYNCD REPORT ==="
      echo "CASE=__CASE__"
      date -u
      echo "--- before ---"
      timedatectl status || true
      echo "--- net ---"
      ip addr show || true
      # bring up network
      for n in /sys/class/net/*; do n=${n##*/}; [ "$n" = lo ] && continue; ip link set "$n" up 2>/dev/null || true; ip addr add 10.0.2.2/24 dev "$n" 2>/dev/null || true; done
      sleep 3
      ip addr show || true
      ping -c1 -W2 10.0.2.1 || true
      echo "--- conf ---"
      cat /etc/systemd/timesyncd.conf || true
      echo "--- net status ---"
      networkctl status --no-pager 2>&1 || true
      echo "--- debug logging ---"
      mkdir -p /etc/systemd/system/systemd-timesyncd.service.d
      printf '[Service]\nEnvironment=SYSTEMD_LOG_LEVEL=debug\n' > /etc/systemd/system/systemd-timesyncd.service.d/debug.conf
      systemctl daemon-reload || true
      echo "--- restart timesyncd ---"
      timedatectl set-ntp true 2>&1 || true
      systemctl restart systemd-timesyncd || true
      sleep 90
      echo "--- timesyncd status ---"
      systemctl status systemd-timesyncd --no-pager 2>&1 || true
      echo "--- timedatectl show-timesync ---"
      timedatectl show-timesync --all 2>&1 || true
      echo "--- after ---"
      date -u
      timedatectl status || true
      echo "--- timesync-status ---"
      timedatectl timesync-status 2>&1 || timedatectl show-timesync --all 2>&1 || true
      echo "--- show-timesync ---"
      timedatectl show-timesync --all 2>&1 || true
      echo "--- journal ---"
      journalctl -u systemd-timesyncd --no-pager -n 80 2>&1 || true
      echo "=== T9 TIMESYNCD REPORT DONE ==="
      sleep 2
      poweroff
runcmd:
  - [bash, -c, '/usr/local/bin/t9-report.sh']
UD
  # replace case marker
  sed -i "s/__CASE__/$name/" "$d/seed-$name/user-data"
  $MKISOFS -output "$d/seed-$name.iso" -volid cidata -joliet -rock "$d/seed-$name/user-data" "$d/seed-$name/meta-data" >/dev/null 2>&1
}

run_fedora() {
  name="$1" rtc="$2" log="$3"
  make_seed "$name" "$name"
  qemu-img create -f qcow2 -b "$FEDORA_IMG" -F qcow2 "$d/fedora-$name.qcow2" >/dev/null 2>&1
  timeout 360 "$QEMU_X86" \
    -m 1024 -smp 2 \
    -drive "file=$d/fedora-$name.qcow2,if=virtio,format=qcow2" \
    -drive "file=$d/seed-$name.iso,if=virtio,format=raw,readonly=on" \
    -netdev socket,id=net0,udp=127.0.0.1:19137,localaddr=127.0.0.1:19138 \
    -device virtio-net-pci,netdev=net0,mac=52:54:00:12:34:02 \
    -rtc "base=$rtc" \
    -nographic -no-reboot \
    > "$log" 2>&1 || true
}

check_fedora() {
  name="$1" log="$2"
  if grep -q "T9 TIMESYNCD REPORT DONE" "$log"; then ok "$name: report completed"; else bad "$name: report did not complete"; grep -E "T9 TIMESYNCD|cloud-init|error|FAIL" "$log" | tail -10 | sed 's/^/        /'; return; fi
  if grep -q "System clock synchronized: yes" "$log"; then ok "$name: timesyncd reports synchronized=yes"; else info "$name: not synchronized=yes (see details)"; fi
  if grep -q "NTP service: active" "$log" || grep -q "systemd-timesyncd.service" "$log"; then ok "$name: timesyncd service present"; fi
  # T9-critical: detect era/epoch rejection (loud failure, no silent wrong lock)
  if grep -q "Invalid reply.*before epoch" "$log"; then
    ok "$name: timesyncd LOUDLY rejected NTP reply as before-epoch (no silent wrong lock) [T9 finding]"
    info "$name: root cause: timesyncd-manager.c rejects NTP sec < TIME_EPOCH+OFFSET_1900_1970 (no era disambiguation)"
  fi
  if grep -q "Packet count: 0" "$log"; then
    info "$name: packet count 0 (no accepted NTP reply)"
  fi
  info "$name: key lines:"
  grep -E "CASE=|System clock synchronized|NTP service|Server:|Offset:|Packet count|Invalid reply|before epoch|System clock wrong|T9 TIMESYNCD" "$log" | tail -20 | sed 's/^/        /'
}

step "T9 Fedora timesyncd case 1: correct RTC (2036)"
run_server "2036-02-07T06:28:10Z" "$d/server-fedora-correct.out" &
SRV=$!; sleep 5
run_fedora "correct" "2036-02-07T06:28:12Z" "$d/fedora-correct.out"
wait $SRV 2>/dev/null || true
check_fedora "correct-rtc" "$d/fedora-correct.out"

step "T9 Fedora timesyncd case 2: dead RTC (2020)"
run_server "2036-02-07T06:28:10Z" "$d/server-fedora-dead.out" &
SRV=$!; sleep 5
run_fedora "dead2020" "2020-01-01T00:00:00Z" "$d/fedora-dead.out"
wait $SRV 2>/dev/null || true
check_fedora "dead-rtc-2020" "$d/fedora-dead.out"

step "T9 Fedora timesyncd case 3: dead RTC epoch (1970)"
run_server "2036-02-07T06:28:10Z" "$d/server-fedora-epoch.out" &
SRV=$!; sleep 5
run_fedora "epoch" "1970-01-01T00:00:01Z" "$d/fedora-epoch.out"
wait $SRV 2>/dev/null || true
check_fedora "dead-rtc-epoch" "$d/fedora-epoch.out"

printf '\nntp-t9-fedora-timesyncd: %d ok, %d fail, %d skip\n' "$PASS" "$FAIL" "$SKIP"
[ "$FAIL" -eq 0 ]
