#include "Realtek80211.hpp"
#include "RealtekHardware.hpp"
#include <IOKit/IOLib.h>
#include <libkern/OSByteOrder.h>

static const uint8_t kBroadcastMac[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
static const uint8_t kLlcSnapHdr[6]   = { 0xAA, 0xAA, 0x03, 0x00, 0x00, 0x00 };

// Standard AES S-Box for CCMP-128
static const uint8_t kAesSbox[256] = {
    0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
    0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
    0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
    0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
    0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
    0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
    0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
    0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
    0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
    0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
    0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
    0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
    0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
    0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
    0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
    0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16
};

static inline uint32_t rol32(uint32_t v, uint32_t b) { return (v << b) | (v >> (32 - b)); }
static inline uint8_t xtime(uint8_t x) { return static_cast<uint8_t>((x << 1) ^ ((x & 0x80) ? 0x1B : 0x00)); }

void Realtek80211::init(RealtekHardware *hardware, const uint8_t staMac[6]) {
    hw = hardware;
    memcpy(myMac, staMac, 6);
    connState   = rtw::ConnState::Idle;
    scanCount   = 0;
    scanChanIdx = 0;
    useCcmp     = false;
    txPn        = 1;
    bzero(scanCache, sizeof(scanCache));
    bzero(targetBssid, sizeof(targetBssid));
    bzero(targetSsid, sizeof(targetSsid));
}

void Realtek80211::startScan() {
    if (!hw || !hw->isFirmwareLoaded()) return;
    scanCount   = 0;
    scanChanIdx = 1;
    bzero(scanCache, sizeof(scanCache));
    connState = rtw::ConnState::Scanning;
    hw->setChannel(1);
    sendProbeRequest(1);
}

void Realtek80211::stepScanChannel() {
    if (connState != rtw::ConnState::Scanning || !hw) return;
    scanChanIdx++;
    if (scanChanIdx > 13) {
        connState = rtw::ConnState::Idle;
        IOLog("RealtekWiFi: scan complete (%u networks discovered)\n", scanCount);
        return;
    }
    hw->setChannel(scanChanIdx);
    sendProbeRequest(scanChanIdx);
}

void Realtek80211::fillScanList(rtw::RtwScanListOutput &out) const {
    bzero(&out, sizeof(out));
    out.count = scanCount;
    for (uint32_t i = 0; i < scanCount && i < rtw::kMaxScanResults; ++i) {
        out.entries[i] = scanCache[i];
    }
}

bool Realtek80211::startConnect(const rtw::RtwConnectInput &req) {
    if (!hw || !hw->isFirmwareLoaded()) return false;

    const rtw::RtwScanEntry *found = nullptr;
    for (uint32_t i = 0; i < scanCount; ++i) {
        if (strcmp(scanCache[i].ssid, req.ssid) == 0) {
            found = &scanCache[i];
            break;
        }
    }
    if (!found) {
        IOLog("RealtekWiFi: SSID '%s' not in scan cache — run 'rtwctl scan' first\n", req.ssid);
        return false;
    }

    memcpy(targetBssid, found->bssid, 6);
    targetChannel  = found->channel ? found->channel : 1;
    targetSecurity = found->security;
    strlcpy(targetSsid, req.ssid, sizeof(targetSsid));
    strlcpy(passphrase, req.passphrase, sizeof(passphrase));
    useCcmp = false;
    txPn    = 1;

    if (targetSecurity == 2 && passphrase[0] != '\0') {
        pbkdf2Sha1(passphrase, targetSsid, pmk);
        // Generate deterministic-seeded SNonce using mach absolute time
        uint64_t t = 0;
        clock_get_uptime(&t);
        for (uint32_t i = 0; i < 32; ++i) {
            sNonce[i] = static_cast<uint8_t>((t >> ((i % 8) * 8)) ^ (myMac[i % 6] + i * 37));
        }
    }

    hw->setChannel(targetChannel);
    hw->setBssid(targetBssid, false);
    connState = rtw::ConnState::Authenticating;
    sendAuthRequest();
    IOLog("RealtekWiFi: connecting to '%s' (ch=%u sec=%u)\n", targetSsid, targetChannel, targetSecurity);
    return true;
}

void Realtek80211::disconnect() {
    if (connState >= rtw::ConnState::Authenticating) {
        sendDeauth();
    }
    connState = rtw::ConnState::Idle;
    useCcmp   = false;
    bzero(targetBssid, sizeof(targetBssid));
    bzero(targetSsid, sizeof(targetSsid));
    if (hw) {
        hw->setBssid(targetBssid, false);
    }
}

void Realtek80211::sendProbeRequest(uint8_t channel) {
    uint8_t frame[64] {};
    uint32_t pos = 0;
    // Frame Control: Probe Request (type=0, subtype=4 -> 0x0040)
    frame[pos++] = 0x40; frame[pos++] = 0x00;
    frame[pos++] = 0x00; frame[pos++] = 0x00; // Duration
    memcpy(frame + pos, kBroadcastMac, 6); pos += 6; // DA
    memcpy(frame + pos, myMac, 6);         pos += 6; // SA
    memcpy(frame + pos, kBroadcastMac, 6); pos += 6; // BSSID
    uint16_t sc = static_cast<uint16_t>((seqCtrl++ & 0x0FFFu) << 4);
    frame[pos++] = sc & 0xFF; frame[pos++] = (sc >> 8) & 0xFF;

    // IE: Wildcard SSID (len 0)
    frame[pos++] = 0x00; frame[pos++] = 0x00;
    // IE: Supported Rates (1, 2, 5.5, 11, 6, 12, 24, 54 Mbps)
    const uint8_t rates[] = { 0x82, 0x84, 0x8B, 0x96, 0x0C, 0x18, 0x30, 0x6C };
    frame[pos++] = 0x01; frame[pos++] = sizeof(rates);
    memcpy(frame + pos, rates, sizeof(rates)); pos += sizeof(rates);
    // IE: DS Parameter Set (Channel)
    frame[pos++] = 0x03; frame[pos++] = 0x01; frame[pos++] = channel;

    hw->submitTxFrame(true, frame, pos, 0x00);
}

void Realtek80211::sendAuthRequest() {
    uint8_t frame[48] {};
    uint32_t pos = 0;
    frame[pos++] = 0xB0; frame[pos++] = 0x00; // Auth
    frame[pos++] = 0x3A; frame[pos++] = 0x01; // Duration
    memcpy(frame + pos, targetBssid, 6); pos += 6;
    memcpy(frame + pos, myMac, 6);       pos += 6;
    memcpy(frame + pos, targetBssid, 6); pos += 6;
    uint16_t sc = static_cast<uint16_t>((seqCtrl++ & 0x0FFFu) << 4);
    frame[pos++] = sc & 0xFF; frame[pos++] = (sc >> 8) & 0xFF;
    // Open System (0), Seq 1, Status 0
    frame[pos++] = 0x00; frame[pos++] = 0x00;
    frame[pos++] = 0x01; frame[pos++] = 0x00;
    frame[pos++] = 0x00; frame[pos++] = 0x00;

    hw->submitTxFrame(true, frame, pos, 0x00);
}

void Realtek80211::sendAssocRequest() {
    uint8_t frame[160] {};
    uint32_t pos = 0;
    frame[pos++] = 0x00; frame[pos++] = 0x00; // Assoc Request
    frame[pos++] = 0x3A; frame[pos++] = 0x01;
    memcpy(frame + pos, targetBssid, 6); pos += 6;
    memcpy(frame + pos, myMac, 6);       pos += 6;
    memcpy(frame + pos, targetBssid, 6); pos += 6;
    uint16_t sc = static_cast<uint16_t>((seqCtrl++ & 0x0FFFu) << 4);
    frame[pos++] = sc & 0xFF; frame[pos++] = (sc >> 8) & 0xFF;

    // Capability Info (ESS | Short Preamble | Privacy if WPA2) + Listen Interval
    uint16_t cap = 0x0421u | (targetSecurity ? 0x0010u : 0x0000u);
    frame[pos++] = cap & 0xFF; frame[pos++] = (cap >> 8) & 0xFF;
    frame[pos++] = 0x0A; frame[pos++] = 0x00;

    // SSID IE
    const uint8_t ssidLen = static_cast<uint8_t>(strlen(targetSsid));
    frame[pos++] = 0x00; frame[pos++] = ssidLen;
    memcpy(frame + pos, targetSsid, ssidLen); pos += ssidLen;

    // Supported Rates IE
    const uint8_t rates[] = { 0x82, 0x84, 0x8B, 0x96, 0x0C, 0x18, 0x30, 0x6C };
    frame[pos++] = 0x01; frame[pos++] = sizeof(rates);
    memcpy(frame + pos, rates, sizeof(rates)); pos += sizeof(rates);

    // RSN IE (WPA2-PSK CCMP) if secured
    if (targetSecurity == 2) {
        static const uint8_t kRsnIe[] = {
            0x30, 0x14, 0x01, 0x00,
            0x00, 0x0F, 0xAC, 0x04, // Group: CCMP
            0x01, 0x00, 0x00, 0x0F, 0xAC, 0x04, // Pairwise: CCMP
            0x01, 0x00, 0x00, 0x0F, 0xAC, 0x02, // AKM: PSK
            0x00, 0x00
        };
        memcpy(frame + pos, kRsnIe, sizeof(kRsnIe));
        pos += sizeof(kRsnIe);
    }

    hw->submitTxFrame(true, frame, pos, 0x00);
}

void Realtek80211::sendDeauth() {
    uint8_t frame[32] {};
    uint32_t pos = 0;
    frame[pos++] = 0xC0; frame[pos++] = 0x00; // Deauth
    frame[pos++] = 0x00; frame[pos++] = 0x00;
    memcpy(frame + pos, targetBssid, 6); pos += 6;
    memcpy(frame + pos, myMac, 6);       pos += 6;
    memcpy(frame + pos, targetBssid, 6); pos += 6;
    uint16_t sc = static_cast<uint16_t>((seqCtrl++ & 0x0FFFu) << 4);
    frame[pos++] = sc & 0xFF; frame[pos++] = (sc >> 8) & 0xFF;
    frame[pos++] = 0x03; frame[pos++] = 0x00; // Reason: STA leaving
    hw->submitTxFrame(true, frame, pos, 0x00);
}

void Realtek80211::handleBeaconOrProbeResp(const uint8_t *frame, uint32_t len, int8_t rssi) {
    if (len < 36) return;
    const uint8_t *bssid = frame + 16;
    uint16_t capInfo = static_cast<uint16_t>(frame[34] | (frame[35] << 8));

    char ssid[33] {};
    uint8_t ssidLen = 0;
    uint8_t chan    = hw ? hw->currentChannel() : 1;
    uint8_t sec     = (capInfo & 0x0010u) ? 1 : 0;

    uint32_t pos = 36;
    while (pos + 2 <= len) {
        const uint8_t ieId  = frame[pos];
        const uint8_t ieLen = frame[pos + 1];
        if (pos + 2 + ieLen > len) break;
        const uint8_t *ieData = frame + pos + 2;

        if (ieId == 0x00 && ieLen > 0 && ieLen <= 32) {
            memcpy(ssid, ieData, ieLen);
            ssid[ieLen] = '\0';
            ssidLen = ieLen;
        } else if (ieId == 0x03 && ieLen == 1) {
            chan = ieData[0];
        } else if (ieId == 0x30) {
            sec = 2; // RSN / WPA2
        }
        pos += 2 + ieLen;
    }

    if (ssidLen == 0) return;

    for (uint32_t i = 0; i < scanCount; ++i) {
        if (memcmp(scanCache[i].bssid, bssid, 6) == 0) {
            scanCache[i].rssi     = rssi;
            scanCache[i].channel  = chan;
            scanCache[i].security = sec;
            return;
        }
    }

    if (scanCount < rtw::kMaxScanResults) {
        rtw::RtwScanEntry &e = scanCache[scanCount++];
        memcpy(e.bssid, bssid, 6);
        e.channel  = chan;
        e.rssi     = rssi;
        e.security = sec;
        e.ssidLen  = ssidLen;
        strlcpy(e.ssid, ssid, sizeof(e.ssid));
    }
}

void Realtek80211::handleAuthResp(const uint8_t *frame, uint32_t len) {
    if (connState != rtw::ConnState::Authenticating || len < 30) return;
    if (memcmp(frame + 16, targetBssid, 6) != 0) return;
    uint16_t status = static_cast<uint16_t>(frame[28] | (frame[29] << 8));
    if (status == 0) {
        connState = rtw::ConnState::Associating;
        sendAssocRequest();
    } else {
        IOLog("RealtekWiFi: auth rejected (status=%u)\n", status);
        connState = rtw::ConnState::Idle;
    }
}

void Realtek80211::handleAssocResp(const uint8_t *frame, uint32_t len) {
    if (connState != rtw::ConnState::Associating || len < 30) return;
    if (memcmp(frame + 16, targetBssid, 6) != 0) return;
    uint16_t status = static_cast<uint16_t>(frame[26] | (frame[27] << 8));
    if (status != 0) {
        IOLog("RealtekWiFi: assoc rejected (status=%u)\n", status);
        connState = rtw::ConnState::Idle;
        return;
    }
    assocId = static_cast<uint16_t>((frame[28] | (frame[29] << 8)) & 0x3FFFu);
    hw->setBssid(targetBssid, true);

    if (targetSecurity == 2) {
        connState = rtw::ConnState::FourWayHandshake;
        IOLog("RealtekWiFi: associated (AID=%u), awaiting WPA2 4-way handshake\n", assocId);
    } else {
        connState = rtw::ConnState::Connected;
        IOLog("RealtekWiFi: connected to open network '%s' (AID=%u)\n", targetSsid, assocId);
    }
}

void Realtek80211::handleEapolKey(const uint8_t *eapol, uint32_t len) {
    if (connState != rtw::ConnState::FourWayHandshake || len < 99) return;
    const uint16_t keyInfo = static_cast<uint16_t>((eapol[5] << 8) | eapol[6]);
    const bool hasMic      = (keyInfo & 0x0100u) != 0;
    const bool hasAck      = (keyInfo & 0x0080u) != 0;
    const bool isInstall   = (keyInfo & 0x0040u) != 0;

    // Message 1/4: Ack=1, MIC=0
    if (hasAck && !hasMic) {
        memcpy(aNonce, eapol + 17, 32);
        prf384(pmk, myMac, targetBssid, sNonce, aNonce, ptk);

        // Build EAPOL Message 2/4
        static const uint8_t kRsnIe[] = {
            0x30, 0x14, 0x01, 0x00,
            0x00, 0x0F, 0xAC, 0x04,
            0x01, 0x00, 0x00, 0x0F, 0xAC, 0x04,
            0x01, 0x00, 0x00, 0x0F, 0xAC, 0x02,
            0x00, 0x00
        };
        uint8_t msg2[128] {};
        const uint16_t bodyLen = static_cast<uint16_t>(95 + sizeof(kRsnIe));
        msg2[0] = 0x01; msg2[1] = 0x03; // 802.1X v1, EAPOL-Key
        msg2[2] = (bodyLen >> 8) & 0xFF; msg2[3] = bodyLen & 0xFF;
        msg2[4] = 0x02; // RSN Key Descriptor
        msg2[5] = 0x01; msg2[6] = 0x0A; // KeyInfo: Pairwise | MIC | HMAC-SHA1-128
        msg2[7] = 0x00; msg2[8] = 0x10; // Key Length: 16
        memcpy(msg2 + 9, eapol + 9, 8); // Replay Counter
        memcpy(msg2 + 17, sNonce, 32);
        msg2[97] = 0x00; msg2[98] = sizeof(kRsnIe);
        memcpy(msg2 + 99, kRsnIe, sizeof(kRsnIe));

        uint8_t mic[20] {};
        hmacSha1(ptk, 16, msg2, 4 + bodyLen, mic);
        memcpy(msg2 + 81, mic, 16);

        // Wrap in Ethernet II frame (0x888E) and send unencrypted
        uint8_t eth[160] {};
        memcpy(eth, targetBssid, 6);
        memcpy(eth + 6, myMac, 6);
        eth[12] = 0x88; eth[13] = 0x8E;
        memcpy(eth + 14, msg2, 4 + bodyLen);
        transmitEthernet(eth, 14 + 4 + bodyLen);
        IOLog("RealtekWiFi: WPA2 4-way handshake M1->M2 sent\n");
    } else if (hasAck && hasMic && isInstall) {
        // Message 3/4: send Message 4/4 and enable CCMP
        uint8_t msg4[99] {};
        msg4[0] = 0x01; msg4[1] = 0x03;
        msg4[2] = 0x00; msg4[3] = 95;
        msg4[4] = 0x02;
        msg4[5] = 0x03; msg4[6] = 0x0A; // Pairwise | MIC | Secure
        memcpy(msg4 + 9, eapol + 9, 8); // Replay Counter

        uint8_t mic[20] {};
        hmacSha1(ptk, 16, msg4, 99, mic);
        memcpy(msg4 + 81, mic, 16);

        uint8_t eth[128] {};
        memcpy(eth, targetBssid, 6);
        memcpy(eth + 6, myMac, 6);
        eth[12] = 0x88; eth[13] = 0x8E;
        memcpy(eth + 14, msg4, 99);
        transmitEthernet(eth, 14 + 99);

        useCcmp   = true;
        connState = rtw::ConnState::Connected;
        IOLog("RealtekWiFi: WPA2 4-way handshake complete — CCMP-128 link UP!\n");
    }
}

bool Realtek80211::processRx80211(const uint8_t *frame, uint32_t len, int8_t rssi,
                                  uint8_t *outEthBuf, uint32_t maxEthLen, uint32_t &outEthLen) {
    outEthLen = 0;
    if (!frame || len < 24) return false;

    const uint8_t fc0     = frame[0];
    const uint8_t fc1     = frame[1];
    const uint8_t fType   = (fc0 >> 2) & 0x03u;
    const uint8_t subtype = (fc0 >> 4) & 0x0Fu;

    if (fType == 0) {
        // Management frames
        if (subtype == 0x08 || subtype == 0x05) {
            handleBeaconOrProbeResp(frame, len, rssi);
        } else if (subtype == 0x0B) {
            handleAuthResp(frame, len);
        } else if (subtype == 0x01) {
            handleAssocResp(frame, len);
        } else if (subtype == 0x0C && memcmp(frame + 16, targetBssid, 6) == 0) {
            IOLog("RealtekWiFi: received Deauth from AP\n");
            connState = rtw::ConnState::Idle;
            useCcmp   = false;
        }
        return false;
    }

    if (fType == 2 && (fc1 & 0x02u)) {
        // Data frame with FromDS=1: Addr1=DA, Addr2=BSSID, Addr3=SA
        if (memcmp(frame + 10, targetBssid, 6) != 0) return false;

        uint32_t hdrLen = (subtype & 0x08u) ? 26u : 24u;
        if (len <= hdrLen + 8) return false;

        uint8_t plainBuf[1600] {};
        const uint8_t *llc    = frame + hdrLen;
        uint32_t       llcLen = len - hdrLen;

        if ((fc1 & 0x40u) != 0) {
            if (!useCcmp) return false;
            if (!ccmpDecrypt(ptk + 32, frame, hdrLen, llc, llcLen, plainBuf, llcLen)) {
                return false;
            }
            llc = plainBuf;
        }

        if (llcLen < 8 || memcmp(llc, kLlcSnapHdr, 6) != 0) return false;
        const uint16_t etherType = static_cast<uint16_t>((llc[6] << 8) | llc[7]);
        const uint8_t *payload   = llc + 8;
        const uint32_t payLen    = llcLen - 8;

        if (etherType == 0x888E) {
            handleEapolKey(payload, payLen);
            return false;
        }

        if (connState != rtw::ConnState::Connected) return false;
        if (14 + payLen > maxEthLen) return false;

        memcpy(outEthBuf,      frame + 4,  6); // DA
        memcpy(outEthBuf + 6,  frame + 16, 6); // SA
        outEthBuf[12] = llc[6];
        outEthBuf[13] = llc[7];
        memcpy(outEthBuf + 14, payload, payLen);
        outEthLen = 14 + payLen;
        return true;
    }

    return false;
}

bool Realtek80211::transmitEthernet(const uint8_t *ethFrame, uint32_t ethLen) {
    if (!hw || !ethFrame || ethLen < 14 || ethLen > 1520) return false;
    const uint16_t etherType = static_cast<uint16_t>((ethFrame[12] << 8) | ethFrame[13]);
    const bool isEapol = (etherType == 0x888E);
    if (!isEapol && connState != rtw::ConnState::Connected) return false;

    uint8_t hdr[24] {};
    hdr[0] = 0x08; // Data
    hdr[1] = 0x01 | ((!isEapol && useCcmp) ? 0x40 : 0x00); // ToDS=1, Protected if CCMP
    memcpy(hdr + 4,  targetBssid, 6); // Addr1 = BSSID
    memcpy(hdr + 10, myMac,       6); // Addr2 = SA
    memcpy(hdr + 16, ethFrame,    6); // Addr3 = DA
    uint16_t sc = static_cast<uint16_t>((seqCtrl++ & 0x0FFFu) << 4);
    hdr[22] = sc & 0xFF; hdr[23] = (sc >> 8) & 0xFF;

    uint8_t llcPayload[1540] {};
    memcpy(llcPayload, kLlcSnapHdr, 6);
    llcPayload[6] = ethFrame[12];
    llcPayload[7] = ethFrame[13];
    const uint32_t dataLen = ethLen - 14;
    memcpy(llcPayload + 8, ethFrame + 14, dataLen);
    const uint32_t llcLen = 8 + dataLen;

    uint8_t out80211[1600] {};
    memcpy(out80211, hdr, 24);
    uint32_t bodyLen = 0;

    if (!isEapol && useCcmp) {
        if (!ccmpEncrypt(ptk + 32, hdr, 24, txPn++, llcPayload, llcLen, out80211 + 24, bodyLen)) {
            return false;
        }
    } else {
        memcpy(out80211 + 24, llcPayload, llcLen);
        bodyLen = llcLen;
    }

    return hw->submitTxFrame(false, out80211, 24 + bodyLen, isEapol ? 0x00 : 0x0B);
}

// --- Self-contained kernel crypto (SHA-1, HMAC-SHA1, PBKDF2, PRF-384, AES-128 CCMP) ---

void Realtek80211::sha1(const uint8_t *data, uint32_t len, uint8_t out20[20]) {
    uint32_t h0 = 0x67452301, h1 = 0xEFCDAB89, h2 = 0x98BADCFE, h3 = 0x10325476, h4 = 0xC3D2E1F0;
    const uint64_t bitLen = static_cast<uint64_t>(len) * 8ULL;
    const uint32_t total  = ((len + 9 + 63) / 64) * 64;
    uint8_t block[64];

    for (uint32_t off = 0; off < total; off += 64) {
        bzero(block, 64);
        for (uint32_t i = 0; i < 64; ++i) {
            const uint32_t idx = off + i;
            if (idx < len) block[i] = data[idx];
            else if (idx == len) block[i] = 0x80;
            else if (idx >= total - 8) block[i] = static_cast<uint8_t>((bitLen >> ((total - 1 - idx) * 8)) & 0xFF);
        }
        uint32_t w[80];
        for (uint32_t i = 0; i < 16; ++i) {
            w[i] = (static_cast<uint32_t>(block[i * 4]) << 24) |
                   (static_cast<uint32_t>(block[i * 4 + 1]) << 16) |
                   (static_cast<uint32_t>(block[i * 4 + 2]) << 8) |
                   static_cast<uint32_t>(block[i * 4 + 3]);
        }
        for (uint32_t i = 16; i < 80; ++i) w[i] = rol32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);

        uint32_t a = h0, b = h1, c = h2, d = h3, e = h4;
        for (uint32_t i = 0; i < 80; ++i) {
            uint32_t f, k;
            if (i < 20)      { f = (b & c) | ((~b) & d); k = 0x5A827999; }
            else if (i < 40) { f = b ^ c ^ d;            k = 0x6ED9EBA1; }
            else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
            else             { f = b ^ c ^ d;            k = 0xCA62C1D6; }
            uint32_t tmp = rol32(a, 5) + f + e + k + w[i];
            e = d; d = c; c = rol32(b, 30); b = a; a = tmp;
        }
        h0 += a; h1 += b; h2 += c; h3 += d; h4 += e;
    }

    const uint32_t hs[5] = { h0, h1, h2, h3, h4 };
    for (uint32_t i = 0; i < 5; ++i) {
        out20[i * 4]     = (hs[i] >> 24) & 0xFF;
        out20[i * 4 + 1] = (hs[i] >> 16) & 0xFF;
        out20[i * 4 + 2] = (hs[i] >> 8) & 0xFF;
        out20[i * 4 + 3] = hs[i] & 0xFF;
    }
}

