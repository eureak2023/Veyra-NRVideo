# 马赛克修复（jasna 边车）集成记录 — 2026-12-26

实时去除本地视频的马赛克（打码）。推理由 **jasna** 引擎完成（检测器 + BasicVSR++ 修复，
TensorRT），它是 Python/PyTorch，无法在本进程内运行，因此作为**独立边车进程**长期驻留：
它自己打开同一个文件、修复、把 RGB24 画面连同容器时间戳通过管道回传。Veyra 保留解复用、
音频、时钟、字幕、seek，**只替换画面**。

协议与 `ffplay-fsr1` 的 `-lada` 完全相同（同一个 `jasna_sidecar.exe`），本次没有改动协议。

## 为什么是这个形状

- **不得新增像素回读、逐 pass CPU fence 等待**（AGENTS 产品合同）。让修复器拿到解码后的
  画面就会破坏这一条。让边车自己解码一遍，代价是一次额外解码，但 GPU 路径完全不动 ——
  而这个负载的瓶颈从来不是解码。
- 因此替换发生在**源层**，作为文件源的装饰器 `source::MosaicRestoreSource`。下游的
  NR / SR / 调色 / 补帧 / 叠加层看到的是一帧普通画面，**无需任何改动**。
- 修复帧以 **NV12** 交出，在读取线程转换。`EnhanceGraph` 的 ingress 本来就能在相邻两帧之间
  分别接受 CPU NV12 帧和 D3D12VA / D3D11VA 表面（`EnhanceGraph.cpp` 按 `frame->format`
  逐帧选择 SRV 槽：硬件走 `3 + parity*2`，CPU 上传走 `0`），所以**硬解保持开启、图不重建**,
  修复帧与原始帧只是走了不同的上传分支。
- **宁可降级，不可卡住**：对应时间戳的修复帧还没到，就原样放行原始帧。组件缺失、边车死亡、
  片源不合格、吞吐不够——全部落到"显示原画面 + 一行日志"。

## 代码

| 文件 | 作用 |
| --- | --- |
| `include/veyra/source/MosaicRestore.h` | 边车客户端 + 装饰器源 + 可测试的协议/匹配函数 |
| `src/source/MosaicRestore.cpp` | 进程、管道、读取线程、有界 FIFO、RGB24→NV12、帧匹配 |
| `src/engine/EngineController.cpp` | 仅包住**文件源**；边车是 EngineController 的成员 |
| `src/ui/bridge/Playback.cpp` | `mosaicRestoreState` / `mosaicRestoreDetail` |
| `src/ui/bridge/Preferences.cpp` | `mosaicRestore` 开关、`mosaicRestoreBundle` 目录 |
| `qml/Veyra/SettingsPage.qml` | 设置 → 播放与解码 两行，以及快捷键列表 |
| `src/ui/bridge/Hotkeys.cpp` | `toggleMosaicHotkey()`；`qml/Veyra/Main.qml` 里是 `Shortcut` + 派发 |
| `tests/unit/MosaicRestoreTests.cpp` | 协议字节布局 + 乱序帧匹配（无 GPU、无边车） |
| `tests/integration/MosaicRestoreSessionTests.cpp` | 真实会话：引擎自己的 seek、实时开关、与 NR / 补帧抢 GPU |

装饰器是**每会话**的，它背后的边车**不是**：模型加载要几十秒且是按进程而非按文件的，所以
在文件夹里逐个播放时，换文件只花一条 OPEN，而不是再加载一次模型。边车放进
kill-on-close 的 job object：Veyra 以任何方式退出（包括崩溃、被强杀，自己的清理根本没跑），
Windows 都会连带结束它，几 GB 的 torch/CUDA 进程不会被遗留。

## 每次启动默认关闭

`mosaicRestore` 是会被记住的偏好，但**启动时一律清成关闭**（`QmlPlayerBridge` 构造里，
与本分支清除旧版遗留播放历史同一个位置）。理由：打开它会拉起一个几 GB 的 GPU 进程，还会
让播放为了攒缓冲而短暂停住，这不该是几天前某次会话留下来的状态；运行组件若已挪走，继承
下来的"开"只会让每次打开文件都报一次错。清掉存储值而不是忽略它，是为了让设置页的开关
与引擎真正的状态一致。会话内打开照常记住，`Ctrl+Alt+L` 一键即可。

## 快捷键

`mosaicToggle`，默认 **`Ctrl+Alt+L`**，走既有的**可重绑定**动作表，所以会出现在
设置 → 快捷键里，用户可以自己改。放在 `Ctrl+Alt` 是跟着本项目效果开关的惯例
（`Ctrl+Alt+F/S/N/C/G` 分别是补帧/超分/NR/对比/倍率）；字母取 `L` 是因为 ffplay-fsr1
同一个功能用的就是 `L`。**`Ctrl+Alt+M` 不能用** —— 性能诊断打点已占用且在保留列表里。

