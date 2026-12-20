#!/usr/bin/env python3
"""
Automated OpenCore EFI builder for AMD Stoney Ridge / Carrizo / Bristol Ridge APUs.
Wraps lzhoang2801/OpCore-Simplify and automatically integrates:
  - CL0utM4N/UnifiedRed (with Polaris 11 0x67EF device-id spoof)
  - CL0utM4N/FCHXHCIFix (with required AppleUSBXHCI reset-timeout kernel patch)
  - acidanthera/Lilu (verified >= 1.7.2)
  - Real physical core count enforcement for AMD_Vanilla Family 15h patches
"""

import argparse
import copy
import json
import os
import plistlib
import re
import shutil
import subprocess
import sys
import tempfile
import urllib.error
import urllib.request
import zipfile
from pathlib import Path

USER_AGENT = "StoneyRidge-OpCore-Wrapper/1.1"
OPCORE_REPO_ZIP = "https://github.com/lzhoang2801/OpCore-Simplify/archive/refs/heads/main.zip"
UNIFIEDRED_API = "https://api.github.com/repos/CL0utM4N/UnifiedRed/releases"
FCHXHCI_API = "https://api.github.com/repos/CL0utM4N/FCHXHCIFix/releases"
LILU_API = "https://api.github.com/repos/acidanthera/Lilu/releases"

STONEY_DEVICE_IDS = {"1002-98E4", "1002-9874"}
CONFLICTING_GPU_KEXTS = {"NootedRed.kext", "WhateverGreen.kext", "NootRX.kext"}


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


def _pick_zip_asset(release: dict, prefer_release: bool = True) -> str | None:
    assets = release.get("assets", [])
    zips = [a for a in assets if a.get("name", "").lower().endswith(".zip")]
    if not zips:
        return None
    if prefer_release:
        for a in zips:
            name = a["name"].lower()
            if "release" in name and "debug" not in name:
                return a["browser_download_url"]
        for a in zips:
            if "debug" not in a["name"].lower():
                return a["browser_download_url"]
    return zips[0]["browser_download_url"]


def get_release_zip_url(api_url: str, prefer_release: bool = True) -> tuple[str, str]:
    releases = http_get_json(api_url)
    if isinstance(releases, dict):
        releases = [releases]

    published = [r for r in releases if not r.get("draft")]
    ordered = [r for r in published if not r.get("prerelease")] + [
        r for r in published if r.get("prerelease")
    ]

    for rel in ordered:
        zip_url = _pick_zip_asset(rel, prefer_release=prefer_release)
        if zip_url:
            tag = rel.get("tag_name", "unknown")
            if rel.get("prerelease"):
                tag = f"{tag} (pre-release)"
            return zip_url, tag

    raise RuntimeError(f"No published release with a .zip asset found at {api_url}")


def ensure_opcore_simplify(workdir: Path) -> Path:
    opcore_dir = workdir / "OpCore-Simplify"
    script_path = opcore_dir / "OpCore-Simplify.py"
    if script_path.exists():
        print(f"[+] Found existing OpCore-Simplify at {opcore_dir}")
        return opcore_dir

    print("[+] Fetching lzhoang2801/OpCore-Simplify...")
    if shutil.which("git"):
        res = subprocess.run(
            ["git", "clone", "--depth", "1", "https://github.com/lzhoang2801/OpCore-Simplify.git", str(opcore_dir)],
            check=False,
        )
        if res.returncode == 0 and script_path.exists():
            return opcore_dir

    zip_path = workdir / "OpCore-Simplify.zip"
    download_file(OPCORE_REPO_ZIP, zip_path)
    with zipfile.ZipFile(zip_path, "r") as zf:
        zf.extractall(workdir)
    extracted = workdir / "OpCore-Simplify-main"
    if extracted.exists():
        extracted.rename(opcore_dir)
    zip_path.unlink(missing_ok=True)
    if not script_path.exists():
        raise RuntimeError("Failed to download OpCore-Simplify.")
    return opcore_dir


