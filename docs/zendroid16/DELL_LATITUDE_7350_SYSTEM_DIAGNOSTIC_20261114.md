# Dell Latitude 7350 Detachable：剩余问题诊断

日期：2026-11-14。对象：`pvhk4`，Android 16，运行内核 `6.12.92-g75d0b3257993-dirty #6`。

本次通过无线 ADB 读取真机状态、原始按键事件、运行内核配置、当前及持久化日志，并对照本地源码。用户配合完成了实体音量键短按。**只做诊断和文档记录，没有修改功能代码、设备设置、SELinux、启动参数，没有编译、刷写或主动重启。**耳机和麦克风按用户反馈视为已修好，本轮不重复修改。

文中的日志时间沿用设备的 UTC 时间；例如 `12:38` 对应台北时间 `20:38`。运行内核配置来自真机 `/proc/config.gz`，不是仅根据本地待编译配置推断。

## 先看结论

| 问题 | 直白解释 | 目前确定到哪一层 |
|---|---|---|
| 音量键短按跳多格 | 一次短按被底层报告成约半秒的按住，Android 因而多执行两次调节 | **本次实体按键复现，因果链已确认**；更底层的 EC/固件行为尚未拆分 |
| 电池问号、计量器错误 | 内核知道电池存在，但 Android 的电池服务既被权限挡住，又在等虚拟机宿主提供电量 | **两个独立阻断已确认** |
| 自动旋转、自动亮度失效 | 传感器中枢驱动没有启用，Android 传感器服务也被配置成空列表 | **内核和 HAL 两层缺口已确认**；实际传感器型号和数据待接通后核实 |
| 开机 Wi-Fi 不自动连接 | 保存的网络被系统标记为“无互联网，永久禁止自动选择”，开机扫描直接跳过 | **直接原因已确认**；日志同时显示联网检测地址反复失败 |
| 重启后黑屏、不出 Dell Logo | 仍带有不合适的强制复位参数；但现有日志看不到最终复位阶段 | **高优先级嫌疑配置已确认，最终卡点未确定** |
| 温控是否正常 | 温度能读，CPU 仍有功耗限制和硬件保护；但计划运行的温控程序根本没有安装，Android 温度上报也很不完整 | **适配缺口已确认**；尚未做持续负载或跨系统对照，不能据此宣称温控失控或已经完善 |

这些问题多数来自通用 Celadon/虚拟机配置尚未完整转换为这台 Dell 实体平板的配置，并不意味着对应硬件损坏。Wi-Fi 的直接原因则是网络验证与自动选择状态。

## 1. 音量：已经复现“短按一次，调了三次”

**一句话：按键松开的消息来晚了，Android 把短按当成长按。**

本次采到了 3 次音量加、3 次音量减，均来自 `/dev/input/event4`，设备名 `AT Translated Set 2 keyboard`，也就是 PS/2 兼容键盘路径。原始事件只出现 DOWN 和 UP，没有底层 `EV_KEY value=2` 连发，也没有发现另一输入设备同时重复上报这些按键。

| 按键 | DOWN 到 UP 的时间 |
|---|---|
| 音量＋，第 1 次 | 488.380 ms |
| 音量＋，第 2 次 | 488.388 ms |
| 音量＋，第 3 次 | 488.363 ms |
| 音量－，第 1 次 | 488.410 ms |
| 音量－，第 2 次 | 488.417 ms |
| 音量－，第 3 次 | 488.331 ms |

用户确认做的是快速短按，但 6 次事件持续时间几乎固定。Android 当前的长按重复门槛是 **400 ms**，之后每 **50 ms** 重复一次。日志准确对应：

```text
DOWN                       0 ms，repeatCount=0
Android 补发一次 DOWN     400 ms，repeatCount=1
Android 再补一次 DOWN     450 ms，repeatCount=2
底层才送来 UP            488 ms
```

媒体音量实际出现 `2 → 3 → 4 → 5`，以及 `5 → 6 → 7 → 8`；减键也出现 `8 → 7 → 6 → 5`。因此这次跳变**不需要通话音量步长异常来解释**：媒体音量每次仍是正常的一格，只是短时间被执行了三次。有些首次按键仅唤出音量面板，不能把每一组都机械算成三格；上述完整三格变化已由 AudioService 记录确认。

