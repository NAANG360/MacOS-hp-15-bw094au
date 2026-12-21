#!/usr/bin/env python3
"""
Generate optional C header byte arrays from Realtek firmware .bin files so
RealtekWiFi.kext can auto-load firmware at boot without userspace tools.

Usage:
  python3 scripts/embed_firmware.py \
    --wifi /lib/firmware/rtw88/rtw8723d_fw.bin \
    --bt-fw /lib/firmware/rtl_bt/rtl8723d_fw.bin \
    --bt-cfg /lib/firmware/rtl_bt/rtl8723d_config.bin
"""

import argparse
from pathlib import Path


def write_array_header(src: Path, dst: Path, symbol: str) -> None:
    data = src.read_bytes()
    lines = [
        "#pragma once",
        "#include <stdint.h>",
        f"static const uint8_t {symbol}[] = {{",
    ]
    for i in range(0, len(data), 16):
        chunk = ", ".join(f"0x{b:02X}" for b in data[i : i + 16])
        lines.append(f"    {chunk},")
    lines.append("};")
    lines.append(f"static const uint32_t {symbol}_len = {len(data)}u;")
    dst.parent.mkdir(parents=True, exist_ok=True)
    dst.write_text("\n".join(lines) + "\n", encoding="utf-8")
    print(f"[+] Wrote {dst} ({len(data)} bytes)")


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--wifi", type=Path, help="Path to rtw8723d_fw.bin")
    ap.add_argument("--bt-fw", type=Path, help="Path to rtl8723d_fw.bin")
    ap.add_argument("--bt-cfg", type=Path, help="Path to rtl8723d_config.bin")
    args = ap.parse_args()

    repo = Path(__file__).resolve().parent.parent
    if args.wifi and args.wifi.is_file():
        write_array_header(
            args.wifi,
            repo / "kexts" / "RealtekWiFi" / "rtw8723d_fw_embedded.h",
            "kEmbeddedRtw8723dFw",
        )
    if args.bt_fw and args.bt_fw.is_file():
        write_array_header(
            args.bt_fw,
            repo / "kexts" / "RealtekBTFirmware" / "rtl8723d_fw_embedded.h",
            "kEmbeddedRtl8723dBtFw",
        )
    if args.bt_cfg and args.bt_cfg.is_file():
        write_array_header(
            args.bt_cfg,
            repo / "kexts" / "RealtekBTFirmware" / "rtl8723d_config_embedded.h",
            "kEmbeddedRtl8723dBtCfg",
        )


if __name__ == "__main__":
    main()
