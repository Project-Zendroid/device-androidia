# Latitude 7350 新镜像问题定位（2026-11-17）

本次仅做 ADB 读取、源码/构建产物核对和日志归档，没有修改功能源码、编译、加载模块、修改 SELinux、重启或刷机。设备为 Dell Latitude 7350 Detachable，产品 `pvhk4`。

用户确认：当前已拔掉充电器；此前卡死时画面定格、触摸无响应，最后长按电源恢复。

## 结论与证据强度

| 问题 | 当前定位 | 证据强度 |
| --- | --- | --- |
| 拔电后仍显示充电 | BAT0 已报告放电，但 USB-C/UCSI 电源仍报告在线，Health 因而仍上报 USB powered；本次启动有 UCSI 查询超时 | 状态冲突已确认；固件/驱动为什么没有清除连接状态仍待查 |
| 耳机与外放都无声 | SOF 加载器找不到当前内核版本的模块目录，提前退出；镜像装入了旧版本模块，内核没有注册任何声卡 | 直接故障已确认；构建规则存在与产物吻合的旧版本捕获问题 |
| 电池温度 0°C | BAT0 没有 `temp` 节点，Health 读不到温度，返回默认 0 | 已确认；不能把它当作真实温度 |
| 健康度 Unknown | BAT0 没有 `health` 节点，也未提供标准电池健康状态/寿命数据 | 已确认；容量保持率与 Android 健康状态不是同一指标 |
| 容量 65000 mAh | 产品 overlay 的 `battery.capacity` 写死为 65000，和 BAT0 数据不符 | 配置错误已确认；应用该字段的来源与配置吻合 |
| 电量计数为 0 | 标准 BatteryMonitor 查找 `charge_counter`，设备只有 `charge_now`，当前板级钩子没有设置映射 | 已确认 |
| 放电电流仍为正 | ACPI 暴露的 `current_now` 是正的大小值，Health 原样上报，没有按充放电状态处理符号 | 当前行为已确认，后续需按接口语义适配 |
| 充放电后整机卡死 | 留存日志在放电后约两分钟中断，下一次为新启动；未捕获明确崩溃栈，pstore 无后端 | 根因未确认，不能归因于电池 HAL 或 UCSI |

原始证据目录（源码树根目录下）：`out/latitude-regression-diagnostic-20261117-105753/`。本报告中的 10:xx 时间均为设备日志原始时间，不用于判断主机时钟或编译时区。

## 1. 无声：新内核与旧模块被打进同一套镜像

设备实测：

```text
uname -r: 6.12.92-g669686aa5667
/proc/asound/cards: --- no soundcards ---
PCI 0000:00:1f.3: 8086:7e28，未绑定驱动
vendor.modules.sof.status: failed
vendor.modules.sof.error: missing_modules_dep
ro.vendor.boot.moduleslocation: /vendor_dlkm/lib/modules
实际版本目录: /vendor_dlkm/lib/modules/6.12.92-g75d0b3257993-dirty
snd-sof-pci-intel-mtl.ko vermagic:
  6.12.92-g75d0b3257993-dirty SMP preempt mod_unload modversions
```

加载脚本 `device/intel/mixins/groups/audio/pvhk4/load_sof_audio.sh` 使用
`$module_root/$(uname -r)/modules.dep`。新内核对应的目录不存在，脚本在执行任何 SOF modprobe 前就退出。

因此当前故障阻断在声卡驱动加载阶段，无法进入 PCM、mixer、耳机路由或实际播放验证。不能据此判定之前的耳机路由修复失效。

已把设备上的 SOF `.ko` 拉回，用 `readelf -p .modinfo` 直接核实版本。设备 `.ko` 和本地 `out/target/product/pvhk4/vendor_dlkm/lib/modules/` 下对应 `.ko` 的 SHA-256 一致：

```text
26533d681f291ce6e01b4fe9097b297c1e58aacccb91f4e2ea38082026d6c239
```

设备加载脚本也与本地 vendor 产物哈希一致。说明本地待打包模块本身就混入旧版本，不能只怀疑漏刷某个分区。

本地同时存在正确的新模块：

```text
out/target/product/pvhk4/obj/kernel/include/config/kernel.release
  = 6.12.92-g669686aa5667
out/target/product/pvhk4/obj/kernel/lib/modules/6.12.92-g669686aa5667/
  kernel/sound/soc/sof/intel/snd-sof-pci-intel-mtl.ko
  vermagic = 6.12.92-g669686aa5667
```

