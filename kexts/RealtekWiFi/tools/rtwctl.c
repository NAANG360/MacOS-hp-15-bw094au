#include <IOKit/IOKitLib.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum {
    kRtwMethodGetStatus   = 0,
    kRtwMethodTriggerScan = 1,
    kRtwMethodConnect     = 2,
    kRtwMethodDisconnect  = 3,
};

struct RtwStatusOutput {
    uint16_t vendorId;
    uint16_t deviceId;
    uint8_t  chipCut;
    uint8_t  driverFamily;
    uint8_t  linkUp;
    uint8_t  reserved;
    uint8_t  macAddress[6];
    uint8_t  pad[2];
    uint32_t sysCfg1;
    uint32_t irqCount;
    char     chipName[16];
};

struct RtwConnectInput {
    char ssid[33];
    char passphrase[65];
};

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

int main(int argc, char **argv) {
    const char *cmd = (argc > 1) ? argv[1] : "status";
    io_connect_t conn = open_driver();
    if (!conn) {
        return 1;
    }

    int rc = 0;
    if (strcmp(cmd, "status") == 0) {
        struct RtwStatusOutput st;
        size_t outSize = sizeof(st);
        kern_return_t kr = IOConnectCallStructMethod(conn, kRtwMethodGetStatus, NULL, 0, &st, &outSize);
        if (kr != KERN_SUCCESS) {
            fprintf(stderr, "rtwctl: GetStatus failed (0x%x)\n", kr);
            rc = 1;
        } else {
            printf("Chip:    %s (%04X:%04X) cut=0x%X family=%s\n",
                   st.chipName, st.vendorId, st.deviceId, st.chipCut,
                   st.driverFamily == 1 ? "rtw88" : (st.driverFamily == 2 ? "rtlwifi" : "unknown"));
            printf("MAC:     %02x:%02x:%02x:%02x:%02x:%02x\n",
                   st.macAddress[0], st.macAddress[1], st.macAddress[2],
                   st.macAddress[3], st.macAddress[4], st.macAddress[5]);
            printf("SYS_CFG: 0x%08X | IRQs: %u | Link: %s\n",
                   st.sysCfg1, st.irqCount, st.linkUp ? "UP" : "DOWN");
        }
    } else if (strcmp(cmd, "scan") == 0) {
        kern_return_t kr = IOConnectCallMethod(conn, kRtwMethodTriggerScan, NULL, 0, NULL, 0, NULL, NULL, NULL, NULL);
        printf("rtwctl: scan -> 0x%x\n", kr);
        rc = (kr == KERN_SUCCESS) ? 0 : 1;
    } else if (strcmp(cmd, "connect") == 0 && argc >= 3) {
        struct RtwConnectInput req;
        memset(&req, 0, sizeof(req));
        strlcpy(req.ssid, argv[2], sizeof(req.ssid));
        if (argc >= 4) {
            strlcpy(req.passphrase, argv[3], sizeof(req.passphrase));
        }
        kern_return_t kr = IOConnectCallStructMethod(conn, kRtwMethodConnect, &req, sizeof(req), NULL, NULL);
        printf("rtwctl: connect '%s' -> 0x%x\n", req.ssid, kr);
        rc = (kr == KERN_SUCCESS) ? 0 : 1;
    } else if (strcmp(cmd, "disconnect") == 0) {
        kern_return_t kr = IOConnectCallMethod(conn, kRtwMethodDisconnect, NULL, 0, NULL, 0, NULL, NULL, NULL, NULL);
        printf("rtwctl: disconnect -> 0x%x\n", kr);
        rc = (kr == KERN_SUCCESS) ? 0 : 1;
    } else {
        fprintf(stderr, "Usage: rtwctl [status|scan|connect <ssid> [passphrase]|disconnect]\n");
        rc = 2;
    }

    IOServiceClose(conn);
    return rc;
}
