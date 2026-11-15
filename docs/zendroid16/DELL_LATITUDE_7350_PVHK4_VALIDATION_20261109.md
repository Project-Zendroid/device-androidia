# Dell Latitude 7350 Detachable：pvhk4 构建验证与故障定位

日期：2026-11-09。源码根：`/media/ubt/Sources/zendroid16`。用户确认本轮检查的故障是：触屏、音频、电池、音量跳变、关机/重启卡死。

## 验证结论

**`lunch pvhk4-userdebug` 已通过；`make nothing -j2` 已通过，退出码 0。**

低内存重跑的完整结尾为：

```text
[100% 72/72] nothing
Successfully read the makefiles.
#### build completed successfully (14:24 (mm:ss)) ####
```

首次普通执行因主机大量换页而主动停止，随后以临时 Go 内存设置完成 Soong/Kati/Ninja 全流程。原始 soong_build 已恢复，SHA256 与重跑前完全一致。

恢复原始构建工具后，再次运行同一产品的 `make nothing -j2`，**16 秒通过，退出码 0**。该次复用已经生成的构建图，是增量确认；首次完整图生成的通过记录见低内存重跑日志。

五项硬件故障仍未修复验收；本轮确认新产品继承了对应的关键缺口。

正确入口：

```bash
cd /media/ubt/Sources/zendroid16
source build/envsetup.sh
lunch pvhk4-userdebug
make nothing -j2
```

也可用单参数 `lunch pvhk4-bp2a-userdebug`。本树的 Intel lunch wrapper 位于 `vendor/intel/utils_vertical/vendorsetup.sh`，会把二段形式补全为 `pvhk4-bp2a-userdebug`，以 caas 为 BSP 补丁族执行 autopatch，然后对 pvhk4 执行 mixin 更新。

本轮首先尝试的三参数 `lunch pvhk4 trunk_staging userdebug` 失败；wrapper 只把第一个参数传给 aosp_lunch，导致采用不存在的 trunk_staging。这个失败不表示 pvhk4 产品未注册。应使用上面的单参数入口。

构建识别信息已确认：`TARGET_PRODUCT=pvhk4`、`TARGET_BUILD_VARIANT=userdebug`、`TARGET_ARCH=x86_64`、`TARGET_ARCH_VARIANT=silvermont`、`BUILD_ID=BP2A.250605.031.A3`，Soong 的 `DeviceName` 和 `DeviceProduct` 均为 pvhk4。

## 本轮边界及文件变化

- `adb devices -l` 没有设备。本轮没有重新采集平板运行日志，硬件枚举、ACPI 和历史按键事实来自根目录的 `DELL_LATITUDE_7350_DIAGNOSTIC_20261107.md`；本轮重新核对了当前源码与配置。
- 旧报告引用的 `/tmp/dell7350-zd16-audit-20261107/` 已不存在，不能把旧报告里的原始数据当成本轮仍可访问的证据。
- 未执行刷写、root、remount、重启、关机、驱动卸载或运行参数修改；没有手工修改功能代码。
- lunch 正常执行了 autopatch 和 mixin-update。autopatch 日志显示补丁已应用；mixin 重新生成了 pvhk4 的 BoardConfig.mk、device.mk、init.rc、ueventd.rc、AndroidBoard.mk 和 pvhk4.mk。多数变化是段落顺序；PRODUCT_MODEL 按现有模板从 `Latitude 7350` 更新为 `Latitude 7350 Detachable`。
- 新产品目录和 device-specific/pvhk4 mixin 在开始检查时就属于未跟踪文件；caas 等工作树已有大量修改。本轮保留了这些改动，没有 reset、清理 out 或提交。
- lunch 前的两个 pvhk4 目录已归档为 `pub/diagnostics/dell7350-20261109/pvhk4-before.tar.gz`。

## 构建检查的限制与附带发现

