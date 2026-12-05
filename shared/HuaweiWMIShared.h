#ifndef HUAWEI_WMI_SHARED_H
#define HUAWEI_WMI_SHARED_H

#include <stdint.h>

#ifdef __cplusplus
constexpr uint32_t kWMIPayloadSize    = 0x100;
constexpr uint32_t kACPIFlattenedSize = 4 + kWMIPayloadSize; /* 0x104 */
#else
#define kWMIPayloadSize    0x100u
#define kACPIFlattenedSize (4u + kWMIPayloadSize)
#endif

enum {
    kHuaweiWMISelectorCallMethod = 0,
    kHuaweiWMISelectorGetInfo    = 1,
    kHuaweiWMISelectorCallRaw    = 2,
    kHuaweiWMISelectorCount      = 3
};

struct HuaweiWMICallIn {
    uint64_t arg;
};

struct HuaweiWMICallOut {
    uint32_t ioReturn;
    uint32_t dataLen;
    uint8_t  hwStatus;
    uint8_t  data[256];
};

struct HuaweiWMIRawIn {
    char     methodName[8]; /* Empty string uses resolved WMxx method */
    uint8_t  inBuf[64];
};

typedef struct HuaweiWMICallOut HuaweiWMIRawOut;

struct HuaweiWMIInfoOut {
    char methodName[8];
};

#ifdef __cplusplus
static_assert(sizeof(HuaweiWMICallIn) == 8, "ABI mismatch between kext and CLI");
static_assert(sizeof(HuaweiWMICallOut) == 268, "ABI mismatch between kext and CLI");
static_assert(sizeof(HuaweiWMIRawIn) == 72, "ABI mismatch between kext and CLI");
static_assert(sizeof(HuaweiWMIRawOut) == 268, "ABI mismatch between kext and CLI");
static_assert(sizeof(HuaweiWMIInfoOut) == 8, "ABI mismatch between kext and CLI");
#endif

#endif /* HUAWEI_WMI_SHARED_H */
