#import <Cocoa/Cocoa.h>
#import <IOBluetooth/IOBluetooth.h>
#import <IOKit/IOKitLib.h>
#import <Security/Security.h>
#include <stdint.h>
#include <string.h>

// --- Shared ABI with RealtekWiFi.kext (RealtekRegs.hpp) ---

enum {
    kRtwMethodGetStatus      = 0,
    kRtwMethodTriggerScan    = 1,
    kRtwMethodConnect        = 2,
    kRtwMethodDisconnect     = 3,
    kRtwMethodLoadFirmware   = 4,
    kRtwMethodGetScanResults = 5,
};

enum {
    kBtMethodGetStatus    = 0,
    kBtMethodLoadFirmware = 1,
};

enum {
    kConnIdle             = 0,
    kConnScanning         = 1,
    kConnAuthenticating   = 2,
    kConnAssociating      = 3,
    kConnFourWayHandshake = 4,
    kConnConnected        = 5,
};

#define kMaxScanResults 24

struct RtwScanEntry {
    uint8_t bssid[6];
    uint8_t channel;
    int8_t  rssi;
    uint8_t security; // 0=Open, 1=WEP, 2=WPA2
    uint8_t ssidLen;
    char    ssid[33];
    uint8_t pad[1];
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

struct BtStatusOutput {
    uint16_t vendorId;
    uint16_t productId;
    uint8_t  fwLoaded;
    uint8_t  romVersion;
    uint16_t lmpSubversion;
    uint32_t fragmentsSent;
};

_Static_assert(sizeof(struct RtwScanEntry) == 44, "RtwScanEntry ABI mismatch");
_Static_assert(sizeof(struct RtwScanListOutput) == 1060, "RtwScanListOutput ABI mismatch");
_Static_assert(sizeof(struct RtwStatusOutput) == 104, "RtwStatusOutput ABI mismatch");
_Static_assert(sizeof(struct RtwConnectInput) == 98, "RtwConnectInput ABI mismatch");
_Static_assert(sizeof(struct BtStatusOutput) == 12, "BtStatusOutput ABI mismatch");

static NSString *const kKeychainService   = @"com.naang360.RealtekWiFiBar";
static NSString *const kLastSSIDKey       = @"LastConnectedSSID";
static NSString *const kLaunchAgentLabel  = @"com.naang360.RealtekWiFiBar";

// --- Small IOKit helpers ---

static io_connect_t openKext(const char *className) {
    io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching(className));
    if (!svc) return IO_OBJECT_NULL;
    io_connect_t conn = IO_OBJECT_NULL;
    kern_return_t kr = IOServiceOpen(svc, mach_task_self(), 0, &conn);
    IOObjectRelease(svc);
    return (kr == KERN_SUCCESS) ? conn : IO_OBJECT_NULL;
}

static NSString *userSupportDir(void) {
    NSString *home = NSHomeDirectory();
    return [home stringByAppendingPathComponent:@"Library/Application Support/RealtekWiFi"];
}

static NSString *launchAgentPath(void) {
    NSString *home = NSHomeDirectory();
    return [home stringByAppendingPathComponent:
            [NSString stringWithFormat:@"Library/LaunchAgents/%@.plist", kLaunchAgentLabel]];
}

static NSArray<NSString *> *firmwareSearchDirs(void) {
    NSMutableArray<NSString *> *dirs = [NSMutableArray array];
    NSString *resPath = [[NSBundle mainBundle] resourcePath];
    if (resPath) [dirs addObject:resPath];
    [dirs addObject:userSupportDir()];
    [dirs addObject:@"/Library/Application Support/RealtekWiFi"];
    [dirs addObject:[NSHomeDirectory() stringByAppendingPathComponent:@"Downloads"]];
    return dirs;
}

static NSData *findFirmwareData(NSString *filename) {
    NSFileManager *fm = [NSFileManager defaultManager];
    for (NSString *dir in firmwareSearchDirs()) {
        NSString *full = [dir stringByAppendingPathComponent:filename];
        if ([fm fileExistsAtPath:full]) {
            NSData *data = [NSData dataWithContentsOfFile:full];
            if (data.length > 0) return data;
        }
    }
    return nil;
}

