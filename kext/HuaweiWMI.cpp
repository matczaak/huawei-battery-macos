#include "HuaweiWMI.hpp"
#include "HuaweiWMIShared.h"

#include <IOKit/IOLib.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>

#define super IOService
OSDefineMetaClassAndStructors(HuaweiWMI, IOService)

// GUID 5B 0F BC AB A1 8E D1 11 A0 00 C9 06 29 10 00 00 in ACPI _WDG byte order
static const uint8_t kHWMIMethodGUID[16] = {
    0x5B, 0x0F, 0xBC, 0xAB,
    0xA1, 0x8E,
    0xD1, 0x11,
    0xA0, 0x00,
    0xC9, 0x06, 0x29, 0x10, 0x00, 0x00
};

// _WDG flags bit 1 (0x02): entry describes a WMI method (ACPI-WMI spec)
static const uint8_t kWMIFlagMethod = 0x02;

IOService *HuaweiWMI::probe(IOService *provider, SInt32 *score) {
    IOService *res = super::probe(provider, score);
    if (!res) {
        return nullptr;
    }

    IOACPIPlatformDevice *acpi = OSDynamicCast(IOACPIPlatformDevice, provider);
    if (!acpi) {
        return nullptr;
    }

    // ACPI _UID is authoritative via evaluateObject; AppleACPIPlatform may also
    // pre-cache it in the IORegistry if _UID is a static string/data object.
    OSObject *uidObj = nullptr;
    if (acpi->evaluateObject("_UID", &uidObj) != kIOReturnSuccess || !uidObj) {
        uidObj = acpi->copyProperty("_UID");
    }

    bool matched = false;
    if (uidObj) {
        if (OSString *uidStr = OSDynamicCast(OSString, uidObj)) {
            if (uidStr->isEqualTo("HWMI")) {
                matched = true;
            }
        } else if (OSData *uidData = OSDynamicCast(OSData, uidObj)) {
            const char *bytes = static_cast<const char *>(uidData->getBytesNoCopy());
            uint32_t len = uidData->getLength();
            if (bytes && (len == 4 || (len == 5 && bytes[4] == '\0')) &&
                strncmp(bytes, "HWMI", 4) == 0) {
                matched = true;
            }
        }
        uidObj->release();
    }

    if (!matched) {
        return nullptr;
    }

    if (score) {
        *score += 1000;
    }
    return this;
}

bool HuaweiWMI::start(IOService *provider) {
    if (!super::start(provider)) {
        return false;
    }

    fProvider = OSDynamicCast(IOACPIPlatformDevice, provider);
    if (!fProvider) {
        return false;
    }
    fProvider->retain();

    fLock = IOLockAlloc();
    if (!fLock) {
        fProvider->release();
        fProvider = nullptr;
        return false;
    }

    resolveWMIMethodName();
    setProperty("HuaweiWMIMethod", fMethodName);

    IOLog("HuaweiWMI: started on %s using method %s\n",
          fProvider->getName(), fMethodName);

    registerService();
    return true;
}

void HuaweiWMI::stop(IOService *provider) {
    IOACPIPlatformDevice *oldProvider = nullptr;
    if (fLock) {
        IOLockLock(fLock);
        oldProvider = fProvider;
        fProvider = nullptr;
        IOLockUnlock(fLock);
    } else {
        oldProvider = fProvider;
        fProvider = nullptr;
    }
    if (oldProvider) {
        oldProvider->release();
    }
    super::stop(provider);
}

void HuaweiWMI::free() {
    OSSafeReleaseNULL(fProvider);
    if (fLock) {
        IOLockFree(fLock);
        fLock = nullptr;
    }
    super::free();
}

void HuaweiWMI::resolveWMIMethodName() {
    // Default fallback
    strlcpy(fMethodName, "WMAA", sizeof(fMethodName));

    if (!fProvider) {
        return;
    }

    OSObject *wdgObj = nullptr;
    if (fProvider->evaluateObject("_WDG", &wdgObj) != kIOReturnSuccess || !wdgObj) {
        return;
    }

    OSData *wdgData = OSDynamicCast(OSData, wdgObj);
    if (wdgData) {
        const uint8_t *bytes = static_cast<const uint8_t *>(wdgData->getBytesNoCopy());
        uint32_t len = wdgData->getLength();
        // Each _WDG entry is 20 bytes
        for (uint32_t off = 0; off + 20 <= len; off += 20) {
            const uint8_t *entry = bytes + off;
            if (memcmp(entry, kHWMIMethodGUID, 16) == 0 && (entry[19] & kWMIFlagMethod)) {
                char id0 = static_cast<char>(entry[16]);
                char id1 = static_cast<char>(entry[17]);
                auto isValidAcpiChar = [](char c) {
                    return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z');
                };
                if (isValidAcpiChar(id0) && isValidAcpiChar(id1)) {
                    fMethodName[0] = 'W';
                    fMethodName[1] = 'M';
                    fMethodName[2] = id0;
                    fMethodName[3] = id1;
                    fMethodName[4] = '\0';
                    break;
                }
            }
        }
    }

    wdgObj->release();
}

