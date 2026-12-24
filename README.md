<p align="center">
  <img src="artwork/mymusic.png" width="88" alt="MyMusic 落日橙声波图标">
</p>
<h1 align="center">MyMusic 简洁、美观、顺手的本地音乐播放器</h1>
<h3 align="center">便携包约 1 MiB · 免安装 · 解压即用</h3>
<p align="center">MyMusic 1.1.0 · Windows 10 / 11 x64</p>
<p align="center">
  <strong><a href="https://github.com/hippo-yf/MyMusic/releases/latest">↓ GitHub 便携版</a></strong> &nbsp; · &nbsp;
  <strong><a href="https://gitee.com/hippo-yf/MyMusic/releases">↓ Gitee 便携版</a></strong> &nbsp; · &nbsp;
  <a href="#常用操作">常用操作</a>
  &nbsp; · &nbsp; <a href="#单曲与专辑">单曲与专辑</a>
  &nbsp; · &nbsp; <a href="#频谱与音效">频谱与音效</a>
  &nbsp; · &nbsp; <a href="docs/guide.md">完整使用说明</a>
  &nbsp; · &nbsp; <a href="#从源码构建">从源码构建</a>
</p>

把音乐文件或整个文件夹拖进播放列表，点一首歌就能听。听到一半关掉窗口，下次打开会停在上次的位置，按空格继续。听有声书时，文件名里的「第 2 集」会排在「第 10 集」前面。

<p align="center">
  <img src="artwork/screenshot.png" width="872" alt="落日橙主题下的专辑、曲目信息、动态频谱和播放控件">
</p>

## 技术路线与优势

MyMusic 用 **C++20 和 Win32** 构建，界面由 **Direct2D 和 DirectWrite** 绘制，使用 **Windows Media Foundation** 解码，通过 **AudioGraph** 输出音频。

- 🎧 **本地播放**　支持立体声。顺序、专辑循环、单曲循环、随机和逆序播放都能在控制栏切换。
- 🪶 **长音频分块读取**　每块最多 64 KiB，播放队列和隐藏频谱时暂存的解码数据共用 1 MiB 预算。播放器的总内存还包括界面、曲目和系统解码器等开销。
- 📁 **专辑随目录更新**　文件增删或改名后在后台更新列表。曲目信息保存在本地，封面缩小后单独缓存，相同封面只存一份。
- 🎚️ **按曲调音**　均衡器支持 3～12 段，每个自定义预设都能保存自己的段数和增益。音量均衡按曲目设置增益，保留一首歌里的强弱变化。
- 🎨 **12 种主题**　点击左上方的三色圆点选择配色。太阳和月亮按钮可在上次使用的浅色、深色主题间切换。运行时的程序图标跟随主题换色。
- ↔️ **收起播放列表**　点击图钉左侧的分栏按钮或按 `Ctrl + L`，窗口会缩窄到完整播放区的宽度。再次展开时恢复原来的窗口宽度和分栏比例。下次启动会记住上次的收起或展开状态。
- 📌 **小窗置顶**　小窗保留进度、音量、切歌和频谱。增加频谱段数时，柱宽自动调整，窗口宽度保持不变。

<p align="center">
  <img src="artwork/mini.png" width="414" alt="置顶小窗与流光溢彩频谱">
</p>

## 常用操作

| 操作 | 快捷键 | 操作 | 快捷键 |
| --- | --- | --- | --- |
| 播放 / 暂停 | `空格` | 上一曲 / 下一曲 | `Ctrl + ← / →` |
| 后退 / 前进 5 秒 | `← / →` | 调节音量 | `↑ / ↓` |
| 静音 / 恢复 | `M` | 切换倍速预设 | `− / +` |
| 添加文件或文件夹 | `Ctrl + O` | 新建专辑 | `Ctrl + N` |
| 手动刷新 | `F5` | 打开均衡器 | `Ctrl + E` |
| 收起 / 展开播放列表 | `Ctrl + L` | 窗口菜单 | `Alt + 空格` |
| 切换置顶 | `Ctrl + T` | 切换小窗 | `Ctrl + M` |
| 选择控件 | `Tab / Shift + Tab` | 关闭面板或退出小窗 | `Esc` |

焦点在列表时，上下键移动选中行。拖动左右两栏中间的竖线可以调整宽度，双击恢复默认比例。点击曲名下方的格式信息可查看路径、文件大小、码率、采样率和声道等详情。

## 单曲与专辑