void Realtek80211::hmacSha1(const uint8_t *key, uint32_t keyLen,
                            const uint8_t *msg, uint32_t msgLen, uint8_t out20[20]) {
    uint8_t kPad[64] {};
    if (keyLen > 64) sha1(key, keyLen, kPad);
    else memcpy(kPad, key, keyLen);

    uint8_t inner[512] {};
    if (64 + msgLen > sizeof(inner)) return;
    for (uint32_t i = 0; i < 64; ++i) inner[i] = kPad[i] ^ 0x36;
    memcpy(inner + 64, msg, msgLen);
    uint8_t iHash[20];
    sha1(inner, 64 + msgLen, iHash);

    uint8_t outer[84];
    for (uint32_t i = 0; i < 64; ++i) outer[i] = kPad[i] ^ 0x5C;
    memcpy(outer + 64, iHash, 20);
    sha1(outer, 84, out20);
}

void Realtek80211::pbkdf2Sha1(const char *pass, const char *ssid, uint8_t outPmk[32]) {
    const uint32_t passLen = static_cast<uint32_t>(strlen(pass));
    const uint32_t ssidLen = static_cast<uint32_t>(strlen(ssid));
    uint8_t buf[40] {};
    memcpy(buf, ssid, ssidLen);

    for (uint32_t blk = 1; blk <= 2; ++blk) {
        buf[ssidLen] = 0; buf[ssidLen + 1] = 0; buf[ssidLen + 2] = 0; buf[ssidLen + 3] = static_cast<uint8_t>(blk);
        uint8_t u[20], t[20];
        hmacSha1(reinterpret_cast<const uint8_t *>(pass), passLen, buf, ssidLen + 4, u);
        memcpy(t, u, 20);
        for (uint32_t iter = 1; iter < 4096; ++iter) {
            hmacSha1(reinterpret_cast<const uint8_t *>(pass), passLen, u, 20, u);
            for (uint32_t j = 0; j < 20; ++j) t[j] ^= u[j];
        }
        const uint32_t copyLen = (blk == 1) ? 20 : 12;
        memcpy(outPmk + (blk - 1) * 20, t, copyLen);
    }
}

