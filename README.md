# 简书 Y1 固件

正式版 **1.0.9**。完整安装包、固件镜像和安卓 App 可在 [GitHub Releases](https://github.com/PengSlideLab1719/jianshuY1-PengSlideLab--firmware/releases/latest) 下载。

适用于简书 Y1 墨水屏阅读器的第三方固件，基于 ESP32-S3 和 Arduino-ESP32。此仓库包含固件源码、编译资源，以及固件内置的离线传书网页。

## 功能

- 从 SD 卡阅读 TXT、EPUB 和 CBZ，管理书架、收藏和阅读进度，支持书籍插图和自定义字体。
- 本地阅读与微信读书使用独立书架。微信读书支持扫码登录、下载后离线阅读、试读标记和手动进度同步。
- 通过设备的 Wi-Fi 热点传书，管理字体、图库和录音。通过手机蓝牙配网、同步待办和拉取通知。
- 支持自定义锁屏和关机图片、录音和循环预录制。录音需要安装兼容的 PDM 麦克风。

## 网页安装

1. 下载并解压 `Jianshu-Y1-1.0.9-InkFlasher-Installer.zip`。
2. 用 USB 数据线将已开机的简书 Y1 连接到电脑，用 Chrome 或 Edge 打开 `双击安装固件.html`。
3. 点击「连接并安装固件」，选择 Y1 的 USB 串口，等待写入和设备重启。

安装器兼容 InkFlasher 分区布局。识别到本项目固件时会保留设备设置并升级。从原厂或其他固件迁移时，会擦除内部闪存并全新安装。两种方式均保留 SD 卡文件。安装包内的安卓 App 为 1.0.4，需要 Android 10 或更高版本。

## 编译

安装 Python 3 和 [PlatformIO Core](https://docs.platformio.org/en/latest/core/installation/index.html)，在仓库根目录运行：

```sh
python -m pip install platformio
python -m platformio run -d firmware
```

编译产物是 `firmware/.pio/build/y1/firmware.bin`。首次构建时 PlatformIO 会下载 ESP32 工具链和 PNGdec。`firmware/embed.py` 在编译前生成压缩资源，并把 `web/` 中的网页打包进固件。`firmware/ble_reuse.py` 在构建目录创建 Arduino BLE 的局部副本，供连接重启时复用 GATT 对象。

## 刷写应用槽

以下命令适用于已经使用 `firmware/partitions.csv` 所示布局，且从 `app_a` 启动的简书 Y1。首次从其他固件迁移时，先备份整片 Flash 和 SD 卡，再确认设备分区和启动槽。应用镜像写入地址是 `0x10000`。

```sh
python -m pip install esptool==4.9.0
python -m esptool --chip esp32s3 --port COM7 --baud 921600 write_flash 0x10000 firmware/.pio/build/y1/firmware.bin
```

将 `COM7` 换成设备实际的 USB 串口。启动后可在 115200 波特率的串口中发送 `state`，查看固件版本和 SD 卡识别状态。

## 目录

- `firmware/src/` 和 `firmware/include/` 是固件源码和板级配置。
- `firmware/lib/` 是随源码分发的第三方代码。
- `firmware/assets/` 是字体、原始位图和固件内置资源。
- `web/` 是设备热点提供的传书页面和字体转换模块。

## 许可证

Copyright © 2026 Jinpeng Tang。项目使用 [GNU AGPL v3 或更新版本](LICENSE)。各第三方组件保留原许可证，详见 [第三方声明](THIRD_PARTY.md)。
