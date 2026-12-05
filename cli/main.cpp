#include <IOKit/IOKitLib.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <iostream>
#include <spawn.h>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

#include "HuaweiWMIShared.h"

namespace {

constexpr const char *kServiceName   = "HuaweiWMI";
constexpr const char *kConfigDir     = "/Library/Application Support/HuaweiBatteryControl";
constexpr const char *kConfigPath    = "/Library/Application Support/HuaweiBatteryControl/config.conf";
constexpr const char *kDaemonLabel   = "com.local.huawei-battery";
constexpr const char *kDaemonPlist   = "/Library/LaunchDaemons/com.local.huawei-battery.plist";
constexpr const char *kInstalledBin  = "/usr/local/bin/huawei-battery";

constexpr uint64_t kCmdBatteryGet    = 0x00001103ULL;
constexpr uint64_t kCmdBatterySet    = 0x00001003ULL;
constexpr uint64_t kCmdBatterySetNew = 0x48011503ULL;
constexpr uint64_t kCmdBatteryGBCM   = 0x00001603ULL;
constexpr uint64_t kCmdBatterySBCM   = 0x00001503ULL;

struct SavedConfig {
    bool exists = false;
    bool enabled = false;
    int upper = 80;
    int lower = 40;
    bool newMethod = false;
    bool sbcmMethod = false;
    bool resetQuirk = false;
};

bool ensureConfigDir() {
    struct stat st {};
    if (stat(kConfigDir, &st) == 0) {
        return S_ISDIR(st.st_mode);
    }
    return mkdir(kConfigDir, 0755) == 0;
}

SavedConfig loadConfig() {
    SavedConfig cfg;
    std::ifstream in(kConfigPath);
    if (!in.is_open()) {
        return cfg;
    }
    auto parseInt = [](const std::string &v, int &out) -> bool {
        if (v.empty() || std::isspace(static_cast<unsigned char>(v[0]))) return false;
        char *end = nullptr;
        errno = 0;
        long val = std::strtol(v.c_str(), &end, 10);
        if (errno != 0 || !end || *end != '\0' || val < INT_MIN || val > INT_MAX) return false;
        out = static_cast<int>(val);
        return true;
    };
    cfg.exists = true;
    std::string line;
    int lineNo = 0;
    while (std::getline(in, line)) {
        ++lineNo;
        if (line.empty()) continue;
        auto eq = line.find('=');
        if (eq == std::string::npos) {
            std::cerr << "Warning: ignoring malformed config line " << lineNo << " in " << kConfigPath << "\n";
            continue;
        }
        std::string key = line.substr(0, eq);
        std::string val = line.substr(eq + 1);
        int parsed = 0;
        if (key == "enabled") {
            if (parseInt(val, parsed)) cfg.enabled = (parsed != 0);
            else std::cerr << "Warning: invalid 'enabled' value on line " << lineNo << " in " << kConfigPath << "\n";
        } else if (key == "upper") {
            if (parseInt(val, parsed)) cfg.upper = parsed;
            else std::cerr << "Warning: invalid 'upper' value on line " << lineNo << " in " << kConfigPath << "\n";
        } else if (key == "lower") {
            if (parseInt(val, parsed)) cfg.lower = parsed;
            else std::cerr << "Warning: invalid 'lower' value on line " << lineNo << " in " << kConfigPath << "\n";
        } else if (key == "new_method") {
            if (parseInt(val, parsed)) cfg.newMethod = (parsed != 0);
            else std::cerr << "Warning: invalid 'new_method' value on line " << lineNo << " in " << kConfigPath << "\n";
        } else if (key == "sbcm_method") {
            if (parseInt(val, parsed)) cfg.sbcmMethod = (parsed != 0);
            else std::cerr << "Warning: invalid 'sbcm_method' value on line " << lineNo << " in " << kConfigPath << "\n";
        } else if (key == "battery_reset") {
            if (parseInt(val, parsed)) cfg.resetQuirk = (parsed != 0);
            else std::cerr << "Warning: invalid 'battery_reset' value on line " << lineNo << " in " << kConfigPath << "\n";
        } else {
            std::cerr << "Warning: unknown config key '" << key << "' on line " << lineNo << " in " << kConfigPath << "\n";
        }
    }
    return cfg;
}

bool writeAll(int fd, const char *buf, size_t len) {
    size_t offset = 0;
    while (offset < len) {
        ssize_t n = ::write(fd, buf + offset, len - offset);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        offset += static_cast<size_t>(n);
    }
    return true;
}

bool atomicWriteFile(const std::string &targetPath, const std::string &data, mode_t mode, bool chownRoot = false) {
    std::string tmpl = targetPath + ".tmp.XXXXXX";
    std::string buf = tmpl;
    int fd = ::mkstemp(&buf[0]);
    if (fd < 0) {
        std::cerr << "Error: cannot create temp file for " << targetPath
                  << " (" << std::strerror(errno) << "). Try running with sudo.\n";
        return false;
    }
    bool ok = writeAll(fd, data.data(), data.size())
           && (::fchmod(fd, mode) == 0)
           && (!chownRoot || ::fchown(fd, 0, 0) == 0)
           && (::fsync(fd) == 0);
    int savedErr = errno;
    ::close(fd);
    if (!ok) {
        std::cerr << "Error: failed writing " << buf << " (" << std::strerror(savedErr) << ").\n";
        ::unlink(buf.c_str());
        return false;
    }
    if (::rename(buf.c_str(), targetPath.c_str()) != 0) {
        std::cerr << "Error: failed to replace " << targetPath << " (" << std::strerror(errno) << ").\n";
        ::unlink(buf.c_str());
        return false;
    }
    return true;
}

bool saveConfig(const SavedConfig &cfg) {
    if (!ensureConfigDir()) {
        std::cerr << "Error: cannot create " << kConfigDir
                  << " (" << std::strerror(errno) << "). Try running with sudo.\n";
        return false;
    }
    std::ostringstream ss;
    ss << "enabled=" << (cfg.enabled ? 1 : 0) << "\n"
       << "upper=" << cfg.upper << "\n"
       << "lower=" << cfg.lower << "\n"
       << "new_method=" << (cfg.newMethod ? 1 : 0) << "\n"
       << "sbcm_method=" << (cfg.sbcmMethod ? 1 : 0) << "\n"
       << "battery_reset=" << (cfg.resetQuirk ? 1 : 0) << "\n";
    return atomicWriteFile(kConfigPath, ss.str(), 0644, false);
}

mach_port_t getIOMainPort() {
#if defined(__MAC_OS_X_VERSION_MIN_REQUIRED) && __MAC_OS_X_VERSION_MIN_REQUIRED >= 120000
    return kIOMainPortDefault;
#else
    return kIOMasterPortDefault;
#endif
}

class WMIClient {
public:
    ~WMIClient() { close(); }

