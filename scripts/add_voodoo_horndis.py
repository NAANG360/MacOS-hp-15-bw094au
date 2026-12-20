#!/usr/bin/env python3
"""
Downloads and installs VoodooPS2Controller.kext (with nested PlugIns in valid
OpenCore load order) and HoRNDIS.kext (TomHeaven macOS 11+/Sonoma fork) into
an existing OpenCore EFI folder and registers them in config.plist.
"""

import argparse
import json
import os
import plistlib
import shutil
import sys
import tempfile
import urllib.error
import urllib.request
import zipfile
from pathlib import Path

USER_AGENT = "StoneyRidge-OpCore-Addons/1.0"
VOODOOPS2_API = "https://api.github.com/repos/acidanthera/VoodooPS2/releases"
HORNDIS_API = "https://api.github.com/repos/TomHeaven/HoRNDIS/releases"

VOODOO_PLUGIN_ORDER = [
    "VoodooInput.kext",
    "VoodooPS2Keyboard.kext",
    "VoodooPS2Trackpad.kext",
    "VoodooPS2Mouse.kext",
]


def http_get_json(url: str):
    req = urllib.request.Request(
        url,
        headers={
            "User-Agent": USER_AGENT,
            "Accept": "application/vnd.github+json",
        },
    )
    with urllib.request.urlopen(req, timeout=30) as resp:
        return json.loads(resp.read().decode("utf-8"))


def download_file(url: str, dest: Path) -> Path:
    print(f"  -> Downloading {url}")
    req = urllib.request.Request(url, headers={"User-Agent": USER_AGENT})
    with urllib.request.urlopen(req, timeout=60) as resp, open(dest, "wb") as out:
        shutil.copyfileobj(resp, out)
    return dest


def _pick_zip_asset(release: dict) -> str | None:
    assets = release.get("assets", [])
    zips = [a for a in assets if a.get("name", "").lower().endswith(".zip")]
    if not zips:
        return None
    for a in zips:
        name = a["name"].lower()
        if "release" in name and "debug" not in name:
            return a["browser_download_url"]
    for a in zips:
        if "debug" not in a["name"].lower():
            return a["browser_download_url"]
    return zips[0]["browser_download_url"]


def get_release_zip_url(api_url: str, prefer_stable: bool = True) -> tuple[str, str]:
    releases = http_get_json(api_url)
    if isinstance(releases, dict):
        releases = [releases]

    published = [r for r in releases if not r.get("draft")]
    if prefer_stable:
        ordered = [r for r in published if not r.get("prerelease")] + [
            r for r in published if r.get("prerelease")
        ]
    else:
        ordered = published

    for rel in ordered:
        zip_url = _pick_zip_asset(rel)
        if zip_url:
            tag = rel.get("tag_name", "unknown")
            if rel.get("prerelease"):
                tag = f"{tag} (pre-release)"
            return zip_url, tag

    raise RuntimeError(f"No .zip release asset found at {api_url}")


def find_top_level_kext(zip_path: Path, extract_dir: Path, target_name: str) -> Path:
    with zipfile.ZipFile(zip_path, "r") as zf:
        zf.extractall(extract_dir)

    matches = []
    for root, dirs, _ in os.walk(extract_dir):
        if "__MACOSX" in Path(root).parts:
            continue
        for d in list(dirs):
            if d.endswith(".kext"):
                full = Path(root) / d
                if d.lower() == target_name.lower():
                    matches.append(full)
                dirs.remove(d)

    if not matches:
        raise RuntimeError(f"{target_name} not found inside {zip_path.name}")
    matches.sort(key=lambda p: len(p.parts))
    return matches[0]


def copy_bundle(src: Path, dst: Path):
    if dst.exists():
        shutil.rmtree(dst)
    shutil.copytree(src, dst)


def build_kext_entry(kext_path: Path, bundle_path: str, comment: str = "") -> dict:
    exec_path = ""
    info_plist = kext_path / "Contents" / "Info.plist"
    if info_plist.exists():
        try:
            with open(info_plist, "rb") as f:
                info = plistlib.load(f)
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
        "Enabled": True,
        "ExecutablePath": exec_path,
        "MaxKernel": "",
        "MinKernel": "",
        "PlistPath": "Contents/Info.plist",
    }