也就是说，新模块已产生，但最终 vendor_dlkm staging 选了旧目录。

构建规则定位：

- 模板：`device/intel/mixins/groups/kernel/AndroidBoard.mk`，第 27 行的 `KERNELRELEASE := $(shell cat .../kernel.release)`。
- 生成文件：`device/intel/project-celadon/pvhk4/AndroidBoard.mk`，第 283 行读取版本，第 446 行起的 `copy_modules` 用此变量选目录。

`:=` 在解析阶段就固定旧值。如果同一轮构建更新了 kernel.release，后续复制动作仍可沿用构建前的旧版本。旧模块目录保留在 obj 中，使这种错误能够成功复制而不报错。这个机制与现场产物完全吻合；本次没有重新构建重现。

后续修复应在内核和模块安装完成后读取实际 release，并校验复制来源、目标目录和模块版本一致；同时检查 vendor_dlkm 镜像依赖。不能只改脚本硬编码旧目录，或仅把旧目录改名来绕过检查。源码模板和生成配置需要按 mixin 流程保持一致。

证据：`audio-loader.txt`、`loader-and-typec-status.txt`、`modules-and-missing-battery.txt`、`device-audio-module-info.txt`、`newly-built-audio-module-info.txt`、`audio-hardware.txt`、`confirmed-unplugged-state.txt`。

## 2. 充电显示：电池状态与 USB-C 状态矛盾

同次采样读取到：

```text
AC/online = 0
BAT0/status = Discharging
ucsi-source-psy-USBC000:001/online = 1
该端口仍保留 PD、20 V、3 A 的报告值
typec 下仍有 port0-partner
Health: batteryStatus=DISCHARGING，chargerUsbOnline=true
dumpsys battery: status=3，USB powered=true
```

这说明电池侧已经知道正在放电，USB-C 侧却还认为有外部电源。Health 的 USB powered 来自 `system/core/healthd/BatteryMonitor.cpp` 对 power_supply `online` 的扫描，并非本次空实现的板级钩子主动伪造。

`kernel/linux-intel-lts2024/drivers/usb/typec/ucsi/psy.c` 中的 `ucsi_psy_get_online()` 使用缓存的 connector connected/sink 状态计算 online。本次启动还记录了：

```text
11-17 10:45:47.607586 ucsi_acpi USBC000:00:
ucsi_handle_connector_change: GET_CONNECTOR_STATUS failed (-110)
```

该超时支持连接状态未成功刷新的怀疑，但还不足以区分 UCSI 驱动、ACPI/EC 固件或具体事件处理问题。它发生在重启之后，不能拿来证明前一次卡死原因。

前一次启动中，10:37:06 已从 `chg=au` 变成 `chg=u`；10:37:30 和 10:38:30 的电池状态已是 `st=3`（放电），但仍保持 `chg=u`。因此不是电量百分比读错，而是供电来源标志没有同步。

不应仅凭 DISCHARGING 就全局强制清掉所有 charger 标志：真实接电但电源功率不足时也可能放电。下一步应在 pvhk4 上记录一次受控的充电器插入/拔出，同时比较 AC、BAT0、UCSI、Type-C 和 Health 变化，再决定驱动修复还是设备限定的兼容策略。本次没有要求用户重复插拔。

证据：`power-audio-state.txt`、`confirmed-unplugged-state.txt`、`previous-boot-timeline.txt`、`persistent-logd/logcat.002`。

## 3. 温度、健康度、容量和电流是不同的缺口

BAT0 实际提供：

| 数据 | 原始值 | 含义 |
| --- | ---: | --- |
| capacity | 55 | 当前电量百分比，初次采样时已正确 |
| charge_now | 2057000 µAh | 剩余电荷约 2057 mAh |
| charge_full | 3739000 µAh | 电池报告的当前满充容量约 3739 mAh |
| charge_full_design | 3984000 µAh | 电池设计容量约 3984 mAh |
| cycle_count | 4 | 循环计数 |
| temp | 不存在 | 当前 BAT0 接口未提供电池温度 |
| health | 不存在 | 当前 BAT0 接口未提供标准健康状态 |
| charge_counter | 不存在 | AOSP 自动发现的节点与此机器的 charge_now 不同 |

