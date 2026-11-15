# Zendroid 16 硬件矩阵（草案）

> 状态以 2026-10-25 只读审计为准；「待真机确认」项需对应设备到货/授权后验证。

| 能力 | ZBook G9（ADL-H+RTX3060） | Dell 7350（MTL-U） | AMD 7840 TV（Radeon 780M） | 状态 |
|---|---|---|---|---|
| 图形 | Iris Xe（i915/iris） | Xe-LPG（i915/iris） | Radeon 780M（amdgpu/radeonsi+radv） | Intel 已具备；AMD 需启用 |
| 独立 GPU | RTX 3060（隔离评估） | 无 | 无 | 基本不支持，隔离 |
| 显示 | 3840×2400 IPS | 平板内屏 | GPD/P14s 内屏 | 分辨率/DPI 待验证 |
| UI 形态 | 先平板后 TV | Tablet | TV | Tablet 已具备；TV 需分叉 |
| 音频 | HDA Realtek（修依赖） | SOF（缺 sof-mtl.ri） | 待确认（HDMI/模拟） | 均需真机回归 |
| 触屏/笔 | 无（键鼠） | 待确认控制器 | GPD 触屏/手柄 | Dell 待真机 |
| 传感器 | 无 | ISH（未启用） | 待确认 | 待真机 |
| Wi-Fi/BT | iwlwifi AX211 + btusb | iwlwifi + btusb | 待确认（Intel/Realtek/MTK） | AMD 待确认 |
| USB-C | Thunderbolt（未启用） | 全功能 | 各机不同 | USB4/Thunderbolt 需评估 |
| 休眠 | suspend 当前 never | 需 s2idle | 待验证 | 均待验证 |

## 平台启用清单（源码已具备，缺「启用」）

- **Intel 核显**：defconfig `CONFIG_DRM_I915=y` 已启用；Mesa iris(GL)+anv(Vulkan) 已启用；minigbm i915/xe 已启用。
- **AMD 核显**：需启用 `CONFIG_DRM_AMDGPU`、打包 `vendor/linux/firmware/amdgpu/gc_11_0_3_*`、Mesa 加 radeonsi/radv、minigbm 加 `-DDRV_AMDGPU`。
- **NVIDIA 独显**：`CONFIG_DRM_NOUVEAU` 未设、GA106 GSP 固件缺失、Mesa/gralloc/HWC 均无 nouveau 支持 → 基本不可用。
- **Dell 传感器**：需启用 `CONFIG_INTEL_ISH_HID`。
- **Dell 音频**：需补 `sof-mtl.ri`（当前仅 adl/cml/cnl）。