**定位边界：**已经确定延迟在 Android 输入分发以前就存在；尚不能仅靠 evdev 日志区分是 EC/固件的固定释放时序，还是 PS/2 兼容路径的具体行为。当前 `force_release` 列表为 `369-370`，没有给原始音量扫描码 `0xae/0xb0` 做立即释放处理。

**后续修复方向：**先针对这台设备的按键路径处理短按释放/重复，保留真实长按的合理行为。不要为此全局改音量步长，也不要不加验证地同时启用多个按钮驱动，以免引入双重上报。若考虑 forced-release，必须单独验收长按，因为它会改变长按语义。

相关位置：[atkbd.c](/media/cyanogen/Sources/zendroid16/kernel/linux-intel-lts2024/drivers/input/keyboard/atkbd.c:509)、[KeyboardInputMapper.cpp](/media/cyanogen/Sources/zendroid16/frameworks/native/services/inputflinger/reader/mapper/KeyboardInputMapper.cpp:359)。

证据：[实体按键与音量变化摘要](/media/cyanogen/Sources/zendroid16/out/latitude-system-diagnostic-20261114/physical-volume-summary.txt)、[原始事件](/media/cyanogen/Sources/zendroid16/out/latitude-system-diagnostic-20261114/physical-volume-events.txt)、[按键后的 AudioService](/media/cyanogen/Sources/zendroid16/out/latitude-system-diagnostic-20261114/audio-after-physical.txt)。

## 2. 电池：硬件数据存在，Android 没接对

**一句话：底层已经读到真实电池，上层却拿不到，随后还被虚拟机逻辑覆盖。**

真机 BAT0 本次读数：

```text
present=1，capacity=50%，status=Discharging
voltage_now=11658000 µV（11.658 V）
current_now=307000 µA（0.307 A）
charge_full=3738000 µAh，charge_now=1869000 µAh
AC online=0
```

但 Android 同时报告 `present=false、level=0、voltage=0、status=UNKNOWN`，并错误报告 `AC powered=true`。这说明“问号”不能归咎于内核完全没有识别到电池，也不能靠更换状态栏图标解决。

### 第一层：SELinux 权限和节点标签错误

系统为 Enforcing。当前启动日志直接包含：

```text
hal_health_default 读取 sysfs 文件 type 被拒绝
hal_health_default 遍历 sysfs_thermal_management 类型的 platform 目录被拒绝
healthd: No battery devices found
```

BAT0 的真实路径是 `/sys/devices/LNXSYSTM:00/LNXSYBUS:00/PNP0C0A:00/power_supply/BAT0`，属性仍标成普通 `sysfs`，没有准确的电池标签。另一处策略又把整个 `/sys/devices/platform` 都标成 thermal 类型，影响 Health 访问 AC/UCSI 电源节点。

源码位置：[Health 节点标签](/media/cyanogen/Sources/zendroid16/device/intel/sepolicy/health_hal/file_contexts:1)、[范围过大的 thermal 标签](/media/cyanogen/Sources/zendroid16/device/intel/sepolicy/thermal/file_contexts:13)。修复应准确标注本机电源节点并解决目录遍历权限，不能用全局关闭 SELinux 代替。

### 第二层：仍在用虚拟机电量来源

当前运行的是 `android.hardware.health-service.intel`。其 board hook 启动 vsock 线程向宿主取电量；本机日志为 `healthd connect failed`。没有有效宿主电量时，代码直接把电池改成“不存在、0%、UNKNOWN”，并强制 AC online。

源码位置：[healthd_board_default.cpp](/media/cyanogen/Sources/zendroid16/vendor/intel/hardware/interfaces/health/aidl/libhealthd/healthd_board_default.cpp:177)、[调用及清零额外字段的 Health.cpp](/media/cyanogen/Sources/zendroid16/vendor/intel/hardware/interfaces/health/aidl/Health.cpp:294)。

**后续修复必须两处一起做：**让实体机使用本机 BatteryMonitor 数据，同时修节点标签和读取权限。只改一处仍可能显示问号。验收需覆盖插电、拔电、再次插电，以及 Android 和 BAT0 的电量/电压/充电状态一致性。BAT0 当前没有电芯温度属性，不应拿 CPU 温度冒充电池温度。