    bool open(int waitSeconds = 0, bool quiet = false) {
        io_service_t service = IO_OBJECT_NULL;
        int attempts = (waitSeconds > 0) ? (waitSeconds * 2) : 1;
        for (int i = 0; i < attempts; ++i) {
            service = IOServiceGetMatchingService(getIOMainPort(),
                                                  IOServiceMatching(kServiceName));
            if (service) break;
            if (i + 1 < attempts) {
                usleep(500000);
            }
        }
        if (!service) {
            if (!quiet) {
                std::cerr << "Error: HuaweiWMI.kext is not loaded (service '"
                          << kServiceName << "' not found).\n"
                          << "Make sure HuaweiWMI.kext is in EFI/OC/Kexts and enabled in config.plist.\n";
            }
            return false;
        }
        kern_return_t kr = IOServiceOpen(service, mach_task_self(), 0, &conn_);
        IOObjectRelease(service);
        if (kr != KERN_SUCCESS || conn_ == IO_OBJECT_NULL) {
            if (!quiet) {
                std::cerr << "Error: IOServiceOpen failed (0x" << std::hex << kr << std::dec << ").\n";
            }
            return false;
        }
        return true;
    }

    void close() {
        if (conn_ != IO_OBJECT_NULL) {
            IOServiceClose(conn_);
            conn_ = IO_OBJECT_NULL;
        }
    }

    bool getInfo(HuaweiWMIInfoOut &info) {
        size_t outSize = sizeof(info);
        kern_return_t kr = IOConnectCallStructMethod(conn_,
                                                     kHuaweiWMISelectorGetInfo,
                                                     nullptr, 0,
                                                     &info, &outSize);
        info.methodName[sizeof(info.methodName) - 1] = '\0';
        return kr == KERN_SUCCESS && outSize == sizeof(info);
    }

    bool call(uint64_t arg, HuaweiWMICallOut &out, bool quiet = false) {
        HuaweiWMICallIn in { arg };
        size_t outSize = sizeof(out);
        kern_return_t kr = IOConnectCallStructMethod(conn_,
                                                     kHuaweiWMISelectorCallMethod,
                                                     &in, sizeof(in),
                                                     &out, &outSize);
        if (kr == kIOReturnNotPrivileged) {
            if (!quiet) {
                std::cerr << "Error: root privileges required. Run with sudo.\n";
            }
            return false;
        }
        if (kr != KERN_SUCCESS) {
            if (!quiet) {
                std::cerr << "Error: WMI call failed (IOReturn=0x"
                          << std::hex << kr << std::dec << ").\n";
            }
            return false;
        }
        if (outSize != sizeof(out)) {
            if (!quiet) {
                std::cerr << "Error: kext/CLI ABI mismatch (got " << outSize
                          << " bytes, expected " << sizeof(out) << ").\n";
            }
            return false;
        }
        return true;
    }

    bool callRaw(const char *methodName,
                 const uint8_t inBuf[64],
                 HuaweiWMIRawOut &out,
                 kern_return_t *outKr = nullptr,
                 bool quiet = false) {
        HuaweiWMIRawIn in {};
        if (methodName && methodName[0] != '\0') {
            std::strncpy(in.methodName, methodName, sizeof(in.methodName) - 1);
        }
        std::memcpy(in.inBuf, inBuf, sizeof(in.inBuf));
        size_t outSize = sizeof(out);
        kern_return_t kr = IOConnectCallStructMethod(conn_,
                                                     kHuaweiWMISelectorCallRaw,
                                                     &in, sizeof(in),
                                                     &out, &outSize);
        if (outKr) {
            *outKr = kr;
        }
        if (kr == kIOReturnNotPrivileged) {
            if (!quiet) {
                std::cerr << "Error: root privileges required. Run with sudo.\n";
            }
            return false;
        }
        if (kr != KERN_SUCCESS) {
            if (!quiet) {
                std::cerr << "Error: WMI raw call failed (IOReturn=0x"
                          << std::hex << kr << std::dec << ").\n";
            }
            return false;
        }
        if (outSize != sizeof(out)) {
            if (outKr) {
                *outKr = kIOReturnIPCError;
            }
            if (!quiet) {
                std::cerr << "Error: kext/CLI ABI mismatch (got " << outSize
                          << " bytes, expected " << sizeof(out) << ").\n";
            }
            return false;
        }
        return true;
    }

