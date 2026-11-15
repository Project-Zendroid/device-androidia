# Latitude 7350 Detachable：五项故障定位记录

日期：2026-11-07。目标由 DMI 确认为 **Dell Latitude 7350 Detachable**，当前产品仍为 `caas`，Android 16 userdebug，内核 `6.12.92-g75d0b3257993`。

本轮通过无线 root ADB 采集运行状态、当前及持久化日志、运行内核配置和 ACPI 表，并与本地源码核对。**遵照用户要求，没有执行关机、重启、休眠、刷写、驱动卸载或替换内核。**音量测试仅临时改变媒体音量，已恢复原来的 `6/15`。没有修改功能代码或 SELinux 策略；本文件是诊断结果，不代表修复已完成。

运行设备的 `/proc/config.gz` 解压后，与 `out/target/product/caas/obj/kernel/.config` **逐字节一致**。因此，下列配置缺项已由运行内核确认，并非只检查了尚未刷入的构建配置。

## 结论概览

| 问题 | 定位结果 | 结论边界 |
|---|---|---|
| 触摸完全失效 | Wacom I2C HID 设备已枚举，但 Meteor Lake GPIO/pinctrl 驱动未启用；设备留在 deferred probe 队列 | 已找到明确的底层阻断；开启后仍须验证触摸、笔与坐标 |
| 扬声器、耳机无声／无插拔反应 | SoundWire 音频硬件被强制走 legacy HDA；内核未启用 SoundWire，MTL 固件与拓扑也未打包 | 多个独立阻断已确认；不能只补一个 Realtek HDA 模块 |
| 电池不识别 | BAT0 正常；SELinux 阻止 Health HAL 读取，Intel board hook 又以虚拟机 vsock 数据覆盖本机信息 | 两层独立故障均已确认 |
| 音量键跳变 | 历史实体按键事件有重复；出问题的片段调节通话音量，步长为 3.5；媒体音量短按测试正常 | 已找到可解释大幅跳变的组合，但没有完整复现“固定到 50%” |
| 关机／重启卡死 | `reboot=a,e,p,t,f` 实际得到 `type=triple, force=1`；绕过正常 x86 machine shutdown；历史日志只保留到 init 开始 shutdown | 强嫌疑配置；没有最后阶段日志，不能断言它是唯一原因，也不能断言 Dell 与 HP 完全同因 |

这些现象主要指向当前 caas 的裸机适配缺口、旧 Intel 平台配置和虚拟机假设。现有证据不足以把它们归因于 KernelFlinger。

## 1. 触屏：缺少 Meteor Lake GPIO/pinctrl

### 运行证据

- `/sys/bus/i2c/devices/i2c-WACF3233:00` 存在，名称 `WACF3233:00`，modalias 为 `acpi:WACF3233:PNP0C50:`。
- 设备位于 `0000:00:15.0/i2c_designware.0/i2c-14/`，I2C 控制器已绑定 `intel-lpss`。
- 触屏没有 `driver` 链接；`/sys/kernel/debug/devices_deferred` 列出 `i2c-WACF3233:00`。
- `/proc/bus/input/devices` 和 `dumpsys input` 中没有触屏输入设备。
- `/sys/bus/platform/devices/INTC1083:00` 存在，但没有绑定驱动；debugfs pinctrl 列表只有表头，没有已注册的 pin controller。
- 运行配置为 `CONFIG_I2C_HID_ACPI=y`、`CONFIG_I2C_HID_CORE=y`、`CONFIG_HID_MULTITOUCH=y`，但 **`CONFIG_PINCTRL_METEORLAKE` 未启用**。

### 源码与 ACPI 对照

设备 DSDT 的 `\_SB.PC00.I2C0.TPL0` 是 HID over I2C 控制器；其 GPIO 中断资源引用 `\_SB.GPI0`。同一 DSDT 的 `GPI0` 在本机对应 ACPI ID `INTC1083`。

[pinctrl-meteorlake.c:586](/media/cyanogen/Sources/zendroid16/kernel/linux-intel-lts2024/drivers/pinctrl/intel/pinctrl-meteorlake.c:586)明确匹配 `INTC1083`。[i2c-core-base.c:518](/media/cyanogen/Sources/zendroid16/kernel/linux-intel-lts2024/drivers/i2c/i2c-core-base.c:518)在获取 ACPI IRQ 时遇到 `-EPROBE_DEFER` 会推迟设备 probe。缺少 GPIO 提供者、无触屏驱动绑定和 deferred 状态构成一致的证据链。