附带影响：Android 的电源管理也认为设备一直在接电，当前 `mIsPowered=true`；这会影响依赖充电状态的系统行为，不能只看电池页面是否恢复。

证据：[电池和 Health dump](/media/cyanogen/Sources/zendroid16/out/latitude-system-diagnostic-20261114/battery.txt)、[本次和近期启动的 Health 日志](/media/cyanogen/Sources/zendroid16/out/latitude-system-diagnostic-20261114/battery-boot.txt)。

## 3. 传感器：底层驱动缺失，上层也没有注册

**一句话：硬件入口在，但从驱动到 Android 的路线没有接通。**

### 第一层：Intel ISH 驱动没启用

真机 PCI 设备 `0000:00:12.0` 为 `8086:7e45`，没有绑定驱动。本树将这个 ID 定义为 `PCI_DEVICE_ID_INTEL_ISH_MTL_P`，并已写入 Intel ISH 驱动的支持表；但是运行内核配置明确为：

```text
# CONFIG_INTEL_ISH_HID is not set
```

`/sys/bus/iio/devices` 仅有 `iio_sysfs_trigger`，没有实际加速度、陀螺仪或光照 IIO 设备。虽然配置中有一些 `CONFIG_HID_SENSOR_*=m`，但中枢入口没工作，光有末端传感器模块没有用。

源码位置：[ISH 设备 ID](/media/cyanogen/Sources/zendroid16/kernel/linux-intel-lts2024/drivers/hid/intel-ish-hid/ipc/hw-ish.h:35)、[PCI 支持表](/media/cyanogen/Sources/zendroid16/kernel/linux-intel-lts2024/drivers/hid/intel-ish-hid/ipc/pci-ish.c:67)。修复时还需核对 ISHTP、HID sensor hub、各传感器模块、自动加载和可能的固件需求；本次尚未枚举出实际传感器型号。

### 第二层：Android 传感器列表被关掉了

产品选择 `sensors: mediation(disable_static_sensor_list=true)`；生成配置为 `SOONG_CONFIG_senPlugin_SENSOR_LIST := False`。当前 AIDL HAL 的传感器注册都包在 `#if SENSOR_LIST_ENABLED` 中，关闭后没有注册实际传感器。真机结果正是 `No Sensors on the device`。

此外，这套 mediation 实现的数据客户端使用 `USE_VM_CONTEXT`，通过 vsock 向宿主取传感器数据。**只把列表开关改成 true，并不能让它自动读取本机 IIO。**需要选择或实现本机传感器数据通路，而不只是让设置界面出现开关。

源码位置：[产品选择](/media/cyanogen/Sources/zendroid16/device/intel/project-celadon/pvhk4/mixins.spec:89)、[列表注册](/media/cyanogen/Sources/zendroid16/vendor/intel/hardware/interfaces/sensors/aidl/include/sensors-impl/Sensors.h:49)、[vsock 数据源](/media/cyanogen/Sources/zendroid16/vendor/intel/hardware/interfaces/sensors/aidl/iioClient.cpp:161)。

显示服务还明确报告 `mLightSensor=null`。自动亮度支持的资源开关已经是 true，但当前亮度模式为手动 `0`；收尾时自动旋转设置也为 `0`，即关闭。开关状态需要在验收时一并检查；即使打开，没有真实传感器事件也不能正常工作。这里的运动/光照传感器与后文 CPU/ACPI 温度节点是不同通路，不能因为没有加速度计就断言温度也不能读取。

**后续验收：**先确认本机 IIO 数据随转动和遮挡光线变化，再确认 Android sensorservice 能收到数据，最后验收旋转方向、坐标轴和自动亮度曲线。

证据：[真机内核配置](/media/cyanogen/Sources/zendroid16/out/latitude-system-diagnostic-20261114/running-config.txt)、[完整 PCI 绑定](/media/cyanogen/Sources/zendroid16/out/latitude-system-diagnostic-20261114/pci-all.txt)、[传感器与显示服务](/media/cyanogen/Sources/zendroid16/out/latitude-system-diagnostic-20261114/sensors.txt)。