    // Call using raw selector if requested, with one-time fallback to legacy selector.
    bool callWithFallback(uint64_t arg,
                          bool preferRaw,
                          HuaweiWMICallOut &out,
                          bool quiet = false,
                          bool logFallback = true) {
        if (preferRaw && !rawUnsupported_) {
            uint8_t inBuf[64] {};
            std::memcpy(inBuf, &arg, sizeof(arg));
            HuaweiWMIRawOut rawOut {};
            kern_return_t kr = KERN_SUCCESS;
            if (callRaw("", inBuf, rawOut, &kr, true)) {
                out.ioReturn = rawOut.ioReturn;
                out.dataLen = rawOut.dataLen;
                out.hwStatus = rawOut.hwStatus;
                std::memcpy(out.data, rawOut.data, sizeof(out.data));
                return true;
            }
            if (kr == kIOReturnNotPrivileged) {
                if (!quiet) {
                    std::cerr << "Error: root privileges required. Run with sudo.\n";
                }
                return false;
            }
            if (kr != kIOReturnUnsupported) {
                if (!quiet) {
                    std::cerr << "Error: WMI raw call failed (IOReturn=0x"
                              << std::hex << kr << std::dec << ").\n";
                }
                return false;
            }
            rawUnsupported_ = true;
            if (logFallback) {
                std::cerr << "Note: raw WMI selector unavailable; falling back to legacy selector.\n";
            }
        }
        return call(arg, out, quiet);
    }

