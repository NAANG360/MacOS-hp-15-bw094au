#!/usr/bin/env python3
"""
Auto-detects laptop trackpad bus on Linux (I2C vs PS/2) and patches an OpenCore
EFI folder with the right driver stack:
  - i2c          : Downloads VoodooI2C (v2.9.1+ AMD support) + VoodooI2CHID,
                   disables conflicting VoodooPS2Trackpad/Mouse/Input plugins,
                   and adds -vi2c-force-polling so GPIO pinning isn't required.
  - ps2-trackpad : Ensures VoodooPS2Controller + VoodooInput + Keyboard + Trackpad
                   are installed/enabled in order and disables VoodooPS2Mouse.
  - ps2-mouse    : Fallback generic PS/2 mouse driver (disables VoodooPS2Trackpad,
                   enables VoodooPS2Mouse) for stubborn PS/2 pads in Recovery.
"""

import argparse
import json
import os
import plistlib
import re
import shutil
import sys
import tempfile
import urllib.error
import urllib.request
import zipfile
from pathlib import Path

USER_AGENT = "StoneyRidge-TrackpadFix/1.0"
VOODOOPS2_API = "https://api.github.com/repos/acidanthera/VoodooPS2/releases"
VOODOOI2C_API = "https://api.github.com/repos/VoodooI2C/VoodooI2C/releases"


def http_get_json(url: str):
    req = urllib.request.Request(
        url,
        headers={"User-Agent": USER_AGENT, "Accept": "application/vnd.github+json"},
    )
    with urllib.request.urlopen(req, timeout=30) as resp:
        return json.loads(resp.read().decode("utf-8"))


def download_file(url: str, dest: Path) -> Path:
    print(f"  -> Downloading {url}")
    req = urllib.request.Request(url, headers={"User-Agent": USER_AGENT})
    with urllib.request.urlopen(req, timeout=60) as resp, open(dest, "wb") as out:
        shutil.copyfileobj(resp, out)
    return dest


def get_release_zip_url(api_url: str) -> tuple[str, str]:
    releases = http_get_json(api_url)
    if isinstance(releases, dict):
        releases = [releases]
    published = [r for r in releases if not r.get("draft")]
    ordered = [r for r in published if not r.get("prerelease")] + [
        r for r in published if r.get("prerelease")
    ]
    for rel in ordered:
        zips = [a for a in rel.get("assets", []) if a.get("name", "").lower().endswith(".zip")]
        if not zips:
            continue
        for a in zips:
            n = a["name"].lower()
            if "release" in n and "debug" not in n:
                return a["browser_download_url"], rel.get("tag_name", "unknown")
        for a in zips:
            if "debug" not in a["name"].lower():
                return a["browser_download_url"], rel.get("tag_name", "unknown")
        return zips[0]["browser_download_url"], rel.get("tag_name", "unknown")
    raise RuntimeError(f"No .zip release asset found at {api_url}")


def detect_linux_trackpad_mode() -> tuple[str, str]:
    devices_path = Path("/proc/bus/input/devices")
    if not devices_path.exists():
        return "ps2-trackpad", "Could not read /proc/bus/input/devices; defaulting to ps2-trackpad"

    blocks = devices_path.read_text(encoding="utf-8", errors="ignore").split("\n\n")
    candidates = []
    for blk in blocks:
        name_m = re.search(r'^N:\s*Name="(.*)"', blk, re.M)
        bus_m = re.search(r"^I:\s*Bus=([0-9a-fA-F]+)", blk, re.M)
        sysfs_m = re.search(r"^S:\s*Sysfs=(.*)", blk, re.M)
        if not name_m or not bus_m:
            continue
        name = name_m.group(1)
        bus = bus_m.group(1).lower()
        sysfs = sysfs_m.group(1).lower() if sysfs_m else ""
        lname = name.lower()
        if any(k in lname for k in ("touchpad", "trackpad", "synap", "elan", "alps", "msft0001", "cust0001", "ftcs")):
            candidates.append((bus, name, sysfs))

    for bus, name, sysfs in candidates:
        if bus == "0018" or "i2c" in sysfs:
            return "i2c", f"Detected I2C touchpad: {name} (Bus={bus})"
    for bus, name, sysfs in candidates:
        if bus in ("0011", "001d") or "serio" in sysfs or "rmi" in sysfs:
            return "ps2-trackpad", f"Detected PS/2 or SMBus touchpad: {name} (Bus={bus})"

    return "ps2-trackpad", "No explicit touchpad match found; defaulting to ps2-trackpad"


def extract_top_level_kexts(zip_path: Path, extract_dir: Path) -> dict[str, Path]:
    with zipfile.ZipFile(zip_path, "r") as zf:
        zf.extractall(extract_dir)
    found = {}
    for root, dirs, _ in os.walk(extract_dir):
        if "__MACOSX" in Path(root).parts:
            continue
        for d in list(dirs):
            if d.endswith(".kext"):
                full = Path(root) / d
                if d not in found or len(full.parts) < len(found[d].parts):
                    found[d] = full
                dirs.remove(d)
    return found


