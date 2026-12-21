#include "RealtekHardware.hpp"
#include <IOKit/IOLib.h>
#include <libkern/OSByteOrder.h>

static bool isValidUnicastMac(const uint8_t mac[6]) {
    bool allZero = true;
    bool allFF   = true;
    for (uint32_t i = 0; i < 6; ++i) {
        if (mac[i] != 0x00) allZero = false;
        if (mac[i] != 0xFF) allFF   = false;
    }
    if (allZero || allFF) {
        return false;
    }
    return (mac[0] & 0x01) == 0;
}

bool RealtekHardware::init(IOPCIDevice *pci) {
    if (!pci) {
        return false;
    }
    pciDev = pci;

    pciDev->setMemoryEnable(true);
    pciDev->setBusMasterEnable(true);
    pciDev->setIOEnable(true);

    pciVendor       = pciDev->configRead16(kIOPCIConfigVendorID);
    pciDeviceId     = pciDev->configRead16(kIOPCIConfigDeviceID);
    pciSubsysVendor = pciDev->configRead16(kIOPCIConfigSubSystemVendorID);
    pciSubsysDevice = pciDev->configRead16(kIOPCIConfigSubSystemID);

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

    // Detect HP 15-bw094au single-antenna RTL8723DE quirk (Subsystem 103C:8319 -> ant_sel=2 / S0)
    if (pciDeviceId == static_cast<uint16_t>(rtw::ChipId::RTL8723DE) &&
        pciSubsysVendor == rtw::kSubsysVendorHP &&
        pciSubsysDevice == rtw::kSubsysDevHP8723DE) {
        selectedAntenna = 2;
        IOLog("RealtekWiFi: HP 15-bw094au subsystem (103C:8319) detected -> forcing ant_sel=2 (S0)\n");
    }

    IOLog("RealtekWiFi: mapped %s (%04X:%04X subsys %04X:%04X) cut=0x%X sysCfg1=0x%08X MMIO=%u bytes\n",
          spec.name, pciVendor, pciDeviceId, pciSubsysVendor, pciSubsysDevice,
          cutVersion, cachedSysCfg1, mmioLength);
    return true;
}

