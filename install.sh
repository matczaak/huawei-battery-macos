#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
EFI_MOUNT="/Volumes/EFI"
EFI_KEXTS="$EFI_MOUNT/EFI/OC/Kexts"
EFI_PLIST="$EFI_MOUNT/EFI/OC/config.plist"

if [[ -d "$SCRIPT_DIR/HuaweiWMI.kext" && -f "$SCRIPT_DIR/huawei-battery" ]]; then
    KEXT_SRC="$SCRIPT_DIR/HuaweiWMI.kext"
    CLI_SRC="$SCRIPT_DIR/huawei-battery"
elif [[ -d "$SCRIPT_DIR/build/HuaweiWMI.kext" && -f "$SCRIPT_DIR/build/huawei-battery" ]]; then
    KEXT_SRC="$SCRIPT_DIR/build/HuaweiWMI.kext"
    CLI_SRC="$SCRIPT_DIR/build/huawei-battery"
else
    echo "Error: HuaweiWMI.kext and huawei-battery not found."
    echo "If installing from source, run 'make all' first."
    exit 1
fi

echo "==> Installing CLI to /usr/local/bin/huawei-battery (requires sudo)..."
sudo mkdir -p /usr/local/bin
sudo cp "$CLI_SRC" /usr/local/bin/huawei-battery
sudo chmod 755 /usr/local/bin/huawei-battery

if [[ ! -d "$EFI_KEXTS" || ! -f "$EFI_PLIST" ]]; then
    if [[ -z "${EFI_DEV:-}" ]]; then
        # On APFS, '/' lives in a synthesized container (e.g. disk3); resolve its physical store first.
        PHYS_STORE="$(diskutil info / | awk -F': *' '/APFS Physical Store/ {print $2; exit}')"
        if [[ -n "$PHYS_STORE" ]]; then
            BOOT_DISK="$(echo "$PHYS_STORE" | sed -E 's/s[0-9]+$//')"
        else
            BOOT_DISK="$(diskutil info / | awk -F': *' '/Part of Whole/ {print $2; exit}')"
        fi
        if [[ -n "$BOOT_DISK" ]]; then
            EFI_DEV="$(diskutil list "$BOOT_DISK" | awk '/EFI/ && /disk[0-9]+s[0-9]+/ {print $NF; exit}')"
        fi
    fi
    if [[ -z "${EFI_DEV:-}" ]]; then
        echo "Error: could not auto-detect the EFI partition for your boot disk."
        echo "Find your EFI slice with 'diskutil list' and re-run with: EFI_DEV=diskXsY ./install.sh"
        exit 1
    fi
    EXISTING_MOUNT="$(diskutil info "$EFI_DEV" 2>/dev/null | awk -F': *' '/Mount Point/ {print $2; exit}')"
    if [[ -n "$EXISTING_MOUNT" ]]; then
        EFI_MOUNT="$EXISTING_MOUNT"
        EFI_KEXTS="$EFI_MOUNT/EFI/OC/Kexts"
        EFI_PLIST="$EFI_MOUNT/EFI/OC/config.plist"
    else
        REPLY=""
        read -r -p "EFI is not mounted. Mount $EFI_DEV now? (Override with EFI_DEV=...) [y/N] " REPLY || true
        if [[ "$REPLY" =~ ^[Yy]$ ]]; then
            sudo diskutil mount "$EFI_DEV"
            EFI_MOUNT="$(diskutil info "$EFI_DEV" | awk -F': *' '/Mount Point/ {print $2; exit}')"
            EFI_KEXTS="$EFI_MOUNT/EFI/OC/Kexts"
            EFI_PLIST="$EFI_MOUNT/EFI/OC/config.plist"
        fi
    fi
fi