def parse_hardware_report(report_path: Path) -> dict:
    with open(report_path, "r", encoding="utf-8") as f:
        report = json.load(f)

    cpu = report.get("CPU", {})
    core_count = None
    for key in ("Core Count", "Cores", "Number of Cores", "Physical Cores"):
        val = cpu.get(key)
        if val is not None:
            m = re.search(r"\d+", str(val))
            if m:
                core_count = int(m.group(0))
                break

    igpu_name = None
    igpu_pci_path = None
    gpus = report.get("GPU", {})
    for name, info in gpus.items():
        if not isinstance(info, dict):
            continue
        dev_id = str(info.get("Device ID", "")).upper().replace(":", "-")
        if dev_id in STONEY_DEVICE_IDS or dev_id.startswith("1002-98"):
            igpu_name = name
            igpu_pci_path = info.get("PCI Path")
            break
    if igpu_pci_path is None and gpus:
        for name, info in gpus.items():
            if isinstance(info, dict) and str(info.get("Device ID", "")).upper().startswith("1002"):
                igpu_name = name
                igpu_pci_path = info.get("PCI Path")
                break

    raw_text = json.dumps(report).upper()
    has_fch_xhci = ("1022-7914" in raw_text) or ("1022:7914" in raw_text) or ("VEN_1022&DEV_7914" in raw_text)

    return {
        "report": report,
        "core_count": core_count or 2,
        "igpu_name": igpu_name,
        "igpu_pci_path": igpu_pci_path or "PciRoot(0x0)/Pci(0x1,0x0)",
        "has_fch_xhci": has_fch_xhci,
    }


def write_bypass_report(report_path: Path, hw_info: dict) -> Path:
    spoofed = copy.deepcopy(hw_info["report"])

    cpu = spoofed.get("CPU", {})
    if isinstance(cpu, dict):
        if "Processor Name" in cpu:
            cpu["Processor Name"] = "AMD Ryzen 3 3200U"
        if "Codename" in cpu:
            cpu["Codename"] = "Picasso"

    old_gpu_name = hw_info["igpu_name"]
    new_gpu_name = "AMD Radeon(TM) Vega 3 Graphics"
    gpus = spoofed.get("GPU", {})
    if old_gpu_name and old_gpu_name in gpus:
        gpu_entry = copy.deepcopy(gpus.pop(old_gpu_name))
        if "Device ID" in gpu_entry:
            gpu_entry["Device ID"] = "1002-15D8"
        if "Codename" in gpu_entry:
            gpu_entry["Codename"] = "Picasso"
        gpus[new_gpu_name] = gpu_entry

        monitors = spoofed.get("Monitor", {})
        if isinstance(monitors, dict):
            for mon_info in monitors.values():
                if isinstance(mon_info, dict) and mon_info.get("Connected GPU") == old_gpu_name:
                    mon_info["Connected GPU"] = new_gpu_name

    out_path = report_path.parent / "Report_OpCoreBypass.json"
    with open(out_path, "w", encoding="utf-8") as f:
        json.dump(spoofed, f, indent=4)
    return out_path


def find_latest_generated_efi(opcore_dir: Path) -> Path | None:
    candidates = [
        opcore_dir / "Results" / "EFI",
        opcore_dir / "EFI",
    ]
    for c in candidates:
        if (c / "OC" / "config.plist").exists():
            return c
    for cfg in opcore_dir.rglob("EFI/OC/config.plist"):
        return cfg.parent.parent
    return None


def extract_items_from_zip(zip_path: Path, extract_dir: Path) -> tuple[list[Path], list[Path]]:
    with zipfile.ZipFile(zip_path, "r") as zf:
        zf.extractall(extract_dir)

    kexts = []
    amls = []
    for root, dirs, files in os.walk(extract_dir):
        if "__MACOSX" in Path(root).parts:
            continue
        for d in list(dirs):
            if d.endswith(".kext"):
                kexts.append(Path(root) / d)
                dirs.remove(d)
        for f in files:
            if f.endswith(".aml") and not f.startswith("._"):
                amls.append(Path(root) / f)
    return kexts, amls


