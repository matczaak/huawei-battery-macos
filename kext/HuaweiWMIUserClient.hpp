#ifndef HUAWEI_WMI_USER_CLIENT_HPP
#define HUAWEI_WMI_USER_CLIENT_HPP

#include <IOKit/IOUserClient.h>
#include "HuaweiWMI.hpp"
#include "../shared/HuaweiWMIShared.h"

class HuaweiWMIUserClient : public IOUserClient {
    OSDeclareDefaultStructors(HuaweiWMIUserClient)

public:
    virtual bool initWithTask(task_t owningTask,
                              void *securityToken,
                              UInt32 type,
                              OSDictionary *properties) override;
    virtual bool start(IOService *provider) override;
    virtual void stop(IOService *provider) override;
    virtual void free() override;
    virtual IOReturn clientClose() override;

    virtual IOReturn externalMethod(uint32_t selector,
                                    IOExternalMethodArguments *arguments,
                                    IOExternalMethodDispatch *dispatch,
                                    OSObject *target,
                                    void *reference) override;

private:
    HuaweiWMI *fProvider { nullptr };
    IOLock *fProviderLock { nullptr };
    task_t fTask { nullptr };

    HuaweiWMI *copyProvider();

    static IOReturn sCallWMIMethod(OSObject *target,
                                   void *reference,
                                   IOExternalMethodArguments *arguments);
    static IOReturn sGetInfo(OSObject *target,
                             void *reference,
                             IOExternalMethodArguments *arguments);
    static IOReturn sCallWMIRaw(OSObject *target,
                                void *reference,
                                IOExternalMethodArguments *arguments);

    IOReturn checkAdminPrivilege() const;
};

#endif /* HUAWEI_WMI_USER_CLIENT_HPP */
