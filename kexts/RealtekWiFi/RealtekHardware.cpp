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
    if (!mmioBase || reg + 1 > mmioLength) return 0;
    return mmioBase[reg];
}

uint16_t RealtekHardware::read16(uint32_t reg) const {
    if (!mmioBase || reg + 2 > mmioLength) return 0;
    return OSReadLittleInt16(mmioBase, reg);
}

uint32_t RealtekHardware::read32(uint32_t reg) const {
    if (!mmioBase || reg + 4 > mmioLength) return 0;
    return OSReadLittleInt32(mmioBase, reg);
}

void RealtekHardware::write8(uint32_t reg, uint8_t val) {
    if (!mmioBase || reg + 1 > mmioLength) return;
    mmioBase[reg] = val;
}

void RealtekHardware::write16(uint32_t reg, uint16_t val) {
    if (!mmioBase || reg + 2 > mmioLength) return;
    OSWriteLittleInt16(mmioBase, reg, val);
}

void RealtekHardware::write32(uint32_t reg, uint32_t val) {
    if (!mmioBase || reg + 4 > mmioLength) return;
    OSWriteLittleInt32(mmioBase, reg, val);
}

bool RealtekHardware::powerOn() {
    if (!mmioBase) return false;

    uint32_t aps = read32(rtw::REG_APS_FSMCO);
    aps &= ~(rtw::BIT_PDN_EN | rtw::BIT_AFSM_HSUS | rtw::BIT_AFSM_PCIE);
    write32(rtw::REG_APS_FSMCO, aps);

    uint8_t iso = read8(rtw::REG_SYS_ISO_CTRL);
    iso &= ~0x01;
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

    uint16_t funcEn = read16(rtw::REG_SYS_FUNC_EN);
    funcEn |= (rtw::BIT_FEN_BBRSTB | rtw::BIT_FEN_BB_GLB_RST | rtw::BIT_FEN_PCIEA | rtw::BIT_FEN_ELDR);
    write16(rtw::REG_SYS_FUNC_EN, funcEn);

    write16(rtw::REG_CR, 0x00FF);

    poweredOn = true;
    IOLog("RealtekWiFi: powerOn complete (APS=0x%08X FUNC_EN=0x%04X CR=0x%04X)\n",
          read32(rtw::REG_APS_FSMCO), read16(rtw::REG_SYS_FUNC_EN), read16(rtw::REG_CR));
    return true;
}

void RealtekHardware::powerOff() {
    if (!mmioBase) return;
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
    rfReady   = false;
}

bool RealtekHardware::readEfuseByte(uint16_t physAddr, uint8_t &outByte) {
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
    if (!mmioBase) return false;

    memset(efuseLogicalMap, 0xFF, sizeof(efuseLogicalMap));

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
        if (hdr == 0xFF) break;

        uint8_t offset = 0;
        uint8_t wordEn = 0;
        if ((hdr & 0x1Fu) == 0x0Fu) {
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
            if ((wordEn & (1u << w)) != 0) continue;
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
        if (!ok) break;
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
        IOLog("RealtekWiFi: EFUSE parsed (%u phys bytes) but MAC at 0x%02X empty; using fallback\n",
              phys, rtw::kEfuseMacOffset);
    }
    return efuseValid;
}