## 4. Wi-Fi：被“无互联网”判定禁止自动连接

**一句话：系统记得这个 Wi-Fi，也能搜到，但它主动不选。**

已保存的网络 ID 0 当前状态：

```text
NETWORK_SELECTION_PERMANENTLY_DISABLED
NETWORK_SELECTION_DISABLED_NO_INTERNET_PERMANENT
hasEverConnected=true
hasEverValidatedInternetAccess=false
```

当前启动中 Wi-Fi 约 4.8 秒就成功启用，但开机后多次扫描均记录 `Ignoring network selection disabled SSID`。直到设备日志 `11:30:16` 出现用户手动选择网络，才连接成功。系统的全局自动加入功能已经开启，并不是无线驱动一直没起来。

上游原因也有线索：NetworkMonitor 对 `https://www.google.com/generate_204` 的检测反复超时/连接失败，备用 Google 地址也失败；HTTP 检测有时得到 204，但最终仍判定为验证失败或只有部分连接。部分 Google 域名解析结果也明显值得检查。这说明 **“连不上系统的联网检测地址”正在影响自动连接资格**，并不能直接等同于 Wi-Fi 无法上网或射频硬件有故障。

源码在 [ClientModeImpl.java](/media/cyanogen/Sources/zendroid16/packages/modules/Wifi/service/java/com/android/server/wifi/ClientModeImpl.java:7498)：网络从未通过互联网验证、也没有明确允许无互联网使用时，验证失败可将它置为永久禁止自动选择。这与真机状态吻合。

**后续修复方向：**核对设备 DNS、所在网络和联网探测配置，为目标使用环境配置可靠的检测路径，并处理已保存网络的禁用状态。如果用户本来就要使用无互联网的局域网，应明确允许该网络继续使用。只清一次禁用标记或重新保存网络，可能很快再次被验证失败禁用。本次没有改 DNS、探测地址或保存网络，也没有断开正在用于 ADB 的 Wi-Fi。

证据：[Wi-Fi dump，含本次开机扫描和网络选择历史](/media/cyanogen/Sources/zendroid16/out/latitude-system-diagnostic-20261114/wifi.txt)、[联网验证日志摘录](/media/cyanogen/Sources/zendroid16/out/latitude-system-diagnostic-20261114/wifi-validation.txt)。

## 5. 重启：复位配置不合理，最终卡点仍待抓取

**一句话：现在确实在强制使用一种很激进的复位方式，但黑屏本身无法证明已经彻底关机。**

本次运行命令行仍含 `reboot=a,e,p,t,f`，内核实际状态为：

```text
/sys/kernel/reboot/type  = triple
/sys/kernel/reboot/force = 1
/sys/kernel/reboot/mode  = cold
```

这串参数**不是依次尝试 ACPI、EFI、PCI、triple-fault**。内核解析时，`a/e/p/t` 覆盖同一个选项，最后只留下 `t`；`f` 再开启强制标志。显式 `reboot=` 还会关闭默认的 DMI 复位方式选择；`force=1` 会跳过 x86 架构路径中的 `machine_shutdown()`，影响重启与关机。它并不代表跳过了 Linux 的所有设备 shutdown 步骤。

来源：[Dell 专用 BoardConfig](/media/cyanogen/Sources/zendroid16/device/intel/mixins/groups/device-specific/pvhk4/BoardConfig.mk:10)。行为见 [参数解析](/media/cyanogen/Sources/zendroid16/kernel/linux-intel-lts2024/kernel/reboot.c:1020)、[x86 重启/关机实现](/media/cyanogen/Sources/zendroid16/kernel/linux-intel-lts2024/arch/x86/kernel/reboot.c:775)。

**目前不能确定：**是还卡在设备关闭、卡在内核最终复位，还是复位后固件没有重新初始化。显示屏和外设断电，不足以证明整机已进入正常关机状态。

近期持久化日志里能找到 `shutdown,userrequested`，其中一段走到 init 开始 shutdown；没有覆盖最终复位的记录。这些是“关机”请求，不能擅自把它们认作用户所说的那一次“重启”，也不能因此认定电源菜单把重启错误转换成关机。`sys.boot.reason=shutdown,userrequested` 同样不能单独回答这次卡在哪里。