1. 产品仍启用 `allow-missing-dependencies: true`；生成的 Soong 配置确认 `Allow_missing_dependencies=true`。nothing 不会执行全量模块编译，缺失依赖可能在实际构建相关目标时才报错；通过不能证明完整镜像可构建、VINTF/SELinux 全部通过或硬件可用。
2. 产品 makefile 中 `TARGET_DEVICE := $(shell basename $(TARGET_DEVICE_DIR))` 在产品解析阶段使用尚未设置的目录，造成两次 basename 告警。最终 Soong 的 DeviceName/DeviceProduct 已正确得到 pvhk4，因此这不是本轮产品识别的阻断。后续可在 Dell 模板中移除这条过早推导，或按明确的 PRODUCT_DEVICE 设置，不能只修改生成文件。
3. mixin 提示公共 graphics/auto/BoardConfig.mk 有非累加的 PRODUCT_COPY_FILES 赋值。本轮不据此认定文件丢失；需要按最终产品变量/安装清单核对，避免直接全局修改共享模板。
4. 主机约 15.1GiB 内存；Soong 首次生成新产品图明显使用 swap。`-j2` 能限制构建任务数，但不等同于限制单个 Soong 进程的内部并发和内存。首次尝试在大量换页、运行 15 分 44 秒后由本轮主动终止，不计为源码错误或自然构建失败。随后仅为 Soong 使用临时启动包装，设置 `GOMEMLIMIT=16GiB GOGC=25` 重跑同一 nothing 目标；包装不改变构建目标和源码，结束时由 trap 恢复原始二进制，随后已校验 SHA256 一致。重跑直接调用 aosp_lunch 选择已生成的同一产品，避免重复 autopatch/mixin。
5. `make_caas.sh` 仍将产品路径、默认 ZIP 和安装器名写死为 caas。后续不能直接用它默认打包 pvhk4，否则会取到旧 caas 产物。它没有参与本轮 nothing 检查。
6. 实际 Kati 输出还有非致命告警：libuefi_ssl_static 的重复 object 规则、checkpoint_gc/无线固件的重复安装规则，以及 make_bootloader_dir 与 media_profiles_V1_0.xml 的只读目录告警。nothing 没有执行这些编译/复制命令，完整构建前应核对规则来源与目标路径。
7. kernelflinger/Android.mk:13 的 `test $(MAJOR_VER) -gt 6` 本轮报空值比较告警；其版本正则只接受一位主版本，后续应兼容多位 Clang 主版本并对空值做处理。本轮该告警没有阻断 nothing。
8. `mixins.spec` 中 boot-arch 的 `target=caas` 还用于 BSP/bootloader 模板选择；不能仅凭字符串残留就机械替换成 pvhk4，应核对该参数的实际语义。

## 内核配置实测

用本树 clang-r547379、预置 make，在临时 O= 目录执行 `olddefconfig`，不改动内核源树或原设备配置。

- base defconfig：Kconfig 解析退出 0；在去掉宿主 cargo 路径的受控工具路径下，与输入 defconfig 的 diffconfig 为空，符合本树的 base config 一致性要求。最初带宿主 rustc 的对照产生 Rust 工具版本探测差异，未当作设备缺陷。
- 合并 `x86_64_defconfig + debug_diffconfig + virt_diffconfig + caas_diffconfig`：解析退出 0。多个旧 debug/virt 符号被 Kconfig 丢弃，详见归档 diffconfig；这不代表启用了对应功能。
- 合并后确认 `PINCTRL_METEORLAKE=n`、`SOUNDWIRE=n`、`SND_SOC_INTEL_USER_FRIENDLY_LONG_NAMES=n`、`INTEL_HID_EVENT=n`、`INTEL_VBTN=n`；`I2C_HID_ACPI=y`、`HID_MULTITOUCH=y` 已存在。
- 虽然产品选择 `tee: false`，caas_diffconfig 仍把 CONFIG_TRUSTY 及相关项设为 y。这是 VM/旧模板残留，需要后续按实际用途清理；没有证据将本轮五项故障归因为它。