void RealtekHardware::applyAntennaSelection() {
    if (!mmioBase || selectedAntenna == 0) return;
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

    if (!poweredOn && !powerOn()) return false;

    rtw::FirmwareHeader hdr {};
    memcpy(&hdr, fwData, sizeof(hdr));
    const uint16_t sig = OSSwapLittleToHostInt16(hdr.signature);
    const uint16_t ver = OSSwapLittleToHostInt16(hdr.version);

    if ((sig & 0xFFF0u) != 0x2300u && sig != 0x8723u) {
        IOLog("RealtekWiFi: unexpected firmware signature 0x%04X (expected 0x230x)\n", sig);
        return false;
    }

    const uint8_t *payload    = fwData + rtw::kFwHeaderSize;
    const uint32_t payloadLen = fwLen - rtw::kFwHeaderSize;

    uint16_t funcEn = read16(rtw::REG_SYS_FUNC_EN);
    write16(rtw::REG_SYS_FUNC_EN, static_cast<uint16_t>(funcEn & ~rtw::BIT_FEN_CPUEN));

    uint32_t fwdl = read32(rtw::REG_MCU_FWDL);
    fwdl &= ~(rtw::BIT_MCUFWDL_RDY | rtw::BIT_FWDL_CHK_RPT | rtw::BIT_WINTINI_RDY);
    fwdl |= rtw::BIT_MCUFWDL_EN;
    write32(rtw::REG_MCU_FWDL, fwdl);

    const uint32_t numPages = (payloadLen + rtw::kFwPageSize - 1) / rtw::kFwPageSize;
    for (uint32_t p = 0; p < numPages; ++p) {
        const uint32_t off   = p * rtw::kFwPageSize;
        const uint32_t chunk = (payloadLen - off > rtw::kFwPageSize) ? rtw::kFwPageSize : (payloadLen - off);
        writeFirmwarePage(p, payload + off, chunk);
    }

    fwdl = read32(rtw::REG_MCU_FWDL);
    fwdl &= ~rtw::BIT_MCUFWDL_EN;
    fwdl |= rtw::BIT_MCUFWDL_RDY;
    write32(rtw::REG_MCU_FWDL, fwdl);

    write16(rtw::REG_SYS_FUNC_EN, static_cast<uint16_t>(funcEn | rtw::BIT_FEN_CPUEN));

    bool chkOk = false;
    bool mcuReady = false;
    for (uint32_t i = 0; i < 500; ++i) {
        uint32_t st = read32(rtw::REG_MCU_FWDL);
        if (st & rtw::BIT_FWDL_CHK_RPT) chkOk = true;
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

    initBasebandAndRf();
    return true;
}

void RealtekHardware::writeRfReg(uint8_t rfReg, uint32_t val20) {
    if (!mmioBase) return;
    // RTL8723D 3-wire LSSI RF Path A write (bits [27:20]=reg, [19:0]=data)
    const uint32_t cmd = ((static_cast<uint32_t>(rfReg) & 0xFFu) << 20) | (val20 & 0x000FFFFFu);
    write32(rtw::REG_FPGA0_XA_LSSI, cmd);
    IODelay(20);
}

uint32_t RealtekHardware::readRfReg(uint8_t rfReg) const {
    if (!mmioBase) return 0;
    const uint32_t hssi = read32(rtw::REG_FPGA0_XA_HSSI2);
    const uint32_t addr = (hssi & ~0x7F800000u) | ((static_cast<uint32_t>(rfReg) & 0xFFu) << 23);
    OSWriteLittleInt32(const_cast<volatile uint8_t *>(mmioBase), rtw::REG_FPGA0_XA_HSSI2, addr);
    IODelay(10);
    OSWriteLittleInt32(const_cast<volatile uint8_t *>(mmioBase), rtw::REG_FPGA0_XA_HSSI2, addr | 0x80000000u);
    IODelay(50);
    return read32(rtw::REG_FPGA0_XA_READ) & 0x000FFFFFu;
}

bool RealtekHardware::initBasebandAndRf() {
    if (!mmioBase || !poweredOn) return false;

    // 1. Enable CCK and OFDM baseband engines (RTL8723DE)
    uint32_t rfmod = read32(rtw::REG_FPGA0_RFMOD);
    rfmod |= (rtw::BIT_CCKEN | rtw::BIT_OFDMEN);
    write32(rtw::REG_FPGA0_RFMOD, rfmod);

    // 2. Enable 1T1R Path A RX/TX baseband paths
    write32(rtw::REG_OFDM0_TRX_EN, 0x03A05611);
    write32(rtw::REG_OFDM0_TRMUX,  0x000800E4);

    // 3. Configure RF Path A active mode (RF_AC = 0x33000) and HP single-antenna switch
    writeRfReg(rtw::RF_AC, 0x33000);
    applyAntennaSelection();

    // 4. Configure MAC RX filter (RCR) & frame filter maps for management + data frames
    const uint32_t rcr = rtw::RCR_APP_PHYST | rtw::RCR_APP_ICV | rtw::RCR_APP_MIC |
                         rtw::RCR_HTC_LOC_CTRL | rtw::RCR_AMF | rtw::RCR_ADF |
                         rtw::RCR_ACF | rtw::RCR_AB | rtw::RCR_AM | rtw::RCR_APM | rtw::RCR_AAP;
    write32(rtw::REG_RCR, rcr);
    write16(rtw::REG_RXFLTMAP0, 0xFFFF); // All management frames (Beacons, ProbeResp, Auth, Assoc)
    write16(rtw::REG_RXFLTMAP1, 0x0400); // Control frames (PS-Poll)
    write16(rtw::REG_RXFLTMAP2, 0xFFFF); // All data frames

    // Disable hardware encryption offload (software CCMP-128 handles WPA2 cleanly)
    write16(rtw::REG_SECCFG, 0x0000);

    setChannel(1);
    rfReady = true;
    IOLog("RealtekWiFi: BB/RF initialized (RFMOD=0x%08X RCR=0x%08X ch=%u)\n",
          read32(rtw::REG_FPGA0_RFMOD), read32(rtw::REG_RCR), curChannel);
    return true;
}

void RealtekHardware::setChannel(uint8_t channel) {
    if (!mmioBase) return;
    if (channel < 1) channel = 1;
    if (channel > 14) channel = 14;

    uint32_t val = readRfReg(rtw::RF_CHNLBW);
    val = (val & ~0x00000CFFu) | (0x3u << 10) | channel; // 20 MHz BW + target 2.4 GHz channel
    writeRfReg(rtw::RF_CHNLBW, val);
    curChannel = channel;
}

void RealtekHardware::setBssid(const uint8_t bssid[6], bool linked) {
    if (!mmioBase) return;
    for (uint32_t i = 0; i < 6; ++i) {
        write8(rtw::REG_BSSID + i, bssid[i]);
    }
    uint8_t msr = read8(rtw::REG_MSR) & ~0x03u;
    if (linked) msr |= 0x02u; // Infrastructure STA mode
    write8(rtw::REG_MSR, msr);
}

bool RealtekHardware::allocRing(RtwDmaRing &ring, uint32_t entries, uint32_t bufSize, bool isRx) {
    const mach_vm_size_t bytes = static_cast<mach_vm_size_t>(entries) * sizeof(rtw::PcieBufferDesc);
    ring.descMem = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task,
        kIODirectionInOut | kIOMemoryPhysicallyContiguous,
        bytes,
        0x00000000FFFFF000ULL
    );
    if (!ring.descMem) return false;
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

    ring.slots = static_cast<RtwDmaSlot *>(IOMalloc(sizeof(RtwDmaSlot) * entries));
    if (!ring.slots) {
        ring.descMem->complete();
        OSSafeReleaseNULL(ring.descMem);
        ring.descs = nullptr;
        return false;
    }
    bzero(ring.slots, sizeof(RtwDmaSlot) * entries);

    ring.physAddr = static_cast<uint32_t>(phys);
    ring.count    = entries;
    ring.hostIdx  = 0;
    ring.hwIdx    = 0;

    for (uint32_t i = 0; i < entries; ++i) {
        IOBufferMemoryDescriptor *buf = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
            kernel_task,
            kIODirectionInOut | kIOMemoryPhysicallyContiguous,
            bufSize,
            0x00000000FFFFF000ULL
        );
        if (!buf || buf->prepare() != kIOReturnSuccess) {
            OSSafeReleaseNULL(buf);
            freeRing(ring);
            return false;
        }
        IOByteCount bLen = 0;
        const addr64_t bPhys = buf->getPhysicalSegment(0, &bLen);
        if (bPhys == 0 || bPhys > 0xFFFFFFFFULL || bLen < bufSize) {
            buf->complete();
            OSSafeReleaseNULL(buf);
            freeRing(ring);
            return false;
        }
        ring.slots[i].mem   = buf;
        ring.slots[i].vaddr = static_cast<uint8_t *>(buf->getBytesNoCopy());
        ring.slots[i].paddr = static_cast<uint32_t>(bPhys);
        ring.slots[i].size  = bufSize;
        bzero(ring.slots[i].vaddr, bufSize);

        if (isRx) {
            ring.descs[i].bufSize     = static_cast<uint16_t>(bufSize);
            ring.descs[i].flags       = 0;
            ring.descs[i].dmaAddrLow  = ring.slots[i].paddr;
            ring.descs[i].dmaAddrHigh = 0;
            ring.descs[i].reserved    = 0;
        }
    }

    return true;
}

