<div align="center">

# MacOS-hp-15-bw094au

**macOS Sonoma (14) OpenCore automation & custom IOKit/Lilu kernel extensions for the HP Laptop 15-bw094au (AMD A9-9420 Stoney Ridge)**

![macOS Sonoma](https://img.shields.io/badge/macOS-Sonoma%2014-7C3AED?style=for-the-badge&logo=apple&logoColor=white)
![OpenCore](https://img.shields.io/badge/OpenCore-1.0.x-5B21B6?style=for-the-badge)
![AMD Stoney Ridge](https://img.shields.io/badge/AMD-A9--9420%20Stoney%20Ridge-1F2937?style=for-the-badge&logo=amd&logoColor=A78BFA)
![License: MIT](https://img.shields.io/badge/License-MIT-4C1D95?style=for-the-badge)

</div>

---

## Verified Hardware — HP Laptop 15-bw094au (`2EY92PA#ACJ`, BIOS `F.21`)

| Component | Verified Hardware & IDs | macOS Driver / Status |
|---|---|---|
| **CPU** | AMD A9-9420 (Family `15h` Model `70h`, Stoney Ridge, 2C/2T) | `AMD_Vanilla` (`ProvideCurrentCpuInfo=True`, 2-core patch) |
| **iGPU** | AMD Radeon R5 (`1002:98E4`, subsys `103C:8330`, `Pci(0x1,0x0)`) | `UnifiedRed` + Polaris 11 (`0x67EF`) spoof |
| **Wi-Fi** | Realtek `RTL8723DE` (`10EC:D723`, HP subsys `103C:8319`, `ant_sel=2`) | `RealtekWiFi.kext` + `rtwctl` (Milestone 2 complete) |
| **Bluetooth** | Realtek `RTL8723DE` USB BT (`0BDA:B009`) | Combo USB HCI (firmware upload planned alongside Wi-Fi) |
| **Thermal NB** | AMD Stoney Misc Config (`1022:15B3`, `Pci(0x18,0x3)`) | `StoneyThermal.kext` |
| **USB 3.0 / 2.0** | AMD FCH xHCI (`1022:7914`) + EHCI (`1022:7908`) | `FCHXHCIFix.kext` + `AppleUSBXHCI::reset()` 1000 ms patch |
| **Audio** | Realtek `ALC3227` (`10EC:0282`, `1022:157A`, `Pci(0x9,0x2)`) + HDMI (`1002:AA01`) | `AppleALC.kext` (`layout-id = 21`) |
| **Ethernet** | Realtek `RTL8111/8168` (`10EC:8168`, `Pci(0x2,0x2)/Pci(0x0,0x0)`) | `RealtekRTL8111.kext` |
| **Input** | SynPS/2 Synaptics TouchPad (`0002:0007`) + PS/2 Keyboard | `VoodooPS2Controller.kext` |
| **ACPI / WMI** | HP WMI (`PNP0C14` `\_SB.WMID`), Wireless Hotkey (`HPQ6001` `\_SB.WLBU`) | Custom HP WMI kext planned |
| **Storage** | AMD FCH SATA AHCI (`1022:7904`) — 1 TB WDC WD10JPVX | `CtlnaAHCIPort.kext` |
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
│   ├── RealtekWiFi/             # Custom Realtek RTL8723DE PCIe Wi-Fi stack + rtwctl CLI
│   └── StoneyThermal/           # Custom IOKit kext reading AMD Family 15h M70h D18F3 thermal sensor
└── .github/workflows/
    └── build-kexts.yml          # Cloud macos-latest MacKernelSDK kext + CLI build pipeline
```

---

## Custom Kext Roadmap

### `RealtekWiFi.kext` + `rtwctl`
- [x] **Milestone 1 — PCIe Bring-Up & Control Plane:** Matches `RTL8723DE` (`10EC:D723`), maps BAR2 MMIO, reads `REG_SYS_CFG1`, allocates 32-bit DMA rings (`RXQ`, `BEQ`, `MGQ`), attaches `IOEthernetController` (`enX`), and exposes `RealtekUserClient` + `rtwctl`.
- [x] **Milestone 2 — Power-On, EFUSE, Antenna Quirk & 8051 Firmware Loader:** Implements RTL8723DE power-on/off FSM (`REG_APS_FSMCO`), logical EFUSE OTP map parser (extracts real factory MAC at `0xD0`, `xtal_k`, and channel plan), auto-applies HP `103C:8319` single-antenna quirk (`ant_sel=2` via `REG_S0S1_PATHSW`), and adds `rtwctl load-fw rtw8723d_fw.bin` to upload & boot 8051 MCU firmware (`REG_MCU_FWDL`).
- [ ] **Milestone 3 — PHY/RF & 802.11 State Machine:** Port RTL8723DE BB/RF init tables, channel tuning, beacon/probe scanning, open + WPA2-PSK 4-way handshake, and 802.11 <-> Ethernet II frame translation in `outputPacket` / RX IRQ.

### `StoneyThermal.kext`
- [x] **Scaffold:** Native `IOService` matching `1022:15B3` (`Pci(0x18,0x3)`), polling `REG_REPORTED_TEMPERATURE` (`0xA4`) and publishing die temperature to IORegistry.
- [ ] **VirtualSMC Integration:** Register `TC0D` / `TC0P` SMC keys so Stats / HWMonitor read live CPU thermals.

### Platform & GPU
- [ ] **HP WMI / Hotkey Driver** — Match `HPQ6001` (`\_SB.WLBU`) and `PNP0C14` (`\_SB.WMID`).
- [ ] **UnifiedRed / Stoney Ridge Sonoma Fixes** — Investigate S3 sleep/wake GPU re-init, HDMI audio (`1002:AA01`), and UVD/VCE acceleration on macOS 14.