另在临时配置测试以下候选片段，Kconfig 解析退出 0，所有请求项均保留，并自动选出 RT1318、RT712 SDCA 与 RT712 SDCA DMIC 等依赖：

```text
CONFIG_PINCTRL_METEORLAKE=y
CONFIG_SOUNDWIRE=m
CONFIG_SOUNDWIRE_INTEL=m
CONFIG_SND_SOC_SOF_INTEL_SOUNDWIRE=m
CONFIG_SND_SOC_INTEL_USER_FRIENDLY_LONG_NAMES=y
CONFIG_SND_SOC_INTEL_SOUNDWIRE_SOF_MACH=m
```

片段和解析后的 `.config` 保存在 `pub/diagnostics/dell7350-20261109/kernel-candidate/`。这是可继续实施的配置候选，尚未应用、完整编译、打包或真机启动；不能声称已修复音频或触摸。generic machine 会自动选择多个其他 codec，这属于其 Kconfig 依赖行为。

## 五项故障在 pvhk4 中的状态

| 故障 | 当前源码结论 | 证据强度/尚缺验证 |
|---|---|---|
| 触屏失效 | MTL pinctrl 仍未启用；旧报告的 WACF3233 依赖 INTC1083 GPIO，所以已知底层阻断仍在 | 旧真机报告 + 本轮配置解析；新内核启动后需重新验证 |
| 扬声器/耳机无声 | legacy HDA 强制加载、SoundWire 缺失、MTL IPC4 固件/拓扑缺失、HAL 写死 PCH，四层问题仍在 | 本轮源码确认；物理 codec 与最终 PCM 路由需真机确认 |
| 电池不识别 | 仍选 Intel vsock Health 服务，本机 BAT0 值会被覆盖；已知电池 sysfs 标签问题也未见 Dell 专用修复 | hook 覆盖行为由源码确认；当前 SELinux 标签/AVC 待真机复测 |
| 音量跳变 | 旧报告有实体按键重复 + 通话流 3.5 步长的证据；当前源码保留相应换算逻辑 | 未重现实体验证，不能宣称唯一根因或固定 50% 已解释 |
| 关机/重启卡死 | Dell 专用 mixin 仍注入强制 triple-fault 的 reboot 参数 | 强嫌疑；缺最后阶段日志，不能认定唯一根因 |

### 1. 触屏：先补 GPIO 提供者

当前 defconfig 第 3366 行关闭 `CONFIG_PINCTRL_METEORLAKE`。本树 `kernel/linux-intel-lts2024/drivers/pinctrl/intel/pinctrl-meteorlake.c:588` 包含 INTC1083 匹配。

旧报告确认 WACF3233 已枚举、I2C 控制器已绑定，但触摸设备留在 deferred probe；ACPI GPIO IRQ 引用 INTC1083，后者没有驱动。现有 I2C HID/多点触摸支持已经存在，优先启用 MTL pinctrl，而不是改 Framework 触摸分发或盲目更换 Wacom 协议驱动。

修复应落在 Dell 专属配置层，并保证 lunch 再生成后仍保留。公共 kernel/gmin64 的 files.spec 会把 config-lts 复制到产品目录；仅修改生成后的 defconfig 存在被覆盖的风险。建议为 Dell 增加独立硬件 diffconfig 并在 device-specific/pvhk4/AndroidBoard.mk 中追加，或者为 Dell 选择独立 cfg_path；先核对复制与依赖规则。

`touch: false` 本身不是本轮触摸失效的充分证据：tablet_core_hardware.xml 已声明 touchscreen/multitouch，真正的已知阻断在 GPIO/内核 probe。驱动成功后仍需验收坐标、全屏、多指、旋转和笔。

