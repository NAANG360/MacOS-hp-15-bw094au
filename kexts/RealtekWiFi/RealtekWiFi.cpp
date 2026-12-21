#include "RealtekWiFi.hpp"
#include <IOKit/IOLib.h>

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

    // Milestone 2: power-on MAC, parse logical EFUSE map (real factory MAC + xtal), apply HP antenna quirk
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

    if (!setupMediumDictionary()) {
        wl->removeEventSource(irqSource);
        OSSafeReleaseNULL(irqSource);
        hw.release();
        return false;
    }

    if (!attachInterface(reinterpret_cast<IONetworkInterface **>(&netIf), true)) {
        IOLog("RealtekWiFi: attachInterface failed\n");
        wl->removeEventSource(irqSource);
        OSSafeReleaseNULL(irqSource);
        hw.release();
        return false;
    }

    registerService();
    return true;
}

void RealtekWiFi::stop(IOService *provider) {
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
    if (!mediumDict) {
        return false;
    }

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
    hw.programDmaRingRegisters();
    if (irqSource) {
        irqSource->enable();
    }
    hw.enableInterrupts();
    interfaceUp = true;

    setLinkStatus(kIONetworkLinkValid, getSelectedMedium(), 0);
    IOLog("RealtekWiFi: interface enabled (fwLoaded=%d, awaiting 802.11 association)\n",
          hw.isFirmwareLoaded() ? 1 : 0);
    return kIOReturnSuccess;
}

IOReturn RealtekWiFi::disable(IONetworkInterface * /*netif*/) {
    interfaceUp = false;
    linkUp      = false;
    hw.disableInterrupts();
    if (irqSource) {
        irqSource->disable();
    }
    setLinkStatus(kIONetworkLinkValid, nullptr, 0);
    return kIOReturnSuccess;
}

IOReturn RealtekWiFi::getHardwareAddress(IOEthernetAddress *addrP) {
    if (!addrP) {
        return kIOReturnBadArgument;
    }
    *addrP = macAddr;
    return kIOReturnSuccess;
}

IOReturn RealtekWiFi::setPromiscuousMode(bool /*active*/) {
    return kIOReturnSuccess;
}

IOReturn RealtekWiFi::setMulticastMode(bool /*active*/) {
    return kIOReturnSuccess;
}

IOReturn RealtekWiFi::setMulticastList(IOEthernetAddress * /*addrs*/, UInt32 /*count*/) {
    return kIOReturnSuccess;
}

IOReturn RealtekWiFi::selectMedium(const IONetworkMedium *medium) {
    if (!medium) {
        return kIOReturnBadArgument;
    }
    setSelectedMedium(medium);
    return kIOReturnSuccess;
}

IOReturn RealtekWiFi::getMaxPacketSize(UInt32 *maxSize) const {
    if (!maxSize) {
        return kIOReturnBadArgument;
    }
    *maxSize = kIOEthernetMaxPacketSize;
    return kIOReturnSuccess;
}

UInt32 RealtekWiFi::outputPacket(mbuf_t m, void * /*param*/) {
    if (!m) {
        return kIOReturnOutputDropped;
    }
    // Milestone 3 will encapsulate Ethernet II -> 802.11 data frames into txBeRing.
    freePacket(m);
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

void RealtekWiFi::handleInterrupt(OSObject *owner, IOInterruptEventSource * /*sender*/, int /*count*/) {
    auto *self = OSDynamicCast(RealtekWiFi, owner);
    if (!self) {
        return;
    }
    const uint32_t status = self->hw.ackInterrupts();
    if (status != 0) {
        self->irqCount++;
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
    memcpy(out.macAddress, macAddr.bytes, 6);
    out.sysCfg1        = hw.sysCfg1();
    out.irqCount       = irqCount;
    strlcpy(out.chipName, hw.chipSpec().name, sizeof(out.chipName));
}

IOReturn RealtekWiFi::loadFirmwareImage(const uint8_t *fwData, uint32_t fwLen) {
    if (!hw.loadFirmware(fwData, fwLen)) {
        return kIOReturnIOError;
    }
    setProperty("RtwFirmwareLoaded", true);
    setProperty("RtwFirmwareVersion", static_cast<unsigned long long>(hw.firmwareVersion()), 16);
    hw.applyAntennaSelection();
    return kIOReturnSuccess;
}

IOReturn RealtekWiFi::triggerScan() {
    IOLog("RealtekWiFi: scan requested (fwLoaded=%d, 802.11 management engine pending Milestone 3)\n",
          hw.isFirmwareLoaded() ? 1 : 0);
    return hw.isFirmwareLoaded() ? kIOReturnSuccess : kIOReturnNotReady;
}

IOReturn RealtekWiFi::connectNetwork(const rtw::RtwConnectInput &req) {
    IOLog("RealtekWiFi: connect requested for SSID '%s' (fwLoaded=%d)\n",
          req.ssid, hw.isFirmwareLoaded() ? 1 : 0);
    return hw.isFirmwareLoaded() ? kIOReturnSuccess : kIOReturnNotReady;
}

IOReturn RealtekWiFi::disconnectNetwork() {
    linkUp = false;
    setLinkStatus(kIONetworkLinkValid, getSelectedMedium(), 0);
    IOLog("RealtekWiFi: disconnected\n");
    return kIOReturnSuccess;
}
