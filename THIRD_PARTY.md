# 第三方声明

- `firmware/lib/BookImport/` 的 PDF、MOBI、ZIP 和 PNG 处理代码来自 [CrossPoint Reader 的 PDF/MOBI 导入实现](https://github.com/mr-tbot/crosspoint-reader/tree/f5856a02e079cbf72112041a1c021d2bf7eac553/lib)，使用 MIT 许可证（见该目录的 `LICENSE`）。Y1 使用项目已有的 miniz、SD 文件接口和 EPUB 阅读器。

- `firmware/lib/CrossMuxImage/` 和 `firmware/lib/CrossMuxProgress/` 包含来自 CrossMux 的图像转换和微信读书进度解析代码。各目录内的 `LICENSE` 保留 MIT 授权和版权声明。图像代码来源版本及 Y1 适配说明见 `firmware/lib/CrossMuxImage/UPSTREAM.txt`。
- `firmware/lib/JPEGDEC/` 和 `firmware/lib/AnimatedGIF/` 来自 Larry Bank 和 BitBank Software，使用 Apache License 2.0。JPEGDEC 的来源版本和 CrossMux 补丁见其目录内的 `UPSTREAM.txt`。PNGdec 1.1.6 由 PlatformIO 按 `firmware/platformio.ini` 下载，同样使用 Apache License 2.0。
- `firmware/lib/LowZag/` 使用 MIT。`firmware/lib/miniz/` 保留随附的许可证。`firmware/include/stb_image.h` 和 `firmware/include/stb_truetype.h` 保留文件末尾的双许可条款。
- Arduino-ESP32、ESP-IDF 和工具链由 PlatformIO 提供。构建对 BLE 的适配在 `firmware/ble_reuse.py` 和 `firmware/src/ble_reuse.cpp` 中。
- ArduinoJson 7.4.2 由 PlatformIO 提供，使用 MIT 许可证，版权归 Benoit Blanchon。许可证见 `firmware/licenses/ArduinoJson-MIT.txt`。
- `firmware/src/fanqie_app_api.cpp` 的番茄 App reading 协议（设备注册、registerkey、batch_full、四神签名及正文解密）改写自 [fanqie.koplugin](https://github.com/hesan1232/fanqie.koplugin) 的 GPL-3.0-only 实现，版权归月读（AnkioTomas/moon）contributors；适用许可证见 `firmware/licenses/fanqie.koplugin-GPL-3.0.txt`。
- `firmware/src/fanqie_text.cpp` 的网页字体字形映射来自 [fanqie.koplugin 的 content.lua](https://github.com/hesan1232/fanqie.koplugin/blob/main/fanqie/content.lua)，使用 GPL-3.0-only，许可证见 `firmware/licenses/fanqie.koplugin-GPL-3.0.txt`；与 AGPL v3 代码的组合按两份许可证的第 13 条分发。
- `firmware/assets/unifont.bin` 从同目录的 GNU Unifont 16.0.04 HEX 文件生成。授权见 `Unifont-LICENSE.txt`，生成脚本为 `make-font.py`。
- `firmware/assets/noto_sc.otf` 是 Noto Sans CJK SC 的字形子集。授权见 `NotoSansCJK-LICENSE.txt`，生成脚本为 `subset-noto.py`。输入为 Noto Sans CJK Regular 的 TTC 字体集。
- `firmware/assets/gbk.bin` 是用 Python 的 GBK 编解码器生成的映射表，脚本为 `make-gbk.py`。

- libwebp 1.6.0 (Google), BSD-3-Clause. Decoder sources, COPYING and PATENTS in `firmware/lib/Y1WebP`.
- NanoSVG (Mikko Mononen), zlib license. Headers and license in `firmware/lib/CrossMuxImage/src/nanosvg`.
- JSZip (including pako), MIT license. Offline EPUB image conversion. See `web/epub/JSZip-LICENSE.txt`.
- libspng 0.7.4 (Randy), BSD-2-Clause. Scanline PNG decoding. License in `firmware/lib/Y1Spng/LICENSE`.
