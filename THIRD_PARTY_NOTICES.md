# Third-Party Notices / 第三方组件声明

ChartNav Web 静态或随包分发以下第三方组件（Windows x64 构建）：

| 组件 | 版本 | 许可证 | 用途 |
| --- | --- | --- | --- |
| [cpp-httplib](https://github.com/yhirose/cpp-httplib) | 0.67.0 | MIT | HTTP/HTTPS 服务器、SSE、静态文件 |
| [nlohmann/json](https://github.com/nlohmann/json) | 3.12.0 | MIT | `config.json`、`chartmeta.json` 等读写 |
| [Mbed TLS](https://github.com/Mbed-TLS/mbedtls) | 3.6.4 | Apache-2.0（或 GPL-2.0-or-later，本项目按 Apache-2.0 使用） | HTTPS 后端、本机 CA 与服务器证书生成、SHA-256 指纹 |
| [PDFium](https://pdfium.googlesource.com/pdfium/) | 随 `third_party/pdfium` 提供 | BSD-3-Clause | PDF 航图渲染 |
| [X-Plane SDK](https://developer.x-plane.com/sdk/) | 3.0.1（XPLM 200–301） | MIT（见 `third_party/xplane-sdk/license.txt`） | X-Plane 插件接口 |
| [Leaflet](https://leafletjs.com/) | 1.9.4 | BSD-2-Clause | 机场地图与巡航地图（`web/vendor/leaflet`） |

完整许可证文本位于相应 `third_party/<组件>/` 目录，或组件源码头部的 SPDX 标识。

## 在线服务

- 巡航地图瓦片来自 **高德地图**（`web/js/maps.js` 中的 `webrd` 瓦片服务），仅在用户浏览器中按需请求，
  不随本软件分发。使用本软件时请同时遵守高德开放平台的在线服务条款；版权归高德公司所有。

## 证书

ChartNav Web 在首次启动时由 Mbed TLS 在本机生成一个专用本地 CA（`Data/certs/ca.crt`/`ca.key`）及服务器
证书。它们仅用于本机局域网 HTTPS，不由任何公共 CA 签发，也不应分发给其他设备以外的用途。私钥始终保存在
用户自己的电脑上。

---

# 原 ChartNavGround 说明

本项目由 ChartNavGround 迁移而来，保留了其核心航图分类、校准与机场数据解析逻辑，原始版权与许可见
`LICENSE`。