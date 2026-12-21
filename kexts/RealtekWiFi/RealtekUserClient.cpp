#include "RealtekUserClient.hpp"
#include <IOKit/IOLib.h>

#define super IOUserClient
OSDefineMetaClassAndStructors(RealtekUserClient, IOUserClient)

static const IOExternalMethodDispatch kDispatchTable[rtw::kRtwMethodCount] = {
    // kRtwMethodGetStatus
    {
        reinterpret_cast<IOExternalMethodAction>(&RealtekUserClient::sGetStatus),
        0, 0,
        0, sizeof(rtw::RtwStatusOutput)
    },
    // kRtwMethodTriggerScan
    {
        reinterpret_cast<IOExternalMethodAction>(&RealtekUserClient::sTriggerScan),
        0, 0,
        0, 0
    },
    // kRtwMethodConnect
    {
        reinterpret_cast<IOExternalMethodAction>(&RealtekUserClient::sConnect),
        0, sizeof(rtw::RtwConnectInput),
        0, 0
    },
    // kRtwMethodDisconnect
    {
        reinterpret_cast<IOExternalMethodAction>(&RealtekUserClient::sDisconnect),
        0, 0,
        0, 0
    },
    // kRtwMethodLoadFirmware
    {
        reinterpret_cast<IOExternalMethodAction>(&RealtekUserClient::sLoadFirmware),
        0, kIOUCVariableStructureSize,
        0, 0
    },
    // kRtwMethodGetScanResults
    {
        reinterpret_cast<IOExternalMethodAction>(&RealtekUserClient::sGetScanResults),
        0, 0,
        0, sizeof(rtw::RtwScanListOutput)
    },
};

bool RealtekUserClient::start(IOService *provider) {
    if (!super::start(provider)) return false;
    driver = OSDynamicCast(RealtekWiFi, provider);
    return driver != nullptr;
}

void RealtekUserClient::stop(IOService *provider) {
    driver = nullptr;
    super::stop(provider);
}

IOReturn RealtekUserClient::clientClose() {
    terminate();
    return kIOReturnSuccess;
}

IOReturn RealtekUserClient::externalMethod(uint32_t selector,
                                           IOExternalMethodArguments *arguments,
                                           IOExternalMethodDispatch *dispatch,
                                           OSObject *target,
                                           void *reference) {
    if (selector >= rtw::kRtwMethodCount) return kIOReturnUnsupported;
    dispatch = const_cast<IOExternalMethodDispatch *>(&kDispatchTable[selector]);
    target   = this;
    return super::externalMethod(selector, arguments, dispatch, target, reference);
}

IOReturn RealtekUserClient::sGetStatus(RealtekUserClient *target, void * /*ref*/, IOExternalMethodArguments *args) {
    if (!target || !target->driver || !args->structureOutput) return kIOReturnBadArgument;
    auto *out = reinterpret_cast<rtw::RtwStatusOutput *>(args->structureOutput);
    target->driver->fillStatus(*out);
    args->structureOutputSize = sizeof(rtw::RtwStatusOutput);
    return kIOReturnSuccess;
}

IOReturn RealtekUserClient::sTriggerScan(RealtekUserClient *target, void * /*ref*/, IOExternalMethodArguments * /*args*/) {
    if (!target || !target->driver) return kIOReturnNotReady;
    return target->driver->triggerScan();
}

IOReturn RealtekUserClient::sConnect(RealtekUserClient *target, void * /*ref*/, IOExternalMethodArguments *args) {
    if (!target || !target->driver || !args->structureInput) return kIOReturnBadArgument;
    const auto *req = reinterpret_cast<const rtw::RtwConnectInput *>(args->structureInput);
    return target->driver->connectNetwork(*req);
}

IOReturn RealtekUserClient::sDisconnect(RealtekUserClient *target, void * /*ref*/, IOExternalMethodArguments * /*args*/) {
    if (!target || !target->driver) return kIOReturnNotReady;
    return target->driver->disconnectNetwork();
}

IOReturn RealtekUserClient::sGetScanResults(RealtekUserClient *target, void * /*ref*/, IOExternalMethodArguments *args) {
    if (!target || !target->driver || !args->structureOutput) return kIOReturnBadArgument;
    auto *out = reinterpret_cast<rtw::RtwScanListOutput *>(args->structureOutput);
    target->driver->fillScanResults(*out);
    args->structureOutputSize = sizeof(rtw::RtwScanListOutput);
    return kIOReturnSuccess;
}

IOReturn RealtekUserClient::sLoadFirmware(RealtekUserClient *target, void * /*ref*/, IOExternalMethodArguments *args) {
    if (!target || !target->driver) return kIOReturnNotReady;

    if (args->structureInput && args->structureInputSize > 0) {
        return target->driver->loadFirmwareImage(
            reinterpret_cast<const uint8_t *>(args->structureInput),
            args->structureInputSize
        );
    }

    if (!args->structureInputDescriptor) return kIOReturnBadArgument;

    IOMemoryDescriptor *desc = args->structureInputDescriptor;
    const IOByteCount len = desc->getLength();
    if (len <= rtw::kFwHeaderSize || len > rtw::kFwMaxSize) return kIOReturnBadArgument;

    IOReturn kr = desc->prepare(kIODirectionOut);
    if (kr != kIOReturnSuccess) return kr;

    auto *buf = static_cast<uint8_t *>(IOMalloc(len));
    if (!buf) {
        desc->complete(kIODirectionOut);
        return kIOReturnNoMemory;
    }

    const IOByteCount copied = desc->readBytes(0, buf, len);
    desc->complete(kIODirectionOut);

    if (copied != len) {
        IOFree(buf, len);
        return kIOReturnIOError;
    }

    kr = target->driver->loadFirmwareImage(buf, static_cast<uint32_t>(len));
    IOFree(buf, len);
    return kr;
}
