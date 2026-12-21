#pragma once

#include <IOKit/IOUserClient.h>
#include "RealtekWiFi.hpp"

class RealtekUserClient : public IOUserClient {
    OSDeclareDefaultStructors(RealtekUserClient)

public:
    bool     start(IOService *provider) override;
    void     stop(IOService *provider) override;
    IOReturn clientClose() override;
    IOReturn externalMethod(uint32_t selector,
                            IOExternalMethodArguments *arguments,
                            IOExternalMethodDispatch *dispatch,
                            OSObject *target,
                            void *reference) override;

    static IOReturn sGetStatus(RealtekUserClient *target, void *ref, IOExternalMethodArguments *args);
    static IOReturn sTriggerScan(RealtekUserClient *target, void *ref, IOExternalMethodArguments *args);
    static IOReturn sConnect(RealtekUserClient *target, void *ref, IOExternalMethodArguments *args);
    static IOReturn sDisconnect(RealtekUserClient *target, void *ref, IOExternalMethodArguments *args);
    static IOReturn sLoadFirmware(RealtekUserClient *target, void *ref, IOExternalMethodArguments *args);
    static IOReturn sGetScanResults(RealtekUserClient *target, void *ref, IOExternalMethodArguments *args);

private:
    RealtekWiFi *driver {nullptr};
};