// --- Keychain helpers ---

static NSString *loadPasswordFromKeychain(NSString *ssid) {
    if (ssid.length == 0) return nil;
    NSDictionary *query = @{
        (__bridge id)kSecClass:            (__bridge id)kSecClassGenericPassword,
        (__bridge id)kSecAttrService:      kKeychainService,
        (__bridge id)kSecAttrAccount:      ssid,
        (__bridge id)kSecReturnData:       @YES,
        (__bridge id)kSecMatchLimit:       (__bridge id)kSecMatchLimitOne,
    };
    CFTypeRef result = NULL;
    OSStatus st = SecItemCopyMatching((__bridge CFDictionaryRef)query, &result);
    if (st != errSecSuccess || !result) return nil;
    NSData *data = (__bridge_transfer NSData *)result;
    return [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding];
}

static void savePasswordToKeychain(NSString *ssid, NSString *password) {
    if (ssid.length == 0 || password.length == 0) return;
    NSData *pwData = [password dataUsingEncoding:NSUTF8StringEncoding];
    NSDictionary *query = @{
        (__bridge id)kSecClass:       (__bridge id)kSecClassGenericPassword,
        (__bridge id)kSecAttrService: kKeychainService,
        (__bridge id)kSecAttrAccount: ssid,
    };
    NSDictionary *attrs = @{
        (__bridge id)kSecValueData: pwData,
    };
    OSStatus st = SecItemUpdate((__bridge CFDictionaryRef)query, (__bridge CFDictionaryRef)attrs);
    if (st == errSecItemNotFound) {
        NSMutableDictionary *addItem = [query mutableCopy];
        addItem[(__bridge id)kSecValueData] = pwData;
        SecItemAdd((__bridge CFDictionaryRef)addItem, NULL);
    }
}

static void deletePasswordFromKeychain(NSString *ssid) {
    if (ssid.length == 0) return;
    NSDictionary *query = @{
        (__bridge id)kSecClass:       (__bridge id)kSecClassGenericPassword,
        (__bridge id)kSecAttrService: kKeychainService,
        (__bridge id)kSecAttrAccount: ssid,
    };
    SecItemDelete((__bridge CFDictionaryRef)query);
}

// --- Application Delegate ---

@interface AppDelegate : NSObject <NSApplicationDelegate, NSMenuDelegate>
@property (strong, nonatomic) NSStatusItem *statusItem;
@property (strong, nonatomic) NSMenu       *menu;
@property (strong, nonatomic) NSTimer      *pollTimer;
@property (assign, nonatomic) BOOL          isScanning;
@property (assign, nonatomic) BOOL          autoConnectAttempted;
@property (assign, nonatomic) BOOL          wifiPresent;
@property (assign, nonatomic) BOOL          btPresent;
@property (assign, nonatomic) BOOL          macBtControllerPresent;
@property (assign, nonatomic) BOOL          macBtPoweredOn;
@property (copy, nonatomic)   NSString     *macBtAddress;
@property (assign, nonatomic) struct RtwStatusOutput    lastWifiStatus;
@property (assign, nonatomic) struct BtStatusOutput     lastBtStatus;
@property (assign, nonatomic) struct RtwScanListOutput  lastScanList;
@property (copy, nonatomic)   NSString     *lastError;
@end

@implementation AppDelegate

- (void)applicationDidFinishLaunching:(NSNotification *)notification {
    (void)notification;
    [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];

    self.statusItem = [[NSStatusBar systemStatusBar] statusItemWithLength:NSVariableStatusItemLength];
    self.menu = [[NSMenu alloc] initWithTitle:@"RealtekWiFi"];
    self.menu.delegate = self;
    self.statusItem.menu = self.menu;

    [self updateIcon];
    [self refreshStateAndAutoLoad];
    [self rebuildMenu];

    if (self.wifiPresent && self.lastWifiStatus.fwLoaded) {
        [self triggerScanInternal:YES];
    }

    self.pollTimer = [NSTimer scheduledTimerWithTimeInterval:5.0
                                                      target:self
                                                    selector:@selector(onPollTimer:)
                                                    userInfo:nil
                                                     repeats:YES];
}

