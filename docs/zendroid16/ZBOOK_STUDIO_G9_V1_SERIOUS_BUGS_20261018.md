# Zendroid 16 首版：ZBook Studio G9 严重问题清单

记录时间：2026-10-18（CST）。设备：HP ZBook Studio 16 inch G9 Mobile Workstation PC；运行镜像：`intel/caas/caas:16/BP2A.250605.031.A3/eng.cyanog:userdebug/test-keys`，内核 `6.12.92-g75d0b3257993`。本清单依据已刷入设备的 root ADB 现场、`dumpsys`、`logcat`、`dmesg`，以及当前源码和打包产物。ADB 经无线连接；未做刷机、重启、休眠、高温、外接设备或破坏性压力测试。短暂开启蓝牙验证后已恢复关闭；音频诊断临时调整的录音 mixer 控件已恢复原值，测试文件和进程已清理。

**范围说明：**这里的“严重”指核心硬件能力失效、系统应用崩溃，或会影响稳定性/能耗的基础配置故障。以下是本轮能证实的清单，不能据此保证不存在尚未触发的故障。每条标明“已证实的事实”和仍需验证的实际体验影响；不把日志中的普通警告直接计为故障。原始现场日志暂存在本机 `/tmp/zbook-g9-zd16-audit-20261018/`，可能含网络标识和其他个人信息，不应直接公开。

## 一、按严重度与处理紧迫度分级

**严重度**：P1 表示已影响核心硬件/系统应用，或基础运行机制有明显缺口；P2 表示配置故障已确认，但实际功能损失还依赖外设或场景验证。**紧迫度**：A 为先修并在下一镜像立即回归，B 为下一轮镜像前定位或修复，C 为具备相应测试条件后处理。严重度与紧迫度分开，避免把单次事件与持续可复现故障等同。

| 紧迫度 | ID | 严重度 | 已证实的现象 | 用户影响 / 尚未验证 | Zendroid 11 复用判断 |
|---|---|---|---|---|---|
| A | G9-03 | P1 | **用户确认内置扬声器完全无声**；Realtek 音频模块 `snd-hda-codec-realtek.ko` 因缺少 `hda_component_*` 符号未加载，实机绑定 generic codec | Android AudioTrack 能打开真实 PCH 声卡的播放 PCM，故故障位于其后续 codec、mixer 或功放链路的可能性较高；耳机和麦克风仍未完成体验验证 | **11 的 X1 麦克风补丁不宜直接复用**；可复用分层排查方法，先修 16 的模块依赖，再验证 G9 专属路由 |
| A | G9-01 | P1 | 内核 BAT0 正在充电、容量 44%，Android BatteryService 却报告 `present=false, level=0, voltage=0` | 电量显示、电池设置与功耗统计错误；拔电后的系统策略尚未测 | **思路可复用，代码不能直接移植**：11 是 HIDL 2.1，16 是 AIDL；须让 AIDL Health 读取本机 `power_supply`，再移植有来源的能量/电流估算 |
| A | G9-04 | P1 | 进入“紧急求救”设置时 `com.android.settings` 因缺少 `com.android.emergency.gesture` Provider 崩溃 | 该设置页无法使用；急救手势本身是否可用未测 | **无直接复用**：Android 16 Settings/SettingsLib 与 11 不同，应在 16 树处理依赖或隐藏不可用入口 |
| B | G9-02 | P1 | `thermal-daemon` 被产品配置引用，但已刷镜像和当前 `out` 均没有可执行文件；服务没有运行 | 设备专属的用户空间限功率/风扇策略没有运行；固件/内核保护仍可能生效，高温行为未测 | **策略设计可复用，需按 HP 重做**：11 的 ThinkPad 风扇路径、阈值和 RAPL 数值不可照搬 |
| B | G9-05 | P1 | Android 试图写 `/dev/cpuset/top-app/cgroup.procs`，该文件不存在，前台进程的 **cpuset** 切组持续失败 | CPU controller 的 v1 分组仍可工作；cpuset 失效可能影响响应和耗电，量化损失未测 | **仅复用排查方法**：11 的 v1 task profile 补丁不能用于 16 的 cpuset v2；需按 16 实际挂载重配 |
| B | G9-07 | P1，单次事件 | Wi-Fi 在屏幕亮、RSSI 约 −61 dBm 时断连，约 5 分钟没有自动恢复，后经设置手动连接成功；无线 ADB 随之中断 | 网络和远程调试可用性受影响；仅观察到一次，尚不能归因于驱动、AP 或系统重连策略 | **无现成修复可移植**：11 的 NMB271 WLAN 配置是另一平台；复用日志比对和重连验证方法 |
| C | G9-06 | P2 | USB gadget 配置反复重试：`f1` 已存在、写 UDC 返回 busy；设备 `/sys/class/udc` 为空 | 当前无线 ADB 可用；有线设备模式/有线 ADB 可能不可用，需接线实测。日志持续刷屏 | **无直接复用**：需识别 G9 的 USB 角色/UDC 能力，再决定关闭 gadget 或正确配置；不应照搬 11 的通用 init |

