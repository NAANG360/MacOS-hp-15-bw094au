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

enum class ConnState : uint8_t {
    Idle            = 0,
    Scanning        = 1,
    Authenticating  = 2,
    Associating     = 3,
    FourWayHandshake = 4,
    Connected       = 5,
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
constexpr uint32_t REG_EFUSE_CTRL     = 0x0030;
constexpr uint32_t REG_EFUSE_TEST     = 0x0034;
constexpr uint32_t REG_PWR_DATA       = 0x0038;
constexpr uint32_t REG_GPIO_MUXCFG    = 0x0040;
constexpr uint32_t REG_LED_CFG        = 0x004C;
constexpr uint32_t REG_PAD_CTRL1      = 0x0064;
constexpr uint32_t REG_WL_BT_PWR_CTRL = 0x0068;
constexpr uint32_t REG_MCU_FWDL       = 0x0080;
constexpr uint32_t REG_HIMR0          = 0x00B0;
constexpr uint32_t REG_HISR0          = 0x00B4;
constexpr uint32_t REG_HIMR1          = 0x00B8;
constexpr uint32_t REG_HISR1          = 0x00BC;
constexpr uint32_t REG_SYS_CFG1       = 0x00F0;

// MAC Command / Network Type / TX / RX Configuration
constexpr uint32_t REG_CR             = 0x0100;
constexpr uint32_t REG_MSR            = 0x0102;
constexpr uint32_t REG_TXDMA_PQ_MAP   = 0x010C;
constexpr uint32_t REG_RXDMA_AGG_TH   = 0x0280;
constexpr uint32_t REG_TCR            = 0x0604;
constexpr uint32_t REG_RCR            = 0x0608;
constexpr uint32_t REG_MACID          = 0x0610; // 6-byte STA MAC address
constexpr uint32_t REG_BSSID          = 0x0618; // 6-byte BSSID
constexpr uint32_t REG_RXFLTMAP0      = 0x06A0; // Management frame filter
constexpr uint32_t REG_RXFLTMAP1      = 0x06A2; // Control frame filter
constexpr uint32_t REG_RXFLTMAP2      = 0x06A4; // Data frame filter
constexpr uint32_t REG_SECCFG         = 0x0680; // Hardware security config (0 = software crypto)

// RTL8723DE Baseband & 3-Wire RF Registers (rtw88)
constexpr uint32_t REG_FPGA0_RFMOD    = 0x0800;
constexpr uint32_t REG_FPGA0_TXINFO   = 0x0804;
constexpr uint32_t REG_FPGA0_XA_HSSI1 = 0x0820;
constexpr uint32_t REG_FPGA0_XA_HSSI2 = 0x0824;
constexpr uint32_t REG_FPGA0_XA_LSSI  = 0x0840; // 3-wire RF Path A write
constexpr uint32_t REG_FPGA0_XA_READ  = 0x08A0; // 3-wire RF Path A readback
constexpr uint32_t REG_S0S1_PATHSW    = 0x0948; // RTL8723DE S0/S1 antenna path switch
constexpr uint32_t REG_OFDM0_TRX_EN   = 0x0C04;
constexpr uint32_t REG_OFDM0_TRMUX    = 0x0C08;

constexpr uint32_t BIT_CCKEN          = (1u << 24);
constexpr uint32_t BIT_OFDMEN         = (1u << 25);

// RF Register Offsets
constexpr uint8_t  RF_AC              = 0x00;
constexpr uint8_t  RF_CHNLBW          = 0x18;

// RCR Bits (REG_RCR 0x0608)
constexpr uint32_t RCR_AAP            = (1u << 0);
constexpr uint32_t RCR_APM            = (1u << 1);
constexpr uint32_t RCR_AM             = (1u << 2);
constexpr uint32_t RCR_AB             = (1u << 3);
constexpr uint32_t RCR_ACF            = (1u << 11);
constexpr uint32_t RCR_ADF            = (1u << 12);
constexpr uint32_t RCR_AMF            = (1u << 13);
constexpr uint32_t RCR_HTC_LOC_CTRL   = (1u << 14);
constexpr uint32_t RCR_APP_PHYST      = (1u << 28);
constexpr uint32_t RCR_APP_ICV        = (1u << 29);
constexpr uint32_t RCR_APP_MIC        = (1u << 30);
constexpr uint32_t RCR_APP_FCS        = (1u << 31);

// 8051 MCU Firmware Window (4 KiB paged window at 0x1000..0x1FFF)
constexpr uint32_t REG_FW_WINDOW_BASE = 0x1000;
constexpr uint32_t kFwPageSize        = 4096;
constexpr uint32_t kFwHeaderSize      = 32;
constexpr uint32_t kFwMaxSize         = 65536;

// REG_SYS_FUNC_EN (0x0002) bits
constexpr uint16_t BIT_FEN_BBRSTB     = (1u << 0);
constexpr uint16_t BIT_FEN_BB_GLB_RST = (1u << 1);
constexpr uint16_t BIT_FEN_PCIEA      = (1u << 6);
constexpr uint16_t BIT_FEN_CPUEN      = (1u << 10);
constexpr uint16_t BIT_FEN_ELDR       = (1u << 12);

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
constexpr uint32_t BIT_WINTINI_RDY    = (1u << 6);

// REG_EFUSE_CTRL (0x0030) bits & RTL8723DE logical EFUSE map layout
constexpr uint32_t BIT_EF_FLAG        = (1u << 31);
constexpr uint32_t kEfuseLogicalSize  = 512;
constexpr uint32_t kEfusePhysicalMax  = 512;
constexpr uint32_t kEfuseChanPlanOff  = 0xB8;
constexpr uint32_t kEfuseXtalOffset   = 0xB9;
constexpr uint32_t kEfuseMacOffset    = 0xD0; // PCIe RTL8723DE factory MAC (6 bytes)

// PCIe DMA Descriptor Ring Base Address & Index Registers
constexpr uint32_t REG_PCIE_CTRL      = 0x0300;
constexpr uint32_t REG_BCNQ_DESA      = 0x0308;
constexpr uint32_t REG_MGQ_DESA       = 0x0318;
constexpr uint32_t REG_VOQ_DESA       = 0x0320;
constexpr uint32_t REG_VIQ_DESA       = 0x0328;
constexpr uint32_t REG_BEQ_DESA       = 0x0330;
constexpr uint32_t REG_BKQ_DESA       = 0x0338;
constexpr uint32_t REG_RXQ_DESA       = 0x0340;
constexpr uint32_t REG_MGQ_TXBD_NUM   = 0x0388;
constexpr uint32_t REG_BEQ_TXBD_NUM   = 0x0394;
constexpr uint32_t REG_RXQ_RXBD_NUM   = 0x03B4;
constexpr uint32_t REG_MGQ_TXBD_IDX   = 0x0398;
constexpr uint32_t REG_BEQ_TXBD_IDX   = 0x03A4;
constexpr uint32_t REG_RXQ_RXBD_IDX   = 0x03B6;

// HIMR0 / HISR0 Interrupt Bits
constexpr uint32_t IMR_RX_DONE        = (1u << 0);
constexpr uint32_t IMR_RX_OVERFLOW    = (1u << 1);
constexpr uint32_t IMR_TX_BK_OK       = (1u << 4);
constexpr uint32_t IMR_TX_BE_OK       = (1u << 5);
constexpr uint32_t IMR_TX_VI_OK       = (1u << 6);
constexpr uint32_t IMR_TX_VO_OK       = (1u << 7);
constexpr uint32_t IMR_TX_MGQ_OK      = (1u << 8);

// TX Queue Select (QSEL) in Realtek TX Descriptor Word 1
constexpr uint8_t  kQselBe            = 0x00;
constexpr uint8_t  kQselMgmt          = 0x12;

// Realtek 40-byte TX Descriptor & 24-byte RX Descriptor sizes
constexpr uint32_t kTxDescSize        = 40;
constexpr uint32_t kRxDescSize        = 24;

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
    kRtwMethodGetStatus      = 0,
    kRtwMethodTriggerScan    = 1,
    kRtwMethodConnect        = 2,
    kRtwMethodDisconnect     = 3,
    kRtwMethodLoadFirmware   = 4,
    kRtwMethodGetScanResults = 5,
    kRtwMethodCount          = 6,
};

constexpr uint32_t kMaxScanResults = 24;

struct RtwScanEntry {
    uint8_t  bssid[6];
    uint8_t  channel;
    int8_t   rssi;
    uint8_t  security; // 0=Open, 1=WEP, 2=WPA/WPA2-PSK
    uint8_t  ssidLen;
    char     ssid[33];
    uint8_t  pad[1];
};

struct RtwScanListOutput {
    uint32_t     count;
    RtwScanEntry entries[kMaxScanResults];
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
    uint8_t  currentChannel;
    uint8_t  connState;
    uint8_t  rfReady;
    uint8_t  pad0;
    uint8_t  macAddress[6];
    uint8_t  bssid[6];
    uint32_t sysCfg1;
    uint32_t irqCount;
    uint32_t rxPackets;
    uint32_t txPackets;
    char     chipName[16];
    char     ssid[33];
    uint8_t  pad1[3];
};

struct RtwConnectInput {
    char ssid[33];
    char passphrase[65];
};

} // namespace rtw