- (void)onPollTimer:(NSTimer *)timer {
    (void)timer;
    [self refreshStateAndAutoLoad];
    [self updateIcon];
}

- (BOOL)uploadBtFirmwareNow {
    io_connect_t btConn = openKext("RealtekBTFirmware");
    if (btConn == IO_OBJECT_NULL) return NO;

    NSData *btFw  = findFirmwareData(@"rtl8723d_fw.bin");
    NSData *btCfg = findFirmwareData(@"rtl8723d_config.bin");
    BOOL ok = NO;
    if (btFw && btFw.length > 0 && btFw.length + btCfg.length <= 131072) {
        NSMutableData *blob = [btFw mutableCopy];
        if (btCfg) [blob appendData:btCfg];
        kern_return_t kr = IOConnectCallStructMethod(
            btConn, kBtMethodLoadFirmware, blob.bytes, blob.length, NULL, NULL
        );
        ok = (kr == KERN_SUCCESS);
    }
    IOServiceClose(btConn);
    return ok;
}

- (void)refreshStateAndAutoLoad {
    // 1. Poll Wi-Fi kext and auto-load firmware if present on disk
    io_connect_t wifiConn = openKext("RealtekWiFi");
    if (wifiConn != IO_OBJECT_NULL) {
        self.wifiPresent = YES;
        struct RtwStatusOutput st;
        memset(&st, 0, sizeof(st));
        size_t outSize = sizeof(st);
        if (IOConnectCallStructMethod(wifiConn, kRtwMethodGetStatus, NULL, 0, &st, &outSize) == KERN_SUCCESS) {
            if (!st.fwLoaded) {
                NSData *fw = findFirmwareData(@"rtw8723d_fw.bin");
                if (fw && fw.length > 32 && fw.length <= 65536) {
                    kern_return_t kr = IOConnectCallStructMethod(
                        wifiConn, kRtwMethodLoadFirmware, fw.bytes, fw.length, NULL, NULL
                    );
                    if (kr == KERN_SUCCESS) {
                        self.lastError = nil;
                        outSize = sizeof(st);
                        IOConnectCallStructMethod(wifiConn, kRtwMethodGetStatus, NULL, 0, &st, &outSize);
                    } else {
                        self.lastError = [NSString stringWithFormat:@"Wi-Fi FW load failed (0x%x)", kr];
                    }
                }
            }
            self.lastWifiStatus = st;
        }
        IOServiceClose(wifiConn);
    } else {
        self.wifiPresent = NO;
        struct RtwStatusOutput empty;
        memset(&empty, 0, sizeof(empty));
        self.lastWifiStatus = empty;
    }

    // 2. Poll RealtekBTFirmware kext and auto-load firmware if present on disk
    io_connect_t btConn = openKext("RealtekBTFirmware");
    if (btConn != IO_OBJECT_NULL) {
        self.btPresent = YES;
        struct BtStatusOutput bst;
        memset(&bst, 0, sizeof(bst));
        size_t outSize = sizeof(bst);
        if (IOConnectCallStructMethod(btConn, kBtMethodGetStatus, NULL, 0, &bst, &outSize) == KERN_SUCCESS) {
            if (!bst.fwLoaded) {
                IOServiceClose(btConn);
                [self uploadBtFirmwareNow];
                btConn = openKext("RealtekBTFirmware");
                if (btConn != IO_OBJECT_NULL) {
                    outSize = sizeof(bst);
                    IOConnectCallStructMethod(btConn, kBtMethodGetStatus, NULL, 0, &bst, &outSize);
                }
            }
            self.lastBtStatus = bst;
        }
        if (btConn != IO_OBJECT_NULL) IOServiceClose(btConn);
    } else {
        self.btPresent = NO;
        struct BtStatusOutput empty;
        memset(&empty, 0, sizeof(empty));
        self.lastBtStatus = empty;
    }

    // 3. Read native macOS IOBluetoothHostController state (bluetoothd adoption)
    IOBluetoothHostController *btCtrl = [IOBluetoothHostController defaultController];
    if (btCtrl) {
        self.macBtControllerPresent = YES;
        self.macBtPoweredOn = ([btCtrl powerState] == kBluetoothHCIPowerStateON);
        self.macBtAddress = [btCtrl addressAsString];
    } else {
        self.macBtControllerPresent = NO;
        self.macBtPoweredOn = NO;
        self.macBtAddress = nil;
    }
}