### 2. 音频：需要完整 SOF IPC4 + SoundWire 链路

- `device/intel/mixins/groups/audio/project-celadon/init.rc` 有无条件 on boot 的 `snd-intel-dspcfg.ko dsp_driver=1`。pvhk4 生成的 init.rc 仍包含它。仅另设 `vendor.intel.enable.audio=sof-hda`，也没有完成 Dell 所需模块链路；旧 SOF 列表只列到 TGL。
- 合并内核配置没有 SoundWire。已具备 `SND_SOC_SOF_METEORLAKE=m` 并不等于总线、machine、codec 都可用。
- `vendor/linux/firmware` 中只有旧 SOF ADL/CML/CNL 固件和 generic HDA topology，没有本机所需 MTL IPC4 文件。`pci-mtl.c` 要求 `intel/sof-ipc4/mtl/sof-mtl.ri`、`intel/sof-ipc4-lib/mtl` 和 `intel/sof-ace-tplg`。
- 旧报告中 ACPI 的 RT713 + RT1713 + 单 RT1318 链路，对应 `soc-acpi-intel-mtl-match.c:761` 的 `sof-mtl-rt713-l0-rt1318-l1-rt1713-l3.tplg`。
- 本版内核用 `rt712-sdca-sdw.c:396` 匹配 0x713、`rt712-sdca-dmic.c:880` 匹配 0x1713；不能只寻找名为 rt713 的 Kconfig 或模块。
- `hardware/interfaces/audio/aidl/default/primary/StreamPrimary.cpp:189` 仍固定找 PCH，随后按现有 mixer 逻辑找 PCM、失败回退 0。即使 SOF 声卡成功出现，这段逻辑也不会自动接上新 card/PCM。还要接通 mixer/DAPM、输入与耳机插拔。

实施顺序：Dell 独立加载路径 → 按依赖启用并打包 SoundWire/SOF/codec 模块 → 固定版本的 MTL 固件/库/匹配 topology → 启动后确认实际 card/PCM → 按设备选择 HAL card/PCM 和路由。公共音频 mixin 不宜无条件改为 SOF，以免影响 HP 的 HDA 路径。验收要覆盖扬声器、耳机、内置/耳机麦克风和插拔，不能以声卡出现代替实际回放/录音。

### 3. 电池：Health 数据源与 SELinux 必须同时处理

`device/intel/mixins/groups/health/hal/product.mk` 仍选 `android.hardware.health-service.intel`。它链接的 board hook 在 `vendor/intel/hardware/interfaces/health/aidl/libhealthd/healthd_board_default.cpp:177` 启动宿主 vsock 接收线程；没有有效宿主电量时，update 将本机值改为不存在、0%、UNKNOWN，并标记 AC online。

`Health.cpp:294` 的 UpdateHealthInfo 仍调用该 hook，且在没有 mediation 时清掉部分字段。因此，即便 BAT0 可读，Android 仍可能报告无电池。

另一层阻断来自 SELinux：旧报告的 BAT0 路径 `/sys/devices/LNXSYSTM:00/LNXSYBUS:00/PNP0C0A:00/power_supply/BAT0` 没有 sysfs_batteryinfo 标签；当前 health_hal 策略没有对应 Dell 专用标签。thermal/file_contexts:13 仍把整个 /sys/devices/platform 标成 thermal 类型，可能挡住 Health 遍历 AC/UCSI 祖先目录。

推荐 Dell 使用本机 BatteryMonitor 数据源，vsock 仅留在明确的 VM 配置；可评估单独的裸机 Health 实现，或给 Intel 实现加明确的产品选择开关。必须核对 callback、getHealthInfo 和独立 getter 的一致性，并给真实电源节点设置最小范围标签/祖先访问权限。不能只加宽泛 sysfs allow、关闭 enforcing 或仅去掉 vsock hook。BAT0 没有温度字段时不应拿 CPU 温度替代电芯温度。