**修复方向：**在 Dell 的内核配置中启用 `CONFIG_PINCTRL_METEORLAKE=y`，保留已有 I2C HID/多点触控支持。下一次获准启动新内核后，先确认 GPIO 绑定、deferred 消失和触屏 input 节点出现，再检查 Android 分类、旋转与笔。不应先改 Framework 触摸事件分发，也不需要因为名称带 Wacom 就先换成另一套 I2C 协议驱动。

## 2. 音频：SoundWire 平台被强制走 legacy HDA

### 本机硬件与实际绑定

音频 PCI 设备为 `8086:7e28`，子系统 `1028:0c64`。当前绑定 `snd_hda_intel`，`/sys/module/snd_intel_dspcfg/parameters/dsp_driver` 为 **`1`**。

ALSA 只有：

```text
card0: Dummy
card1: PCH / HDA Intel PCH
card1 PCM: HDMI 0 (3), HDMI 1 (7), HDMI 2 (8), HDMI 3 (9)
codec: Intel Meteor Lake HDMI
```

没有模拟扬声器、耳机或内置麦克风 PCM，也没有耳机／麦克风插拔 input switch，只有 HDMI/DP switch。Android policy 中声明 speaker 不表示内核已有对应硬件。

本机 ACPI 的活动命名空间实际包含以下 SoundWire 地址，并与内核 MTL 匹配表对应：

| ACPI 节点 | `_ADR` | 内核匹配表名称 |
|---|---|---|
| `SNDW.SWD1` | `0x000031025d071301` | `rt713` |
| `SNDW.SWD0` | `0x000331025d171301` | `rt713-dmic` |
| `SNDW.SWD2` | `0x000130025d131801` | `rt1318-1` |

这是固件声明与驱动表的匹配；尚未启动 SoundWire 总线去读取物理 codec 身份。对应内核 machine/topology 项是 [soc-acpi-intel-mtl-match.c:761](/media/cyanogen/Sources/zendroid16/kernel/linux-intel-lts2024/sound/soc/intel/common/soc-acpi-intel-mtl-match.c:761)的 `sof-mtl-rt713-l0-rt1318-l1-rt1713-l3.tplg`。

### 已确认的四层阻断

1. **加载方式错误。**[caas/init.rc:193](/media/cyanogen/Sources/zendroid16/device/intel/project-celadon/caas/init.rc:193)的无条件 `on boot` 路径以 `dsp_driver=1` 加载 `snd-intel-dspcfg.ko`。这不是只适用于某个机型的选择。另一个 `sof-hda` 分支仍只列到 TGL，没有 MTL 驱动加载。
2. **运行内核没有 SoundWire。**`CONFIG_SOUNDWIRE` 未启用，相应 Intel SoundWire、machine 和 codec 支持不能形成完整链路。虽然 MTL SOF PCI 模块已编译并打包，但没有加载；单独有该 `.ko` 不等于支持本机音频。
3. **固件／拓扑缺失。**设备仅有 `intel/sof/sof-adl.ri`、`sof-cml.ri`、`sof-cnl.ri` 与少数 generic HDA topology。[pci-mtl.c:24](/media/cyanogen/Sources/zendroid16/kernel/linux-intel-lts2024/sound/soc/sof/intel/pci-mtl.c:24)要求 IPC4，默认固件是 `intel/sof-ipc4/mtl/sof-mtl.ri`，库路径 `intel/sof-ipc4-lib/mtl`，拓扑路径 `intel/sof-ace-tplg`。不能只把旧固件目录里补一个同名文件就视为完整。
4. **HAL 仍写死 PCH。**[StreamPrimary.cpp:182](/media/cyanogen/Sources/zendroid16/hardware/interfaces/audio/aidl/default/primary/StreamPrimary.cpp:182)固定查找 `PCH`，按 HDMI jack 查 PCM，找不到则回退 device 0；本机 PCH 恰好没有 PCM 0。SOF 声卡出现后还需按实际 card/PCM 接通音频 HAL、mixer/DAPM 路由和插拔事件。

