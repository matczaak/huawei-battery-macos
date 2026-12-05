#include "HuaweiWMIUserClient.hpp"
#include <IOKit/IOLib.h>
#include <kern/task.h>

#define super IOUserClient
OSDefineMetaClassAndStructors(HuaweiWMIUserClient, IOUserClient)

bool HuaweiWMIUserClient::initWithTask(task_t owningTask,
                                       void *securityToken,
                                       UInt32 type,
                                       OSDictionary *properties) {
    if (!super::initWithTask(owningTask, securityToken, type, properties)) {
        return false;
    }
    fProviderLock = IOLockAlloc();
    if (!fProviderLock) {
        return false;
    }
    fTask = owningTask;
    if (fTask) {
        task_reference(fTask);
    }
    return true;
}

bool HuaweiWMIUserClient::start(IOService *provider) {
    if (!super::start(provider)) {
        return false;
    }

    HuaweiWMI *prov = OSDynamicCast(HuaweiWMI, provider);
    if (!prov) {
        return false;
    }
    prov->retain();
    IOLockLock(fProviderLock);
    fProvider = prov;
    IOLockUnlock(fProviderLock);
    return true;
}

void HuaweiWMIUserClient::stop(IOService *provider) {
    HuaweiWMI *oldProvider = nullptr;
    if (fProviderLock) {
        IOLockLock(fProviderLock);
        oldProvider = fProvider;
        fProvider = nullptr;
        IOLockUnlock(fProviderLock);
    } else {
        oldProvider = fProvider;
        fProvider = nullptr;
    }
    if (oldProvider) {
        oldProvider->release();
    }
    super::stop(provider);
}

void HuaweiWMIUserClient::free() {
    OSSafeReleaseNULL(fProvider);
    if (fProviderLock) {
        IOLockFree(fProviderLock);
        fProviderLock = nullptr;
    }
    if (fTask) {
        task_deallocate(fTask);
        fTask = nullptr;
    }
    super::free();
}

HuaweiWMI *HuaweiWMIUserClient::copyProvider() {
    if (!fProviderLock) {
        return nullptr;
    }
    IOLockLock(fProviderLock);
    HuaweiWMI *prov = fProvider;
    if (prov && !isInactive() && !prov->isInactive()) {
        prov->retain();
    } else {
        prov = nullptr;
    }
    IOLockUnlock(fProviderLock);
    return prov;
}

IOReturn HuaweiWMIUserClient::clientClose() {
    if (!isInactive()) {
        terminate();
    }
    return kIOReturnSuccess;
}

IOReturn HuaweiWMIUserClient::externalMethod(uint32_t selector,
                                             IOExternalMethodArguments *arguments,
                                             IOExternalMethodDispatch *dispatch,
                                             OSObject *target,
                                             void *reference) {
    static IOExternalMethodDispatch sMethods[kHuaweiWMISelectorCount] = {
        {
            &HuaweiWMIUserClient::sCallWMIMethod,
            0, sizeof(HuaweiWMICallIn),
            0, sizeof(HuaweiWMICallOut)
        },
        {
            &HuaweiWMIUserClient::sGetInfo,
            0, 0,
            0, sizeof(HuaweiWMIInfoOut)
        },
        {
            &HuaweiWMIUserClient::sCallWMIRaw,
            0, sizeof(HuaweiWMIRawIn),
            0, sizeof(HuaweiWMIRawOut)
        }
    };

    if (selector >= kHuaweiWMISelectorCount) {
        return kIOReturnUnsupported;
    }

    return super::externalMethod(selector,
                                 arguments,
                                 &sMethods[selector],
                                 this,
                                 nullptr);
}