def copy_bundle(src: Path, dst: Path):
    if dst.exists():
        shutil.rmtree(dst)
    shutil.copytree(src, dst)


def build_kext_entry(kext_path: Path, bundle_path: str, comment: str = "", enabled: bool = True) -> dict:
    exec_path = ""
    info_plist = kext_path / "Contents" / "Info.plist"
    if info_plist.exists():
        try:
            info = plistlib.load(open(info_plist, "rb"))
            exe = info.get("CFBundleExecutable")
            if exe and (kext_path / "Contents" / "MacOS" / exe).is_file():
                exec_path = f"Contents/MacOS/{exe}"
        except Exception:
            pass
    if not exec_path:
        macos_dir = kext_path / "Contents" / "MacOS"
        if macos_dir.is_dir():
            bins = [p for p in macos_dir.iterdir() if p.is_file() and not p.name.startswith(".")]
            if bins:
                exec_path = f"Contents/MacOS/{bins[0].name}"
    return {
        "Arch": "Any",
        "BundlePath": bundle_path,
        "Comment": comment,
        "Enabled": enabled,
        "ExecutablePath": exec_path,
        "MaxKernel": "",
        "MinKernel": "",
        "PlistPath": "Contents/Info.plist",
    }


def ensure_voodoops2_installed(kexts_dir: Path, tmp_path: Path) -> Path:
    dst = kexts_dir / "VoodooPS2Controller.kext"
    if dst.is_dir():
        return dst
    print("[+] VoodooPS2Controller.kext missing on EFI; downloading latest acidanthera/VoodooPS2...")
    url, tag = get_release_zip_url(VOODOOPS2_API)
    z = download_file(url, tmp_path / "VoodooPS2.zip")
    kexts = extract_top_level_kexts(z, tmp_path / "vps2_ext")
    if "VoodooPS2Controller.kext" not in kexts:
        raise RuntimeError("VoodooPS2Controller.kext not found in archive")
    copy_bundle(kexts["VoodooPS2Controller.kext"], dst)
    print(f"[+] Installed VoodooPS2Controller.kext ({tag})")
    return dst


def set_boot_arg(config: dict, flag: str, present: bool):
    guid = "7C436110-AB2A-4BBB-A880-FE41995C9F82"
    nvram_add = config.setdefault("NVRAM", {}).setdefault("Add", {}).setdefault(guid, {})
    args = [a for a in str(nvram_add.get("boot-args", "")).split() if a != flag]
    if present:
        args.append(flag)
    nvram_add["boot-args"] = " ".join(args)