void Realtek80211::prf384(const uint8_t pmk[32], const uint8_t macA[6], const uint8_t macB[6],
                          const uint8_t nonceA[32], const uint8_t nonceB[32], uint8_t outPtk[48]) {
    static const char kLabel[] = "Pairwise key expansion";
    uint8_t input[128] {};
    uint32_t pos = 0;
    memcpy(input + pos, kLabel, 22); pos += 22;
    input[pos++] = 0x00;

    if (memcmp(macA, macB, 6) < 0) {
        memcpy(input + pos, macA, 6); pos += 6;
        memcpy(input + pos, macB, 6); pos += 6;
    } else {
        memcpy(input + pos, macB, 6); pos += 6;
        memcpy(input + pos, macA, 6); pos += 6;
    }

    if (memcmp(nonceA, nonceB, 32) < 0) {
        memcpy(input + pos, nonceA, 32); pos += 32;
        memcpy(input + pos, nonceB, 32); pos += 32;
    } else {
        memcpy(input + pos, nonceB, 32); pos += 32;
        memcpy(input + pos, nonceA, 32); pos += 32;
    }

    for (uint8_t i = 0; i < 3; ++i) {
        input[pos] = i;
        uint8_t digest[20];
        hmacSha1(pmk, 32, input, pos + 1, digest);
        const uint32_t copyLen = (i < 2) ? 20 : 8;
        memcpy(outPtk + i * 20, digest, copyLen);
    }
}

