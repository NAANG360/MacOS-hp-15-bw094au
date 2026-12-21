#include "RealtekWiFi.hpp"
#include <IOKit/IOLib.h>
#include <sys/kpi_mbuf.h>

#if __has_include("rtw8723d_fw_embedded.h")
#include "rtw8723d_fw_embedded.h"
#define RTW_HAS_EMBEDDED_FW 1
#endif

#define super IOEthernetController
OSDefineMetaClassAndStructors(RealtekWiFi, IOEthernetController)

bool RealtekWiFi::start(IOService *provider) {
    if (!super::start(provider)) {
        return false;
    }

    pciDevice = OSDynamicCast(IOPCIDevice, provider);
    if (!pciDevice) {
        IOLog("RealtekWiFi: provider is not an IOPCIDevice\n");
        return false;
    }

    if (!hw.init(pciDevice)) {
        return false;
    }

    if (hw.powerOn()) {
        hw.readEfuseLogicalMap();
        hw.applyAntennaSelection();
    }

    if (!hw.allocateDmaRings()) {
        IOLog("RealtekWiFi: failed to allocate 32-bit DMA rings\n");
        hw.release();
        return false;
    }

    hw.readMacAddress(macAddr.bytes);
    wifi.init(&hw, macAddr.bytes);

    IOLog("RealtekWiFi: active MAC %02x:%02x:%02x:%02x:%02x:%02x (efuse=%s ant_sel=%u)\n",
          macAddr.bytes[0], macAddr.bytes[1], macAddr.bytes[2],
          macAddr.bytes[3], macAddr.bytes[4], macAddr.bytes[5],
          hw.isEfuseValid() ? "valid" : "fallback", hw.antennaSel());

    setProperty("RtwChipName", hw.chipSpec().name);
    setProperty("RtwFirmwareName", hw.chipSpec().firmwareName);
    setProperty("RtwChipCut", static_cast<unsigned long long>(hw.chipCut()), 8);
    setProperty("RtwSysCfg1", static_cast<unsigned long long>(hw.sysCfg1()), 32);
    setProperty("RtwEfuseValid", hw.isEfuseValid());
    setProperty("RtwAntennaSel", static_cast<unsigned long long>(hw.antennaSel()), 8);

    IOWorkLoop *wl = getWorkLoop();
    if (!wl) {
        hw.release();
        return false;
    }

    irqSource = IOInterruptEventSource::interruptEventSource(
        this,
        &RealtekWiFi::handleInterrupt,
        pciDevice,
        0
    );
    if (!irqSource || wl->addEventSource(irqSource) != kIOReturnSuccess) {
        IOLog("RealtekWiFi: failed to attach interrupt source\n");
        OSSafeReleaseNULL(irqSource);
        hw.release();
        return false;
    }

    scanTimer = IOTimerEventSource::timerEventSource(this, &RealtekWiFi::handleScanTimer);
    if (!scanTimer || wl->addEventSource(scanTimer) != kIOReturnSuccess) {
        wl->removeEventSource(irqSource);
        OSSafeReleaseNULL(irqSource);
        OSSafeReleaseNULL(scanTimer);
        hw.release();
        return false;
    }

    if (!setupMediumDictionary()) {
        wl->removeEventSource(scanTimer);
        wl->removeEventSource(irqSource);
        OSSafeReleaseNULL(scanTimer);
        OSSafeReleaseNULL(irqSource);
        hw.release();
        return false;
    }

    if (!attachInterface(reinterpret_cast<IONetworkInterface **>(&netIf), true)) {
        IOLog("RealtekWiFi: attachInterface failed\n");
        wl->removeEventSource(scanTimer);
        wl->removeEventSource(irqSource);
        OSSafeReleaseNULL(scanTimer);
        OSSafeReleaseNULL(irqSource);
        hw.release();
        return false;
    }

    registerService();
    return true;
}

void RealtekWiFi::stop(IOService *provider) {
    if (scanTimer) {
        scanTimer->cancelTimeout();
        if (IOWorkLoop *wl = getWorkLoop()) {
            wl->removeEventSource(scanTimer);
        }
        OSSafeReleaseNULL(scanTimer);
    }

    if (netIf) {
        detachInterface(netIf);
        OSSafeReleaseNULL(netIf);
    }

    if (irqSource) {
        irqSource->disable();
        if (IOWorkLoop *wl = getWorkLoop()) {
            wl->removeEventSource(irqSource);
        }
        OSSafeReleaseNULL(irqSource);
    }

    hw.release();
    pciDevice = nullptr;
    super::stop(provider);
}

void RealtekWiFi::free() {
    OSSafeReleaseNULL(mediumDict);
    super::free();
}

