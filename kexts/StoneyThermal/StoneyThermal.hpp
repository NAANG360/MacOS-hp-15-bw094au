#pragma once

#include <IOKit/IOService.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/pci/IOPCIDevice.h>

class StoneyThermal : public IOService {
    OSDeclareDefaultStructors(StoneyThermal)

public:
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;

private:
    static constexpr UInt8 kRegReportedTemp = 0xA4;
    static constexpr UInt32 kPollIntervalMs = 2000;

    IOPCIDevice *pciDevice {nullptr};
    IOWorkLoop *workLoop {nullptr};
    IOTimerEventSource *pollTimer {nullptr};

    void updateTemperature();
    static void onTimer(OSObject *owner, IOTimerEventSource *sender);
};
