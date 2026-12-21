#pragma once

#include <stdint.h>

namespace rtw {

constexpr uint16_t kVendorRealtek = 0x10EC;

enum class ChipId : uint16_t {
    Unknown   = 0x0000,
    RTL8723DE = 0xD723, // rtw88 family — HP 15-bw0xx 802.11b/g/n 1x1 + BT 4.2
    RTL8723BE = 0xB723, // rtlwifi family — 802.11b/g/n 1x1 + BT 4.0
    RTL8821CE = 0xC821, // rtw88 family — 802.11ac 1x1 + BT 4.2
    RTL8188EE = 0x8179, // rtlwifi family — 802.11b/g/n 1x1
};

enum class DriverFamily : uint8_t {
    Unknown = 0,
    Rtw88   = 1,
    RtlWifi = 2,
};

struct ChipSpec {
    ChipId       id;
    DriverFamily family;
    const char  *name;
    const char  *firmwareName;
    bool         supports5GHz;
};

constexpr ChipSpec kSupportedChips[] = {
    { ChipId::RTL8723DE, DriverFamily::Rtw88,   "RTL8723DE", "rtw8723d_fw.bin",  false },
    { ChipId::RTL8723BE, DriverFamily::RtlWifi, "RTL8723BE", "rtl8723befw.bin",  false },
    { ChipId::RTL8821CE, DriverFamily::Rtw88,   "RTL8821CE", "rtw8821c_fw.bin",  true  },
    { ChipId::RTL8188EE, DriverFamily::RtlWifi, "RTL8188EE", "rtl8188efw.bin",   false },
};

// Common Realtek PCIe MAC / System Registers (RTL8723DE / RTL8723BE / RTL8821CE)
constexpr uint32_t REG_SYS_ISO_CTRL   = 0x0000;
constexpr uint32_t REG_SYS_FUNC_EN    = 0x0002;
constexpr uint32_t REG_APS_FSMCO      = 0x0004;
constexpr uint32_t REG_SYS_CLKR       = 0x0008;
constexpr uint32_t REG_9346CR         = 0x000A;
constexpr uint32_t REG_EFUSE_CTRL     = 0x0030;
constexpr uint32_t REG_MCU_FWDL       = 0x0080;
constexpr uint32_t REG_HIMR0          = 0x00B0;
constexpr uint32_t REG_HISR0          = 0x00B4;
constexpr uint32_t REG_HIMR1          = 0x00B8;
constexpr uint32_t REG_HISR1          = 0x00BC;
constexpr uint32_t REG_SYS_CFG1       = 0x00F0;

// MAC Command / TX / RX Configuration
constexpr uint32_t REG_CR             = 0x0100;
constexpr uint32_t REG_TCR            = 0x0604;
constexpr uint32_t REG_RCR            = 0x0608;
constexpr uint32_t REG_MACID          = 0x0610; // 6-byte MAC address

// PCIe DMA Descriptor Ring Base Address Registers
constexpr uint32_t REG_BCNQ_DESA      = 0x0308;
constexpr uint32_t REG_MGQ_DESA       = 0x0318;
constexpr uint32_t REG_VOQ_DESA       = 0x0320;
constexpr uint32_t REG_VIQ_DESA       = 0x0328;
constexpr uint32_t REG_BEQ_DESA       = 0x0330;
constexpr uint32_t REG_BKQ_DESA       = 0x0338;
constexpr uint32_t REG_RXQ_DESA       = 0x0340;
constexpr uint32_t REG_PCIE_CTRL      = 0x0300;

// HIMR0 / HISR0 Interrupt Bits
constexpr uint32_t IMR_RX_DONE        = (1u << 0);
constexpr uint32_t IMR_RX_OVERFLOW    = (1u << 1);
constexpr uint32_t IMR_TX_BK_OK       = (1u << 4);
constexpr uint32_t IMR_TX_BE_OK       = (1u << 5);
constexpr uint32_t IMR_TX_VI_OK       = (1u << 6);
constexpr uint32_t IMR_TX_VO_OK       = (1u << 7);
constexpr uint32_t IMR_TX_MGQ_OK      = (1u << 8);
constexpr uint32_t IMR_HIGH_DOK       = (1u << 9);
constexpr uint32_t IMR_BCN_DOK        = (1u << 16);

// PCIe Buffer Descriptor (16-byte TX/RX BD entry, 32-bit DMA)
struct __attribute__((packed)) PcieBufferDesc {
    uint16_t bufSize;
    uint16_t flags;
    uint32_t dmaAddrLow;
    uint32_t dmaAddrHigh;
    uint32_t reserved;
};

static_assert(sizeof(PcieBufferDesc) == 16, "PcieBufferDesc must be 16 bytes");

// Shared UserClient ABI (kext <-> rtwctl)
enum UserClientSelector : uint32_t {
    kRtwMethodGetStatus   = 0,
    kRtwMethodTriggerScan = 1,
    kRtwMethodConnect     = 2,
    kRtwMethodDisconnect  = 3,
    kRtwMethodCount       = 4,
};

struct RtwStatusOutput {
    uint16_t vendorId;
    uint16_t deviceId;
    uint8_t  chipCut;
    uint8_t  driverFamily;
    uint8_t  linkUp;
    uint8_t  reserved;
    uint8_t  macAddress[6];
    uint8_t  pad[2];
    uint32_t sysCfg1;
    uint32_t irqCount;
    char     chipName[16];
};

struct RtwConnectInput {
    char ssid[33];
    char passphrase[65];
};

} // namespace rtw
