# AudioLink

轻量级跨 DAW / 跨平台（macOS ↔ Windows）低延迟局域网音频 & MIDI 传输插件，专为 **Bitwig Studio ↔ Logic Pro** 乐器协同与素材互通设计。

## 核心特性 (v0.2)
* **乐器协同零配置**：Bitwig 乐器轨挂一个 `AudioLink`（`Instrument Link` 模式），即可直接演奏 Mac Logic 里的 Alchemy 等原生 AU 乐器并实时回传立体声无损 32-bit Float 音频。
* **免填 IP（局域网自动发现 + 自动回传）**：`Target IP` 默认 `Auto`，同 Channel 自动发现局域网在线节点并自动回传，也支持下拉点选设备或手动输入 IP。
* **隔空自动感应抓取 + 直接拖拽导出（Auto-Capture & Drag）**：默认开启 `Auto`，检测到声音或 MIDI 自动开始录、静音 1.5 秒自动停并裁尾；直接按住插件里的 `Drag WAV` / `Drag MIDI` 即可拖进任意 DAW 时间轴。
* **16 路独立通道**：通过 `Channel 1~16` 隔离不同轨道，互不串音。
* **Apple Silicon 原生 AU + 跨平台 VST3**：同一套 C++ / JUCE 8 代码库，自动产出：
  * **`AudioLink`**（VST3 / AU）
  * **`AudioLink MIDI`**（AU MIDI FX，仅 macOS，专门插在 Logic 乐器轨上方 `MIDI FX` 槽，免除一切 IAC Driver 配置）

## 快速使用：Bitwig 乐器轨远程演奏 Mac Logic 原生乐器

### 1. 在 Mac Logic Pro
1. 新建软件乐器轨，加载任意原生乐器（如 Alchemy）。
2. 在乐器上方 **`MIDI FX`** 槽加载 **`AudioLink MIDI`**，保持 `Channel 1`。
3. 在乐器下方 **`Audio FX`** 槽加载 **`AudioLink`**，Mode 选 `Send Audio`，Channel 选 `Channel 1`，Target IP 保持 `Auto`，勾选 `Mute Local Output`。

### 2. 在 Bitwig（Windows 或 Mac）
1. 新建 Instrument Track，加载 **`AudioLink` (VST3)**。
2. Mode 选 `Instrument Link (Send MIDI + Recv Audio)`，Channel 选 `Channel 1`，Target IP 保持 `Auto`（或从下拉列表直接选 Mac 设备）。

## 编译与下载

### 云端自动构建（GitHub Actions）
推送代码后，前往本仓库的 **Actions** 页面，即可直接下载自动编译好的：
* **`AudioLink-Windows`**：解压后将 `AudioLink.vst3` 复制到 `C:\Program Files\Common Files\VST3\`
* **`AudioLink-macOS`**：包含 `AudioLink.vst3`、`AudioLink.component`、`AudioLink MIDI.component`

### 本地编译
```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release --parallel
```
