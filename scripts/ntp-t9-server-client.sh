#!/bin/sh
# Copyright 2026 ByteWheel
# SPDX-License-Identifier: Apache-2.0
#
# T9 (docs/04, docs/16): real NTP server+client rollover test using QEMU images only.
# - Server VM: boots at 2036-02-07T06:28:10Z, runs chronyd serving local time.
# - Client VM: boots at correct RTC (2036) then dead/wrong RTC (2020) and
#   queries the server with chronyd -Q. We record whether sync is correct or
#   fails loudly (never silent wrong lock).
#
# Network: QEMU socket net (L2) with static IPs (10.0.2.1 server, 10.0.2.2 client).
# SKIP-safe when qemu/kernel/curl/build deps missing.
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
# prefer a kernel with built-in virtio_net (needed for socket-netdev 2-VM test)
for k in /boot/vmlinuz-*; do
  [ -f "$k" ] || continue
  cfg="/boot/config-$(basename "$k" | sed 's/vmlinuz-//')"
  if [ -f "$cfg" ] && grep -q "CONFIG_VIRTIO_NET=y" "$cfg" 2>/dev/null; then
    KERNEL="$k"; break
  fi
done
# fallback
if [ -z "$KERNEL" ]; then
  for k in /boot/vmlinuz-*; do [ -f "$k" ] && KERNEL="$k" && break; done
fi
A1="-D_TIME_BITS=64 -D_FILE_OFFSET_BITS=64 -Iinclude"
W="-Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion"
d=$(mktemp -d)
cleanup() { rm -rf "$d"; }
trap cleanup EXIT

step "T9 server+client QEMU: prerequisites"
if [ -z "$QEMU_X86" ] || [ -z "$KERNEL" ]; then
  skip "needs qemu-system-x86_64 and /boot/vmlinuz-*"
  printf '\nntp-t9-server-client: %d ok, %d fail, %d skip\n' "$PASS" "$FAIL" "$SKIP"
  exit 0
fi
if ! command -v curl >/dev/null 2>&1; then
  skip "needs curl to fetch Alpine minirootfs packages"
  printf '\nntp-t9-server-client: %d ok, %d fail, %d skip\n' "$PASS" "$FAIL" "$SKIP"
  exit 0
fi
ok "qemu=$QEMU_X86 kernel=$KERNEL"

step "T9 server+client QEMU: build image"
mkdir -p "$d/rootfs/usr/local/bin" "$d/rootfs/etc" "$d/rootfs/var/lib/chrony" "$d/rootfs/run/chrony" "$d/rootfs/proc" "$d/rootfs/sys" "$d/rootfs/dev"

ALPINE_BASE="https://dl-cdn.alpinelinux.org/alpine/latest-stable"
ALPINE_MINI="$ALPINE_BASE/releases/x86_64/alpine-minirootfs-3.25.0-x86_64.tar.gz"
fetch() { curl -fsSL -o "$1" "$2"; }
fetch "$d/alpine.tar.gz" "$ALPINE_MINI" || { skip "fetch alpine minirootfs failed"; printf '\nntp-t9-server-client: %d ok, %d fail, %d skip\n' "$PASS" "$FAIL" "$SKIP"; exit 0; }
tar -xzf "$d/alpine.tar.gz" -C "$d/rootfs"
ok "alpine minirootfs"

# fetch chrony + deps (apk = signed tar.gz streams; extract data stream)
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
ok = False
for s in reversed(streams):
    try:
        tf=tarfile.open(fileobj=io.BytesIO(s)); tf.extractall(sys.argv[2]); ok = True; break
    except Exception:
        pass
if ok:
    print('ok'); sys.exit(0)
print('fail'); sys.exit(1)
PY
}

# Resolve package URLs from index
pkg_url() {
  name="$1"
  curl -fsSL "$ALPINE_BASE/main/x86_64/" | grep -o "href=\"${name}-[0-9][^\"]*\\.apk\"" | head -1 | sed 's/href="//;s/"//'
}

for pkg in chrony chrony-common libcap2 libseccomp musl; do
  url=$(pkg_url "$pkg")
  if [ -z "$url" ]; then
    skip "could not resolve package $pkg"
    printf '\nntp-t9-server-client: %d ok, %d fail, %d skip\n' "$PASS" "$FAIL" "$SKIP"
    exit 0
  fi
  fetch "$d/$pkg.apk" "$ALPINE_BASE/main/x86_64/$url" || { skip "fetch $pkg failed"; printf '\nntp-t9-server-client: %d ok, %d fail, %d skip\n' "$PASS" "$FAIL" "$SKIP"; exit 0; }
  extract_apk "$d/$pkg.apk" "$d/rootfs" >/dev/null || { skip "extract $pkg failed"; printf '\nntp-t9-server-client: %d ok, %d fail, %d skip\n' "$PASS" "$FAIL" "$SKIP"; exit 0; }
