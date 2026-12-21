#pragma once

#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/pci/IOPCIDevice.h>
#include "RealtekRegs.hpp"

struct RtwDmaSlot {
    IOBufferMemoryDescriptor *mem {nullptr};
    uint8_t                  *vaddr {nullptr};
    uint32_t                  paddr {0};
    uint32_t                  size {0};
};

struct RtwDmaRing {
    IOBufferMemoryDescriptor *descMem {nullptr};
    rtw::PcieBufferDesc      *descs   {nullptr};
    RtwDmaSlot               *slots   {nullptr};
    uint32_t                  physAddr {0};
    uint32_t                  count   {0};
    uint32_t                  hostIdx {0};
    uint32_t                  hwIdx   {0};
};

class RealtekHardware {
public:
    static constexpr uint32_t kRxRingEntries  = 64;
    static constexpr uint32_t kTxBeEntries    = 32;
    static constexpr uint32_t kTxMgqEntries   = 16;
    static constexpr uint32_t kRxBufSize      = 2400;
    static constexpr uint32_t kTxBufSize      = 2048;

    bool init(IOPCIDevice *pci);
    void release();

    uint8_t  read8(uint32_t reg) const;
    uint16_t read16(uint32_t reg) const;
    uint32_t read32(uint32_t reg) const;
    void     write8(uint32_t reg, uint8_t val);
    void     write16(uint32_t reg, uint16_t val);
    void     write32(uint32_t reg, uint32_t val);

    // Milestone 2: RTL8723DE power sequence, EFUSE, antenna select, and 8051 MCU firmware
    bool     powerOn();
    void     powerOff();
    bool     readEfuseLogicalMap();
    void     applyAntennaSelection();
    bool     loadFirmware(const uint8_t *fwData, uint32_t fwLen);

    // Milestone 3: BB/RF init, 3-wire RF access, channel tuning, RX/TX DMA rings
    bool     initBasebandAndRf();
    void     writeRfReg(uint8_t rfReg, uint32_t val20);
    uint32_t readRfReg(uint8_t rfReg) const;
    void     setChannel(uint8_t channel);
    void     setBssid(const uint8_t bssid[6], bool linked);

    bool     allocateDmaRings();
    void     freeDmaRings();
    void     programDmaRingRegisters();
    void     enableInterrupts();
    void     disableInterrupts();
    uint32_t ackInterrupts();

    bool     submitTxFrame(bool isMgmt, const uint8_t *frame80211, uint32_t frameLen, uint8_t rateIdx = 0);
    bool     pollRxFrame(uint8_t *outBuf, uint32_t maxLen, uint32_t &outLen, int8_t &outRssi);

    void     readMacAddress(uint8_t outMac[6]) const;
    void     programMacAddress(const uint8_t mac[6]);

    const rtw::ChipSpec &chipSpec() const { return spec; }
    uint16_t vendorId() const { return pciVendor; }
    uint16_t deviceId() const { return pciDeviceId; }
    uint16_t subsysVendorId() const { return pciSubsysVendor; }
    uint16_t subsysDeviceId() const { return pciSubsysDevice; }
    uint8_t  chipCut() const { return cutVersion; }
    uint32_t sysCfg1() const { return cachedSysCfg1; }
    bool     isMapped() const { return mmioBase != nullptr; }
    bool     isPowerOn() const { return poweredOn; }
    bool     isEfuseValid() const { return efuseValid; }
    bool     isFirmwareLoaded() const { return fwLoaded; }
    bool     isRfReady() const { return rfReady; }
    uint16_t firmwareVersion() const { return fwVersion; }
    uint8_t  firmwareSubversion() const { return fwSubversion; }
    uint8_t  antennaSel() const { return selectedAntenna; }
    uint8_t  xtalCap() const { return efuseXtalCap; }
    uint8_t  channelPlan() const { return efuseChannelPlan; }
    uint8_t  currentChannel() const { return curChannel; }

private:
    IOPCIDevice *pciDev {nullptr};
    IOMemoryMap *mmioMap {nullptr};
    volatile uint8_t *mmioBase {nullptr};
    uint32_t mmioLength {0};

    uint16_t pciVendor {0};
    uint16_t pciDeviceId {0};
    uint16_t pciSubsysVendor {0};
    uint16_t pciSubsysDevice {0};
    uint8_t  cutVersion {0};
    uint32_t cachedSysCfg1 {0};
    rtw::ChipSpec spec { rtw::ChipId::Unknown, rtw::DriverFamily::Unknown, "Unknown", "", false };

    bool     poweredOn {false};
    bool     efuseValid {false};
    bool     fwLoaded {false};
    bool     rfReady {false};
    uint16_t fwVersion {0};
    uint8_t  fwSubversion {0};
    uint8_t  selectedAntenna {0};
    uint8_t  efuseXtalCap {0x20};
    uint8_t  efuseChannelPlan {0x7F};
    uint8_t  curChannel {1};
    uint16_t txSeqNum {0};
    uint8_t  efuseMac[6] {};
    uint8_t  efuseLogicalMap[rtw::kEfuseLogicalSize] {};

    RtwDmaRing rxRing;
    RtwDmaRing txBeRing;
    RtwDmaRing txMgqRing;

    bool allocRing(RtwDmaRing &ring, uint32_t entries, uint32_t bufSize, bool isRx);
    void freeRing(RtwDmaRing &ring);
    void identifyChip();
    bool readEfuseByte(uint16_t physAddr, uint8_t &outByte);
    bool writeFirmwarePage(uint32_t pageIdx, const uint8_t *buf, uint32_t len);
};
