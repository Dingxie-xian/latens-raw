# Android 复跑

## 不带跟踪的性能测试

本轮同输入基准使用小米 13 的三个已有 RAW16 回放样本 `normal`、`portrait` 和 `extreme`，分辨率 4096×3072。原始输入在 `E:\flash\research\highlight-reconstruction\mobile-single-frame\fixtures`，每个目录使用 `frame.raw16` 与 `meta.txt`。输入文件 SHA-256 见 [测试样本清单](../evidence/v0.2.0/fixture-manifest.json)。`meta.txt` 保存 CFA、黑白电平、增益图、矩阵与 ISO。原始图像文件由工作区保管。

```powershell
$ndk = 'D:/android-sdk/ndk/28.2.13676358'
$cmake = 'D:/android-sdk/cmake/3.22.1/bin/cmake.exe'
$ninja = 'D:/android-sdk/cmake/3.22.1/bin/ninja.exe'
& $cmake -S bench -B out/replay -G Ninja "-DCMAKE_MAKE_PROGRAM=$ninja" "-DCMAKE_TOOLCHAIN_FILE=$ndk/build/cmake/android.toolchain.cmake" -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=29 -DCMAKE_BUILD_TYPE=Release
& $cmake --build out/replay --target fil_bench -j 8
```

`fil_bench` 直接链接 AAR 使用的 C++ 单帧处理源码。它预读输入和参数，随后从 `processSingleFrame` 开始计时，结束于交错 Float32 可用。进程启动、文件传输、RAW 文件读取、Camera2 等候、结果写盘、PNG/JPEG 和 M09 均在本指标边界外。操作系统与 Vulkan 驱动的缓存状态由设备管理。每个块首帧单列，排除前两帧后计算热态中位和线性插值 P90。A/B 次序在各块翻转，避免固定让其中一版先进或后进。

```powershell
$adb = 'D:/android-sdk/platform-tools/adb.exe'
$fixturePath = 'E:/flash/research/highlight-reconstruction/mobile-single-frame/fixtures'
python bench/measure.py 'v010=out/bin/v010' 'v020=out/replay/fil_bench' --adb $adb --serial '<device>' --fixtures $fixturePath --runs 12 --blocks 2 --output out/repro
```

路线编号 0 是 CPU，1 是 Vulkan 前段加 CPU RCD，4 是 Vulkan 到 RCD。路线 1 和 4 的色度降噪（S6）在 Vulkan 上运行（不可用时回退 CPU），镜头阴影与颜色变换（S7）并入其结束着色器在 GPU 上完成；CPU 路线仍在 CPU 执行 S7。`--parity` 对完整输出做字节数、饱和计数和 SHA-256 检查。`--no-shading` 和 `--no-highlights` 可跑各自关闭的合同。`fixtures.py` 生成跨 RCD 瓦片接缝的四种 CFA 图。`fil_bench numerics` 用有符号有限值、NaN、Inf 和奇数尾部对照标量与 SIMD。CMake `-DRAW_BENCH_SCALAR_CHROMA=ON` 仅将回放的色度应用阶段强制为标量。`--threads` 使用同样的 OpenMP 运行参数扫并行度，六路实验需用 `-DRAWPIPELINE_MAX_WORKERS=6` 重新构建。`--policy PASSIVE` 是实验会话的等待策略。`--rest-ms 0` 连续处理。

## 细分阶段与拍照入口

将 Git 标签的 `source` 或当前 `source` 和 `bench` 复制到 `out/<audit-copy>` 后运行 `python bench/instrument.py out/<audit-copy>`。只在独立审计目录加入 trace 片段，再构建。`capture_trace.py` 调用 Perfetto 官方 `record_android_trace` 与 `trace_processor`，用 [trace.sql](trace.sql) 导出阶段、进程 CPU、调用线程 off-CPU、CPU 核心分布及频率记录。分析和常规 A/B 分开运行。

`bench/live` 是简易的 Camera2 测试 APK。通过 `source/gradlew.bat -p bench/live assembleDebug -PprobeAar=<绝对 AAR 路径>` 构建。`live_replay.py` 从实际 `RawSingleCapture` 经 `RawPipeline.process` 获取 RGB，交叉核对传感器时间戳和中心行。它独立记录快门、处理调用、原生耗时和各阶段。这条路径会打开摄像头，完成后清理自己的安装并熄屏。

`fil_bench parity` 在设备上验证高光重建与完整 RGB 路线的 CPU/GPU 一致性。`bench/live` 的 probe 首次 shot 会额外打印一行 `DISPLAY`：调用 `LinearRgbImage.encodeSrgb8`，把中间一行与设备端 RawLens Basic 参考实现对比（无抖动路径应逐字节一致）。

`check_aar.py` 核对 AAR 的非原生条目、ARM64 动态符号和系统库依赖。`source/src/test/cpp` 是原生回归测试入口。`source/src/androidTest` 保留现有 Android 回归。固定版本和实测测试二进制的对应关系见 [实验版本清单](../artifacts/benchmark-variants.md)。
