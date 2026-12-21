#include "RealtekHardware.hpp"
#include <IOKit/IOLib.h>
#include <libkern/OSByteOrder.h>

bool RealtekHardware::init(IOPCIDevice *pci) {
    if (!pci) {
        return false;
    }
    pciDev = pci;

    pciDev->setMemoryEnable(true);
    pciDev->setBusMasterEnable(true);
    pciDev->setIOEnable(true);

    pciVendor   = pciDev->configRead16(kIOPCIConfigVendorID);
    pciDeviceId = pciDev->configRead16(kIOPCIConfigDeviceID);

    // Realtek PCIe Wi-Fi NICs expose MMIO registers on BAR2 (0x18); fall back to BAR0 if needed.
    mmioMap = pciDev->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress2);
    if (!mmioMap) {
        mmioMap = pciDev->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0);
    }
    if (!mmioMap) {
        IOLog("RealtekWiFi: failed to map PCIe MMIO BAR\n");
        return false;
    }

    mmioBase   = reinterpret_cast<volatile uint8_t *>(mmioMap->getVirtualAddress());
    mmioLength = static_cast<uint32_t>(mmioMap->getLength());

    identifyChip();
    disableInterrupts();

    IOLog("RealtekWiFi: mapped %s (%04X:%04X) cut=0x%X sysCfg1=0x%08X MMIO=%u bytes\n",
          spec.name, pciVendor, pciDeviceId, cutVersion, cachedSysCfg1, mmioLength);
    return true;
}

void RealtekHardware::release() {
    if (mmioBase) {
        disableInterrupts();
    }
    freeDmaRings();
    OSSafeReleaseNULL(mmioMap);
    mmioBase   = nullptr;
    mmioLength = 0;
    pciDev     = nullptr;
}

void RealtekHardware::identifyChip() {
    for (const auto &entry : rtw::kSupportedChips) {
        if (static_cast<uint16_t>(entry.id) == pciDeviceId) {
            spec = entry;
            break;
        }
    }
    cachedSysCfg1 = read32(rtw::REG_SYS_CFG1);
    cutVersion    = static_cast<uint8_t>((cachedSysCfg1 >> 12) & 0x0F);
}

uint8_t RealtekHardware::read8(uint32_t reg) const {
    if (!mmioBase || reg + 1 > mmioLength) {
        return 0;
    }
    return mmioBase[reg];
}

uint16_t RealtekHardware::read16(uint32_t reg) const {
    if (!mmioBase || reg + 2 > mmioLength) {
        return 0;
    }
    return OSReadLittleInt16(mmioBase, reg);
}

uint32_t RealtekHardware::read32(uint32_t reg) const {
    if (!mmioBase || reg + 4 > mmioLength) {
        return 0;
    }
    return OSReadLittleInt32(mmioBase, reg);
}

void RealtekHardware::write8(uint32_t reg, uint8_t val) {
    if (!mmioBase || reg + 1 > mmioLength) {
        return;
    }
    mmioBase[reg] = val;
}

void RealtekHardware::write16(uint32_t reg, uint16_t val) {
    if (!mmioBase || reg + 2 > mmioLength) {
        return;
    }
    OSWriteLittleInt16(mmioBase, reg, val);
}

void RealtekHardware::write32(uint32_t reg, uint32_t val) {
    if (!mmioBase || reg + 4 > mmioLength) {
        return;
    }
    OSWriteLittleInt32(mmioBase, reg, val);
}

