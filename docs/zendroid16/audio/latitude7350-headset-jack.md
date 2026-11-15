# Latitude 7350 Detachable：耳机插孔识别与音频路由问题分析与修复

> 状态：**已在设备上验证通过**（HAL 部分），内核部分已编译、待刷机确认。
> 适用设备：Dell Latitude 7350 Detachable（`pvhk4`）。
> 记录日期：2026-11-13 / 2026-11-14

---

## 1. 现象

新构建的镜像上，内置扬声器播放正常，但：

1. 插上 3.5mm 耳机后，声音仍然从内置扬声器出来；
2. 系统表现的像完全没识别耳机（设置里的音量档位不切换）；
3. 空闲状态下插耳机没有任何反应；
4. 麦克风是否正常未知。

---

## 2. 环境

| 项目 | 值 |
|---|---|
| 设备 | `pvhk4`（Dell Latitude 7350 Detachable） |
| 构建 | `pvhk4-userdebug` |
| Fingerprint | `Dell/pvhk4/pvhk4:16/BP2A.250605.031.A3/eng.cyanog:userdebug/test-keys` |
| 内核 | `6.12.92-g75d0b3257993`（`kernel/linux-intel-lts2024`） |
| 声卡 | card0 = `sof-soundwire`（`DellInc.-Latitude7350Detachable-0PVHK4`） |
| Codec | RT713 `sdw:0:0:025d:0713:01`（jack/SDCA） |
| 功放 | RT1318 `sdw:0:1:025d:1318:01` |
| DMIC | RT712 `sdw:0:3:025d:1713:01` |
| 音频 HAL | AOSP `com.android.hardware.audio` APEX 内的 `android.hardware.audio.service-aidl.example`（example AIDL HAL + 本仓库定制） |

PCM 布局（`/proc/asound/pcm`）：

```
00-00 Jack Out               playback 1
00-01 Jack In                capture  1
00-02 Speaker                playback 1
00-03 Amp feedback           capture  1
00-04 Microphone             capture  1
00-05/06/07 HDMI1/2/3        playback 1
00-31 Deepbuffer Jack Out    playback 1
```

插孔状态在内核侧通过标准 input switch 暴露（`/dev/input/event7`）：

```
N: Name="sof-soundwire Headset Jack"
B: EV=23   B: SW=14      # SW_HEADPHONE_INSERT | SW_MICROPHONE_INSERT
```

框架侧 `config_useDevInputEventForAudioJack = true`（`framework-res.apk` 中已确认），
即 `WiredAccessoryManager` 走 `InputManager.getSwitchState()` 这条路径。

---

## 3. 证据链

### 3.1 插孔检测链路本身是通的

插入耳机（codec 处于活动状态）时：

```
# getevent -lt /dev/input/event7
EV_SW  SW_HEADPHONE_INSERT  00000001

# dumpsys audio
setWiredDeviceConnectionState( type:8 (sink) state:DEVICE_STATE_AVAILABLE ... )   # type:8 = WIRED_HEADPHONE
```

`dumpsys media.audio_policy` 也出现 `"Wired Headphones"; {AUDIO_DEVICE_OUT_WIRED_HEADPHONE}`。
说明：内核 → InputManager → WiredAccessoryManager → AudioService → APM 的链路没问题。

### 3.2 缺陷 A：HAL 换了设备却不重开 PCM（旧 HAL 实测）

场景：**播放中插入耳机**（旧 HAL）。

```
框架:   0x8 (AUDIO_DEVICE_OUT_WIRED_HEADPHONE)
mixer:  Headphone Switch=On, Speaker Switch=Off, rt1318-1 DAC=Off Off
PCM:    D2 (Speaker) 仍然 state: RUNNING      <-- 数据还在往扬声器 PCM 写
```

反向（**播放中拔出**）同样错位：

