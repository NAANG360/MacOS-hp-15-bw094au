#include <IOKit/IOKitLib.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum {
    kRtwMethodGetStatus      = 0,
    kRtwMethodTriggerScan    = 1,
    kRtwMethodConnect        = 2,
    kRtwMethodDisconnect     = 3,
    kRtwMethodLoadFirmware   = 4,
    kRtwMethodGetScanResults = 5,
};

#define kMaxScanResults 24

struct RtwScanEntry {
    uint8_t  bssid[6];
    uint8_t  channel;
    int8_t   rssi;
    uint8_t  security;
    uint8_t  ssidLen;
    char     ssid[33];
    uint8_t  pad[1];
};

struct RtwScanListOutput {
    uint32_t            count;
    struct RtwScanEntry entries[kMaxScanResults];
};

struct RtwStatusOutput {
    uint16_t vendorId;
    uint16_t deviceId;
    uint16_t subsysVendorId;
    uint16_t subsysDeviceId;
    uint8_t  chipCut;
    uint8_t  driverFamily;
    uint8_t  linkUp;
    uint8_t  powerOn;
    uint8_t  efuseValid;
    uint8_t  fwLoaded;
    uint8_t  antennaSel;
    uint8_t  xtalCap;
    uint16_t fwVersion;
    uint8_t  fwSubversion;
    uint8_t  channelPlan;
    uint8_t  currentChannel;
    uint8_t  connState;
    uint8_t  rfReady;
    uint8_t  pad0;
    uint8_t  macAddress[6];
    uint8_t  bssid[6];
    uint32_t sysCfg1;
    uint32_t irqCount;
    uint32_t rxPackets;
    uint32_t txPackets;
    char     chipName[16];
    char     ssid[33];
    uint8_t  pad1[3];
};

struct RtwConnectInput {
    char ssid[33];
    char passphrase[65];
};

static const char *state_name(uint8_t st) {
    switch (st) {
        case 0: return "IDLE";
        case 1: return "SCANNING";
        case 2: return "AUTH";
        case 3: return "ASSOC";
        case 4: return "4-WAY-HS";
        case 5: return "CONNECTED";
        default: return "UNKNOWN";
    }
}

static io_connect_t open_driver(void) {
    io_service_t service = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("RealtekWiFi"));
    if (!service) {
        fprintf(stderr, "rtwctl: RealtekWiFi kext not loaded or no matching Realtek PCIe card found\n");
        return IO_OBJECT_NULL;
    }
    io_connect_t conn = IO_OBJECT_NULL;
    kern_return_t kr = IOServiceOpen(service, mach_task_self(), 0, &conn);
    IOObjectRelease(service);
    if (kr != KERN_SUCCESS) {
        fprintf(stderr, "rtwctl: IOServiceOpen failed (0x%x)\n", kr);
        return IO_OBJECT_NULL;
    }
    return conn;
}

static int cmd_load_fw(io_connect_t conn, const char *path) {
    FILE *fp = fopen(path, "rb");
    if (!fp) { perror("rtwctl: fopen"); return 1; }
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    if (sz <= 32 || sz > 65536) {
        fprintf(stderr, "rtwctl: invalid firmware size (%ld bytes)\n", sz);
        fclose(fp);
        return 1;
    }
    rewind(fp);

    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (!buf) { fclose(fp); return 1; }
    if (fread(buf, 1, (size_t)sz, fp) != (size_t)sz) {
        free(buf); fclose(fp); return 1;
    }
    fclose(fp);

    kern_return_t kr = IOConnectCallStructMethod(conn, kRtwMethodLoadFirmware, buf, (size_t)sz, NULL, NULL);
    free(buf);
    printf("rtwctl: load-fw '%s' (%ld bytes) -> 0x%x (%s)\n",
           path, sz, kr, kr == KERN_SUCCESS ? "OK" : "FAILED");
    return (kr == KERN_SUCCESS) ? 0 : 1;
}

static int print_scan_results(io_connect_t conn) {
    struct RtwScanListOutput list;
    size_t outSize = sizeof(list);
    kern_return_t kr = IOConnectCallStructMethod(conn, kRtwMethodGetScanResults, NULL, 0, &list, &outSize);
    if (kr != KERN_SUCCESS) {
        fprintf(stderr, "rtwctl: GetScanResults failed (0x%x)\n", kr);
        return 1;
    }
    printf("%-3s %-5s %-8s %-17s %s\n", "CH", "RSSI", "SEC", "BSSID", "SSID");
    for (uint32_t i = 0; i < list.count && i < kMaxScanResults; ++i) {
        const struct RtwScanEntry *e = &list.entries[i];
        const char *sec = (e->security == 2) ? "WPA2" : (e->security == 1 ? "WEP" : "OPEN");
        printf("%-3u %-5d %-8s %02x:%02x:%02x:%02x:%02x:%02x %s\n",
               e->channel, e->rssi, sec,
               e->bssid[0], e->bssid[1], e->bssid[2], e->bssid[3], e->bssid[4], e->bssid[5],
               e->ssid);
    }
    if (list.count == 0) {
        printf("(no networks discovered yet)\n");
    }
    return 0;
}