| 从哪里添加 | 选择音频文件 | 选择文件夹 |
| --- | --- | --- |
| 播放列表顶部的 **＋** | 放在专辑外，作为独立单曲 | 每个文件夹建一张同名专辑 |
| 某张专辑右侧的 **＋** | 加入这张专辑 | 将目录关联到这张专辑 |

- 导入时可勾选 **包含子文件夹**。点击专辑名展开或折叠，浏览其他专辑时当前曲目继续播放。
- 拖动单曲或专辑调整顺序，把单曲拖到另一张专辑上即可移入。想重新按编号排列，在右键菜单或专辑的 **…** 中选择 **恢复数字排序**。
- 专辑右侧的刷新按钮可重新扫描关联目录。移除曲目、清空专辑或清空全部只改变列表，磁盘上的音频文件会保留。

## 频谱与音效

**动态频谱**　点击进度条下方的波形按钮开关频谱，小窗里的开关在进度条左侧。点击频谱本身可调整高度、选择 4～32 段，或切换流光溢彩、坠落、经典、镜像、声浪和点阵。默认 8 段，使用 Hann 窗短时傅里叶变换。

**均衡器**　按 `Ctrl + E`，点击顶部数字或滚动鼠标滚轮选择 3～12 段，默认 8 段。面板按段数自动调整宽度。选择人声、摇滚等内置预设后可继续微调，双击滑杆归零。按 `Ctrl + S` 命名保存，按 `Ctrl + Shift + S` 另存一份。

<p align="center">
  <img src="artwork/equalizer.png" width="728" alt="石墨黑主题下的 12 段均衡器和自定义预设">
</p>

**倍速与音量**　点击进度条右侧的倍速数字可在 1/3× 到 3× 间连续调节，音高也会随之变化。点击扬声器展开音量条。开启 **音量均衡** 后，手动调好的音量会成为后续曲目的参考。达到 5 MiB 或超过 3 分钟的文件均匀抽取 12 段，合计最多分析 36 秒。

## 格式与便携使用

本机已验证 **WAV、MP3、WMA、AAC（ADTS）、M4A、M4B、FLAC** 样本的解码、播放、暂停、跳转和结束。OGG、OGA、Opus、AIF、AIFF 样本在本机未能打开。其他电脑的结果取决于 Windows 解码器和文件内实际的音频编码。

**1.1.0 的 Windows x64 便携包约 1 MiB**，内含播放器、使用说明、插图和许可证。将便携包解压到可写目录，双击 `MyMusic.exe`。列表和设置保存在旁边的 `MyMusic.playlist`，封面保存在 `cache\covers`。**升级时保留自己的列表和缓存**，只替换程序和说明文件。迁移到其他电脑时，音乐文件的原路径也需要可用。

1.1.0 可直接读取 1.0.0 和开发版 3.17 的列表。**如需回退到 1.0.0，请先在 1.1.0 展开播放列表并正常退出**，以便旧版读取。首次保存更早的文本列表时，播放器会先备份原文件。回退到开发版 3.16 或更早版本时需要恢复该备份。

点击左上角 **MyMusic** 打开「关于」，可访问 [GitHub 主页](https://github.com/hippo-yf/MyMusic) 或 [Gitee 主页](https://gitee.com/hippo-yf/MyMusic)。点击 **检查更新** 时，播放器查询 GitHub 的最新稳定版，连接失败时改查 Gitee。检查只显示最新版本号，不打开网页、不下载文件，也不会发送曲目或播放记录。需要更新时，可从上方的 GitHub 或 Gitee 发布链接下载便携包。

[完整使用说明](docs/guide.md) · [10 万首曲目读写与资源占用实测](docs/performance.md)

## 从源码构建

使用 Visual Studio 2022 的「使用 C++ 的桌面开发」组件、Windows 10/11 SDK 和 CMake 3.21 或更高版本。在源码目录执行以下命令。

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
```

日常更新可运行 `cmake --build build --config Release --target MyMusicBin --parallel`。构建会将变化的程序、文档和截图同步到 `bin`，保留已有播放列表与封面缓存。

## 许可证

Copyright © 2026 Hippo-yf

MyMusic 采用 [GNU 通用公共许可证第 3 版](LICENSE)（仅限第 3 版，`GPL-3.0-only`）。本软件按现状提供，在适用法律允许的范围内不提供任何担保。完整许可文本随源码和 Windows 便携包一同分发。

1.1.0 对应的完整源代码可从 [GitHub](https://github.com/hippo-yf/MyMusic/tree/1.1.0) 或 [Gitee](https://gitee.com/hippo-yf/MyMusic/tree/1.1.0) 获取。其他版本请在发布页选择与播放器版本一致的标签。

---

<p align="center">MyMusic · Hippo-yf</p>
