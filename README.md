# MiniAudioPlayer

一个极速、轻量的 Windows 原生 C++ 音频播放器 —— **~350 KB 单文件 EXE、零第三方依赖、双击秒开**，替代笨重的系统媒体播放器。

## 特性

- **极速启动 & 单实例秒切**：纯 Win32 + Direct2D 原生绘制，双击新音频自动复用当前窗口切歌，不重复弹窗叠音
- **原生全格式解码**：基于 Windows Media Foundation + WASAPI，支持 `MP3 / WAV / FLAC / M4A / AAC / WMA / OGG / OPUS / AIFF / M4B / MP4 / WEBM / MKV` 等音频，音频设备热插拔自动重连
- **极简界面 & 深浅双主题**：自动跟随 Windows 系统主题，一键切换浅色 / 深色模式（`D`），支持高 DPI（Per-Monitor V2）
- **注册默认音频打开方式**：免管理员权限注册到当前用户系统默认应用列表（`A`），直达 Windows「默认应用」完成关联，支持一键清理
- **实用听音功能**：
  - 32 段实时 FFT 频谱与内嵌专辑封面（MP3 / FLAC / M4A）
  - 内置 WSOLA 不变调倍速播放（`0.5x ~ 2.0x`）
  - 同目录自然排序播放列表（`L`），支持拖放单文件、多文件或整个文件夹
  - 支持媒体键、全键盘操作与 MSAA（`IAccessible`）读屏可访问性

## 快捷键

| 按键 | 功能 |
|------|------|
| `Space` / `K` | 播放 / 暂停 |
| `O` | 打开音频文件 |
| `←` / `→` | 快退 / 快进 5 秒（按住 `Shift` 为 15 秒） |
| `P` / `N` / `Ctrl+←/→` | 上一曲 / 下一曲 |
| `↑` / `↓` / 滚轮 | 调节音量 ±5% |
| `M` | 静音 / 取消静音 |
| `[` / `]` / `\` | 减速 / 加速 / 重置 1.0x |
| `0` ~ `9` | 直接跳转到 0% ~ 90% 进度 |
| `R` | 切换循环模式（顺序 / 单曲 / 列表 / 随机） |
| `L` | 展开 / 收起同目录播放列表 |
| `D` | 切换浅色 / 深色模式 |
| `T` | 窗口置顶 |
| `I` | 查看音频参数与快捷键 |
| `A` | 注册为默认音频打开方式 |
| `F` | 在资源管理器中定位文件 |
| `Delete` | 移到回收站（带确认） |
| `Esc` | 退出 |

## 从源码构建

环境要求：Windows 10 / 11 + Visual Studio C++ 工具链（MSVC，支持 C++20）。

```bat
build.bat
```

运行单元测试：

```powershell
.\build.ps1 -Test
```

产物为静态链接的单个 `MiniAudioPlayer.exe`，仅依赖 Windows 内置系统 DLL，无需安装任何运行时。

## 技术栈

- **音频解码与输出**：Windows Media Foundation (`IMFSourceReader`) + WASAPI (`IAudioClient`)
- **图形与排版**：Win32 + Direct2D + DirectWrite + WIC + DWM
- **倍速与可视化**：内置纯 C++ WSOLA 时间拉伸 & 512 点基 2 FFT
- **无障碍支持**：MSAA (`IAccessible`) + 原生 Win32 Tooltip

## License

MIT