- (void)updateIcon {
    NSStatusBarButton *btn = self.statusItem.button;
    if (!btn) return;

    NSString *symbolName = @"wifi.slash";
    if (!self.wifiPresent || !self.lastWifiStatus.fwLoaded) {
        symbolName = @"wifi.exclamationmark";
    } else if (self.lastWifiStatus.linkUp && self.lastWifiStatus.connState == kConnConnected) {
        symbolName = @"wifi";
    } else {
        symbolName = @"wifi.slash";
    }

    NSImage *img = [NSImage imageWithSystemSymbolName:symbolName accessibilityDescription:@"Wi-Fi"];
    if (img) {
        [img setTemplate:YES];
        btn.image = img;
        btn.title = @"";
    } else {
        btn.title = self.lastWifiStatus.linkUp ? @"Wi-Fi" : @"No Wi-Fi";
    }
}

- (void)menuWillOpen:(NSMenu *)menu {
    (void)menu;
    [self refreshStateAndAutoLoad];
    [self fetchScanResults];
    [self rebuildMenu];
    if (self.wifiPresent && self.lastWifiStatus.fwLoaded && !self.isScanning) {
        [self triggerScanInternal:NO];
    }
}

- (void)fetchScanResults {
    io_connect_t conn = openKext("RealtekWiFi");
    if (conn == IO_OBJECT_NULL) return;
    struct RtwScanListOutput list;
    memset(&list, 0, sizeof(list));
    size_t outSize = sizeof(list);
    if (IOConnectCallStructMethod(conn, kRtwMethodGetScanResults, NULL, 0, &list, &outSize) == KERN_SUCCESS) {
        self.lastScanList = list;
    }
    IOServiceClose(conn);
}

- (void)triggerScanInternal:(BOOL)allowAutoConnect {
    io_connect_t conn = openKext("RealtekWiFi");
    if (conn == IO_OBJECT_NULL) return;
    kern_return_t kr = IOConnectCallMethod(conn, kRtwMethodTriggerScan, NULL, 0, NULL, 0, NULL, NULL, NULL, NULL);
    IOServiceClose(conn);
    if (kr != KERN_SUCCESS) return;

    self.isScanning = YES;
    [self rebuildMenu];

    __weak typeof(self) weakSelf = self;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(2.0 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
        __strong typeof(weakSelf) strongSelf = weakSelf;
        if (!strongSelf) return;
        strongSelf.isScanning = NO;
        [strongSelf refreshStateAndAutoLoad];
        [strongSelf fetchScanResults];
        if (allowAutoConnect && !strongSelf.autoConnectAttempted && !strongSelf.lastWifiStatus.linkUp) {
            [strongSelf tryAutoConnectLastNetwork];
        }
        [strongSelf updateIcon];
        [strongSelf rebuildMenu];
    });
}

- (void)tryAutoConnectLastNetwork {
    NSString *lastSsid = [[NSUserDefaults standardUserDefaults] stringForKey:kLastSSIDKey];
    if (lastSsid.length == 0) return;

    for (uint32_t i = 0; i < self.lastScanList.count && i < kMaxScanResults; ++i) {
        const struct RtwScanEntry *e = &self.lastScanList.entries[i];
        NSString *ssid = [NSString stringWithUTF8String:e->ssid];
        if ([ssid isEqualToString:lastSsid]) {
            self.autoConnectAttempted = YES;
            if (e->security == 0) {
                [self connectToSSID:ssid passphrase:@"" remember:NO];
            } else {
                NSString *saved = loadPasswordFromKeychain(ssid);
                if (saved.length > 0) {
                    [self connectToSSID:ssid passphrase:saved remember:NO];
                }
            }
            break;
        }
    }
}

