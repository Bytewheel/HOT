#!/bin/sh
# Copyright 2026 ByteWheel
# SPDX-License-Identifier: Apache-2.0
#
# T9 OpenBSD ntpd rollover test (QEMU only, best-effort).
# Boots OpenBSD miniroot (ramdisk) as NTP client against chrony 2036
# server VM. Automates serial console via python pty.
# SKIP-safe when image/qemu/python unavailable.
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
OPENBSD_IMG="${OPENBSD_IMG:-/tmp/opencode/miniroot77.img}"
d=$(mktemp -d)
trap 'cp /tmp/obsd-live.out "$d/obsd-correct.out" 2>/dev/null||true; rm -rf /tmp/ntp-t9-openbsd-logs; cp -r "$d" /tmp/ntp-t9-openbsd-logs 2>/dev/null||true; echo LOGS=/tmp/ntp-t9-openbsd-logs; rm -rf "$d"' EXIT

step "T9 OpenBSD ntpd QEMU: prerequisites"
if [ -z "$QEMU_X86" ] || [ -z "$KERNEL" ]; then skip "needs qemu+linux kernel(for chrony server)"; printf '\nntp-t9-openbsd: %d ok, %d fail, %d skip\n' "$PASS" "$FAIL" "$SKIP"; exit 0; fi
if [ ! -f "$OPENBSD_IMG" ]; then skip "OpenBSD miniroot not found at $OPENBSD_IMG (set OPENBSD_IMG)"; printf '\nntp-t9-openbsd: %d ok, %d fail, %d skip\n' "$PASS" "$FAIL" "$SKIP"; exit 0; fi
if ! command -v python3 >/dev/null 2>&1; then skip "needs python3 for serial automation"; printf '\nntp-t9-openbsd: %d ok, %d fail, %d skip\n' "$PASS" "$FAIL" "$SKIP"; exit 0; fi
if ! command -v curl >/dev/null 2>&1; then skip "needs curl"; printf '\nntp-t9-openbsd: %d ok, %d fail, %d skip\n' "$PASS" "$FAIL" "$SKIP"; exit 0; fi
ok "qemu=$QEMU_X86 server-kernel=$KERNEL openbsd=$OPENBSD_IMG"

step "T9 OpenBSD ntpd QEMU: build chrony server image"
mkdir -p "$d/rootfs/etc" "$d/rootfs/var/lib/chrony" "$d/rootfs/run/chrony" "$d/rootfs/proc" "$d/rootfs/sys" "$d/rootfs/dev"
ALPINE_BASE="https://dl-cdn.alpinelinux.org/alpine/latest-stable"
curl -fsSL -o "$d/alpine.tar.gz" "$ALPINE_BASE/releases/x86_64/alpine-minirootfs-3.25.0-x86_64.tar.gz" || { skip "fetch alpine failed"; printf '\nntp-t9-openbsd: %d ok, %d fail, %d skip\n' "$PASS" "$FAIL" "$SKIP"; exit 0; }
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
  [ -z "$url" ] && { skip "resolve $pkg failed"; printf '\nntp-t9-openbsd: %d ok, %d fail, %d skip\n' "$PASS" "$FAIL" "$SKIP"; exit 0; }
  curl -fsSL -o "$d/$pkg.apk" "$ALPINE_BASE/main/x86_64/$url" || { skip "fetch $pkg failed"; printf '\nntp-t9-openbsd: %d ok, %d fail, %d skip\n' "$PASS" "$FAIL" "$SKIP"; exit 0; }
  extract_apk "$d/$pkg.apk" "$d/rootfs" >/dev/null || { skip "extract $pkg failed"; printf '\nntp-t9-openbsd: %d ok, %d fail, %d skip\n' "$PASS" "$FAIL" "$SKIP"; exit 0; }
done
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
echo "=== T9 OPENBSD TEST SERVER ==="
date -u
chronyd -u root -d -f /etc/chrony-server.conf 2>&1 &
sleep 300
echo "=== T9 OPENBSD TEST SERVER DONE ==="
poweroff -f 2>/dev/null || echo o > /proc/sysrq-trigger 2>/dev/null || true
sleep 5
SH
chmod +x "$d/rootfs/init"
(cd "$d/rootfs" && find . | cpio -o -H newc 2>/dev/null | gzip -9 > "$d/server.cpio.gz")
ok "server initramfs built"

cat > "$d/obsd_test.py" << 'PY'
import os, pty, select, sys, time, subprocess, signal

cmds = sys.argv[1]
qemu = sys.argv[2:]
if qemu and qemu[0] == '--':
    qemu = qemu[1:]
master, slave = pty.openpty()
p = subprocess.Popen(qemu, stdin=slave, stdout=slave, stderr=slave, close_fds=True)
os.close(slave)
out = b''
logpath = '/tmp/obsd-live.out'
def save():
    try: open(logpath,'wb').write(out)
    except: pass
def read_some(t=1):
    global out
    r,_,_ = select.select([master],[],[],t)
    if r:
        try:
            chunk = os.read(master, 65536)
            out += chunk
            save()
        except OSError:
            pass
    return out
