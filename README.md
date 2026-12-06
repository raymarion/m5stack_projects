# CoreS3 桌面搭档与 Cardputer 构建控制台

点 CoreS3 底部的 `PET` 玩桌面宠物，点 `VOICE` 按住说一句待办。点 `REPEAT` 进入复读机，按住主画面说话，松手后从板载扬声器播放。最多录 8 秒，录满后自动播放，声音只在板上临时处理。宠物和复读机都可以离线运行。右上角显示电量，绿色代表正在充电，红色提醒低电量，`USB` 表示只由 USB 供电，`--` 表示暂时无法读取电量。

## Cardputer 构建控制台

Cardputer 使用独立固件，通过同一个 Mac 服务读取构建状态。构建失败时，按 `Enter` 看诊断，再按一次返回。Mac 失联约 4 秒会显示 `Mac offline`，恢复连接后自动读取最新状态。

1. Arduino 库管理器安装 `M5Cardputer`。本机编译使用 `M5Cardputer 1.1.1`、`M5Unified 0.2.15` 和 `M5GFX 0.2.21`。 [官方 Arduino 指南](https://docs.m5stack.com/en/arduino/m5cardputer/program)
2. 把 `DeskPet/WifiSettings.example.h` 复制为 `CardputerConsole/WifiSettings.h`，填入 Mac 的 `http://局域网地址:8765/status`、Wi-Fi 和配对令牌。该文件已被 Git 忽略。缺少配置时仍能编译，启动后会提示 `Set up Wi-Fi`。
3. 在仓库根目录编译。`--dry-run` 编译并打印状态，方便验证这份固件而不写入 Mac 服务的构建状态。

```sh
python3 tools/build_pet.py build --board cardputer --dry-run
```

用 Arduino IDE 烧录时，将仓库的 `libraries/DeskPetBuildStatus` 复制到 Arduino 的 sketchbook `libraries` 目录。重启 IDE，打开 `CardputerConsole/CardputerConsole.ino`，选择 `M5Cardputer` 和对应串口。设置 `Flash Size` 为 `8MB`，`Partition Scheme` 为 `8M with spiffs`，`USB Mode` 为 `Hardware CDC and JTAG`，`USB CDC On Boot` 为 `Enabled`。板子进入下载模式的方法见官方指南。 [Cardputer 烧录指南](https://docs.m5stack.com/en/arduino/m5cardputer/program#2download-mode)

## CoreS3 编译和上传

1. 在 Arduino IDE 安装 M5Stack ESP32 板卡包和 `M5Unified`、`M5GFX` 库，并将仓库里的 `libraries/CoreS3AppMenu` 加入 Arduino 的 sketchbook `libraries` 目录。
2. 打开 [DeskPet/DeskPet.ino](DeskPet/DeskPet.ino)，选开发板 `M5CoreS3`。工具菜单中将 `USB Mode` 设为 `Hardware CDC and JTAG`，将 `USB CDC On Boot` 设为 `Enabled`。本机编译通过的组合为板卡包 `3.2.6`、M5Unified `0.2.23` 和 M5GFX `0.2.32`。
3. 接上 USB-C 数据线，选中 CoreS3 串口，再点「上传」。需要手动进入下载模式时，长按 RESET 约 2 秒，看到绿灯亮起后松开。 [官方烧录指南](https://docs.m5stack.com/en/arduino/m5cores3/program)

如果板子使用 ILI9342E 屏幕，请在上传前把 M5GFX 升到 `0.2.27` 或更高。 [CoreS3 硬件版本记录](https://docs.m5stack.com/en/core/CoreS3#version-change)

也可以在仓库根目录用 Arduino CLI 编译。

```sh
arduino-cli compile --library libraries/CoreS3AppMenu \
  --fqbn 'm5stack:esp32:m5stack_cores3:USBMode=hwcdc,CDCOnBoot=cdc' DeskPet
```

要在板上切换桌宠和视频通话，参见 [CoreS3 应用目录](CoreS3Launcher/README.md)。

## CoreS3 配网和换网

1. 长按底部 `PET` 约 2.5 秒。屏幕会显示临时热点的名称和密码。首次启动时，如果板上还没有网络或配对码，也会打开这个页面。
2. 用手机连接该热点，在浏览器打开 `http://192.168.4.1`，输入家里或公司的 2.4 GHz Wi-Fi 名称和密码。开放网络的密码留空。首次配对输入 Mac 的配对码，换网时可留空保留原配对码。保存后板子会关闭热点并尝试连接。
3. 给另一个网络重复一次即可。板子可记住 5 个 Wi-Fi，开机按最近配置的顺序尝试，断线先尝试刚连过的网络。保存同名 Wi-Fi 会更新它的密码。第六个网络会替换最早保存的网络。

板子能沿用已有 `DeskPet/WifiSettings.h` 的网络和配对码。之后从手机更新即可。新装 CoreS3 不用创建私有头文件。CoreS3 通过局域网 UDP 8765 找到已配对的 Mac，再使用 TCP 8765 报告在线和上传录音。如果公司网络只允许点对点 TCP、拦截局域网广播，板子可能停在 `Finding Mac`。公司网页登录和 802.1X 配网暂未实现。语音使用局域网 HTTP，请在受信任的局域网使用。

## Mac 登录后启动

保留已有的语音 Python 环境、本地模型、配对码和待办库。当前 Mac 可以直接生成登录项预览，无需更改系统设置。

```sh
python3 tools/login_service.py
```

准备启用时，先停止旧的手动启动服务，确认 TCP 8765 和 8766 未被占用，再从仓库根目录执行以下命令。以后登录 macOS 时服务会自动启动，手机或板子不需要开启 Mac 的网页。

```sh
python3 tools/login_service.py --enable
open http://127.0.0.1:8766/
```

Mac 本地页面显示 CoreS3 的最后在线时间和最近 50 条语音待办。约 8 秒没收到设备的在线报告就显示离线。设备在线记录从 Mac 服务启动时开始。页面只监听本机回环地址。

### 把待办发给 Codex

在待办后点「发给 Codex」，核对或编辑转写，选择目标项目，再点「确认发送」。Mac 使用已登录的 Codex CLI 在所选项目启动一个新的任务，可在网页查看执行结果。所选工作区允许写入，CLI 沿用沙箱，运行期间不会请求提升权限。普通录音仍只保存为待办。网页里的任务状态保留到服务重启。

任务结果支持 Markdown 表格、链接和代码块。项目内的源码链接可以打开并定位到行。已有 Mac 环境可用下面的命令补装渲染依赖。

```sh
uv pip install --python "$HOME/Library/Application Support/DeskPet/voice-env/bin/python" \
  -r tools/requirements-dashboard.txt
```

项目列表默认包含当前仓库。启用登录服务时可以多次传入 `--codex-project /path/to/repo`，添加其他 Git 工作区。手动运行 `tools/build_pet.py serve` 时也支持同一参数。

新装时可用下面的命令生成首次配对码。已经有 `pairing-token` 时沿用。

```sh
deskpet_dir="$HOME/Library/Application Support/DeskPet"
mkdir -p "$deskpet_dir"
(umask 077; set -C; python3 -c 'import secrets; print(secrets.token_urlsafe(24))' > "$deskpet_dir/pairing-token")
```

## Mac 本地构建

在 Mac 的另一个终端，从仓库根目录运行下面的命令。脚本使用 PATH 中的 Arduino CLI 或 Arduino IDE 自带的 CLI，Python 3 使用标准库即可运行。

```sh
python3 tools/build_pet.py build
```

完整日志留在 Mac 终端。Cardputer 可显示等待、运行、成功和失败，失败时按 Enter 查看诊断。

没接板子也可以启动服务并跑构建。只想离线编译和预览状态时用 `python3 tools/build_pet.py build --dry-run`。要构建另一个 CoreS3 工程，可在 `build` 后加 `--sketch /path/to/Sketch`。

## 无线语音待办

语音使用 Mac 服务和配对令牌。进入 `VOICE`，按住主画面说话，再松手。一次录音最多 12 秒，Mac 完成转写和本地保存后，CoreS3 显示 `Saved`。保存失败时可以点 `Retry` 重发同一段录音，或点 `Discard` 丢弃。待重发的录音在板子的内存里，断电或重启后会清空。

启用语音时，在 Mac 上准备一个带 `faster-whisper` 的 Python 3.11 环境，并指向本地的多语言模型目录。`Systran/faster-whisper-small` 是一个可用的模型。模型准备好后，推理在 Mac 本地进行。 [faster-whisper](https://github.com/SYSTRAN/faster-whisper)

```sh
deskpet_dir="$HOME/Library/Application Support/DeskPet"
uv venv --python 3.11 "$deskpet_dir/voice-env"
uv pip install --python "$deskpet_dir/voice-env/bin/python" \
  'faster-whisper==1.2.1' 'huggingface-hub==0.36.2' -r tools/requirements-dashboard.txt

# 本地尚未缓存模型时，下载一次。
"$deskpet_dir/voice-env/bin/python" -c \
  'from huggingface_hub import snapshot_download; snapshot_download("Systran/faster-whisper-small")'
```

如需以手动方式测试新服务，可以用登录项生成命令选定的模型路径替换下面的示例。手动启动与登录项只需要运行其中一个。

```sh
"$deskpet_dir/voice-env/bin/python" tools/build_pet.py serve \
  --bind 0.0.0.0 --discover --dashboard-port 8766 \
  --voice-model "/path/to/model" --voice-locale zh-CN \
  --token-file "$deskpet_dir/pairing-token"
```

默认待办库在 `~/Library/Application Support/DeskPet/todos.sqlite3`。保存时间以 UTC 记录，Mac 上可以查看待办正文和时间。转写用的临时 WAV 会在处理后清理。

```sh
sqlite3 -readonly -header -column "$HOME/Library/Application Support/DeskPet/todos.sqlite3" \
  "SELECT datetime(saved_at, 'localtime') AS local_time, text FROM todos ORDER BY saved_at DESC;"
```

## 宠物模式

1. 开机后让屏幕下方的传感器无遮挡约一秒。醒着时，宠物每隔约 2 到 5 秒眨一次眼。
2. 轻点脸。宠物会笑一下，并发出两声短音。
3. 拿起板子短促地来回晃动。宠物会露出晕眩脸，停止晃动约两秒后恢复。
4. 放着约 12 秒，等它闭眼。把手伸到屏幕下缘的传感器前并稍停，它会睁眼。

各页闲置约 30 秒后降到最低亮度。点一下屏幕或把手靠近下缘可恢复亮度。用于恢复亮度的第一次触摸只亮屏。录音和等待保存期间保持亮屏。待机时 Wi-Fi 仍保持连接，长时间不用时可以用侧边电源键关机。

接近和晃动的灵敏度使用初始值。串口监视器设为 `115200`，可查看传感器初始化、接近触发时的读数和晃动事件。