G9-07 是已发生但尚未复现的事件，根因可信度低于其他条目；G9-06 的设备模式影响还需要插线验证。以下逐项记录证据和迁移入口，便于跨设备跟踪。

## 二、逐项证据与 Zendroid 11 复用边界

### 紧迫度 A：当前功能已失效

#### G9-03 内置扬声器无声，Realtek 音频模块加载失败

- 用户实测确认 Android 中内置扬声器播放系统提示音或视频时**完全无声**。开机日志显示 `snd_hda_codec_realtek: Unknown symbol hda_component_manager_init/free/bind/... (err -2)`。`lsmod` 只有 `snd_hda_codec_generic`，没有 `snd_hda_codec_realtek` 或 `snd_hda_scodec_component`。实际声卡 `HDA Intel PCH` 的 codec ID 为 `0x10ec0245`，被识别成 `Realtek Generic`。
- 一次临时 Java `AudioTrack` 测试以 48 kHz 播放安静的 1 kHz 正弦波 4 秒，初始化成功且提交了 192000 帧。播放期间音频 HAL 进程打开了真实声卡的 `/dev/snd/pcmC1D0p`；[AIDL Primary Stream](/media/cyanogen/Sources/zendroid16/hardware/interfaces/audio/aidl/default/primary/StreamPrimary.cpp:182)也按 `PCH` 查找声卡。因此“Android 误把播放送到 Dummy card0”的猜测已排除，不能据此移植 11 的旧 audio HAL。PCM 被打开也**不能证明模拟输出或扬声器功放已工作**。
- [caas init.rc](/media/cyanogen/Sources/zendroid16/device/intel/project-celadon/caas/init.rc:141)的三个音频加载路径都在未加载 `snd-hda-scodec-component.ko` 时直接 `insmod snd-hda-codec-realtek.ko`；镜像的 `modules.dep` 明确把前者列为后者的依赖。优先修依赖顺序/使用能处理依赖的加载机制，再确认 codec 已由 Realtek 驱动绑定。当前 boot 时已经绑定 generic，在线补载不等于能无损切换，建议在下一镜像上验证。
- 实机 mixer 中 `Speaker Playback Switch=On`、`Speaker Playback Volume=87`；仅靠这两个读数不能排除隐藏的 codec 引脚、EAPD/功放或 ACPI 路由问题。内置录音默认 `Capture Switch=Off`、`Capture Volume=0`：直接 `tinycap` 在默认状态下全零；临时开启并设音量 40 后只录到低幅噪声，没有进行可确认的人声试录，**不能判定麦克风是否故障**。控件随后已恢复为 Off/0。
- 11 的 [X1 麦克风排查](/media/cyanogen/Sources/zendroid11/x1-runtime-audit-20261010.md)展示了前台录音与 PCM 分层验证方法；X1 的 codec、声卡拓扑和补丁不适用于 G9。后续需分别测扬声器、3.5 mm、内置麦克风、HDMI/蓝牙音频，并在载入 Realtek 模块后核对引脚、mixer 和功放。

