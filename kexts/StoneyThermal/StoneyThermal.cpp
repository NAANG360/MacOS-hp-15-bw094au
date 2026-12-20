#include "StoneyThermal.hpp"
#include <IOKit/IOLib.h>

#define super IOService
OSDefineMetaClassAndStructors(StoneyThermal, IOService)

bool StoneyThermal::start(IOService *provider) {
    if (!super::start(provider)) {
        return false;
    }

    pciDevice = OSDynamicCast(IOPCIDevice, provider);
    if (!pciDevice) {
        IOLog("StoneyThermal: provider is not an IOPCIDevice\n");
        return false;
    }

    workLoop = IOWorkLoop::workLoop();
    if (!workLoop) {
        IOLog("StoneyThermal: failed to allocate IOWorkLoop\n");
        return false;
    }

    pollTimer = IOTimerEventSource::timerEventSource(this, &StoneyThermal::onTimer);
    if (!pollTimer || workLoop->addEventSource(pollTimer) != kIOReturnSuccess) {
        IOLog("StoneyThermal: failed to initialize IOTimerEventSource\n");
        OSSafeReleaseNULL(pollTimer);
        OSSafeReleaseNULL(workLoop);
        return false;
    }

    IOLog("StoneyThermal: attached to AMD Family 15h M70h NB F3 (1022:15B3)\n");
    updateTemperature();
    pollTimer->setTimeoutMS(kPollIntervalMs);
    registerService();
    return true;
}

void StoneyThermal::stop(IOService *provider) {
    if (pollTimer) {
        pollTimer->cancelTimeout();
        if (workLoop) {
            workLoop->removeEventSource(pollTimer);
        }
        OSSafeReleaseNULL(pollTimer);
    }
    OSSafeReleaseNULL(workLoop);
    pciDevice = nullptr;
    super::stop(provider);
}

void StoneyThermal::updateTemperature() {
    if (!pciDevice) {
        return;
    }

    // AMD Family 15h Model 70h (Stoney Ridge) D18F3xA4 Reported Temperature Control Register
    // Bits [31:21] = CurTmp in 0.125 deg C increments (125 millidegrees per LSB).
    const UInt32 rawReg = pciDevice->configRead32(kRegReportedTemp);
    const UInt32 curTmpField = (rawReg >> 21) & 0x7FF;
    const UInt32 milliCelsius = curTmpField * 125;
    const UInt32 wholeCelsius = milliCelsius / 1000;

    setProperty("StoneyRawRegA4", static_cast<unsigned long long>(rawReg), 32);
    setProperty("StoneyTempMilliC", static_cast<unsigned long long>(milliCelsius), 32);
    setProperty("StoneyTempC", static_cast<unsigned long long>(wholeCelsius), 32);
}

void StoneyThermal::onTimer(OSObject *owner, IOTimerEventSource *sender) {
    auto *self = OSDynamicCast(StoneyThermal, owner);
    if (!self) {
        return;
    }
    self->updateTemperature();
    if (sender) {
        sender->setTimeoutMS(kPollIntervalMs);
    }
}