def build_kext_entry(kext_path: Path, comment: str = "") -> dict:
    bundle_name = kext_path.name
    exec_path = ""
    macos_dir = kext_path / "Contents" / "MacOS"
    if macos_dir.is_dir():
        bins = [p for p in macos_dir.iterdir() if p.is_file() and not p.name.startswith(".")]
        if bins:
            exec_path = f"Contents/MacOS/{bins[0].name}"

    return {
        "Arch": "Any",
        "BundlePath": bundle_name,
        "Comment": comment,
        "Enabled": True,
        "ExecutablePath": exec_path,
        "MaxKernel": "",
        "MinKernel": "",
        "PlistPath": "Contents/Info.plist",
    }


def parse_version_tuple(v: str) -> tuple[int, ...]:
    nums = re.findall(r"\d+", v or "")
    return tuple(int(n) for n in nums) if nums else (0,)


def get_kext_version(kext_path: Path) -> str:
    info_plist = kext_path / "Contents" / "Info.plist"
    if not info_plist.exists():
        return "0.0.0"
    try:
        with open(info_plist, "rb") as f:
            info = plistlib.load(f)
        return str(info.get("CFBundleShortVersionString") or info.get("CFBundleVersion") or "0.0.0")
    except Exception:
        return "0.0.0"


def copy_bundle(src: Path, dst: Path):
    if dst.exists():
        shutil.rmtree(dst)
    shutil.copytree(src, dst)


def ensure_acpi_add(config: dict, aml_name: str, comment: str):
    acpi_add = config.setdefault("ACPI", {}).setdefault("Add", [])
    if any(item.get("Path") == aml_name for item in acpi_add):
        return
    acpi_add.append({
        "Comment": comment,
        "Enabled": True,
        "Path": aml_name,
    })


def ensure_xosi_rename(config: dict):
    acpi_patch = config.setdefault("ACPI", {}).setdefault("Patch", [])
    for p in acpi_patch:
        if p.get("Find") == bytes.fromhex("5F4F5349") and p.get("Replace") == bytes.fromhex("584F5349"):
            p["Enabled"] = True
            return
    acpi_patch.append({
        "Base": "",
        "BaseSkip": 0,
        "Comment": "_OSI to XOSI",
        "Count": 0,
        "Enabled": True,
        "Find": bytes.fromhex("5F4F5349"),
        "Limit": 0,
        "Mask": b"",
        "OemTableId": b"",
        "Replace": bytes.fromhex("584F5349"),
        "ReplaceMask": b"",
        "Skip": 0,
        "TableLength": 0,
        "TableSignature": bytes.fromhex("44534454"),
    })


def ensure_fch_reset_timeout_patch(config: dict):
    kernel_patch = config.setdefault("Kernel", {}).setdefault("Patch", [])
    target_find = bytes.fromhex("BF64000000BE40420F00")
    target_replace = bytes.fromhex("BFE8030000BE40420F00")
    for p in kernel_patch:
        if p.get("Identifier") == "com.apple.driver.usb.AppleUSBXHCI" and p.get("Find") == target_find:
            p["Replace"] = target_replace
            p["Enabled"] = True
            return
    kernel_patch.append({
        "Arch": "x86_64",
        "Base": "__ZN12AppleUSBXHCI5resetEv",
        "Comment": "AppleUSBXHCI reset() timeout 100 -> 1000 ms (FCHXHCIFix)",
        "Count": 1,
        "Enabled": True,
        "Find": target_find,
        "Identifier": "com.apple.driver.usb.AppleUSBXHCI",
        "Limit": 2048,
        "Mask": b"",
        "MaxKernel": "",
        "MinKernel": "20.0.0",
        "Replace": target_replace,
        "ReplaceMask": b"",
        "Skip": 0,
    })


def enforce_amd_vanilla_core_count(config: dict, core_count: int):
    quirks = config.setdefault("Kernel", {}).setdefault("Quirks", {})
    quirks["ProvideCurrentCpuInfo"] = True

    patched = 0
    for p in config.get("Kernel", {}).get("Patch", []):
        comment = str(p.get("Comment", "")).lower()
        rep = p.get("Replace")
        if "cpuid_cores_per_package" in comment and isinstance(rep, (bytes, bytearray)):
            if len(rep) in (5, 6) and rep[0] in (0xB8, 0xBA):
                ba = bytearray(rep)
                ba[1] = core_count
                p["Replace"] = bytes(ba)
                patched += 1
    if patched:
        print(f"[+] Verified AMD_Vanilla physical core count = {core_count} (0x{core_count:02X}) across {patched} patches")
    else:
        print("[!] Warning: No AMD_Vanilla cpuid_cores_per_package patches found in config.plist.")


