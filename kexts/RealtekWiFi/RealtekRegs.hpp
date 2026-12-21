#pragma once

#include <stdint.h>

namespace rtw {

constexpr uint16_t kVendorRealtek     = 0x10EC;
constexpr uint16_t kSubsysVendorHP    = 0x103C;
constexpr uint16_t kSubsysDevHP8723DE = 0x8319; // HP 15-bw094au single-antenna RTL8723DE (ant_sel=2)

enum class ChipId : uint16_t {
    Unknown   = 0x0000,
    RTL8723DE = 0xD723, // rtw88 family — HP 15-bw094au 802.11b/g/n 1x1 + BT 4.2 (0BDA:B009)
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

// System & Power Management Registers (RTL8723DE / rtw88)
constexpr uint32_t REG_SYS_ISO_CTRL   = 0x0000;
constexpr uint32_t REG_SYS_FUNC_EN    = 0x0002;
constexpr uint32_t REG_APS_FSMCO      = 0x0004;
constexpr uint32_t REG_SYS_CLKR       = 0x0008;
constexpr uint32_t REG_9346CR         = 0x000A;
constexpr uint32_t REG_AFE_MISC       = 0x0010;
constexpr uint32_t REG_LDO_EFUSE_CTRL = 0x0030;
constexpr uint32_t REG_EFUSE_CTRL     = 0x0030;
constexpr uint32_t REG_EFUSE_TEST     = 0x0034;
constexpr uint32_t REG_PWR_DATA       = 0x0038;
constexpr uint32_t REG_GPIO_MUXCFG    = 0x0040;
constexpr uint32_t REG_LED_CFG        = 0x004C;
constexpr uint32_t REG_LEDCFG2        = 0x004E;
constexpr uint32_t REG_PAD_CTRL1      = 0x0064;
constexpr uint32_t REG_WL_BT_PWR_CTRL = 0x0068;
constexpr uint32_t REG_AFE_CTRL4      = 0x0078;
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
constexpr uint32_t REG_S0S1_PATHSW    = 0x0948; // RTL8723DE S0/S1 antenna path switch

// 8051 MCU Firmware Window (4 KiB paged window at 0x1000..0x1FFF)
constexpr uint32_t REG_FW_WINDOW_BASE = 0x1000;
constexpr uint32_t kFwPageSize        = 4096;
constexpr uint32_t kFwHeaderSize      = 32;
constexpr uint32_t kFwMaxSize         = 65536;

// REG_SYS_FUNC_EN (0x0002) bits
constexpr uint16_t BIT_FEN_BBRSTB     = (1u << 0);
constexpr uint16_t BIT_FEN_BB_GLB_RST = (1u << 1);
constexpr uint16_t BIT_FEN_CPUEN      = (1u << 10);
constexpr uint16_t BIT_FEN_ELDR       = (1u << 12);
constexpr uint16_t BIT_FEN_PCIEA      = (1u << 6);

// REG_APS_FSMCO (0x0004) bits
constexpr uint32_t BIT_APFM_ONMAC     = (1u << 8);
constexpr uint32_t BIT_APFM_OFF       = (1u << 9);
constexpr uint32_t BIT_APFM_RSM       = (1u << 10);
constexpr uint32_t BIT_AFSM_HSUS      = (1u << 11);
constexpr uint32_t BIT_AFSM_PCIE      = (1u << 12);
constexpr uint32_t BIT_PDN_EN         = (1u << 15);

// REG_MCU_FWDL (0x0080) bits
constexpr uint32_t BIT_MCUFWDL_EN     = (1u << 0);
constexpr uint32_t BIT_MCUFWDL_RDY    = (1u << 1);
constexpr uint32_t BIT_FWDL_CHK_RPT   = (1u << 2);
constexpr uint32_t BIT_MACINI_RDY     = (1u << 3);
constexpr uint32_t BIT_BBINI_RDY      = (1u << 4);
constexpr uint32_t BIT_RFINI_RDY      = (1u << 5);
constexpr uint32_t BIT_WINTINI_RDY    = (1u << 6);
constexpr uint32_t BIT_RAM_DL_SEL     = (1u << 7);
constexpr uint32_t BIT_CPRST          = (1u << 23);

// REG_EFUSE_CTRL (0x0030) bits & RTL8723DE logical EFUSE map layout
constexpr uint32_t BIT_EF_FLAG        = (1u << 31);
constexpr uint32_t kEfuseLogicalSize  = 512;
constexpr uint32_t kEfusePhysicalMax  = 512;
constexpr uint32_t kEfuseXtalOffset   = 0xB9;
constexpr uint32_t kEfuseChanPlanOff  = 0xB8;
constexpr uint32_t kEfuseMacOffset    = 0xD0; // PCIe RTL8723DE factory MAC (6 bytes)

// PCIe DMA Descriptor Ring Base Address Registers
constexpr uint32_t REG_PCIE_CTRL      = 0x0300;
constexpr uint32_t REG_BCNQ_DESA      = 0x0308;
constexpr uint32_t REG_MGQ_DESA       = 0x0318;
constexpr uint32_t REG_VOQ_DESA       = 0x0320;
constexpr uint32_t REG_VIQ_DESA       = 0x0328;
constexpr uint32_t REG_BEQ_DESA       = 0x0330;
constexpr uint32_t REG_BKQ_DESA       = 0x0338;
constexpr uint32_t REG_RXQ_DESA       = 0x0340;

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

// Realtek 8051 Firmware Header (32 bytes, little-endian)
struct __attribute__((packed)) FirmwareHeader {
    uint16_t signature;   // 0x2300 / 0x2301 for RTL8723D
    uint8_t  category;
    uint8_t  function;
    uint16_t version;
    uint8_t  subversion;
    uint8_t  rsvd1;
    uint8_t  month;
    uint8_t  day;
    uint8_t  hour;
    uint8_t  minute;
    uint16_t ramCodeSize;
    uint16_t rsvd2;
    uint32_t svnIdx;
    uint32_t rsvd3;
    uint32_t rsvd4;
    uint32_t rsvd5;
};

static_assert(sizeof(FirmwareHeader) == kFwHeaderSize, "FirmwareHeader must be 32 bytes");

// Shared UserClient ABI (kext <-> rtwctl)
enum UserClientSelector : uint32_t {
    kRtwMethodGetStatus    = 0,
    kRtwMethodTriggerScan  = 1,
    kRtwMethodConnect      = 2,
    kRtwMethodDisconnect   = 3,
    kRtwMethodLoadFirmware = 4,
    kRtwMethodCount        = 5,
};

struct RtwStatusOutput {
    uint16_t vendorId;
    uint16_t deviceId;
    uint16_t subsysVendorId;
    uint16_t subsysDeviceId;
    uint8_t  chipCut;
    uint8_t  driverFamily;
    uint8_t  linkUp;
    uint8_t  powerOn;
    uint8_t  efuseValid;
    uint8_t  fwLoaded;
    uint8_t  antennaSel;    // 0=auto, 1=S1/main, 2=S0/aux (HP 103C:8319)
    uint8_t  xtalCap;
    uint16_t fwVersion;
    uint8_t  fwSubversion;
    uint8_t  channelPlan;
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