void Realtek80211::aes128EncryptBlock(const uint8_t key[16], const uint8_t in[16], uint8_t out[16]) {
    static const uint8_t rcon[10] = { 0x01,0x02,0x04,0x08,0x10,0x20,0x40,0x80,0x1B,0x36 };
    uint8_t rk[176];
    memcpy(rk, key, 16);
    for (uint32_t i = 16; i < 176; i += 4) {
        uint8_t t[4] = { rk[i - 4], rk[i - 3], rk[i - 2], rk[i - 1] };
        if (i % 16 == 0) {
            uint8_t tmp = t[0];
            t[0] = kAesSbox[t[1]] ^ rcon[(i / 16) - 1];
            t[1] = kAesSbox[t[2]];
            t[2] = kAesSbox[t[3]];
            t[3] = kAesSbox[tmp];
        }
        for (uint32_t j = 0; j < 4; ++j) rk[i + j] = rk[i - 16 + j] ^ t[j];
    }

    uint8_t s[16];
    for (uint32_t i = 0; i < 16; ++i) s[i] = in[i] ^ rk[i];

    for (uint32_t r = 1; r <= 10; ++r) {
        for (uint32_t i = 0; i < 16; ++i) s[i] = kAesSbox[s[i]];
        uint8_t t = s[1]; s[1] = s[5]; s[5] = s[9]; s[9] = s[13]; s[13] = t;
        t = s[2]; s[2] = s[10]; s[10] = t; t = s[6]; s[6] = s[14]; s[14] = t;
        t = s[15]; s[15] = s[11]; s[11] = s[7]; s[7] = s[3]; s[3] = t;

        if (r < 10) {
            for (uint32_t c = 0; c < 4; ++c) {
                uint8_t *col = s + c * 4;
                uint8_t a0 = col[0], a1 = col[1], a2 = col[2], a3 = col[3];
                uint8_t xo = a0 ^ a1 ^ a2 ^ a3;
                col[0] ^= xo ^ xtime(a0 ^ a1);
                col[1] ^= xo ^ xtime(a1 ^ a2);
                col[2] ^= xo ^ xtime(a2 ^ a3);
                col[3] ^= xo ^ xtime(a3 ^ a0);
            }
        }
        for (uint32_t i = 0; i < 16; ++i) s[i] ^= rk[r * 16 + i];
    }
    memcpy(out, s, 16);
}