void RealtekHardware::freeRing(RtwDmaRing &ring) {
    if (ring.slots) {
        for (uint32_t i = 0; i < ring.count; ++i) {
            if (ring.slots[i].mem) {
                ring.slots[i].mem->complete();
                OSSafeReleaseNULL(ring.slots[i].mem);
            }
        }
        IOFree(ring.slots, sizeof(RtwDmaSlot) * ring.count);
        ring.slots = nullptr;
    }
    if (ring.descMem) {
        ring.descMem->complete();
        OSSafeReleaseNULL(ring.descMem);
    }
    ring.descs    = nullptr;
    ring.physAddr = 0;
    ring.count    = 0;
    ring.hostIdx  = 0;
    ring.hwIdx    = 0;
}

bool RealtekHardware::allocateDmaRings() {
    if (!allocRing(rxRing, kRxRingEntries, kRxBufSize, true) ||
        !allocRing(txBeRing, kTxBeEntries, kTxBufSize, false) ||
        !allocRing(txMgqRing, kTxMgqEntries, kTxBufSize, false)) {
        freeDmaRings();
        return false;
    }
    IOLog("RealtekWiFi: DMA rings + packet buffers allocated (RX=0x%08X[%u] BE=0x%08X[%u] MGQ=0x%08X[%u])\n",
          rxRing.physAddr, rxRing.count, txBeRing.physAddr, txBeRing.count, txMgqRing.physAddr, txMgqRing.count);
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
        write16(rtw::REG_RXQ_RXBD_NUM, static_cast<uint16_t>(rxRing.count));
        write16(rtw::REG_RXQ_RXBD_IDX, 0);
    }
    if (txBeRing.physAddr) {
        write32(rtw::REG_BEQ_DESA, txBeRing.physAddr);
        write16(rtw::REG_BEQ_TXBD_NUM, static_cast<uint16_t>(txBeRing.count));
        write16(rtw::REG_BEQ_TXBD_IDX, 0);
    }
    if (txMgqRing.physAddr) {
        write32(rtw::REG_MGQ_DESA, txMgqRing.physAddr);
        write16(rtw::REG_MGQ_TXBD_NUM, static_cast<uint16_t>(txMgqRing.count));
        write16(rtw::REG_MGQ_TXBD_IDX, 0);
    }
}

