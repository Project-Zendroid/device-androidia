# Zendroid 16 分组提交执行记录

日期：2026-11-15（Asia/Taipei）。用户已批准原整理方案，并将 G05 标题指定为
`Dell Latitude 7350 Detachable Device bring-up & touchscreen implement`。
正式提交的作者与提交者均为 `Cyanogen <yangm9820@gmail.com>`；所有 commit 标题和正文使用英文。未修改全局 Git 身份配置。

## 已完成的整理

- 按原方案完成 G01–G08 的功能分组；保留已有 554 条历史，不重写、不重复打包。
- 将两份 SOF 固件、许可证及 provenance 纳入 device-specific mixin；从已存的、SHA256 相符的发布包补齐 upstream manifest 和 README。生成产品从 TARGET_DEVICE_DIR/firmware 打包。原项目外 staging 目录保留。
- 修正 Thermal.cpp 唯一的 `}s` 误输入，使该仓库恢复到原 HEAD；没有创建虚假的温控功能提交。
- 在备份后先隔离预览，再同步 caas、HP、Dell 三个产品；核对内容差异与分块排序变化。caas/HP 的模块普通文件布局和 Trusty 片段已同步。
- 归档原有工程文档、音频分析图及已批准的清单；诊断历史保留原语言。旧规划记录和绝对日志路径的时效性说明见文档目录 README。
- 安装镜像工具归入 utils_vertical/tools，并调整源码根目录发现逻辑。根目录原脚本保留，未执行镜像制作或写盘操作。

## 功能及产品提交

| 分组 | 仓库 | Commit | 英文标题 |
|---|---|---|---|
| G01 | `vendor/intel/utils_vertical` | `2c3d2fef3b76e2cdc137104d358b8c9085ebd50f` | build: preserve local changes and identify applied BSP patches reliably |
| G02 | `device/intel/mixins` | `b31e5465c6456aad25f74b5331688ffdf5569969` | kernel: enable AT keyboard and Vivaldi mapping for x86 devices |
| G02 | `device/intel/mixins` | `fb71c6f80a2fb6581542539e2e532cb614054f6b` | config: disable Trusty for native hardware products |
| G04/G05 | `device/intel/mixins` | `a04f5701dbb19e271865e6b5e9dd3a67fb2d4905` | device: register hp_89c3 and pvhk4 mixin targets |
| G04 | `device/intel/mixins` | `4d433197202da409cdb2e2023ed23aeea18575b6` | device: add the hp_89c3 ZBook Studio G9 product |
| G05 | `device/intel/mixins` | `3a39ffc85f11431c95dca155c349251464502943` | Dell Latitude 7350 Detachable Device bring-up & touchscreen implement |
| G06 | `device/intel/mixins` | `89052f88a046278a2ecac5893723f542bca20538` | kernel: package regular module files for Android modprobe |
| G06 | `device/intel/mixins` | `553de920c05c744bf1547b718dd66a10d4533e4a` | audio: add pvhk4 SOF firmware and SoundWire startup |
| G07 | `hardware/interfaces` | `9cfae73a817eddcd0ed3debbc6721a5c557705f6` | audio: support pvhk4 SoundWire routing and reopen active PCMs |
| G08 | `kernel/linux-intel-lts2024` | `669686aa5667ec7838580e45cd55ab67d26b6ab8` | ASoC: rt712-sdca: keep jack detection active on Latitude 7350 |
| G11 | `vendor/intel/utils_vertical` | `c6424bf8bd1c2c3207a85193e7425f4af24b53f7` | tools: add the caas UEFI installer image builder |
| G04/G05 | `device/intel/project-celadon` | `442e09bb8b9d16d33d947ac5bed01557d970a223` | device: allow the HP and Dell product directories |
| G03 | `device/intel/project-celadon` | `e836e3861f264a8097ba0cab2a45736130d32d0f` | device: refresh caas configuration for the LTS2024 BSP |
| G04 | `device/intel/project-celadon` | `6299aa8d2ea1fcad9e9e0e857b69367b56a4c9bb` | device: generate hp_89c3 product configuration |
| G05 | `device/intel/project-celadon` | `03001d82343851a7610d8dc86c2d6f100ea4e4b3` | Dell Latitude 7350 Detachable Device bring-up & touchscreen implement |

此表列出文档归档前的 15 条功能、工具和产品提交。本文及其他工程资料另作为文档提交保存；随后在 manifest 管理仓库保存完整提交索引和固定 revision 的 manifest。完整索引会包含文档提交 hash，其自身可由所在 Git 提交定位，避免自引用 hash。

## 本轮验证

| 检查 | 结果与边界 |
|---|---|
| autopatch 隔离回归 | 15 项全部通过，含重复 lunch 和本地修改保护；未在真实源码树重新应用 BSP 补丁 |
| Shell/Python 语法 | autopatch、vendorsetup、SOF loader、迁移后的 installer 通过 bash -n；两个 Python 文件解析通过 |
| 三产品生成 | 实际结果逐字节匹配隔离预览；固定 PYTHONHASHSEED=0 的三次 dry-run 均返回 0。未修改生成器本身的分块排序行为 |
| init/recovery | 三产品各两份脚本，共六项 host_init_verifier 通过。使用已有 pvhk4 passwd/property_contexts 构建输出，不能等同于 HP 或 caas 的完整策略重编译 |
| 固件材料 | 五个来源文件在 mixin 与生成产品中的 SHA256 均与 provenance 相符；发布包 SHA256 也相符 |
| 身份和语言 | 功能提交作者/提交者一致，标题与正文均为英文 |
| 暂缓内容隔离 | 公共模板与三个产品的 PAHOLE 行均未进入提交；当前工作文件与提交内容的差别仅保留这一项 |
| whitespace 检查 | 功能代码的有效修复提交检查通过；复制的 BSP 模板、产品文件、上游材料与内嵌补丁仍有继承的空白格式告警，相关 diff --check 返回 2。没有将这些告警表述为全部通过，也没有大范围改写旧模板/补丁格式 |

## 按 G09 保留的未提交内容

- device/intel/build/core/definitions.mk：关闭 UEFI 栈保护的调试修改。
- hardware/intel/kernelflinger/libkernelflinger/lib.c：stack-protector panic 的文案修改。
- device/intel/mixins/groups/kernel/AndroidBoard.mk：PAHOLE=/dev/null。
- device/intel/project-celadon/{caas,hp_89c3,pvhk4}/AndroidBoard.mk：同一 PAHOLE 规避的生成结果。

以上共六个工作文件按批准方案保留，未自动回退；不能把工作区仍有这六处改动误认为提交遗漏。源码和 HAL 修改提交后没有再次刷机，G08 的空闲耳机检测、功耗、休眠恢复，以及最终镜像的持久部署仍需按历史记录中的边界验证。

## 备份与执行说明

提交前备份位于源码树 out/zendroid16-commit-20261115/before.tar.gz；同目录保存原 HEAD/状态、分仓库二进制 diff、生成预览及验证日志。生成前确认所有 636 项审核文件与清单 hash 一致；随后只有方案要求的误输入、固件引用及生成同步等内容被调整。

project-celadon 原有的空 index.lock 最后修改于 2026-10-25。确认没有 Git 进程或文件占用后，将它保存在备份目录的 stale-project-celadon-index.lock，继续提交；没有覆盖已有暂存内容。

使用分支 zendroid16/organize-20261115 保存本轮提交。没有推送远端，没有新建远端仓库，没有重写原历史，没有完整编译、刷机或新一轮真机验收。
