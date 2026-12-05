#ifndef HUAWEI_WMI_HPP
#define HUAWEI_WMI_HPP

#include <IOKit/IOService.h>
#include <IOKit/acpi/IOACPIPlatformDevice.h>

class HuaweiWMI : public IOService {
    OSDeclareDefaultStructors(HuaweiWMI)

public:
    virtual IOService *probe(IOService *provider, SInt32 *score) override;
    virtual bool start(IOService *provider) override;
    virtual void stop(IOService *provider) override;
    virtual void free() override;

    IOReturn callWMIMethod(uint64_t arg,
                           uint8_t *outBuf,
                           uint32_t *outLen,
                           uint8_t *outHwStatus,
                           uint32_t *outIoReturn);

    IOReturn callWMIMethodRaw(const char *methodName,
                              const uint8_t inBytes[64],
                              uint8_t *outBuf,
                              uint32_t *outLen,
                              uint8_t *outHwStatus,
                              uint32_t *outIoReturn);

    const char *getMethodName() const { return fMethodName; }

private:
    IOACPIPlatformDevice *fProvider { nullptr };
    IOLock *fLock { nullptr };
    char fMethodName[8] { "WMAA" };

    void resolveWMIMethodName();
    IOReturn evaluateWMIOnce(const char *methodName,
                             const uint8_t inBytes[64],
                             uint8_t *outBuf,
                             uint32_t *outLen,
                             uint8_t *outHwStatus,
                             uint32_t *outIoReturn);
};

#endif /* HUAWEI_WMI_HPP */