```
框架:   0x2 (AUDIO_DEVICE_OUT_SPEAKER)
mixer:  Speaker Switch=On, rt1318-1 DAC=On On, Headphone Jack=Off
PCM:    D0 (Jack Out) 仍然 state: RUNNING
```

HAL 日志只看到设备切换，没有重开 PCM：

```
D AHAL_StreamPrimary: setConnectedDevices: [AudioDevice{... OUT_HEADPHONE ...}]
（没有后续的 PCM 切换动作）
```

### 3.3 缺陷 B：codec runtime-suspend 时空闲插拔不被检测

设备空闲、RT713 已 runtime suspend 时插入耳机：

```
getevent     : 无任何事件
dumpsys audio: 无 setWiredDeviceConnectionState
audio_policy : Available output devices 仍只有 Speaker
```

强制让 codec 保持上电后，事件立刻出现：

```
# echo on > /sys/bus/soundwire/devices/sdw:0:0:025d:0713:01/power/control
EV_SW SW_HEADPHONE_INSERT 00000001
setWiredDeviceConnectionState( type:8 state:DEVICE_STATE_AVAILABLE )

# 保持上电后，空闲拔出也能立即上报
EV_SW SW_HEADPHONE_INSERT 00000000
```

---

## 4. 根因

### 4.1 HAL：设备切换不重开 ALSA PCM（主因）

`StreamPrimary`（example AIDL HAL 的 primary 流实现）职责划分：

- `setConnectedDevices()`：在 **Binder 线程**被调用，负责记录/下发路由（旧代码在这里直接写 mixer 开关）；
- `start()`：在 **worker 线程**被调用，是**唯一**会打开 ALSA PCM 的地方。

流已经在播放时，框架只调用 `setConnectedDevices()` 而不再调用 `start()`，因此：

1. mixer 开关被切到新设备；
2. 但 `mAlsaDeviceId` 只更新了"目标"，已打开的 PCM 没有任何人关闭/重开；
3. 结果：数据继续写旧 PCM，新设备没有数据（无声），或旧设备功放仍开着（继续外放）。

> 注：代码里原本有 `shutdownAlsaStream = mCurrAlsaDeviceId != mAlsaDeviceId`
> 的重开逻辑，但它只在 `start()` 内生效；框架不重启流时永远不会执行。

### 4.2 内核：codec 挂起后插孔检测失效

- RT713 在 SoundWire link 进入 clock-stop 后不再产生插孔中断/唤醒；
- 驱动 `rt712_sdca_dev_suspend()`（runtime suspend）本身没有屏蔽中断
  （屏蔽只发生在 `rt712_sdca_dev_system_suspend()`，与同门 `rt711-sdca` 一致），
  但链路 clock-stop 后事件到不了 host；
- 实测：挂起 → 插拔无事件；强制 active → 插拔立即有事件。

---

## 5. 修改内容

### 5.1 HAL（`hardware/interfaces/audio/aidl/default`）

文件：

- `include/core-impl/StreamPrimary.h`
- `primary/StreamPrimary.cpp`

核心思路：**把"按设备编程 mixer + 打开 PCM"收敛到 worker 线程，并在设备变化时重开 PCM。**

新增成员：

```cpp
// Written by the worker thread, read by 'setConnectedDevices' to decide whether an
// already opened PCM has to be reopened for a new device.
std::atomic<bool> mAlsaStreamOpen = false;
// Set by 'setConnectedDevices' on a Binder thread, consumed by 'transfer' on the worker.
std::atomic<bool> mDeviceChangePending = false;
```

`setConnectedDevices()` 不再直接写 mixer，只记录目标并置标记：

```cpp
bool deviceChanged;
{
    std::lock_guard l(mLock);
    deviceChanged = mAlsaDeviceId != alsaDeviceId;
    mAlsaDeviceId = alsaDeviceId;
}
if (deviceChanged && mAlsaStreamOpen.load(std::memory_order_acquire)) {
    mDeviceChangePending.store(true, std::memory_order_release);
}
```