- (void)connectToSSID:(NSString *)ssid passphrase:(NSString *)pass remember:(BOOL)remember {
    io_connect_t conn = openKext("RealtekWiFi");
    if (conn == IO_OBJECT_NULL) return;

    struct RtwConnectInput req;
    memset(&req, 0, sizeof(req));
    strlcpy(req.ssid, ssid.UTF8String ?: "", sizeof(req.ssid));
    strlcpy(req.passphrase, pass.UTF8String ?: "", sizeof(req.passphrase));

    kern_return_t kr = IOConnectCallStructMethod(conn, kRtwMethodConnect, &req, sizeof(req), NULL, NULL);
    IOServiceClose(conn);

    if (kr == KERN_SUCCESS) {
        [[NSUserDefaults standardUserDefaults] setObject:ssid forKey:kLastSSIDKey];
        if (remember && pass.length > 0) {
            savePasswordToKeychain(ssid, pass);
        }
        self.lastError = nil;
    } else {
        self.lastError = [NSString stringWithFormat:@"Connect failed (0x%x)", kr];
    }

    __weak typeof(self) weakSelf = self;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(1.5 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
        [weakSelf refreshStateAndAutoLoad];
        [weakSelf updateIcon];
        [weakSelf rebuildMenu];
    });
}

- (NSString *)stateLabel:(uint8_t)st {
    switch (st) {
        case kConnScanning:         return @"Scanning…";
        case kConnAuthenticating:   return @"Authenticating…";
        case kConnAssociating:      return @"Associating…";
        case kConnFourWayHandshake: return @"Negotiating WPA2…";
        case kConnConnected:        return @"Connected";
        default:                    return @"Disconnected";
    }
}

- (BOOL)isLaunchAgentEnabled {
    return [[NSFileManager defaultManager] fileExistsAtPath:launchAgentPath()];
}

