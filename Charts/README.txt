把航图放在本目录，目录名使用机场 ICAO 代码，例如：

  Charts\ZBAD\ZBAD_APRON.pdf
  Charts\ZBAD\ZBAD_TAXI1.pdf
  Charts\ZBAD\ZBAD_SID_01.pdf
  Charts\ZBAA\...

支持 PDF（由外部服务器 tools\pdfium.dll 渲染）、PNG、JPG、BMP、TIF/TIFF。其他格式（如 WebP、GIF、SVG）请在放入前转换。

分类按文件名关键字自动识别（TAXI/GROUND/APRON/滑行/停机 → 滑行图，SID/DEP/离场 → 离场程序，
STAR/ARR/进场 → 进场程序，APP/IAP/进近 → 进近程序，AIRPORT/APD/ADM/机场 → 机场平面图，
其余 → 其他），也可在网页中手动调整。校准信息保存在 Data\chartmeta.json（与 ChartNavGround 相同）。

无需手动刷新：外部网页服务器启动时会自检本目录，放入或修改文件后会自动检测并显示；一张航图也没有时
网页会提示添加。未能识别的文件可在网页 ☰ → “系统状态”中查看原因。