`transfer()`（worker 线程）消费标记：

```cpp
if (mDeviceChangePending.load(std::memory_order_acquire)) {
    RETURN_STATUS_IF_ERROR(restartAlsaStreamForDeviceChange());
}
```

重开逻辑：

```cpp
::android::status_t StreamPrimary::restartAlsaStreamForDeviceChange() {
    AlsaDeviceId target;
    {
        std::lock_guard l(mLock);
        target = mAlsaDeviceId;
    }
    mDeviceChangePending.store(false, std::memory_order_release);
    if (mAlsaStreamOpen.load(std::memory_order_acquire) && target == mCurrAlsaDeviceId) {
        return ::android::OK;
    }
    LOG(INFO) << __func__ << ": switching PCM to card " << target.first << ", device "
              << target.second;
    mAlsaStreamOpen.store(false, std::memory_order_release);
    StreamAlsa::shutdown();
    mCurrAlsaDeviceId = target;
    if (target == kStubDeviceId) return ::android::OK;
    if (!configureDellMixer(target)) { ... }
    RETURN_STATUS_IF_ERROR(StreamAlsa::start());
    mAlsaStreamOpen.store(true, std::memory_order_release);
    ...
}
```

`start()` 现在也按当前设备下发 mixer，保证"mixer 状态永远跟着即将打开的 PCM"：

```cpp
mDeviceChangePending.store(false, std::memory_order_release);
mAlsaStreamOpen.store(false, std::memory_order_release);
if (shutdownAlsaStream) StreamAlsa::shutdown();
if (isStub) return mStubDriver.start();
if (!configureDellMixer(mCurrAlsaDeviceId)) { ... }
RETURN_STATUS_IF_ERROR(StreamAlsa::start());
mAlsaStreamOpen.store(true, std::memory_order_release);
```

`standby()` / `shutdown()` 同步维护 `mAlsaStreamOpen` / `mDeviceChangePending`。

`configureDellMixer()` 是把原 `setConnectedDevices()` 中的 mixer 编程逻辑原样抽出，
内容未变（`Speaker Switch` / `rt1318-1 DAC Switch` / `Headphone Switch`，
输入侧 `rt713-dmic FU1E` / `rt713 FU0F` / `Headset Mic Switch`）。

### 5.2 内核（`kernel/linux-intel-lts2024`）

文件：`sound/soc/codecs/rt712-sdca-sdw.c`

```c
#include <linux/dmi.h>
...
    ret = rt712_sdca_init(&slave->dev, regmap, mbq_regmap, slave);
    if (ret < 0)
        return ret;

    /*
     * On the Dell Latitude 7350 Detachable the headset jack is wired to this
     * codec and no SoundWire wake is delivered while the link is in clock
     * stop. A headset plugged in while the codec is runtime suspended is
     * therefore never reported to the audio framework. Keep the codec (and
     * its link) powered so jack detection stays armed; the other SoundWire
     * links and the speaker amplifiers still suspend normally.
     */
    if (dmi_match(DMI_PRODUCT_NAME, "Latitude 7350 Detachable"))
        pm_runtime_forbid(&slave->dev);
```

等价于把该 codec 的 `power/control` 固定为 `on`（已实测有效）。

实测只有 RT713 所在的 `sdw-master-0-0` 常驻 active，
`sdw-master-0-1` / `sdw-master-0-3` 与 RT1318、RT712 仍正常挂起。

### 5.3 既有 Dell 定制 vs 本次改动

工作区相对 HEAD 的 diff 中，以下属于**此前**为 7350 添加的定制（本次未改其行为）：

