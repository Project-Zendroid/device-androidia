# 电池遗留问题修复实施记录（方案 P1–P4 + UCSI 超时重试）

- 日期：2026-11-18（Asia/Taipei）
- 依据：[ZENDROID16_BATTERY_HAL_REPAIR_PLAN_20261117.md](../../../../../ZENDROID16_BATTERY_HAL_REPAIR_PLAN_20261117.md)
- 目标机：Dell Latitude 7350 Detachable（`pvhk4`）
- 状态：**已改代码并完成构建，未刷机、未提交**。真机验证后再决定是否提交。

本次只做最小必要改动，未改函数名、未加新文件（除本文档），未改 sepolicy。

## 1. 改动清单

| 问题 | 文件 | 改了什么 |
|---|---|---|
| 一：拔电后仍显示充电 | `vendor/intel/hardware/interfaces/health/aidl/utils/libhealthloop/HealthLoop.{h,cpp}` | `epoll_wait` 改为按“绝对截止时间”等待；power_supply 事件后 1.5 s 补读一次；截止时间到期后必须重新计算，避免忙等 |
| 一 | `.../health/aidl/libhealthd/healthd_board_default.cpp` | 周期改为 fast=10 s、slow=300 s（原 8/32，且循环里 60/600 的覆盖已在上一轮改动中删除） |
| 一 | `.../health/aidl/HalHealthLoop.cpp` | 一次调度只读一次、只通知一次；充电在线状态翻转时再安排 1.5 s 确认读 |
| 一 | `.../health/aidl/Health.cpp` | `logValues()` 移到 `OnHealthInfoChanged()`，保证每次通知只打一条日志 |
| 二：容量 65000 mAh | `device/intel/mixins/groups/device-specific/pvhk4/overlay/.../power_profile.xml` | 65000 → 3984（`charge_full_design`），并改注释 |
| 二 | `frameworks/base/services/core/java/com/android/server/power/stats/BatteryStatsImpl.java` | HAL 有 `chargeFullUah > 0` 时，用它更新 `mEstimatedBatteryCapacityMah`；否则仍用 PowerProfile |
| 三：剩余电量 0 | `system/core/healthd/BatteryMonitor.cpp` | 没有 `charge_counter` 时回退到 `charge_now`（同为 µAh）；只从选中的第一块电池目录取全部字段，第二块打警告 |
| 四：温度/健康度 | `system/core/healthd/BatteryMonitor.cpp`（+ `.h`） | 无 `state_of_health`/`health_index` 时用 `charge_full / charge_full_design` 计算保持率；`updateValues()` 与 `getBatteryHealthData()` 共用同一函数；健康状态按“>40% GOOD，否则 DEAD，算不出 UNKNOWN” |
| 四 | `.../libhealthd/healthd_board_default.cpp` | 有电池但温度为 0（无 `temp` 节点）时上报 25.0 °C 作为默认值 |
| 七：UCSI 在线残留 | `kernel/linux-intel-lts2024/drivers/usb/typec/ucsi/ucsi.c` | `GET_CONNECTOR_STATUS` 返回 `-ETIMEDOUT` 时重新排队查询，而不是一直使用旧缓存 |

问题五（放电电流符号）未改。

## 2. 有意不做的部分

- `hp_89c3`、`caas` 的 `power_profile.xml` 未改：`hp_89c3` 需要实测自己的 `charge_full_design`，`caas` 没有真实电池；且第二层改动会在运行期用 HAL 真实满充容量覆盖这个静态值。
- 没有把“放电就清 charger 标志”写进 HAL。
- 没有用 CPU/SEN 温度替代电池温度。
- 没有做 sepolicy、死文件、未使用 include 的清理（方案里的 P6）。

## 3. 构建产物

```text
out/target/product/pvhk4/pvhk4-flashfiles-userdebug-cyanogen.zip
out/target/product/pvhk4/pvhk4-flashfile-userdebug-cyanogen.iso.zip
```

| 文件 | SHA-256 |
|---|---|
| `pvhk4-flashfiles-userdebug-cyanogen.zip` | `d5b6d1dccffc4ef77d61ab6ca7c93dccf0e6274e47097d0386c56d5dc00088ff` |
| `boot.img` | `55918fc3237e402d7e2bddbd12efadac0769379dfb8dcd308a2bbc62ea917592` |
| `vendor.img` | `835da13791aff265f5743febe33e963d573a32febf5199e75a5e85bf1a1e89f2` |
| `system.img` | `f72f557d3054792291ba443261b0f7640d00a1461ab7f301c8114122f75dbdd3` |

产物内已核对：

- `vendor.img` 里的 `android.hardware.health-service.intel` 与 `out/.../vendor/bin/hw/` 一致，
  SHA-256 = `93ace23019da73330df4529e3ad564c23dc668f7f7c2e27216aab76d14feea66`，且不再含 `connect to cid`。
- `system.img` 的 `framework-res.apk` 中 `battery.capacity` = `3984`。
- `boot.img` 解包出的 kernel 与 `out/.../kernel` 一致；反汇编 `ucsi_handle_connector_change` 可见
  `-ETIMEDOUT` 分支调用 `queue_work_on(..., con->work)`。

## 4. 真机验证

```bash
adb shell dumpsys battery
adb shell dumpsys android.hardware.health.IHealth/default
adb shell dumpsys batterystats | grep -i "Estimated battery capacity"
adb shell cmd battery get counter
adb shell cat /sys/class/power_supply/BAT0/charge_now
adb shell cat /sys/class/power_supply/BAT0/charge_full
adb shell cat /sys/class/power_supply/BAT0/charge_full_design
```

| 项目 | 期望 |
|---|---|
| 插拔三轮 | 每轮 ≤5 s 内 `status`、`AC powered`、`USB powered` 与 `BAT0` 一致 |
| `Charge counter` / `cmd battery get counter` | ≈ 3702000 µAh，等于 `charge_now`，不再为 0 |
| `Estimated battery capacity` | ≈ 3739（当前满充容量），不再是 65000 |
| `HealthInfo` | `batteryFullChargeUah`/`Design` 仍分别 3739000/3984000 |
| `health` | `GOOD`（保持率 93% > 40%） |
| `temperature` | 25.0 °C（无 `temp` 节点时的默认值） |
| 无关 uevent 风暴下 | `strace -p <health_pid> -e epoll_pwait` 不再出现连续的 `60000` 且从不超时 |
| UCSI | 受控拔插后 `AC`、`BAT0`、`ucsi-source-psy-*` 在几秒内一致；若 `dmesg` 出现 `GET_CONNECTOR_STATUS failed (-110)`，随后应看到重试成功而不是长期 `online=1` |

## 5. 已知边界

- UCSI 修复只覆盖“收到事件但查询超时”的情况。如果 EC/固件在拔电后根本没有发出
  connector change，驱动无从得知，仍需固件侧处理；到时需按方案第 7 节的受控插拔证据再判断。
- 温度默认值 25.0 °C 是产品决定，不是测量值；如果以后内核补了 `BAT0/temp`，会自动使用真实值。
- `health` 的 GOOD/DEAD 由容量保持率推导，不代表过温等安全状态；`OVERHEAT` 未使用。
