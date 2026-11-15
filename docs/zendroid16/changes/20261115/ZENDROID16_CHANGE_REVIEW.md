# Zendroid 16 改动分类与提交方案（已批准的审核快照）

盘点日期：2026-11-15（Asia/Taipei）  
源码根目录：`/media/cyanogen/Sources/zendroid16`  
阶段：**用户已批准并执行。下文保留审核时的方案与统计；实际结果见 [提交执行记录](COMMIT_REPORT.md)。**

## 1. 盘点结论

本次检查了 manifest 登记的 **1,041 个项目**，并补查 manifest 管理仓库、项目之外的文件和 8 个改动仓库的忽略文件。

| 范围 | 结果 | 本次提交如何处理 |
|---|---|---|
| 未提交改动 | 8 个仓库，636 项：47 项修改、10 项删除、579 个未跟踪文件 | 按下文功能分组处理 |
| 相对 manifest 基线的已有提交 | 93 个仓库，共 554 条提交 | 保留现有历史，不重复打成一批新提交 |
| 项目之外的普通文件 | 20 个，含文档、脚本、固件和 manifest 复制文件 | 必须区分归档与自动生成文件 |
| manifest 管理仓库 | 当前使用的 `BM_BSP_2026_Q3_V2_A16.xml` 未跟踪 | 另行纳入版本管理 |
| 暂存区与操作状态 | 8 个改动仓库均无已暂存内容，无 merge/am/rebase/cherry-pick 进行中，均为 detached HEAD | 确认后先建立分支，再分组提交 |

**建议按 12 个主题组整理。优先保留构建工具、设备隔离和音频适配；UEFI 调试改动、温控误输入、配置生成不一致等单独处理。** 一个主题涉及多个 Git 仓库时，需要在各仓库分别提交，并记录依赖关系。

本轮没有修改功能代码、移动固件、重新生成产品、运行 lunch/autopatch、编译、刷机、暂存、提交或推送。只新增了本目录中的整理文档和清单。下文的“建议修正”“建议暂缓”都是供确认的方案，尚未执行。

## 2. 仓库状态快照

以下统计以各仓库当前 HEAD 为基准。新增文件单独计数，不能用 `git diff --stat` 代替完整盘点。

| 仓库 | 修改 | 删除 | 未跟踪文件 | 当前 HEAD |
|---|---:|---:|---:|---|
| `device/intel/build` | 1 | 0 | 0 | `8ecbe331e9ea` |
| `device/intel/mixins` | 5 | 0 | 154 | `a6c0eed574bf` |
| `device/intel/project-celadon` | 30 | 10 | 423 | `6ad021386fe2` |
| `hardware/intel/kernelflinger` | 1 | 0 | 0 | `46960f1b08f8` |
| `hardware/interfaces` | 6 | 0 | 0 | `76f6778ec179` |
| `kernel/linux-intel-lts2024` | 1 | 0 | 0 | `75d0b3257993` |
| `vendor/intel/hardware/interfaces` | 1 | 0 | 0 | `ede8e231cf1e` |
| `vendor/intel/utils_vertical` | 2 | 0 | 2 | `474e2fb8e1b5` |
| **合计** | **47** | **10** | **579** | |

未跟踪文件的主要来源：HP 产品 189 个文件、Dell 产品 193 个文件、`caas` 新生成文件 41 个、Dell audio mixin 71 个、HP/Dell device-specific mixin 合计 83 个，以及 autopatch 辅助程序和测试 2 个。

## 3. 分类与建议提交主题

### G01：构建补丁工具与重复 lunch 保护

- 仓库：`vendor/intel/utils_vertical`。
- 文件：`autopatch.sh`、`vendorsetup.sh`、`patch_identity.py`、`tests/test_autopatch.py`。
- 内容：用提交祖先关系、patch-id、Change-Id、差异内容和回执识别已应用补丁；保护已有修改及 am/rebase 状态；失败时阻止后续生成；保留错误日志；将 `hp_89c3` / `pvhk4` 映射到 `caas` BSP 补丁目录。
- 建议标题：`build: preserve local changes and identify applied BSP patches reliably`。
- 建议：保留，独立提交。确认后运行现有隔离仓库回归测试；实际源码树重复 lunch 必须在保全现有修改、明确生成范围后执行。本轮没有重跑，不能把以前的测试结果当作当前结果。

### G02：LTS2024 与公共内核配置

