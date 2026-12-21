#include "RealtekBTFirmware.hpp"
#include <IOKit/IOLib.h>

#if __has_include("rtl8723d_fw_embedded.h")
#include "rtl8723d_fw_embedded.h"
#define RTWBT_HAS_EMBEDDED_FW 1
#endif

#if __has_include("rtl8723d_config_embedded.h")
#include "rtl8723d_config_embedded.h"
#define RTWBT_HAS_EMBEDDED_CFG 1
#endif

#define super IOService
OSDefineMetaClassAndStructors(RealtekBTFirmware, IOService)

bool RealtekBTFirmware::start(IOService *provider) {
    if (!super::start(provider)) return false;

    usbDevice = OSDynamicCast(IOUSBHostDevice, provider);
    if (!usbDevice) return false;

    const StandardUSB::DeviceDescriptor *desc = usbDevice->getDeviceDescriptor();
    if (desc) {
        vid = desc->idVendor;
        pid = desc->idProduct;
    }

    setProperty("RtwBtVendorID", static_cast<unsigned long long>(vid), 16);
    setProperty("RtwBtProductID", static_cast<unsigned long long>(pid), 16);
    setProperty("RtwBtFirmwareLoaded", false);

    if (tryLoadEmbeddedFirmware()) {
        IOLog("RealtekBTFirmware: auto-loaded embedded firmware for %04X:%04X at boot\n", vid, pid);
    } else {
        IOLog("RealtekBTFirmware: attached to Realtek USB BT (%04X:%04X) — awaiting rtl8723d_fw upload\n",
              vid, pid);
    }

    registerService();
    return true;
}

void RealtekBTFirmware::stop(IOService *provider) {
    usbDevice = nullptr;
    super::stop(provider);
}

bool RealtekBTFirmware::tryLoadEmbeddedFirmware() {
#ifdef RTWBT_HAS_EMBEDDED_FW
    uint32_t totalLen = kEmbeddedRtl8723dBtFw_len;
#ifdef RTWBT_HAS_EMBEDDED_CFG
    totalLen += kEmbeddedRtl8723dBtCfg_len;
#endif
    if (totalLen == 0 || totalLen > rtwbt::kRtlMaxFwBytes) {
        return false;
    }
    auto *blob = static_cast<uint8_t *>(IOMalloc(totalLen));
    if (!blob) {
        return false;
    }
    memcpy(blob, kEmbeddedRtl8723dBtFw, kEmbeddedRtl8723dBtFw_len);
#ifdef RTWBT_HAS_EMBEDDED_CFG
    if (kEmbeddedRtl8723dBtCfg_len > 0) {
        memcpy(blob + kEmbeddedRtl8723dBtFw_len, kEmbeddedRtl8723dBtCfg, kEmbeddedRtl8723dBtCfg_len);
    }
#endif
    const IOReturn kr = uploadFirmwareBlob(blob, totalLen);
    IOFree(blob, totalLen);
    return kr == kIOReturnSuccess;
#else
    return false;
#endif
}

IOReturn RealtekBTFirmware::sendHciCommand(uint16_t opcode, const uint8_t *params, uint8_t paramLen) {
    if (!usbDevice) return kIOReturnNotReady;

    uint8_t pkt[260] {};
    pkt[0] = static_cast<uint8_t>(opcode & 0xFFu);
    pkt[1] = static_cast<uint8_t>((opcode >> 8) & 0xFFu);
    pkt[2] = paramLen;
    if (paramLen > 0 && params) {
        memcpy(pkt + 3, params, paramLen);
    }

    StandardUSB::DeviceRequest req {};
    req.bmRequestType = makeDeviceRequestbmRequestType(
        kRequestDirectionOut, kRequestTypeClass, kRequestRecipientDevice
    );
    req.bRequest = 0x00;
    req.wValue   = 0x0000;
    req.wIndex   = 0x0000;
    req.wLength  = static_cast<uint16_t>(3 + paramLen);

    uint32_t bytesTransferred = 0;
    return usbDevice->deviceRequest(this, req, pkt, bytesTransferred, 2000);
}