    bool isRawUnsupported() const { return rawUnsupported_; }

private:
    io_connect_t conn_ { IO_OBJECT_NULL };
    bool rawUnsupported_ { false };
};

uint64_t encodeThresholds(int upper, int lower, bool newMethod) {
    uint64_t u = static_cast<uint64_t>(upper) & 0xFFULL;
    uint64_t l = static_cast<uint64_t>(lower) & 0xFFULL;
    if (newMethod) {
        return (u << 40) | (l << 32) | kCmdBatterySetNew;
    }
    return (u << 24) | (l << 16) | kCmdBatterySet;
}

// Note: \SBCM (0x1503) byte layout is inferred from Huawei WMI 0x48011503 and
// has not yet been verified against real CREM-WXX9 hardware via 'diag'.
// Callers must validate 0 <= lower, upper <= 100 before calling.
uint64_t encodeSBCM(int upper, int lower, uint8_t mode, uint8_t paramByte) {
    uint64_t u = static_cast<uint64_t>(upper) & 0xFFULL;
    uint64_t l = static_cast<uint64_t>(lower) & 0xFFULL;
    return kCmdBatterySBCM
         | (static_cast<uint64_t>(mode) << 16)
         | (static_cast<uint64_t>(paramByte) << 24)
         | (l << 32)
         | (u << 40);
}

int runLaunchctl(const char *const argv[], bool quiet = false) {
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    if (quiet) {
        posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
        posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
    }

    pid_t pid = 0;
    int spawnRc = posix_spawn(&pid, "/bin/launchctl", &actions, nullptr,
                              const_cast<char *const *>(argv), environ);
    posix_spawn_file_actions_destroy(&actions);
    if (spawnRc != 0) {
        return -1;
    }

    int status = 0;
    if (waitpid(pid, &status, 0) < 0) {
        return -1;
    }
    if (WIFEXITED(status)) {
        return WEXITSTATUS(status);
    }
    if (WIFSIGNALED(status)) {
        return 128 + WTERMSIG(status);
    }
    return -1;
}

bool isDaemonLoaded() {
    std::string target = std::string("system/") + kDaemonLabel;
    const char *argv[] = {"/bin/launchctl", "print", target.c_str(), nullptr};
    return runLaunchctl(argv, true) == 0;
}

enum class ThresholdReadStatus {
    Ok,
    CallFailed,
    UnsupportedOrInvalid,
    ParseAmbiguous
};

const char *thresholdStatusName(ThresholdReadStatus s) {
    switch (s) {
        case ThresholdReadStatus::Ok: return "ok";
        case ThresholdReadStatus::CallFailed: return "call-failed";
        case ThresholdReadStatus::UnsupportedOrInvalid: return "unsupported";
        case ThresholdReadStatus::ParseAmbiguous: return "parse-ambiguous";
    }
    return "unknown";
}

struct CommandOptions {
    bool newMethod = false;
    bool sbcmMethod = false;
    bool legacyMethod = false;
    bool rawSelector = false;
    bool resetQuirk = false;
    bool noResetQuirk = false;
};

constexpr unsigned kAllowNew    = 1u << 0;
constexpr unsigned kAllowSbcm   = 1u << 1;
constexpr unsigned kAllowRaw    = 1u << 2;
constexpr unsigned kAllowReset  = 1u << 3;
constexpr unsigned kAllowLegacy = 1u << 4;

bool probeGBCM(WMIClient &client,
               bool preferRaw,
               uint8_t &outMode,
               uint8_t &outParam,
               HuaweiWMICallOut *diagOut = nullptr,
               bool logFallback = true) {
    HuaweiWMICallOut out {};
    bool ok = client.callWithFallback(kCmdBatteryGBCM, preferRaw, out, true, logFallback);
    out.dataLen = std::min<uint32_t>(out.dataLen, sizeof(out.data));
    if (diagOut) {
        *diagOut = out;
    }
    if (!ok || out.hwStatus != 0 || out.dataLen < 4) {
        return false;
    }
    // Huawei [status, reserved, mode, param]; valid charge modes are 0..4.
    if (out.data[2] > 4) {
        return false;
    }
    outMode = out.data[2];
    outParam = out.data[3];
    return true;
}

ThresholdReadStatus readHardwareThresholds(WMIClient &client,
                                           bool preferRaw,
                                           int &lower,
                                           int &upper,
                                           HuaweiWMICallOut *diagOut = nullptr,
                                           bool logFallback = true) {
    HuaweiWMICallOut out {};
    bool ok = client.callWithFallback(kCmdBatteryGet, preferRaw, out, true, logFallback);
    out.dataLen = std::min<uint32_t>(out.dataLen, sizeof(out.data));
    if (diagOut) {
        *diagOut = out;
    }
    if (!ok) {
        return ThresholdReadStatus::CallFailed;
    }
    if (out.hwStatus != 0 || out.dataLen < 4) {
        return ThresholdReadStatus::UnsupportedOrInvalid;
    }

    // Standard Huawei layout: [hwStatus, reserved(0), lower, upper]
    if (out.dataLen == 4) {
        lower = out.data[2];
        upper = out.data[3];
        if (lower <= upper && upper <= 100) {
            return ThresholdReadStatus::Ok;
        }
        return ThresholdReadStatus::ParseAmbiguous;
    }

    // Longer payloads (e.g. 256-byte flattened ACPI buffer):
    // Check [hwStatus, reserved(0), lower, upper] first so trailing bytes cannot spoof thresholds.
    if (out.data[1] == 0 && out.data[3] > 0 && out.data[2] <= out.data[3] && out.data[3] <= 100) {
        lower = out.data[2];
        upper = out.data[3];
        return ThresholdReadStatus::Ok;
    }

    // Walk backwards past trailing zeros: handles both [hwStatus, lower, upper, ...]
    // (observed on WMAA 256-byte buffers, e.g. [00 28 50 00 ...]) and (0, 0) when disabled.
    int i = static_cast<int>(out.dataLen) - 1;
    while (i > 0 && !out.data[i]) {
        --i;
    }
    if (i == 0) {
        lower = 0;
        upper = 0;
        return ThresholdReadStatus::Ok;
    }
    if (i == 1) {
        return ThresholdReadStatus::ParseAmbiguous;
    }
    lower = out.data[i - 1];
    upper = out.data[i];
    if (lower > upper || upper > 100) {
        return ThresholdReadStatus::ParseAmbiguous;
    }
    return ThresholdReadStatus::Ok;
}

int cmdStatus(const CommandOptions &opts) {
    WMIClient client;
    bool kextLoaded = client.open(0, true);

    if (kextLoaded) {
        HuaweiWMIInfoOut info {};
        if (client.getInfo(info)) {
            std::cout << "ACPI WMI method : " << info.methodName << "\n";
        }
    } else {
        std::cout << "ACPI WMI method : unavailable (HuaweiWMI.kext not loaded)\n";
    }

    SavedConfig cfg = loadConfig();
    bool checkSbcm = opts.sbcmMethod || (cfg.exists && cfg.sbcmMethod);
    bool preferRaw = opts.rawSelector || checkSbcm;

    int hwLower = -1, hwUpper = -1;
    if (!kextLoaded) {
        std::cout << "Hardware limits : skipped (kext not loaded)\n";
    } else if (geteuid() != 0) {
        std::cout << "Hardware limits : skipped (run with sudo to read)\n";
    } else {
        uint8_t gbcmMode = 0, gbcmParam = 0;
        bool hasGbcm = checkSbcm && probeGBCM(client, preferRaw, gbcmMode, gbcmParam);
        if (checkSbcm && !hasGbcm) {
            std::cout << "SBCM probe      : failed (device may not support \\GBCM)\n";
        }

        switch (readHardwareThresholds(client, preferRaw, hwLower, hwUpper)) {
            case ThresholdReadStatus::Ok:
                if (hasGbcm) {
                    // Per Linux SBCM patch: modes outside 1..3 do not enforce thresholds;
                    // end threshold 0 means 100.
                    if (hwUpper == 0) {
                        hwUpper = 100;
                    }
                    if (gbcmMode < 1 || gbcmMode > 3) {
                        hwLower = 0;
                        hwUpper = 100;
                    }
                    std::cout << "Hardware limits : lower=" << hwLower << "%  upper=" << hwUpper
                              << "% (SBCM mode=" << static_cast<int>(gbcmMode)
                              << ", param=0x" << std::hex << static_cast<int>(gbcmParam) << std::dec << ")\n";
                } else {
                    std::cout << "Hardware limits : lower=" << hwLower << "%  upper=" << hwUpper << "%\n";
                }
                break;
            case ThresholdReadStatus::ParseAmbiguous:
                std::cout << "Hardware limits : parse-ambiguous (unexpected WMI payload shape)\n";
                break;
            case ThresholdReadStatus::CallFailed:
            case ThresholdReadStatus::UnsupportedOrInvalid:
                std::cout << "Hardware limits : unavailable (device may use --new or not support readback)\n";
                break;
        }
    }

    if (cfg.exists) {
        std::cout << "Saved config    : " << (cfg.enabled ? "enabled" : "disabled")
                  << " (lower=" << cfg.lower << "%, upper=" << cfg.upper << "%"
                  << (cfg.newMethod ? ", --new" : "")
                  << (cfg.sbcmMethod ? ", --sbcm" : "")
                  << (cfg.resetQuirk ? ", --reset" : "") << ")\n";
    } else {
        std::cout << "Saved config    : none\n";
    }

    struct stat st {};
    bool daemonPlist = (stat(kDaemonPlist, &st) == 0);
    bool daemonLoaded = daemonPlist && isDaemonLoaded();
    std::cout << "Boot restore    : "
              << (daemonLoaded ? "installed and loaded" : (daemonPlist ? "installed (not loaded)" : "not installed"))
              << "\n";
    return kextLoaded ? 0 : 1;
}

int applyLimits(WMIClient &client, int upper, int lower, bool newMethod, bool preferRaw = false) {
    uint64_t data = encodeThresholds(upper, lower, newMethod);
    std::cout << "Applying limits: upper=" << upper << "% lower=" << lower << "%"
              << (newMethod ? " [--new]" : "")
              << (preferRaw ? " [--raw]" : "")
              << " (cmd=0x" << std::hex << data << std::dec << ")\n";

    HuaweiWMICallOut out {};
    if (!client.callWithFallback(data, preferRaw, out)) {
        return 1;
    }
    if (out.hwStatus != 0) {
        std::cerr << "Warning: firmware returned non-zero status: 0x"
                  << std::hex << static_cast<int>(out.hwStatus) << std::dec << "\n";
        return 1;
    }
    std::cout << "Success (hwStatus=0).\n";
    return 0;
}

int applySBCM(WMIClient &client, int upper, int lower, uint8_t paramByte) {
    constexpr uint8_t kChargeModeEnforce = 1;
    uint64_t cmd = encodeSBCM(upper, lower, kChargeModeEnforce, paramByte);

    std::cout << "Applying limits via \\SBCM: upper=" << upper << "% lower=" << lower
              << "% mode=" << static_cast<int>(kChargeModeEnforce)
              << " param=0x" << std::hex << static_cast<int>(paramByte)
              << " (cmd=0x" << cmd << std::dec << ")\n";

    HuaweiWMICallOut out {};
    if (!client.callWithFallback(cmd, true, out)) {
        return 1;
    }
    if (out.hwStatus != 0) {
        std::cerr << "Warning: \\SBCM returned non-zero status: 0x"
                  << std::hex << static_cast<int>(out.hwStatus) << std::dec << "\n";
        return 1;
    }
    std::cout << "Success (hwStatus=0).\n";
    return 0;
}

int cmdOff(const CommandOptions &opts);

int cmdSet(int upper, int lower, const CommandOptions &opts) {
    if (upper == 0 && lower == 0) {
        std::cerr << "Error: use 'off' to disable, or 'set <upper> <lower>' with 0 < upper.\n";
        return 1;
    }
    if (lower == 0 && upper == 100) {
        return cmdOff(opts);
    }
    if (upper == 100) {
        std::cerr << "Error: use 'off' to disable charge limit, or 'set <upper> <lower>' with upper < 100.\n";
        return 1;
    }
    if (lower < 0 || upper < 0 || lower > 100 || upper >= 100 || lower >= upper) {
        std::cerr << "Error: invalid thresholds (expected 0 <= lower < upper < 100).\n";
        return 1;
    }

    SavedConfig prev = loadConfig();

    WMIClient client;
    if (!client.open()) return 1;

    bool explicitProto = opts.newMethod || opts.sbcmMethod || opts.legacyMethod;
    bool fallbackNew = !opts.legacyMethod && (opts.newMethod || (prev.exists && prev.newMethod));
    bool wantSbcm = !opts.legacyMethod && !opts.newMethod &&
                    (opts.sbcmMethod || (!explicitProto && prev.exists && prev.sbcmMethod));
    bool resetFlag = opts.noResetQuirk ? false : (opts.resetQuirk || (prev.exists && prev.resetQuirk));

    bool usedSbcm = false;
    if (wantSbcm) {
        uint8_t mode = 0, param = 0;
        if (probeGBCM(client, true, mode, param)) {
            if (applySBCM(client, upper, lower, param) != 0) {
                return 1;
            }
            usedSbcm = true;
        } else if (opts.sbcmMethod) {
            std::cerr << "Error: \\GBCM probe failed; aborting because --sbcm was explicitly requested.\n";
            return 1;
        } else {
            std::cerr << "Note: \\GBCM probe failed; falling back to legacy \\SBTT path.\n";
        }
    }

    if (!usedSbcm) {
        if (applyLimits(client, upper, lower, fallbackNew, opts.rawSelector) != 0) {
            return 1;
        }
    }

    SavedConfig cfg;
    cfg.enabled = true;
    cfg.upper = upper;
    cfg.lower = lower;
    cfg.newMethod = !usedSbcm && fallbackNew;
    cfg.sbcmMethod = usedSbcm || (!explicitProto && prev.exists && prev.sbcmMethod);
    cfg.resetQuirk = resetFlag;
    if (!saveConfig(cfg)) {
        return 1;
    }
    std::cout << "Saved to " << kConfigPath << "\n";
    return 0;
}

int cmdOff(const CommandOptions &opts) {
    SavedConfig prev = loadConfig();
    bool explicitProto = opts.newMethod || opts.sbcmMethod || opts.legacyMethod;
    // Preserve prev.newMethod for fallback if --sbcm probe fails, unless --legacy was passed.
    bool fallbackNew = !opts.legacyMethod && (opts.newMethod || (prev.exists && prev.newMethod));
    bool useReset = opts.noResetQuirk ? false : (opts.resetQuirk || (prev.exists && prev.resetQuirk));

    WMIClient client;
    if (!client.open()) return 1;

    bool wantSbcm = !opts.legacyMethod && !opts.newMethod &&
                    (opts.sbcmMethod || (!explicitProto && prev.exists && prev.sbcmMethod));

    bool usedSbcm = false;
    if (wantSbcm) {
        uint8_t mode = 0, param = 0;
        if (probeGBCM(client, true, mode, param)) {
            // Per Linux SBCM patch: write 0/100 as 0/0 through \SBCM in mode 1
            if (applySBCM(client, 0, 0, param) != 0) {
                return 1;
            }
            usedSbcm = true;
        } else if (opts.sbcmMethod) {
            std::cerr << "Error: \\GBCM probe failed; aborting because --sbcm was explicitly requested.\n";
            return 1;
        } else {
            std::cerr << "Note: \\GBCM probe failed; falling back to legacy \\SBTT path.\n";
        }
    }

    if (!usedSbcm) {
        if (useReset) {
            // Models with battery_reset (e.g. MACH-WX9 with --reset) need (0,0) + 1s delay
            if (applyLimits(client, 0, 0, fallbackNew, opts.rawSelector) != 0) {
                std::cerr << "Error: reset step (0, 0) failed; aborting to avoid leaving hardware limit active.\n";
                return 1;
            }
            sleep(1);
        }
        if (applyLimits(client, 100, 0, fallbackNew, opts.rawSelector) != 0) {
            return 1;
        }
    }

    SavedConfig cfg;
    cfg.enabled = false;
    cfg.upper = 100;
    cfg.lower = 0;
    cfg.newMethod = !usedSbcm && fallbackNew;
    cfg.sbcmMethod = usedSbcm || (!explicitProto && prev.exists && prev.sbcmMethod);
    cfg.resetQuirk = useReset;
    if (!saveConfig(cfg)) {
        return 1;
    }
    std::cout << "Battery charge limit disabled and saved.\n";
    return 0;
}

int cmdRestore(const CommandOptions &opts) {
    SavedConfig cfg = loadConfig();
    if (!cfg.exists || !cfg.enabled) {
        std::cout << "No active saved battery limits to restore.\n";
        return 0;
    }
    if (cfg.lower < 0 || cfg.upper <= 0 || cfg.upper >= 100 || cfg.lower >= cfg.upper) {
        std::cerr << "Error: invalid thresholds in " << kConfigPath
                  << " (lower=" << cfg.lower << ", upper=" << cfg.upper
                  << "); refusing to send to hardware.\n";
        return 1;
    }
    WMIClient client;
    if (!client.open(60)) return 1;

    bool wantSbcm = opts.sbcmMethod || (!cfg.newMethod && cfg.sbcmMethod);

    if (wantSbcm) {
        uint8_t mode = 0, param = 0;
        if (probeGBCM(client, true, mode, param)) {
            return applySBCM(client, cfg.upper, cfg.lower, param);
        }
        std::cerr << "Note: \\GBCM probe failed during restore; falling back to legacy \\SBTT path.\n";
    }
    return applyLimits(client, cfg.upper, cfg.lower, cfg.newMethod, opts.rawSelector);
}

std::string formatHexBytes(const uint8_t *data, uint32_t len, uint32_t maxPrint = 32) {
    uint32_t safeLen = std::min<uint32_t>(len, kWMIPayloadSize);
    std::ostringstream ss;
    uint32_t n = std::min<uint32_t>(safeLen, maxPrint);
    for (uint32_t i = 0; i < n; ++i) {
        if (i > 0) ss << ' ';
        char hex[4];
        std::snprintf(hex, sizeof(hex), "%02x", data[i]);
        ss << hex;
    }
    if (safeLen > maxPrint) {
        ss << " ... (" << safeLen << " bytes total)";
    }
    return ss.str();
}

int cmdDiag() {
    WMIClient client;
    bool kextLoaded = client.open(0, true);
    HuaweiWMIInfoOut info {};
    bool hasInfo = kextLoaded && client.getInfo(info);

    std::cout << "=== Huawei Battery Control Diagnostics ===\n";
    std::cout << "Kext loaded         : " << (kextLoaded ? "yes" : "no") << "\n";
    if (hasInfo) {
        std::cout << "Resolved WMI method : " << info.methodName << "\n";
    }

    if (!kextLoaded) {
        std::cout << "Hardware probes     : skipped (kext not loaded)\n";
        return 0;
    }
    if (geteuid() != 0) {
        std::cout << "Hardware probes     : skipped (run with sudo for \\GBCM / \\GBTT reads)\n";
        return 0;
    }

    HuaweiWMICallOut gbcmOut {};
    uint8_t mode = 0, param = 0;
    bool gbcmOk = probeGBCM(client, true, mode, param, &gbcmOut, false);
    std::cout << "Raw WMI selector    : "
              << (client.isRawUnsupported() ? "unsupported (using legacy fallback)" : "supported") << "\n";

    std::cout << "\\GBCM (0x1603)      : ok=" << (gbcmOk ? "yes" : "no")
              << " ioReturn=0x" << std::hex << gbcmOut.ioReturn
              << " hwStatus=0x" << static_cast<int>(gbcmOut.hwStatus)
              << std::dec << " dataLen=" << gbcmOut.dataLen;
    if (gbcmOk) {
        std::cout << " mode=" << static_cast<int>(mode)
                  << " param=0x" << std::hex << static_cast<int>(param) << std::dec;
    }
    if (gbcmOut.dataLen > 0) {
        std::cout << " bytes=[" << formatHexBytes(gbcmOut.data, gbcmOut.dataLen) << "]";
    }
    std::cout << "\n";

    HuaweiWMICallOut gbttOut {};
    int lower = -1, upper = -1;
    ThresholdReadStatus gbttStatus = readHardwareThresholds(client, true, lower, upper, &gbttOut, false);
    std::cout << "\\GBTT (0x1103)      : status=" << thresholdStatusName(gbttStatus)
              << " ioReturn=0x" << std::hex << gbttOut.ioReturn
              << " hwStatus=0x" << static_cast<int>(gbttOut.hwStatus)
              << std::dec << " dataLen=" << gbttOut.dataLen;
    if (gbttStatus == ThresholdReadStatus::Ok) {
        std::cout << " lower=" << lower << "% upper=" << upper << "%";
    }
    if (gbttOut.dataLen > 0) {
        std::cout << " bytes=[" << formatHexBytes(gbttOut.data, gbttOut.dataLen) << "]";
    }
    std::cout << "\n";
    return 0;
}

int cmdRaw(const char *arg, bool preferRaw) {
    if (!arg || !arg[0] || arg[0] == '-' || arg[0] == '+' ||
        std::isspace(static_cast<unsigned char>(arg[0]))) {
        std::cerr << "Error: invalid raw value '" << (arg ? arg : "") << "'.\n";
        return 1;
    }
    char *end = nullptr;
    errno = 0;
    uint64_t val = std::strtoull(arg, &end, 0);
    if (errno == ERANGE || (end && *end != '\0')) {
        std::cerr << "Error: invalid raw value '" << arg << "'.\n";
        return 1;
    }

    WMIClient client;
    if (!client.open()) return 1;

    std::cout << "Sending raw command: " << val << " (0x" << std::hex << val << std::dec << ")\n";
    HuaweiWMICallOut out {};
    if (!client.callWithFallback(val, preferRaw, out)) {
        return 1;
    }
    out.dataLen = std::min<uint32_t>(out.dataLen, sizeof(out.data));
    std::cout << "hwStatus=" << static_cast<unsigned>(out.hwStatus)
              << " dataLen=" << out.dataLen;
    if (out.dataLen > 0) {
        std::cout << " bytes=[" << formatHexBytes(out.data, out.dataLen) << "]";
    }
    std::cout << "\n";
    return (out.hwStatus == 0) ? 0 : 1;
}

int cmdDaemon(const std::string &sub, bool noLoad = false) {
    if (sub == "status") {
        struct stat st {};
        bool exists = (stat(kDaemonPlist, &st) == 0);
        std::cout << "LaunchDaemon plist: " << (exists ? "present" : "not installed")
                  << " (" << kDaemonPlist << ")\n";
        if (exists) {
            std::cout << "LaunchDaemon state: " << (isDaemonLoaded() ? "loaded" : "not loaded") << "\n";
        }
        return 0;
    }

    if (geteuid() != 0) {
        std::cerr << "Error: daemon install/uninstall requires sudo.\n";
        return 1;
    }

    if (sub == "install") {
        struct stat st {};
        if (stat(kInstalledBin, &st) != 0) {
            std::cerr << "Error: " << kInstalledBin << " not found. Copy huawei-battery to "
                      << kInstalledBin << " first.\n";
            return 1;
        }
        std::ostringstream plist;
        plist << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
              << "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
              << "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
              << "<plist version=\"1.0\">\n"
              << "<dict>\n"
              << "\t<key>Label</key>\n"
              << "\t<string>" << kDaemonLabel << "</string>\n"
              << "\t<key>ProgramArguments</key>\n"
              << "\t<array>\n"
              << "\t\t<string>" << kInstalledBin << "</string>\n"
              << "\t\t<string>restore</string>\n"
              << "\t</array>\n"
              << "\t<key>RunAtLoad</key>\n"
              << "\t<true/>\n"
              << "\t<key>ProcessType</key>\n"
              << "\t<string>Background</string>\n"
              << "\t<key>ThrottleInterval</key>\n"
              << "\t<integer>10</integer>\n"
              << "\t<key>StandardOutPath</key>\n"
              << "\t<string>/var/log/huawei-battery.log</string>\n"
              << "\t<key>StandardErrorPath</key>\n"
              << "\t<string>/var/log/huawei-battery.log</string>\n"
              << "</dict>\n"
              << "</plist>\n";
        if (!atomicWriteFile(kDaemonPlist, plist.str(), 0644, true)) {
            return 1;
        }

        if (noLoad) {
            std::cout << "Installed LaunchDaemon plist (will load on next boot): " << kDaemonPlist << "\n";
            return 0;
        }

        std::string target = std::string("system/") + kDaemonLabel;
        const char *bootoutArgv[] = {"/bin/launchctl", "bootout", target.c_str(), nullptr};
        runLaunchctl(bootoutArgv, true);
        const char *bootstrapArgv[] = {"/bin/launchctl", "bootstrap", "system", kDaemonPlist, nullptr};
        int rc = runLaunchctl(bootstrapArgv, false);
        if (rc != 0) {
            std::cerr << "Warning: launchctl bootstrap returned " << rc << "\n";
            return 1;
        }
        std::cout << "Installed and loaded LaunchDaemon: " << kDaemonPlist << "\n";
        return 0;
    }

    if (sub == "uninstall") {
        std::string target = std::string("system/") + kDaemonLabel;
        const char *bootoutArgv[] = {"/bin/launchctl", "bootout", target.c_str(), nullptr};
        runLaunchctl(bootoutArgv, true);
        if (unlink(kDaemonPlist) == 0 || errno == ENOENT) {
            std::cout << "Uninstalled LaunchDaemon.\n";
            return 0;
        }
        std::cerr << "Error: could not remove " << kDaemonPlist << "\n";
        return 1;
    }

    std::cerr << "Unknown daemon subcommand: " << sub << "\n";
    return 1;
}

void printUsage() {
    std::cout <<
R"(huawei-battery - Huawei MateBook / Honor MagicBook battery charge limit CLI

Usage:
  huawei-battery status [--sbcm] [--raw] Show current hardware & saved limits
  sudo huawei-battery set <upper> <lower> [--new | --sbcm | --legacy] [--reset | --no-reset] [--raw]
                                         Set & save charge limits (e.g. 70 40)
  sudo huawei-battery <upper> <lower> [--new | --sbcm | --legacy] [--reset | --no-reset] [--raw]
                                         Shorthand for 'set'
  sudo huawei-battery off [--new | --sbcm | --legacy] [--reset | --no-reset] [--raw]
                                         Disable charge limit (--reset for MACH-WX9)
  sudo huawei-battery restore [--sbcm] [--raw]
                                         Re-apply saved limits to hardware
  sudo huawei-battery diag               Print WMI probe diagnostics
  sudo huawei-battery raw <value> [--raw]
                                         Send raw decimal or 0x... hex command
  sudo huawei-battery daemon install [--no-load]
                                         Auto-restore limits on every boot
  sudo huawei-battery daemon uninstall   Remove boot LaunchDaemon
  huawei-battery daemon status           Check LaunchDaemon status
  huawei-battery --help                  Show this help
)";
}