- 仓库：`device/intel/mixins`，对应产品结果在 `device/intel/project-celadon`。
- 源文件：`groups/kernel/gmin64/config-lts/linux-intel-lts2024/x86_64_defconfig` 与 `caas_diffconfig`。
- 内容：启用 `CONFIG_INPUT_VIVALDIFMAP=y`、`CONFIG_KEYBOARD_ATKBD=y`；公共 `caas_diffconfig` 将 `CONFIG_TRUSTY=y` 改为关闭。
- 键盘部分建议标题：`kernel: enable AT keyboard and Vivaldi mapping for x86 devices`。
- Trusty 部分建议单独标题：`config: disable Trusty for native hardware products`，与产品 spec 的 TEE 开关一起核对范围。
- 建议：键盘改动保留；公共 Trusty 关闭会影响其他使用该模板的产品，建议确认是否改为产品专属片段。Dell 已有 `pvhk4_diffconfig` 关闭相关 Trusty 选项。本轮不擅自改变原先选择。

### G03：caas 产品配置与生成结果更新

- 仓库：`device/intel/project-celadon`，范围 `caas/`：29 项修改、10 项删除、41 个新增文件，另有根 `.gitignore` 的设备放行改动。
- `mixins.spec` 的明确变化：LTS2023 路径切至 LTS2024；`mixinsctl=false`；关闭 Trusty/TEE、旧触屏方案、debug USB config、USB OTG switch、NPU；密度由 medium 改为 xhigh。
- 其他结果涉及：Android 16 VINTF/AIDL、内核版本与模块构建、DLKM/分区及 flashfiles、媒体配置、图形、Wi-Fi、init、AVF、软键盘默认显示、Wi-Fi Display 开关等。
- 删除的主要是旧 LTS2021/LTS2022 配置及旧 HDMI policy；新增含多个 LTS2023/LTS2024 配置。仅已跟踪文件的 diff 就有 23,928 行删除，其中大量是旧 defconfig，不能解读成删掉同等规模的功能代码。
- 建议标题：`device: refresh caas configuration for the LTS2024 BSP`。
- 建议：在源配置核对后保存为单独的产品生成快照。不能把全部变化都标成手工修复，也不能直接当作无用生成物丢弃。当前仍有源模板与生成结果不同步的问题，见第 4 节。

### G04：HP ZBook Studio G9 独立产品

- 仓库：`device/intel/mixins` 与 `device/intel/project-celadon`。
- 源模板：`groups/device-specific/hp_89c3/`，41 个文件；产品目录：`hp_89c3/`，189 个文件。
- 注册：`valid_targets.spec` 与两处 `.gitignore` 放行；产品自带 `AndroidProducts.mk`、`hp_89c3.mk`、`mixins.spec`。
- 品牌与型号改为 HP / `HP ZBook Studio 16 inch G9 Mobile Workstation PC`；仍使用通用 `project-celadon` 音频方案。
- 建议标题：`device: add the hp_89c3 ZBook Studio G9 product`；生成快照可另提交为 `device: generate hp_89c3 product configuration`。
- 建议：作为设备基座保留，不宣称 HP 所有硬件已适配。当前 source 模板与 caas 高度相似，spec 仍含 `suspend: never`、关闭静态传感器等 bring-up 设置。

### G05：Dell Latitude 7350 Detachable Device bring-up & touchscreen implement

- 仓库：`device/intel/mixins` 与 `device/intel/project-celadon`。
- 源模板：`groups/device-specific/pvhk4/`，42 个文件；产品目录：`pvhk4/`，193 个文件。
- 内容：Dell 品牌与型号；独立 product/spec；`pvhk4_diffconfig`；Meteor Lake pinctrl、SOF IPC4、SoundWire 及 machine driver 配置；片段变化触发 `.config` 增量重建。
- 建议标题：`Dell Latitude 7350 Detachable Device bring-up & touchscreen implement`；最终生成快照可另提交为 `device: generate pvhk4 product configuration`。
- 建议：保留，与 G06 的音频源配置和固件配套。新的产品目录已包含音频生成结果，不能把整个目录作为一项“与音频无关”的改动来描述。

### G06：Dell SOF/SoundWire 启动、固件与模块打包

