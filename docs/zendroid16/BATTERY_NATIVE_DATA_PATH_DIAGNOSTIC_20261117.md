# 电池问题诊断：为什么拔电还显示充电，其他数据又为什么不对

日期：2026-11-17。测试设备：Dell Latitude 7350 Detachable（pvhk4）。

这份报告记录了实际测试结果、对应代码和建议的修复方法。本次只做诊断和记录，尚未修改电池功能代码、编译或刷机。

## 先看结论

| 问题 | 已经查到的原因 | 应该怎么处理 |
| --- | --- | --- |
| 拔电后还显示充电 | 内核已经知道拔电，但 Android 没有及时重新读取并更新显示。本次一直拖到 10 分钟后才恢复。 | 修共用 Health 服务的定期刷新逻辑。 |
| 容量显示 65000 mAh | 系统中有一条读取容量的路径，仍在使用配置文件里的固定值。内核和 HAL 实际已经提供了真实容量。 | 把真实容量传到这条读取路径，不能换成另一个固定数字。 |
| 剩余电量读不到 | 内核提供的是 `charge_now`，当前读取代码只找 `charge_counter`。 | 保留原有读取方式，缺少时再尝试同一块电池的 `charge_now`。 |
| 温度显示 0°C | 当前电池驱动没有提供温度数据，读取代码在缺失时返回了默认值 0。 | 继续找可信的电池温度来源，不能用 CPU 温度或固定温度代替。 |
| 健康状态显示 Unknown | 当前电池驱动没有提供相应数据。 | 有真实数据就读取，没有就如实保留未知；不能直接改成 Good。 |

其中，**本轮“拔电后还显示充电”的原因已经有完整的运行证据**。温度数据到底能不能从这台机器的固件中取得，还没有查清。

## 一、拔电以后，系统到底发生了什么

可以把电池信息的传递过程理解成三步：

1. **内核**读取硬件，知道充电器是否连接、电池是否正在放电。
2. **Health 服务**定期读取内核的数据，再通知 Android。
3. **Android 和界面**根据收到的数据更新电量、充电图标等。

这次问题出在第二步：内核已经更新，Health 服务却迟迟没有把新状态通知上去。

### 实际测试结果

测试通过网络 ADB 采集，设备保持亮屏。用户只拔掉充电器，没有重新插入，也没有重启服务或修改设置。

| 距离拔电的时间 | 实际情况 |
| --- | --- |
| 拔电时 | Health 服务读到的电池状态暂时还是“充电”。 |
| 约 1 秒后 | 内核已显示“放电”，AC 和两个 USB-C 供电节点也都显示未连接。 |
| 约 13 秒后 | 直接向 HAL 询问，可以读到正确的“放电”；但 Android 保存的状态仍是“充电”。 |
| 超过 6 分钟 | Android 仍没有更新，连电压也停留在旧值。 |
| 约 10 分钟后 | 定时器触发，Health 服务重新读取并发出通知，Android 才变成“放电”，电压也一起更新。 |

因此，**本次不是内核一直误判充电，而是 Android 一直拿着旧数据**。10 分钟后自动恢复，只说明原来的兜底刷新终于执行了，不代表问题已经修好。

### 为什么会等到 10 分钟

这里有两个问题叠在一起。

**第一个问题：前面设置的刷新周期，被后面的代码覆盖了。**

初始化代码原本设置了 8 秒和 32 秒两档周期，但 Health 循环启动时又把它们改成了 60 秒和 600 秒。设备实际运行的定时器也是 600 秒，也就是 10 分钟。

**第二个问题：亮屏时的 60 秒补读，会被其他事件反复推迟。**

目前的逻辑相当于：“等 60 秒没有新事件，就重新读一次电池。”但只要有事件进来，它就重新开始等完整的 60 秒。

这台设备上的 USB gadget 正在反复尝试连接，约每秒产生一轮事件。它们与电池无关，却也进入了 Health 服务。结果就是：每次快要开始等，新的事件又来了，电池补读始终轮不到执行。

我们对 Health 进程抓了 8 秒运行记录，直接看到了这些 USB 事件，以及每次重新开始的 60 秒等待。最后，独立的 10 分钟定时器到期，才把电池状态更新上去。

### 最小修复思路

先做两件事：

1. **去掉后面的周期覆盖**，让前面配置的刷新周期真正生效。
2. **让电池刷新按时执行**。例如约定下一次在某个时间点刷新，其他事件来了可以先处理，但不能把这个时间点不断往后推。

仅把 600 秒改短，可以缩短出错时间，但还没有解决“其他事件一直推迟补读”的问题，所以这两项需要一起考虑。

