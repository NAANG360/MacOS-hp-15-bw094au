#pragma once

#include <IOKit/IOInterruptEventSource.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/network/IOBasicOutputQueue.h>
#include <IOKit/network/IOEthernetController.h>
#include <IOKit/network/IOEthernetInterface.h>
#include <IOKit/pci/IOPCIDevice.h>
#include "Realtek80211.hpp"
#include "RealtekHardware.hpp"

class RealtekWiFi : public IOEthernetController {
    OSDeclareDefaultStructors(RealtekWiFi)

public:
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    void free() override;

    IOReturn enable(IONetworkInterface *netif) override;
    IOReturn disable(IONetworkInterface *netif) override;

    IOReturn getHardwareAddress(IOEthernetAddress *addrP) override;
    IOReturn setPromiscuousMode(bool active) override;
    IOReturn setMulticastMode(bool active) override;
    IOReturn setMulticastList(IOEthernetAddress *addrs, UInt32 count) override;
    IOReturn selectMedium(const IONetworkMedium *medium) override;
    IOReturn getMaxPacketSize(UInt32 *maxSize) const override;

    UInt32 outputPacket(mbuf_t m, void *param) override;
    IOOutputQueue *createOutputQueue() override;
    bool configureInterface(IONetworkInterface *netif) override;

    const OSString *newVendorString() const override;
    const OSString *newModelString() const override;

    // Control plane hooks called by RealtekUserClient
    void     fillStatus(rtw::RtwStatusOutput &out) const;
    void     fillScanResults(rtw::RtwScanListOutput &out) const;
    IOReturn triggerScan();
    IOReturn connectNetwork(const rtw::RtwConnectInput &req);
    IOReturn disconnectNetwork();
    IOReturn loadFirmwareImage(const uint8_t *fwData, uint32_t fwLen);

private:
    IOPCIDevice            *pciDevice {nullptr};
    IOEthernetInterface    *netIf {nullptr};
    IOInterruptEventSource *irqSource {nullptr};
    IOTimerEventSource     *scanTimer {nullptr};
    OSDictionary           *mediumDict {nullptr};
    RealtekHardware         hw;
    Realtek80211            wifi;
    IOEthernetAddress       macAddr {};
    bool                    interfaceUp {false};
    bool                    linkUp {false};
    uint32_t                irqCount {0};
    uint32_t                rxPackets {0};
    uint32_t                txPackets {0};

    bool setupMediumDictionary();
    void drainRxRing();
    void syncLinkState();
    static void handleInterrupt(OSObject *owner, IOInterruptEventSource *sender, int count);
    static void handleScanTimer(OSObject *owner, IOTimerEventSource *sender);
};