#### G9-01 电池被报告为不存在

- 实机 `cat /sys/class/power_supply/BAT0/uevent`：`PRESENT=1`、`STATUS=Charging`、`CAPACITY=44`、`VOLTAGE_NOW=12005000`、`ENERGY_NOW=27977000` µWh；`dumpsys battery` 同时显示 `present: false`、`level: 0`、`voltage: 0`、`status: 1`。日志有 `healthd connect failed`、`No battery devices found`、`Unexpected battery voltage (0 mV)`。
- 当前 [AIDL Health board hook](/media/cyanogen/Sources/zendroid16/vendor/intel/hardware/interfaces/health/aidl/libhealthd/healthd_board_default.cpp:177)启动 vsock 接收线程，并在没有转发电量时把电池设为不存在。实体机虽然已有 BAT0 节点，hook 却没有用它作回退。[AIDL Health getter](/media/cyanogen/Sources/zendroid16/vendor/intel/hardware/interfaces/health/aidl/Health.cpp:93)仍直接走 BatteryMonitor，修回调字段时也要检查独立属性查询。
- 11 的 [电池 HAL 修复记录](/media/cyanogen/Sources/zendroid11/nmb271-battery-hal-minimal-20261010.md)提供了单位、符号、边界与 getter 的验证方法，可作为设计参考。它针对 ThinkPad 的 HIDL 2.1 和不同 BAT0 字段；在 16 上应先恢复 present/容量/电压/状态，再处理可估算的电流/充满时间。BAT0 没有 TEMP，不能用 CPU 或充电器温度冒充电芯温度。
- 验收：接电、拔电、再次接电三态中，`dumpsys battery` 与 BAT0 对应；无电池误报和 0 mV 的 PowerStats 错误；AIDL 属性 getter 的单位与状态正确。

#### G9-04 紧急求救设置崩溃

- 12:23:30 的 crash buffer：`FATAL EXCEPTION: main`，`com.android.settings/.SubSettings` 恢复时 `IllegalArgumentException: Unknown authority com.android.emergency.gesture`；堆栈落在 `EmergencyNumberUtils.getEmergencyGestureEnabled()` → `EmergencyGestureEntrypointPreferenceController.getSummary()`。设备 `pm list packages` 没有 `com.android.emergency`。
- [SettingsLib](/media/cyanogen/Sources/zendroid16/frameworks/base/packages/SettingsLib/EmergencyNumber/src/com/android/settingslib/emergencynumber/EmergencyNumberUtils.java:148)直接调用 Provider；[Settings controller](/media/cyanogen/Sources/zendroid16/packages/apps/Settings/src/com/android/settings/emergency/EmergencyGestureEntrypointPreferenceController.java:94)刷新摘要时没有处理 Provider 缺失。可选择补齐并验证相应 EmergencyInfo/Provider，或在不支持该能力的产品上隐藏入口并让代码安全降级。修完需手动进入该设置页验证不崩溃。

### 紧迫度 B：下一轮镜像前定位或修复

#### G9-02 温控守护进程缺失

