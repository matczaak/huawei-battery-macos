# Huawei Battery Control for macOS

battery charge threshold control for Huawei MateBook and Honor MagicBook laptops running macOS 11+

macOS has no built-in ACPI-WMI driver and blocks userspace from evaluating ACPI methods directly. `HuaweiWMI.kext` attaches to the firmware's `HWMI` device and exposes a minimal `IOUserClient` bridge, while `huawei-battery` handles protocol selection and config persistence.

## compatibility

works on x86_64 Intel and AMD Huawei/Honor laptops on macOS 11+ whose DSDT exposes `PNP0C14` with `_UID = "HWMI"` and the Huawei method GUID (`ABBC0F5B-8EA1-11D1-A000-C90629100000`). the kext resolves the `WMxx` method name dynamically from `_WDG`.

check if your laptop has the device before installing:

```bash
ioreg -r -c IOACPIPlatformDevice -l | grep -B 2 -A 6 "HWMI"
```

**tested on:**
- Huawei MateBook 14 (2020) - macOS 26.7.3

older models that only implement `WMI0` without `HWMI`, Apple Silicon Macs, and non-Huawei/Honor laptops are not supported.

## build

requires Xcode or Command Line Tools with the `Kernel.framework` SDK:

```bash
make all
```

## install

### automatic

```bash
./install.sh
```

`install.sh` builds if needed, installs `huawei-battery` to `/usr/local/bin/huawei-battery`, locates your boot drive's EFI partition (override with `EFI_DEV=diskXsY ./install.sh`), swaps `HuaweiWMI.kext` into `EFI/OC/Kexts/`, backs up and updates `config.plist` (`plutil`-validated before replacing), and installs the boot-restore `LaunchDaemon`. reboot afterwards so OpenCore loads the kext.

### manual

> `HuaweiWMI.kext` is ad-hoc signed and must be injected via OpenCore (`EFI/OC/Kexts`). Do not install it into `/Library/Extensions` or `/System/Library/Extensions`.

1. copy `build/HuaweiWMI.kext` to `EFI/OC/Kexts/` and add it under `Kernel -> Add` in `config.plist` (`Arch: x86_64`, `MinKernel: 20.0.0`, `Enabled: true`).
2. install the CLI:
   ```bash
   sudo mkdir -p /usr/local/bin
   sudo cp build/huawei-battery /usr/local/bin/huawei-battery
   ```
3. reboot so OpenCore loads `HuaweiWMI.kext`.
4. optionally enable boot-time restore:
   ```bash
   sudo huawei-battery daemon install
   ```

### uninstall

1. `sudo huawei-battery daemon uninstall`
2. remove `HuaweiWMI.kext` from `EFI/OC/Kexts/` and delete its `Kernel -> Add` entry from `config.plist` (or restore the `.bak.*` backup created by `install.sh`).
3. `sudo rm -rf /usr/local/bin/huawei-battery "/Library/Application Support/HuaweiBatteryControl"` and reboot.

## usage

```bash
# show kext status, hardware thresholds, saved config, and daemon state
sudo huawei-battery status

# set and save limits (stop at 80%, resume at 40%)
sudo huawei-battery 80 40

# disable charge limit
sudo huawei-battery off

# re-apply saved limits manually
sudo huawei-battery restore

# print raw \GBCM / \GBTT probe output
sudo huawei-battery diag

# send a raw WMI value (decimal or 0x... hex)
sudo huawei-battery raw 0x50281003

# manage boot-restore LaunchDaemon
sudo huawei-battery daemon install
sudo huawei-battery daemon uninstall
huawei-battery daemon status
```

## configuration & flags

### choosing the right protocol

1. start with the default (`0x1003` / `0x1103`):
   ```bash
   sudo huawei-battery 80 40
   sudo huawei-battery status
   ```
   if it prints `Success (hwStatus=0)` and `status` reports `lower=40%  upper=80%`, your laptop works with the default protocol.
2. if the default returns a non-zero `hwStatus`, fails to update `status`, or the battery keeps charging past the limit, use `--new` (`0x48011503`, common on MateBook D 14 BIOS 1.17+, MateBook E Go, Honor Hunter v700):
   ```bash
   sudo huawei-battery 80 40 --new
   ```
3. `--sbcm` (`0x1503` / `0x1603`, experimental): intended for newer firmware such as MateBook 16 (`CREM-WXX9`) that ignores `\SBTT` unless charge mode `1..3` is set via `\SBCM`. verify with `sudo huawei-battery diag` first (`\GBCM` should report `ok=yes` with `mode` in `0..4`).
4. `--reset`: sends `(0, 0)` + 1s delay before `(0, 100)` when running `off` (needed on models like `MACH-WX9`).
5. `--legacy` / `--no-reset`: return to default `\SBTT` or clear a saved `--reset` flag.

pass `--new`, `--sbcm`, or `--reset` once and it will be saved in `config.conf` for `off` and `restore`.

### config file

settings are saved atomically to `/Library/Application Support/HuaweiBatteryControl/config.conf`:

```ini
enabled=1
upper=80
lower=40
new_method=0
sbcm_method=0
battery_reset=0
```

- `enabled`: `1` to re-apply `upper`/`lower` on `restore` (including at boot if the `LaunchDaemon` is installed), `0` when disabled via `off`.
- `upper` / `lower`: charge stop and resume percentages (`0 <= lower < upper < 100` when enabled).
- `new_method`: `1` to use `0x48011503` (`--new`).
- `sbcm_method`: `1` to use `\SBCM` (`--sbcm`).
- `battery_reset`: `1` to run the `(0, 0)` + 1s delay reset sequence on `off` (`--reset`).

## credits
developed with assistance from Gemini and DeepSeek (protocol research, code scaffolding, and docs).

- [AceDroidX/HuaweiBatteryControl](https://github.com/AceDroidX/HuaweiBatteryControl) for the Windows WMI command layouts (`0x1003` and `0x48011503`)
- Linux [`huawei-wmi.c`](https://github.com/torvalds/linux/blob/master/drivers/platform/x86/huawei-wmi.c) for the `HWMI` GUID, `_WDG` lookup, `battery_reset` quirk, and `\SBCM`/`\GBCM` behavior