另有与 ZBook 旧审计相同的 `snd_hda_codec_realtek: Unknown symbol hda_component_*`，说明 HDA 模块加载顺序仍缺依赖；但本机模拟音频由固件声明为 SoundWire，**只修这个 HDA 依赖不能解决 Dell 音频**。

**修复方向：**Dell 专用的 SOF IPC4 + SoundWire 内核配置、按依赖加载模块、匹配的 MTL 固件/库/topology，然后完成 HAL 设备选择和路由。内核 [SoundWire machine Kconfig:506](/media/cyanogen/Sources/zendroid16/kernel/linux-intel-lts2024/sound/soc/intel/boards/Kconfig:506)还要求 `SND_SOC_INTEL_USER_FRIENDLY_LONG_NAMES` 等依赖，应让 Kconfig 解析后核对最终 `.config`，不能只写几个配置名。

耳机插入没有音量设备切换，与当前根本没有耳机 jack 驱动事件相符。音量数值是否变化也取决于两个设备保存的值是否不同，不能仅凭数值是否跳变判断插拔；验收应查看 jack switch、Android 连接设备及实际输出。

## 3. 电池：SELinux 与虚拟机 board hook 双重阻断

### 内核电池正常

采集时 BAT0 报告 `present=1`、`status=Charging`、`capacity=95`、`voltage_now=13387000` µV、`current_now=1253000` µA、`charge_full=3739000` µAh、`charge_now=3553000` µAh。

同时 `dumpsys battery` 为 `present=false`、`level=0`、`voltage=0`、`status=1`，Health AIDL dump 也给出不存在。无需先怀疑 ACPI 电池驱动缺失。

### 阻断一：节点标签不正确

Health 进程域为 `hal_health_default`，系统为 Enforcing。启动日志直接记录：

```text
hal_health_default -> sysfs:file { read } denied，目标 name="type"
hal_health_default -> sysfs_thermal_management:dir { search } denied，目标 name="platform"
healthd: No battery devices found
```

BAT0 的真实路径为 `/sys/devices/LNXSYSTM:00/LNXSYBUS:00/PNP0C0A:00/power_supply/BAT0`，`type/status/capacity` 等仍为 `u:object_r:sysfs:s0`。[平台 Health 策略:13](/media/cyanogen/Sources/zendroid16/system/sepolicy/private/hal_health.te:13)允许读取 `sysfs_batteryinfo`，并不普遍允许读取任意 sysfs 文件。

AC、UCSI 电源节点还受到 [thermal/file_contexts:13](/media/cyanogen/Sources/zendroid16/device/intel/sepolicy/thermal/file_contexts:13)把整个 `/sys/devices/platform` 标成 thermal 类型的影响，Health 连祖先目录遍历也被拒绝。

### 阻断二：board hook 覆盖本机值

[healthd_board_default.cpp:177](/media/cyanogen/Sources/zendroid16/vendor/intel/hardware/interfaces/health/aidl/libhealthd/healthd_board_default.cpp:177)启动 vsock 线程，尝试从宿主 CID 连接端口 14196；本机日志为 `healthd connect failed`。

[同文件:186](/media/cyanogen/Sources/zendroid16/vendor/intel/hardware/interfaces/health/aidl/libhealthd/healthd_board_default.cpp:186)在没有合法宿主电量时，无条件把本机 `BatteryProperties` 改为不存在、0%、UNKNOWN，并强制 AC online。[Health.cpp:292](/media/cyanogen/Sources/zendroid16/vendor/intel/hardware/interfaces/health/aidl/Health.cpp:292)会调用这个 hook；还会在没有 mediation 时清掉 design capacity 等信息。因此，只修 SELinux 后仍会被 hook 覆盖；只去掉 hook，BatteryMonitor 仍读不到节点。

**修复方向：**为本机电源节点设置准确、最小范围的 `sysfs_batteryinfo` 标签并处理祖先 search 权限；实体机使用本机 BatteryMonitor，vsock 仅用于明确的虚拟机场景。核对 callback 与 capacity/current/status 等独立 getter，避免两套数据源不一致。BAT0 没有温度节点，不能用 CPU 温度代替电芯温度；`charge_now` 可作为 charge counter 的明确回退来源，但需同时验证单位与充放电符号。

