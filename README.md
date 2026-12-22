# RAW Pipeline v0.2.0

Android Camera2 单帧 RAW_SENSOR 到场景线性 RGB 的独立 ARM64 库。v0.2.0 优化的是执行方式。处理顺序为逐帧校准、FILCamera 高光重建、RCD、rawr 色度降噪、可选镜头阴影和白平衡／DNG 风格色彩校准。

- [总报告](REPORT.md) 给出可读的同设备 A/B、主要收益和局限。
- [验收记录](VALIDATION.md) 给出包校验、AAR 入口、同输入逐位验证和回退依据。
- [v0.2.0 Android ARM64 AAR](artifacts/rawpipeline-v0.2.0-release.aar) 是发布用文件。原始 v0.1.0 AAR 仍可按历史版本取用。
- [详细基准与剖析](reports/基准与性能剖析.md) · [单项优化与内存](reports/单项优化与内存.md) · [执行架构与异构可行性](reports/执行架构与异构可行性.md) · [画质与数值验证](reports/画质与数值验证.md)
- [测试复跑说明](bench/README.md) · [接口与历史原工程说明](source/README.md) · [第三方来源和许可证](source/THIRD_PARTY_LICENSES.md)

## 接入

Android 10 及以上，ARM64，Camera2 蓝本为 Bayer RAW_SENSOR。由 `RawSingleCapture` 配对 RAW 与拍摄元数据，或由宿主提供同帧 `RawSensorFrame` 和 `CameraCharacteristics`。采集回调中保持 Camera2 `Image` 打开，直至同步 `RawPipeline.process(...)` 返回。

```kotlin
val options = SingleRawOptions()
RawPipeline.process(capture, options).use { image ->
    val row = java.nio.FloatBuffer.allocate(image.width * 3)
    image.copyRowsTo(row, firstRow = 0, rowCount = 1)
    // Use image.workingColorSpace and the raw geometry for downstream processing.
}
```

`LinearRgbImage` 独立持有原生内存，使用完关闭。输出为传感器方向的交错 Float32 RGB（高光重建使用从 `0.95 × clip` 到 0.987 clip 点的软权重过渡）。`encodeSrgb8(DisplayTransformOptions)` 可选地把结果编码为 8-bit sRGB（RawLens Basic / Photographic neutral 显示变换；已有 Vulkan 上下文时用 GPU 计算着色器，否则回退 CPU 实现）；曝光增益可由 `meterExposure(ExposureMeterOptions)` 从线性图统计给出（几何平均亮度落到中灰目标，提亮受 p95/p99.5 相对中灰的 EV 预算约束，护栏不压暗画面），也可由调用方直接指定，旋转、EXIF、JPEG 编码与文件保存由宿主完成。默认用 CameraCharacteristics 的 DNG 风格颜色标定配合本帧 as-shot neutral 解析出线性 sRGB，相机不提供标定或 neutral 时回退到 Camera2 白平衡和色彩矩阵（`SingleRawOptions(colorTransformSource = ColorTransformSource.CAMERA2_HAL)` 可强制走 Camera2 路线做 A/B）；也可传入显式 `CameraColorTransform`。为下游保留负值和超过 1.0 的线性值。`copyRowsTo` 会向调用方的缓冲复制指定行。宿主不需要整图时可以按行读取。

`AUTO` 在支持的设备上用 Vulkan 完成 RAW 前处理、FIL 高光重建与 rawr 色度降噪（RGB 域镜头阴影与线性色彩矩阵在同一 Vulkan 提交的降噪结束着色器里一并完成），由 CPU 执行 RCD。色度降噪由 `SENSOR_NOISE_PROFILE` 驱动，相机未报告噪声曲线时跳过。`CPU`、`VULKAN_RAW`、`VULKAN` 仍是显式可选路线，实际结果从 `developmentBackend` 查询。`highlightReconstruction` 和 `lensShadingCorrection` 可各自关闭。`SingleRawTimings.prepareMs` 在 S1/S2 融合边界计时。GPU 路线的着色器用 GPU 时间戳，`transferMs` 包含主机侧准备与读回开销。供核验的细分栅栏、内存分配和 S0/S8 轨迹在测试目录。

## 构建

已验证 JDK 21、Android SDK 36、NDK 28.2.13676358、CMake 3.22.1。在 `source` 设置 Android SDK，执行以下命令。

```powershell
.\gradlew.bat assembleRelease
```

输出 `source/build/outputs/aar/rawpipeline-release.aar`。发布 AAR 使用一个 NDK 静态 OpenMP 运行时，单帧 4 路上限，小于 65,536 个像素或在已有 OpenMP 并行区内调用时使用 1 路。需要在已有 OpenMP 运行时的宿主试验时，可从同一份代码构建串行版。

```powershell
.\gradlew.bat assembleRelease -PrawPipelineOpenMp=OFF
```

原生实验可用 `-PrawPipelineMaxWorkers=1` 至 `6` 设定构建上限。线程数取运行环境允许的更小值。这个设置不改 Android 调用签名。根目录 Git 标签 `v0.1.0` 指向可回退版本，项目主应用的 RAW 版本按自己的接入约定选择。
