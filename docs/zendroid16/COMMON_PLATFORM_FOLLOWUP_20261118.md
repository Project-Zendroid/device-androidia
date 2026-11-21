# 公共电池、传感器、截图和 Wi-Fi 最小修复（2026-11-18）

## 交付与适用范围

本轮修改放在公共 Intel HAL、Sensors AIDL 转换层、SystemUI、Wi-Fi 服务与公共 sensors/native mixin 中。当前源码中的 `caas`、`pvhk4`、`hp_89c3` 都使用同一原生传感器实现；三个产品已有生成的 ueventd 片段同步更新，后续生成仍以公共 mixin 为准。本轮没有新增机器型号判断，没有修改之前的坐标矩阵、亮度曲线或 Thermal trip points。

刷机包：`out/target/product/pvhk4/pvhk4-flashfiles-userdebug-cyanogen.zip`。校验文件同目录，扩展名 `.zip.sha256`。

本轮所有现场记录、探针、构建日志、包内审计及修改保留检查位于 `out/platform-followup-20261118/`。最终 SHA256 和包内审计结果见该目录 `final-verification.json`。

## 1. 拔电后的充电图标：当前证据不足以归因于 UCSI

初次取样看到 Android USB powered=true、status=Discharging，而稍后读取 AC/UCSI 的 online 都为 0。但这不是原子取样，不能仅凭两份不同时间的数据认定内核 UCSI 有残留状态。

请用户只进行一次拔电后，连续六次、约十秒的检查均为：

- 内核 AC=0、两个 UCSI online=0、BAT0=Discharging。
- BatteryService AC/USB powered=false，status=3，最大充电电流/电压清零。
- 第二轮同时检查 SystemUI，BatteryController 和 QS/锁屏/状态栏三个 BatteryMeterView 的 plugged/charging 均为 false；实际屏幕截图也没有闪电。
- 用户补充刚才曾多插拔一次；随后明确确认拔掉后显示放电。

因此本轮没有修改 UCSI 驱动，也没有隐藏充电图标、根据 Discharging 强制覆盖电源在线状态。本轮未稳定复现偶发图标残留，不能宣布它已被彻底修复。

只补强了已存在的 Health 延迟复查：`RequestBatteryUpdateAfter()` 保留最早待处理截止时间，避免连续 power_supply 事件反复把 1.5 秒复查向后推。该改动改善事件密集时的确定性，但不等同于已证实的本次图标根因。

证据：`unplug-observed.txt`、`battery-ui-unplug.txt`、`unplug-screen.png`。提取实际请求函数的时钟测试验证了 1499 次重复事件不推迟复查，并验证重新安排和更早截止时间。

## 2. 传感器迟钝：修复采样、读取与抑制条件

### 修改前的实际情况

- 加速度计、陀螺仪内核 sampling_frequency 固定为 10Hz。HAL 的 batch() 只记录软件周期，不写硬件频率。
- 每个向量通过三个独立 sysfs raw 读取完成。HID 驱动会逐次执行同步 GET_REPORT、处理传感器电源状态。
- 工作线程在读取后按读取前的时间再等待一个周期，额外叠加读取耗时。
- HID 的 hysteresis 会压掉静止或轻微变化时的事件。只加缓冲还不够：最初的加速度探针出现了开始约 94Hz、随后停止输出的问题；将运动通道阈值清零后，静止采样也稳定了。

DevCheck 当前物理加速度详情页请求的是 66.667ms，即约 15Hz，而不是游戏速率。AOSP 开头的这些融合传感器使用同一组底层物理传感器；它们注册时会改变底层请求，不能把应用页面刷新差异直接解释成两套硬件性能。

### 最小处理

1. 保留现有动态枚举、轴选择、单位换算、完整样本提交与每产品坐标矩阵。
2. 加速度计和陀螺仪优先读取一个完整 IIO scan，使用非阻塞字符设备缓冲；不支持 scan 或创建失败时保留直接读取路径。
3. 按应用请求设置硬件 sampling_frequency。拒绝某一频率的驱动保留可用路径并记录告警，不伪造高频事件。
4. 仅对运动通道将 hysteresis 设为 0，避免连续模式停报；光感等 on-change 通道不改阈值。
5. 限制内核队列为一个 scan，减少旧数据排队；EAGAIN 时及时重试，不把空缓冲当作已采样而再等整个周期。
6. 从实际完成读取的时刻计算剩余等待时间；可用时接受 BOOTTIME 扫描时间戳，否则用读取完成的 BOOTTIME。此机固件提供的是实时时钟时间戳，即使 IIO clock 属性设为 boottime 也仍如此，因此不会将 Unix 时间直接交给 Android。
7. 同一物理设备上发现多种传感器时，保留原直接路径，避免争抢同一个缓冲；共享设备频率按当前最短请求周期协调，配置操作加锁。

### 真机结果

独立探针使用本轮真实 AIDL Sensor 工作线程、真实 libiio、真实内核节点。在 su 上下文运行，短暂暂停旧 HAL，结束后恢复旧 HAL、原频率、hysteresis 和时钟配置。它不是已刷入新 SELinux 域下的最终验收。

最终并用测试同时运行加速度计、陀螺仪和 250ms 光感：

| 请求/场景 | 加速度计 | 陀螺仪 |
|---|---:|---:|
| 100Hz，两种运动传感器与光感同时开启 | 约 97.5Hz | 约 99.1Hz |
| 并用事件间隔 P95 | 约 10.18ms | 约 10.22ms |