bool parseOptionFlags(int startIdx, int argc, char *argv[], unsigned allowedMask, CommandOptions &opts) {
    for (int i = startIdx; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--new" && (allowedMask & kAllowNew)) {
            opts.newMethod = true;
        } else if (arg == "--sbcm" && (allowedMask & kAllowSbcm)) {
            opts.sbcmMethod = true;
        } else if (arg == "--legacy" && (allowedMask & kAllowLegacy)) {
            opts.legacyMethod = true;
        } else if (arg == "--raw" && (allowedMask & kAllowRaw)) {
            opts.rawSelector = true;
        } else if (arg == "--reset" && (allowedMask & kAllowReset)) {
            opts.resetQuirk = true;
        } else if (arg == "--no-reset" && (allowedMask & kAllowReset)) {
            opts.noResetQuirk = true;
        } else {
            std::cerr << "Error: invalid or unsupported option '" << arg << "' for this command.\n";
            return false;
        }
    }
    int protoCount = (opts.newMethod ? 1 : 0) + (opts.sbcmMethod ? 1 : 0) + (opts.legacyMethod ? 1 : 0);
    if (protoCount > 1) {
        std::cerr << "Error: --new, --sbcm, and --legacy are mutually exclusive.\n";
        return false;
    }
    if (opts.resetQuirk && opts.noResetQuirk) {
        std::cerr << "Error: --reset and --no-reset are mutually exclusive.\n";
        return false;
    }
    return true;
}

