<div align="center">

# MacOS-hp-15-bw094au

**macOS Sonoma (14) OpenCore automation & custom IOKit/Lilu kernel extensions for the HP Laptop 15-bw094au (AMD A9-9420 Stoney Ridge)**

![macOS Sonoma](https://img.shields.io/badge/macOS-Sonoma%2014-7C3AED?style=for-the-badge&logo=apple&logoColor=white)
![OpenCore](https://img.shields.io/badge/OpenCore-1.0.x-5B21B6?style=for-the-badge)
![AMD Stoney Ridge](https://img.shields.io/badge/AMD-A9--9420%20Stoney%20Ridge-1F2937?style=for-the-badge&logo=amd&logoColor=A78BFA)
![License: MIT](https://img.shields.io/badge/License-MIT-4C1D95?style=for-the-badge)

</div>

---

## Hardware Target — HP Laptop 15-bw094au (`2EY92PA#ACJ`)

| Component | Specification | macOS Driver / Status |
|---|---|---|
| **CPU** | AMD A9-9420 (Family `15h` Model `70h`, Stoney Ridge, 2C/2T) | `AMD_Vanilla` (`ProvideCurrentCpuInfo=True`, 2-core patch) |
| **iGPU** | AMD Radeon R5 Graphics (`1002:98E4`, GCN 3 / GFX8) | `UnifiedRed` / `CarrizoRed` + Polaris 11 (`0x67EF`) spoof |
| **Wi-Fi** | Realtek PCIe 802.11b/g/n (`RTL8723DE` / `RTL8723BE` / `RTL8821CE`) | `RealtekWiFi.kext` (in-progress custom stack in `kexts/RealtekWiFi/`) |
| **USB 3.0** | AMD FCH xHCI (`1022:7914`) | `FCHXHCIFix.kext` + `AppleUSBXHCI::reset()` 1000 ms patch |
| **Audio** | Realtek ALC (PCI `0x9,0x2`) | `AppleALC.kext` (`layout-id = 21`) |
| **Ethernet** | Realtek RTL8111 | `RealtekRTL8111.kext` |
| **USB Tether** | Android RNDIS | `HoRNDIS.kext` (`TomHeaven` macOS 11+/Sonoma fork) |
| **Input** | Internal Keyboard & Touchpad | `VoodooPS2Controller.kext` / `VoodooI2C.kext` |
| **RAM / Storage** | 4 GB DDR4-2133 / 1 TB SATA HDD | `CtlnaAHCIPort.kext` |
| **Boot Args** | `-v debug=0x100 keepsyms=1 npci=0x2000` | Required on locked HP BIOS (no Above 4G toggle) |

---

## Repository Layout

```text
MacOS-hp-15-bw094au/
├── scripts/
│   ├── build_stoney_efi.py      # OpCore-Simplify bypass + UnifiedRed + FCHXHCIFix builder
│   ├── add_voodoo_horndis.py    # VoodooPS2Controller (+ PlugIns) & HoRNDIS installer
│   └── fix_trackpad.py          # Linux I2C vs PS/2 auto-detect trackpad patcher
├── kexts/
│   ├── RealtekWiFi/             # Custom Realtek PCIe Wi-Fi stack (IOEthernetController + rtwctl)
│   └── StoneyThermal/           # Custom IOKit kext reading AMD Family 15h M70h D18F3 thermal sensor
└── .github/workflows/
    └── build-kexts.yml          # Cloud macOS-14 MacKernelSDK kext + CLI build pipeline
```

---

## Quick Start (EFI Tooling)

```bash
# 1. Build base EFI with OpCore-Simplify + auto-inject UnifiedRed & FCHXHCIFix
python3 scripts/build_stoney_efi.py --report /path/to/SysReport/Report.json --add-xosi

# 2. Add internal keyboard/trackpad + Android USB tethering (Sonoma)
python3 scripts/add_voodoo_horndis.py --efi /path/to/EFI

# 3. Auto-detect I2C vs PS/2 touchpad from Linux and patch config.plist
python3 scripts/fix_trackpad.py --efi /path/to/EFI --mode auto
```

---

## Custom Kext Roadmap

### `RealtekWiFi.kext` + `rtwctl`
- [x] **Milestone 1 — PCIe Bring-Up & Control Plane:** Matches `RTL8723DE` (`10EC:D723`), `RTL8723BE` (`10EC:B723`), `RTL8821CE` (`10EC:C821`), and `RTL8188EE` (`10EC:8179`), maps BAR2 MMIO, reads `REG_SYS_CFG1` & `REG_MACID`, allocates 32-bit DMA rings (`RXQ`, `BEQ`, `MGQ`), attaches an `IOEthernetController` (`enX`), and exposes `RealtekUserClient` + `rtwctl`.
- [ ] **Milestone 2 — Power-On, EFUSE & Firmware Download:** Port Realtek `rtw88` / `rtlwifi` power-on sequences (`pwrseq`), EFUSE logical map parser (real factory MAC + TX power calibration), and 8051 MCU firmware upload (`REG_MCU_FWDL`).
- [ ] **Milestone 3 — PHY/RF & 802.11 State Machine:** Port baseband/RF init tables, channel tuning, beacon/probe scanning, open + WPA2-PSK 4-way handshake, and 802.11 <-> Ethernet II frame translation in `outputPacket` / RX IRQ.

### `StoneyThermal.kext`
- [x] **Scaffold:** Native `IOService` matching AMD Family `15h` Model `70h` Northbridge Function 3 (`1022:15B3`, `D18F3`), polling `REG_REPORTED_TEMPERATURE` (`0xA4`) and publishing die temperature to IORegistry.
- [ ] **VirtualSMC Integration:** Register `TC0D` / `TC0P` SMC keys so Stats / HWMonitor read live CPU thermals.

### Platform & GPU
- [ ] **HP WMI / Hotkey Driver** — Map HP 15-bw ACPI hotkey events cleanly in macOS.
- [ ] **UnifiedRed / Stoney Ridge Sonoma Fixes** — Investigate S3 sleep/wake GPU re-init, HDMI audio, and UVD/VCE acceleration on macOS 14.

---

## Credits & Upstream Projects

* [CL0utM4N/UnifiedRed](https://github.com/CL0utM4N/UnifiedRed) & [CL0utM4N/FCHXHCIFix](https://github.com/CL0utM4N/FCHXHCIFix)
* [Acidanthera](https://github.com/acidanthera) (`OpenCorePkg`, `Lilu`, `MacKernelSDK`, `VirtualSMC`, `VoodooPS2`)
* [lzhoang2801/OpCore-Simplify](https://github.com/lzhoang2801/OpCore-Simplify) & [TomHeaven/HoRNDIS](https://github.com/TomHeaven/HoRNDIS)