`system/core/healthd/BatteryMonitor.cpp` 默认找 `temp`、`health` 和 `charge_counter`。当前 `healthd_board_init()` 只设置轮询间隔，`healthd_board_battery_update()` 直接返回，没有补充设备节点映射或缺失字段。

温度 0 来自没有读到数值的默认结果，不是测量到 0°C。系统虽然有 SEN1–SEN6 等 ACPI thermal zone，但没有证据证明其中某个就是电池传感器，不能拿 CPU/机身温度代填；需进一步核对固件接口与传感器用途。

Health 的 Unknown 是缺少健康状态数据。`3739 / 3984 ≈ 93.85%` 只能作为电池报告容量的保持率估算，不能据此断言 Android 的 GOOD/过热/过压等安全状态。

65000 mAh 配置位置（两处都存在）：

```text
device/intel/mixins/groups/device-specific/pvhk4/overlay/frameworks/base/core/res/res/xml/power_profile.xml:150
device/intel/project-celadon/pvhk4/overlay/frameworks/base/core/res/res/xml/power_profile.xml:150
<item name="battery.capacity">65000</item>
```

旁边还保留了 “There is no real battery in GP MRB” 的参考板注释。截图里的 System data 数值与该常量完全一致；HAL 的满充/设计容量字段其实已分别读到 3739000/3984000 µAh。后续应修正产品静态配置，并把 charge_now 映射给 charge counter。

此外，放电时 `current_now` 仍是正值，Health 原样转发；这还会误导依赖电流符号的应用。应依据实际 ACPI 数据语义及充放电状态适配，不能无条件取反。

## 4. 卡死：有时间窗口，没有故障现场

留存日志时间线：

| 设备日志时间 | 留存证据 |
| --- | --- |
| 10:37:06 | 电量 54%，电池仍为 Charging，AC 标志消失，USB 标志保留 |
| 10:37:30 | 转为 Discharging，电压降至约 11.935 V，USB 标志仍保留 |
| 10:38:30 | 继续 Discharging，电压约 11.871 V |
| 10:39:24.519 | 上次启动最后一条留存日志：普通 Wi-Fi 状态轮询 |
| 10:44:26 | 新一次内核启动 |

这个时间线与用户描述的拔电一段时间后卡死、长按电源恢复相容，但日志末尾时间不等于精确卡死时间，可能有未落盘内容。

没有在保留日志中找到明确 kernel panic、RCU stall、soft lockup、GPU HANG、Watchdog 杀 system_server 或 ANR 的证据。当前 tombstones 与 anr 目录为空；这些缺失都不能排除硬锁死或 GPU/输入链路卡住。

`/sys/fs/pstore` 为空，`/sys/module/pstore/parameters/backend` 是 `(null)`。虽然内核打开了 CONFIG_PSTORE/CONFIG_PSTORE_RAM，但目前没有激活的持久化后端，因此长按电源后无法指望现有 pstore 提供前次内核末尾。

现有日志另外有 USB gadget/ADB 绑定失败和每秒重试；它解释日志被持续刷屏，也会覆盖 dmesg 较早内容，但尚无证据证明它导致卡死。不要仅根据最后一条 Wi-Fi 日志或重启后的 UCSI 超时给卡死定因。

后续定位应优先补齐可跨强制重启保留的内核日志，或在受控复现时从另一台机器持续保存网络 ADB 日志/串口输出，并在卡住时检查 ADB 是否仍响应。只有拿到现场，才区分显示/输入卡住、用户态阻塞、休眠恢复问题或内核硬锁死。

## 5. 建议的后续顺序（尚未执行）

1. 修正内核模块复制阶段的版本选择，并验证 kernel.release、vendor_dlkm 目录与 SOF 模块版本一致，再打包。声卡恢复后，分别实际验证外放、耳机及插拔路由。
2. 对 USB-C 做单次受控插拔取证，定位在线状态残留；不能用改 UI 掩盖底层状态冲突。
3. 修正 pvhk4 的静态设计容量、charge_now 映射和电流符号；健康与温度按真实可用数据提供，缺失时明确表示未知。
4. 补持久化崩溃取证，再排查偶发卡死；不在证据不足时直接修改 CPU/GPU 电源管理策略。

本次没有验证任何修复效果，也没有主动触发再次卡死。