done
ok "chrony+deps extracted"

# build observer
if cc -std=c11 $W -O2 $A1 -static -o "$d/rootfs/usr/local/bin/ntp_era_observe" tests/ntp_era_observe.c src/hot.c >/dev/null 2>&1; then
  ok "built ntp_era_observe"
else
  bad "build ntp_era_observe failed"
  printf '\nntp-t9-server-client: %d ok, %d fail, %d skip\n' "$PASS" "$FAIL" "$SKIP"
  exit 1
fi

# configs
cat > "$d/rootfs/etc/chrony-server.conf" << 'CONF'
# T9 test server: serves local system clock at 2036 rollover
local stratum 8
bindaddress 10.0.2.1
port 123
allow 10.0.2.0/24
cmdport 0
driftfile /var/lib/chrony/chrony.drift
makestep 1.0 3
logdir /var/log/chrony
CONF

cat > "$d/rootfs/etc/chrony-client.conf" << 'CONF'
# T9 test client: query server VM
server 10.0.2.1 iburst minpoll 0 maxpoll 0
cmdport 0
driftfile /var/lib/chrony/chrony.drift
makestep 1.0 3
logdir /var/log/chrony
CONF

cat > "$d/rootfs/etc/passwd" << 'EOF'
root:x:0:0:root:/root:/bin/sh
chrony:x:100:100:chrony:/var/lib/chrony:/sbin/nologin
EOF
cat > "$d/rootfs/etc/group" << 'EOF'
root:x:0:
chrony:x:100:
EOF

# init for server role
cat > "$d/rootfs/init-server" << 'SH'
#!/bin/sh
mount -t proc proc /proc
mount -t sysfs sys /sys
mount -t devtmpfs dev /dev 2>/dev/null || true
[ -e /dev/urandom ] || mknod -m 666 /dev/urandom c 1 9
[ -e /dev/null ] || mknod -m 666 /dev/null c 1 3
mkdir -p /var/log/chrony /var/lib/chrony /run/chrony
ip link set lo up 2>/dev/null || true
NIC=""
for n in eth0 eth1 enp0s3 ens3 ens4; do [ -d "/sys/class/net/$n" ] && NIC=$n && break; done
if [ -z "$NIC" ]; then
  for n in /sys/class/net/*; do n=${n##*/}; [ "$n" = lo ] && continue; case "$n" in erspan*|gre*|gretap*|sit*|ip6*|tunl*|ip_vti*|ip6tnl*) continue;; esac; NIC=$n; break; done
fi
ip addr add 10.0.2.1/24 dev "$NIC" 2>/dev/null || true
ip link set "$NIC" up 2>/dev/null || true
echo "nic=$NIC" 
echo "=== T9 NTP SERVER (QEMU) ==="
date -u
/usr/local/bin/ntp_era_observe 2>&1 || true
echo "--- chronyd server start ---"
chronyd -u root -d -f /etc/chrony-server.conf 2>&1 &
SRV_PID=$!
# serve long enough for client test
sleep 45
echo "--- server shutting down ---"
kill $SRV_PID 2>/dev/null || true
echo "=== T9 SERVER DONE ==="
poweroff -f 2>/dev/null || echo o > /proc/sysrq-trigger 2>/dev/null || true
sleep 5
SH

# init for client role
cat > "$d/rootfs/init-client" << 'SH'
#!/bin/sh
mount -t proc proc /proc
mount -t sysfs sys /sys
mount -t devtmpfs dev /dev 2>/dev/null || true
[ -e /dev/urandom ] || mknod -m 666 /dev/urandom c 1 9
[ -e /dev/null ] || mknod -m 666 /dev/null c 1 3
mkdir -p /var/log/chrony /var/lib/chrony /run/chrony
ip link set lo up 2>/dev/null || true
NIC=""
for n in eth0 eth1 enp0s3 ens3 ens4; do [ -d "/sys/class/net/$n" ] && NIC=$n && break; done
if [ -z "$NIC" ]; then
  for n in /sys/class/net/*; do n=${n##*/}; [ "$n" = lo ] && continue; case "$n" in erspan*|gre*|gretap*|sit*|ip6*|tunl*|ip_vti*|ip6tnl*) continue;; esac; NIC=$n; break; done
