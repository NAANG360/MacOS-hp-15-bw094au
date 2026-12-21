#!/usr/bin/env python3
"""
One-shot Linux Mint setup script for HP 15-bw094au macOS Sonoma USB EFI.

What it does automatically:
1. Finds and mounts your OpenCore USB EFI partition (OPENCORE / EFI/OC/config.plist)
   and your UnPlugged ExFAT partition (if present).
2. Downloads the latest compiled kexts & RealtekWiFiBar.app from:
   https://github.com/NAANG360/MacOS-hp-15-bw094au/releases/latest
3. Downloads BlueToolFixup.kext from Acidanthera's BrcmPatchRAM latest release.
4. Copies all 4 kexts into EFI/OC/Kexts/ and safely backs up & patches config.plist
   (Kernel -> Add in proper order after Lilu.kext, plus Bluetooth NVRAM Delete keys).
5. Extracts rtw8723d_fw.bin, rtl8723d_fw.bin, and rtl8723d_config.bin directly from
   Linux Mint's /lib/firmware (handling .zst/.xz compression) and stages them +
   RealtekWiFiBar.app + a one-click Install-In-MacOS.command onto your USB.

Run on Linux Mint:
  curl -fsSL https://raw.githubusercontent.com/NAANG360/MacOS-hp-15-bw094au/main/scripts/setup_wireless_mint.py | sudo python3
"""

import argparse
import json
import lzma
import os
import plistlib
import shutil
import subprocess
import sys
import tempfile
import urllib.request
import zipfile
from pathlib import Path

REPO = "NAANG360/MacOS-hp-15-bw094au"
RELEASE_BASE = f"https://github.com/{REPO}/releases/latest/download"
ASSETS = [
    "RealtekWiFi-Release.zip",
    "RealtekBTFirmware-Release.zip",
    "StoneyThermal-Release.zip",
    "RealtekWiFiBar-Release.zip",
]
APPLE_NVRAM_GUID = "7C436110-AB2A-4BBB-A880-FE41995C9F82"
BT_NVRAM_DELETE_KEYS = [
    "bluetoothExternalDongleFailed",
    "bluetoothInternalControllerInfo",
    "bluetoothHostControllerSwitchBehavior",
]


def run(cmd, check=True, capture=False):
    return subprocess.run(
        cmd,
        check=check,
        text=True,
        stdout=subprocess.PIPE if capture else None,
        stderr=subprocess.PIPE if capture else None,
    )


def download(url: str, dst: Path) -> None:
    print(f"[*] Downloading {url} ...")
    req = urllib.request.Request(url, headers={"User-Agent": "HP-15-bw094au-Setup/1.0"})
    with urllib.request.urlopen(req, timeout=60) as resp, open(dst, "wb") as out:
        shutil.copyfileobj(resp, out)


def find_usb_partitions():
    """Return (efi_mount, data_mount, temp_mounts) for the OpenCore USB stick."""
    res = run(["lsblk", "-J", "-o", "NAME,PATH,LABEL,FSTYPE,MOUNTPOINT,RM,TRAN"], capture=True)
    data = json.loads(res.stdout)

    efi_mount = None
    data_mount = None
    temp_mounts = []

    def walk(devs, is_usb=False):
        nonlocal efi_mount, data_mount
        for d in devs:
            usb = is_usb or (d.get("tran") == "usb") or (d.get("rm") is True)
            label = (d.get("label") or "").upper()
            fstype = (d.get("fstype") or "").lower()
            path = d.get("path")
            mp = d.get("mountpoint")

            if usb and path and fstype in ("vfat", "fat32", "exfat"):
                mounted_here = None
                if mp:
                    mounted_here = Path(mp)
                else:
                    tmp_dir = Path(tempfile.mkdtemp(prefix=f"oc_{d.get('name')}_"))
                    try:
                        run(["mount", path, str(tmp_dir)])
                        mounted_here = tmp_dir
                        temp_mounts.append(tmp_dir)
                    except subprocess.CalledProcessError:
                        shutil.rmtree(tmp_dir, ignore_errors=True)
                        mounted_here = None

                if mounted_here:
                    if (mounted_here / "EFI" / "OC" / "config.plist").is_file() or label == "OPENCORE":
                        if (mounted_here / "EFI" / "OC" / "config.plist").is_file():
                            efi_mount = mounted_here
                    if label == "UNPLUGGED" or (fstype == "exfat" and data_mount is None):
                        data_mount = mounted_here

            if "children" in d:
                walk(d["children"], usb)

    walk(data.get("blockdevices", []))
    return efi_mount, data_mount, temp_mounts