def add_voodoo_and_horndis(
    efi_dir: Path,
    install_voodoo: bool = True,
    install_horndis: bool = True,
    voodoo_zip: Path | None = None,
    horndis_zip: Path | None = None,
):
    oc_dir = efi_dir / "OC"
    kexts_dir = oc_dir / "Kexts"
    config_path = oc_dir / "config.plist"

    if not config_path.exists():
        raise FileNotFoundError(f"config.plist not found at {config_path}")

    backup_path = oc_dir / "config.plist.pre_voodoo_horndis.bak"
    if not backup_path.exists():
        shutil.copy2(config_path, backup_path)
        print(f"[+] Backed up config.plist -> {backup_path.name}")
    else:
        print(f"[+] Preserving existing backup: {backup_path.name}")

    with open(config_path, "rb") as f:
        config = plistlib.load(f)

    kernel_add = config.setdefault("Kernel", {}).setdefault("Add", [])

    with tempfile.TemporaryDirectory(prefix="oc_addons_") as tmp:
        tmp_path = Path(tmp)

        if install_voodoo:
            if voodoo_zip:
                v_archive = voodoo_zip.resolve()
                v_tag = v_archive.name
                print(f"[+] Using local VoodooPS2 zip: {v_archive}")
            else:
                print("[+] Fetching latest acidanthera/VoodooPS2 release...")
                v_url, v_tag = get_release_zip_url(VOODOOPS2_API, prefer_stable=True)
                v_archive = download_file(v_url, tmp_path / "VoodooPS2.zip")

            v_src = find_top_level_kext(v_archive, tmp_path / "voodoo_ext", "VoodooPS2Controller.kext")
            v_dst = kexts_dir / "VoodooPS2Controller.kext"
            copy_bundle(v_src, v_dst)
            print(f"[+] Installed VoodooPS2Controller.kext ({v_tag})")

            kernel_add[:] = [
                e for e in kernel_add
                if not str(e.get("BundlePath", "")).startswith("VoodooPS2Controller.kext")
            ]

            has_other_voodoo_input = any(
                e.get("Enabled") and str(e.get("BundlePath", "")).endswith("VoodooInput.kext")
                for e in kernel_add
            )

            kernel_add.append(
                build_kext_entry(v_dst, "VoodooPS2Controller.kext", f"PS/2 Keyboard & Trackpad ({v_tag})")
            )

            plugins_dir = v_dst / "Contents" / "PlugIns"
            if plugins_dir.is_dir():
                found_plugins = {
                    p.name: p for p in plugins_dir.iterdir()
                    if p.is_dir() and p.name.endswith(".kext")
                }
                ordered_names = [n for n in VOODOO_PLUGIN_ORDER if n in found_plugins]
                ordered_names += sorted(n for n in found_plugins if n not in ordered_names)

                for name in ordered_names:
                    if name == "VoodooInput.kext" and has_other_voodoo_input:
                        print("  -> Skipping VoodooPS2Controller VoodooInput.kext (another VoodooInput is already enabled)")
                        continue
                    rel_bundle = f"VoodooPS2Controller.kext/Contents/PlugIns/{name}"
                    kernel_add.append(
                        build_kext_entry(found_plugins[name], rel_bundle, f"VoodooPS2 plugin: {name}")
                    )
                    print(f"  -> Registered plugin: {rel_bundle}")

        if install_horndis:
            if horndis_zip:
                h_archive = horndis_zip.resolve()
                h_tag = h_archive.name
                print(f"[+] Using local HoRNDIS zip: {h_archive}")
            else:
                print("[+] Fetching newest TomHeaven/HoRNDIS release (macOS 11+/Sonoma)...")
                h_url, h_tag = get_release_zip_url(HORNDIS_API, prefer_stable=False)
                h_archive = download_file(h_url, tmp_path / "HoRNDIS.zip")

            h_src = find_top_level_kext(h_archive, tmp_path / "horndis_ext", "HoRNDIS.kext")
            h_dst = kexts_dir / "HoRNDIS.kext"
            copy_bundle(h_src, h_dst)
            print(f"[+] Installed HoRNDIS.kext ({h_tag})")

            kernel_add[:] = [
                e for e in kernel_add
                if str(e.get("BundlePath", "")) != "HoRNDIS.kext"
            ]
            kernel_add.append(
                build_kext_entry(h_dst, "HoRNDIS.kext", f"Android USB Tethering ({h_tag})")
            )

    with open(config_path, "wb") as f:
        plistlib.dump(config, f, fmt=plistlib.FMT_XML, sort_keys=False)

    print(f"\n[DONE] Updated {config_path}")


def main():
    default_efi = Path.cwd() / "stoney-efi-work" / "OpCore-Simplify" / "Results" / "EFI"
    parser = argparse.ArgumentParser(
        description="Add VoodooPS2Controller.kext (+ PlugIns) and HoRNDIS.kext to an OpenCore EFI."
    )
    parser.add_argument(
        "--efi",
        type=Path,
        default=default_efi if default_efi.exists() else None,
        help="Path to EFI folder",
    )
    parser.add_argument("--skip-voodoo", action="store_true", help="Skip VoodooPS2Controller.kext")
    parser.add_argument("--skip-horndis", action="store_true", help="Skip HoRNDIS.kext")
    parser.add_argument("--voodoo-zip", type=Path, help="Optional local VoodooPS2 release .zip")
    parser.add_argument("--horndis-zip", type=Path, help="Optional local HoRNDIS release .zip")
    args = parser.parse_args()

    if not args.efi:
        sys.exit("[ERROR] Pass --efi /path/to/EFI")

    add_voodoo_and_horndis(
        efi_dir=args.efi.resolve(),
        install_voodoo=not args.skip_voodoo,
        install_horndis=not args.skip_horndis,
        voodoo_zip=args.voodoo_zip,
        horndis_zip=args.horndis_zip,
    )


if __name__ == "__main__":
    try:
        main()
    except PermissionError as e:
        sys.exit(f"[PERMISSION ERROR] {e}\nRun: sudo chown -R \"$USER:$USER\" <EFI_PATH> && chmod -R u+rwX <EFI_PATH>")
    except urllib.error.HTTPError as e:
        sys.exit(f"[HTTP ERROR] {e.code} {e.reason} on {e.url}")
    except Exception as e:
        sys.exit(f"[ERROR] {e}")
