# 原生终端

* 监控
* 会议

## 美颜算法

* 基础肤质
  * 磨皮：双边滤波、引导滤波
  * 美白
* 五官重塑
  * 瘦脸
  * 大眼
* 光影
  * LUT
  * 亮度、对比、饱和

## WebRTC

```
git clone https://chromium.googlesource.com/chromium/tools/depot_tools.git
cd depot_tools

$env:DEPOT_TOOLS_WIN_TOOLCHAIN="0"

fetch.bat --nohooks webrtc
cd src
git checkout -b m140 refs/remotes/branch-heads/7339
../gclient.bat sync

../gn.bat gen out/release-win-x64 --args='use_rtti=true is_debug=false is_clang=true rtc_use_h264=true use_custom_libcxx=false rtc_include_tests=false rtc_build_examples=false is_component_build=false treat_warnings_as_errors=false proprietary_codecs=true'

../ninja.bat -C out/release-win-x64 webrtc

robocopy . ../sdk_include *.h /s
```