bool RealtekWiFi::setupMediumDictionary() {
    mediumDict = OSDictionary::withCapacity(2);
    if (!mediumDict) return false;

    IONetworkMedium *autoMed = IONetworkMedium::medium(kIOMediumEthernetAuto, 0);
    IONetworkMedium *wifiMed = IONetworkMedium::medium(
        kIOMediumEthernet100BaseTX | kIOMediumOptionFullDuplex,
        150000000ULL
    );

    if (autoMed) {
        IONetworkMedium::addMedium(mediumDict, autoMed);
        autoMed->release();
    }
    if (wifiMed) {
        IONetworkMedium::addMedium(mediumDict, wifiMed);
        setSelectedMedium(wifiMed);
        wifiMed->release();
    }

    return publishMediumDictionary(mediumDict);
}

IOReturn RealtekWiFi::enable(IONetworkInterface * /*netif*/) {
    if (!hw.isPowerOn()) {
        hw.powerOn();
        hw.applyAntennaSelection();
    }
#ifdef RTW_HAS_EMBEDDED_FW
    if (!hw.isFirmwareLoaded()) {
        if (hw.loadFirmware(kEmbeddedRtw8723dFw, kEmbeddedRtw8723dFw_len)) {
            setProperty("RtwFirmwareLoaded", true);
            setProperty("RtwFirmwareVersion", static_cast<unsigned long long>(hw.firmwareVersion()), 16);
            setProperty("RtwRfReady", hw.isRfReady());
        }
    }
#endif
    hw.programDmaRingRegisters();
    if (irqSource) irqSource->enable();
    hw.enableInterrupts();
    interfaceUp = true;

    syncLinkState();
    IOLog("RealtekWiFi: interface enabled (fwLoaded=%d rfReady=%d)\n",
          hw.isFirmwareLoaded() ? 1 : 0, hw.isRfReady() ? 1 : 0);
    return kIOReturnSuccess;
}

IOReturn RealtekWiFi::disable(IONetworkInterface * /*netif*/) {
    interfaceUp = false;
    linkUp      = false;
    wifi.disconnect();
    hw.disableInterrupts();
    if (irqSource) irqSource->disable();
    setLinkStatus(kIONetworkLinkValid, nullptr, 0);
    return kIOReturnSuccess;
}

IOReturn RealtekWiFi::getHardwareAddress(IOEthernetAddress *addrP) {
    if (!addrP) return kIOReturnBadArgument;
    *addrP = macAddr;
    return kIOReturnSuccess;
}

IOReturn RealtekWiFi::setPromiscuousMode(bool /*active*/) { return kIOReturnSuccess; }
IOReturn RealtekWiFi::setMulticastMode(bool /*active*/) { return kIOReturnSuccess; }
IOReturn RealtekWiFi::setMulticastList(IOEthernetAddress * /*addrs*/, UInt32 /*count*/) { return kIOReturnSuccess; }

IOReturn RealtekWiFi::selectMedium(const IONetworkMedium *medium) {
    if (!medium) return kIOReturnBadArgument;
    setSelectedMedium(medium);
    return kIOReturnSuccess;
}

IOReturn RealtekWiFi::getMaxPacketSize(UInt32 *maxSize) const {
    if (!maxSize) return kIOReturnBadArgument;
    *maxSize = kIOEthernetMaxPacketSize;
    return kIOReturnSuccess;
}

UInt32 RealtekWiFi::outputPacket(mbuf_t m, void * /*param*/) {
    if (!m) return kIOReturnOutputDropped;

    if (!wifi.isConnected() || !hw.isFirmwareLoaded()) {
        freePacket(m);
        return kIOReturnOutputDropped;
    }

    uint8_t linearBuf[1520];
    const size_t totalLen = mbuf_pkthdr_len(m);
    if (totalLen < 14 || totalLen > sizeof(linearBuf)) {
        freePacket(m);
        return kIOReturnOutputDropped;
    }

    mbuf_copydata(m, 0, totalLen, linearBuf);
    freePacket(m);

    if (wifi.transmitEthernet(linearBuf, static_cast<uint32_t>(totalLen))) {
        txPackets++;
        return kIOReturnOutputSuccess;
    }
    return kIOReturnOutputDropped;
}

IOOutputQueue *RealtekWiFi::createOutputQueue() {
    return IOBasicOutputQueue::withTarget(this, 256);
}

bool RealtekWiFi::configureInterface(IONetworkInterface *netif) {
    return super::configureInterface(netif);
}

const OSString *RealtekWiFi::newVendorString() const {
    return OSString::withCString("Realtek");
}

const OSString *RealtekWiFi::newModelString() const {
    return OSString::withCString(hw.chipSpec().name);
}

void RealtekWiFi::syncLinkState() {
    const bool nowUp = wifi.isConnected();
    if (nowUp != linkUp) {
        linkUp = nowUp;
        if (linkUp) {
            setLinkStatus(kIONetworkLinkValid | kIONetworkLinkActive, getSelectedMedium(), 150000000ULL);
        } else {
            setLinkStatus(kIONetworkLinkValid, getSelectedMedium(), 0);
        }
    }
}