- 产品 [device.mk](/media/cyanogen/Sources/zendroid16/device/intel/project-celadon/caas/device.mk:681)声明 `PRODUCT_PACKAGES += thermal-daemon`；[init.rc](/media/cyanogen/Sources/zendroid16/device/intel/project-celadon/caas/init.rc:549)配置服务，并要求 `sys.boot_completed=1 && vendor.thermal.enable=1` 启动。现场两个属性均为 `1`，但 `init.svc.thermal-daemon` 不存在、进程列表无守护进程、`/vendor/bin/thermal-daemon` 不存在；当前 `out/target/product/caas/vendor/bin/` 同样不存在此文件。当前 16 树也没有 `external/thermal_daemon/` 目录。
- AIDL Thermal HAL 仍运行，报告 CPU 约 57°C，并给出 99°C severe / 108°C critical 阈值；这证明 **HAL 存在**，不能证明用户空间限功率策略有效。现有通用 `thermal-conf.xml` 以 NUC 型号匹配，不包含 `HP ZBook Studio...`。
- 可借鉴 11 的 [温控方案](/media/cyanogen/Sources/zendroid11/nmb271-minimal-fixes-20261009.md)和 [thermal_daemon 实现](/media/cyanogen/Sources/zendroid11/external/thermal_daemon/)的启动、回读、滞回及 RAPL 验证。ZBook 的风扇/ACPI/功率平台不同，必须先枚举真实节点与固件能力，独立制定阈值、权限和配置。还要解决 16 构建中模块缺席的问题。
- 验收：镜像包含可执行文件，init 服务运行且不反复退出；匹配 ZBook 配置；在安全温区内能观察限值写入与恢复。高温档必须另做受控测试，不能从当前快照推断安全性。

#### G9-05 cpuset 分组指向不存在的 v1 节点

- 现场多次出现 `SetCgroup::ExecuteForProcess: failed to open /dev/cpuset/top-app/cgroup.procs: No such file or directory`。`/dev/cpuset/top-app` 只是目录，没有 `tasks` 或 `cgroup.procs`；`/proc/mounts` 没有 cpuset v1 挂载。`/sys/fs/cgroup` 为 cgroup2，`cgroup.controllers` 包含 `cpuset memory`。内核 [配置](/media/cyanogen/Sources/zendroid16/device/intel/project-celadon/caas/config-lts/linux-intel-lts2024/x86_64_defconfig:213)明确 `CONFIG_CPUSETS=y`、`CONFIG_CPUSETS_V1` 未启用。`/proc/<pid>/cgroup` 同时显示 CPU v1 的 `cpu:/top-app`，所以故障范围应限定为 cpuset 配置，不能说所有前台 CPU 分组均失效。
- 11 的 [调度修复记录](/media/cyanogen/Sources/zendroid11/nmb271-scheduling-minimal-20261010.md)强调先验证控制器实际挂载，再映射 task profile，这个原则可复用；其目标仍是 11 的 cgroup v1 路径，不能直接复制。16 应检查系统和 vendor 的 `cgroups.json`、`task_profiles.json`、libprocessgroup 与 init，并在 v2 实际层级上验证 top-app/foreground/background 写入。
- 验收：切换前台应用不再报错，目标进程出现在正确 cgroup，分组对应的 CPU 集和性能策略能被回读；不要只以 JSON 成功解析作为通过。

#### G9-07 Wi-Fi 意外断连且未自动恢复（一次现场事件）

- `dumpsys wifi` 记录 12:35:57.478 的 `NETWORK_DISCONNECTION_EVENT local_gen=true reason=4:DISASSOC_DUE_TO_INACTIVITY`，当时 `screenOn=true`、RSSI −61 dBm、评分 60；`logcat` 同时记录 `wlan0: Connection to AP ... lost` 和 `AdbDebuggingManager: Network disconnected. Disabling adbwifi.`。这解释了本次 ADB 中断，不应误记为已证实的休眠故障。
- 到 12:41:04.622，日志才出现 `com.android.settings` 由 UID 1000 发起的 `CMD_CONNECT_NETWORK`，随后恢复连接；期间没有看到成功的自动重连。约 5 分钟的网络不可用属于严重现场事件，但目前只有一次，AP 主动断开、Intel `iwlwifi` 驱动、本机电源管理与 Android 自动连接逻辑都还没有被排除。
- 应保留 Wi-Fi 详细事件与内核 `iwlwifi`/mac80211 日志，在屏幕亮/灭、接电/电池、AP 稳定条件下重复观察并核对 AP 侧断开原因；不要先套用 11 的 NMB271 WLAN 配置。验收需验证断连后的自动恢复，而不只是手动重连成功。