按键不直接翻引擎的开关，而是走 `setPreference("mosaicRestore", ...)`，所以它和设置页的
开关不会各说各话，选择也会被记住。运行组件缺失时它**说明原因**而不是毫无反应。

## 时间线：边车两端用的不是同一条时间线

引擎时间线**减去**了正数的容器 start time（`MediaFileSource::framePts`），而边车：

- **OPEN / SEEK 的 target 是「从文件开头算起的秒数」**，也就是引擎时间线本身；
- **回传帧的 pts 是容器自己携带的绝对时间戳**。

实测（`-output_ts_offset 90` 造出的 `.ts`，`start_time=90`）：`OPEN target=0.000` →
第一帧 `pts=90.00`；`SEEK target=2.000` → 第一帧 `pts=92.00`。所以代码里是两个量：

```c++
const double position = out.pts.toDouble();        // OPEN / SEEK 用这个
const double stamp    = position + containerStart_; // 查表匹配用这个
```

`MediaFileSource::containerStartUs()` 是为此新增的访问器。弄错的症状是**完全静默**：
一帧都匹配不上，界面显示「已开启」，画面却一直是原片。第一版就把 SEEK 也按容器时间
发了出去，`.ts` 上因此整段失效，是靠上面那组实测才看出来的。

## 门控（全部一次性记日志后显示原画面）

**打开时**（`evaluateEligibility`，这时还没有任何一帧）：

- 只对本地文件。`SourceKind::File` **也包含网络地址**（同一个解复用器打开），所以还要
  `media::networkMediaInput(path_)` 才算数；边车只能打开这台机器上的路径。
- HDR / Dolby Vision：回传的是 8 位 RGB。
- 尺寸未知。

**逐帧**（`frameEligible`，以 `frame->format` 为准，和图的 ingress 同一个依据）：

- 只接受 **8 位平面 YUV**。这正好是图走 NV12 上传缓冲的那一档，修复帧于是走同一条分支。
  10 / 16 位会把图推到 P010/P016 那条路；RGB 或打包格式那条路有自己的契约检查，
  我们的帧会被它判为不匹配而**整帧丢弃**。
- 去隔行输出：边车自己的解码不会产生这些场时间戳，永远匹配不上。

位深和去隔行**不能**在打开时判断：软解的 10 位格式根本不会出现在 `SourceInfo` 里
（映射表没有这个分支，报 `Unknown`），去隔行器也是在第一帧才惰性打开的。实测
`test10bit.mkv` / `testhdr720.mkv` 报 `above-8-bit`，`testrgb.mkv` 报
`unsupported-pixel-format`，且都**没有启动边车**——启动推迟到有一帧证明可用之后，
否则一个永远用不上的片源也会拉起几 GB 的 GPU 进程。

另外：

- 修复画面尺寸与片源不一致。
- **视频导出不接入**：导出任务自己持有一个 `MediaFileSource`，而且必须产出每一帧，
  "来不及就用原画面"这条规则对导出不成立。

## 缓冲闸门：为什么必须有，以及它凭什么不会卡死

**现场报告（2026-12-26）**：跳转之后修复就不再生效。用户那次的日志说得很清楚 ——
1920x1080 / 59.94 fps 的两小时片源，`session end: 495 pictures restored, 2302 fell
back`，只有 18% 的画面被修复，但状态一直写着"已生效"。

读日志能看出是**延迟**而不是吞吐：04:36:08 生效之后到 04:36:15 跳转之间没有任何
"ran out"，那 7 秒按 60 fps 算就是 ~420 帧，占了全部 495 帧里的绝大多数。**损失全部
发生在 OPEN / SEEK 之后**：修复器要先攒够一个 clip 才吐第一帧，从静止启动时它的第一张
画面落在显示后面，之后就再也追不上了 —— 看起来就是"复原关掉了"。

第一版还有两个自己的毛病，都已删除：

- **8 秒无命中就重新瞄准**：它分不清"有帧但晚了"和"一帧都没出"，在追赶途中重建 pass，
  把正在进行的工作全丢掉。用户日志里它在首次生效**之前**就发动了两次。
- **seek 带 1 秒提前量**：现在是 0。有了闸门，修复器不必再猜显示会跑到哪里。

闸门本身**复用播放已有的那套"一起等"机制** —— 网络源断流时用的就是它：停掉音频端点，
媒体时钟（就是音频设备时钟）随之停住，画面跟着停。没有音频端点时冻结墙钟锚点，与
`networkTick` 的做法逐行一致。**不写 `paused_`**：这不是观众选的传输状态，播放按钮不能翻。
`audioPipe.setNetworkHold()` 对本地文件同样有效（`session_` 为空时读
`networkHoldExternal_`）。