bool RealtekHardware::allocRing(RtwDmaRing &ring, uint32_t entries) {
    const mach_vm_size_t bytes = static_cast<mach_vm_size_t>(entries) * sizeof(rtw::PcieBufferDesc);
    // Realtek PCIe Wi-Fi descriptor rings require 32-bit physically contiguous DMA memory aligned to 4 KiB.
    ring.descMem = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task,
        kIODirectionInOut | kIOMemoryPhysicallyContiguous,
        bytes,
        0x00000000FFFFF000ULL
    );
    if (!ring.descMem) {
        return false;
    }
    if (ring.descMem->prepare() != kIOReturnSuccess) {
        OSSafeReleaseNULL(ring.descMem);
        return false;
    }

    ring.descs = reinterpret_cast<rtw::PcieBufferDesc *>(ring.descMem->getBytesNoCopy());
    bzero(ring.descs, bytes);

    IOByteCount segLen = 0;
    const addr64_t phys = ring.descMem->getPhysicalSegment(0, &segLen);
    if (phys == 0 || phys > 0xFFFFFFFFULL || segLen < bytes) {
        ring.descMem->complete();
        OSSafeReleaseNULL(ring.descMem);
        ring.descs = nullptr;
        return false;
    }

    ring.physAddr = static_cast<uint32_t>(phys);
    ring.count    = entries;
    ring.head     = 0;
    ring.tail     = 0;
    return true;
}

void RealtekHardware::freeRing(RtwDmaRing &ring) {
    if (ring.descMem) {
        ring.descMem->complete();
        OSSafeReleaseNULL(ring.descMem);
    }
    ring.descs    = nullptr;
    ring.physAddr = 0;
    ring.count    = 0;
    ring.head     = 0;
    ring.tail     = 0;
}

bool RealtekHardware::allocateDmaRings() {
    if (!allocRing(rxRing, kRxRingEntries) ||
        !allocRing(txBeRing, kTxRingEntries) ||
        !allocRing(txMgqRing, kTxRingEntries)) {
        freeDmaRings();
        return false;
    }
    IOLog("RealtekWiFi: DMA rings allocated (RX=0x%08X BE=0x%08X MGQ=0x%08X)\n",
          rxRing.physAddr, txBeRing.physAddr, txMgqRing.physAddr);
    return true;
}

void RealtekHardware::freeDmaRings() {
    freeRing(rxRing);
    freeRing(txBeRing);
    freeRing(txMgqRing);
}

void RealtekHardware::programDmaRingRegisters() {
    if (rxRing.physAddr) {
        write32(rtw::REG_RXQ_DESA, rxRing.physAddr);
    }
    if (txBeRing.physAddr) {
        write32(rtw::REG_BEQ_DESA, txBeRing.physAddr);
    }
    if (txMgqRing.physAddr) {
        write32(rtw::REG_MGQ_DESA, txMgqRing.physAddr);
    }
}

void RealtekHardware::enableInterrupts() {
    const uint32_t mask = rtw::IMR_RX_DONE | rtw::IMR_RX_OVERFLOW |
                          rtw::IMR_TX_BE_OK | rtw::IMR_TX_MGQ_OK;
    write32(rtw::REG_HIMR0, mask);
    write32(rtw::REG_HIMR1, 0);
}

void RealtekHardware::disableInterrupts() {
    write32(rtw::REG_HIMR0, 0);
    write32(rtw::REG_HIMR1, 0);
}

uint32_t RealtekHardware::ackInterrupts() {
    const uint32_t status = read32(rtw::REG_HISR0);
    if (status) {
        write32(rtw::REG_HISR0, status);
    }
    return status;
}

void RealtekHardware::readMacAddress(uint8_t outMac[6]) const {
    bool allZero = true;
    bool allFF   = true;
    for (uint32_t i = 0; i < 6; ++i) {
        outMac[i] = read8(rtw::REG_MACID + i);
        if (outMac[i] != 0x00) allZero = false;
        if (outMac[i] != 0xFF) allFF   = false;
    }

    // Fallback locally-administered MAC if EFUSE/MACID hasn't been initialized by firmware yet.
    if (allZero || allFF) {
        outMac[0] = 0x02;
        outMac[1] = 0x10;
        outMac[2] = 0xEC;
        outMac[3] = static_cast<uint8_t>((pciDeviceId >> 8) & 0xFF);
        outMac[4] = static_cast<uint8_t>(pciDeviceId & 0xFF);
        outMac[5] = static_cast<uint8_t>(cutVersion | 0x01);
    }
}