后续还可以只接收相关的供电事件，减少无关事件的干扰。如果插拔瞬间仍容易读到旧状态，再安排有限次数的延后重读。

不应直接隐藏充电图标，也不应写成“只要电池放电，就认为所有充电器都没连接”。电源功率不足时，插着电但电池仍在放电，也可能是正常情况。

### 与之前 USB-C 状态残留的区别

先前的记录中，出现过 USB-C 查询超时、拔掉后仍显示在线的情况。本轮没有重现：这次 USB-C 正常变成了离线。

两种情况要分别处理。修好 Health 刷新，可以解决本轮的旧状态滞留；如果内核本身一直返回错误的 USB-C 在线状态，还要继续排查内核或固件。不能为了绕过它，就对所有设备屏蔽 USB-C 供电数据。

USB gadget 为什么不断重试，也值得另查，但关闭 ADB 不应成为电池问题的解决办法。

## 二、容量为什么有的正确，有的还是 65000

首先要分清，“容量”在这里有四种不同含义：

| 名称 | 意思 | 本机测试时的内核数据 |
| --- | --- | --- |
| 电量百分比 | 现在还剩百分之多少 | 99% |
| 设计容量 | 电池设计时的额定容量 | 3984 mAh |
| 满充容量 | 电池目前充满后能存多少电，可能随老化下降 | 3739 mAh |
| 当前剩余电量 | 现在实际还存有多少电 | 3702 mAh |

以上只是本机的现场读数，不能写成所有设备共用的常量。

**内核和 Health HAL 已经能提供设计容量与满充容量。问题是系统里另一条容量读取路径仍然在读固定配置。**

目前 `caas`、`hp_89c3`、`pvhk4` 三套配置的 `power_profile.xml` 都写着：

```xml
<item name="battery.capacity">65000</item>
```

框架中的 `PowerProfile.getBatteryCapacity()` 就是从这个配置里取值，不会自动改用 HAL 提供的真实容量。

这解释了为什么“HAL 明明读对了，系统仍然有地方显示 65000”。不过，本轮没有检查 DevInfo 的具体调用代码，因此目前只能确认系统存在这条错误路径，且与截图数值吻合；还不能断言已查明 DevInfo 的完整调用过程。

### 应该怎么修

把这条路接通：

**内核真实容量 → Health 服务 → Android 保存并提供查询 → 容量读取代码和应用。**

设计容量与满充容量应分别保留，不能混成一个值。修复时也要处理开机时服务还未准备好、没有电池、更换电池和数据缺失等情况。

不能把 65000 换成 3984；那样只是让这一台机器看起来正常，换设备仍会出错。仅删除或清零配置，也没有完成真实数据的传递。

此外，当前剩余电量读不到，是另一处小缺口：本机提供 `charge_now`，读取代码却只寻找 `charge_counter`。可以在后者缺失时尝试前者，但必须确认来自同一块电池、单位和含义正确，并让不同查询接口返回一致结果。

## 三、温度和健康度为什么还没有

### 温度：当前没有可信的数据来源

本机电池目录没有 `temp`，电池对应的硬件监测目录也没有温度项。Android 读取代码在这种情况下返回默认值 0，于是应用显示为 0°C。

机器上确实还有 CPU、SEN1—SEN6 等温度传感器，但目前没有证据说明其中哪一个对应电池。不能因为某个温度看起来合理，就把它当成电池温度。

接下来需要确认固件或驱动是否能提供电池温度。如果有，就按可靠的硬件关联接入；如果没有，仅修改 Android 读取代码也无法得到真实温度。

### 健康度：要分清“安全状态”和“寿命百分比”

这两个概念容易混淆：

- **安全健康状态**：例如正常、过热、故障，Android 常显示 Good、Overheat、Dead 或 Unknown。
- **寿命百分比**：电池现在的满充容量，相当于设计容量的百分之多少。

本机没有提供 `health`、`health_status` 或原生寿命百分比数据，所以目前显示 Unknown。

用本机满充容量除以设计容量，可以算出约 **93.85% 的容量保持率估算**。这个估算可以单独展示，但它不能证明电池没有过热或其他故障，因此不能拿它把 Unknown 改成 Good。若内核提供了真实寿命数据，应优先使用。

## 四、怎么保证换设备也能用

三个当前目标都选择了同一套 Intel AIDL Health 实现，因此刷新问题应在共用代码里修复。

数据读取也应遵守同一原则：**读设备实际提供的数据，缺少时明确处理，不给所有设备套用本机的数值或名字。**

需要特别注意：