- (void)rebuildMenu {
    [self.menu removeAllItems];

    // Title / Wi-Fi status header
    NSMenuItem *header = [[NSMenuItem alloc] initWithTitle:@"Wi-Fi" action:nil keyEquivalent:@""];
    header.enabled = NO;
    if (!self.wifiPresent) {
        header.title = @"RealtekWiFi kext not loaded";
    } else if (!self.lastWifiStatus.fwLoaded) {
        header.title = @"RTL8723DE — Firmware Needed";
    } else {
        NSString *ssid = [NSString stringWithUTF8String:self.lastWifiStatus.ssid];
        if (self.lastWifiStatus.connState == kConnConnected && ssid.length > 0) {
            header.title = [NSString stringWithFormat:@"Wi-Fi: %@ (Ch %u)", ssid, self.lastWifiStatus.currentChannel];
        } else {
            header.title = [NSString stringWithFormat:@"RTL8723DE — %@", [self stateLabel:self.lastWifiStatus.connState]];
        }
    }
    [self.menu addItem:header];

    if (self.lastError.length > 0) {
        NSMenuItem *errItem = [[NSMenuItem alloc] initWithTitle:self.lastError action:nil keyEquivalent:@""];
        errItem.enabled = NO;
        [self.menu addItem:errItem];
    }

    if (self.wifiPresent && self.lastWifiStatus.connState >= kConnAuthenticating) {
        NSMenuItem *disc = [[NSMenuItem alloc] initWithTitle:@"Disconnect"
                                                      action:@selector(onDisconnect:)
                                               keyEquivalent:@""];
        disc.target = self;
        [self.menu addItem:disc];
    }

    [self.menu addItem:[NSMenuItem separatorItem]];

    // Networks section
    if (self.wifiPresent && self.lastWifiStatus.fwLoaded) {
        NSString *netTitle = self.isScanning ? @"Scanning Networks…" : @"Available Networks";
        NSMenuItem *sec = [[NSMenuItem alloc] initWithTitle:netTitle action:nil keyEquivalent:@""];
        sec.enabled = NO;
        [self.menu addItem:sec];

        NSString *currentSsid = [NSString stringWithUTF8String:self.lastWifiStatus.ssid];
        uint32_t shown = 0;
        for (uint32_t i = 0; i < self.lastScanList.count && i < kMaxScanResults; ++i) {
            const struct RtwScanEntry *e = &self.lastScanList.entries[i];
            NSString *ssid = [NSString stringWithUTF8String:e->ssid];
            if (ssid.length == 0) continue;

            NSString *secTag = (e->security == 2) ? @" [WPA2]" : (e->security == 1 ? @" [WEP]" : @"");
            NSString *title = [NSString stringWithFormat:@"%@  (%d dBm)%@", ssid, e->rssi, secTag];
            NSMenuItem *item = [[NSMenuItem alloc] initWithTitle:title
                                                          action:@selector(onSelectNetwork:)
                                                   keyEquivalent:@""];
            item.target = self;
            item.tag = (NSInteger)i;
            if (self.lastWifiStatus.connState == kConnConnected && [ssid isEqualToString:currentSsid]) {
                item.state = NSControlStateValueOn;
            }
            if (e->security > 0) {
                NSImage *lock = [NSImage imageWithSystemSymbolName:@"lock.fill" accessibilityDescription:@"Secured"];
                if (lock) {
                    [lock setTemplate:YES];
                    item.image = lock;
                }
            }
            [self.menu addItem:item];
            shown++;
        }

        if (shown == 0 && !self.isScanning) {
            NSMenuItem *none = [[NSMenuItem alloc] initWithTitle:@"No networks found" action:nil keyEquivalent:@""];
            none.enabled = NO;
            [self.menu addItem:none];
        }

        NSMenuItem *rescan = [[NSMenuItem alloc] initWithTitle:@"Rescan Networks"
                                                        action:@selector(onRescan:)
                                                 keyEquivalent:@"r"];
        rescan.target = self;
        [self.menu addItem:rescan];

        NSString *lastSaved = [[NSUserDefaults standardUserDefaults] stringForKey:kLastSSIDKey];
        if (lastSaved.length > 0 && loadPasswordFromKeychain(lastSaved) != nil) {
            NSMenuItem *forget = [[NSMenuItem alloc] initWithTitle:
                                  [NSString stringWithFormat:@"Forget “%@”", lastSaved]
                                                            action:@selector(onForgetNetwork:)
                                                     keyEquivalent:@""];
            forget.target = self;
            [self.menu addItem:forget];
        }
    }

    [self.menu addItem:[NSMenuItem separatorItem]];

    // Native macOS Bluetooth status section
    NSMenuItem *btItem = [[NSMenuItem alloc] initWithTitle:@"" action:nil keyEquivalent:@""];
    btItem.enabled = NO;
    if (!self.btPresent) {
        btItem.title = @"Bluetooth (0BDA:B009): Kext not loaded";
    } else if (!self.lastBtStatus.fwLoaded) {
        btItem.title = @"Bluetooth (0BDA:B009): Firmware Needed";
    } else if (self.macBtControllerPresent && self.macBtPoweredOn) {
        if (self.macBtAddress.length > 0) {
            btItem.title = [NSString stringWithFormat:@"Bluetooth: On (%@)", self.macBtAddress];
        } else {
            btItem.title = @"Bluetooth: On (macOS Ready)";
        }
    } else if (self.macBtControllerPresent) {
        btItem.title = @"Bluetooth: Off (FW Loaded)";
    } else {
        btItem.title = @"Bluetooth: FW Loaded (Check BlueToolFixup)";
    }
    [self.menu addItem:btItem];

    if (self.btPresent) {
        NSMenuItem *reloadBt = [[NSMenuItem alloc] initWithTitle:@"Reload Bluetooth Firmware"
                                                          action:@selector(onReloadBluetoothFw:)
                                                   keyEquivalent:@""];
        reloadBt.target = self;
        [self.menu addItem:reloadBt];
    }

    NSMenuItem *btSettings = [[NSMenuItem alloc] initWithTitle:@"Open Bluetooth Settings…"
                                                        action:@selector(onOpenBluetoothSettings:)
                                                 keyEquivalent:@""];
    btSettings.target = self;
    [self.menu addItem:btSettings];

    [self.menu addItem:[NSMenuItem separatorItem]];

    NSMenuItem *importFw = [[NSMenuItem alloc] initWithTitle:@"Import Firmware Files (.bin)…"
                                                      action:@selector(onImportFirmware:)
                                               keyEquivalent:@""];
    importFw.target = self;
    [self.menu addItem:importFw];

    NSMenuItem *netSettings = [[NSMenuItem alloc] initWithTitle:@"Open Network Settings…"
                                                         action:@selector(onOpenNetworkSettings:)
                                                  keyEquivalent:@""];
    netSettings.target = self;
    [self.menu addItem:netSettings];

    [self.menu addItem:[NSMenuItem separatorItem]];

    NSMenuItem *loginItem = [[NSMenuItem alloc] initWithTitle:@"Launch at Login"
                                                       action:@selector(onToggleLaunchAtLogin:)
                                                keyEquivalent:@""];
    loginItem.target = self;
    loginItem.state = [self isLaunchAgentEnabled] ? NSControlStateValueOn : NSControlStateValueOff;
    [self.menu addItem:loginItem];

    NSMenuItem *quitItem = [[NSMenuItem alloc] initWithTitle:@"Quit RealtekWiFiBar"
                                                      action:@selector(onQuit:)
                                               keyEquivalent:@"q"];
    quitItem.target = self;
    [self.menu addItem:quitItem];
}