- `primary/PrimaryMixer.h`：`getDellSoundWireCard()` / `getPrimaryCard()`
- `primary/StreamPrimary.cpp`：`getCardAndDeviceId()` 中 OUT_SPEAKER/HP/IN_* → PCM 2/0/1/4 映射
- `include/core-impl/StreamPrimary.h`：`useIoThreads()` 覆写
- `alsa/StreamAlsa.{h,cpp}`：非 io-thread 的阻塞读写路径
- `ModulePrimary.cpp`：`get_pcm_card("PCH")` → `getPrimaryCard()`

本次新增/修改：

- `StreamPrimary.{h,cpp}`：`mAlsaStreamOpen`、`mDeviceChangePending`、
  `configureDellMixer()`（抽取）、`restartAlsaStreamForDeviceChange()`、
  `start()`/`standby()`/`shutdown()`/`transfer()`/`setConnectedDevices()` 的配套改动
- `kernel/.../rt712-sdca-sdw.c`：DMI 限定的 `pm_runtime_forbid()`

---

## 6. 验证

### 6.1 临时部署方式（仅用于现场验证）

HAL 在只读 APEX 内，验证时用 bind-mount 覆盖：

```bash
adb push out/target/product/pvhk4/apex/com.android.hardware.audio/bin/hw/\
android.hardware.audio.service-aidl.example /data/local/tmp/audio_hal_patched
adb shell 'chmod 755 /data/local/tmp/audio_hal_patched
           chcon u:object_r:hal_audio_default_exec:s0 /data/local/tmp/audio_hal_patched
           mount --bind /data/local/tmp/audio_hal_patched /apex/com.android.hardware.audio/bin/hw/android.hardware.audio.service-aidl.example'
adb shell 'setenforce 0'      # bind mount 落在 /data（nosuid），否则 init 无法 exec
adb shell 'setprop ctl.stop vendor.audio-hal-aidl; sleep 1; start vendor.audio-hal-aidl'
```

> 注意：`umount` 前需先停掉 HAL（否则 busy），必要时用 `umount -l`。
> 这些改动**重启即失效**，正式修复必须重新构建镜像并刷入。

### 6.2 行为对比（同一场景 A/B）

| 场景 | 旧 HAL | 新 HAL |
|---|---|---|
| 播放中插入 | 框架 0x8，mixer 切耳机，**PCM 仍 D2**（无声） | 框架 0x8，**PCM 切 D0**，Speaker/rt1318 关闭 |
| 播放中拔出 | 框架 0x2，mixer 切扬声器，**PCM 仍 D0**（无声） | 框架 0x2，**PCM 切 D2**，Speaker/rt1318 打开 |
| 空闲插入 → 播放 | 无事件（codec 挂起） | 有事件 → 直接走耳机 |
| 空闲插入/拔出（codec 保持上电） | — | `SW_HEADPHONE_INSERT` 立即上报 |

新 HAL 日志：

```
15:13:15.739  AHAL_StreamPrimary: restartAlsaStreamForDeviceChange: switching PCM to card 0, device 0
15:14:50.941  AHAL_StreamPrimary: restartAlsaStreamForDeviceChange: switching PCM to card 0, device 2
```

最终状态（耳机已插入并播放）：

```
Output devices: 0x8 (AUDIO_DEVICE_OUT_WIRED_HEADPHONE)
pcmC0D0p: state: RUNNING ; pcmC0D2p: closed
Headphone Switch=On, Speaker Switch=Off, rt1318-1 DAC=Off Off

STREAM_MUSIC:
  Current: 2 (speaker): 9, 8 (headphone): 15
  Devices: headphone(8)
```

用户确认：测试音从耳机输出，扬声器无声。

---

## 7. 麦克风检查（内置 DMIC 阵列，PCM4）

录制：`tinycap /data/local/tmp/mic_amb.wav -D 0 -d 4 -c 2 -r 48000 -b 16 -T 8`（8.02 s）。

