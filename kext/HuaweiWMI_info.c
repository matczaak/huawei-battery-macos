#include <mach/mach_types.h>

/*
 * Generated automatically by Xcode for KEXT targets, but required explicitly
 * when linking with clang++ -Xlinker -kext -lkmodc++. libkmodc++ supplies
 * _start/_stop to run C++ static initializers (OSMetaClass registration) and
 * expects _realmain/_antimain (0 for pure IOKit drivers with no C entry point).
 */
extern kern_return_t _start(kmod_info_t *ki, void *data);
extern kern_return_t _stop(kmod_info_t *ki, void *data);

KMOD_EXPLICIT_DECL(com.local.driver.HuaweiWMI, "1.0.0", _start, _stop)

__private_extern__ kmod_start_func_t *_realmain = 0;
__private_extern__ kmod_stop_func_t *_antimain = 0;
__private_extern__ int _kext_apple_cc = __APPLE_CC__;