## 4. 音量跳变：重复按键与通话音量步长叠加

### 本轮可重复的测试

- 媒体音量范围为 `0..15`，step factor 为 1，没有“只有两档”的配置。
- 直接 `cmd media_session volume --stream 3 --adj raise` 得到 `6 -> 7`。
- ADB 注入完整的 volume key DOWN/UP，在低、高音量测试中能保持正常逐级变化：低位从 2 增到 3 后减回 2；高位两次加键从 12 增到 14，再减到 13。
- 第一轮的首次按键只显示 UI，没有调整数值，与 [AudioService.java:13142](/media/cyanogen/Sources/zendroid16/frameworks/base/services/core/java/com/android/server/audio/AudioService.java:13142)在无媒体播放时的 `suppressAdjustment` 逻辑相符。
- 测试后媒体音量已恢复 `6/15`。没有在物理设备旁按实体键。

### 历史日志提供的新证据

保留下来的实体按键来自 AT Translated Set 2 keyboard（deviceId 2），音量加/减 scanCode 为 115/114，使用 `Generic.kl`。共找到 34 组历史按键序列，其中 **31 组持续约 488 ms，并在约 400 ms、450 ms 各产生一次自动重复**；当前 InputDispatcher 配置也为 timeout 400 ms、repeat delay 50 ms。

设备日志 `11-07 02:30:36` 的一组实体 volume-up 明确把 **STREAM_VOICE_CALL** 连续调为 `5 -> 8 -> 12`，随后一组 volume-down 为 `8 -> 5 -> 1`。这不是媒体音量的单级变化。

当前 AudioService 报告通话范围 `1..15`，`indexStepFactor=3.5`。[AudioService.java:9418](/media/cyanogen/Sources/zendroid16/frameworks/base/services/core/java/com/android/server/audio/AudioService.java:9418)在统一 Bluetooth SCO 与 voice-call 音量范围时计算该步长；因此通话音量的一次事件跨 3～4 个显示索引本身有源码依据。叠加重复事件，就能形成大幅跳变。

**尚未确认：**历史的约 488 ms 是硬件/EC 延迟释放，还是当时实际按住了这么久；为什么相关设置场景选择了通话流；用户观察的“50%”是否恰好对应上述数值。不能仅凭这些日志就加入 debounce、禁用所有长按，或修改全局音量步长。

**下一步：**用户返回后，在明确的一次快速短按中同时记录 `getevent -lt /dev/input/event4`、MediaSession/AudioService/SystemUI 日志与前后索引；比较原始 release 时间、Framework repeat、当前音量流和显示值。如果确认延迟释放，再做设备专属输入处理。`CONFIG_INTEL_HID_EVENT`/`CONFIG_INTEL_VBTN` 当前关闭是额外适配缺口，但现有实体按键已通过 PS/2 路径上报，不能直接断言启用它们就修好，亦需避免重复上报。

## 5. 关机／重启：强制 triple-fault 参数是首要嫌疑

### 已证实的运行参数

当前 `/proc/cmdline` 含 `reboot=a,e,p,t,f`，来自 [caas/BoardConfig.mk:321](/media/cyanogen/Sources/zendroid16/device/intel/project-celadon/caas/BoardConfig.mk:321)，其 mixin 来源也在 [device-specific/caas/BoardConfig.mk:10](/media/cyanogen/Sources/zendroid16/device/intel/mixins/groups/device-specific/caas/BoardConfig.mk:10)。运行 sysfs 为：

```text
/sys/kernel/reboot/type  = triple
/sys/kernel/reboot/force = 1
/sys/kernel/reboot/mode  = cold
```

[kernel/reboot.c:1075](/media/cyanogen/Sources/zendroid16/kernel/linux-intel-lts2024/kernel/reboot.c:1075)对 `a/e/p/t` 逐项覆盖同一个 `reboot_type`，最后留下 `t`，再由 `f` 设置强制标志；它**不是按 ACPI、EFI、PCI、triple 顺序试验的列表**。显式 `reboot=` 还会关闭默认的 DMI reboot quirk 选择。

