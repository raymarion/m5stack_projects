# CoreS3 应用目录

应用目录有「桌宠 / 语音待办」和「视频通话」两个入口。点选后，CoreS3 重启进入对应应用。桌宠底部有 `PET`、`VOICE` 和离线复读机 `REPEAT`，左上角的 `Menu` 回到应用目录。录音、复读播放、上传以及有待重试录音时，先处理完再返回。视频通话在待机页底部显示 `Menu`，挂断或拒接后可返回。

## 编译

在仓库根目录执行下面的命令。使用 M5Stack ESP32 板卡包 `3.2.6`、M5Unified `0.2.23` 和 M5GFX `0.2.32`。

```sh
(
  set -e
  fqbn='m5stack:esp32:m5stack_cores3:USBMode=hwcdc,CDCOnBoot=cdc'
  for sketch in CoreS3Launcher DeskPet CoreS3Call; do
    arduino-cli compile --fqbn "$fqbn" --library libraries/CoreS3AppMenu "$sketch"
  done
)
```

## 启动分区约定

部署使用 [multiboot.csv](multiboot.csv)。三个应用各用 2 MiB，NVS、OTA 选择数据、FFat 和 coredump 保留原有地址和大小。编译仍使用板卡包默认分区。视频通话的 Wi-Fi 和 TLS 本地配置继续放在 `CoreS3Call`。

| 固件 | 分区标签 | 分区类型 | 写入地址 |
| --- | --- | --- | --- |
| 应用目录 | `app_menu` | `app/factory` | `0x410000` |
| 桌宠 / 语音待办 | `deskpet` | `app/ota_0` | `0x10000` |
| 视频通话 | `video_call` | `app/ota_1` | `0x210000` |

迁移前备份完整闪存。将分区表转换为二进制后写入 `0x8000`，各应用使用独立的 `.ino.bin`。清空 `otadata` 让首次开机进入应用目录。应用之间可以通过菜单切换，普通重启保留上次选中的应用。

应用里只在检测到菜单分区时显示 `Menu`。切换前由 ESP-IDF 校验目标固件。分区找不到或固件校验失败时，界面显示错误，当前应用继续运行。多应用布局部署后，按分区更新应用固件，避免普通 Arduino 上传覆盖分区表。