50Hz 和约 15Hz 的独立请求也通过。固件实时时钟时间戳与读取时实时时钟相比，并用年龄 P95 约 21ms；这个数字包含固件时钟差，不能当作完整游戏输入到屏幕显示延迟。探针回调距 HAL 自己填写的时间只有几微秒，也不能用来宣称硬件端到端延迟只有几微秒。

原有 ASan/UBSan 测试仍通过：动态数量、重复 ALS、组合 IMU、轴/单位/offset、损坏设备隔离、失败读取不混合新旧轴、无效 handle、空 IIO 上下文。没有重新引入虚拟机、网络后端或假样本。

## 3. Quick Settings 截图按钮

参考 Zendroid11 的 QSFooterImpl，按钮加入公共 QS 底栏、设置按钮旁：

- 短按：收起面板，等待收起完成后再延迟 480ms 截图。
- 长按：保留展开的 Quick Settings，80ms 后截图。
- 使用系统 ScreenshotHelper，保留系统截图预览、编辑和保存流程。
- 请求进行中屏蔽重复请求；10 秒超时可恢复；旧请求的延迟回调不能污染后续请求。

沿用既有截图图标与翻译字符串，不增加设置项或改 QS 整体结构。

真实控制器代码的受控 Handler/Shade 测试已覆盖：收起完成前不截图、480ms/80ms 时序、长按保持面板、去重、空结果、超时、过期收起与完成回调。SystemUI 编译通过；按钮在新镜像上的视觉和实际保存行为仍需刷入后验收。

## 4. SoC Temperature Sensor

复用已有但未发布的 DeviceTempSensor 类和公共 NativeThermal 读取方法：按 thermal zone 的 type 发现 `x86_pkg_temp`，多 CPU package 取最高有效值。只有启动时真实可读才发布，handle 位于动态 IIO 传感器之后。

- 名称：`SoC Temperature Sensor`，单位 °C。
- 使用旧 TYPE_TEMPERATURE=7，string type 为 `android.sensor.temperature`。不把 CPU 温度当作环境温度，也不增加环境温度硬件特性声明。
- Android 16 AIDL 删除了枚举 7，但 Java/原生传感器服务仍支持它。因此在公共 AIDL 转换层补充类型 7 标量的双向转换，不修改冻结的 AIDL 接口。
- 每秒检查一次、变化时上报；即使应用请求 FASTEST，也不会变成高频读取 thermal sysfs。
- 无可读 CPU zone 时不发布；运行中读取失败不伪造温度。

真机探针读到 42–48°C。另一独立真机测试调用实际 AIDL 转换库，验证类型 7、温度值、handle、时间戳的往返，并确认原光感与私有 inclinometer 转换未受影响。

## 5. Wi-Fi：自动验证失败保留重试机会

公共 ClientModeImpl 原先在从未验证成功的 AP 首次网络验证失败时，直接设置 `DISABLED_NO_INTERNET_PERMANENT`。短暂上游故障或验证服务不可达会因此留下跨重启的自动连接禁用。

本轮只把这个自动验证失败分支改为 `DISABLED_NO_INTERNET_TEMPORARY`。沿用系统已有的临时重试、重启时不持久化临时黑名单的机制；不关闭联网验证，不改 SSID/密码，不覆盖用户的 allowAutojoin 或明确拒绝自动连接。

既有永久禁用记录不会被批量清除，因为旧记录也可能代表用户主动选择。对已经受旧版本影响的网络，需要在 Wi-Fi 列表中手动选择连接一次；之后的新自动验证失败不再由本分支变成永久禁用。

在当前设备运行了 7 项实际 FrameworksWifiTests，全部通过：首次验证失败、已验证网络、近期/较久前手选网络、允许无互联网网络、主动禁用的永久/临时行为。测试 APK 已卸载。当前启动的 AP 本身能够自动连接，本轮没有复现用户描述的全部 Wi-Fi 场景，因此不能保证覆盖驱动、认证或其他 AP 的所有断联原因。

## 6. 权限、构建与后续验收

- 公共 SELinux 只增加 IIO 配置节点读写、IIO 字符设备访问、CPU thermal 节点只读。
- 公共 ueventd 将 motion 频率、hysteresis、扫描 enable、buffer 控制、时间戳时钟和 `/dev/iio:device*` 交给 system。属性逐个列出：当前 Android ueventd 的 attribute 字段不展开通配符，不能用 `scan_elements/*_en` 代替具体属性。
- 保留 Enforcing；不授予传感器 HAL 写 thermal/功率阈值的权限。
- 保留检查确认 130 份原有文件差异或未跟踪文件未改变；三个产品的传感器权限生成片段与公共来源一致。
- 构建完成后，从实际 flashfiles 的 super、system、system_ext、vendor 和 APEX 中提取并验证新 HAL、SystemUI、Wi-Fi 服务、Health、转换库载体、SELinux、ueventd、AVB 和内核/模块一致性。具体结果见 `final-verification.json`。

建议刷入后按顺序验收：

1. 保持亮屏、一次只拔插充电器，检查图标是否在放电时恢复。
2. 检查物理加速度/陀螺仪响应，使用请求 100Hz 的游戏或测试工具再评价高频表现；DevCheck 的普通详情页本身只请求约 15Hz。
3. QS 短按截图应不包含展开面板；长按应包含展开面板，并确认系统保存与预览正常。
4. DevCheck/TYPE_ALL 能看到 SoC Temperature Sensor，其数值随 CPU 温度变化。
5. 用之前有问题的 AP 检查重新连接及重启自动连接；旧永久禁用记录先手动选择一次。

本轮没有自动刷写或重启设备。按照前文约定，等待用户刷入确认后再做本地提交；新代码的编译与探针通过不替代用户的最终硬件验收。