**后续验证：**先准备能保留最后阶段信息的渠道，再在 Dell 配置里移除整段强制参数做默认方式对照；若仍失败，分别验证单一 ACPI/EFI 等方式。正常重启、正常关机需要分开验收。本次 `/sys/fs/pstore` 为空，产品配置还是 `pstore:false`；不能假设下一次黑屏后必然能拿到完整尾部日志，也不应盲填 ramoops 物理地址。本轮没有触发重启或改运行参数。

证据：[实际复位参数](/media/cyanogen/Sources/zendroid16/out/latitude-system-diagnostic-20261114/reboot.txt)、[近期关机记录](/media/cyanogen/Sources/zendroid16/out/latitude-system-diagnostic-20261114/reboot-history.txt)。

## 6. 温控：确有适配缺口，“不烫”不能当作验收

**一句话：CPU 现在有基本自保能力，但还没有证据证明整台平板的温控策略适配完整。**

### 已正常工作的部分

- 内核有真实温度节点，包括 `x86_pkg_temp`、`SEN1..SEN6`、`TCPU` 和 `TCPU_PCI`；空闲快照中 CPU/封装温度大约 36～41°C。
- CPU 使用 `intel_cpufreq + schedutil`，启动参数为 `intel_pstate=passive`，允许随负载调频，`no_turbo=0`。不是把所有 CPU 永久锁在最低频。
- RAPL 的 package 长期/短期功率限制分别读为 **25 W / 30 W**，MSR 和 MMIO package 接口均报告启用。这是限制值，不是当前耗电，也不是已经验证适合这台平板的持续功耗目标。
- 本次约 10 秒空闲采样：CPU package 平均功耗约 **2.0 W**，电池侧电压×电流约 **3.56 W**，CPU 温度 36°C。采样时未主动运行跑分；这些值只解释当前低负载下为什么不烫。
- CPU 的 package 热节流累计计数为 5，core 计数为 0。至少说明运行期记录过 package 级热节流；没有时间对应关系，不能声称它一定发生在 Geekbench，也不能拿累计次数判断持续负载下的温控质量。

### 明确存在的适配缺口

**① 配置要求启动的温控守护程序没有安装。**

设备上的 init 文件声明 `thermal-daemon /system/vendor/bin/thermal-daemon ...`，相关启用属性也是 1；但 `/system/vendor/bin/thermal-daemon` 和 `/vendor/bin/thermal-daemon` 均不存在，进程列表里也没有它。存在的是另一个温度上报服务 `android.hardware.thermal@aidl-service.intel`，不能把这两者视为同一个程序。

**② 温控配置仍是其他 Intel 参考机型的配置。**

安装的 `thermal-conf.xml` 包含 NUC、Meteor Lake Client Platform 等参考平台配置，没有这台 Dell 的专用匹配。配置文件存在、属性显示启用，并不意味着策略程序已经工作，更不意味着阈值适合这台平板的机身与散热设计。

**③ Android Thermal HAL 上报范围过窄。**

`dumpsys thermalservice` 显示 HAL 已连接，却只提供一个名为 `TCPU` 的 CPU 温度，没有机壳、电池温度和 cooling device 列表。源码对正常本机路径优先读取固定编号 `thermal_zone0/temp`，本次该编号恰好是 `x86_pkg_temp`；这种写法仍依赖枚举顺序。当前阈值只有 99°C/108°C，前面的轻度到严重等级为 NaN，不能当作完整的平板热管理策略。

另外，内核 `INT3400 Thermal` zone 当前是 disabled，多个其他 ACPI thermal zone 使用 `user_space` 策略；结合缺失的用户态守护程序，不能假定这些区域都有有效的用户态闭环控制。它也不等于所有 CPU/固件保护都失效。

对应位置：[thermal 启动配置](/media/cyanogen/Sources/zendroid16/device/intel/mixins/groups/thermal/thermal-daemon/init.rc:1)、[通用配置](/media/cyanogen/Sources/zendroid16/device/intel/common/thermal/thermal-daemon/thermal-conf.xml:1)、[HAL 读取与分级](/media/cyanogen/Sources/zendroid16/vendor/intel/hardware/interfaces/thermal/aidl/default/Thermal.cpp:473)、[空 cooling-device 实现](/media/cyanogen/Sources/zendroid16/vendor/intel/hardware/interfaces/thermal/aidl/default/Thermal.cpp:549)。

