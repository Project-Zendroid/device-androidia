# pvhk4 内核模块打包修复（2026-11-17）

本次只修复内核模块复制与镜像打包，没有修改电池实现，也没有刷机或重启设备。

## 为什么上一版有声音，这一版没有

不是每次编译都会重新选择正确的模块。旧规则在 Make/Kati 解析阶段就用 `:=` 读取 kernel.release；当同一轮构建把内核从旧版本更新为新版本时，复制命令仍保存着旧目录名。旧模块目录又一直存在，因此复制成功、构建没有报错，最终却出现新内核与旧模块搭配。

现场运行内核是 `6.12.92-g669686aa5667`，设备里的 SOF 模块却是 `6.12.92-g75d0b3257993-dirty`。SOF 加载脚本查找当前版本目录失败，以 `missing_modules_dep` 退出，内核没有注册声卡。之前版本内核与模块相符时，可以正常出声；跨版本增量构建暴露了复制规则的问题。

另一个独立缺口是：手工复制进 staging 的模块没有登记到 Android 16 的分区文件清单。检查修复前的本地 vendor_dlkm.img，解出后只有 4 个配置文件，没有 lib/modules。它和 staging 中选错版本的问题都必须修复。该检查不等于证明设备当前使用的旧模块来自这个不含模块的镜像；具体刷写来源未重建。

## 修改内容

- `device/intel/common/kernel/copy_modules.py`：执行复制时才读取最新 kernel.release，限定使用该版本的模块安装目录。先检查所有模块 vermagic 中的 release、modules.dep 引用及扁平文件名冲突，再替换 staging；检查失败会终止构建，不会回退到历史模块目录。
- 保留扁平目录和版本目录两套普通文件，兼容现有 insmod 和 Android libmodprobe 的 O_NOFOLLOW 要求；重建 staging 时清除旧版本残留。
- `device/intel/mixins/groups/kernel/AndroidBoard.mk` 与 pvhk4 生成文件同步：复制动作依赖校验脚本；同时输出运行时模块文件清单，vendor_dlkm 镜像等待模块复制完成。恢复环境的模块复制也只搜索当前版本。
- `build/make/core/Makefile`：为分区清单生成函数增加可选的运行时清单输入，通过 `BOARD_VENDOR_DLKM_EXTRA_FILE_LISTS` 将生成的模块逐项登记到 vendor_dlkm 文件过滤清单；安装清单和 staging stamp 同步依赖它。未设置此变量的产品沿用原行为。
- 保留本轮开始前已有的 PAHOLE、设备配置、电池等本地修改；没有整体重新生成并覆盖产品文件。

## 验证

1. 7 项回归测试通过：当前版本选择、旧文件清除、普通文件布局、错误 vermagic、缺少当前版本、不完整依赖索引、扁平文件名冲突，以及构建解析后的版本变化和首次构建无版本文件场景（部分合并在同一测试中）。
2. 使用实际 mixin Parser 和 pystache 渲染，确认 pvhk4 的内核片段与源模板输出完全一致。
3. 使用 Android 自身的 `CopyInputDirectory` 过滤逻辑验证，生成的清单保留 193 个模块的扁平和版本目录，共 386 个 `.ko` 文件。
4. `bootimage vendor_dlkmimage vendorimage` 实际构建成功。使用 `unpack_bootimg` 解出 boot.img 内核、`fsck.erofs` 解出 vendor_dlkm.img：内核 release 和全部 386 个 `.ko` 的 release 均为 `6.12.92-g669686aa5667`；镜像中没有旧版本模块目录。
5. 新 vendor_dlkm.img 含 416 个文件，其中 412 项来自模块清单、4 项为原有配置文件；412 项全部与 Android 的镜像过滤清单及解包结果一致。镜像大小由 348160 字节变为 16805888 字节。SOF 模块内容与当前版本安装树一致，boot.img 内的内核内容也与 PRODUCT_OUT/kernel 一致。
6. 第二次增量构建也成功，并对其最终 boot.img/vendor_dlkm.img 重新解包检查：版本仍一致、旧目录未回归、386 个模块文件及 412 项清单均完整。最终哈希和逐项检查结果见 `out/module-packaging-fix-20261117/final-verification.json`。现有规则在复制阶段会删除 firmware_loader 并重新链接内核，本次两轮构建都触发了该流程；本次没有调整这项构建耗时行为。

验证命令：

```bash
PYTHONDONTWRITEBYTECODE=1 python3 device/intel/common/kernel/test_copy_modules.py
export TARGET_PRODUCT=pvhk4 TARGET_BUILD_VARIANT=userdebug TARGET_RELEASE=bp2a
export BASE_LINUX_INTEL_LTS2024_KERNEL=true
build/soong/soong_ui.bash --make-mode -j8 bootimage vendor_dlkmimage vendorimage
```

本次重建的是上述分区镜像；没有重打已有的完整刷机 ZIP，也没有验证其余 AVB/整包产物的新旧一致性。后续刷机应按正常完整打包流程重新生成整包，不要继续使用先前生成的刷机 ZIP。

构建及镜像检查日志位于源码树根目录的 `out/module-packaging-fix-20261117/`。实际出声仍需刷入包含修复的完整镜像后，分别验证外放、耳机及插拔路由。
