# ChartNav Web 1.1.1

ChartNav Web 是 ChartNavGround 的浏览器版本：X-Plane 11（11.20+）与 X-Plane 12 插件只通过本机回环 UDP
发送飞行数据，独立的 ChartNav Web 外部服务器负责网页、航图、机场数据与 HTTPS；手机、平板或电脑用浏览器
即可查看航图、机场地图与巡航地图，不再占用模拟器屏幕。

## 下载与安装

- 发行包：<https://github.com/hwjk/ChartNavWeb/releases>（下载最新发行版）
- 发布包不附带任何第三方航图、用户校准、证书或日志。首次使用时把航图按 `Charts\<ICAO>\` 放入，
  例如 `Charts\ZSPD\`。
- 解压后把整个 `ChartNav Web` 文件夹复制到 `X-Plane 12\Resources\plugins\`（X-Plane 11 同理），
  也可以解压到任意目录独立运行外部服务器。
- 详细安装、手机访问、航图命名与滑行图校准步骤见 [使用教程.md](使用教程.md)；
  完整功能与配置说明见 [操作手册.md](操作手册.md)，版本变化见 [CHANGELOG.md](CHANGELOG.md)。

- 航图浏览：按机场/分类（滑行图、离场程序、进场程序、进近程序、机场平面图、其他）浏览，同一目录的多张滑行图共享一次校准。
- 启动自检：打开页面即检查航图目录；一张航图也没有时提示添加并暂时禁止访问，放入航图后自动恢复；
  未能识别的文件（格式不支持、无法识别 ICAO）会在“系统状态”中逐个列出。
- 自动切换：按飞行阶段自动切换机场与航图分类（地面→滑行图，离场→离场程序，进近→进近程序）；
  顶部分类按钮仍可随时手动切换。
- 自动适配与校准：只有滑行图（Taxi）做地理校准并在图上叠加飞机，同一目录共享一次校准；机场平面图与
  程序图打开时自动适配窗口（全图居中），不继承滑行图校准。程序图通常标注 NOT TO SCALE，因此不叠加飞机位置。
- 滑行道校准：点选若干已知点即可完成，同一文件夹的其余滑行图自动复用；校准会精确穿过每个参考点
  （包括“用飞机当前位置”），飞机标记就落在点选处；示意性滑行图也能平滑贴合。算法与存储格式和 ChartNavGround
  完全一致（`Data/chartmeta.json`），旧校准可直接沿用，坐标按 WGS-84 精确投影。
- 机场地图：内置机场图，显示跑道、滑行道、停机位与本机实时位置；跑道端与滑行道名称直接标注在图上，
  随缩放自动避让。
- 巡航地图：高德在线瓦片，只需飞机位置，无需航图数据；顶部“航图 / 机场 / 巡航”标签随时切换（电脑与手机相同）。
- 进程分工：`win.xpl` 只采样飞机位置、航向、地速、FMS 目的机场并通过 `127.0.0.1` 的 UDP 发送；
  `tools\chartnav_serve.exe` 是独立的外部网页服务器，接收遥测并托管网页、航图渲染与 HTTPS。
  插件不托管网页、不启动任何程序、不打开浏览器、没有模拟器菜单。
- 外部快捷入口：双击 `tools\Open-ChartNav.vbs` 会自动探测端口；服务器未运行时先启动它，再打开本机页面。
  运行一次 `tools\Create-ChartNavShortcut.cmd` 会在桌面生成真正的 `ChartNav Web.lnk`，可用 `Ctrl+Alt+C` 全局打开。
- 中英双语界面，默认中文；深色 ChartFox 风格 UI。
- 局域网 HTTPS 与免证书 HTTP：默认同时监听 HTTPS（8443，自签本机 CA，手机装一次 CA 即可无警告）与
  HTTP（8091，完整应用，不需要任何证书）。Windows 防火墙保持开启，配套脚本只放行本地子网端口。

## 目录结构

```
ChartNavWeb/
  src/core/       航图库、校准、apt.dat、几何等核心代码
  src/server/     HTTP/HTTPS 服务、航图渲染、遥测、TLS 证书
  src/plugin/     X-Plane 通讯插件（XPLM 3.0.1，X-Plane 11.20+/12 通用，只发送遥测）
  src/demo/       外部网页服务器 chartnav_serve（真实/仅浏览 + 显式演示模式）
  web/            单页应用（无构建步骤，外部服务器直接托管）
  tools/          防火墙放行/撤销脚本
  third_party/    cpp-httplib、nlohmann/json、Mbed TLS、PDFium、X-Plane SDK
  README.md / 使用教程.md / 操作手册.md / CHANGELOG.md
