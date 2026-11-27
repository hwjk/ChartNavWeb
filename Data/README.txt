本目录由 ChartNav Web 在运行时使用：

  config.json     端口、HTTPS、插件遥测端口（ipc_port）等设置（首次启动自动生成）
  chartmeta.json  航图分类与滑行图校准（与 ChartNavGround 格式相同，可直接沿用旧文件）
  certs\          HTTPS 本地 CA 与服务器证书；删除后下次启动重新生成
  chartnav-serve.log  外部网页服务器日志
  ChartNavGround.log  X-Plane 通讯插件日志
  apt-cache.bin   apt.dat 机场索引缓存（可安全删除，下次启动重建）

请勿手动编辑 certs\ 下的文件；手机信任证书后若删除 certs\，需要重新在手机上安装 CA。