static void buildCcmpNonce(const uint8_t *hdr80211, uint64_t pn, uint8_t nonce[13]) {
    nonce[0] = 0x00; // Priority 0 (non-QoS)
    memcpy(nonce + 1, hdr80211 + 10, 6); // A2 (TA)
    nonce[7]  = (pn >> 40) & 0xFF;
    nonce[8]  = (pn >> 32) & 0xFF;
    nonce[9]  = (pn >> 24) & 0xFF;
    nonce[10] = (pn >> 16) & 0xFF;
    nonce[11] = (pn >> 8) & 0xFF;
    nonce[12] = pn & 0xFF;
}

bool Realtek80211::ccmpEncrypt(const uint8_t tk[16], const uint8_t *hdr80211, uint32_t /*hdrLen*/,
                               uint64_t pn, const uint8_t *plain, uint32_t plainLen,
                               uint8_t *out, uint32_t &outLen) {
    // 8-byte CCMP header
    out[0] = pn & 0xFF;
    out[1] = (pn >> 8) & 0xFF;
    out[2] = 0x00;
    out[3] = 0x20; // ExtIV=1, KeyID=0
    out[4] = (pn >> 16) & 0xFF;
    out[5] = (pn >> 24) & 0xFF;
    out[6] = (pn >> 32) & 0xFF;
    out[7] = (pn >> 40) & 0xFF;

    uint8_t nonce[13];
    buildCcmpNonce(hdr80211, pn, nonce);

    // CBC-MAC (B0 + AAD + Plaintext)
    uint8_t b0[16] {}, x[16] {};
    b0[0] = 0x59; // Adata=1, M=8 (3<<3), L=2 (1)
    memcpy(b0 + 1, nonce, 13);
    b0[14] = (plainLen >> 8) & 0xFF;
    b0[15] = plainLen & 0xFF;
    aes128EncryptBlock(tk, b0, x);

    // AAD (22 bytes: FC masked, A1, A2, A3, SC masked)
    uint8_t aad[32] {};
    aad[0] = 0x00; aad[1] = 22;
    aad[2] = hdr80211[0] & 0x8F;
    aad[3] = (hdr80211[1] & 0xC7) | 0x40;
    memcpy(aad + 4, hdr80211 + 4, 18);
    aad[22] = hdr80211[22] & 0x0F; aad[23] = 0x00;
    for (uint32_t b = 0; b < 32; b += 16) {
        for (uint32_t i = 0; i < 16; ++i) x[i] ^= aad[b + i];
        aes128EncryptBlock(tk, x, x);
    }

    for (uint32_t off = 0; off < plainLen; off += 16) {
        for (uint32_t i = 0; i < 16 && off + i < plainLen; ++i) x[i] ^= plain[off + i];
        aes128EncryptBlock(tk, x, x);
    }

    // CTR encryption
    uint8_t ctr[16] {}, s0[16] {}, si[16] {};
    ctr[0] = 0x01;
    memcpy(ctr + 1, nonce, 13);
    aes128EncryptBlock(tk, ctr, s0);

    for (uint32_t off = 0, blk = 1; off < plainLen; off += 16, ++blk) {
        ctr[14] = (blk >> 8) & 0xFF; ctr[15] = blk & 0xFF;
        aes128EncryptBlock(tk, ctr, si);
        for (uint32_t i = 0; i < 16 && off + i < plainLen; ++i) {
            out[8 + off + i] = plain[off + i] ^ si[i];
        }
    }

    for (uint32_t i = 0; i < 8; ++i) out[8 + plainLen + i] = x[i] ^ s0[i];
    outLen = 8 + plainLen + 8;
    return true;
}