### 为什么 Android 不烫，BIOS/Windows 却容易烫？

当前证据支持的解释是：Android 空闲时实际功耗较低，CPU 自身的调频、功率限制和硬件保护仍在，因而即便 Android 的温控适配不完整，也可能摸起来凉、短跑分成绩尚可。**温控缺口不一定表现为持续发热，也不一定让短跑分难看。**

BIOS/Windows 下的差异可能涉及 CPU/GPU 空闲状态、功耗计划、后台负载、驱动与固件热管理，但本次没有采集它们，不能替它们指定根因。也不能根据手感证明 Android 比 Windows 的温控更完善。Geekbench 的实际持续频率、功耗、温度与成绩本次未采集。

**后续验收：**先补齐适合此 Dell 的本机策略和上报，再在相近环境、供电与屏幕条件下，记录空闲和持续负载的 CPU/机壳温度、package 功耗、频率及节流；若做 Windows 对照，使用相近负载与供电条件。不要先通过提高功率限额或关闭保护来追分。

证据：[温控/功率限制快照](/media/cyanogen/Sources/zendroid16/out/latitude-system-diagnostic-20261114/thermal.txt)、[实际 init 和缺失程序](/media/cyanogen/Sources/zendroid16/out/latitude-system-diagnostic-20261114/live-init.txt)、[温度/节流计数](/media/cyanogen/Sources/zendroid16/out/latitude-system-diagnostic-20261114/power-extra.txt)、[空闲功耗采样](/media/cyanogen/Sources/zendroid16/out/latitude-system-diagnostic-20261114/idle-power-sample.json)。

## 建议处理顺序与本轮留存

1. **电池：**根因最明确，同时修本机数据来源和权限，避免错误充电状态继续影响其他行为。
2. **音量：**已有本次实体短按完整证据，做设备专属处理并验收长按。
3. **Wi-Fi：**修联网验证条件和保存网络状态，再验收开机自动连接。
4. **传感器：**补内核驱动与本机 HAL 数据通路，先通数据再调旋转/亮度。
5. **重启：**准备最后阶段日志后做参数对照，避免只凭黑屏反复试错。
6. **温控：**优先补齐可观测性及实际策略程序，在完成持续负载验证前，不把当前跑分或手感视为温控验收通过。

本轮原始材料保存在 [out/latitude-system-diagnostic-20261114](/media/cyanogen/Sources/zendroid16/out/latitude-system-diagnostic-20261114)。其中包含运行配置、dmesg、完整 logcat、近期持久化 logd 备份、各服务 dump 和上述摘录。原始日志包含网络标识等设备信息，报告正文只保留定位所需内容。

收尾状态见 [final-state.txt](/media/cyanogen/Sources/zendroid16/out/latitude-system-diagnostic-20261114/final-state.txt)：设备保持同一 boot ID，ADB/Wi-Fi 仍在线，媒体音量为原来的 `2/15`。上述修复方向均尚未实施。

## 补充：zendroid11 的电池和温控改动能否复用？

同日进一步直接检查了 `/media/cyanogen/Sources/zendroid11` 的当前文件和 Git diff。旧适配对象主要是 ThinkPad X1 Tablet Gen 3（`nmb271`），相关修改有相当一部分仍未提交。**可以复用经过筛选的实现，但不能整体复制旧 HAL、旧策略或旧二进制。**本次只是源码兼容性评估，没有移植或编译。