| 指标 | 结果 |
|---|---|
| RMS / 峰值 | -50.6 dBFS / -19.0 dBFS |
| 削波 / DC 偏置 | 0 个样本 / +0.000 mFS |
| 精确零值样本 | 0.31%，除 t=0 处 6.2 ms（采集启动瞬态）外均为 1–2 样本（极低电平量化） |
| 双通道相关性 | 0.988（两个 DMIC，独立但相关） |
| 频谱 | 约 25 Hz 低频隆隆 + 100 Hz 谐波；20 kHz 内噪声底平坦 |
| 结论 | 波形无丢帧、无跳变、无周期性异常，麦克风工作正常 |

分析图：`docs/audio/latitude7350-mic-analysis.png`（原始记录 wav 可从设备 `/data/local/tmp/mic_amb.wav` 取回）。

---

## 8. 影响范围（`pvhk4` vs `hp_89c3`）

| 改动 | 生效条件 | HP ZBook（`hp_89c3`）行为 |
|---|---|---|
| 内核 `pm_runtime_forbid` | `dmi_match(DMI_PRODUCT_NAME, "Latitude 7350 Detachable")` | 不执行 |
| `configureDellMixer()` / mixer 开关 | `getDellSoundWireCard()` 内判 `ro.product.device == "pvhk4"` | 立即返回，不写 mixer |
| PCM 0/1/2/4 映射 | 同上 | 跳过，走原 `get_pcm_device()` |
| `useIoThreads()` 覆写 | 同上 | 返回 true（原 io-thread 路径） |
| PCM 重开逻辑 | 无设备条件（通用） | 仅在"播放中设备切换"时生效；框架若自行 standby+start，`start()` 会清标记，行为与旧版一致 |

因此**不需要为 ZBook 单独改写**：同一份 HAL 与内核源码可同时构建两个 product。

若希望 ZBook 严格保持旧行为，可把重开逻辑也加上
`primary::PrimaryMixer::getDellSoundWireCard() >= 0` 的门（代价是 ZBook 保留同类潜在缺陷）。

---

## 9. 遗留与后续

1. **功耗**：RT713 及其 link 常驻 active（约数 mW～数十 mW 量级，未实测）。
   若在意，可进一步研究 SDCA 在 clock-stop 下的唤醒路径（`wake_capable=1` 已置位但实测无唤醒）。
2. **内核需刷机验证**：本机验证用的是运行时 `power/control=on`，DMI 改动只做了编译验证
   （`bzImage is ready`，新模块内含 `Latitude 7350 Detachable` 字符串）。
3. 内核树因存在未提交改动，模块 vermagic 会带 `-dirty` 后缀，属正常现象。
4. 麦克风可再做一次"说话/拍手"样本，量化信噪比与削波余量（本次仅环境音）。
5. ZBook（`hp_89c3`）的同类问题后续单独调试。

---

## 10. 复现/验证命令速查

```bash
# 插孔状态
tinymix -D 0 | grep -E "Headphone Jack|Headphone Switch|Speaker Switch|rt1318-1 DAC"
getevent -lt /dev/input/event7
dumpsys input | grep -A3 "sof-soundwire Headset Jack"

# 框架侧
dumpsys audio | sed -n '/Events log: wired/,/^$/p'
dumpsys media.audio_policy | sed -n '/Available output devices/,/Profiles/p'
dumpsys media.audio_flinger | grep -E "^Output thread|  Standby|  Output devices"

# 实际打开的 PCM
for d in 0 2; do printf "D%s: " $d; grep -m1 state /proc/asound/card0/pcm${d}p/sub0/status; done

# HAL 路由日志
logcat -d | grep -E "AHAL_StreamPrimary|switching PCM"

# codec 电源状态
cat /sys/bus/soundwire/devices/sdw:0:0:025d:0713:01/power/{control,runtime_status}

# 播放测试音（需先 adb push 一个 wav 到 /sdcard/Music）
am start -a android.intent.action.VIEW -d file:///sdcard/Music/ztone.wav -t audio/x-wav
```