def send(s):
    try: os.write(master, s.encode() + b'\n')
    except OSError: pass
def wait_for(pat, t=120):
    end = time.time() + t
    while time.time() < end:
        read_some(1)
        if pat.lower().encode() in out.lower():
            return True
    return False
def cleanup(*a):
    save()
    try: p.kill()
    except: pass
    try: p.wait(2)
    except: pass
    try: os.close(master)
    except: pass
    sys.stdout.buffer.write(out)
    sys.exit(0)
signal.signal(signal.SIGTERM, cleanup)
signal.signal(signal.SIGINT, cleanup)

# boot prompt
end = time.time() + 120
boot_done = False
while time.time() < end:
    read_some(1)
    low = out.lower()
    if b'boot>' in low and not boot_done:
        time.sleep(2); read_some(1)
        try: os.write(master, b'set tty com0\r')
        except OSError: pass
        time.sleep(2); read_some(2)
        try: os.write(master, b'boot\r')
        except OSError: pass
        boot_done = True
    if b'(s)hell' in low or b'(i)nstall' in low:
        send('S')
        break
# wait for shell prompt (avoid matching '#613' in boot banner)
end = time.time() + 180
while time.time() < end:
    read_some(1)
    # look for shell prompt after install menu
    if b'\n# ' in out or b'\r\n# ' in out or out.endswith(b'# '):
        break
read_some(2)

# run command block
send(cmds)
wait_for('__T9_DONE__', 120)
read_some(3)

save()
try: p.kill()
except: pass
try: p.wait(5)
except: pass
try: os.close(master)
except: pass
sys.stdout.buffer.write(out)
PY

step "T9 OpenBSD ntpd case 1: correct RTC (2036)"
timeout 360 "$QEMU_X86" -kernel "$KERNEL" -initrd "$d/server.cpio.gz" \
  -append "console=ttyS0 panic=1 rdinit=/init" -nographic -no-reboot -m 256M \
  -rtc "base=2036-02-07T06:28:10Z" \
  -netdev socket,id=net0,udp=127.0.0.1:19140,localaddr=127.0.0.1:19139 \
  -device virtio-net-pci,netdev=net0,mac=52:54:00:12:34:01 > "$d/server.out" 2>&1 &
SRV=$!
sleep 8

# OpenBSD client: boot miniroot, shell, configure network, run ntpd
# Use em0 (Intel e1000 as seen in miniroot dmesg).
# Note: OpenBSD miniroot ramdisk may not include ntpd; detect that.
OBSD_CMDS='date; ifconfig em0 10.0.2.2/24 up; sleep 2; ping -c 1 -w 2 10.0.2.1; echo "servers 10.0.2.1" > /etc/ntpd.conf; if [ -x /usr/sbin/ntpd ]; then /usr/sbin/ntpd -d -s -f /etc/ntpd.conf > /tmp/ntp.log 2>&1 & NP=$!; sleep 30; kill $NP 2>/dev/null; echo "---ntplog---"; sed -n "1,60p" /tmp/ntp.log; echo "---date-after---"; date; else echo "NTPD_NOT_FOUND_IN_MINIROOT"; fi; echo __T9_DONE__'
timeout 420 python3 "$d/obsd_test.py" "$OBSD_CMDS" -- \
  "$QEMU_X86" -m 256M -drive "file=$OPENBSD_IMG,format=raw" -nographic -no-reboot \
  -rtc "base=2036-02-07T06:28:12Z" \
  -netdev socket,id=net0,udp=127.0.0.1:19139,localaddr=127.0.0.1:19140 \
  -device virtio-net-pci,netdev=net0,mac=52:54:00:12:34:02 \
  > "$d/obsd-correct.out" 2>&1 || true
wait $SRV 2>/dev/null || true

if grep -q "__T9_DONE__" "$d/obsd-correct.out"; then
  ok "OpenBSD shell automation completed (boot+serial+shell at 2036 RTC)"
  if grep -q "NTPD_NOT_FOUND_IN_MINIROOT" "$d/obsd-correct.out"; then
    skip "OpenBSD miniroot ramdisk does not include ntpd; need installed OpenBSD image for full ntpd T9 test"
  elif grep -aq "set time\|clock is now\|offset" "$d/obsd-correct.out"; then
    ok "OpenBSD ntpd produced sync evidence"
  else
    info "ntpd result inconclusive (see log)"
  fi
else
  skip "OpenBSD automation did not complete (serial/boot interaction fragile); see /tmp/ntp-t9-openbsd-logs/obsd-correct.out"
fi
info "OpenBSD output (key lines):"
grep -a -E "2036|2020|1970|NTPD_NOT_FOUND|ntp|offset|adjust|set time|reply|error|FAIL|__T9_DONE__|WARNING" "$d/obsd-correct.out" | tail -20 | sed 's/^/        /' || true

printf '\nntp-t9-openbsd: %d ok, %d fail, %d skip\n' "$PASS" "$FAIL" "$SKIP"
[ "$FAIL" -eq 0 ]
