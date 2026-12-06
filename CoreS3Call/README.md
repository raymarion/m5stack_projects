# CoreS3 局域网视频通话原型

独立 Arduino 固件。手机和 CoreS3 在同一个 Wi‑Fi，手机浏览器输入板上通话码，CoreS3 点 **Accept** 后双方互传画面与声音。任一方挂断或手机失联，通话结束。网页、连接和媒体都由 CoreS3 处理，运行时无需 Mac 或云服务。

原型通过 HTTPS 交换低帧率 JPEG 和 16 kHz 单声道 PCM。板载 GC0308 采集 320×240，手机回传图像放在 CoreS3 屏幕上方，底部留作挂断。麦克风和扬声器使用同一组 I²S 时钟并行工作。当前还没有板端回声消除，首次测试把两端分开放，观察是否啸叫或听到回声。通话时没有录制或保存音视频的功能。

## 配置并编译

使用 M5Stack ESP32 板卡包 `3.2.6`、M5Unified `0.2.23`、M5GFX `0.2.32`。需要带 8 MB PSRAM 的 CoreS3。编译与刷写是两步，下面的命令只编译。

1. 将 `CallSettings.example.h` 复制为 `CallSettings.h`，填入 2.4 GHz Wi‑Fi。用路由器给 CoreS3 保留一个 LAN 地址。
2. 为这个 IP 生成本地证书，下方以 `192.168.4.123` 举例。手机只需要导入 `tls/phone-ca.cer`，私钥保留在开发机。IP 改变后用新地址重生成服务端证书，原 CA 可以继续使用。

```sh
cp CoreS3Call/CallSettings.example.h CoreS3Call/CallSettings.h
python3 CoreS3Call/configure_tls.py 192.168.4.123
arduino-cli compile \
  --library libraries/CoreS3AppMenu \
  --fqbn 'm5stack:esp32:m5stack_cores3:USBMode=hwcdc,CDCOnBoot=cdc' CoreS3Call
```

浏览器需要信任 HTTPS 证书才可以请求手机摄像头和麦克风。iPhone 手动装入 CA 后，还需在「设置 → 通用 → 关于本机 → 证书信任设置」打开该 CA 的完全信任。证书、私钥和 Wi‑Fi 凭据由本目录的 Git 忽略规则排除。 [Apple 证书信任说明](https://support.apple.com/102390) · [W3C 浏览器媒体接口](https://www.w3.org/TR/mediacapture-streams/#navigator-interface-extensions)

## 上板后核对

真机测试需刷入本原型的固件。屏幕显示 `https://板子地址` 后，用同网手机打开，输入 6 位通话码并允许摄像头、麦克风。板子点 **Accept** 后，同时验证双方画面、双方分别说话及同时说话。最后分别从两端挂断，以及关闭手机 Wi‑Fi 后检查板子是否结束通话。可靠帧率、音质、回声和不同手机的证书行为需通过实测确定。

板载引脚和寄存器配置依据 CoreS3 文档及 M5Unified 的 CoreS3 音频初始化。 [CoreS3 官方引脚图](https://docs.m5stack.com/en/core/CoreS3#pinmap) · [M5Unified](https://github.com/m5stack/M5Unified)