能卡死的闸门比没有修复更糟，所以每一条规则都是**不保持**的理由：

- 本轮 pass 还没吐过任何一帧，就什么都不等（冷启动不会冻住画面）；
- 模型加载中、拖动尚未稳定、pass 已报告最后一帧（在片尾附近跳转）—— 都不保持；
- 鼓起来的缓冲偶尔跌到 0 是正常的（帧乱序到达），所以要连续 300 ms 见底才算；
- 保持期间缓冲**停止增长**超过 10 秒，或单次保持超过 15 秒，都立刻松开并显示原画面，
  且本轮 pass 不再保持；
- seek / 关开关 / 关闭源 **立即**松开 —— 保持期间不读帧，所以这些事件必须从外部打断，
  否则画面永远不动。
- 松开时按暂停恢复的做法重置 `frameFlow->resetPace()` 和 `presenter->resetScanoutPace()`。

状态发布也从逐帧挪到了每轮：保持期间不处理帧，写在逐帧路径里的状态会**停在保持之前的
那个值**，界面就永远看不到"正在缓冲"。

两个仅供测试的环境变量：`VEYRA_MOSAIC_HOLD_BELOW_FRAMES`（提高发动线）和
`VEYRA_MOSAIC_MIN_HOLD_MS`（保持下限）。没有真实带码素材时，复原器快到缓冲从不见底，
闸门根本不会发动，这两个让它在普通片源上可被确定性地测到。

## 运行组件从哪里来

边车是几 GB 的 GPU 运行时，自带模型权重，**不进 Git、不进安装包**。查找顺序：

1. `VEYRA_MOSAIC_SIDECAR` —— 可执行文件全路径（测试 / A/B）
2. 设置 → 播放与解码 → 修复组件目录（`mosaicRestoreBundle`）
3. `<app>/runtime/jasna_sidecar/jasna_sidecar.exe`
4. `<app>/runtime_local/jasna_sidecar/jasna_sidecar.exe`
5. `D:/Source_AI/ffplay-fsr1/bin/jasna_sidecar/jasna_sidecar.exe` —— 本机 ffplay-fsr1 的那一份，
   放在最后**探测**，没有就报不可用。它是探测而不是依赖。

启动日志会写出**实际命中的那一条**：

```
[mosaic-restore] restoration sidecar started; loading models (…\runtime_local\jasna_sidecar\jasna_sidecar.exe)
```

不写路径时，到底用了四个候选里的哪一个只能靠翻正在运行的进程才知道 —— 而它决定了用哪份
模型权重和哪个 torch 构建。这是组件目录不是播放过的文件，本分支的"不记录播放历史"不受影响。

边车的 cuDNN 需要被钉住：`cudnn64_9.dll` 的子库是**按裸文件名**惰性 LoadLibrary 的，搜索
exe 目录、system32、PATH，但**不搜** `torch\lib`（torch 用 AddDllDirectory 注册，裸名加载看不到）。
PATH 上的任何 CUDA Toolkit 都可能顶替掉边车自带的那一份，然后每一次卷积都以
`CUDNN_STATUS_SUBLIBRARY_VERSION_MISMATCH` 失败。把 `torch\lib` 放到最前**不管用**，因为劫持的
那个文件在那里根本不存在，搜索会继续落到 toolkit —— 必须把带 cuDNN 的目录整个**删掉**。
`childEnvironment()` 为子进程重建 PATH，Veyra 自己的 PATH 不变。

## 隐私

本分支不记录播放过的文件名，Veyra 自己的日志里**没有**路径。边车会把它打开的文件名
（`os.path.basename`）写进日志，而日志文件是**由我们传 `--log` 让它写的** —— 那就等于
Veyra 在落盘播放历史。所以默认**不传 `--log`**：边车那时不写任何文件，stderr 在窗口化
进程里也无处可去。需要排查边车本身时设 `VEYRA_MOSAIC_SIDECAR_LOG=1`，它才会在 bundle
旁边写 `jasna_sidecar.log`。
## 本轮验证（2026-12-26）

构建 `D:\Source_Claude\Veyra-build\mosaic-app`（x64-release，MSVC 14.44，Qt 6.8.3，
`--parallel 2`），暂存 `bin-mosaic`；`bin` 用 `stage-bin` 同步并通过
`sync-built-shaders.py` 核验（174 个着色器，0 不一致），测试用私有档案与
`VEYRA_LOG_FILE` 隔离。

**一条教训**：主仓库没有 `third_party_local/`（只有那个 Claude 工作树里有），第一次配置
少了 NVOF / XeSS / FidelityFX / AMF 的 SDK，`veyra_raw_file_start_tests` 一口气 10 个 FAIL
且 `nr=0`。用**改动前的旧二进制在同一个暂存目录**跑对照只有 1 个 FAIL —— 是配置差异不是
回归。SDK 目录以 junction 接进主仓库（`.gitignore` 第 6 行已忽略）后重配重建即一致。