```

## 构建（Visual Studio 2026）

要求：Visual Studio 2026（MSVC 19.51，含“使用 C++ 的桌面开发”）、CMake 3.24 及以上。

```bat
cd /d <ChartNavWeb 仓库目录>
cmake -S . -B build-vs -G "Visual Studio 18 2026" -A x64
cmake --build build-vs --config Release
```

产物：

- `build-vs\Release\win.xpl` — X-Plane 通讯插件（只发送遥测）
- `build-vs\Release\chartnav_serve.exe` — 外部网页服务器（真实模式与演示模式）
- `build-vs\Release\chartnav_tests.exe` — 无界面测试

运行测试：

```bat
build-vs\Release\chartnav_tests.exe
```

生成可分发的插件包（`dist\ChartNav Web\`，整个文件夹复制到 `Resources\plugins\`）：

```bat
cmake --install build-vs --config Release --prefix dist
```

## 运行外部服务器

插件包内运行 `tools\chartnav_serve.exe`（或双击 `tools\Open-ChartNav.vbs`，它会自动启动服务器并打开页面）。
程序位于 `Resources\plugins\ChartNav Web\tools\` 时会从自身位置找到 X-Plane 安装目录，读取同一插件目录下的
`Charts/`、`Data/`、`web/`；UDP 遥测端口从 `Data/config.json` 的 `ipc_port` 读取（默认 9555）。

把包解压到任意目录（例如 `E:\ChartNavWeb`）也可以直接启动：服务器仍读取该目录的 `Charts/`、`Data/`、`web/`。
服务器会依次从插件目录相对位置、正在运行的 X-Plane 进程、Steam 库和常见安装目录自动定位 X-Plane，
读取其 `apt.dat` 提供机场地图和滑行道校准参考点（跑道端、机位等）；飞机位置仍由插件遥测提供。
都找不到时按“仅浏览航图”运行，航图正常显示，飞机状态保持未连接，机场地图与滑行道校准参考不可用；
还没设置起降机场时，页面会自动显示第一座有航图的机场，点顶部可再设置。需要指定安装位置时用
`--xplane <X-Plane 目录>`。

- 服务器与 X-Plane 的启动顺序无关：先开服务器后开模拟器，或先开模拟器后开服务器都可以。
- 关闭服务器控制台窗口（标题 “ChartNav Web Server”）即停止网页服务；按 `Ctrl+Alt+C` 会重新启动。
- 服务器进程独立于插件；重启服务器不需要重启 X-Plane，插件会继续发送遥测。

需要内置演示机场与模拟飞行时，显式加 `--demo`（演示模式不使用包内 `Charts/`）：

```bat
build-vs\Release\chartnav_serve.exe --demo --port 8095
```

浏览器打开 `http://127.0.0.1:8095/` 即为完整界面（回环地址走 HTTP，无需证书）；同一 Wi-Fi 下的手机
打开日志里给出的 `https://<局域网IP>:8443/`（首次安装一次 CA），或直接打开 `http://<局域网IP>:8095/`
免证书使用（见操作手册）。不加 `--demo` 时始终是真实模式；找不到 X-Plane 就只浏览本包航图。

