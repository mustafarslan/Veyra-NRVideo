# 本机控制（录制、截图、预设、补帧、超分、NR、对比）

在 **设置 → 录制与摄像机 → 允许本机工具控制 Veyra** 中开启，再点 **复制连接信息**。将地址和 `Authorization: Bearer …` 请求头填入本机工具。默认每次启动时功能关闭；每次开启都会生成新的凭据。关闭功能会立即作废凭据，并保留正在进行的录制供软件手动停止。

**启动时开启本机控制**（同一设置页，默认关闭）：开启后，每次启动 Veyra 都会自动开启本机控制，凭据仍然每次启动重新生成，从不保存到偏好设置中。

地址默认为 `http://127.0.0.1:18765/control/`。使用本机原生 HTTP 客户端，并在每个请求中带上复制的 `Authorization` 请求头。浏览器发出的请求（带 `Origin` 或 `Sec-Fetch-*` 请求头）一律拒绝。

## 连接文件 control.json

本机控制开启期间，Veyra 会在数据目录（Veyra 文件夹下的 `runtime_local\user-data-2.0.0\`；安装版默认位于 `%LOCALAPPDATA%\Programs\Veyra (NVIDIA)\` 或 `Veyra (AMD)\`）写入 `control.json`：

```json
{"endpoint":"http://127.0.0.1:18765/control/","token":"…","pid":1234,"started":"…","version":1}
```

- 文件所有者为当前 Windows 账户，访问权限只有当前账户和 SYSTEM（不继承上级文件夹的权限）。先以随机文件名完整写入并校验权限，再原子替换，读取方不会读到一半的内容。
- 关闭本机控制、凭据更换或 Veyra 退出时删除（只删除本次运行写入的那一份）；崩溃留下的旧文件会在下次启动时清理。`pid` 和 `started`（进程启动时间）用来识别旧文件。
- 无法写入时会提示，**复制连接信息** 仍然可用。
- 配套工具 `veyra-ctl.exe`（原生程序，源码为 `tools/veyra-control/veyra-ctl.cpp`；需自行构建 CMake 目标 `veyra_ctl` 和无窗口版 `veyra_ctlw`，发布包中不含）读取此文件，只信任当前账户拥有的文件。Stream Deck 用法见 `tools/veyra-control/STREAM-DECK.md`。

### 安全说明

- 只监听 `127.0.0.1`，所有 `/control/` 请求都需要凭据，浏览器来源的请求一律拒绝，这些都与以前相同。
- 与以前不同的是：开启期间凭据会写入磁盘上的 `control.json`（仅当前账户可读）；开启“启动时开启本机控制”后，Veyra 每次启动都会自动开启控制，而不再是“每次启动都关闭”。同一账户下运行的任何程序都可以读取该文件并控制 Veyra。
- 便携版或开发目录若放在其他账户也能写入的文件夹（例如 `C:\` 下新建的文件夹），其他账户可以修改偏好设置或替换程序。请把 Veyra 和 `veyra-ctl.exe` 放在只有自己能写入的位置。
- 复制的连接信息会进入剪贴板历史；Stream Deck HTTP 插件会把凭据存进配置文件和导出包。不要分享这类配置。关闭再开启本机控制即可作废旧凭据。
- 本机控制不受界面状态限制：打开的对话框、裁剪编辑或 Ctrl+L 锁定都不会阻止它（录制和截图接口一直如此）。

## 接口

写操作：没有参数的路由使用空请求体，或以 `Content-Type: application/json` 发送 `{}`；有参数的路由发送 JSON 对象。每个 `POST` 都需要 `Content-Length` 请求头（空请求体为 `Content-Length: 0`），否则返回 `411`。参数严格校验：多余字段、类型错误、应为整数处的小数一律 `400`。请求体上限：录制和截图路由 128 字节，其他路由 512 字节（按 UTF-8 字节计算；中文预设名约 160 字以内）。

| 方法 | 路径 | 请求体 | 动作 |
|---|---|---|---|
| `GET` | `/control/state` | 无 | 查看状态（见下文） |
| `GET` | `/control/presets` | 无 | 当前模式（列表/节点）的预设 |
| `GET` | `/control/metrics` | 无 | 性能计数（见下文） |
| `GET` | `/control/settings` | 无 | 补帧、超分、NR 的详细设置与可用项（见下文） |
| `GET` | `/control/options` | 无 | 其他画面、颜色、HDR、音频、显示和采集设置（见下文） |
| `POST` | `/control/screenshot` | 空 | 按现有截图设置保存当前画面 |
| `POST` | `/control/record/start` | 空 | 按现有录制设置开始录制 |
| `POST` | `/control/record/stop` | 空 | 停止录制并交给录制器收尾 |
| `POST` | `/control/replay/save` | 空 | 写入现有即时回放缓冲，需先在软件开启即时回放 |
| `POST` | `/control/preset` | `{"index":n}` 或 `{"name":"…"}` | 应用预设；选中当前预设会重新应用（与在列表中点击相同） |
| `POST` | `/control/preset/next`、`/control/preset/prev` | 空 | 切换到当前模式的下一个/上一个预设（同快捷键） |
| `POST` | `/control/preset/save` | `{"name":"api-backup …"}` | 将当前设置另存为备份预设（全部内容，当前模式）。只接受以 `api-backup ` 开头的名称；同名预设已存在时返回 `409`，从不覆盖 |
| `POST` | `/control/preset/delete` | `{"name":"api-backup …"}` | 删除备份预设，两种模式均可；同样只接受以 `api-backup ` 开头的名称 |
| `POST` | `/control/fg` | `{"enabled":true\|false}` | 补帧开/关 |
| `POST` | `/control/fg/multiplier` | `{"value":n}` | 设置补帧倍率，必须是当前后端提供的倍率（见 `fgMultiplierChoices`）；补帧关闭时拒绝，不会自动开启补帧 |
| `POST` | `/control/fg/multiplier/next` | 空 | 下一个补帧倍率（同快捷键） |
| `POST` | `/control/sr` | `{"enabled":true\|false}` | 超分开/关 |
| `POST` | `/control/nr` | `{"enabled":true\|false}` | NR 总开关（同快捷键）：`false` 关闭所有 NR 层；`true` 恢复本次运行中总开关上次关闭的层，没有记录或层数已变化时开启所有 NR 层；任一层已开启时返回 `unchanged` |
| `POST` | `/control/compare` | `{"mode":0\|1\|2}` | 对比：0 关闭，1 只看原画，2 分屏 |
| `POST` | `/control/compare/toggle` | 空 | 对比开（上次的模式）/关 |
| `POST` | `/control/fg/backend` | `{"name":"vfg"}` | 补帧后端，名称见 `fg.backends`。需要先下载的后端（`downloadable`）返回 `409`，不会开始下载：请在界面中下载 |
| `POST` | `/control/fg/quality` | `{"value":0..5}` | VFG 质量：0 低、1 中、2 高、3 高+中、4 高+低、5 中+低（AMD 显卡仅 1 和 2） |
| `POST` | `/control/content-rate` | `{"value":0..6}` | 去除重复帧：0 关闭、1 自动、5 为 60→30（兼容自动去重）、6 为 60→30；旧值 2～4 按 1 处理 |
| `POST` | `/control/sr/quality` | `{"value":n}` | 超分算法与档位，取值见 `sr.levels` |
| `POST` | `/control/nr/layer` | `{"index":n,"key":"…","value":x}` | NR 层参数：`intensity`、`tone`、`structure` 为 0～1，`skin` 为 -1（自动）或 0～2；`index` 见 `nr.layers` |
| `POST` | `/control/option` | `{"name":"…","value":…}` | 修改 `GET /control/options` 列出的一项设置 |
| `POST` | `/control/capture/reconnect` | 空 | 重新连接采集卡，使标有 `reconnect` 的设置生效；画面和声音会中断几秒，正在进行的录制会结束。当前来源不是采集，或正在打开来源时返回 `409` |

预设：`name` 为保存时的名称，是稳定的选择方式；也可以用界面显示的名称（`label`，例如英文界面的 “Balanced”），前提是当前模式中只有一个预设显示为该名称。名称区分大小写、不去除首尾空格。`index` 是本次运行中预设在库中的位置，增删预设后会变化，只用于临时操作。`GET /control/presets` 返回 `{ok, current, mode, items:[{index, name, label}]}`，`current` 为当前画面匹配的预设名，没有匹配时为 `null`。

备份预设：供工具在改动设置之前保存、之后用 `/control/preset` 恢复，用完删除。名称为 `api-backup ` 加至少一个字符，总长不超过 48，末尾不能是空格，按保存时的名称精确匹配；其他名称一律 `400`，因此无法通过接口覆盖或删除用户自己的预设。重启后仍可删除以前留下的备份。预设不保存 `fgSmooth`（补帧丝滑）：如果改动 `contentRate` 时它被关闭，恢复备份不会重新开启。若开启了“按片源自动记住预设”，应用备份会像应用其他预设一样被记为该来源的预设。

每个动作都经过与界面和快捷键相同的检查：界面拒绝的操作接口同样拒绝。

### 状态

预设、补帧、超分和 NR 字段是当前设置，可能仍在应用中。

`GET /control/state` 保留原有的布尔字段 `recording`、`recordingFailed`、`replayEnabled`、`replaySaving`、`screenshotBusy`、`screenshotSaved`，并新增：

| 字段 | 类型 | 含义 |
|---|---|---|
| `preset` | 字符串或 `null` | 当前画面匹配的预设名 |
| `fgEnabled`、`srEnabled`、`nrEnabled` | 布尔 | 补帧、超分、任一 NR 层是否开启 |
| `fgMultiplier` | 整数 | 当前补帧倍率（补帧关闭时为 1） |
| `fgMultiplierChoices` | 整数数组 | 当前后端提供的倍率，从 2 开始 |
| `compareMode` | 0/1/2 | 对比模式 |
| `captureFps` | 数字或 `null` | 采集卡实际回调帧率；非采集来源或刚开始时为 `null` |
| `submitFps` | 数字或 `null` | 提交呈现的帧率；未测得时为 `null`。**不是显示器刷新率，也不是延迟** |
| `submitFpsSource` | `"engine"`、`"xess-sdk"` 或 `null` | `xess-sdk` 表示 XeSS SDK 自行呈现时 SDK 报告的提交数（含生成帧） |
| `recordingFinishing` | 布尔 | 录制文件仍在后台收尾 |
| `recordingPath` | 字符串或 `null` | 最近一次录制的文件；录制中、收尾中、录制失败或没有写入任何画面时为 `null`。分成多个文件时为最后一个 |
| `screenshotPath` | 字符串或 `null` | 最近保存的截图 |

### 性能计数

`GET /control/metrics` 只读，返回“一键适配”所用的同一组计数，供工具连续采样。未测得的值为 `null`，不会是 0 或 -1。

| 字段 | 含义 |
|---|---|
| `running`、`capture`、`image`、`applying` | 是否正在播放、是否采集来源、是否图片、设置是否仍在应用 |
| `sourceKind`、`sourceFps`、`contentFps` | 来源类型、标称帧率、识别出的内容帧率 |
| `submitFps`、`low1`、`scanoutLow1Fps` | 提交帧率、提交 1% Low、显示器实际扫描输出的 1% Low |
| `effectiveMultiplier`、`stepDown`、`budgetLimited` | 实际生效的补帧倍率、是否已自动降档、是否受时间预算限制 |
| `gpu`、`processingP95`、`displayRefreshHz` | GPU 占用（%）、增强处理耗时 P95（毫秒）、显示器刷新率 |
| `sourceAccepted`、`mailboxOverwritten`、`captureDropped` | 累计：接收的源帧、被新帧覆盖的源帧、采集丢帧 |
| `realPresented`、`generatedPresented`、`xessPresented` | 累计：已呈现的真实帧、生成帧、XeSS SDK 呈现的帧 |
| `candidates`、`evaluated`、`skipped`、`reduced`、`expired` | 累计：补帧候选、已计算、计算前跳过、降低倍率、计算后过期 |
| `sampledAtMs` | 采样时间（Unix 毫秒） |

累计值属于当前会话，切换来源或重建处理链后可能重新计数：请逐次相减，并忽略变小的情况。

### 详细设置

`GET /control/settings` 只读，返回上面五个设置路由能改的值、本机可选的项，以及几个只读项：

| 字段 | 含义 |
|---|---|
| `fg.enabled`、`fg.multiplier`、`fg.multiplierChoices` | 与 `/control/state` 的 `fgEnabled`、`fgMultiplier`、`fgMultiplierChoices` 相同 |
| `fg.backend`、`fg.quality` | 当前补帧后端；VFG 质量（仅 VFG 使用） |
| `fg.backends` | 每个后端 `{name, available, downloadable, reason}` |
| `contentRate` | 去除重复帧 |
| `sr.enabled`、`sr.quality`、`sr.levels` | 超分开关、当前取值、每个取值 `{value, available, reason}` |
| `nr.enabled`、`nr.layers` | 任一 NR 层是否开启；每层 `{index, enabled, intensity, tone, structure, skin}`。`index` 是该层在效果链中的位置，增删或移动效果后会变化。低成本残差层没有这些参数，不在其中 |
| `vfgAutoRegulate`、`fgSmooth`、`nodeMode` | 只读：VFG 自动调控、补帧丝滑、是否节点模式 |
| `recording.fpsLimit`、`recording.overlays` | 只读：录制帧率上限（0 为不限制）、录制是否包含字幕等叠加内容 |

超分取值：0 DLSS SR；1～4 RTX 视频超分标准（低、中、高、超高）；5 FSR；12～15 1:1 AI 去模糊（低～超高）；16～19 高码率（低～超高）；21、23 强锐化（中、超高）；24 NVIDIA NIS；25 AMD VideoSR；27 Intel XeSS；28 FSR 4 ML（Intel Arc）。

`reason` 是不可用的原因，使用界面语言，可用时为空字符串。

这五个设置路由的 `202`、`200` 和 `409 refused` 返回带有 `settings`：动作之后的全部设置，格式同上。改一项可能带动另一项：切换后端可能降低补帧倍率，切换去除重复帧可能关闭补帧丝滑。

### 其他设置

`GET /control/options` 返回 `{ok, items, status}`。`items` 中每一项：

| 字段 | 含义 |
|---|---|
| `name`、`value` | 名称和当前值 |
| `group` | `sharpness`、`sr`、`nr`、`fg`、`color`、`hdr`、`audio`、`display`、`capture` |
| `type` | `bool`、`int`、`number` 或 `string` |
| `min`、`max` | 数值范围（没有 `choices` 时） |
| `choices` | 可选项 `{id, label}`；只接受其中的 `id`。`label` 使用界面语言 |
| `reconnect` | 重新连接采集卡后才生效 |

`color.` 开头的名称对应调色参数。`status` 是界面在这些设置旁显示的文字（例如智能超分检测到的分辨率），只供人阅读。

只能修改列出的设置：凭据、文件路径、导出、窗口和本地控制开关本身都不在其中。每项都使用界面自己的设置方法，因此界面拒绝的改动接口也会拒绝（`409`，并附原因）。范围内的值也可能被界面拒绝或调整为相近的值；返回的 `settings` 为 `{名称: 实际值}`，其中还包括因此一起变化的其他设置，例如开启 `fgSmooth` 会改变 `contentRate`，选择 `srTargetIndex` 会关闭 `srTargetFollowDisplay`。`color.` 参数属于界面中当前选中的调色。

部分数值的范围内并非每个值都有效，无效的值返回 `409`：

| 名称 | 有效值 |
|---|---|
| `srTargetIndex`、`dualSrTargetIndex` | 1 2K、2 4K、3 8K、4 5K、5 6K、6 7K |
| `srPrescale` | 0～4（关闭、720p、900p、1080p、1440p）或 150～190 |
| `dualSrQuality` | 与上面的超分取值相同 |
| `vfgFlowResolution` | 540、720、864、1080 |
| `vfgHighFlowResolution` | 384、416、448、480、540 |
| `nvidiaFlowGrid` | 1、2、4 |

采集设置请依次修改 `captureResolutionId`、`captureFrameRateId`、`capturePixelId`，再重新连接：选择分辨率或帧率会清除像素格式，未选择像素格式时无法连接。`captureAudioChoice` 的 `id` 是设备在列表中的位置，设备变化后请重新读取。

预设保存 `audioSyncMode` 和 `audioOffsetMs`，应用备份会一并恢复；不保存其他音频设置、显示和采集设置，也不保存 `fgSmooth`、`fgAdaptive`、`pacingRepair`、`fgAntiFlicker`、`edgeAegis`、`edgeRepair`、`dlssgLite`、`vfgAutoRegulate`、`hudProtect`、`hudLock`、`dynamicHud`、`hudAllEffects`、`subtitleHold`、`nrReuseMode`、`srTargetFollowDisplay`。这些设置应由工具自行记录并恢复。

### 返回值

`202 accepted` 表示软件已接受动作：录制和截图文件随后写入，预设、补帧、超分和 NR 设置随后应用。如果引擎之后无法应用某项设置，Veyra 会恢复之前的设置或关闭该效果。`GET /control/state` 反映的是界面中的设置，而不是引擎的实际运行状态：它通常会随之更新，但并非总是如此（例如叠加多层 NR 时，`nrEnabled` 可能仍为 `true`）。`200 unchanged` 表示已经是该状态。新路由的成功返回可能带 `message`：界面提示的文字，使用界面语言，只供人阅读，不要用程序解析。

录制和截图路由的错误返回与以前完全相同（`capture busy`、`capture unavailable` 等）；`GET /control/presets`、`GET /control/settings` 和 `GET /control/options` 与 `GET /control/state` 相同（带请求体为 `400 unexpected body`，过快为 `429 state rate limit`）。请求本身有效并通过凭据检查后，新增写路由的 `error` 只会是以下代码之一：

| 状态码 | `error` | 含义 |
|---|---|---|
| 400 | `bad_json` | 请求体不是 JSON 对象 |
| 400 | `missing_parameters` | 需要参数的路由收到空请求体 |
| 400 | `invalid_parameters` | 参数不符合格式（`message` 说明原因，英文） |
| 400 | `invalid` | 参数格式正确但当前不可用：没有这个预设、后端不提供该倍率、没有这个后端、超分取值或 NR 层 |
| 409 | `refused` | 软件当场拒绝（例如补帧未开启、引擎不接受该设置、同名预设已存在），`message` 为原因 |
| 409 | `busy`、`unavailable` | 当前忙或不可用 |
| 413 | `too_large` | 请求体超过 512 字节 |
| 415 | `unsupported_media_type` | 有请求体但不是 `application/json` |
| 429 | `rate_limited` | 请求过快 |

所有路由共用：未开启为 `404`，凭据错误或已作废为 `403`，未知路由为 `404`。HTTP 请求本身有问题时（格式错误、缺少 `Content-Length`、超过 64 KiB、超时、连接过多），在进入路由之前就返回 `400`、`411`、`413`、`408` 或 `503`，`error` 为各自的英文说明。读请求（`state`、`presets`、`settings` 和 `options` 共用，`metrics` 单独计算）至少间隔 250 毫秒，写请求至少间隔 300 毫秒，且同一时间只处理一个写请求。

录制和截图接口沿用了 Arucious 提议的本机录制控制入口。 [PR #356](https://github.com/Likely7/Veyra-NRVideo/pull/356)

---

# Local control (English)

Turn on **Settings → Recording & Camera → Allow local tools to control Veyra**, then click **Copy connection details** and give the address and the `Authorization: Bearer …` header to a trusted tool on this computer. By default control is off at every start, and every time it is turned on a new credential is created. Turning it off revokes the credential at once; a recording in progress keeps running until stopped in the app.

**Turn on local control at startup** (same page, off by default): when on, Veyra turns local control on at every start. The credential is still new for every run and is never stored in the preferences.

Default address: `http://127.0.0.1:18765/control/`. Use a native HTTP client; requests from a browser (with an `Origin` or `Sec-Fetch-*` header) are always refused.

