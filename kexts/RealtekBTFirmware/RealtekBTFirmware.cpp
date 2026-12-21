#include "RealtekBTFirmware.hpp"
#include <IOKit/IOLib.h>
#include <libkern/OSByteOrder.h>

#if __has_include("rtl8723d_fw_embedded.h")
#include "rtl8723d_fw_embedded.h"
#define RTWBT_HAS_EMBEDDED_FW 1
#endif

#if __has_include("rtl8723d_config_embedded.h")
#include "rtl8723d_config_embedded.h"
#define RTWBT_HAS_EMBEDDED_CFG 1
#endif

// Once firmware has been uploaded and handed off via HCI Reset, yield 0BDA:B009
// so macOS's native IOBluetoothHostControllerUSBTransport + BlueToolFixup can attach.
static bool gRtlBtFirmwareHandedOff = false;

static inline uint16_t rdLE16(const uint8_t *p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

static inline uint32_t rdLE32(const uint8_t *p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

#define super IOService
OSDefineMetaClassAndStructors(RealtekBTFirmware, IOService)

IOService *RealtekBTFirmware::probe(IOService *provider, SInt32 *score) {
    if (gRtlBtFirmwareHandedOff) {
        return nullptr;
    }
    return super::probe(provider, score);
}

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
        IOLog("RealtekBTFirmware: auto-loaded embedded firmware for %04X:%04X; yielding to macOS Bluetooth\n",
              vid, pid);
        // Return false after setting gRtlBtFirmwareHandedOff so IOKit immediately
        // hands 0BDA:B009 to IOBluetoothHostControllerUSBTransport + BlueToolFixup.
        usbDevice = nullptr;
        return false;
    }

    IOLog("RealtekBTFirmware: attached to Realtek USB BT (%04X:%04X) — awaiting rtl8723d_fw upload\n",
          vid, pid);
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

bool RealtekBTFirmware::parseEpatchAndConfig(const uint8_t *blob,
                                             uint32_t len,
                                             uint8_t **outPayload,
                                             uint32_t &outLen) {
    *outPayload = nullptr;
    outLen = 0;
    if (!blob || len == 0 || len > rtwbt::kRtlMaxFwBytes) return false;

    static const uint8_t kEpatchMagic[8] = {'R','e','a','l','t','e','c','h'};
    static const uint8_t kCfgMagic[4]    = {0x55, 0xAB, 0x23, 0x87};

    // Locate optional appended rtl8723d_config.bin (starts with 0x55 0xAB 0x23 0x87)
    uint32_t fwLen  = len;
    const uint8_t *cfgPtr = nullptr;
    uint32_t cfgLen = 0;
    if (len > 16) {
        for (uint32_t off = 16; off + 4 <= len; ++off) {
            if (memcmp(blob + off, kCfgMagic, 4) == 0) {
                fwLen  = off;
                cfgPtr = blob + off;
                cfgLen = len - off;
                break;
            }
        }
    }

    // If not a Realtech EPATCH container, pass raw bytes through directly
    if (fwLen < 14 || memcmp(blob, kEpatchMagic, 8) != 0) {
        auto *raw = static_cast<uint8_t *>(IOMalloc(len));
        if (!raw) return false;
        memcpy(raw, blob, len);
        *outPayload = raw;
        outLen = len;
        return true;
    }

    const uint32_t fwVersion  = rdLE32(blob + 8);
    const uint16_t numPatches = rdLE16(blob + 12);
    const uint32_t tableEnd   = 14u + static_cast<uint32_t>(numPatches) * 8u;
    if (numPatches == 0 || tableEnd > fwLen) {
        IOLog("RealtekBTFirmware: invalid EPATCH table (numPatches=%u fwLen=%u)\n", numPatches, fwLen);
        return false;
    }

    const uint8_t *chipIdTable = blob + 14;
    const uint8_t *lenTable    = blob + 14 + static_cast<uint32_t>(numPatches) * 2u;
    const uint8_t *offTable    = blob + 14 + static_cast<uint32_t>(numPatches) * 4u;

    // Match chip_id == romVersion + 1 (per Linux btrtl.c), or fall back to first valid entry
    const uint16_t targetChipId = static_cast<uint16_t>(romVersion + 1);
    uint16_t chosenLen = 0;
    uint32_t chosenOff = 0;
    bool found = false;

    for (uint16_t i = 0; i < numPatches; ++i) {
        const uint16_t cid = rdLE16(chipIdTable + i * 2u);
        const uint16_t plen = rdLE16(lenTable + i * 2u);
        const uint32_t poff = rdLE32(offTable + i * 4u);
        if (plen >= 4 && poff + plen <= fwLen) {
            if (cid == targetChipId) {
                chosenLen = plen;
                chosenOff = poff;
                found = true;
                break;
            }
            if (!found) {
                chosenLen = plen;
                chosenOff = poff;
                found = true;
            }
        }
    }

    if (!found || chosenLen < 4 || chosenOff + chosenLen > fwLen) {
        IOLog("RealtekBTFirmware: no valid EPATCH entry found for romVersion=%u\n", romVersion);
        return false;
    }

    const uint32_t total = static_cast<uint32_t>(chosenLen) + cfgLen;
    auto *payload = static_cast<uint8_t *>(IOMalloc(total));
    if (!payload) return false;

    memcpy(payload, blob + chosenOff, chosenLen);
    // Realtek btrtl.c: overwrite the last 4 bytes of the patch with fw_version (LE)
    payload[chosenLen - 4] = static_cast<uint8_t>(fwVersion & 0xFFu);
    payload[chosenLen - 3] = static_cast<uint8_t>((fwVersion >> 8) & 0xFFu);
    payload[chosenLen - 2] = static_cast<uint8_t>((fwVersion >> 16) & 0xFFu);
    payload[chosenLen - 1] = static_cast<uint8_t>((fwVersion >> 24) & 0xFFu);

    if (cfgPtr && cfgLen > 0) {
        memcpy(payload + chosenLen, cfgPtr, cfgLen);
    }

    IOLog("RealtekBTFirmware: parsed EPATCH fwVer=0x%08X patch=%u bytes + cfg=%u bytes\n",
          fwVersion, chosenLen, cfgLen);

    *outPayload = payload;
    outLen = total;
    return true;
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

    uint8_t *payload = nullptr;
    uint32_t payloadLen = 0;
    if (!parseEpatchAndConfig(blob, len, &payload, payloadLen)) {
        return kIOReturnBadArgument;
    }

    if (!usbDevice->open(this)) {
        IOFree(payload, payloadLen);
        IOLog("RealtekBTFirmware: failed to open IOUSBHostDevice for firmware upload\n");
        return kIOReturnExclusiveAccess;
    }

    // Query ROM version (0xFC6D) before streaming firmware fragments
    sendHciCommand(rtwbt::kHciOpRtlReadRomVer, nullptr, 0);

    const uint32_t fragNum = (payloadLen + rtwbt::kRtlFragMaxLen - 1) / rtwbt::kRtlFragMaxLen;
    uint8_t cmdBuf[rtwbt::kRtlFragMaxLen + 1];
    IOReturn kr = kIOReturnSuccess;
    fragmentsSent = 0;

    for (uint32_t i = 0; i < fragNum; ++i) {
        const uint32_t off   = i * rtwbt::kRtlFragMaxLen;
        const uint32_t chunk = (payloadLen - off > rtwbt::kRtlFragMaxLen)
                                   ? rtwbt::kRtlFragMaxLen
                                   : (payloadLen - off);
        uint8_t idx = static_cast<uint8_t>(i & 0x7Fu);
        if (i == fragNum - 1) {
            idx |= 0x80u; // Final fragment marker (btrtl.c)
        }
        cmdBuf[0] = idx;
        memcpy(cmdBuf + 1, payload + off, chunk);

        kr = sendHciCommand(rtwbt::kHciOpRtlDownloadFw, cmdBuf, static_cast<uint8_t>(chunk + 1));
        if (kr != kIOReturnSuccess) {
            IOLog("RealtekBTFirmware: fragment %u/%u failed (0x%x)\n", i + 1, fragNum, kr);
            break;
        }
        fragmentsSent++;
        IOSleep(2);
    }

    IOFree(payload, payloadLen);

    if (kr == kIOReturnSuccess) {
        const IOReturn resetKr = sendHciCommand(rtwbt::kHciOpReset, nullptr, 0);
        if (resetKr != kIOReturnSuccess) {
            IOLog("RealtekBTFirmware: post-upload HCI Reset returned 0x%x (continuing handoff)\n", resetKr);
        }
        IOSleep(150);
    }

    IOUSBHostDevice *devToRematch = usbDevice;
    usbDevice->close(this);

    if (kr == kIOReturnSuccess) {
        fwLoaded = true;
        gRtlBtFirmwareHandedOff = true;
        setProperty("RtwBtFirmwareLoaded", true);
        IOLog("RealtekBTFirmware: uploaded %u bytes (%u fragments) to %04X:%04X — detaching for macOS Bluetooth handoff\n",
              payloadLen, fragmentsSent, vid, pid);
        // Release our match on 0BDA:B009 and ask IOKit to re-match the USB device
        // so IOBluetoothHostControllerUSBTransport + BlueToolFixup adopts it.
        if (devToRematch) {
            terminate(kIOServiceRequired);
            devToRematch->registerService();
        }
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