## 网络与安全

外部服务器同时监听两个端口（插件只使用本机 UDP 遥测端口，不监听任何 TCP 端口）：

| 端口 | 协议 | 范围 | 用途 |
| --- | --- | --- | --- |
| 8443（`https_port`） | HTTPS | 局域网 | 完整应用，自签本地 CA，推荐 |
| 8091（`port`） | HTTP | 仅本机回环 | 完整应用，无需证书 |
| 8091 | HTTP | 局域网 | 完整应用，无需证书；`http_local_only: true` 时只提供入门页、`/chartnav-ca.crt`、`/api/security`，其余 302 到 HTTPS |

- 首次启动在 `Data/certs/` 生成 `ca.crt`/`ca.key`（有效期 10 年，复用），并在每次启动时重签包含
  当前局域网 IPv4、主机名、`localhost`、`127.0.0.1` 的 `server.crt`（SAN）。
- `ca.crt` 可通过 `https://<IP>:8443/chartnav-ca.crt` 或 `http://<IP>:8091/chartnav-ca.crt` 下载。
- `/api/security` 返回 HTTPS/HTTP 状态、局域网 HTTP 地址、CA/叶证书 SHA-256 指纹、SAN 列表、防火墙端口，
  网页“手机访问”弹窗直接读取。
- 不想安装证书时直接使用 HTTP 地址即可，功能与 HTTPS 相同（局域网内不加密）；把 `https` 设为 `false`
  则只保留 HTTP。
- 不要求关闭 Windows 防火墙。双击 `tools\Enable-ChartNavFirewall.cmd` 会请求管理员权限，只新增
  “专用/域 + 本地子网 + TCP 8443/8091”的入站规则；`Disable-ChartNavFirewall.cmd` 撤销。

`Data/config.json` 键（首次启动自动写入）：

| 键 | 默认 | 说明 |
| --- | --- | --- |
| `port` | 8091 | HTTP 端口（默认局域网也提供完整应用） |
| `https` | true | 是否启用 HTTPS 局域网服务（设为 false 则只用免证书 HTTP） |
| `https_port` | 8443 | HTTPS 端口 |
| `ipc_port` | 9555 | 插件 → 外部服务器的本机 UDP 遥测端口（两边读取同一配置） |
| `http_local_only` | false | 为 true 时局域网 HTTP 只提供入门页/CA，其余跳转 HTTPS |
| `bind` | 0.0.0.0 | 绑定地址 |
| `chart_cache_mb` | 96 | 航图渲染缓存（16–512） |
| `max_chart_width` | 3000 | 航图渲染最大宽度（1024–4096） |

端口被占用时自动尝试相邻端口；实际地址以日志与网页“安全”弹窗为准。

## 数据与配置

- `Charts/` — 航图目录，目录名即机场 ICAO。
- `Data/` — `config.json`、`chartmeta.json`（分类与校准，与 ChartNavGround 格式相同）、
  `apt-cache.bin`（apt.dat 索引缓存）、`certs/`（HTTPS 证书）、`chartnav-serve.log`（外部服务器日志）、
  `ChartNavGround.log`（插件遥测日志）。
- `tools/` — 外部服务器 `chartnav_serve.exe`、`pdfium.dll`（PDF 航图渲染）与快捷入口/防火墙脚本。
- X-Plane 插件以 `.xpl` 所在目录的上一级为插件根；外部服务器以自身所在的 `tools` 目录上一级为插件根。
  `Charts/`、`Data/`、`web/` 均相对该根解析，因此 `64` 改名 `win_x64` 也可用。

## 文档

- [使用教程.md](使用教程.md) — 从安装到首次校准、自动切换与手机访问的逐步教程。
- [操作手册.md](操作手册.md) — 完整功能、网络、安全与常见问题。
- [CHANGELOG.md](CHANGELOG.md) — 版本记录与 1.1.1 验证结果。

第三方组件与许可证见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。