int main(int argc, char **argv) {
    const char *cmd = (argc > 1) ? argv[1] : "status";
    io_connect_t conn = open_driver();
    if (!conn) return 1;

    int rc = 0;
    if (strcmp(cmd, "status") == 0) {
        struct RtwStatusOutput st;
        size_t outSize = sizeof(st);
        kern_return_t kr = IOConnectCallStructMethod(conn, kRtwMethodGetStatus, NULL, 0, &st, &outSize);
        if (kr != KERN_SUCCESS) {
            fprintf(stderr, "rtwctl: GetStatus failed (0x%x)\n", kr);
            rc = 1;
        } else {
            printf("Chip:     %s (%04X:%04X) subsys=%04X:%04X cut=0x%X family=%s\n",
                   st.chipName, st.vendorId, st.deviceId,
                   st.subsysVendorId, st.subsysDeviceId, st.chipCut,
                   st.driverFamily == 1 ? "rtw88" : (st.driverFamily == 2 ? "rtlwifi" : "unknown"));
            printf("MAC:      %02x:%02x:%02x:%02x:%02x:%02x (efuse=%s, xtal=0x%02X, chPlan=0x%02X)\n",
                   st.macAddress[0], st.macAddress[1], st.macAddress[2],
                   st.macAddress[3], st.macAddress[4], st.macAddress[5],
                   st.efuseValid ? "valid" : "fallback", st.xtalCap, st.channelPlan);
            printf("Power:    %s | RF: %s | CH: %u | Antenna: %s (ant_sel=%u)\n",
                   st.powerOn ? "ON" : "OFF", st.rfReady ? "READY" : "OFF", st.currentChannel,
                   st.antennaSel == 2 ? "S0/Aux" : (st.antennaSel == 1 ? "S1/Main" : "Auto"),
                   st.antennaSel);
            printf("Firmware: %s", st.fwLoaded ? "LOADED" : "NOT LOADED");
            if (st.fwLoaded) printf(" (v%u.%u)", st.fwVersion, st.fwSubversion);
            printf("\n");
            printf("State:    %s | Link: %s | SSID: %s\n",
                   state_name(st.connState), st.linkUp ? "UP" : "DOWN",
                   st.ssid[0] ? st.ssid : "-");
            printf("Traffic:  IRQs=%u | RX=%u | TX=%u | SYS_CFG=0x%08X\n",
                   st.irqCount, st.rxPackets, st.txPackets, st.sysCfg1);
        }
    } else if (strcmp(cmd, "load-fw") == 0 && argc >= 3) {
        rc = cmd_load_fw(conn, argv[2]);
    } else if (strcmp(cmd, "scan") == 0) {
        kern_return_t kr = IOConnectCallMethod(conn, kRtwMethodTriggerScan, NULL, 0, NULL, 0, NULL, NULL, NULL, NULL);
        if (kr != KERN_SUCCESS) {
            fprintf(stderr, "rtwctl: scan failed (0x%x) — did you run load-fw first?\n", kr);
            rc = 1;
        } else {
            printf("Scanning 2.4 GHz channels 1-13...\n");
            sleep(2);
            rc = print_scan_results(conn);
        }
    } else if (strcmp(cmd, "results") == 0) {
        rc = print_scan_results(conn);
    } else if (strcmp(cmd, "connect") == 0 && argc >= 3) {
        struct RtwConnectInput req;
        memset(&req, 0, sizeof(req));
        strlcpy(req.ssid, argv[2], sizeof(req.ssid));
        if (argc >= 4) strlcpy(req.passphrase, argv[3], sizeof(req.passphrase));
        kern_return_t kr = IOConnectCallStructMethod(conn, kRtwMethodConnect, &req, sizeof(req), NULL, NULL);
        printf("rtwctl: connect '%s' -> 0x%x (%s)\n", req.ssid, kr, kr == KERN_SUCCESS ? "OK" : "FAILED");
        rc = (kr == KERN_SUCCESS) ? 0 : 1;
    } else if (strcmp(cmd, "disconnect") == 0) {
        kern_return_t kr = IOConnectCallMethod(conn, kRtwMethodDisconnect, NULL, 0, NULL, 0, NULL, NULL, NULL, NULL);
        printf("rtwctl: disconnect -> 0x%x\n", kr);
        rc = (kr == KERN_SUCCESS) ? 0 : 1;
    } else {
        fprintf(stderr, "Usage: rtwctl [status|load-fw <rtw8723d_fw.bin>|scan|results|connect <ssid> [passphrase]|disconnect]\n");
        rc = 2;
    }

    IOServiceClose(conn);
    return rc;
}