IOReturn RealtekBTFirmware::uploadFirmwareBlob(const uint8_t *blob, uint32_t len) {
    if (!usbDevice || !blob || len == 0 || len > rtwbt::kRtlMaxFwBytes) {
        return kIOReturnBadArgument;
    }

    if (!usbDevice->open(this)) {
        IOLog("RealtekBTFirmware: failed to open IOUSBHostDevice for firmware upload\n");
        return kIOReturnExclusiveAccess;
    }

    // Query ROM version (0xFC6D) before streaming firmware fragments
    sendHciCommand(rtwbt::kHciOpRtlReadRomVer, nullptr, 0);

    const uint32_t fragNum = (len + rtwbt::kRtlFragMaxLen - 1) / rtwbt::kRtlFragMaxLen;
    uint8_t cmdBuf[rtwbt::kRtlFragMaxLen + 1];
    IOReturn kr = kIOReturnSuccess;
    fragmentsSent = 0;

    for (uint32_t i = 0; i < fragNum; ++i) {
        const uint32_t off   = i * rtwbt::kRtlFragMaxLen;
        const uint32_t chunk = (len - off > rtwbt::kRtlFragMaxLen) ? rtwbt::kRtlFragMaxLen : (len - off);
        uint8_t idx = static_cast<uint8_t>(i & 0x7Fu);
        if (i == fragNum - 1) {
            idx |= 0x80u; // Final fragment marker (btrtl.c)
        }
        cmdBuf[0] = idx;
        memcpy(cmdBuf + 1, blob + off, chunk);

        kr = sendHciCommand(rtwbt::kHciOpRtlDownloadFw, cmdBuf, static_cast<uint8_t>(chunk + 1));
        if (kr != kIOReturnSuccess) {
            IOLog("RealtekBTFirmware: fragment %u/%u failed (0x%x)\n", i + 1, fragNum, kr);
            break;
        }
        fragmentsSent++;
        IOSleep(2);
    }

    // Issue HCI Reset (0x0C03) and release the USB handle so macOS bluetoothd (with BlueToolFixup)
    // can adopt the controller cleanly as a standard USB HCI device.
    if (kr == kIOReturnSuccess) {
        const IOReturn resetKr = sendHciCommand(rtwbt::kHciOpReset, nullptr, 0);
        if (resetKr != kIOReturnSuccess) {
            IOLog("RealtekBTFirmware: post-upload HCI Reset returned 0x%x (continuing handoff)\n", resetKr);
        }
        IOSleep(150);
    }

    usbDevice->close(this);

    if (kr == kIOReturnSuccess) {
        fwLoaded = true;
        setProperty("RtwBtFirmwareLoaded", true);
        IOLog("RealtekBTFirmware: uploaded %u bytes (%u fragments) to %04X:%04X and handed off via HCI Reset\n",
              len, fragmentsSent, vid, pid);
    }
    return kr;
}

void RealtekBTFirmware::fillStatus(rtwbt::BtStatusOutput &out) const {
    bzero(&out, sizeof(out));
    out.vendorId      = vid;
    out.productId     = pid;
    out.fwLoaded      = fwLoaded ? 1 : 0;
    out.romVersion    = romVersion;
    out.lmpSubversion = lmpSubversion;
    out.fragmentsSent = fragmentsSent;
}

// --- UserClient ---

#undef super
#define super IOUserClient
OSDefineMetaClassAndStructors(RealtekBTUserClient, IOUserClient)

static const IOExternalMethodDispatch kBtDispatch[rtwbt::kBtMethodCount] = {
    {
        reinterpret_cast<IOExternalMethodAction>(&RealtekBTUserClient::sGetStatus),
        0, 0,
        0, sizeof(rtwbt::BtStatusOutput)
    },
    {
        reinterpret_cast<IOExternalMethodAction>(&RealtekBTUserClient::sLoadFirmware),
        0, kIOUCVariableStructureSize,
        0, 0
    },
};

bool RealtekBTUserClient::start(IOService *provider) {
    if (!super::start(provider)) return false;
    driver = OSDynamicCast(RealtekBTFirmware, provider);
    return driver != nullptr;
}

void RealtekBTUserClient::stop(IOService *provider) {
    driver = nullptr;
    super::stop(provider);
}

IOReturn RealtekBTUserClient::clientClose() {
    terminate();
    return kIOReturnSuccess;
}

IOReturn RealtekBTUserClient::externalMethod(uint32_t selector,
                                             IOExternalMethodArguments *arguments,
                                             IOExternalMethodDispatch *dispatch,
                                             OSObject *target,
                                             void *reference) {
    if (selector >= rtwbt::kBtMethodCount) return kIOReturnUnsupported;
    dispatch = const_cast<IOExternalMethodDispatch *>(&kBtDispatch[selector]);
    target   = this;
    return super::externalMethod(selector, arguments, dispatch, target, reference);
}

IOReturn RealtekBTUserClient::sGetStatus(RealtekBTUserClient *target, void * /*ref*/, IOExternalMethodArguments *args) {
    if (!target || !target->driver || !args->structureOutput) return kIOReturnBadArgument;
    auto *out = reinterpret_cast<rtwbt::BtStatusOutput *>(args->structureOutput);
    target->driver->fillStatus(*out);
    args->structureOutputSize = sizeof(rtwbt::BtStatusOutput);
    return kIOReturnSuccess;
}

IOReturn RealtekBTUserClient::sLoadFirmware(RealtekBTUserClient *target, void * /*ref*/, IOExternalMethodArguments *args) {
    if (!target || !target->driver) return kIOReturnNotReady;
    if (args->structureInput && args->structureInputSize > 0) {
        return target->driver->uploadFirmwareBlob(
            reinterpret_cast<const uint8_t *>(args->structureInput),
            args->structureInputSize
        );
    }
    if (!args->structureInputDescriptor) return kIOReturnBadArgument;

    IOMemoryDescriptor *desc = args->structureInputDescriptor;
    const IOByteCount len = desc->getLength();
    if (len == 0 || len > rtwbt::kRtlMaxFwBytes) return kIOReturnBadArgument;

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
    kr = target->driver->uploadFirmwareBlob(buf, static_cast<uint32_t>(len));
    IOFree(buf, len);
    return kr;
}