bool parsePercent(const char *s, int &outVal) {
    if (!s || !*s) return false;
    for (const char *p = s; *p; ++p) {
        if (*p < '0' || *p > '9') return false;
    }
    errno = 0;
    char *end = nullptr;
    long v = std::strtol(s, &end, 10);
    if (errno != 0 || !end || *end != '\0' || v < 0 || v > 100) {
        return false;
    }
    outVal = static_cast<int>(v);
    return true;
}

} // namespace

int main(int argc, char *argv[]) {
    CommandOptions opts;
    if (argc == 1) {
        return cmdStatus(opts);
    }

    std::string cmd = argv[1];
    if (cmd == "--help" || cmd == "-h" || cmd == "help") {
        printUsage();
        return 0;
    }
    if (cmd == "status") {
        if (!parseOptionFlags(2, argc, argv, kAllowSbcm | kAllowRaw, opts)) return 1;
        return cmdStatus(opts);
    }
    if (cmd == "diag") {
        if (argc > 2) {
            std::cerr << "Usage: huawei-battery diag\n";
            return 1;
        }
        return cmdDiag();
    }
    if (cmd == "restore") {
        if (!parseOptionFlags(2, argc, argv, kAllowSbcm | kAllowRaw, opts)) return 1;
        return cmdRestore(opts);
    }
    if (cmd == "off") {
        if (!parseOptionFlags(2, argc, argv, kAllowNew | kAllowSbcm | kAllowLegacy | kAllowRaw | kAllowReset, opts)) return 1;
        return cmdOff(opts);
    }
    if (cmd == "raw") {
        if (argc < 3) {
            std::cerr << "Usage: huawei-battery raw <value> [--raw]\n";
            return 1;
        }
        if (!parseOptionFlags(3, argc, argv, kAllowRaw, opts)) return 1;
        return cmdRaw(argv[2], opts.rawSelector);
    }
    if (cmd == "daemon") {
        if (argc == 3) {
            return cmdDaemon(argv[2], false);
        }
        if (argc == 4 && std::string(argv[2]) == "install" && std::string(argv[3]) == "--no-load") {
            return cmdDaemon(argv[2], true);
        }
        std::cerr << "Usage: huawei-battery daemon <install [--no-load]|uninstall|status>\n";
        return 1;
    }
    if (cmd == "set") {
        int upper = 0, lower = 0;
        if (argc < 4 || !parsePercent(argv[2], upper) || !parsePercent(argv[3], lower)) {
            std::cerr << "Usage: huawei-battery set <upper> <lower> [--new | --sbcm | --legacy] [--reset | --no-reset] [--raw]\n";
            return 1;
        }
        if (!parseOptionFlags(4, argc, argv, kAllowNew | kAllowSbcm | kAllowLegacy | kAllowRaw | kAllowReset, opts)) return 1;
        return cmdSet(upper, lower, opts);
    }
    {
        int upper = 0, lower = 0;
        if (argc == 2 && parsePercent(argv[1], upper)) {
            std::cerr << "Error: missing <lower> threshold.\n";
            return 1;
        }
        if (argc >= 3 && parsePercent(argv[1], upper) && parsePercent(argv[2], lower)) {
            if (!parseOptionFlags(3, argc, argv, kAllowNew | kAllowSbcm | kAllowLegacy | kAllowRaw | kAllowReset, opts)) return 1;
            return cmdSet(upper, lower, opts);
        }
    }

    std::cerr << "Unknown command. Try 'huawei-battery --help'.\n";
    return 1;
}