### 4. 音量：需要实体短按事件定位，暂不打全局 debounce 补丁

旧报告记录实体按键经 AT keyboard/Generic.kl 上报，约 488ms 后 release，中间触发重复；相关片段操作通话流，而媒体流的注入测试正常。当前 `AudioService.java:9451` 仍按 SCO/voice-call 范围换算步长。

缺的是一次明确快速短按的原始 evdev 时间、Framework repeat、被选音量流和前后数值。物理 event 编号会变化，应先从 getevent -lp 或 /proc/bus/input/devices 识别，再同时抓 getevent -lt、AudioService/SystemUI 日志和 dumpsys audio。若 release 本身延迟，继续查驱动/EC；若原始事件正常，再查流选择和 Framework。不能先禁用所有长按或改全局音量步长。

INTEL_HID_EVENT/INTEL_VBTN 未启用是额外适配缺口，但现有实体按键已有 PS/2 路径，启用时还要检查双重上报。

### 5. 重启/关机：先去掉强制覆盖，再采最后阶段日志

`device/intel/mixins/groups/device-specific/pvhk4/BoardConfig.mk:10` 和生成配置都保留 `reboot=a,e,p,t,f`。

本树 `kernel/reboot.c:1075` 对 a/e/p/t 覆盖同一个 reboot_type，最后留下 t，f 设置 reboot_force=1；它不是多个复位方式依次重试。`arch/x86/kernel/reboot.c:779` 与 `:797` 在 force=1 时跳过 machine_shutdown，分别影响重启和关机架构路径。

应在 Dell 独立配置移除整段参数，先用内核默认/DMI 选择做对照。旧日志只覆盖到 init 开始 shutdown，尚不足以定位最终卡死阶段。需要覆盖最后阶段的日志渠道，并在用户在场时分别验证正常 reboot 与 S5 poweroff；仍失败再测试单一 ACPI/EFI 方式及 force=0。pstore/ramoops 或其他日志方案需按实际保留内存和固件支持配置，不能盲填物理地址。本轮没有执行上述运行测试。

## 后续实施和验收顺序

1. Dell 专属 pinctrl 配置，验证 GPIO/触屏 probe 和触摸功能。
2. 本机 Health + 精确 SELinux 标签，验证插电、拔电、再接电时 Android/BAT0 一致。
3. SOF/SoundWire 四层链路，验证实际音频输入、输出和插拔。
4. 实体快速短按抓取后决定音量修复落点。
5. 最后阶段日志准备好后做 reboot 参数对照，分别验收重启与关机。

所有硬件变更都应落到 Dell 配置或明确的产品选择中，并在 lunch 再生成后核对实际输出；本轮完成的是构建入口验证、配置实测和定位，尚未完成五项真机修复验收。

## 证据目录

`pub/diagnostics/dell7350-20261109/`：

- build-first-attempt.log：原始 lunch + make nothing 输出，末尾的 Terminated 是本轮主动停止。
- build-lowmem.log：调整 Go 运行时内存设置后的实际 nothing 输出。
- build-final.log：恢复原始构建工具后的 16 秒增量通过日志。
- build.log：三次验证过程的合并记录。
- lunch.log：首次错误调用的输出，用于说明 wrapper/默认 release 问题。
- pvhk4-before.tar.gz：lunch 前设备配置和 device-specific mixin 的备份。
- soong-product-summary.json：本轮生成的产品身份与依赖容错开关。
- kernel-base-hermetic/：base 配置、日志与空 diffconfig。
- kernel-merged/：合并输入、解析后配置、日志和差异。
- kernel-candidate/：未应用的候选 fragment、解析后配置与差异。

旧真机证据概要见根目录 `DELL_LATITUDE_7350_DIAGNOSTIC_20261107.md`；不要混淆旧 caas 运行证据、本轮 pvhk4 源码检查和未来 pvhk4 镜像运行结果。