- **电池名称不固定**：不能假定所有机器都叫 BAT0。
- **可能有多块电池**：不能把一块电池的设计容量和另一块的满充容量混在一起；需要先明确读取哪块，或如何合并。
- **有的设备只提供能量**：`energy_*` 与 `charge_*` 的单位不同，只有拿到对应的可靠额定电压后才能换算，不能套用本机电压。
- **有的设备没有电池**：应如实报告无电池。
- **缺少数据不等于数值为零**：不能把缺少温度解释成实际 0°C，也不能编造固定健康状态。
- **正电流不一定表示正在充电**：本机 ACPI 驱动在放电时也输出正的电流大小。处理电流方向时要核对驱动含义，不能对所有设备统一取反。
- **不同读取入口要一致**：应用主动查询和系统收到的电池通知，应使用同一套读取与回退规则，避免一边正确、另一边仍错误。

## 五、修改后怎么确认真的修好了

1. 持续有 USB 等其他事件时，电池仍能按设定周期刷新。
2. 插拔电源后，内核、Health 服务、Android 和界面的状态能够及时一致，亮屏和休眠都要测试。
3. 不依赖手动查询、重启服务或重启整机来恢复显示。
4. 容量确实来自内核，目标应用不再显示旧的固定值。
5. 数据缺失、没有电池、多电池和只提供能量数据的情况，都有明确处理。
6. 检查编译产物，再刷入设备实测；源码改对并不等于设备已经运行新代码。

重启问题也遵循最后一条：重启参数的源文件修改已经在本地提交，但本轮测试设备仍使用带 `reboot=a,e,p,t,f` 的旧命令行，所以新镜像的实际重启效果尚未验证。先前整机卡死的问题，本轮也没有重现或确定原因。

## 附录：具体代码位置

下列行号是本次诊断时的位置，后续编辑后可能变化。链接均指向本地源码。

| 要查看的内容 | 代码位置 |
| --- | --- |
| 原本的 8/32 秒配置 | [healthd_board_default.cpp:19](/media/cyanogen/Sources/zendroid16/vendor/intel/hardware/interfaces/health/aidl/libhealthd/healthd_board_default.cpp:19) |
| 后面覆盖成 60/600 秒 | [HealthLoop.cpp:247](/media/cyanogen/Sources/zendroid16/vendor/intel/hardware/interfaces/health/aidl/utils/libhealthloop/HealthLoop.cpp:247) |
| 选择刷新周期 | [HealthLoop.cpp:99](/media/cyanogen/Sources/zendroid16/vendor/intel/hardware/interfaces/health/aidl/utils/libhealthloop/HealthLoop.cpp:99) |
| 接收供电及其他设备事件 | [HealthLoop.cpp:127](/media/cyanogen/Sources/zendroid16/vendor/intel/hardware/interfaces/health/aidl/utils/libhealthloop/HealthLoop.cpp:127) |
| 反复重新等待、导致补读推迟 | [HealthLoop.cpp:200](/media/cyanogen/Sources/zendroid16/vendor/intel/hardware/interfaces/health/aidl/utils/libhealthloop/HealthLoop.cpp:200) |
| 读取电池数据并通知 Android | [Health.cpp:352](/media/cyanogen/Sources/zendroid16/vendor/intel/hardware/interfaces/health/aidl/Health.cpp:352) |
| 界面根据收到的状态判断是否充电 | [BatteryControllerImpl.java:263](/media/cyanogen/Sources/zendroid16/frameworks/base/packages/SystemUI/src/com/android/systemui/statusbar/policy/BatteryControllerImpl.java:263) |
| ACPI 电池驱动提供哪些数据 | [battery.c:198](/media/cyanogen/Sources/zendroid16/kernel/linux-intel-lts2024/drivers/acpi/battery.c:198) |
| 自动寻找电池及数据文件 | [BatteryMonitor.cpp:771](/media/cyanogen/Sources/zendroid16/system/core/healthd/BatteryMonitor.cpp:771) |
| 读取数据，组成完整电池信息 | [BatteryMonitor.cpp:373](/media/cyanogen/Sources/zendroid16/system/core/healthd/BatteryMonitor.cpp:373) |
| 目前只寻找 charge_counter 的位置 | [BatteryMonitor.cpp:906](/media/cyanogen/Sources/zendroid16/system/core/healthd/BatteryMonitor.cpp:906) |
| 温度和健康数据文件的查找位置 | [BatteryMonitor.cpp:914](/media/cyanogen/Sources/zendroid16/system/core/healthd/BatteryMonitor.cpp:914)，另见同文件 822、931、944 行 |
| 应用主动查询电池属性的入口 | [BatteryMonitor.cpp:617](/media/cyanogen/Sources/zendroid16/system/core/healthd/BatteryMonitor.cpp:617) |
| 主动查询健康数据的入口 | [Health.cpp:157](/media/cyanogen/Sources/zendroid16/vendor/intel/hardware/interfaces/health/aidl/Health.cpp:157) |
| 从固定配置返回总容量 | [PowerProfile.java:1010](/media/cyanogen/Sources/zendroid16/frameworks/base/core/java/com/android/internal/os/PowerProfile.java:1010) |
| Android 已接收的满充容量 | [BatteryService.java:765](/media/cyanogen/Sources/zendroid16/frameworks/base/services/core/java/com/android/server/BatteryService.java:765) |