IOReturn HuaweiWMIUserClient::checkAdminPrivilege() const {
    // Require root privileges to modify/query hardware WMI.
#if defined(__MAC_OS_X_VERSION_MIN_REQUIRED) && __MAC_OS_X_VERSION_MIN_REQUIRED >= 110000
    // No entitlement-based alternative works for unsigned kexts; keep clientHasPrivilege.
    #pragma clang diagnostic push
    #pragma clang diagnostic ignored "-Wdeprecated-declarations"
#endif
    if (!fTask || clientHasPrivilege(fTask, kIOClientPrivilegeAdministrator) != kIOReturnSuccess) {
        return kIOReturnNotPrivileged;
    }
#if defined(__MAC_OS_X_VERSION_MIN_REQUIRED) && __MAC_OS_X_VERSION_MIN_REQUIRED >= 110000
    #pragma clang diagnostic pop
#endif
    return kIOReturnSuccess;
}

IOReturn HuaweiWMIUserClient::sCallWMIMethod(OSObject *target,
                                             void *reference,
                                             IOExternalMethodArguments *arguments) {
    HuaweiWMIUserClient *me = OSDynamicCast(HuaweiWMIUserClient, target);
    if (!me) {
        return kIOReturnNotAttached;
    }

    HuaweiWMI *prov = me->copyProvider();
    if (!prov) {
        return kIOReturnNotAttached;
    }

    IOReturn priv = me->checkAdminPrivilege();
    if (priv != kIOReturnSuccess) {
        prov->release();
        return priv;
    }

    const HuaweiWMICallIn *in = static_cast<const HuaweiWMICallIn *>(arguments->structureInput);
    HuaweiWMICallOut *out = static_cast<HuaweiWMICallOut *>(arguments->structureOutput);
    if (!in || !out) {
        prov->release();
        return kIOReturnBadArgument;
    }

    bzero(out, sizeof(*out));
    uint32_t len = sizeof(out->data);
    IOReturn ret = prov->callWMIMethod(in->arg,
                                       out->data,
                                       &len,
                                       &out->hwStatus,
                                       &out->ioReturn);
    prov->release();
    out->dataLen = len;
    return ret;
}

IOReturn HuaweiWMIUserClient::sCallWMIRaw(OSObject *target,
                                          void *reference,
                                          IOExternalMethodArguments *arguments) {
    HuaweiWMIUserClient *me = OSDynamicCast(HuaweiWMIUserClient, target);
    if (!me) {
        return kIOReturnNotAttached;
    }

    HuaweiWMI *prov = me->copyProvider();
    if (!prov) {
        return kIOReturnNotAttached;
    }

    IOReturn priv = me->checkAdminPrivilege();
    if (priv != kIOReturnSuccess) {
        prov->release();
        return priv;
    }

    const HuaweiWMIRawIn *in = static_cast<const HuaweiWMIRawIn *>(arguments->structureInput);
    HuaweiWMIRawOut *out = static_cast<HuaweiWMIRawOut *>(arguments->structureOutput);
    if (!in || !out) {
        prov->release();
        return kIOReturnBadArgument;
    }

    char methodBuf[8];
    bzero(methodBuf, sizeof(methodBuf));
    memcpy(methodBuf, in->methodName, sizeof(methodBuf) - 1);

    bzero(out, sizeof(*out));
    uint32_t len = sizeof(out->data);
    IOReturn ret = prov->callWMIMethodRaw(methodBuf,
                                          in->inBuf,
                                          out->data,
                                          &len,
                                          &out->hwStatus,
                                          &out->ioReturn);
    prov->release();
    out->dataLen = len;
    return ret;
}

IOReturn HuaweiWMIUserClient::sGetInfo(OSObject *target,
                                       void *reference,
                                       IOExternalMethodArguments *arguments) {
    HuaweiWMIUserClient *me = OSDynamicCast(HuaweiWMIUserClient, target);
    if (!me) {
        return kIOReturnNotAttached;
    }

    HuaweiWMI *prov = me->copyProvider();
    if (!prov) {
        return kIOReturnNotAttached;
    }

    HuaweiWMIInfoOut *out = static_cast<HuaweiWMIInfoOut *>(arguments->structureOutput);
    if (!out) {
        prov->release();
        return kIOReturnBadArgument;
    }

    bzero(out, sizeof(*out));
    strlcpy(out->methodName, prov->getMethodName(), sizeof(out->methodName));
    prov->release();
    return kIOReturnSuccess;
}