| 旧改动 | 对 pvhk4 的价值 | 需要调整的部分 |
|---|---|---|
| Health board hook 保留本机 BatteryMonitor 结果，不再用缺失的 vsock 电量覆盖 | 直接对应 Dell 的一个已确认根因，优先迁移其行为 | 写入 Android 16 的 AIDL Health 实现，并限制在实体机配置，保留其他产品的虚拟机功能 |
| 电池节点用 `sysfs_batteryinfo` 精确标注 | 直接对应另一个根因 | 根据 Dell 真实 AC/BAT0/UCSI 路径重写，不能复制 ThinkPad 的 ACPI 路径或整段策略 |
| 旧电池的能量转容量、功率转电流、移动平均和充满时间估算 | 原生值优先、缺失项才回退的设计可借鉴 | Dell 已有 `charge_now/charge_full/charge_full_design/current_now`，优先直接读取，不必套用旧机的 `energy_*/power_now` 估算 |
| Thermal HAL 按 `type=x86_pkg_temp` 寻找温度节点 | 很适合迁移，可去掉固定 `thermal_zone0` 的依赖 | 把内部读取逻辑接到当前 AIDL HAL，而非替换成旧 HIDL 服务 |
| 温控等级每次从 NONE 重算、只选最高命中等级、降温时通知恢复、回调不持内部锁 | 可修当前 AIDL 实现中分级/恢复方面的缺口 | 适配 AIDL 回调和线程生命周期，阈值按 Dell 重定 |
| thermal-daemon 的 CPUFreq policy 枚举、异步写入确认、失败重试、RAPL 写入后验证 | 可作为缺失守护程序的源码基础 | 在 Android 16 重编译并接入产品包、init、权限和本机策略；核对 Meteor Lake 各 policy 与 RAPL MSR/MMIO 接口 |
| ThinkPad 风扇命令、12 W 基线及温度/频率档位 | 属于旧设备参数 | Dell 需要独立定义，不能沿用 `/proc/acpi/ibm/fan`、ThinkPad 产品名、固定风扇档位和旧机温度上限 |

### 电池移植可以比旧版更简单

旧 [healthd_board_default.cpp](/media/cyanogen/Sources/zendroid11/vendor/intel/hardware/interfaces/health/2.1/libhealthd/healthd_board_default.cpp:17) 已改成保留本机属性，这个方向正好适合 pvhk4。旧 [HealthImpl.cpp](/media/cyanogen/Sources/zendroid11/vendor/intel/hardware/interfaces/health/2.1/HealthImpl.cpp:38) 则主要为仅暴露能量/功率的电池补足估算数据，Dell 不需要照抄这部分换算。

Dell 的 `charge_now` 可以作为电量计数的明确来源；当前 BatteryMonitor 默认寻找的是 `charge_counter`，因此仍需显式接线或做有单位依据的回退。电流方向、独立 getter 与更新回调也需要一起核对，不能只让电池图标显示正常。旧代码同样明确保留温度原值，没有拿 ThinkPad EC 控制寄存器冒充温度，这个原则应保留。

旧 [genfs_contexts](/media/cyanogen/Sources/zendroid11/device/intel/project-celadon/nmb271/sepolicy/vendor/genfs_contexts:1) 的思路可用，但路径含 ThinkPad 专属 EC/ACPI 层级，与本次读到的 Dell BAT0 路径不同。

### 温控要分清“上报”与“实际控制”

旧 [Thermal.cpp](/media/cyanogen/Sources/zendroid11/vendor/intel/hardware/interfaces/thermal/Thermal.cpp:114) 已实现按类型找 CPU 温度；其 [分级和恢复逻辑](/media/cyanogen/Sources/zendroid11/vendor/intel/hardware/interfaces/thermal/Thermal.cpp:295) 也有可迁移价值。但旧服务仍主要上报 CPU 温度，cooling-device 列表仍为空，不能认为移植后就补齐机壳/电池温度和所有冷却状态。

实际调功耗和限频的是独立的 [external/thermal_daemon](/media/cyanogen/Sources/zendroid11/external/thermal_daemon)，不直接绑定 HIDL/AIDL，因此这部分源码的复用空间更大。尤其是 [CPUFreq 写入确认](/media/cyanogen/Sources/zendroid11/external/thermal_daemon/src/thd_cdev_cpufreq.cpp:183) 和 [RAPL 回读验证](/media/cyanogen/Sources/zendroid11/external/thermal_daemon/src/thd_cdev_rapl.cpp:33)，比“写入成功就认为已经限频/限功耗”更可靠。旧目录有相关回归测试及旧设备验证记录，但本次没有重跑，也没有在 Dell 上验证，不能直接转化为 pvhk4 的通过结论。

