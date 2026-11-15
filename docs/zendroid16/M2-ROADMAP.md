# Zendroid 16 Milestone 2 路线图（草案）

> 依据 2026-10-25 修正后的设备矩阵与优先级。阶段/设备目录为暂定命名，待最终确认后更新。当前不开始 bring-up，先按此计划逐阶段推进。

## 阶段 0 — 项目脚手架（当前）

- 落地 CLAUDE.md / M2-ROADMAP.md / HARDWARE-MATRIX.md。
- 梳理 caas 未提交改动清单，逐条标记：迁移进 ZBook device / 废弃 / 保留。
- 依赖：无。风险：低。
- 验收：文档就位；caas 改动清单与迁移决策明确。

## 阶段 1 — ZBook 独立 bring-up（平板/通用 UI 先跑稳基础功能）

- 新建 ZBook device 目录（暂定 `device/zendroid/zbook-g9`），迁移 caas 现场改动（音频/thermal/init.rc 等）。
- 修复 G9 P1：G9-03 音频 codec 依赖、G9-01 AIDL Health 对齐 BAT0、G9-04 急救设置崩溃、G9-02 thermal-daemon 缺失、G9-05 cpuset v2。
- 验证基础显示 + Iris Xe 硬件渲染（GLES/Vulkan）。
- 依赖：阶段 0。风险：中（迁移 + 回归）。真机：ZBook（测试机，可刷）。
- 验收：`dumpsys battery` 与 BAT0 对齐；扬声器实测有声；急救页不崩；`init.svc.thermal-daemon` 运行；切前台无 cpuset 报错；SurfaceFlinger 用 Iris Xe 渲染。

## 阶段 2 — ZBook 切 Android TV UI

- 在 ZBook device 上启用 device-type:tv（新增 mixin 或产品配置）+ ATV 栈（TvSettings/TvSystemUI/TvFrameworkOverlay）+ 正式 Leanback launcher。
- 键鼠 + DPAD 导航。
- 依赖：阶段 1（基础功能稳定后）。风险：中（TV 裁剪面大、需自备 launcher）。
- 验收：TV 桌面可启动、DPAD 导航正常、TvSettings 可用。

## 阶段 3 — Dell 平板准备（无真机）

- 新建 Dell device 目录（暂定 `device/zendroid/dell-7350`），device-type:tablet + touch/suspend/navigationbar 策略。
- 内核改动：启用 `INTEL_ISH_HID`（传感器）、补 MTL SOF 固件（`sof-mtl.ri`）、MTL codec2 平台参数。
- 依赖：阶段 0（可与阶段 1/2 并行）。风险：中（配置+内核）；真机验证延后到快递到货。
- 验收：静态配置正确、镜像可构建（不刷）；到货后验证触屏/手写笔/旋转/休眠/音频。

## 阶段 4 — Generic AMD 7840 TV 镜像

- 新建 AMD device 目录（暂定 `device/zendroid/amd7840-tv`）。
- 启用 AMD 平台：defconfig `CONFIG_DRM_AMDGPU`、firmware.mk 打包 `amdgpu/gc_11_0_3` 等、Mesa 加 radeonsi(GL)+radv(Vulkan)、minigbm 加 `-DDRV_AMDGPU`。
- TV UI。基线参考：GPD Win Max 2 + ThinkPad P14s Gen 5 AMD（Radeon 780M）。
- 依赖：阶段 0/2（复用 TV 产品配置）。风险：高（AMD 显示/编解码/电源需真机迭代；P14s Gen 5 是主力机，刷写需谨慎）。
- 验收：Radeon 780M 硬件渲染 + TV UI 可启动；先在 GPD Win Max 2 上验证，再评估 P14s Gen 5 AMD。

## 阶段 5 — NVIDIA RTX 3060 隔离评估（ZBook 独显）

- 仅开 `CONFIG_DRM_NOUVEAU` + 补 GA106 GSP 固件，验证 `/dev/dri/card1` 枚举；不接 HWC/gralloc。
- 依赖：阶段 1。风险：高（原则是不影响核显）。
- 验收：iGPU 无回归、nouveau 能枚举 RTX 3060；再决定是否继续 Mesa/gralloc/HWC。

## 阶段 6 — 打磨

- 功耗/温控调优、休眠唤醒、各设备音频路由、外接显示。
- 依赖：各设备基本跑稳后。风险：中。