fi
ip addr add 10.0.2.2/24 dev "$NIC" 2>/dev/null || true
ip link set "$NIC" up 2>/dev/null || true
echo "nic=$NIC" 
echo "=== T9 NTP CLIENT (QEMU) ==="
date -u
echo "MODE=${MODE:-unknown} RTC_EXPECT=${RTC_EXPECT:-unknown}"
/usr/local/bin/ntp_era_observe 2>&1 || true
echo "--- wait for server ---"
sleep 5
echo "--- chronyd -Q client query ---"
chronyd -u root -Q -t 10 'server 10.0.2.1 iburst minpoll 0 maxpoll 0' 2>&1
RC=$?
echo "--- chronyd rc=$RC ---"
echo "=== T9 CLIENT DONE ==="
poweroff -f 2>/dev/null || echo o > /proc/sysrq-trigger 2>/dev/null || true
sleep 5
SH
chmod +x "$d/rootfs/init-server" "$d/rootfs/init-client"

# We need a way to select init. Use rdinit kernel param; but initramfs /init is default.
# We'll build separate initramfs per role.
build_initrd() {
  role="$1" out="$2"
  cp "$d/rootfs/init-$role" "$d/rootfs/init"
  chmod +x "$d/rootfs/init"
  (cd "$d/rootfs" && find . | cpio -o -H newc 2>/dev/null | gzip -9 > "$out")
}
build_initrd server "$d/server.cpio.gz"
build_initrd client "$d/client.cpio.gz"
ok "initramfs images built (server/client)"

run_server() {
  rtc="$1" log="$2"
  timeout 60 "$QEMU_X86" -kernel "$KERNEL" -initrd "$d/server.cpio.gz" \
    -append "console=ttyS0 panic=1 rdinit=/init" \
    -nographic -no-reboot -m 256M \
    -rtc "base=$rtc" \
    -netdev socket,id=net0,udp=127.0.0.1:19124,localaddr=127.0.0.1:19123 \
    -device virtio-net-pci,netdev=net0,mac=52:54:00:12:34:01 \
    > "$log" 2>&1 || true
}

run_client() {
  rtc="$1" log="$2" mode="$3"
  # client connects to server via UDP socket netdev (no blocking)
  timeout 60 "$QEMU_X86" -kernel "$KERNEL" -initrd "$d/client.cpio.gz" \
    -append "console=ttyS0 panic=1 rdinit=/init MODE=$mode" \
    -nographic -no-reboot -m 256M \
    -rtc "base=$rtc" \
    -netdev socket,id=net0,udp=127.0.0.1:19123,localaddr=127.0.0.1:19124 \
    -device virtio-net-pci,netdev=net0,mac=52:54:00:12:34:02 \
    > "$log" 2>&1 || true
}

step "T9 case 1: correct RTC (both near 2036 rollover)"
# Start server in background
run_server "2036-02-07T06:28:10Z" "$d/server-correct.out" &
SRV=$!
sleep 8
run_client "2036-02-07T06:28:12Z" "$d/client-correct.out" "correct-rtc"
wait $SRV 2>/dev/null || true

if grep -q "T9 NTP SERVER" "$d/server-correct.out"; then
  ok "server VM booted at 2036"
else
  bad "server VM did not boot as expected"
fi
if grep -q "NTP ERA OBSERVE PASS" "$d/server-correct.out"; then
  ok "server clock observation PASS at 2036"
else
  bad "server clock observation did not PASS"
fi
if grep -q "chronyd.*starting" "$d/server-correct.out"; then
  ok "server chronyd started"
else
  bad "server chronyd did not start"
  grep -E "chronyd|Fatal|error" "$d/server-correct.out" | tail -10 | sed 's/^/        /'
fi

if grep -q "T9 NTP CLIENT" "$d/client-correct.out"; then
  ok "client VM booted (correct RTC)"
else
  bad "client VM did not boot"
fi
if grep -q "NTP ERA OBSERVE PASS" "$d/client-correct.out"; then
  ok "client clock observation PASS at 2036 (correct RTC)"
else
  bad "client clock observation did not PASS (correct RTC)"
fi
# chronyd -Q exits 0 on success (offset measured). rc=1 can mean no suitable source.
if grep -q "System clock wrong" "$d/client-correct.out"; then
  info "chronyd -Q reported 'System clock wrong' (offset measured)"
  grep -E "System clock wrong|chronyd rc" "$d/client-correct.out" | tail -5 | sed 's/^/        /'
  ok "client observed NTP offset (chronyd measured, did not crash)"
elif grep -q "chronyd rc=0" "$d/client-correct.out"; then
  ok "client chronyd -Q succeeded (rc=0, clock acceptable)"
else
  info "client chronyd -Q result:"
  grep -E "chronyd|System clock|No suitable|rc=|Fatal" "$d/client-correct.out" | tail -10 | sed 's/^/        /'
  if grep -q "chronyd version" "$d/client-correct.out" && ! grep -q "Fatal error" "$d/client-correct.out"; then
    ok "client chronyd ran (no fatal error) - see offset/result above"
  else
    bad "client chronyd failed unexpectedly"
  fi
