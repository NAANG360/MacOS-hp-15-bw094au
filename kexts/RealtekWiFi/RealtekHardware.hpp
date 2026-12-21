#pragma once

#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/pci/IOPCIDevice.h>
#include "RealtekRegs.hpp"

struct RtwDmaRing {
    IOBufferMemoryDescriptor *descMem {nullptr};
    rtw::PcieBufferDesc      *descs   {nullptr};
    uint32_t                  physAddr {0};
    uint32_t                  count   {0};
    uint32_t                  head    {0};
    uint32_t                  tail    {0};
};

class RealtekHardware {
public:
    static constexpr uint32_t kTxRingEntries = 128;
    static constexpr uint32_t kRxRingEntries = 128;

    bool init(IOPCIDevice *pci);
    void release();

    uint8_t  read8(uint32_t reg) const;
    uint16_t read16(uint32_t reg) const;
    uint32_t read32(uint32_t reg) const;
    void     write8(uint32_t reg, uint8_t val);
    void     write16(uint32_t reg, uint16_t val);
    void     write32(uint32_t reg, uint32_t val);

    bool     allocateDmaRings();
    void     freeDmaRings();
    void     programDmaRingRegisters();
    void     enableInterrupts();
    void     disableInterrupts();
    uint32_t ackInterrupts();

    void     readMacAddress(uint8_t outMac[6]) const;

    const rtw::ChipSpec &chipSpec() const { return spec; }
    uint16_t vendorId() const { return pciVendor; }
    uint16_t deviceId() const { return pciDeviceId; }
    uint8_t  chipCut() const { return cutVersion; }
    uint32_t sysCfg1() const { return cachedSysCfg1; }
    bool     isMapped() const { return mmioBase != nullptr; }

private:
    IOPCIDevice *pciDev {nullptr};
    IOMemoryMap *mmioMap {nullptr};
    volatile uint8_t *mmioBase {nullptr};
    uint32_t mmioLength {0};

    uint16_t pciVendor {0};
    uint16_t pciDeviceId {0};
    uint8_t  cutVersion {0};
    uint32_t cachedSysCfg1 {0};
    rtw::ChipSpec spec { rtw::ChipId::Unknown, rtw::DriverFamily::Unknown, "Unknown", "", false };

    RtwDmaRing rxRing;
    RtwDmaRing txBeRing;
    RtwDmaRing txMgqRing;

    bool allocRing(RtwDmaRing &ring, uint32_t entries);
    void freeRing(RtwDmaRing &ring);
    void identifyChip();
};