if [[ -d "$EFI_KEXTS" && -f "$EFI_PLIST" ]]; then
    if ! command -v python3 >/dev/null; then
        echo "Error: python3 not found; cannot modify config.plist safely."
        echo "Install Xcode Command Line Tools or edit config.plist manually."
        exit 1
    fi

    USE_EFI_SUDO=0
    if [[ ! -w "$EFI_KEXTS" || ! -w "$EFI_PLIST" ]]; then
        USE_EFI_SUDO=1
    fi
    run_efi() {
        if [[ "$USE_EFI_SUDO" -eq 1 ]]; then
            sudo "$@"
        else
            "$@"
        fi
    }

    echo "==> Copying HuaweiWMI.kext to $EFI_KEXTS (staged swap)..."
    KEXT_STAGE="$EFI_KEXTS/HuaweiWMI.kext.new"
    run_efi rm -rf "$KEXT_STAGE"
    run_efi cp -R "$KEXT_SRC" "$KEXT_STAGE"
    run_efi rm -rf "$EFI_KEXTS/HuaweiWMI.kext"
    run_efi mv "$KEXT_STAGE" "$EFI_KEXTS/HuaweiWMI.kext"

    PLIST_TMP="$EFI_PLIST.tmp.$$"
    echo "==> Registering HuaweiWMI.kext in $EFI_PLIST..."
    if ! run_efi python3 - "$EFI_PLIST" "$PLIST_TMP" <<'PY'
import plistlib, sys

plist_path = sys.argv[1]
tmp_path = sys.argv[2]
with open(plist_path, "rb") as f:
    cfg = plistlib.load(f)

kernel_add = cfg.setdefault("Kernel", {}).setdefault("Add", [])
existing = next((entry for entry in kernel_add if entry.get("BundlePath") == "HuaweiWMI.kext"), None)
if existing is None:
    kernel_add.append({
        "Arch": "x86_64",
        "BundlePath": "HuaweiWMI.kext",
        "Comment": "Huawei WMI battery charge limit bridge",
        "Enabled": True,
        "ExecutablePath": "Contents/MacOS/HuaweiWMI",
        "MaxKernel": "",
        "MinKernel": "20.0.0",
        "PlistPath": "Contents/Info.plist",
    })
    with open(tmp_path, "wb") as f:
        plistlib.dump(cfg, f, sort_keys=False)
    print("Added HuaweiWMI.kext to Kernel -> Add.")
else:
    changed = False
    if existing.get("Enabled") is not True:
        print("Warning: HuaweiWMI.kext was disabled in config.plist; forcing Enabled = True.")
        existing["Enabled"] = True
        changed = True
    if existing.get("ExecutablePath") != "Contents/MacOS/HuaweiWMI":
        print("Warning: fixing ExecutablePath for HuaweiWMI.kext in config.plist.")
        existing["ExecutablePath"] = "Contents/MacOS/HuaweiWMI"
        changed = True
    if existing.get("PlistPath") != "Contents/Info.plist":
        print("Warning: fixing PlistPath for HuaweiWMI.kext in config.plist.")
        existing["PlistPath"] = "Contents/Info.plist"
        changed = True
    if changed:
        with open(tmp_path, "wb") as f:
            plistlib.dump(cfg, f, sort_keys=False)
    else:
        print("HuaweiWMI.kext already present and valid in Kernel -> Add.")
PY
    then
        run_efi rm -f "$PLIST_TMP"
        echo "Error: failed to generate updated config.plist. Original untouched."
        exit 1
    fi

    if [[ -f "$PLIST_TMP" ]]; then
        if ! run_efi plutil -lint "$PLIST_TMP" >/dev/null; then
            run_efi rm -f "$PLIST_TMP"
            echo "Error: updated config.plist failed plutil validation! Original untouched."
            exit 1
        fi
        BACKUP_PATH="$EFI_PLIST.bak.$(date +%Y%m%d-%H%M%S)"
        echo "==> Backing up config.plist to $BACKUP_PATH..."
        run_efi cp "$EFI_PLIST" "$BACKUP_PATH"
        run_efi mv "$PLIST_TMP" "$EFI_PLIST"
    fi
    if ! run_efi plutil -lint "$EFI_PLIST" >/dev/null; then
        echo "Error: $EFI_PLIST failed plutil validation!"
        exit 1
    fi
    echo "==> config.plist validated OK."
else
    echo "Error: OpenCore EFI not found/mounted; HuaweiWMI.kext was not installed."
    echo "Mount your EFI partition (or set EFI_DEV=...) and re-run install.sh."
    exit 1
fi

echo "==> Installing boot-restore LaunchDaemon (requires sudo)..."
if ioreg -c HuaweiWMI -r 2>/dev/null | grep -q "HuaweiWMI"; then
    sudo /usr/local/bin/huawei-battery daemon install
else
    sudo /usr/local/bin/huawei-battery daemon install --no-load
fi

echo ""
echo "Done! Reboot so OpenCore loads HuaweiWMI.kext, then run:"
echo "  sudo huawei-battery 70 40"
echo "(Add --new if your BIOS uses the newer WMI format.)"
