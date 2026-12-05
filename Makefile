SDK := $(shell xcrun --show-sdk-path)
KEXT_HDR := $(SDK)/System/Library/Frameworks/Kernel.framework/Headers
KEXT_BIN := build/HuaweiWMI.kext/Contents/MacOS/HuaweiWMI
CLI_BIN  := build/huawei-battery

KEXT_CFLAGS := -arch x86_64 -mmacosx-version-min=11.0 \
	-mkernel -D__KERNEL__ -DKERNEL -DKERNEL_PRIVATE -DDRIVER_PRIVATE -DAPPLE -DNeXT \
	-fno-common -Wall -Wextra -O2 -I$(KEXT_HDR) -I$(KEXT_HDR)/bsd

KEXT_CXXFLAGS := -arch x86_64 -mmacosx-version-min=11.0 -std=c++17 \
	-mkernel -D__KERNEL__ -DKERNEL -DKERNEL_PRIVATE -DDRIVER_PRIVATE -DAPPLE -DNeXT \
	-fno-exceptions -fno-rtti -fno-common -Wall -Wextra -Wno-unused-parameter -O2 \
	-I$(KEXT_HDR) -I$(KEXT_HDR)/bsd -Ishared

KEXT_LDFLAGS := -arch x86_64 -mmacosx-version-min=11.0 -Xlinker -kext -nostdlib -lkmod -lkmodc++ -lcc_kext

CLI_CXXFLAGS := -arch x86_64 -mmacosx-version-min=11.0 -std=c++17 -Wall -Wextra -O2 -Ishared
CLI_LDFLAGS  := -arch x86_64 -mmacosx-version-min=11.0 -framework IOKit

all: kext cli

kext: $(KEXT_BIN)

$(KEXT_BIN): kext/HuaweiWMI.cpp kext/HuaweiWMI.hpp kext/HuaweiWMIUserClient.cpp kext/HuaweiWMIUserClient.hpp kext/HuaweiWMI_info.c kext/Info.plist shared/HuaweiWMIShared.h
	mkdir -p build/HuaweiWMI.kext/Contents/MacOS
	cp kext/Info.plist build/HuaweiWMI.kext/Contents/Info.plist
	clang $(KEXT_CFLAGS) -c kext/HuaweiWMI_info.c -o build/HuaweiWMI_info.o
	clang++ $(KEXT_CXXFLAGS) -c kext/HuaweiWMI.cpp -o build/HuaweiWMI.o
	clang++ $(KEXT_CXXFLAGS) -c kext/HuaweiWMIUserClient.cpp -o build/HuaweiWMIUserClient.o
	clang++ $(KEXT_LDFLAGS) build/HuaweiWMI_info.o build/HuaweiWMI.o build/HuaweiWMIUserClient.o -o $(KEXT_BIN)
	codesign -s - --force build/HuaweiWMI.kext

cli: $(CLI_BIN)

$(CLI_BIN): cli/main.cpp shared/HuaweiWMIShared.h
	mkdir -p build
	clang++ $(CLI_CXXFLAGS) cli/main.cpp $(CLI_LDFLAGS) -o $(CLI_BIN)

clean:
	rm -rf build

.PHONY: all kext cli clean