- 仓库：主要为 `device/intel/mixins`，生成结果在 `device/intel/project-celadon/pvhk4`。
- `groups/audio/pvhk4/` 的 71 个文件：policy、mixer、模块加载脚本、init 服务、SELinux 文件标签、0755 文件权限、README 等。
- device-specific 配置加入 SOF 固件打包规则，当前读取 `vendor/intel/fw/pvhk4/firmware`。
- 公共 `groups/kernel/AndroidBoard.mk` 把版本化模块目录中的 `.ko`、`modules.*` 从符号链接改成普通文件，并增加生成配置依赖；这是 Android libmodprobe 的 `O_NOFOLLOW` 打开方式所需的配套改动。
- 建议拆为 `kernel: package regular module files for Android modprobe` 与 `audio: add pvhk4 SOF firmware and SoundWire startup`；固件在确定归属后再单独提交或并入同组。
- **固件归属缺口：**`vendor/intel/fw/pvhk4/` 不属于任何登记项目；其 4 个文件不会被当前 8 个仓库的提交收进去。两份固件加许可证的当前 SHA256 与 `PROVENANCE.json` 一致，但清单列出的 `upstream-manifest.txt`、`README.Intel` 当前缺失，provenance 状态文字仍是早期的离线候选描述。
- 建议方案：确认后将固件及来源材料纳入已有的 device-specific mixin 仓库，通过 `files.spec` 生成到产品目录，打包规则改为从 `$(TARGET_DEVICE_DIR)/firmware` 读取；补齐或准确更正来源清单。这样沿用现有生成机制，不依赖一个没有 Git 归属的目录。此迁移尚未执行。

### G07：AIDL Audio HAL 的 SoundWire 路由与硬件 I/O

- 仓库：`hardware/interfaces`，共 6 个文件、175 行新增、21 行删除。
- 文件：`audio/aidl/default/ModulePrimary.cpp`、`alsa/StreamAlsa.cpp`、`include/core-impl/StreamAlsa.h`、`include/core-impl/StreamPrimary.h`、`primary/PrimaryMixer.h`、`primary/StreamPrimary.cpp`。
- 内容：声卡路径解析与空 mixer 保护；先解析显式 ALSA 地址；`pvhk4` 专属 SoundWire 声卡及 PCM 映射；RT713/RT1318 mixer；阻塞 I/O 绕开 emulator 节拍；活动流设备改变后在 worker 线程重开 PCM。
- 建议标题：`audio: support pvhk4 SoundWire routing and reopen active PCMs`。当前改动相互依赖较多，建议先作为一个音频主题提交，避免拆出无法工作的中间状态。
- 适用范围：Dell 自动发现和阻塞 I/O 有 `ro.product.device=pvhk4` 限定；显式地址优先、路径解析和空值保护属于共享逻辑，不能说这 6 个文件的所有变化都只影响 Dell。
- 验证依据：现有 11-13/11-14 文档记录 HAL 播放、录音、耳机插拔实测；11-14 系统诊断按用户反馈把耳机、麦克风视为已修好。属于历史记录，本轮未连接设备复验。持久部署状态应按实际镜像另行核对。

### G08：Dell 空闲耳机检测的内核 runtime PM 规避

- 仓库：`kernel/linux-intel-lts2024`，文件 `sound/soc/codecs/rt712-sdca-sdw.c`。
- 内容：增加 DMI 判断，在 `Latitude 7350 Detachable` 上成功初始化后调用 `pm_runtime_forbid()`，让 codec 保持活动以保留插孔检测。
- 建议标题：`ASoC: rt712-sdca: keep jack detection active on Latitude 7350`。
- 建议：独立保存为平台 workaround，并注明待验证项：空闲插拔、重启后的生效状态、待机功耗与休眠恢复。历史音频记录当时写的是“内核已编译，待刷机确认”；11-14 虽记录设备运行 dirty 内核，也不能仅凭这个字符串证明已运行本次工作树中的同一改动。

### G09：UEFI 与构建调试规避项（建议暂缓正式提交）

| 文件 | 实际变化 | 建议 |
|---|---|---|
| `device/intel/build/core/definitions.mk` | `-fstack-protector-strong` 改为 `-fno-stack-protector` | 单独保留待确认；这会关闭相应 UEFI 编译目标的栈保护，需要明确问题背景与范围 |
| `hardware/intel/kernelflinger/libkernelflinger/lib.c` | 只改 `__stack_chk_fail()` 的 panic 文案，增加 “booting status may still continue” | 仍然调用 `panic()`，不能描述为修复启动或保证继续启动；建议不纳入功能提交 |
| `device/intel/mixins/groups/kernel/AndroidBoard.mk` | 增加 `PAHOLE=/dev/null`，各产品生成文件也含此值 | 确认原因及适用构建条件；与同文件的有效模块打包修复按 hunk 分开处理 |