def download_bluetoolfixup(work_dir: Path) -> Path:
    print("[*] Fetching latest Acidanthera BrcmPatchRAM release metadata...")
    req = urllib.request.Request(
        "https://api.github.com/repos/acidanthera/BrcmPatchRAM/releases/latest",
        headers={"User-Agent": "HP-15-bw094au-Setup/1.0"},
    )
    with urllib.request.urlopen(req, timeout=30) as resp:
        rel = json.loads(resp.read().decode("utf-8"))

    dl_url = None
    for asset in rel.get("assets", []):
        name = asset.get("name", "")
        if "RELEASE" in name.upper() and name.endswith(".zip"):
            dl_url = asset["browser_download_url"]
            break
    if not dl_url:
        raise RuntimeError("Could not locate BrcmPatchRAM RELEASE zip on GitHub")

    zip_path = work_dir / "BrcmPatchRAM.zip"
    download(dl_url, zip_path)
    out_dir = work_dir / "BrcmPatchRAM"
    with zipfile.ZipFile(zip_path) as zf:
        zf.extractall(out_dir)

    for p in out_dir.rglob("BlueToolFixup.kext"):
        if p.is_dir():
            return p
    raise RuntimeError("BlueToolFixup.kext not found inside BrcmPatchRAM zip")


def copy_kext(src_kext: Path, kexts_dir: Path) -> None:
    dst = kexts_dir / src_kext.name
    if dst.exists():
        shutil.rmtree(dst)
    shutil.copytree(src_kext, dst)
    print(f"[+] Installed {src_kext.name} -> {dst}")


def make_kext_entry(bundle_name: str, exec_name: str, min_kernel: str = "", comment: str = "") -> dict:
    return {
        "Arch": "x86_64",
        "BundlePath": bundle_name,
        "Comment": comment,
        "Enabled": True,
        "ExecutablePath": f"Contents/MacOS/{exec_name}",
        "MaxKernel": "",
        "MinKernel": min_kernel,
        "PlistPath": "Contents/Info.plist",
    }


def patch_config_plist(config_path: Path) -> None:
    backup_path = config_path.with_suffix(".plist.bak")
    shutil.copy2(config_path, backup_path)
    print(f"[+] Backed up config.plist -> {backup_path}")

    with open(config_path, "rb") as f:
        cfg = plistlib.load(f)

    # 1. Patch Kernel -> Add
    kernel_add = cfg.setdefault("Kernel", {}).setdefault("Add", [])
    desired = [
        make_kext_entry("BlueToolFixup.kext", "BlueToolFixup", "21.0.0", "Acidanthera Bluetooth fixup for macOS 12+"),
        make_kext_entry("RealtekBTFirmware.kext", "RealtekBTFirmware", "21.0.0", "RTL8723DE 0BDA:B009 USB BT firmware uploader"),
        make_kext_entry("RealtekWiFi.kext", "RealtekWiFi", "", "RTL8723DE 10EC:D723 PCIe Wi-Fi driver"),
        make_kext_entry("StoneyThermal.kext", "StoneyThermal", "", "AMD Stoney Ridge thermal sensor"),
    ]
    desired_names = {e["BundlePath"] for e in desired}

    # Remove existing entries for these 4 kexts so we insert them in clean order
    kernel_add = [e for e in kernel_add if e.get("BundlePath") not in desired_names]

    # Insert right after Lilu.kext if present, otherwise at the end
    insert_idx = len(kernel_add)
    for i, e in enumerate(kernel_add):
        if e.get("BundlePath") == "Lilu.kext":
            insert_idx = i + 1
            break

    kernel_add[insert_idx:insert_idx] = desired
    cfg["Kernel"]["Add"] = kernel_add

    # 2. Patch NVRAM -> Delete for Bluetooth reset keys
    nvram_del = cfg.setdefault("NVRAM", {}).setdefault("Delete", {})
    apple_del = nvram_del.setdefault(APPLE_NVRAM_GUID, [])
    for key in BT_NVRAM_DELETE_KEYS:
        if key not in apple_del:
            apple_del.append(key)

    with open(config_path, "wb") as f:
        plistlib.dump(cfg, f, sort_keys=False)
    print("[+] Patched config.plist (Kernel->Add order + Bluetooth NVRAM Delete keys)")


def extract_linux_firmware(rel_paths, out_dir: Path) -> None:
    fw_root = Path("/lib/firmware")
    for rel in rel_paths:
        base = fw_root / rel
        out_file = out_dir / base.name
        if base.is_file():
            shutil.copy2(base, out_file)
            print(f"[+] Copied firmware {base} -> {out_file}")
        elif base.with_suffix(base.suffix + ".zst").is_file():
            zst = base.with_suffix(base.suffix + ".zst")
            run(["zstd", "-d", "-f", "-o", str(out_file), str(zst)])
            print(f"[+] Decompressed {zst} -> {out_file}")
        elif base.with_suffix(base.suffix + ".xz").is_file():
            xz = base.with_suffix(base.suffix + ".xz")
            with lzma.open(xz, "rb") as src, open(out_file, "wb") as dst:
                shutil.copyfileobj(src, dst)
            print(f"[+] Decompressed {xz} -> {out_file}")
        else:
            print(f"[!] Warning: {base} not found in /lib/firmware (skipping)")


