# 简书 Y1 固件

当前源码版本 **1.0.11**。已发布的安装包、固件镜像和安卓 App 可在 [GitHub Releases](https://github.com/PengSlideLab1719/jianshuY1-PengSlideLab--firmware/releases/latest) 下载。

适用于简书 Y1 墨水屏阅读器的第三方固件，基于 ESP32-S3 和 Arduino-ESP32。此仓库包含固件源码、编译资源，以及固件内置的离线传书网页。

## 功能

- 从 SD 卡阅读 TXT、EPUB、CBZ、PDF 和 MOBI，管理书架、收藏和阅读进度，支持书籍插图和自定义字体。
- 本地阅读与微信读书使用独立书架。微信读书支持扫码登录、下载后离线阅读、试读标记和手动进度同步。
- 通过设备的 Wi-Fi 热点传书，管理字体、图库和录音。通过手机蓝牙配网、同步待办和拉取通知。
- 支持自定义锁屏和关机图片、录音和循环预录制。录音需要安装兼容的 PDM 麦克风。

CBZ 漫画页和本地 EPUB 的纯图片页会隐藏状态栏与页脚，按屏幕大小等比显示，不裁切。带正文或图注的 EPUB 页面维持原排版。

PDF 和 MOBI 可直接放入 SD 卡的 `/Books` 或通过传书网页和安卓 App 1.0.5 上传。首次打开时会在原书旁生成隐藏的阅读缓存，再次打开同一本书会复用缓存。阅读进度按原书保存。请为缓存和当前书的阅读文本留出 SD 卡空间。通过传书网页替换原书会更新缓存，直接换卡拷贝则按文件大小和修改时间识别更新。

- **PDF** 按页提取文字和插图并重排。单张扫描图构成的页面会全屏等比显示。书架使用第一页中的可读图片作为封面。JPEG 按块复制，常见的原始或 Flate 扫描图逐行解码并等比缩到 568 × 758 以内。PDF 单文件须小于 2 GiB，最多 5000 页。矢量排版、缺少字符映射的中日韩文字，以及 JPEG 2000、CCITT、JBIG2 扫描图等仍可能无法显示。
- **MOBI** 支持无 DRM 的 MOBI6 及含 MOBI6 正文的合订文件。正文按记录解压，插图按块读取。漫画扫描页全屏显示，书架优先使用书中指定的封面，其次使用正文首图。纯 KF8 请使用 EPUB。大图的可显示范围也取决于图片编码，例如 GIF 仍受解码器行宽限制。

## 网页安装

1. 下载并解压所需版本的 `Jianshu-Y1-<版本号>-InkFlasher-Installer.zip`。
2. 用 USB 数据线将已开机的简书 Y1 连接到电脑，用 Chrome 或 Edge 打开 `双击安装固件.html`。
3. 点击「连接并安装固件」，选择 Y1 的 USB 串口，等待写入和设备重启。

安装器兼容 InkFlasher 分区布局。识别到本项目固件时会保留设备设置并升级。从原厂或其他固件迁移时，会擦除内部闪存并全新安装。两种方式均保留 SD 卡文件。安装包内的安卓 App 为 1.0.5，需要 Android 10 或更高版本。

安装包还包含独立的离线漫画切割网页。解压后打开 `简书Y1漫画切割器-离线单文件版.html`，可将漫画切割并导出为 CBZ 或 EPUB，无需连接阅读器或上传文件。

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