def patch_efi(
    efi_dir: Path,
    igpu_pci_path: str,
    core_count: int,
    install_fch: bool,
    add_xosi: bool,
    unifiedred_zip: Path | None = None,
    fch_zip: Path | None = None,
):
    oc_dir = efi_dir / "OC"
    kexts_dir = oc_dir / "Kexts"
    acpi_dir = oc_dir / "ACPI"
    config_path = oc_dir / "config.plist"

    if not config_path.exists():
        raise FileNotFoundError(f"config.plist not found at {config_path}")

    backup_path = oc_dir / "config.plist.pre_unifiedred.bak"
    if not backup_path.exists():
        shutil.copy2(config_path, backup_path)
        print(f"[+] Backed up original config.plist -> {backup_path.name}")
    else:
        print(f"[+] Preserving existing backup: {backup_path.name}")

    with open(config_path, "rb") as f:
        config = plistlib.load(f)

    with tempfile.TemporaryDirectory(prefix="unifiedred_") as tmp:
        tmp_path = Path(tmp)

        lilu_dst = kexts_dir / "Lilu.kext"
        lilu_ver = get_kext_version(lilu_dst)
        if not lilu_dst.exists() or parse_version_tuple(lilu_ver) < (1, 7, 2):
            print(f"[+] Lilu.kext is missing or older than 1.7.2 (found {lilu_ver}); fetching latest...")
            lilu_url, lilu_tag = get_release_zip_url(LILU_API, prefer_release=True)
            lilu_zip = download_file(lilu_url, tmp_path / "Lilu.zip")
            lilu_kexts, _ = extract_items_from_zip(lilu_zip, tmp_path / "lilu_ext")
            lilu_src = next((k for k in lilu_kexts if k.name == "Lilu.kext"), None)
            if not lilu_src:
                raise RuntimeError("Lilu.kext not found inside downloaded Lilu archive.")
            copy_bundle(lilu_src, lilu_dst)
            print(f"[+] Updated Lilu.kext to {lilu_tag}")
        else:
            print(f"[+] Existing Lilu.kext ({lilu_ver}) meets >= 1.7.2 requirement")

        if unifiedred_zip:
            ur_zip = unifiedred_zip.resolve()
            ur_tag = ur_zip.name
            print(f"[+] Using local UnifiedRed zip: {ur_zip}")
        else:
            print("[+] Fetching latest CL0utM4N/UnifiedRed release (including pre-releases)...")
            ur_url, ur_tag = get_release_zip_url(UNIFIEDRED_API, prefer_release=True)
            ur_zip = download_file(ur_url, tmp_path / "UnifiedRed.zip")

        ur_kexts, ur_amls = extract_items_from_zip(ur_zip, tmp_path / "ur_ext")
        ur_src = next((k for k in ur_kexts if k.name == "UnifiedRed.kext"), None) or (ur_kexts[0] if ur_kexts else None)
        if not ur_src:
            raise RuntimeError("UnifiedRed.kext not found inside UnifiedRed archive.")
        ur_dst = kexts_dir / ur_src.name
        copy_bundle(ur_src, ur_dst)
        print(f"[+] Installed {ur_src.name} ({ur_tag})")

        for aml in ur_amls:
            if not (acpi_dir / aml.name).exists():
                shutil.copy2(aml, acpi_dir / aml.name)
                ensure_acpi_add(config, aml.name, f"Bundled with UnifiedRed ({ur_tag})")
                print(f"[+] Added ACPI table from UnifiedRed: {aml.name}")

        fch_dst = None
        if install_fch:
            if fch_zip:
                fch_archive = fch_zip.resolve()
                fch_tag = fch_archive.name
                print(f"[+] Using local FCHXHCIFix zip: {fch_archive}")
            else:
                print("[+] Fetching latest CL0utM4N/FCHXHCIFix release (including pre-releases)...")
                fch_url, fch_tag = get_release_zip_url(FCHXHCI_API, prefer_release=True)
                fch_archive = download_file(fch_url, tmp_path / "FCHXHCIFix.zip")

            fch_kexts, fch_amls = extract_items_from_zip(fch_archive, tmp_path / "fch_ext")
            fch_src = next((k for k in fch_kexts if k.name == "FCHXHCIFix.kext"), None)
            if not fch_src:
                raise RuntimeError("FCHXHCIFix.kext not found inside FCHXHCIFix archive.")
            fch_dst = kexts_dir / "FCHXHCIFix.kext"
            copy_bundle(fch_src, fch_dst)
            print(f"[+] Installed FCHXHCIFix.kext ({fch_tag})")

            for aml in fch_amls:
                if aml.name == "SSDT-XOSI.aml" and not add_xosi:
                    continue
                if not (acpi_dir / aml.name).exists():
                    shutil.copy2(aml, acpi_dir / aml.name)
                    ensure_acpi_add(config, aml.name, f"Bundled with FCHXHCIFix ({fch_tag})")
                    print(f"[+] Added ACPI table from FCHXHCIFix: {aml.name}")
                    if aml.name == "SSDT-XOSI.aml":
                        ensure_xosi_rename(config)

            ensure_fch_reset_timeout_patch(config)
            print("[+] Added required AppleUSBXHCI 100 -> 1000 ms reset-timeout kernel patch")

        for bad_kext in CONFLICTING_GPU_KEXTS:
            bad_path = kexts_dir / bad_kext
            if bad_path.exists():
                shutil.rmtree(bad_path)
                print(f"[+] Removed conflicting kext: {bad_kext}")

        kernel_add = config.setdefault("Kernel", {}).setdefault("Add", [])
        kernel_add[:] = [
            entry for entry in kernel_add
            if entry.get("BundlePath") not in CONFLICTING_GPU_KEXTS
            and entry.get("BundlePath") not in {ur_dst.name, "UnifiedRed.kext", "FCHXHCIFix.kext"}
        ]

        lilu_idx = next((i for i, e in enumerate(kernel_add) if e.get("BundlePath") == "Lilu.kext"), None)
        if lilu_idx is None:
            kernel_add.insert(0, build_kext_entry(lilu_dst, "Lilu core patcher"))
            lilu_idx = 0

        kernel_add.insert(lilu_idx + 1, build_kext_entry(ur_dst, f"UnifiedRed ({ur_tag}) Stoney/Carrizo GPU"))
        if fch_dst is not None:
            kernel_add.append(build_kext_entry(fch_dst, "FCHXHCIFix USB 3 (1022:7914) interrupt fix"))

        dp_add = config.setdefault("DeviceProperties", {}).setdefault("Add", {})
        igpu_props = dp_add.setdefault(igpu_pci_path, {})
        igpu_props.pop("disable-gpu", None)
        igpu_props["device-id"] = bytes.fromhex("EF670000")
        print(f"[+] Injected Polaris 11 device-id (EF670000) at {igpu_pci_path}")

        enforce_amd_vanilla_core_count(config, core_count)

    with open(config_path, "wb") as f:
        plistlib.dump(config, f, fmt=plistlib.FMT_XML, sort_keys=False)

    print(f"\n[DONE] Patched EFI is ready at: {efi_dir}")