## The connection file: control.json

While local control is on, Veyra writes `control.json` to its data directory (`runtime_local\user-data-2.0.0\` in the Veyra folder; the installed app is by default in `%LOCALAPPDATA%\Programs\Veyra (NVIDIA)\` or `Veyra (AMD)\`):

```json
{"endpoint":"http://127.0.0.1:18765/control/","token":"…","pid":1234,"started":"…","version":1}
```

- The file is owned by your Windows account, and only your account and SYSTEM can open it; nothing is inherited from the parent folder. It is written in full under a random temporary name, its permissions are checked, and only then does it atomically replace `control.json`. A reader never sees half a file.
- It is deleted when control is turned off, when the credential changes, and when Veyra exits. Only the copy this run wrote is deleted. A file left behind by a crash is cleaned up at the next start: `pid` and `started` (the process start time) tell a live writer from a dead one.
- If the file cannot be written, Veyra says so; **Copy connection details** still works.
- The companion helper `veyra-ctl.exe` (native, source `tools/veyra-control/veyra-ctl.cpp`; build the CMake targets `veyra_ctl` and the windowless `veyra_ctlw`, they are not in the release package) reads this file and trusts only a file owned by your account. For Stream Deck, see `tools/veyra-control/STREAM-DECK.md`.

### Security notes

- Unchanged: Veyra listens on `127.0.0.1` only, every `/control/` request needs the credential, and browser-origin requests are refused.
- Changed: while control is on, the credential is on disk in `control.json`, readable only by your account. With "Turn on local control at startup", control comes on at every start instead of being off at every start. Any program running as your account can read the file and control Veyra.
- A portable or development folder that other accounts can write to (for example a new folder directly under `C:\`) lets those accounts change your preferences or replace the programs. Keep Veyra and `veyra-ctl.exe` in folders only you can write to.
- Copied connection details go into clipboard history. A Stream Deck HTTP plugin stores the credential in its profile and in profile exports, so don't share those. Turning local control off and on again revokes the old credential.
- Local control ignores interface state: an open dialog, crop editing or the Ctrl+L lock does not block it. The capture routes have always behaved this way.

## Routes

Writes: routes without parameters take an empty body or `{}` with `Content-Type: application/json`. Every `POST` needs a `Content-Length` header (`Content-Length: 0` for an empty body), otherwise the reply is `411`. Routes with parameters take a JSON object, validated strictly: an unknown field, a wrong type or a fraction where a whole number belongs gets `400`. Body limits are 128 bytes for the capture routes and 512 bytes for the others, counted in UTF-8 bytes (a CJK preset name fits up to about 160 characters).

| Method | Path | Body | Action |
|---|---|---|---|
| `GET` | `/control/state` | none | State (below) |
| `GET` | `/control/presets` | none | Presets of the current mode (list or node) |
| `GET` | `/control/metrics` | none | Performance counters (below) |
| `GET` | `/control/settings` | none | Detailed FG, SR and NR settings and what is available (below) |
| `GET` | `/control/options` | none | The other picture, color, HDR, audio, display and capture settings (below) |
| `POST` | `/control/screenshot` | empty | Save a screenshot with the current screenshot settings |
| `POST` | `/control/record/start` | empty | Start recording with the current recording settings |
| `POST` | `/control/record/stop` | empty | Stop recording; the recorder finishes the file |
| `POST` | `/control/replay/save` | empty | Save the instant replay buffer (instant replay must be on) |
| `POST` | `/control/preset` | `{"index":n}` or `{"name":"…"}` | Apply a preset. Selecting the live preset applies it again, as a click in the list does |
| `POST` | `/control/preset/next`, `/control/preset/prev` | empty | Next or previous preset of the current mode (as the hotkey) |
| `POST` | `/control/preset/save` | `{"name":"api-backup …"}` | Save the current settings as a backup preset (all contents, current mode). Only names starting with `api-backup ` are accepted; a name that exists gets `409` and is never overwritten |
| `POST` | `/control/preset/delete` | `{"name":"api-backup …"}` | Delete a backup preset of either mode; the same names only |
| `POST` | `/control/fg` | `{"enabled":true\|false}` | Frame generation on or off |
| `POST` | `/control/fg/multiplier` | `{"value":n}` | Set the FG multiplier. It must be one the current backend offers (`fgMultiplierChoices`). Refused while FG is off; it never turns FG on |
| `POST` | `/control/fg/multiplier/next` | empty | Next FG multiplier (as the hotkey) |
| `POST` | `/control/sr` | `{"enabled":true\|false}` | Super resolution on or off |
| `POST` | `/control/nr` | `{"enabled":true\|false}` | NR master switch, as the hotkey: `false` turns every NR layer off; `true` brings back the layers the switch last turned off in this run, or turns every NR layer on if none are remembered or the number of layers has changed; `unchanged` when any layer is already on |
| `POST` | `/control/compare` | `{"mode":0\|1\|2}` | Compare: 0 off, 1 original only, 2 split |
| `POST` | `/control/compare/toggle` | empty | Compare on (last mode) or off |
| `POST` | `/control/fg/backend` | `{"name":"vfg"}` | FG backend, one of the names in `fg.backends`. One that has to be downloaded first (`downloadable`) gets `409` and no download starts: download it in the interface |
| `POST` | `/control/fg/quality` | `{"value":0..5}` | VFG quality: 0 low, 1 medium, 2 high, 3 high+medium, 4 high+low, 5 medium+low (AMD cards: only 1 and 2) |
| `POST` | `/control/content-rate` | `{"value":0..6}` | Duplicate frame removal: 0 off, 1 automatic, 5 60→30 (works with automatic removal), 6 60→30; the retired values 2 to 4 mean 1 |
| `POST` | `/control/sr/quality` | `{"value":n}` | SR algorithm and tier, one of the values in `sr.levels` |
| `POST` | `/control/nr/layer` | `{"index":n,"key":"…","value":x}` | One value of an NR layer: `intensity`, `tone` and `structure` take 0 to 1, `skin` takes -1 (automatic) or 0 to 2; `index` is from `nr.layers` |
| `POST` | `/control/option` | `{"name":"…","value":…}` | Change one of the settings `GET /control/options` lists |
| `POST` | `/control/capture/reconnect` | empty | Connect the capture card again, so that settings marked `reconnect` take effect; picture and sound stop for a few seconds, and a running recording ends. `409` when the source is not a capture card, or while a source is opening |

**Presets.**
- `name` is the name as saved, and it is the stable selector.
- The name the interface shows (`label`, e.g. "Balanced" for 均衡 in English) also works, if exactly one preset of the current mode shows it.
- Names are case-sensitive and are not trimmed.
- `index` is the preset's position in the library for this run. It shifts when presets are added or removed, so use it only for one-off calls.
- `GET /control/presets` returns `{ok, current, mode, items:[{index, name, label}]}`. `current` is the preset the live chain matches, or `null` if it matches none.

**Backup presets.** A tool saves one before it changes settings, brings the settings back with `/control/preset`, and deletes it when done.
- A name is `api-backup ` and at least one more character, at most 48 in all, with no space at the end. It is matched exactly as saved. Any other name gets `400`, so the API cannot overwrite or delete a user's own preset.
- A backup left by an earlier run can still be deleted.
- Presets do not store `fgSmooth` (smooth FG). If changing `contentRate` turned it off, applying the backup does not turn it on again.
- With "Remember Preset per Source Type" on, applying a backup is remembered for that source like any other preset.

Every action goes through the same checks as the interface and the hotkeys: whatever the interface would refuse, the API refuses too.

### State

The preset, FG, SR and NR fields are the current settings, which may still be being applied.

`GET /control/state` keeps the original boolean fields `recording`, `recordingFailed`, `replayEnabled`, `replaySaving`, `screenshotBusy` and `screenshotSaved`, and adds:

| Field | Type | Meaning |
|---|---|---|
| `preset` | string or `null` | Preset the live chain matches |
| `fgEnabled`, `srEnabled`, `nrEnabled` | bool | Frame generation, super resolution, any NR layer on |
| `fgMultiplier` | integer | Current FG multiplier (1 while FG is off) |
| `fgMultiplierChoices` | integer array | Multipliers the current backend offers, from 2 |
| `compareMode` | 0/1/2 | Compare mode |
| `captureFps` | number or `null` | Measured capture-card callback rate; `null` for other sources and right after start |
| `submitFps` | number or `null` | Rate frames are submitted for presentation; `null` while not measured. **Not the display refresh rate and not latency** |
| `submitFpsSource` | `"engine"`, `"xess-sdk"` or `null` | `xess-sdk`: the XeSS SDK presents frames itself and this is its reported submit rate, generated frames included |
| `recordingFinishing` | bool | The recording's file is still being finished in the background |
| `recordingPath` | string or `null` | The last recording's file; `null` while recording, while the file is being finished, and after a recording that failed or saved no picture. The last file when a recording was split |
| `screenshotPath` | string or `null` | The last screenshot saved |

### Metrics

`GET /control/metrics` is read-only and returns the counters Auto Configure uses, for a tool that samples over time. A value that is not measured is `null`, never 0 or -1.

| Field | Meaning |
|---|---|
| `running`, `capture`, `image`, `applying` | Playing; a capture source; an image; settings still being applied |
| `sourceKind`, `sourceFps`, `contentFps` | Kind of source, its nominal rate, the content rate detected in it |
| `submitFps`, `low1`, `scanoutLow1Fps` | Submit rate, its 1% low, and the 1% low of what the display scanned out |
| `effectiveMultiplier`, `stepDown`, `budgetLimited` | FG multiplier in effect; whether it was stepped down; whether the frame budget limits it |
| `gpu`, `processingP95`, `displayRefreshHz` | GPU load (%), P95 of enhancement processing (ms), display refresh rate |
| `sourceAccepted`, `mailboxOverwritten`, `captureDropped` | Totals: source frames accepted, replaced by a newer one, dropped by capture |
| `realPresented`, `generatedPresented`, `xessPresented` | Totals: real frames, generated frames, and frames the XeSS SDK presented |
| `candidates`, `evaluated`, `skipped`, `reduced`, `expired` | Totals: FG candidates, evaluated, skipped before evaluation, reduced, expired after evaluation |
| `sampledAtMs` | Time of the sample (Unix ms) |

Totals belong to the current session and can restart when the source changes or the chain is rebuilt: subtract sample by sample and ignore a step backwards.

### Detailed settings

`GET /control/settings` is read-only. It returns the values the five FG, SR and NR detail routes above change, what can be chosen on this computer, and a few read-only values:

| Field | Meaning |
|---|---|
| `fg.enabled`, `fg.multiplier`, `fg.multiplierChoices` | As `fgEnabled`, `fgMultiplier` and `fgMultiplierChoices` in `/control/state` |
| `fg.backend`, `fg.quality` | Current FG backend; VFG quality (used by VFG only) |
| `fg.backends` | Each backend as `{name, available, downloadable, reason}` |
| `contentRate` | Duplicate frame removal |
| `sr.enabled`, `sr.quality`, `sr.levels` | SR on or off, its current value, and each value as `{value, available, reason}` |
| `nr.enabled`, `nr.layers` | Any NR layer on; each layer as `{index, enabled, intensity, tone, structure, skin}`. `index` is the layer's position in the effect chain and shifts when effects are added, removed or moved. Low-cost residual layers have none of these values and are left out |
| `vfgAutoRegulate`, `fgSmooth`, `nodeMode` | Read-only: VFG auto regulation, smooth FG, node mode |
| `recording.fpsLimit`, `recording.overlays` | Read-only: recording frame rate limit (0: none); whether recordings include subtitles and other overlays |

SR values: 0 DLSS SR; 1 to 4 RTX Video SR standard (low, medium, high, ultra); 5 FSR; 12 to 15 1:1 AI deblur (low to ultra); 16 to 19 high bitrate (low to ultra); 21 and 23 streaming (medium, ultra); 24 NVIDIA NIS; 25 AMD VideoSR; 27 Intel XeSS; 28 FSR 4 ML (Intel Arc).

`reason` says why something is not available, in the interface language, and is empty when it is.

The `202`, `200` and `409 refused` replies of these five routes carry `settings`: all the settings after the action, in the same format. One change can move another: a new backend can lower the multiplier, and a new duplicate removal mode can turn smooth FG off.

### Other settings

`GET /control/options` returns `{ok, items, status}`. Each of `items` has:

| Field | Meaning |
|---|---|
| `name`, `value` | Its name and current value |
| `group` | `sharpness`, `sr`, `nr`, `fg`, `color`, `hdr`, `audio`, `display` or `capture` |
| `type` | `bool`, `int`, `number` or `string` |
| `min`, `max` | Limits of a number (when there are no `choices`) |
| `choices` | What can be chosen, as `{id, label}`; only these `id`s are accepted. `label` is in the interface language |
| `reconnect` | Takes effect only after the capture card is connected again |

Names that start with `color.` are the color grading parameters. `status` is the text the interface shows beside these settings, such as the resolution Smart SR detected. It is meant for people.

Only what is listed can be changed: credentials, file paths, exports, windows and the local control switch itself are not in it. Every item goes through the setter the interface uses, so what the interface refuses, the API refuses too (`409`, with the reason). A value within the limits can still be refused, or settle on a nearby one; `settings` in the reply is `{name: value in effect}`, together with every other setting that moved with it: `fgSmooth` changes `contentRate`, for example, and choosing an `srTargetIndex` turns `srTargetFollowDisplay` off. The `color.` parameters belong to the color grade selected in the interface.

Some numbers have gaps within their limits; a value in a gap gets `409`:

| Name | Valid values |
|---|---|
| `srTargetIndex`, `dualSrTargetIndex` | 1 2K, 2 4K, 3 8K, 4 5K, 5 6K, 6 7K |
| `srPrescale` | 0 to 4 (off, 720p, 900p, 1080p, 1440p) or 150 to 190 |
| `dualSrQuality` | The SR values above |
| `vfgFlowResolution` | 540, 720, 864, 1080 |
| `vfgHighFlowResolution` | 384, 416, 448, 480, 540 |
| `nvidiaFlowGrid` | 1, 2, 4 |

Change capture settings in the order `captureResolutionId`, `captureFrameRateId`, `capturePixelId`, then reconnect: choosing a resolution or frame rate clears the pixel format, and without one the card does not connect. The `id`s of `captureAudioChoice` are positions in the device list; read them again when devices change.

Presets store `audioSyncMode` and `audioOffsetMs`, so applying a backup brings those back. They do not store the other audio settings, display and capture settings, `fgSmooth`, `fgAdaptive`, `pacingRepair`, `fgAntiFlicker`, `edgeAegis`, `edgeRepair`, `dlssgLite`, `vfgAutoRegulate`, `hudProtect`, `hudLock`, `dynamicHud`, `hudAllEffects`, `subtitleHold`, `nrReuseMode` and `srTargetFollowDisplay`: a tool has to remember and restore those itself.

### Replies

`202 accepted`: the app took the action. Capture files are written, and preset, FG, SR and NR settings are applied, afterwards. If the engine then cannot apply a setting, Veyra restores the previous one or turns the effect off. `GET /control/state` reports the settings shown in the interface, not what the engine is running: it usually follows, but not always (with several NR layers, for example, `nrEnabled` can stay `true`). `200 unchanged`: it was already so. Replies of the new routes may carry `message`, the text of the in-app notice in the interface language. It is meant for people; don't parse it.

The capture routes keep their original error replies (`capture busy`, `capture unavailable`, …), and `GET /control/presets`, `GET /control/settings` and `GET /control/options` answer like `GET /control/state` (`400 unexpected body` for a body, `429 state rate limit` when too fast). Once a request is valid HTTP and has passed the credential check, `error` on the new write routes is one of:

| Status | `error` | Meaning |
|---|---|---|
| 400 | `bad_json` | The body is not a JSON object |
| 400 | `missing_parameters` | A route that needs parameters got an empty body |
| 400 | `invalid_parameters` | The parameters don't fit the route (`message` says why, in English) |
| 400 | `invalid` | Well-formed but not possible now: no such preset, backend, SR value or NR layer, multiplier not offered |
| 409 | `refused` | The app refused at once (FG is off, the engine does not accept the setting, a preset of that name exists…); `message` says why |
| 409 | `busy`, `unavailable` | Busy or not available now |
| 413 | `too_large` | Body over 512 bytes |
| 415 | `unsupported_media_type` | A body that is not `application/json` |
| 429 | `rate_limited` | Too fast |

On every route, control off gives `404`, a wrong or revoked credential gives `403`, and an unknown route gives `404`. A request that is broken at the HTTP level (malformed, no `Content-Length`, over 64 KiB, timed out, too many connections) gets `400`, `411`, `413`, `408` or `503` before any route is looked at, with its own English text in `error`.

Rate limits:
- reads (`state`, `presets`, `settings` and `options` share one limiter, `metrics` has its own): at least 250 ms apart;
- writes: at least 300 ms apart, and only one write is handled at a time.

The capture routes follow the local recording control entry point proposed by Arucious. [PR #356](https://github.com/Likely7/Veyra-NRVideo/pull/356)