def write_macos_helper(stage_dir: Path) -> None:
    cmd = stage_dir / "Install-In-MacOS.command"
    cmd.write_text(
        """#!/bin/bash
set -e
DIR="$(cd "$(dirname "$0")" && pwd)"
FW_DIR="$HOME/Library/Application Support/RealtekWiFi"

echo "[*] Installing Realtek firmware blobs to $FW_DIR ..."
mkdir -p "$FW_DIR"
for f in rtw8723d_fw.bin rtl8723d_fw.bin rtl8723d_config.bin; do
  if [ -f "$DIR/$f" ]; then
    cp -f "$DIR/$f" "$FW_DIR/$f"
    echo "    + $f"
  fi
done

echo "[*] Installing RealtekWiFiBar.app to /Applications ..."
rm -rf /Applications/RealtekWiFiBar.app
ditto -x -k "$DIR/RealtekWiFiBar-Release.zip" /Applications/
xattr -dr com.apple.quarantine /Applications/RealtekWiFiBar.app 2>/dev/null || true

echo "[*] Launching RealtekWiFiBar.app ..."
open /Applications/RealtekWiFiBar.app
echo "[+] Done! Click the Wi-Fi icon in your top menu bar and turn on 'Launch at Login'."
""",
        encoding="utf-8",
    )
    os.chmod(cmd, 0o755)
    print(f"[+] Created macOS one-click installer -> {cmd}")


def main() -> None:
    if os.geteuid() != 0:
        print("[!] Please run with sudo so USB partitions can be mounted/written cleanly.")
        sys.exit(1)

    ap = argparse.ArgumentParser()
    ap.add_argument("--efi", type=Path, help="Optional path to mounted OpenCore EFI root (containing EFI/OC/config.plist)")
    ap.add_argument("--stage", type=Path, help="Optional path to USB data folder for RealtekWiFiBar.app + firmware")
    args = ap.parse_args()

    temp_mounts = []
    try:
        if args.efi:
            efi_root = args.efi
            data_root = args.stage or args.efi
        else:
            efi_root, data_root, temp_mounts = find_usb_partitions()
            if not efi_root:
                print("[!] Could not auto-detect your OpenCore USB EFI partition.")
                print("    Plug in your Cruzer Blade USB and re-run, or pass --efi /media/.../OPENCORE")
                sys.exit(1)
            if not data_root:
                data_root = efi_root

        oc_dir = efi_root / "EFI" / "OC"
        kexts_dir = oc_dir / "Kexts"
        config_path = oc_dir / "config.plist"
        if not config_path.is_file():
            print(f"[!] Missing {config_path}")
            sys.exit(1)

        print(f"[+] Using OpenCore EFI: {efi_root}")
        print(f"[+] Staging macOS app & firmware on: {data_root}")

        with tempfile.TemporaryDirectory(prefix="hp15_wireless_") as tmp:
            work = Path(tmp)
            for asset in ASSETS:
                download(f"{RELEASE_BASE}/{asset}", work / asset)

            # Extract our 3 custom kexts
            for zip_name, kext_name in [
                ("RealtekWiFi-Release.zip", "RealtekWiFi.kext"),
                ("RealtekBTFirmware-Release.zip", "RealtekBTFirmware.kext"),
                ("StoneyThermal-Release.zip", "StoneyThermal.kext"),
            ]:
                extract_dir = work / zip_name.replace(".zip", "")
                with zipfile.ZipFile(work / zip_name) as zf:
                    zf.extractall(extract_dir)
                copy_kext(extract_dir / kext_name, kexts_dir)

            # Download & install BlueToolFixup.kext
            btf_kext = download_bluetoolfixup(work)
            copy_kext(btf_kext, kexts_dir)

            # Patch config.plist
            patch_config_plist(config_path)

            # Stage macOS menu bar app + Linux firmware blobs on USB
            stage_dir = data_root / "MacOS-Wireless-Setup"
            stage_dir.mkdir(parents=True, exist_ok=True)
            shutil.copy2(work / "RealtekWiFiBar-Release.zip", stage_dir / "RealtekWiFiBar-Release.zip")
            extract_linux_firmware(
                [
                    "rtw88/rtw8723d_fw.bin",
                    "rtl_bt/rtl8723d_fw.bin",
                    "rtl_bt/rtl8723d_config.bin",
                ],
                stage_dir,
            )
            write_macos_helper(stage_dir)

        run(["sync"])
        print("\n[✓] ALL DONE! Your USB OpenCore EFI is updated and ready.")
        print(f"    When you boot macOS Sonoma, open USB -> MacOS-Wireless-Setup -> double-click Install-In-MacOS.command")

    finally:
        for mp in temp_mounts:
            subprocess.run(["umount", str(mp)], check=False)
            shutil.rmtree(mp, ignore_errors=True)


if __name__ == "__main__":
    main()