void RealtekWiFi::drainRxRing() {
    uint8_t raw80211[2400];
    uint8_t ethBuf[1600];
    uint32_t frameLen = 0;
    uint32_t ethLen   = 0;
    int8_t   rssi     = -70;

    for (uint32_t budget = 0; budget < 32; ++budget) {
        if (!hw.pollRxFrame(raw80211, sizeof(raw80211), frameLen, rssi)) {
            break;
        }
        rxPackets++;
        if (wifi.processRx80211(raw80211, frameLen, rssi, ethBuf, sizeof(ethBuf), ethLen) &&
            netIf && ethLen >= 14) {
            mbuf_t m = allocatePacket(ethLen);
            if (m) {
                mbuf_copyback(m, 0, ethLen, ethBuf, MBUF_DONTWAIT);
                netIf->inputPacket(m, ethLen, IONetworkInterface::kInputOptionQueuePacket);
            }
        }
    }
    if (netIf) {
        netIf->flushInputQueue();
    }
    syncLinkState();
}

void RealtekWiFi::handleInterrupt(OSObject *owner, IOInterruptEventSource * /*sender*/, int /*count*/) {
    auto *self = OSDynamicCast(RealtekWiFi, owner);
    if (!self) return;
    const uint32_t status = self->hw.ackInterrupts();
    if (status != 0) {
        self->irqCount++;
        if (status & (rtw::IMR_RX_DONE | rtw::IMR_RX_OVERFLOW)) {
            self->drainRxRing();
        }
    }
}

void RealtekWiFi::handleScanTimer(OSObject *owner, IOTimerEventSource * /*sender*/) {
    auto *self = OSDynamicCast(RealtekWiFi, owner);
    if (!self) return;
    self->drainRxRing();
    if (self->wifi.isScanning()) {
        self->wifi.stepScanChannel();
        if (self->wifi.isScanning() && self->scanTimer) {
            self->scanTimer->setTimeoutMS(120);
        }
    }
}

void RealtekWiFi::fillStatus(rtw::RtwStatusOutput &out) const {
    bzero(&out, sizeof(out));
    out.vendorId       = hw.vendorId();
    out.deviceId       = hw.deviceId();
    out.subsysVendorId = hw.subsysVendorId();
    out.subsysDeviceId = hw.subsysDeviceId();
    out.chipCut        = hw.chipCut();
    out.driverFamily   = static_cast<uint8_t>(hw.chipSpec().family);
    out.linkUp         = linkUp ? 1 : 0;
    out.powerOn        = hw.isPowerOn() ? 1 : 0;
    out.efuseValid     = hw.isEfuseValid() ? 1 : 0;
    out.fwLoaded       = hw.isFirmwareLoaded() ? 1 : 0;
    out.antennaSel     = hw.antennaSel();
    out.xtalCap        = hw.xtalCap();
    out.fwVersion      = hw.firmwareVersion();
    out.fwSubversion   = hw.firmwareSubversion();
    out.channelPlan    = hw.channelPlan();
    out.currentChannel = hw.currentChannel();
    out.connState      = static_cast<uint8_t>(wifi.state());
    out.rfReady        = hw.isRfReady() ? 1 : 0;
    memcpy(out.macAddress, macAddr.bytes, 6);
    memcpy(out.bssid, wifi.currentBssid(), 6);
    out.sysCfg1        = hw.sysCfg1();
    out.irqCount       = irqCount;
    out.rxPackets      = rxPackets;
    out.txPackets      = txPackets;
    strlcpy(out.chipName, hw.chipSpec().name, sizeof(out.chipName));
    strlcpy(out.ssid, wifi.currentSsid(), sizeof(out.ssid));
}

void RealtekWiFi::fillScanResults(rtw::RtwScanListOutput &out) const {
    wifi.fillScanList(out);
}

IOReturn RealtekWiFi::loadFirmwareImage(const uint8_t *fwData, uint32_t fwLen) {
    if (!hw.loadFirmware(fwData, fwLen)) {
        return kIOReturnIOError;
    }
    hw.programDmaRingRegisters();
    hw.enableInterrupts();
    setProperty("RtwFirmwareLoaded", true);
    setProperty("RtwFirmwareVersion", static_cast<unsigned long long>(hw.firmwareVersion()), 16);
    setProperty("RtwRfReady", hw.isRfReady());
    return kIOReturnSuccess;
}

IOReturn RealtekWiFi::triggerScan() {
    if (!hw.isFirmwareLoaded()) return kIOReturnNotReady;
    wifi.startScan();
    if (scanTimer) {
        scanTimer->setTimeoutMS(120);
    }
    return kIOReturnSuccess;
}

IOReturn RealtekWiFi::connectNetwork(const rtw::RtwConnectInput &req) {
    if (!hw.isFirmwareLoaded()) return kIOReturnNotReady;
    return wifi.startConnect(req) ? kIOReturnSuccess : kIOReturnNotFound;
}

IOReturn RealtekWiFi::disconnectNetwork() {
    wifi.disconnect();
    syncLinkState();
    return kIOReturnSuccess;
}
