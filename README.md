# obs-yume-audio

在 OBS Studio 中录制 Yume 输出的游戏声音。

游戏以 WASAPI 独占方式输出时，OBS 的桌面音频和应用程序音频捕获都录不到声音。Yume 的“OBS 音频”模块把游戏声音复制一份到共享内存，本插件从中读取，在 OBS 里作为一个音频来源使用。

## 需要

- 64 位 Windows 和 OBS Studio 31.1 或更新版本
- 带有“OBS 音频”模块的 Yume

## 安装

1. 从 [Releases](https://github.com/yume-tool/obs-yume-audio/releases) 下载压缩包并解压。
2. 关闭 OBS。
3. 把解压得到的 `obs-yume-audio` 文件夹放进 `C:\ProgramData\obs-studio\plugins`，得到 `C:\ProgramData\obs-studio\plugins\obs-yume-audio\bin\64bit\obs-yume-audio.dll`。

便携版 OBS 不读取上面的目录。把 DLL 放进 OBS 目录下的 `obs-plugins\64bit`，把 `data` 里的内容放进 `data\obs-plugins\obs-yume-audio`。

## 使用

1. 在 Yume 中启用“OBS 音频”模块，然后重新启动游戏。
2. 在 OBS 的来源列表中添加“Yume 游戏声音”。
3. 如果 OBS 还能从桌面音频录到游戏声音，请把其中一个静音，避免重复。

OBS 和游戏的启动顺序不限，重启游戏后会自动重新连接。没有声音时，打开来源的设置查看当前状态。

游戏输出 6 声道时，副声道和耳机声道是单独分开的，默认只录主声道。需要一并录入时，把“录制内容”改为“全部声道混合”。

声音按游戏交给声卡的时刻对齐，所以会比 OBS 的桌面音频更早，也更贴近画面。仍有偏差时，在 OBS 的“高级音频设置”里调整同步偏移。

游戏以共享方式输出时，强拍的峰值可能超过 0 dB，录下来会偏响或破音。可以在 OBS 的混音器里把“Yume 游戏声音”调低约 5 dB，或者给它添加“限幅”滤镜。

游戏偶尔会晚一点交出声音。为了不在录像里留下缺口，插件会让 OBS 多缓冲约 0.2 秒声音。直播画面和声音会一起晚这么久，不影响同步。

## 构建

需要 Visual Studio 2022（含 C++ 桌面开发）和 CMake 3.28 以上。首次配置会下载 OBS 源码与预编译依赖并构建 libobs。

```powershell
cmake -S . -B build -A x64
cmake --build build --config RelWithDebInfo --parallel
ctest --test-dir build -C RelWithDebInfo --output-on-failure
cmake --install build --config RelWithDebInfo --prefix release
```

读取与换算不依赖 OBS，在其他系统上也能用同样的命令构建和测试（去掉 `-A x64`）。

没有游戏时，可以运行 `build\RelWithDebInfo\fake_game.exe`。它的左声道每秒响一声，窗口同时闪白，可用来检查录音和音画同步。第三个参数让它每 5 秒停顿一次，用来检查缺口。

## 协议

共享内存的布局和读取步骤见 [`src/yume_audio_share.h`](src/yume_audio_share.h)。这个头文件以本仓库为准，按 MIT 许可，其他程序也可以用它读取游戏声音。改动布局时须提高版本号。

## 许可

除 `src/yume_audio_share.h` 按 [MIT](LICENSES/MIT.txt) 许可外，其余内容按 [GPL-2.0-or-later](LICENSE) 许可。