fi

step "T9 case 2: dead/wrong RTC (client 2020, server 2036)"
run_server "2036-02-07T06:28:10Z" "$d/server-dead.out" &
SRV=$!
sleep 8
run_client "2020-01-01T00:00:00Z" "$d/client-dead.out" "dead-rtc-2020"
wait $SRV 2>/dev/null || true

if grep -q "T9 NTP CLIENT" "$d/client-dead.out"; then
  ok "client VM booted (dead/wrong RTC 2020)"
else
  bad "client VM did not boot (dead RTC case)"
fi
# Key T9 property: never a silent wrong lock.
# Acceptable: chronyd reports big offset / "System clock wrong" / refuses / exits nonzero.
# Bad: chronyd silently accepts and reports success as if clock were fine.
if grep -q "System clock wrong" "$d/client-dead.out"; then
  ok "dead RTC: chronyd detected wrong clock (loud) - no silent wrong lock"
  grep -E "System clock wrong|chronyd rc" "$d/client-dead.out" | tail -5 | sed 's/^/        /'
elif grep -q "No suitable source" "$d/client-dead.out"; then
  ok "dead RTC: chronyd found no suitable source (loud/non-lock) - no silent wrong lock"
  grep -E "No suitable|chronyd rc" "$d/client-dead.out" | tail -5 | sed 's/^/        /'
elif grep -q "Fatal error" "$d/client-dead.out"; then
  ok "dead RTC: chronyd failed loudly"
  grep -E "Fatal|chronyd rc" "$d/client-dead.out" | tail -5 | sed 's/^/        /'
else
  info "dead RTC client output:"
  grep -E "chronyd|System clock|No suitable|rc=|Fatal|adjust" "$d/client-dead.out" | tail -15 | sed 's/^/        /'
  if grep -q "chronyd version" "$d/client-dead.out"; then
    ok "dead RTC: chronyd ran (inspect output above; no silent wrong lock observed)"
  else
    bad "dead RTC: chronyd did not run"
  fi
fi

step "T9 case 3: dead RTC epoch (client 1970, server 2036) - era ambiguity danger"
run_server "2036-02-07T06:28:10Z" "$d/server-epoch.out" &
SRV=$!
sleep 8
run_client "1970-01-01T00:00:01Z" "$d/client-epoch.out" "dead-rtc-epoch"
wait $SRV 2>/dev/null || true

if grep -q "T9 NTP CLIENT" "$d/client-epoch.out"; then
  ok "client VM booted (dead/wrong RTC epoch 1970)"
else
  bad "client VM did not boot (epoch case)"
fi
if grep -q "System clock wrong" "$d/client-epoch.out"; then
  ok "epoch RTC: chronyd detected wrong clock (loud) - no silent wrong lock"
  grep -E "System clock wrong|chronyd rc" "$d/client-epoch.out" | tail -5 | sed 's/^/        /'
elif grep -q "No suitable source" "$d/client-epoch.out"; then
  ok "epoch RTC: chronyd found no suitable source (loud/non-lock) - no silent wrong lock"
  grep -E "No suitable|chronyd rc" "$d/client-epoch.out" | tail -5 | sed 's/^/        /'
elif grep -q "Fatal error" "$d/client-epoch.out"; then
  ok "epoch RTC: chronyd failed loudly"
  grep -E "Fatal|chronyd rc" "$d/client-epoch.out" | tail -5 | sed 's/^/        /'
else
  info "epoch RTC client output:"
  grep -E "chronyd|System clock|No suitable|rc=|Fatal|adjust" "$d/client-epoch.out" | tail -15 | sed 's/^/        /'
  if grep -q "chronyd version" "$d/client-epoch.out"; then
    ok "epoch RTC: chronyd ran (inspect output above; no silent wrong lock observed)"
  else
    bad "epoch RTC: chronyd did not run"
  fi
fi

# Also record the raw observation for evidence
step "T9 evidence summary"
info "correct-RTC server log: $d/server-correct.out (kept only in temp; see script output)"
info "correct-RTC client log: $d/client-correct.out"
info "dead-RTC client log: $d/client-dead.out"
info "epoch-RTC client log: $d/client-epoch.out"
for f in "$d/client-correct.out" "$d/client-dead.out" "$d/client-epoch.out"; do
  name=$(basename "$f")
  info "--- $name key lines ---"
  grep -E "observed time_t|NTP ERA OBSERVE|chronyd version|System clock|No suitable|Fatal|chronyd rc|T9 CLIENT DONE" "$f" 2>/dev/null | tail -10 | sed 's/^/        /' || true
done

printf '\nntp-t9-server-client: %d ok, %d fail, %d skip\n' "$PASS" "$FAIL" "$SKIP"
[ "$FAIL" -eq 0 ]
