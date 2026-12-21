#pragma once

#include <stdint.h>
#include "RealtekRegs.hpp"

class RealtekHardware;

class Realtek80211 {
public:
    void init(RealtekHardware *hardware, const uint8_t staMac[6]);

    // Scan & connection control
    void startScan();
    void stepScanChannel();
    void fillScanList(rtw::RtwScanListOutput &out) const;

    bool startConnect(const rtw::RtwConnectInput &req);
    void disconnect();

    // Frame RX / TX bridge
    // Returns true if an Ethernet II frame was produced into outEthBuf (len in outEthLen)
    bool processRx80211(const uint8_t *frame, uint32_t len, int8_t rssi,
                        uint8_t *outEthBuf, uint32_t maxEthLen, uint32_t &outEthLen);

    // Encapsulates an Ethernet II frame into 802.11 (+ CCMP if WPA2) and transmits via BEQ
    bool transmitEthernet(const uint8_t *ethFrame, uint32_t ethLen);

    rtw::ConnState state() const { return connState; }
    bool isConnected() const { return connState == rtw::ConnState::Connected; }
    bool isScanning() const { return connState == rtw::ConnState::Scanning; }
    const uint8_t *currentBssid() const { return targetBssid; }
    const char *currentSsid() const { return targetSsid; }

private:
    RealtekHardware *hw {nullptr};
    uint8_t          myMac[6] {};
    rtw::ConnState   connState {rtw::ConnState::Idle};

    // Scan cache
    rtw::RtwScanEntry scanCache[rtw::kMaxScanResults] {};
    uint32_t          scanCount {0};
    uint8_t           scanChanIdx {0};

    // Active connection target
    uint8_t  targetBssid[6] {};
    uint8_t  targetChannel {1};
    uint8_t  targetSecurity {0}; // 0=Open, 2=WPA2-PSK
    char     targetSsid[33] {};
    char     passphrase[65] {};
    uint16_t assocId {0};
    uint16_t seqCtrl {0};

    // WPA2-PSK 4-way handshake & CCMP keys
    bool     useCcmp {false};
    uint8_t  pmk[32] {};
    uint8_t  ptk[48] {}; // [0..15]=KCK, [16..31]=KEK, [32..47]=TK
    uint8_t  sNonce[32] {};
    uint8_t  aNonce[32] {};
    uint64_t txPn {1};

    void sendProbeRequest(uint8_t channel);
    void sendAuthRequest();
    void sendAssocRequest();
    void sendDeauth();
    void handleBeaconOrProbeResp(const uint8_t *frame, uint32_t len, int8_t rssi);
    void handleAuthResp(const uint8_t *frame, uint32_t len);
    void handleAssocResp(const uint8_t *frame, uint32_t len);
    void handleEapolKey(const uint8_t *eapol, uint32_t len);

    // Self-contained kernel crypto primitives (SHA-1, HMAC-SHA1, PBKDF2, PRF-384, AES-128 CCMP)
    static void sha1(const uint8_t *data, uint32_t len, uint8_t out20[20]);
    static void hmacSha1(const uint8_t *key, uint32_t keyLen,
                         const uint8_t *msg, uint32_t msgLen, uint8_t out20[20]);
    static void pbkdf2Sha1(const char *pass, const char *ssid, uint8_t outPmk[32]);
    static void prf384(const uint8_t pmk[32], const uint8_t macA[6], const uint8_t macB[6],
                       const uint8_t nonceA[32], const uint8_t nonceB[32], uint8_t outPtk[48]);
    static void aes128EncryptBlock(const uint8_t key[16], const uint8_t in[16], uint8_t out[16]);
    static bool ccmpEncrypt(const uint8_t tk[16], const uint8_t *hdr80211, uint32_t hdrLen,
                            uint64_t pn, const uint8_t *plain, uint32_t plainLen,
                            uint8_t *outCipherWithHdrMic, uint32_t &outLen);
    static bool ccmpDecrypt(const uint8_t tk[16], const uint8_t *hdr80211, uint32_t hdrLen,
                            const uint8_t *ccmpPayload, uint32_t ccmpLen,
                            uint8_t *outPlain, uint32_t &outPlainLen);
};
