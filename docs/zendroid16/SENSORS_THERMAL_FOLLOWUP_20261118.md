# 传感器方向、自动亮度与公共 Thermal 初步适配

本轮承接公共传感器修复，按用户反馈修正 Dell Latitude 7350 / pvhk4 的竖屏方向与亮度曲线，并把现有 Thermal HAL 接到本机内核。公共温控实现覆盖 pvhk4、hp_89c3、caas 三个现有 lunch 产品。设备实际存在什么温度、功耗及散热节点，仍由内核决定。

## 传感器两项修正

### 竖屏方向

现场已运行原生传感器 HAL，SELinux 为 Enforcing，框架有 6 个真实传感器。原有加速度属性为 `diag(1,-1,-1)`。用户已确认两个横屏方向正确、两个竖屏方向相反。

仅把加速度 X 轴改号，属性调整为 `diag(-1,-1,-1)`；Y/Z 保留。按 WindowOrientationListener 的 `-atan2(-x,y)` 判断，X 改号交换旋转 1/3，保留 0/2，正好对应本次反馈。这里是加速度读数符号修正，不声称这个矩阵是一个刚体旋转。陀螺仪、磁场配置本轮保留。

三个轴向属性移至 `device-specific/pvhk4/init.rc`，公共 sensors/native 不再把 Dell 校准值套用给其他设备。未改框架旋转函数、传感器采样逻辑或虚构传感器值。四方向的实际显示效果须刷机复测。

### 自动亮度

现场室内 ALS 约 130 lux。框架读取的原始曲线把低光档位设得较高，首次自动调节记录在约 167 lux 时达到约 0.50 的线性亮度。用户后来手动调低，框架存在临时学习曲线，因此当前亮度不能作为原始曲线的输出。

保持 lux 分界 `[50,300,720,2000]` 和真实传感器值，只把 LCD 曲线由 `[60,100,140,200,250]` 下调为 `[12,24,48,100,230]`。这让室内亮度较低，强光下仍可提高。数组长度、范围及严格递增关系已检查；没有修改光照单位、按钮/键盘背光或 Android 自动亮度算法。

现场 `screen_auto_brightness_adj=-0.85335445`，为原曲线下手动压低亮度留下的偏移。本轮没有在旧系统上清除它。若保留数据刷机，这个偏移可能叠加到新曲线上；验收默认曲线前可执行 `adb shell settings put system screen_auto_brightness_adj 0`，再关闭、开启一次自动亮度以重新采样。之后可按喜好手动调整。

## Thermal 的最小实现

实际生效路径为 `vendor/intel/hardware/interfaces/thermal/aidl/default`。保留已有 AIDL 服务、APEX、方法名称、coretemp 备用读取函数和每秒轮询线程，只替换关键数据与控制通路。保留的 HIDL 实现也移除 VM 路径，但当前产品只安装 AIDL。

1. 按 thermal zone 的 `type=x86_pkg_temp` 发现 CPU 温度，不再固定 thermal_zone0；多封装取最高温度，读取无效或缺失时不捏造温度。AIDL 保留原有 coretemp 备用发现；共享发现与功耗控制放在 `thermal/NativeThermal.h`。
2. 删除 AF_VSOCK、端口、宿主通信协议结构、接收/重连与虚拟机数据分支。删除 thermal auto_hal.in 的 QEMU 判断、构建入口和三个产品的生成副本。对应 vsock 豁免和 socket、串口、CAN 权限删除。
3. 参考 nmb271 当前实际使用的 `groups/thermal/nmb271/thermal-conf-nmb271.xml`，并非 nmb271 目录中旧的 intel-thermal-conf.xml。状态阈值按其 HAL 使用 50/60/70/75/80/90°C；每次重新选择最高命中等级，降温能回到较低等级和 NONE，只在初次有效采样、状态变化或新注册时通知。回调按类型过滤、在锁外执行，注销从实际通知列表删除。
4. 实际控制仅使用内核已启用的 RAPL package long-term power budget（PL1），每秒根据温度处理。保留 nmb271 的 60/65/70/75/80°C 分级及 3°C 回差；不加入 ThinkPad 风扇接口、固定频率、固定 12 W 启动预算、PL2 或时间窗口改写。
5. 读取当前固件预算作为恢复基准，目标始终取固件基准与本档限制的较小值。低于最低档回差、正常退出时恢复基准。写入成功必须回读，失败会重试；同档期间若预算被外部提高，会重新施加限制。没有 RAPL 的设备仍报告真实温度，不伪装控制成功。异常杀死服务可能保留较低预算直到恢复或重启；本轮不增加持久化状态管理。
6. 报告内核实际注册的 cooling_device 当前状态，不返回假风扇。RAPL 控制和这些 Processor cooling device 是不同的内核接口，不能用 Processor 的 cur_state 是否变化单独判断 PL1 控制是否工作。
7. 当前树没有 thermal-daemon 源码。因此不大量导入旧 daemon 和依赖，直接在原有 HAL 线程运行控制，公共配置删除缺失的程序及旧 NUC 配置的安装和启动依赖。mixin 名称暂保留 thermal-daemon，避免不必要地重命名产品选择。