建议默认不把这组标成已验收的永久修复，也不自动回退现有工作文件。若要保留调试历史，可在确认后单独存为明确标记的实验提交。

### G10：Thermal HAL 疑似误输入（建议修正后排除）

- 文件：`vendor/intel/hardware/interfaces/thermal/2.0/Thermal.cpp:594`。
- 唯一变化：`}` 变成 `}s`。这是孤立的无效字符，不构成温控适配，会使该源文件编译失败。
- 建议：确认后仅删除多余的 `s`，使该仓库恢复到 HEAD；不为误输入制造一个“温控修复”提交。本轮保留原文件，没有替用户改回。
- 11-14 文档中的温控适配、电池、传感器等诊断结论，不代表这次已经有对应实现。

### G11：工程文档、诊断记录与安装工具

- 根目录文档：`CLAUDE.md`、`HARDWARE-MATRIX.md`、`M2-ROADMAP.md`、`ZBOOK_STUDIO_G9_V1_SERIOUS_BUGS_20261018.md`、三份 `DELL_LATITUDE_7350_*` 文档。
- 音频记录：`docs/audio/latitude7350-headset-jack.md`、`latitude7350-mic-analysis.png`。
- 安装工具：根目录 `make_caas.sh`，用于从 flashfiles 组装 UEFI 安装镜像，含分区、loop 和挂载操作。建议归档到构建工具仓库并单独说明使用条件，不在本次整理中执行。
- 这些文件当前不归属任何 repo 项目，不能只在现有仓库里运行 `git add` 就认为已经保存。
- 建议文档归档到 `device/intel/project-celadon/docs/zendroid16/` 并调整该仓库白名单；工具归入 `vendor/intel/utils_vertical/tools/`。建议标题分别为 `docs: record Zendroid device bring-up and validation`、`tools: add the caas UEFI installer image builder`。这只是计划，本轮没有迁移或改白名单。
- 归档时核对过时信息：例如根 `CLAUDE.md` 仍写 Dell 在快递中，与后来已完成真机诊断的事实不符；文档中的 `out/`、`pub/` 绝对路径也不是新 checkout 可直接访问的证据，需要保留必要摘要或稳定的归档位置。

### G12：Manifest 基线与多仓库提交索引

- 当前 `.repo/manifest.xml` 引用 `BM_BSP_2026_Q3_V2_A16.xml`，后者在 `.repo/manifests` 管理仓库中仍未跟踪；工作树 `manifests/` 是另一个 repo 项目，不能把二者混为同一个仓库。
- 已逐项目解析 manifest revision 和当前 HEAD；93 个项目有新增历史，共 554 条，未发现 manifest 相对当前 HEAD 有独占提交的项目。标题中有大量 BSP/安全补丁，但本次没有逐条完成内容来源审计，不能将 554 条全部认定为本轮手写改动或全部认定为同一来源。
- 建议：保留这些现有提交；确认提交分组后，为改动仓库建立命名分支，最后记录各组提交 hash 和完整 manifest。要实现可复现 checkout，还需确保 manifest 所引用的本地提交可从所配置远端取得；仅写下本地 hash 不等于已经发布。
- 远端推送、重写已有 554 条历史、新建远端仓库均不包含在这次待确认的本地提交方案里。

## 4. 提交前需要处理的具体问题

| 问题 | 当前证据 | 建议处理 |
|---|---|---|
| 模块打包生成结果不一致 | 公共模板和 Dell 产品已用 `cp`；`caas`、HP 产品仍用 `ln -s` | 保全本地内容后统一生成，核对每个产品的实际差异 |
| 共用 `AndroidBoard.mk` 混合两类改动 | 同时有模块常规文件修复和 `PAHOLE=/dev/null` | 按 hunk 分开，不因需要音频修复就顺带收进 PAHOLE 规避 |
| 固件遗漏 Git | 两份固件及许可证、provenance 共 4 文件在项目之外 | 先确定 Git 归属、生成及打包路径，再提交依赖它的配置 |
| provenance 与目录不符 | 清单的两个材料缺失，状态文字过时 | 依据现有材料补齐或更正，不能假称已校验缺失文件 |
| Thermal.cpp 语法错误 | `}s` | 经确认后精准清除，避免把误输入作为适配成果保存 |
| 产品配置含 bring-up 开关 | 三个 spec 均含禁止 suspend、禁用静态传感器等设置 | 文案标明阶段；设备专属内容逐步收敛到对应产品，暂不扩展实现新功能 |
| 生成文件格式问题 | `git diff HEAD --check` 在 project-celadon 报 10 处尾随空白/文件末空行；其他 7 个改动仓库通过 | 优先从源模板处理并确认生成结果，不批量改格式掩盖功能差异 |
| 文档与产品外置依赖 | 根文档、工具及固件不属于已登记项目 | 按 G06/G11/G12 分别归档，排除自动 copyfile 与大体积构建产物 |

