#!/usr/bin/env bash
# One-time builder for the tiny on-demand Alpine ARM64 flash VM.
# Downloads the pinned Alpine cloud image, builds a cloud-init seed ISO,
# boots it once to install the Python deps used by jl-uboot-tool and copies
# the tool into the VM image, then powers off.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
source "$HERE/common.sh"

if [ ! -f "$HERE/$ALPINE_BASE" ]; then
    echo "== downloading $ALPINE_BASE"
    curl -fL -A "Mozilla/5.0" -o "$HERE/$ALPINE_BASE.part" "$ALPINE_URL"
    mv "$HERE/$ALPINE_BASE.part" "$HERE/$ALPINE_BASE"
fi
echo "== verifying image sha512"
got=$(shasum -a 512 "$HERE/$ALPINE_BASE" | awk '{print $1}')
if [ "$got" != "$ALPINE_SHA512" ]; then
    echo "SHA-512 mismatch: got $got expected $ALPINE_SHA512" >&2
    exit 1
fi

if [ ! -f "$HERE/id_ed25519" ]; then
    echo "== generating VM ssh key"
    ssh-keygen -q -t ed25519 -N '' -f "$HERE/id_ed25519"
fi

if [ ! -f "$UEFI_CODE" ] || [ ! -f "$UEFI_VARS_SRC" ]; then
    echo "QEMU arm64 UEFI firmware not found under $QEMU_FW_DIR" >&2
    exit 1
fi
if [ ! -f "$ROOT/third_party/jl-uboot-tool/scsiio/linuxport.py" ]; then
    echo "third_party/jl-uboot-tool is missing scsiio/linuxport.py; run scripts/setup-env.sh" >&2
    exit 1
fi

echo "== preparing UEFI vars, qcow2 overlay and cloud-init seed"
cp -f "$UEFI_VARS_SRC" "$HERE/vars.fd"
if [ -f "$HERE/flash-vm.qcow2" ]; then
    rm -f "$HERE/flash-vm.qcow2"
fi
qemu-img create -q -f qcow2 -F qcow2 -b "$HERE/$ALPINE_BASE" "$HERE/flash-vm.qcow2"

mkdir -p "$HERE/seed"
PUBKEY=$(cat "$HERE/id_ed25519.pub")
# Ephemeral random password so the account is not marked locked (sshd rejects
# pubkey auth for shadow '!' accounts); password auth stays disabled.
VM_PASS=$(openssl rand -hex 24)
cat > "$HERE/seed/meta-data" <<EOF
instance-id: g7-flash-vm-1
local-hostname: g7flash
EOF
cat > "$HERE/seed/user-data" <<EOF
#cloud-config
hostname: g7flash
users:
  - name: dev
    groups: wheel
    shell: /bin/ash
    lock_passwd: false
    ssh_authorized_keys:
      - $PUBKEY
chpasswd:
  expire: false
  users:
    - name: dev
      password: $VM_PASS
      type: text
ssh_pwauth: false
disable_root: true
runcmd:
  - [ sh, -c, "sleep 3; ip -6 route del default 2>/dev/null || true; echo 1 > /proc/sys/net/ipv6/conf/eth0/disable_ipv6 2>/dev/null || true; echo 'nameserver 10.0.2.3' > /etc/resolv.conf; apk add --no-cache python3 py3-pip doas; echo sg >> /etc/modules" ]
  - [ sh, -c, "mkdir -p /etc/doas.d && echo 'permit nopass dev as root' > /etc/doas.d/doas.conf" ]
  - [ sh, -c, "python3 -m pip install --break-system-packages --no-cache-dir crcmod pyyaml pycryptodomex tqdm" ]
  - [ sh, -c, "touch /var/lib/flashvm-ready" ]
EOF
rm -f "$HERE/seed.iso"
hdiutil makehybrid -quiet -o "$HERE/seed.iso" -iso -joliet -default-volume-name cidata "$HERE/seed"

echo "== first boot (installing VM packages)"
"$HERE/vm-start.sh" --first-boot
# Wait for cloud-init runcmd installation marker.
ok=0
for _ in $(seq 1 180); do
    if vm_ssh "test -f /var/lib/flashvm-ready" >/dev/null 2>&1; then ok=1; break; fi
    sleep 1
done
if [ "$ok" != 1 ]; then
    echo "cloud-init did not finish; see $HERE/serial.log" >&2
    tail -40 "$HERE/serial.log" || true
    "$HERE/vm-stop.sh" || true
    exit 1
fi

echo "== installing jl-uboot-tool into VM"
vm_ssh "rm -rf ~/jl-uboot-tool"
vm_scp -r "$ROOT/third_party/jl-uboot-tool" dev@127.0.0.1:jl-uboot-tool
vm_ssh "touch ~/.flashvm-ready"

echo "== verifying VM"
vm_ssh "set -e; python3 -c 'import crcmod, yaml, Cryptodome, tqdm'; test -f ~/.flashvm-ready; cd ~/jl-uboot-tool && python3 jluboottool.py --help >/dev/null && echo 'VM checks passed'"

echo "== stopping VM"
"$HERE/vm-stop.sh"
echo "Flash VM ready: $HERE/flash-vm.qcow2"
echo "Run: $HERE/vm-run.sh 'cd ~/jl-uboot-tool && python3 jluboottool.py --help'"