三个产品中写死 65000 的模板分别是：

- [caas/power_profile.xml:150](/media/cyanogen/Sources/zendroid16/device/intel/mixins/groups/device-specific/caas/overlay/frameworks/base/core/res/res/xml/power_profile.xml:150)
- [hp_89c3/power_profile.xml:150](/media/cyanogen/Sources/zendroid16/device/intel/mixins/groups/device-specific/hp_89c3/overlay/frameworks/base/core/res/res/xml/power_profile.xml:150)
- [pvhk4/power_profile.xml:150](/media/cyanogen/Sources/zendroid16/device/intel/mixins/groups/device-specific/pvhk4/overlay/frameworks/base/core/res/res/xml/power_profile.xml:150)

这些模板还有生成后的副本，后续修改时需要同步生成结果并检查最终产物。

实现时另需注意：Health 的完整信息读取在同文件 210 行，旧板级处理入口在 279 行，直接查询剩余电量在 111 行。仅修改其中一个入口，可能让其他入口仍返回旧结果。PowerProfile 接入真实容量时，也要避免开机阶段的服务依赖和锁等待问题，不能让普通应用直接任意读取内核文件。

## 附录：测试记录与证据

证据保存在[采集目录](/media/cyanogen/Sources/zendroid16/out/battery-native-investigation-20261117)。采样、日志采集和运行追踪均已结束。

下面是设备日志使用的 GMT 时间；换算为台北时间需加 8 小时。例如拔电的 12:42:08，对应台北时间 20:42:08。

| 设备日志时间 | 关键记录 |
| --- | --- |
| 12:42:08 | 拔电；Health 最后几次通知仍是充电。 |
| 12:42:09 | 采样首次看到 AC、USB-C 都离线，电池为放电。采样精度约一秒，各文件不是同时读取。 |
| 12:42:21 | HAL 实时读取为放电，Android 保存的状态仍是充电。 |
| 12:44:06 | 实际独立定时器周期为 600 秒。 |
| 12:47:40—12:47:48 | 运行追踪确认无关 USB 事件反复重启 60 秒等待。 |
| 12:51:58 | Android 仍为充电，定时器剩约 10.6 秒。 |
| 12:52:08.809 | 定时器到期，Health 发出放电通知，电压更新为 13132 mV。 |
| 12:52:18 | 确认 Android 保存的状态已变为放电。 |

主要文件：

- `baseline.txt`、`unplugged.txt`：拔电前后的内核、HAL 与 Android 状态。
- `power-timeline.txt`、`power-transitions.json`：300 次采样及状态变化摘要。
- `health-fd-and-cache.txt`：实际定时器周期及电池驱动缓存设置。
- `health-strace.txt`、`health-strace-decoded.txt`：Health 进程的 8 秒运行追踪。
- `kernel-live.txt`：Health 通知与 USB 重试日志，包含测试前的历史记录，需按时间筛选。
- `unplugged-6min.txt`、`unplugged-timer-check.txt`、`unplugged-after-timer.txt`：恢复前后的对比。
- `analysis-metadata.json`、`SHA256SUMS`：分析摘要与证据文件校验值。

两个判断仍需保留限定：

1. **拔电瞬间为什么暂时还读到充电，尚未唯一确定。** 电池驱动有 1 秒缓存，固件也可能先发通知、后更新状态。驱动源码 1070 行附近记录过这类行为，但本轮没有追踪固件内部时序。
2. **直接查询 HAL 不等于 Android 已经更新。** HAL 的诊断查询会重新读取电池，但不会因此向 Android 发送状态通知。本次最终恢复是通过正式通知和 Android 状态共同确认的。

设备上的 Health 程序与本地同名构建产物校验值一致，SHA-256 为 `be094375a0692eb106439b8a0fcb9f0a102688e0fce15c8b3ecf2b0149c9b9dc`。原始容量单位为 µAh，换算为 mAh 需除以 1000；只有能量数据时，换算公式为 `Q[µAh] = E[µWh] × 1000000 / V[µV]`，前提是电压来源可靠。