void RealtekHardware::release() {
    if (mmioBase) {
        disableInterrupts();
        if (poweredOn) {
            powerOff();
        }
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

bool RealtekHardware::powerOn() {
    if (!mmioBase) {
        return false;
    }

    // RTL8723DE power-on sequence (rtw88 rtw8723d_pwr_on)
    // 1. Disable card power-down & host suspend bits
    uint32_t aps = read32(rtw::REG_APS_FSMCO);
    aps &= ~(rtw::BIT_PDN_EN | rtw::BIT_AFSM_HSUS | rtw::BIT_AFSM_PCIE);
    write32(rtw::REG_APS_FSMCO, aps);

    // 2. Enable analog / digital power rails and trigger MAC power-on FSM
    uint8_t iso = read8(rtw::REG_SYS_ISO_CTRL);
    iso &= ~0x01; // clear ISO_MD2PP
    write8(rtw::REG_SYS_ISO_CTRL, iso);

    aps = read32(rtw::REG_APS_FSMCO);
    write32(rtw::REG_APS_FSMCO, aps | rtw::BIT_APFM_ONMAC);

    bool macReady = false;
    for (uint32_t i = 0; i < 500; ++i) {
        if ((read32(rtw::REG_APS_FSMCO) & rtw::BIT_APFM_ONMAC) == 0) {
            macReady = true;
            break;
        }
        IODelay(100);
    }

    if (!macReady) {
        IOLog("RealtekWiFi: powerOn timeout waiting for APS_FSMCO (0x%08X)\n",
              read32(rtw::REG_APS_FSMCO));
        return false;
    }

    // 3. Enable PCIe, baseband, and MAC function blocks
    uint16_t funcEn = read16(rtw::REG_SYS_FUNC_EN);
    funcEn |= (rtw::BIT_FEN_BBRSTB | rtw::BIT_FEN_BB_GLB_RST | rtw::BIT_FEN_PCIEA | rtw::BIT_FEN_ELDR);
    write16(rtw::REG_SYS_FUNC_EN, funcEn);

    // Enable MAC TX/RX DMA, security, and HCI blocks in REG_CR (0x0100)
    write16(rtw::REG_CR, 0x00FF);

    poweredOn = true;
    IOLog("RealtekWiFi: powerOn complete (APS=0x%08X FUNC_EN=0x%04X CR=0x%04X)\n",
          read32(rtw::REG_APS_FSMCO), read16(rtw::REG_SYS_FUNC_EN), read16(rtw::REG_CR));
    return true;
}

void RealtekHardware::powerOff() {
    if (!mmioBase) {
        return;
    }
    disableInterrupts();
    write16(rtw::REG_CR, 0x0000);

    uint32_t aps = read32(rtw::REG_APS_FSMCO);
    write32(rtw::REG_APS_FSMCO, aps | rtw::BIT_APFM_OFF);
    for (uint32_t i = 0; i < 200; ++i) {
        if ((read32(rtw::REG_APS_FSMCO) & rtw::BIT_APFM_OFF) == 0) {
            break;
        }
        IODelay(100);
    }
    poweredOn = false;
    fwLoaded  = false;
}

bool RealtekHardware::readEfuseByte(uint16_t physAddr, uint8_t &outByte) {
    // Write target physical address [17:8] and clear BIT_EF_FLAG (bit 31) to issue a read.
    uint32_t ctrl = read32(rtw::REG_EFUSE_CTRL);
    ctrl = (ctrl & 0xFFFC0000u) | ((static_cast<uint32_t>(physAddr) & 0x3FFu) << 8);
    ctrl &= ~rtw::BIT_EF_FLAG;
    write32(rtw::REG_EFUSE_CTRL, ctrl);

    for (uint32_t i = 0; i < 1000; ++i) {
        uint32_t val = read32(rtw::REG_EFUSE_CTRL);
        if (val & rtw::BIT_EF_FLAG) {
            outByte = static_cast<uint8_t>(val & 0xFFu);
            return true;
        }
        IODelay(20);
    }
    return false;
}

bool RealtekHardware::readEfuseLogicalMap() {
    if (!mmioBase) {
        return false;
    }

    memset(efuseLogicalMap, 0xFF, sizeof(efuseLogicalMap));

    // Enable 2.5V EFUSE LDO transiently while reading physical OTP cells
    uint8_t ldo = read8(rtw::REG_EFUSE_TEST + 3);
    write8(rtw::REG_EFUSE_TEST + 3, static_cast<uint8_t>(ldo | 0x80));

    uint16_t phys = 0;
    bool ok = true;
    while (phys < rtw::kEfusePhysicalMax) {
        uint8_t hdr = 0xFF;
        if (!readEfuseByte(phys++, hdr)) {
            ok = false;
            break;
        }
        if (hdr == 0xFF) {
            break; // End of programmed EFUSE stream
        }

        uint8_t offset = 0;
        uint8_t wordEn = 0;
        if ((hdr & 0x1Fu) == 0x0Fu) {
            // Extended 2-byte header format used by RTL8723DE / rtw88
            uint8_t extHdr = 0xFF;
            if (phys >= rtw::kEfusePhysicalMax || !readEfuseByte(phys++, extHdr)) {
                ok = false;
                break;
            }
            offset = static_cast<uint8_t>(((extHdr & 0xF0u) >> 1) | ((hdr & 0xE0u) >> 5));
            wordEn = static_cast<uint8_t>(extHdr & 0x0Fu);
        } else {
            offset = static_cast<uint8_t>((hdr >> 4) & 0x0Fu);
            wordEn = static_cast<uint8_t>(hdr & 0x0Fu);
        }

        const uint16_t logicalBase = static_cast<uint16_t>(offset) * 8u;
        for (uint16_t w = 0; w < 4; ++w) {
            if ((wordEn & (1u << w)) != 0) {
                continue; // Bit=1 means word is not present in this block
            }
            uint8_t lo = 0xFF, hi = 0xFF;
            if (phys + 1 >= rtw::kEfusePhysicalMax ||
                !readEfuseByte(phys++, lo) ||
                !readEfuseByte(phys++, hi)) {
                ok = false;
                break;
            }
            const uint16_t dst = logicalBase + w * 2u;
            if (dst + 1 < rtw::kEfuseLogicalSize) {
                efuseLogicalMap[dst]     = lo;
                efuseLogicalMap[dst + 1] = hi;
            }
        }
        if (!ok) {
            break;
        }
    }

    write8(rtw::REG_EFUSE_TEST + 3, ldo);

    if (!ok) {
        IOLog("RealtekWiFi: EFUSE read aborted at phys=0x%03X\n", phys);
        efuseValid = false;
        return false;
    }

    efuseChannelPlan = efuseLogicalMap[rtw::kEfuseChanPlanOff];
    efuseXtalCap     = efuseLogicalMap[rtw::kEfuseXtalOffset] & 0x3Fu;
    memcpy(efuseMac, &efuseLogicalMap[rtw::kEfuseMacOffset], 6);

    if (isValidUnicastMac(efuseMac)) {
        efuseValid = true;
        programMacAddress(efuseMac);
        IOLog("RealtekWiFi: EFUSE OK — factory MAC %02x:%02x:%02x:%02x:%02x:%02x xtal=0x%02X chPlan=0x%02X\n",
              efuseMac[0], efuseMac[1], efuseMac[2], efuseMac[3], efuseMac[4], efuseMac[5],
              efuseXtalCap, efuseChannelPlan);
    } else {
        efuseValid = false;
        IOLog("RealtekWiFi: EFUSE parsed (%u phys bytes) but MAC at 0x%02X was empty; using fallback\n",
              phys, rtw::kEfuseMacOffset);
    }
    return efuseValid;
}

void RealtekHardware::applyAntennaSelection() {
    if (!mmioBase || selectedAntenna == 0) {
        return;
    }
    // RTL8723DE single-antenna path switch (HP 103C:8319 uses S0 / ant_sel=2)
    // Register 0x0948: 0x00000000 selects S1 (main), 0x00000280 selects S0 (aux).
    if (selectedAntenna == 2) {
        write32(rtw::REG_S0S1_PATHSW, 0x00000280);
    } else if (selectedAntenna == 1) {
        write32(rtw::REG_S0S1_PATHSW, 0x00000000);
    }
    IOLog("RealtekWiFi: applied antenna selection ant_sel=%u (REG_S0S1_PATHSW=0x%08X)\n",
          selectedAntenna, read32(rtw::REG_S0S1_PATHSW));
}

bool RealtekHardware::writeFirmwarePage(uint32_t pageIdx, const uint8_t *buf, uint32_t len) {
    uint8_t pageReg = read8(rtw::REG_MCU_FWDL + 2);
    pageReg = static_cast<uint8_t>((pageReg & 0xF8u) | (pageIdx & 0x07u));
    write8(rtw::REG_MCU_FWDL + 2, pageReg);

    uint32_t offset = 0;
    while (offset + 4 <= len) {
        uint32_t word = 0;
        memcpy(&word, buf + offset, 4);
        write32(rtw::REG_FW_WINDOW_BASE + offset, word);
        offset += 4;
    }
    while (offset < len) {
        write8(rtw::REG_FW_WINDOW_BASE + offset, buf[offset]);
        offset++;
    }
    return true;
}

bool RealtekHardware::loadFirmware(const uint8_t *fwData, uint32_t fwLen) {
    if (!mmioBase || !fwData || fwLen <= rtw::kFwHeaderSize || fwLen > rtw::kFwMaxSize) {
        IOLog("RealtekWiFi: invalid firmware image size (%u bytes)\n", fwLen);
        return false;
    }

    if (!poweredOn && !powerOn()) {
        return false;
    }

    rtw::FirmwareHeader hdr {};
    memcpy(&hdr, fwData, sizeof(hdr));
    const uint16_t sig = OSSwapLittleToHostInt16(hdr.signature);
    const uint16_t ver = OSSwapLittleToHostInt16(hdr.version);

    // RTL8723D / rtw88 firmware signatures start with 0x23xx (or 0x8723)
    if ((sig & 0xFFF0u) != 0x2300u && sig != 0x8723u) {
        IOLog("RealtekWiFi: unexpected firmware signature 0x%04X (expected 0x230x)\n", sig);
        return false;
    }

    const uint8_t *payload    = fwData + rtw::kFwHeaderSize;
    const uint32_t payloadLen = fwLen - rtw::kFwHeaderSize;

    // 1. Hold 8051 MCU in reset and enable firmware download mode
    uint16_t funcEn = read16(rtw::REG_SYS_FUNC_EN);
    write16(rtw::REG_SYS_FUNC_EN, static_cast<uint16_t>(funcEn & ~rtw::BIT_FEN_CPUEN));

    uint32_t fwdl = read32(rtw::REG_MCU_FWDL);
    fwdl &= ~(rtw::BIT_MCUFWDL_RDY | rtw::BIT_FWDL_CHK_RPT | rtw::BIT_WINTINI_RDY);
    fwdl |= rtw::BIT_MCUFWDL_EN;
    write32(rtw::REG_MCU_FWDL, fwdl);

    // 2. Stream payload in 4 KiB pages into REG_FW_WINDOW_BASE (0x1000)
    const uint32_t numPages = (payloadLen + rtw::kFwPageSize - 1) / rtw::kFwPageSize;
    for (uint32_t p = 0; p < numPages; ++p) {
        const uint32_t off   = p * rtw::kFwPageSize;
        const uint32_t chunk = (payloadLen - off > rtw::kFwPageSize) ? rtw::kFwPageSize : (payloadLen - off);
        writeFirmwarePage(p, payload + off, chunk);
    }

    // 3. Finalize download, verify hardware checksum, and release 8051 MCU reset
    fwdl = read32(rtw::REG_MCU_FWDL);
    fwdl &= ~rtw::BIT_MCUFWDL_EN;
    fwdl |= rtw::BIT_MCUFWDL_RDY;
    write32(rtw::REG_MCU_FWDL, fwdl);

    write16(rtw::REG_SYS_FUNC_EN, static_cast<uint16_t>(funcEn | rtw::BIT_FEN_CPUEN));

    bool chkOk = false;
    bool mcuReady = false;
    for (uint32_t i = 0; i < 500; ++i) {
        uint32_t st = read32(rtw::REG_MCU_FWDL);
        if (st & rtw::BIT_FWDL_CHK_RPT) {
            chkOk = true;
        }
        if (st & rtw::BIT_WINTINI_RDY) {
            mcuReady = true;
            break;
        }
        IODelay(200);
    }

    if (!chkOk || !mcuReady) {
        IOLog("RealtekWiFi: firmware boot failed (sig=0x%04X v%u.%u fwdl=0x%08X chk=%d rdy=%d)\n",
              sig, ver, hdr.subversion, read32(rtw::REG_MCU_FWDL), chkOk ? 1 : 0, mcuReady ? 1 : 0);
        fwLoaded = false;
        return false;
    }

    fwLoaded     = true;
    fwVersion    = ver;
    fwSubversion = hdr.subversion;
    IOLog("RealtekWiFi: 8051 firmware loaded & running (sig=0x%04X v%u.%u, %u bytes)\n",
          sig, fwVersion, fwSubversion, payloadLen);
    return true;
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

void RealtekHardware::programMacAddress(const uint8_t mac[6]) {
    if (!mmioBase) {
        return;
    }
    for (uint32_t i = 0; i < 6; ++i) {
        write8(rtw::REG_MACID + i, mac[i]);
    }
}

void RealtekHardware::readMacAddress(uint8_t outMac[6]) const {
    if (efuseValid && isValidUnicastMac(efuseMac)) {
        memcpy(outMac, efuseMac, 6);
        return;
    }

    for (uint32_t i = 0; i < 6; ++i) {
        outMac[i] = read8(rtw::REG_MACID + i);
    }

    // Fallback locally-administered MAC if EFUSE/MACID hasn't been initialized yet.
    if (!isValidUnicastMac(outMac)) {
        outMac[0] = 0x02;
        outMac[1] = 0x10;
        outMac[2] = 0xEC;
        outMac[3] = static_cast<uint8_t>((pciDeviceId >> 8) & 0xFF);
        outMac[4] = static_cast<uint8_t>(pciDeviceId & 0xFF);
        outMac[5] = static_cast<uint8_t>(cutVersion | 0x01);
    }
}