| CPU 温度 | RAPL 长期预算上限 | 降档回差 |
| --- | --- | --- |
| < 60°C，且已退出回差 | 启动时读取的原预算 | 从首档降回需 < 57°C |
| ≥ 60°C | 8 W | 3°C |
| ≥ 65°C | 7 W | 3°C |
| ≥ 70°C | 6 W | 3°C |
| ≥ 75°C | 5 W | 3°C |
| ≥ 80°C | 4 W | 3°C |

50°C 原配置只有固定频率约束，本轮不移植该约束；50°C 仍用于 HAL LIGHT 状态。90°C 使用 nmb271 HAL 的 SHUTDOWN 状态，框架接收到后可能触发热关机。本轮不通过实际加热到 90°C 验证关机。

这些功耗值来自用户指定的 nmb271，尚未针对每个机型优化性能与散热平衡；较低固件预算不会被提高。

## SELinux 与启动权限

APEX 服务改用 system 身份，保持 hal_thermal_intel 域。ueventd 将 package `constraint_0_power_limit_uw` 设置为 system:system、0660，并在设备事件中执行 sysfs 标签恢复。给该文件建立独立 `vendor_sysfs_thermal_power_limit` 类型，HAL 只对这个控制文件开放读写；powercap 其他文件只读，热区和 cooling_device 只读。没有开放整棵 sysfs 写权限，没有 permissive。

只合并 thermal 和必要的 sensors、pvhk4 生成片段，保留已有电池、声音、模块打包等本地修改。

## 验证与产物

- AIDL 服务、Thermal APEX、保留的 HIDL 编译通过；SELinux neverallow、上下文和 APEX 策略检查通过。
- 主机 ASan/UBSan 测试覆盖 zone 编号变化、按类型发现、多封装最高温、无效温度、五档功耗、3°C 回差、低温恢复、较低固件预算、外部提高预算和写失败重试。
- 配置检查覆盖三个产品不再引用 Thermal VM 自动检测或缺失 daemon，Dell 校准只在本机，旋转公式的 0/2 保持与 1/3 交换，以及亮度数组合法性。编译后的 framework 资源已读回新曲线。15 份生成配置的无关片段及 22 项原有无关 diff 已核对保持。
- ADB 独立测试程序直接使用本轮实际 AIDL Thermal 对象、同一编译参数及链接对象；不注册为框架 Thermal 服务，不替换运行中的 APEX。真实设备五档 PL1 写入与回读、原 25 W 预算恢复、14 个实际 cooling device、温度 getter、重复注册、类型过滤与注销均在测试范围。
- 实际 HAL 域下的新 SELinux/DAC 权限，以及启动后框架收到新阈值，仍须用本轮 flashfiles 刷机确认。ADB 探测运行于已有 su 域，不能冒充这一验收。

真机测试共 600 秒，其中前 480 秒为 4 线程负载，后 120 秒观察恢复。负载初期温度短时达到约 75°C，控制生效后大多稳定在 61–66°C，封装功耗约 7.4 W；停止负载后约 10 秒恢复原 25 W 预算，最后降到 49°C 并回到 NONE。五档实际写入与回读、回调注册/过滤/注销、结束时预算恢复全部通过。没有向风扇或 cpufreq 设置固定值。另记录全部 14 个 CPU policy，min/max 频率设置全程不变，实际频率由内核动态调整。完整 `make -j8 flashfiles` 首轮通过（29:36），最后一轮纳入启动配置/策略精简并复核 HIDL 后再次通过（10:35）。

最终 ZIP CRC、包内 boot/vendor_boot/vbmeta 与 target_files 对照、super 分区对照及 AVB 签名/哈希树校验全部通过。已从包内分区读回 Thermal APEX、原生传感器服务、X 轴属性、亮度曲线 `[12,24,48,100,230]`、PL1 权限、VM 自动检测移除和仅安装 AIDL；386 份内核模块的 vermagic 与 boot 内核版本一致。最终启动配置与当前源码哈希一致。

最终刷机包：`out/target/product/pvhk4/pvhk4-flashfiles-userdebug-cyanogen.zip`。

SHA-256：`2d74220310e23ac36975772a365cca4ae6df30c5168e4b53ed628453c0798782`。

包大小：1114135148 字节。校验文件为同目录 `.zip.sha256`。完整核对结果为 `out/sensors-thermal-20261118/final-verification.json`。日志、测试源和镜像核对脚本位于 `out/sensors-thermal-20261118/`。

沿用之前约定：本轮不自动刷机，待用户确认传感器四方向、亮度及新 Thermal 启动验证后再本地提交；不混入已有电池/声音改动。