配置方面，旧 [thermal-conf-nmb271.xml](/media/cyanogen/Sources/zendroid11/device/intel/mixins/groups/thermal/nmb271/thermal-conf-nmb271.xml:1) 明确匹配 `20KKS44U00`，含 IBM 风扇接口；旧 [init.rc](/media/cyanogen/Sources/zendroid11/device/intel/mixins/groups/thermal/nmb271/init.rc:46) 开机直接设 12 W。这些需要为 Dell 重做。前台运行、节点就绪后再启动等组织方式可以借鉴。

还有一个容易改错的位置：Android 16 树虽然也保留 `thermal/2.0/Thermal.cpp`，但 pvhk4 选择的 `com.android.hardware.thermal.intel` APEX 实际编译的是 [aidl/default/Thermal.cpp](/media/cyanogen/Sources/zendroid16/vendor/intel/hardware/interfaces/thermal/aidl/default/Android.bp:26)。只把旧改动搬进 `thermal/2.0` 不会修到当前正在运行的服务。Health 同样应落在 `health/aidl`，不能只改旧 `health/2.1`。

推荐迁移顺序是：先提取旧电池“本机数据不覆盖”和精确标签方案，做 pvhk4 专属适配；再迁移 Thermal HAL 的可靠读取/分级机制；最后引入经过筛选的守护程序源码，为 Dell 单独制定并验证策略。无需从零重做，但也不能把旧设备上成功当作新设备已经验收。

## 2026-11-17：重启参数最小修复

按用户要求，仅从 `device/intel/mixins/groups/device-specific/pvhk4/BoardConfig.mk` 和对应的 pvhk4 生成配置中删除 `reboot=a,e,p,t,f` 一行，恢复内核默认的重启方式选择及非 force 路径。其他命令行参数保留，没有新增另一组强制重启参数，也没有修改内核重启实现。

使用实际 mixin Parser/render 核对，确认源模板与 pvhk4 生成片段一致。执行 `TARGET_PRODUCT=pvhk4 TARGET_BUILD_VARIANT=userdebug TARGET_RELEASE=bp2a BASE_LINUX_INTEL_LTS2024_KERNEL=true build/soong/soong_ui.bash --make-mode -j8 vendorbootimage` 构建成功。

本设备使用 v4 vendor boot header，`BOARD_KERNEL_CMDLINE` 实际位于 `vendor_boot.img` 的 vendor command line；因此只更新 `boot.img` 不会应用这次参数修复。解包新旧 vendor_boot.img 后逐项比较，唯一删除的命令行项就是 `reboot=a,e,p,t,f`，没有新增参数，其他参数保持一致。证据保存在源码树根目录的 `out/reboot-default-fix-20261117/`，其中 `verification.json` 记录了最终镜像 SHA-256。

本次没有刷写、主动重启或关机；ADB 离线，尚未实测硬件行为。此前确认的是不合理的强制配置，并未捕获最终卡死阶段；这次修改是否彻底解决重启失败，仍需刷入包含新 vendor_boot 的镜像后，分别验证正常重启与正常关机。

### 同日补充：统一当前全部 lunch target 的默认配置

进一步检查 `device/intel/mixins/valid_targets.spec`，当前 Celadon target 为 `caas`、`hp_89c3`、`pvhk4`。这串 reboot 参数不来自单一公共文件，而是三份 device-specific/BoardConfig.mk 复制了相同内容。按用户要求统一默认行为，已将 caas、hp_89c3 源模板和生成配置中的同一行也删除，本次新增修改为 4 个文件各删 1 行；pvhk4 沿用上一步修复。

三者现在都不显式指定 reboot=，由内核默认逻辑及机型适配决定重启方式；无需为每个设备增加重启参数。没有增加公共过滤逻辑去禁止未来确有必要的机型适配。

验证了三套实际 mixin Parser/render 输出均与设备生成片段一致，并分别用 Android 构建系统 `--dumpvar-mode BOARD_KERNEL_CMDLINE` 求值，确认 caas、hp_89c3、pvhk4 的最终参数均不含 reboot=，其他原有参数仍在。记录在 `out/reboot-default-all-targets-20261117/`。本次未为 caas、hp_89c3 重建镜像或进行硬件重启测试；需要在其后续构建中生成新的 vendor_boot 才能生效。