[arch/x86/kernel/reboot.c:775](/media/cyanogen/Sources/zendroid16/kernel/linux-intel-lts2024/arch/x86/kernel/reboot.c:775)在 `force=1` 时跳过正常的 `machine_shutdown()`，关机路径同样受此标志影响。该设置很值得优先做对照，但“跳过 machine_shutdown”并不等于完全跳过 Linux 的全部设备 shutdown，不能据此直接认定最终卡死位置。

### 现有日志能确定到哪里

持久化日志保留了用户此前的关机和重启请求。最近一次重启中，ShutdownThread 的 SystemServerShutdown 约 190 ms 完成，随后 init 收到 `reboot,userrequested` 并进入 shutdown mode。日志之后中断，**没有** `Reboot ending, jumping to kernel`、`Restarting system`、`machine restart` 或最后的 ACPI/S5 结果。日志进程本身会在关机流程中停止，因此这种缺失不能证明卡在 init。

本机启动日志明确为 `ACPI: PM: (supports S0 S5)`；DSDT 有 `_S5`，FADT 宣告 reset register supported，复位寄存器为 SystemIO `0xB2`、值 `0x73`。因此，不能简单归因为“平板没有 ACPI 关机支持”。固件宣告支持也不保证实际执行一定成功。

**下一步需用户在场并允许重启时进行：**先获得能覆盖最后阶段的日志渠道，再对比移除整段 `reboot=a,e,p,t,f`、恢复内核默认选择后的行为；仍失败时，再分别测单一 ACPI/EFI 方式及 `force=0`。同时核对 init、设备 shutdown、syscore 与最终 ACPI/EFI 复位阶段。正常重启和 S5 关机应分别验证，不能用其中一项通过代替另一项。

ZBook 也使用同一 caas 参数，具备共同嫌疑；本轮只连接了 Dell，没有 ZBook 的最后阶段证据，不能宣称两台已确认同根因。

## 建议实施顺序与验收

1. **触屏：**Dell 配置启用 MTL pinctrl。验收 GPIO 和触屏驱动绑定、input 节点、全屏多点触摸、旋转及笔。
2. **电池：**同时修准确标签/目录遍历与 bare-metal Health 数据源。验收接电、拔电、再次接电，Android 与 BAT0 对齐，callback/getter 一致。
3. **音频：**完整启用 SOF/SoundWire、固件与拓扑后接通 HAL。验收扬声器、耳机输出、耳机插拔与内置/耳机麦克风，避免以“声卡出现”替代实际回放/录音。
4. **音量：**先抓实体短按原始事件再决定修复；分别验收媒体与通话流，保留合理长按能力。
5. **重启/关机：**待用户返回并许可，先做默认 reboot 参数对照并采集最后阶段日志。当前不执行。

优先使用 Dell 独立设备配置或准确的机型选择，避免为 Dell 全局改动 ZBook 的 HDA 加载和其他产品。caas 文件带 mixin 生成段，后续若改生成内容，必须同步其来源并核对最终打包产物。

## 原始证据位置

原始数据保存在本机 `/tmp/dell7350-zd16-audit-20261107/`，未提交到源码仓库：

- `device.txt`、`buses.txt`、`platform.txt`：硬件、驱动绑定、BAT0、重启参数。
- `runtime-config`：运行内核完整配置；已与当前构建 `.config` 对比一致。
- `battery.txt`、`health-detail.txt`、`audio*.txt`、`input*.txt`：Android/HAL/input 快照。
- `logcat.txt`、`dmesg.txt`、`persisted-logcat/`：当前日志与约 25 MB 历史日志。
- `physical-volume-summary.txt`、`keyboard-config.txt`、`volume-*.txt`：实体历史键序列、当前重复设置与本轮音量对照。
- `acpi-live.txt`、`acpi/DSDT.aml`、`acpi/DSDT.dsl`、`acpi/FACP.*`：固件声明、活动 ACPI 节点与反汇编结果。
- `final-state.txt`：收尾媒体音量 `6/15`、连续 uptime、boot ID、Health 服务仍在运行。

历史日志包含网络标识等设备信息；本报告仅摘取定位所需字段。`/tmp` 不是长期归档，后续复测前应按需保存这些证据。