// --- Menu Actions ---

- (void)onRescan:(id)sender {
    (void)sender;
    [self triggerScanInternal:NO];
}

- (void)onReloadBluetoothFw:(id)sender {
    (void)sender;
    BOOL ok = [self uploadBtFirmwareNow];
    self.lastError = ok ? nil : @"BT firmware missing or upload failed";
    __weak typeof(self) weakSelf = self;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(1.0 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
        [weakSelf refreshStateAndAutoLoad];
        [weakSelf rebuildMenu];
    });
}

- (void)onDisconnect:(id)sender {
    (void)sender;
    io_connect_t conn = openKext("RealtekWiFi");
    if (conn != IO_OBJECT_NULL) {
        IOConnectCallMethod(conn, kRtwMethodDisconnect, NULL, 0, NULL, 0, NULL, NULL, NULL, NULL);
        IOServiceClose(conn);
    }
    [self refreshStateAndAutoLoad];
    [self updateIcon];
    [self rebuildMenu];
}

- (void)onForgetNetwork:(id)sender {
    (void)sender;
    NSString *lastSaved = [[NSUserDefaults standardUserDefaults] stringForKey:kLastSSIDKey];
    if (lastSaved.length > 0) {
        deletePasswordFromKeychain(lastSaved);
        [[NSUserDefaults standardUserDefaults] removeObjectForKey:kLastSSIDKey];
    }
    [self rebuildMenu];
}

