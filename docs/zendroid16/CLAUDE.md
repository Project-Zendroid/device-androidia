# Zendroid 16

面向多种 x86_64 设备的可长期维护 Android 发行版。基线：Android 16.0.0_r2（API 36）、Linux 6.12.92（`linux-intel-lts2024`）、edge-aosp-bsp（Celadon 社区延续，裸机 UEFI）。源码根：`/media/cyanogen/Sources/zendroid16`。

## 目标设备与形态

| 设备 | 平台 | 目标形态 | 状态 |
|---|---|---|---|
| HP ZBook Studio G9 | Intel Alder Lake-H + RTX 3060 | 先平板/通用 UI 跑稳基础功能，稳定后切 Android TV UI | 已有 caas 镜像 + 现场审计（G9-01~07） |
| Dell Latitude 7350 Detachable | Intel Meteor Lake-U | Tablet UI（触屏平板） | 快递中，到货前只做无真机准备 |
| Generic AMD 7840 TV | AMD Phoenix/RDNA3（Radeon 780M） | 通用 Android TV 镜像 | 新增，基线参考 GPD Win Max 2 + ThinkPad P14s Gen 5 AMD |
| （评估）RTX 3060 | NVIDIA Ampere | 单独隔离评估 | 基本不可直接当图形 HAL |

**主力电脑**：ThinkPad P14s Gen 5 AMD（AMD 7840 马甲系列）——唯一需要保护数据的设备。ZBook、Dell、GPD 均为测试机，可随意刷写。

## 架构原则

- **独立 bring-up**：各设备不以 `caas` 为基线，单独新建 device 目录；`caas` 仅作 Intel BSP 参考模板与公共代码来源（kernel/HAL/sepolicy/mixins 机制共享）。
- **Evidence First**：改动前先读实际文件、git status、编译配置与日志，不臆测路径/功能/命令结果。
- **Minimal Patches**：最小、可回滚、可验证的改动，不为单点问题大改 Framework/Kernel/HAL。
- **Device Isolation**：各设备配置隔离；共享逻辑放公共层，设备专属行为不写死进全局。
- **NVIDIA 隔离**：不得假设 Linux NVIDIA 驱动可直接当 Android 图形 HAL；优先 Intel 核显，NVIDIA 单独评估。
- **Build Integrity**：改代码同步检查 Android.bp/mk、产品 makefile、依赖、安装路径、VINTF、权限、SELinux、镜像是否实际包含改动。

## 命名约定（暂定，待最终确认）

新设备目录暂按 `device/zendroid/<codename>` 组织：`zbook-g9`、`dell-7350`、`amd7840-tv`。最终命名由项目 owner 确定后统一调整。

## 构建参考

- 参考产品：`caas`（`device/intel/project-celadon/caas/`，lunch `caas-userdebug`）。
- 产品配置机制：`caas/mixins.spec` → `device/intel/mixins/groups/*` → 合并进 `device.mk`/`BoardConfig.mk`（`device/intel/mixins/mixin-update`）。
- Intel 内核 defconfig：`caas/config-lts/linux-intel-lts2024/x86_64_defconfig`。
- 已有产物：`out/target/product/caas/`（已刷入 ZBook）。

## 复用边界（Zendroid 11）

Zendroid 11 树在 `/media/cyanogen/Sources/zendroid11/`。禁止直接把 11 的补丁复制到 16：HIDL→AIDL、cgroup v1→v2、codec/声卡拓扑不同。可复用「思路与验证方法」，不可照搬「代码/阈值/路径」。

## 安全红线

- 未经授权不得 `git reset --hard` / `repo sync --force-sync` / 大范围删除 / 清空编译产物 / 修改分区 / 刷写固件。
- 涉及 root、ADB remount、fastboot、UEFI、分区、内核替换的操作必须先说明风险并获批准。
- 只对 ThinkPad P14s Gen 5 AMD 保持数据保护；其余测试机可刷写但仍需确认目标磁盘/分区。

## 关键状态（2026-10-25）

- caas 工作树有大量未提交改动（ZBook 现场调试遗留），计划迁移进新 ZBook device 目录（暂不执行）。
- 树内已具备 AMD 平台素材（amdgpu 源码、RDNA3 固件、Mesa radeonsi/radv、minigbm amdgpu.c），仅需启用+接线+验证。
- 现场审计：`ZBOOK_STUDIO_G9_V1_SERIOUS_BUGS_20261018.md`（G9-01~07）。
