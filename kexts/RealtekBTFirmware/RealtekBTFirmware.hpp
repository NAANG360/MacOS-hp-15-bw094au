#pragma once

#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/usb/IOUSBHostDevice.h>
#include <stdint.h>

namespace rtwbt {

// Realtek USB Bluetooth HCI Opcodes (from Linux btrtl.c)
constexpr uint16_t kHciOpReset            = 0x0C03;
constexpr uint16_t kHciOpReadLocalVersion = 0x1001;
constexpr uint16_t kHciOpRtlReadRomVer    = 0xFC6D;
constexpr uint16_t kHciOpRtlDownloadFw    = 0xFC20;
constexpr uint32_t kRtlFragMaxLen         = 252;
constexpr uint32_t kRtlMaxFwBytes         = 131072;

enum UserClientSelector : uint32_t {
    kBtMethodGetStatus    = 0,
    kBtMethodLoadFirmware = 1,
    kBtMethodCount        = 2,
};

struct BtStatusOutput {
    uint16_t vendorId;
    uint16_t productId;
    uint8_t  fwLoaded;
    uint8_t  romVersion;
    uint16_t lmpSubversion;
    uint32_t fragmentsSent;
};

} // namespace rtwbt

class RealtekBTFirmware : public IOService {
    OSDeclareDefaultStructors(RealtekBTFirmware)

public:
    IOService *probe(IOService *provider, SInt32 *score) override;
    bool       start(IOService *provider) override;
    void       stop(IOService *provider) override;

    void     fillStatus(rtwbt::BtStatusOutput &out) const;
    IOReturn uploadFirmwareBlob(const uint8_t *blob, uint32_t len);

private:
    IOUSBHostDevice *usbDevice {nullptr};
    uint16_t         vid {0};
    uint16_t         pid {0};
    bool             fwLoaded {false};
    uint8_t          romVersion {1};
    uint16_t         lmpSubversion {0x8723};
    uint32_t         fragmentsSent {0};

    IOReturn sendHciCommand(uint16_t opcode, const uint8_t *params, uint8_t paramLen);
    bool     parseEpatchAndConfig(const uint8_t *blob,
                                  uint32_t len,
                                  uint8_t **outPayload,
                                  uint32_t &outLen);
    bool     tryLoadEmbeddedFirmware();
};

class RealtekBTUserClient : public IOUserClient {
    OSDeclareDefaultStructors(RealtekBTUserClient)

public:
    bool     start(IOService *provider) override;
    void     stop(IOService *provider) override;
    IOReturn clientClose() override;
    IOReturn externalMethod(uint32_t selector,
                            IOExternalMethodArguments *arguments,
                            IOExternalMethodDispatch *dispatch,
                            OSObject *target,
                            void *reference) override;

    static IOReturn sGetStatus(RealtekBTUserClient *target, void *ref, IOExternalMethodArguments *args);
    static IOReturn sLoadFirmware(RealtekBTUserClient *target, void *ref, IOExternalMethodArguments *args);

private:
    RealtekBTFirmware *driver {nullptr};
};