- (void)onSelectNetwork:(NSMenuItem *)sender {
    NSInteger idx = sender.tag;
    if (idx < 0 || (uint32_t)idx >= self.lastScanList.count) return;
    const struct RtwScanEntry e = self.lastScanList.entries[idx];
    NSString *ssid = [NSString stringWithUTF8String:e.ssid];
    if (ssid.length == 0) return;

    if (e.security == 0) {
        [self connectToSSID:ssid passphrase:@"" remember:NO];
        return;
    }

    BOOL forcePrompt = (([NSEvent modifierFlags] & NSEventModifierFlagOption) != 0);
    NSString *saved = forcePrompt ? nil : loadPasswordFromKeychain(ssid);
    if (saved.length > 0) {
        [self connectToSSID:ssid passphrase:saved remember:NO];
        return;
    }

    [NSApp activateIgnoringOtherApps:YES];
    NSAlert *alert = [[NSAlert alloc] init];
    alert.messageText = [NSString stringWithFormat:@"Join “%@”", ssid];
    alert.informativeText = @"Enter the Wi-Fi password to connect.";
    [alert addButtonWithTitle:@"Join"];
    [alert addButtonWithTitle:@"Cancel"];

    NSView *accessory = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 260, 54)];
    NSSecureTextField *pwField = [[NSSecureTextField alloc] initWithFrame:NSMakeRect(0, 28, 260, 24)];
    pwField.placeholderString = @"Password";
    NSButton *rememberCheck = [NSButton checkboxWithTitle:@"Remember in Keychain" target:nil action:nil];
    rememberCheck.frame = NSMakeRect(0, 2, 260, 20);
    rememberCheck.state = NSControlStateValueOn;
    [accessory addSubview:pwField];
    [accessory addSubview:rememberCheck];

    alert.accessoryView = accessory;
    alert.window.initialFirstResponder = pwField;

    if ([alert runModal] == NSAlertFirstButtonReturn) {
        [self connectToSSID:ssid
                 passphrase:pwField.stringValue ?: @""
                   remember:(rememberCheck.state == NSControlStateValueOn)];
    }
}

- (void)onImportFirmware:(id)sender {
    (void)sender;
    [NSApp activateIgnoringOtherApps:YES];
    NSOpenPanel *panel = [NSOpenPanel openPanel];
    panel.title = @"Select rtw8723d_fw.bin / rtl8723d_fw.bin / rtl8723d_config.bin";
    panel.canChooseFiles = YES;
    panel.canChooseDirectories = NO;
    panel.allowsMultipleSelection = YES;

    if ([panel runModal] == NSModalResponseOK) {
        NSString *dir = userSupportDir();
        NSFileManager *fm = [NSFileManager defaultManager];
        [fm createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:nil error:nil];

        for (NSURL *url in panel.URLs) {
            NSString *dest = [dir stringByAppendingPathComponent:url.lastPathComponent];
            [fm removeItemAtPath:dest error:nil];
            [fm copyItemAtPath:url.path toPath:dest error:nil];
        }
        [self refreshStateAndAutoLoad];
        [self updateIcon];
        if (self.wifiPresent && self.lastWifiStatus.fwLoaded) {
            [self triggerScanInternal:NO];
        } else {
            [self rebuildMenu];
        }
    }
}

- (void)onOpenBluetoothSettings:(id)sender {
    (void)sender;
    [[NSWorkspace sharedWorkspace] openURL:
     [NSURL URLWithString:@"x-apple.systempreferences:com.apple.BluetoothSettings"]];
}

- (void)onOpenNetworkSettings:(id)sender {
    (void)sender;
    [[NSWorkspace sharedWorkspace] openURL:
     [NSURL URLWithString:@"x-apple.systempreferences:com.apple.Network-Settings.extension"]];
}

- (void)onToggleLaunchAtLogin:(id)sender {
    (void)sender;
    NSString *path = launchAgentPath();
    NSFileManager *fm = [NSFileManager defaultManager];
    if ([fm fileExistsAtPath:path]) {
        [fm removeItemAtPath:path error:nil];
    } else {
        NSString *agentsDir = [path stringByDeletingLastPathComponent];
        [fm createDirectoryAtPath:agentsDir withIntermediateDirectories:YES attributes:nil error:nil];
        NSString *execPath = [[NSBundle mainBundle] executablePath];
        if (execPath.length > 0) {
            NSDictionary *plist = @{
                @"Label":            kLaunchAgentLabel,
                @"ProgramArguments": @[execPath],
                @"RunAtLoad":        @YES,
                @"KeepAlive":        @NO,
            };
            [plist writeToFile:path atomically:YES];
        }
    }
    [self rebuildMenu];
}

- (void)onQuit:(id)sender {
    (void)sender;
    [NSApp terminate:nil];
}

@end

int main(int argc, const char *argv[]) {
    (void)argc;
    (void)argv;
    @autoreleasepool {
        NSApplication *app = [NSApplication sharedApplication];
        AppDelegate *delegate = [[AppDelegate alloc] init];
        app.delegate = delegate;
        [app run];
    }
    return 0;
}
