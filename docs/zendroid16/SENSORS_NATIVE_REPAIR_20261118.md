# 公共传感器 HAL 本机化修复（2026-11-18）

本次仅处理传感器；温控留待后续。公共配置覆盖现有 `pvhk4`、`hp_89c3`、`caas` 三个 lunch 产品，新产品选择 `sensors: native` 即可复用。最终是否存在某类传感器取决于硬件、驱动和可读的 IIO 通道，不再受静态列表开关影响。

## 现场事实

ADB 设备为 Dell Latitude 7350 Detachable / pvhk4，运行 Linux 6.12.92。修改前 SELinux 为 Enforcing，`dumpsys sensorservice` 返回 No Sensors，IIO 目录只有 sysfs trigger。

内核已经配置 `CONFIG_INTEL_ISH_HID=m`，模块也已打包，缺少的是启动加载。使用 `/vendor/lib/modules/$(uname -r)` 中的 modules.dep 加载模块后，内核出现（完整公共脚本补载 inclinometer 驱动后共 6 个）：

| 内核设备 | 名称 | 对应 Android 类型 |
| --- | --- | --- |
| iio:device0 | accel_3d | 加速度 |
| iio:device1 | gyro_3d | 陀螺仪 |
| iio:device2 | als | 光线 |
| iio:device3 | als | 光线，单独 handle |
| iio:device4 | magn_3d | 磁场 |
| iio:device5 | incli_3d | 私有三轴倾角，单位为度 |

直接使用 `/vendor/lib/modules` 作为 modprobe 根目录会错误地查找不存在的 `kernel/drivers/...`；必须优先使用带内核版本的目录。

## 关键修改

1. AIDL 保留原有 Sensor 工作线程、FMQ、activate/batch 和事件结构。iioClient 改为本机 libiio context；每次上报前读取完整样本，任一轴读取失败便不发送该样本，不再返回模拟重力、固定光照等假数据。
2. 按标准 IIO 通道标识识别物理量，不要求驱动名称必须是 Intel HID 名称。检查完整通道、scale、可选 offset 和首次 raw 读取；单个坏设备不阻止其余设备注册。动态分配 handle，同类设备分别注册；合并 IMU 中的不同物理量也可分别识别。
3. 使用 `(raw + offset) * scale`；磁场 Gauss 转微特斯拉，压力 kPa 转 hPa，温度/湿度由毫单位转 Android 单位。可识别加速度、陀螺仪、磁场、光线、重力、压力、温度、湿度及倾角；只有内核实际提供完整、可读取且单位明确的通道才注册。倾角使用 `DEVICE_PRIVATE_BASE` 和 `com.zendroid.sensor.inclinometer` 上报三轴角度，不伪装为带航向的 Android ORIENTATION。未实现从任意四元数格式推导融合传感器。
4. 继续沿用直接 raw 读取；batch 控制现有线程读取间隔，不向只接受离散硬件频率的 HID 驱动写入任意频率。未增加融合算法、机型坐标变换或缓冲采集框架。
5. AIDL、保留的 HIDL 共用本机 IIO 客户端；旧式 HAL 也只保留本机后端。删除重复嵌入的网络/vsock 后端及宿主 IP 配置。大量删除行来自旧后端和重复库，未重写 Android 框架。
6. 公共 native mixin 启用 ISH 模块并在 post-fs-data 加载对应驱动，再启动 HAL。各产品只更新传感器生成片段，保留开始前的电池、声音、模块打包等本地改动。
7. 公共 SELinux 为 IIO 子树新增 `vendor_sysfs_iio` 标签，HAL 只读 IIO 文件并遍历父目录；删除传感器 vsock 豁免、串口、宿主 IP 属性和 thermal sysfs 写权限。没有设置 permissive，没有开放整棵 sysfs 文件读写。

## zendroid11/nmb271 参考边界

复用本机 libiio 0.18 后端、完整轴校验、scale/offset、失败样本不提交的做法。Android 16 使用 AIDL 接口，不移植 Android 11 的 HIDL 接线、ThinkPad 的 X/Y 反转、设备专属路径或额外融合/缓冲改造。

## 验证记录