def patch_trackpad(efi_dir: Path, mode: str, i2c_satellite: str, force_polling: bool):
    oc_dir = efi_dir / "OC"
    kexts_dir = oc_dir / "Kexts"
    config_path = oc_dir / "config.plist"

    if not config_path.exists():
        raise FileNotFoundError(f"config.plist not found at {config_path}")

    backup_path = oc_dir / "config.plist.pre_trackpad.bak"
    if not backup_path.exists():
        shutil.copy2(config_path, backup_path)
        print(f"[+] Backed up config.plist -> {backup_path.name}")

    config = plistlib.load(open(config_path, "rb"))
    kernel_add = config.setdefault("Kernel", {}).setdefault("Add", [])

    with tempfile.TemporaryDirectory(prefix="tp_fix_") as tmp:
        tmp_path = Path(tmp)
        vps2_dir = ensure_voodoops2_installed(kexts_dir, tmp_path)

        kernel_add[:] = [
            e for e in kernel_add
            if not str(e.get("BundlePath", "")).startswith(("VoodooPS2Controller.kext", "VoodooI2C"))
        ]

        plugins_dir = vps2_dir / "Contents" / "PlugIns"
        def add_vps2_plugin(name: str, enabled: bool):
            p = plugins_dir / name
            if p.is_dir():
                kernel_add.append(
                    build_kext_entry(p, f"VoodooPS2Controller.kext/Contents/PlugIns/{name}", f"VoodooPS2 {name}", enabled=enabled)
                )

        if mode == "i2c":
            print("[+] Applying I2C mode (VoodooI2C + satellite, PS/2 keyboard only)...")
            url, tag = get_release_zip_url(VOODOOI2C_API)
            z = download_file(url, tmp_path / "VoodooI2C.zip")
            extracted = extract_top_level_kexts(z, tmp_path / "vi2c_ext")
            if "VoodooI2C.kext" not in extracted or i2c_satellite not in extracted:
                raise RuntimeError(f"Expected VoodooI2C.kext and {i2c_satellite} in archive; got {list(extracted)}")

            vi2c_dst = kexts_dir / "VoodooI2C.kext"
            sat_dst = kexts_dir / i2c_satellite
            copy_bundle(extracted["VoodooI2C.kext"], vi2c_dst)
            copy_bundle(extracted[i2c_satellite], sat_dst)
            print(f"[+] Installed VoodooI2C.kext + {i2c_satellite} ({tag})")

            kernel_add.append(build_kext_entry(vps2_dir, "VoodooPS2Controller.kext", "PS/2 Controller (Keyboard)", enabled=True))
            add_vps2_plugin("VoodooPS2Keyboard.kext", enabled=True)
            add_vps2_plugin("VoodooInput.kext", enabled=False)
            add_vps2_plugin("VoodooPS2Trackpad.kext", enabled=False)
            add_vps2_plugin("VoodooPS2Mouse.kext", enabled=False)

            vi2c_plugins = vi2c_dst / "Contents" / "PlugIns"
            for dep in ("VoodooI2CServices.kext", "VoodooGPIO.kext", "VoodooInput.kext"):
                dp = vi2c_plugins / dep
                if dp.is_dir():
                    kernel_add.append(
                        build_kext_entry(dp, f"VoodooI2C.kext/Contents/PlugIns/{dep}", f"VoodooI2C dep: {dep}", enabled=True)
                    )
            kernel_add.append(build_kext_entry(vi2c_dst, "VoodooI2C.kext", f"VoodooI2C core ({tag})", enabled=True))
            kernel_add.append(build_kext_entry(sat_dst, i2c_satellite, f"VoodooI2C satellite ({tag})", enabled=True))

            set_boot_arg(config, "-vi2c-force-polling", present=force_polling)
            if force_polling:
                print("[+] Added -vi2c-force-polling to boot-args (works without custom GPIO SSDT)")

        elif mode == "ps2-trackpad":
            print("[+] Applying PS/2 Trackpad mode (VoodooPS2Trackpad ON, VoodooPS2Mouse OFF)...")
            kernel_add.append(build_kext_entry(vps2_dir, "VoodooPS2Controller.kext", "PS/2 Controller", enabled=True))
            add_vps2_plugin("VoodooInput.kext", enabled=True)
            add_vps2_plugin("VoodooPS2Keyboard.kext", enabled=True)
            add_vps2_plugin("VoodooPS2Trackpad.kext", enabled=True)
            add_vps2_plugin("VoodooPS2Mouse.kext", enabled=False)
            set_boot_arg(config, "-vi2c-force-polling", present=False)

        elif mode == "ps2-mouse":
            print("[+] Applying PS/2 Mouse fallback mode (VoodooPS2Mouse ON, VoodooPS2Trackpad OFF)...")
            kernel_add.append(build_kext_entry(vps2_dir, "VoodooPS2Controller.kext", "PS/2 Controller", enabled=True))
            add_vps2_plugin("VoodooPS2Keyboard.kext", enabled=True)
            add_vps2_plugin("VoodooPS2Mouse.kext", enabled=True)
            add_vps2_plugin("VoodooInput.kext", enabled=False)
            add_vps2_plugin("VoodooPS2Trackpad.kext", enabled=False)
            set_boot_arg(config, "-vi2c-force-polling", present=False)

    with open(config_path, "wb") as f:
        plistlib.dump(config, f, fmt=plistlib.FMT_XML, sort_keys=False)

    print("[+] Enabled Voodoo entries in config.plist:")
    for e in kernel_add:
        if e.get("Enabled") and "voodoo" in e.get("BundlePath", "").lower():
            print(f"    - {e['BundlePath']}")
    print(f"[DONE] Patched {config_path}")


def main():
    parser = argparse.ArgumentParser(description="Fix built-in trackpad in OpenCore EFI.")
    parser.add_argument("--efi", type=Path, required=True, help="Path to EFI folder (e.g., /mnt/oc_usb/EFI)")
    parser.add_argument("--mode", choices=["auto", "i2c", "ps2-trackpad", "ps2-mouse"], default="auto")
    parser.add_argument("--i2c-satellite", default="VoodooI2CHID.kext", help="Satellite kext for I2C mode")
    parser.add_argument("--no-polling", action="store_true", help="Do not add -vi2c-force-polling in I2C mode")
    args = parser.parse_args()

    mode = args.mode
    if mode == "auto":
        mode, reason = detect_linux_trackpad_mode()
        print(f"[+] Auto-detect: {reason} -> using mode '{mode}'")

    patch_trackpad(
        efi_dir=args.efi.resolve(),
        mode=mode,
        i2c_satellite=args.i2c_satellite,
        force_polling=not args.no_polling,
    )


if __name__ == "__main__":
    try:
        main()
    except urllib.error.HTTPError as e:
        sys.exit(f"[HTTP ERROR] {e.code} {e.reason} on {e.url}")
    except Exception as e:
        sys.exit(f"[ERROR] {e}")