bool RealtekHardware::submitTxFrame(bool isMgmt, const uint8_t *frame80211, uint32_t frameLen, uint8_t rateIdx) {
    RtwDmaRing &ring = isMgmt ? txMgqRing : txBeRing;
    if (!mmioBase || !ring.descs || !ring.slots || !frame80211 || frameLen == 0) return false;
    if (rtw::kTxDescSize + frameLen > kTxBufSize) return false;

    const uint32_t idx = ring.hostIdx % ring.count;
    uint8_t *buf = ring.slots[idx].vaddr;
    bzero(buf, rtw::kTxDescSize);

    // 40-byte Realtek TX Descriptor (rtw88 little-endian layout)
    uint32_t desc[10] {};
    const uint8_t qsel = isMgmt ? rtw::kQselMgmt : rtw::kQselBe;
    const bool isBmc   = (frameLen >= 10) && ((frame80211[4] & 0x01) != 0);

    // DW0: [15:0]=tx_size, [23:16]=offset (40), [24]=bmc, [26]=ls, [27]=fs, [31]=own
    desc[0] = (frameLen & 0xFFFFu) |
              (rtw::kTxDescSize << 16) |
              (isBmc ? (1u << 24) : 0u) |
              (1u << 26) | (1u << 27) | (1u << 31);
    // DW1: [12:8]=qsel, [23:22]=sec_type (0=none/software)
    desc[1] = (static_cast<uint32_t>(qsel) << 8);
    // DW3: [15]=use_rate, [27:16]=seq
    desc[3] = (1u << 15) | ((static_cast<uint32_t>(txSeqNum++) & 0x0FFFu) << 16);
    // DW4: [6:0]=data_rate (0x00=1Mbps CCK for mgmt, 0x0B=54Mbps / 0x04=6Mbps OFDM)
    desc[4] = (rateIdx & 0x7Fu);

    for (uint32_t w = 0; w < 10; ++w) {
        OSWriteLittleInt32(buf, w * 4, desc[w]);
    }
    memcpy(buf + rtw::kTxDescSize, frame80211, frameLen);

    const uint32_t totalLen = rtw::kTxDescSize + frameLen;
    ring.descs[idx].bufSize     = static_cast<uint16_t>(totalLen);
    ring.descs[idx].flags       = 0x8000; // Own/ready bit
    ring.descs[idx].dmaAddrLow  = ring.slots[idx].paddr;
    ring.descs[idx].dmaAddrHigh = 0;
    ring.descs[idx].reserved    = totalLen;

    ring.hostIdx = (ring.hostIdx + 1) % ring.count;
    write16(isMgmt ? rtw::REG_MGQ_TXBD_IDX : rtw::REG_BEQ_TXBD_IDX,
            static_cast<uint16_t>(ring.hostIdx));
    return true;
}