### 紧迫度 C：具备测试条件后处理

#### G9-06 USB gadget 持续重试

- 现场 `sys.usb.config=adb`、`sys.usb.state=adb`，但 `/sys/class/udc` 为空；USB gadget 的 `f1` 符号链接已存在。`dmesg` 中约 163 次重复 `symlink ... File exists` 与 `write .../UDC ... Device or resource busy`，`logcat` 还有持续的 `UDC core g1: couldn't find an available UDC or it's busy`。这些次数只对应本次约十余分钟的启动后窗口。
- [caas init.rc](/media/cyanogen/Sources/zendroid16/device/intel/project-celadon/caas/init.rc:479)与系统通用 configfs USB action 都会参与 gadget 状态变更。需要先确认 G9 的 USB-C 控制器是否支持 device role、是否装有对应 UDC 驱动，再修触发/幂等行为。若机器仅支持 host，产品配置应避免持续试图绑定不存在的 UDC。无线 ADB 正常不能证明有线 ADB 正常。

## 三、尚不能列为已证实严重 bug 的项目

- **相机：** `dumpsys media.camera` 注册了一个 external 前置相机（ID 100），并有 Camera app 连接记录。日志中的旧相机应用 StrictMode/metadata 和 Codec2 警告不足以证明拍照/录像失败；需实测保存照片与带声视频。ZBook 本身只有前置摄像头，不能以“无后置摄像头”作为故障。
- **无线其他能力：** Wi-Fi 目前已恢复连接；除 G9-07 外，尚未测吞吐和多次重连。蓝牙短暂启用后进入 `ON`，随后已关闭；配对及蓝牙音频未测。
- **内置麦克风：** 用户尚未做人声录制；临时 PCM 采样不足以断言可用或失效，须用实际录音应用和可回放人声验证。录音 mixer 控件已经恢复原值。
- **图形：** SurfaceFlinger 使用 `Mesa Intel(R) Iris(R) Xe Graphics` OpenGL ES 3.2，不能仅凭 GPU missed-frame 计数判定图形故障。NVIDIA 独显功能和外接显示器未测。
- **休眠/续航：** 当前 `/sys/power/mem_sleep` 选中 `s2idle`，没有做盖盖/唤醒/整夜待机循环；电池与 cpuset 问题修复后应重点回归。
- **传感器：** `dumpsys sensorservice` 显示 `No Sensors on the device`；是否有应暴露的加速度计、环境光等，须按该机实际硬件清单验证后再列为 bug。

## 四、建议处理顺序与跨设备回归

1. **A / 下一镜像立即回归：G9-03、G9-01、G9-04。**先修 Realtek 模块依赖并实听扬声器；让 AIDL Health 与 BAT0 对齐；处理紧急求救页面的 Provider 缺失并手动进入页面验收。这三项已有明确的用户可见失效或应用崩溃。
2. **B / 下一轮镜像前定位或修复：G9-02、G9-05、G9-07。**补齐温控服务并制定 ZBook 配置，只在安全温区先验证；按 Android 16 的 cgroup 挂载修 cpuset；在可复现条件下确认 Wi-Fi 断连来源和自动恢复。G9-07 若再次出现，应提高到 A。
3. **C / 具备设备模式测试条件后：G9-06。**先用线缆确认 USB-C 的主机/设备角色和有线 ADB，再消除 gadget 对不存在 UDC 的持续重试。

每项修复应在 ZBook 的新镜像上回归，并在 Zendroid 11 的 NMB271 上确认共享目录的变动没有带入 G9 专属路径、阈值或模块顺序。当前 16 的 `device/intel/project-celadon/caas` 工作树已有大量未提交变动；本文件只记录问题，不修改这些现存代码或已刷镜像。