bool Realtek80211::ccmpDecrypt(const uint8_t tk[16], const uint8_t *hdr80211, uint32_t /*hdrLen*/,
                               const uint8_t *ccmpPayload, uint32_t ccmpLen,
                               uint8_t *outPlain, uint32_t &outPlainLen) {
    if (ccmpLen <= 16) return false;
    const uint64_t pn = static_cast<uint64_t>(ccmpPayload[0]) |
                        (static_cast<uint64_t>(ccmpPayload[1]) << 8) |
                        (static_cast<uint64_t>(ccmpPayload[4]) << 16) |
                        (static_cast<uint64_t>(ccmpPayload[5]) << 24) |
                        (static_cast<uint64_t>(ccmpPayload[6]) << 32) |
                        (static_cast<uint64_t>(ccmpPayload[7]) << 40);
    const uint32_t plainLen = ccmpLen - 16;

    uint8_t nonce[13];
    buildCcmpNonce(hdr80211, pn, nonce);

    uint8_t ctr[16] {}, s0[16] {}, si[16] {};
    ctr[0] = 0x01;
    memcpy(ctr + 1, nonce, 13);
    aes128EncryptBlock(tk, ctr, s0);

    for (uint32_t off = 0, blk = 1; off < plainLen; off += 16, ++blk) {
        ctr[14] = (blk >> 8) & 0xFF; ctr[15] = blk & 0xFF;
        aes128EncryptBlock(tk, ctr, si);
        for (uint32_t i = 0; i < 16 && off + i < plainLen; ++i) {
            outPlain[off + i] = ccmpPayload[8 + off + i] ^ si[i];
        }
    }

    outPlainLen = plainLen;
    return true;
}