| 项目 | 结果 |
| --- | --- |
| `veyra_mosaic_restore_tests` | 26/26 通过 |
| `veyra_mosaic_restore_session_tests` | **failures=0**（14 个用例，含闸门） |
| `veyra_enhancement_hotkey_tests` | exit 0，assertions=114 failures=0（4 个 SKIP 是既有的） |
| `veyra_qml_quick_tests` | **412 passed, 0 failed, 1 skipped**（必须加 `-o <file>,txt`） |
| `veyra_raw_file_start_tests` | failures=1，与改动前对照逐条一致 |
| `veyra_pipeline_tests` | 52 checks, 0 failures |
| `qmllint` Main.qml / SettingsPage.qml | exit 0 |
| `scripts/i18n/extract.py --check` | entries=4996，missing 全 0，placeholder problems=0 |

### 节奏门禁（改动触及播放时钟，按 AGENTS 必须跑）

- `ctest -R veyra_live_timing` —— **通过**（1/1，0.51 s）。
- `scripts/acceptance/frame-pacing-60hz-gate.py --mode virtual-60hz --seconds 30`
  —— **失败，但改动前的二进制失败得一模一样**（同样 5 项、同样数值：
  `display_lock_frames=0`、`multi_repeats_dr_ge_3=3`、`scanout_low1_fps_10s_p99=30.0`）。
  本机是 119.88 Hz 面板且源码构建没有 VFG 运行组件，补帧不发生，上屏就只有 30 fps。
  证据：`logs/pacing-gate`（本次）与 `logs/pacing-gate-control`（对照）。
  **这条门禁在本机环境下无法通过，与本次改动无关。**

### 会话集成测试（14 个用例，`long720_300.mp4`，RTX 5080）

```
PASS effects off: restored pictures reach the graph        coldStartSeconds≈7
PASS restoration comes back after a forward seek
PASS restoration comes back after a backward seek
PASS restoration comes back after a six-seek scrub          （100 ms 一次，共 6 次）
PASS switching off reports Off
PASS switching back on restores again without reloading     （没有第二次 models loaded）
PASS restoration survives pause and resume
PASS the gate holds playback when the cushion is gone       state=Buffering 被观察到
PASS the gate releases and restoration resumes
PASS restoration is sustained after the gate releases       5 秒内 restored=150 missed=0
PASS a seek during a hold does not freeze playback
PASS pause and resume during a hold do not freeze playback
PASS switching off during a hold does not freeze playback
PASS a seek close to the end does not freeze playback
PASS NR + 2x frame generation: restored pictures still reach the graph
     withEffects restored=601 missed=0   nr=1 x2
failures=0
```

闸门日志（发动与松开各 7 次，走的是真实数据路径）：

```
holding playback at 5.5 s to rebuild the restored cushion (want 300 frames)
resumed after 645 ms (the cushion is back)
...
resumed after 1592 ms (a seek arrived)
```

不带测试变量时，本机这些片源上闸门**一次也不发动**（复原器太快，缓冲从不见底）。

### 跳转后的恢复时间

去掉 1 秒提前量之后，SEEK 到重新出图的实测：**243 / 244 / 251 / 259 / 262 / 262 / 305 ms**。

## 未验范围

此处如实记录，不以接口桩或理论值冒充完成。

- **最关键的一条：闸门对真实带码片源有没有用，没有验过。** 手边没有真实素材，而
  **合成的马赛克骗不过检测器** —— 用 ffmpeg 在 1080p60 上打了一块 640x360 的像素块，
  比对修复帧与原帧，马赛克区域 mean|diff|=0.22、区域外 3.90，也就是复原器**根本没碰它**。
  所以本机所有吞吐数字（"0 帧回退"之类）都是复原网络几乎空转时的成绩，不能代表实战。
  闸门的**机制**验到了（发动、松开、四种打断都不冻结），**效果**没有。
- 用户那次报告的具体片源没有复现过；诊断依据是其日志，不是重跑。
- 闸门在真实片源上会多频繁地发动、每次多久，未知。若复原器在某些内容上长期慢于实时，
  观众会看到反复的短暂停顿 —— 届时 15 秒硬上限与 10 秒停滞判定让它退回原画面。
- `frame-pacing-60hz-gate.py` 在本机无法通过（见上），所以闸门对真实上屏节奏的影响
  **只有对照说明它没变坏**，没有正面证据。
- 两个设置行仍未目视确认（属性可读、页面零报错、qmllint 通过）。
- 只在 1280x720 和 640x360 上做过颜色配对实测。
- `-lada` 侧的 ffplay 没有回归测试过 —— 本次没有改边车，也没有改协议。
