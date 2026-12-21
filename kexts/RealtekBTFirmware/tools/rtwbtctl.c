#include <IOKit/IOKitLib.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    kBtMethodGetStatus    = 0,
    kBtMethodLoadFirmware = 1,
};

struct BtStatusOutput {
    uint16_t vendorId;
    uint16_t productId;
    uint8_t  fwLoaded;
    uint8_t  romVersion;
    uint16_t lmpSubversion;
    uint32_t fragmentsSent;
};

static io_connect_t open_bt(void) {
    io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("RealtekBTFirmware"));
    if (!svc) {
        fprintf(stderr, "rtwbtctl: RealtekBTFirmware kext not loaded (expected 0BDA:B009)\n");
        return IO_OBJECT_NULL;
    }
    io_connect_t conn = IO_OBJECT_NULL;
    kern_return_t kr = IOServiceOpen(svc, mach_task_self(), 0, &conn);
    IOObjectRelease(svc);
    if (kr != KERN_SUCCESS) {
        fprintf(stderr, "rtwbtctl: IOServiceOpen failed (0x%x)\n", kr);
        return IO_OBJECT_NULL;
    }
    return conn;
}

static uint8_t *read_file_all(const char *path, size_t *outLen) {
    FILE *fp = fopen(path, "rb");
    if (!fp) { perror(path); return NULL; }
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    if (sz <= 0 || sz > 131072) { fclose(fp); return NULL; }
    rewind(fp);
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (!buf) { fclose(fp); return NULL; }
    if (fread(buf, 1, (size_t)sz, fp) != (size_t)sz) { free(buf); fclose(fp); return NULL; }
    fclose(fp);
    *outLen = (size_t)sz;
    return buf;
}

int main(int argc, char **argv) {
    const char *cmd = (argc > 1) ? argv[1] : "status";
    io_connect_t conn = open_bt();
    if (!conn) return 1;

    int rc = 0;
    if (strcmp(cmd, "status") == 0) {
        struct BtStatusOutput st;
        size_t outSize = sizeof(st);
        kern_return_t kr = IOConnectCallStructMethod(conn, kBtMethodGetStatus, NULL, 0, &st, &outSize);
        if (kr != KERN_SUCCESS) {
            fprintf(stderr, "rtwbtctl: GetStatus failed (0x%x)\n", kr);
            rc = 1;
        } else {
            printf("USB BT:   %04X:%04X (LMP=0x%04X ROM=0x%02X)\n",
                   st.vendorId, st.productId, st.lmpSubversion, st.romVersion);
            printf("Firmware: %s (fragments=%u)\n",
                   st.fwLoaded ? "LOADED" : "NOT LOADED", st.fragmentsSent);
        }
    } else if (strcmp(cmd, "load-fw") == 0 && argc >= 3) {
        size_t fwLen = 0, cfgLen = 0;
        uint8_t *fw = read_file_all(argv[2], &fwLen);
        if (!fw) { IOServiceClose(conn); return 1; }
        uint8_t *cfg = (argc >= 4) ? read_file_all(argv[3], &cfgLen) : NULL;

        size_t total = fwLen + cfgLen;
        uint8_t *blob = (uint8_t *)malloc(total);
        memcpy(blob, fw, fwLen);
        if (cfg && cfgLen > 0) memcpy(blob + fwLen, cfg, cfgLen);
        free(fw);
        free(cfg);

        kern_return_t kr = IOConnectCallStructMethod(conn, kBtMethodLoadFirmware, blob, total, NULL, NULL);
        free(blob);
        printf("rtwbtctl: load-fw (%zu bytes) -> 0x%x (%s)\n",
               total, kr, kr == KERN_SUCCESS ? "OK" : "FAILED");
        rc = (kr == KERN_SUCCESS) ? 0 : 1;
    } else {
        fprintf(stderr, "Usage: rtwbtctl [status|load-fw <rtl8723d_fw.bin> [rtl8723d_config.bin]]\n");
        rc = 2;
    }

    IOServiceClose(conn);
    return rc;
}