def main():
    parser = argparse.ArgumentParser(
        description="Build an OpenCore EFI via OpCore-Simplify and patch it for AMD Stoney Ridge (UnifiedRed + FCHXHCIFix)."
    )
    parser.add_argument("--report", type=Path, help="Path to Hardware-Sniffer Report.json")
    parser.add_argument("--efi", type=Path, help="Patch an existing EFI folder directly (skips running OpCore-Simplify)")
    parser.add_argument("--pci-path", type=str, help="Override iGPU PCI path (default: auto-detected or PciRoot(0x0)/Pci(0x1,0x0))")
    parser.add_argument("--cores", type=int, help="Override physical CPU core count (default: auto-detected from Report.json)")
    parser.add_argument("--no-fch", action="store_true", help="Skip downloading/installing FCHXHCIFix")
    parser.add_argument("--add-xosi", action="store_true", help="Also install SSDT-XOSI.aml + _OSI->XOSI rename from FCHXHCIFix")
    parser.add_argument("--unifiedred-zip", type=Path, help="Optional local UnifiedRed release .zip (skips GitHub download)")
    parser.add_argument("--fch-zip", type=Path, help="Optional local FCHXHCIFix release .zip (skips GitHub download)")
    parser.add_argument("--workdir", type=Path, default=Path.cwd() / "stoney-efi-work", help="Working directory for OpCore-Simplify")
    args = parser.parse_args()

    hw_info = {
        "core_count": args.cores or 2,
        "igpu_pci_path": args.pci_path or "PciRoot(0x0)/Pci(0x1,0x0)",
        "has_fch_xhci": True,
    }

    parsed = None
    if args.report:
        if not args.report.exists():
            sys.exit(f"[ERROR] Report.json not found: {args.report}")
        parsed = parse_hardware_report(args.report)
        hw_info["core_count"] = args.cores or parsed["core_count"]
        hw_info["igpu_pci_path"] = args.pci_path or parsed["igpu_pci_path"]
        hw_info["has_fch_xhci"] = parsed["has_fch_xhci"]
        print(f"[+] Detected from Report.json: Cores={hw_info['core_count']}, iGPU={hw_info['igpu_pci_path']}, FCH-xHCI(1022:7914)={hw_info['has_fch_xhci']}")

    if args.efi:
        patch_efi(
            efi_dir=args.efi.resolve(),
            igpu_pci_path=hw_info["igpu_pci_path"],
            core_count=hw_info["core_count"],
            install_fch=(not args.no_fch) and hw_info["has_fch_xhci"],
            add_xosi=args.add_xosi,
            unifiedred_zip=args.unifiedred_zip,
            fch_zip=args.fch_zip,
        )
        return

    if not args.report:
        sys.exit(
            "[ERROR] Provide --report /path/to/Report.json (generated via Hardware-Sniffer) "
            "or use --efi /path/to/EFI to patch an existing EFI."
        )

    args.workdir.mkdir(parents=True, exist_ok=True)
    opcore_dir = ensure_opcore_simplify(args.workdir)
    bypass_report = write_bypass_report(args.report.resolve(), parsed)

    print("\n" + "=" * 72)
    print("NEXT STEP: OpCore-Simplify will now launch interactively.")
    print(f"  1. Choose [1] Select Hardware Report and enter:\n       {bypass_report}")
    print("  2. When prompted for ACPI tables, pass your SysReport/ACPI folder.")
    print("  3. Pick your macOS version (Sonoma 14 / Sequoia 15 recommended).")
    print("  4. Choose [6] Build OpenCore EFI, then press [Q] to quit.")
    print("  -> As soon as OpCore-Simplify exits, this script will automatically")
    print("     download UnifiedRed + FCHXHCIFix and patch the generated EFI.")
    print("=" * 72 + "\n")
    input("Press Enter to launch OpCore-Simplify...")

    subprocess.run([sys.executable, "OpCore-Simplify.py"], cwd=opcore_dir, check=False)

    efi_dir = find_latest_generated_efi(opcore_dir)
    if not efi_dir:
        manual = input("\nCould not auto-locate the generated EFI folder. Paste path to EFI (or leave blank to abort): ").strip().strip('"').strip("'")
        if not manual:
            sys.exit("[ABORTED] No EFI folder found.")
        efi_dir = Path(manual).resolve()

    patch_efi(
        efi_dir=efi_dir,
        igpu_pci_path=hw_info["igpu_pci_path"],
        core_count=hw_info["core_count"],
        install_fch=(not args.no_fch) and hw_info["has_fch_xhci"],
        add_xosi=args.add_xosi,
        unifiedred_zip=args.unifiedred_zip,
        fch_zip=args.fch_zip,
    )


if __name__ == "__main__":
    try:
        main()
    except urllib.error.HTTPError as e:
        sys.exit(f"[HTTP ERROR] {e.code} {e.reason} on {e.url}")
    except Exception as e:
        sys.exit(f"[ERROR] {e}")