bool RealtekHardware::pollRxFrame(uint8_t *outBuf, uint32_t maxLen, uint32_t &outLen, int8_t &outRssi) {
    outLen  = 0;
    outRssi = -70;
    if (!mmioBase || !rxRing.descs || !rxRing.slots) return false;

    const uint16_t hwWriteIdx = read16(rtw::REG_RXQ_RXBD_IDX) & 0x0FFFu;
    if (hwWriteIdx == rxRing.hostIdx) {
        return false;
    }

    const uint32_t idx = rxRing.hostIdx % rxRing.count;
    const uint8_t *buf = rxRing.slots[idx].vaddr;

    // Parse 24-byte Realtek RX Descriptor (rtw88)
    const uint32_t w0 = OSReadLittleInt32(buf, 0);
    const uint32_t pktLen      = w0 & 0x3FFFu;
    const uint32_t drvInfoSize = ((w0 >> 16) & 0x0Fu) * 8u;
    const uint32_t shift       = (w0 >> 24) & 0x03u;
    const uint32_t hdrOffset   = rtw::kRxDescSize + drvInfoSize + shift;

    bool valid = false;
    if (pktLen > 0 && hdrOffset + pktLen <= kRxBufSize && pktLen <= maxLen) {
        // Extract approximate RSSI from PHY status byte if drvInfoSize >= 8
        if (drvInfoSize >= 8) {
            uint8_t rawPwdb = buf[rtw::kRxDescSize + 1];
            outRssi = static_cast<int8_t>(static_cast<int>(rawPwdb / 2) - 110);
        }
        memcpy(outBuf, buf + hdrOffset, pktLen);
        outLen = pktLen;
        valid  = true;
    }

    // Recycle RX descriptor and advance host read index
    rxRing.descs[idx].bufSize     = static_cast<uint16_t>(kRxBufSize);
    rxRing.descs[idx].flags       = 0;
    rxRing.descs[idx].dmaAddrLow  = rxRing.slots[idx].paddr;
    rxRing.descs[idx].dmaAddrHigh = 0;

    rxRing.hostIdx = (rxRing.hostIdx + 1) % rxRing.count;
    write16(rtw::REG_RXQ_RXBD_IDX, static_cast<uint16_t>(rxRing.hostIdx));
    return valid;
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
    if (!mmioBase) return;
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

    if (!isValidUnicastMac(outMac)) {
        outMac[0] = 0x02;
        outMac[1] = 0x10;
        outMac[2] = 0xEC;
        outMac[3] = static_cast<uint8_t>((pciDeviceId >> 8) & 0xFF);
        outMac[4] = static_cast<uint8_t>(pciDeviceId & 0xFF);
        outMac[5] = static_cast<uint8_t>(cutVersion | 0x01);
    }
}