IOReturn HuaweiWMI::evaluateWMIOnce(const char *methodName,
                                    const uint8_t inBytes[64],
                                    uint8_t *outBuf,
                                    uint32_t *outLen,
                                    uint8_t *outHwStatus,
                                    uint32_t *outIoReturn) {
    uint32_t maxOutLen = outLen ? *outLen : 0;
    if (outLen) {
        *outLen = 0;
    }
    if (outHwStatus) {
        *outHwStatus = 0xFF;
    }
    if (outIoReturn) {
        *outIoReturn = static_cast<uint32_t>(kIOReturnNotReady);
    }
    if (!fProvider || !methodName || !inBytes) {
        return kIOReturnNotReady;
    }

    // huawei-wmi WMxx(instance, method_id, inBuf) parameter slots
    OSNumber *arg0 = OSNumber::withNumber(0ULL, 32);
    OSNumber *arg1 = OSNumber::withNumber(1ULL, 32);
    OSData *arg2 = OSData::withBytes(inBytes, 64);

    if (!arg0 || !arg1 || !arg2) {
        OSSafeReleaseNULL(arg0);
        OSSafeReleaseNULL(arg1);
        OSSafeReleaseNULL(arg2);
        return kIOReturnNoMemory;
    }

    OSObject *params[3] = { arg0, arg1, arg2 };
    OSObject *result = nullptr;

    IOReturn ret = fProvider->evaluateObject(methodName, &result, params, 3);

    arg0->release();
    arg1->release();
    arg2->release();

    if (outIoReturn) {
        *outIoReturn = static_cast<uint32_t>(ret);
    }

    if (ret != kIOReturnSuccess || !result) {
        OSSafeReleaseNULL(result);
        return (ret != kIOReturnSuccess) ? ret : kIOReturnIOError;
    }

    const uint8_t *payload = nullptr;
    uint32_t payloadLen = 0;

    // AppleACPIPlatform returns either a flattened 0x104-byte buffer (4-byte
    // ACPI return-value header, skipped below, + 256-byte WMI payload whose
    // first byte is hwStatus) or a 2-element ACPI Package (OSArray[1]).
    if (OSData *buf = OSDynamicCast(OSData, result)) {
        const uint8_t *raw = static_cast<const uint8_t *>(buf->getBytesNoCopy());
        uint32_t len = buf->getLength();
        if (raw && len == kACPIFlattenedSize) {
            payload = raw + 4;
            payloadLen = kWMIPayloadSize;
        } else if (raw && len > 0) {
            payload = raw;
            payloadLen = (len > kWMIPayloadSize) ? kWMIPayloadSize : len;
        }
    } else if (OSArray *pkg = OSDynamicCast(OSArray, result)) {
        if (pkg->getCount() >= 2) {
            if (OSData *elem1 = OSDynamicCast(OSData, pkg->getObject(1))) {
                payload = static_cast<const uint8_t *>(elem1->getBytesNoCopy());
                payloadLen = elem1->getLength();
                if (payloadLen > kWMIPayloadSize) {
                    payloadLen = kWMIPayloadSize;
                }
            }
        }
    }

    if (!payload || payloadLen == 0) {
        result->release();
        return kIOReturnBadArgument;
    }

    if (outHwStatus) {
        *outHwStatus = payload[0];
    }
    if (outBuf && outLen) {
        uint32_t copyLen = (maxOutLen < payloadLen) ? maxOutLen : payloadLen;
        memcpy(outBuf, payload, copyLen);
        *outLen = copyLen;
    }

    result->release();
    return kIOReturnSuccess;
}

static bool isValidWMIMethodName(const char *name) {
    // Only allow ACPI-WMI WMxx method names (prevents invoking _DIS, _PS3, _EJ0, etc.).
    if (!name || strnlen(name, 8) != 4) {
        return false;
    }
    if (name[0] != 'W' || name[1] != 'M') {
        return false;
    }
    for (int i = 2; i < 4; ++i) {
        char c = name[i];
        bool ok = (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
        if (!ok) {
            return false;
        }
    }
    return true;
}

IOReturn HuaweiWMI::callWMIMethodRaw(const char *methodName,
                                     const uint8_t inBytes[64],
                                     uint8_t *outBuf,
                                     uint32_t *outLen,
                                     uint8_t *outHwStatus,
                                     uint32_t *outIoReturn) {
    if (!fLock) {
        if (outLen) *outLen = 0;
        if (outHwStatus) *outHwStatus = 0xFF;
        if (outIoReturn) *outIoReturn = static_cast<uint32_t>(kIOReturnNotReady);
        return kIOReturnNotReady;
    }
    const char *targetMethod = (methodName && methodName[0] != '\0') ? methodName : fMethodName;
    if (!isValidWMIMethodName(targetMethod)) {
        if (outLen) *outLen = 0;
        if (outHwStatus) *outHwStatus = 0xFF;
        if (outIoReturn) *outIoReturn = static_cast<uint32_t>(kIOReturnBadArgument);
        return kIOReturnBadArgument;
    }

    IOLockLock(fLock);
    IOReturn ret = kIOReturnError;
    uint32_t maxLen = outLen ? *outLen : 0;

    // Some Huawei models require calling HWMI twice if the first call returns
    // non-zero hwStatus; hard IOReturn errors break immediately.
    for (int attempt = 0; attempt < 2; attempt++) {
        uint8_t hwStatus = 0xFF;
        uint32_t len = maxLen;
        ret = evaluateWMIOnce(targetMethod, inBytes, outBuf, &len, &hwStatus, outIoReturn);
        if (outLen) {
            *outLen = len;
        }
        if (outHwStatus) {
            *outHwStatus = hwStatus;
        }
        if (ret != kIOReturnSuccess || hwStatus == 0) {
            break;
        }
    }

    IOLockUnlock(fLock);
    return ret;
}

IOReturn HuaweiWMI::callWMIMethod(uint64_t arg,
                                  uint8_t *outBuf,
                                  uint32_t *outLen,
                                  uint8_t *outHwStatus,
                                  uint32_t *outIoReturn) {
    uint8_t inBytes[64];
    bzero(inBytes, sizeof(inBytes));
    memcpy(inBytes, &arg, sizeof(arg));
    return callWMIMethodRaw(nullptr, inBytes, outBuf, outLen, outHwStatus, outIoReturn);
}
