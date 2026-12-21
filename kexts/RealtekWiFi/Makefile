KEXT_NAME      := RealtekWiFi
BUILD_DIR      ?= build
BUNDLE_DIR     := $(BUILD_DIR)/$(KEXT_NAME).kext
MACOS_DIR      := $(BUNDLE_DIR)/Contents/MacOS
TARGET_BIN     := $(MACOS_DIR)/$(KEXT_NAME)

SDK            ?= $(shell xcrun --sdk macosx --show-sdk-path)
MACKERNELSDK   ?= ../../MacKernelSDK
KHEADERS       := $(SDK)/System/Library/Frameworks/Kernel.framework/Headers
PHEADERS       := $(SDK)/System/Library/Frameworks/Kernel.framework/PrivateHeaders

COMMON_FLAGS   := -arch x86_64 -mmacosx-version-min=10.15 -mkernel -Os \
                  -DKERNEL -DKERNEL_PRIVATE -DDRIVER_PRIVATE -DAPPLE -DNeXT \
                  -fno-builtin -fno-common -Wall -Wextra \
                  -isysroot $(SDK) -I$(MACKERNELSDK)/Headers -I$(KHEADERS) -I$(PHEADERS)

CXXFLAGS       := $(COMMON_FLAGS) -std=c++17 -fapple-kext -fno-exceptions -fno-rtti
CFLAGS         := $(COMMON_FLAGS) -std=c11
LDFLAGS        := -arch x86_64 -mmacosx-version-min=10.15 -isysroot $(SDK) \
                  -L$(MACKERNELSDK)/Library/x86_64 \
                  -Xlinker -kext -nostdlib -lkmodc++ -lkmod -lcc_kext

OBJS           := $(BUILD_DIR)/RealtekHardware.o \
                  $(BUILD_DIR)/Realtek80211.o \
                  $(BUILD_DIR)/RealtekWiFi.o \
                  $(BUILD_DIR)/RealtekUserClient.o \
                  $(BUILD_DIR)/RealtekWiFi_info.o

.PHONY: all clean

all: $(TARGET_BIN)

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/RealtekHardware.o: RealtekHardware.cpp RealtekHardware.hpp RealtekRegs.hpp | $(BUILD_DIR)
	clang++ $(CXXFLAGS) -c RealtekHardware.cpp -o $@

$(BUILD_DIR)/Realtek80211.o: Realtek80211.cpp Realtek80211.hpp RealtekHardware.hpp RealtekRegs.hpp | $(BUILD_DIR)
	clang++ $(CXXFLAGS) -c Realtek80211.cpp -o $@

$(BUILD_DIR)/RealtekWiFi.o: RealtekWiFi.cpp RealtekWiFi.hpp Realtek80211.hpp RealtekHardware.hpp RealtekRegs.hpp | $(BUILD_DIR)
	clang++ $(CXXFLAGS) -c RealtekWiFi.cpp -o $@

$(BUILD_DIR)/RealtekUserClient.o: RealtekUserClient.cpp RealtekUserClient.hpp RealtekWiFi.hpp RealtekRegs.hpp | $(BUILD_DIR)
	clang++ $(CXXFLAGS) -c RealtekUserClient.cpp -o $@

$(BUILD_DIR)/RealtekWiFi_info.o: RealtekWiFi_info.c | $(BUILD_DIR)
	clang $(CFLAGS) -c RealtekWiFi_info.c -o $@

$(TARGET_BIN): $(OBJS) Info.plist
	mkdir -p $(MACOS_DIR)
	clang++ $(LDFLAGS) $(OBJS) -o $@
	cp Info.plist $(BUNDLE_DIR)/Contents/Info.plist
	@echo "[+] Built $(BUNDLE_DIR)"

clean:
	rm -rf $(BUILD_DIR)