## 5. 建议执行顺序与确认范围

1. **先确认本文件。** 当前阶段到此为止，不提交代码。
2. 确认后复查状态与文件 hash，保存必要的差异备份，在要提交的仓库建立分支；不改写现有提交。
3. 按确认结果处理 G09/G10，确定固件和文档归属，修正必要的源配置一致性问题。所有变化保留可核对的 diff，不直接覆盖已有生成目录。
4. 先提交 G01、G02 和 G04/G05 的源配置，再按依赖提交 G06、G07、G08。公共注册文件可以作为设备产品的共同前置提交。
5. 最后按 `caas`、`hp_89c3`、`pvhk4` 分别提交经核对的生成快照。生成快照会包含前面几个主题的结果，提交说明明确列出来源组和依赖，避免同一内容重复提交。
6. 将 G11 文档/工具分开提交；G12 记录实际提交索引及 manifest。输出逐仓库 commit 列表、仍保留的未提交改动及未完成验证项。

建议确认后的验证范围：autopatch 隔离测试、必要的 shell/Python 静态检查、生成配置对比、`git diff --check`。重复 lunch、产品解析及针对性编译按实际改动范围执行；若需要长时间完整编译或硬件操作，再明确安排。**生成命令不是只读操作，不能在保护现有改动之前直接执行。**

建议默认采纳：G01–G08 按上述依赖整理；G09 暂缓；G10 清除误输入；G11 归档有价值的文档与工具；G12 保存基线与提交索引。若希望只保存当前状态、暂时不修正配置，则应把有问题的部分明确标为实验快照，并保留上述缺口说明。

## 6. 完整清单与核查依据

以下清单均为本次读取生成，主文档的数量以生成清单时的快照为准；不含本整理文档和这些新清单自身。

- [636 项未提交文件清单](uncommitted-files.tsv)：仓库、Git XY 状态、路径、建议主题、当前文件大小和 SHA256；同文件涉及多个主题的地方已标注。
- [554 条已有提交清单](existing-commits.tsv)：完整 commit hash、manifest 基线和标题。补丁候选列仅按标题匹配，不能用作内容已验证的证明。
- [1,041 个项目的基线与 HEAD](project-heads.tsv)：manifest revision、解析后的基线、HEAD、分支及两侧独占提交数。
- [项目之外的文件与当前 manifest](outside-project-files.tsv)：20 个项目外普通文件，加 1 个 manifest 管理仓库未跟踪文件，包含归属建议和 SHA256。

项目之外的 `lk_inc.mk` 及 5 个 `Android.bp` 是当前 manifest 的 copyfile 目标，本次不把它们认定为需要重复保存的新功能源码。`out/`、`.repo` 元数据和 `pub/` 发行包/备份不计入功能提交；仅单独检查了当前 manifest 和引用的诊断摘要。没有穷举整个构建产物目录。

参考的本地记录：

- `docs/audio/latitude7350-headset-jack.md`：HAL 与耳机插孔历史验证、内核部署限制。
- `DELL_LATITUDE_7350_SYSTEM_DIAGNOSTIC_20261114.md`：最新剩余问题与用户对音频状态的反馈；尚未实施的电池、传感器、重启和温控工作。
- `pub/diagnostics/dell7350-audio-integration-20261111/RESULT.md`：加载脚本、标签、权限和固件的历史集成检查。
- 各仓库当前 `git status --porcelain=v1 -uall`、`git diff HEAD`、`git diff HEAD --check`、已有提交历史；当前固件 SHA256 与 provenance 对照。

以上历史验证记录不代替对最终提交树的构建或真机验收。本轮完成的是分类、问题标注和可审阅的提交方案。