- 主机测试使用真实本机后端和 iioClient，只有 sysfs 根目录重定向到测试夹具；ASan/UBSan 检查同名双 ALS、不同驱动名、轴顺序、非数据通道过滤、scale/offset、磁场单位、缺轴设备隔离、读取失败原子性、空目录和越界 handle。
- AIDL、保留的 HIDL 实现与完整 `selinux_policy` 实际构建通过，包括 neverallow、上下文、策略测试。
- 扩展主机测试还覆盖组合 IMU、压力/温度/湿度单位；有效 11 项传感器、空列表均通过 ASan/UBSan。
- 使用相同 Android 编译参数、IIO 静态库构建独立探测程序，放在 `/data/local/tmp` 运行，未替换运行中的 HAL。实际枚举 6 个传感器，每个连续读取 3 次均返回成功；倾角示例约 `(1.116, -0.044, 6.015)°`。加速度约 `(-0.198, -8.883, -4.304) m/s²`，两个光线节点约 2–3 lux；向量传感器完整读取约 30 ms，光线约 100 ms。记录见 `device-probe-results.txt`。这不等于确认高采样率、屏幕坐标或磁场校准已经通过。
- 设备探测运行在已有 ADB root/su 域，证明数据路径和单位；新 HAL 域下的 Enforcing 权限仍以最终刷机验证为准。
- Dell 原有 `android-removed-permissions.xml` 还屏蔽了真实传感器功能。删除已确认存在的 compass/accelerometer/gyroscope/light 四项屏蔽，并补充 gyro/light 特性 XML；加速度和指南针由现有 tablet_core_hardware.xml 声明。其他产品的功能声明仍须按各自实际硬件设置，HAL 公共发现逻辑不依赖这些声明。
- 独立 Android AIDL 事件测试使用实际 `InclinometerSensor` 工作线程及其回调，在 ADB 上收到连续的私有 `data` 载荷，类型、三轴角度和析构退出均通过；该测试显式开启断言。日志见 `device-aidl-event-results.txt`。
- 首轮完整 `make -j8 flashfiles` 成功；最后一轮纳入倾角计与功能声明，并重编 AIDL/HIDL，完整构建再次成功（13 分 27 秒）。HIDL 仅编译校验，最终镜像只含 AIDL 服务。
- 最终 ZIP 的 CRC 全部通过；包内 boot/vendor_boot/vbmeta 与本轮 `target_files` 最终签名版本一致，super 与最终打包产物一致。打包重新生成 AVB 盐值，因此 boot 和分区镜像与签名前 staging 文件的全文件哈希可能不同；包内 boot 的实际载荷、解出的内核均与当前构建相同。
- 从 ZIP 对应的 super 解出分区，确认 vendor、vendor_dlkm、system 与本轮 `target_files` 镜像一致；解出文件后核对原生 HAL（包含倾角私有类型、不含 vsock/宿主 IP）、模块加载脚本及执行顺序、IIO 标签和只读权限、feature XML、功能屏蔽移除，全部通过。
- 对包内 vbmeta、boot、vendor_boot、acpio，以及所有动态分区执行 AVB 验证，签名、哈希及哈希树全部通过。
- boot 内核与当前 bzImage 一致；vendor_dlkm 中 386 份模块（扁平目录与版本目录两份布局）的 vermagic 全部为 `6.12.92-g669686aa5667-dirty`，ISH/HID 六类传感器所需模块完整。
- 所有 3 个产品共 15 份生成配置已对照本轮开始时的快照检查，除传感器片段及 Dell 的传感器功能声明外，其余内容不变；电源 profile 和原有 pvhk4_diffconfig 修改也完整保留。记录见 `baseline-preservation.json`。

最终刷机包：`out/target/product/pvhk4/pvhk4-flashfiles-userdebug-cyanogen.zip`。

SHA-256：`09d616153b3d9eb6cdbeea146af33f0f73eff2d3061a5761ff148f34b46f6184`。

完整镜像核对记录：`out/sensors-native-20261118/final-verification.json`。

构建命令（最终一轮另构建 lpunpack 核对工具和保留的 HIDL 未剥离产物，不将 HIDL 安装进镜像）：

```bash
source build/envsetup.sh
export TARGET_PRODUCT=pvhk4 TARGET_BUILD_VARIANT=userdebug TARGET_RELEASE=bp2a
export BASE_LINUX_INTEL_LTS2024_KERNEL=true
make -j8 flashfiles
```
- 现场手动加载模块只证明内核驱动能枚举；不能代替刷机后的自动加载、SELinux 和框架验收。

## 用户刷机验收与提交

交付 pvhk4 的完整 flashfiles，不在本轮自动刷机。刷入后先确认 Enforcing 下模块自动加载、IIO 有节点、sensorservice 有列表和事件，再分别测试转动设备和遮挡光线。坐标方向和自动亮度须由真机验证，不凭编译通过判定。

按用户要求，确认验证通过后再本地提交。本轮不提前提交，也不把已有的电池/声音修改混入传感器提交。

构建和诊断文件：源码树 `out/sensors-native-20261118/`。
