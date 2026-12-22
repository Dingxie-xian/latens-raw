# Camera2 RAW 影像管线

**v0.2.0 接入**。当前的构建选项和使用方法见 [版本说明](../README.md)，实测与边界见 [总报告](../REPORT.md)。本页其余测速和目录指原工程的历史资料。

当前单帧入口处理一张正常曝光的 `RAW_SENSOR`，输出给后续算法使用的线性 RGB。顺序如下。

```text
Camera2 单张 RAW_SENSOR
  → RAW16 解包、CFA/裁切、动态黑白电平、饱和计数
  → FILCamera 单帧高光重建（浮点 Bayer）
  → RCD 去马赛克
  → rawr 色度降噪（传感器噪声曲线驱动，仅改颜色不改明暗）
  → 镜头阴影校正（可关闭；在去噪之后乘到相机 RGB）
  → 白平衡及 DNG 风格色彩校准 → 线性 RGB float32
```

FILCamera 在临时白平衡后的 Bayer 上使用未剪切通道和附近样本估计高光，随后除回增益。镜头增益在 RCD 和色度降噪之后才乘到 RGB 上：降噪的噪声模型按未乘增益的传感器值定义，镜头阴影位置因此后移。结果保留大于 1 的数值，在最终颜色变换后也可包含负值。单张 RAW 中三色都已剪切的细节仍缺少原始测量。

### 单帧接入

1. 用目标相机的 `CameraCharacteristics` 和支持的 `RAW_SENSOR` 尺寸创建 `RawSingleCapture`，把 `surface` 加到相机会话。
2. 把该相机已稳定测光的取景 `TotalCaptureResult` 传给 `capture`。模块只提交一次静态 RAW 拍摄，按传感器时间戳匹配图像和元数据。
3. 在回调里同步调用 `RawPipeline.process(capture)`。回调返回时归还相机图像。返回的 `LinearRgbImage` 独立持有结果，读完后关闭。

```kotlin
capture.capture(session, previewResult, workerExecutor) { result ->
    result.mapCatching { frame ->
        RawPipeline.process(frame, SingleRawOptions(lensShadingCorrection = true))
    }.onFailure(::showCaptureError).onSuccess { rgb ->
        rgb.use { consumeLinearImage(it) }
    }
}
```

已有 Camera2 采集逻辑可以直接使用 `RawPipeline.process(frame, characteristics, options)`，在调用期间保持 `frame.image` 打开。默认用 `CameraCharacteristics` 里的 DNG 风格颜色标定（`SENSOR_COLOR_TRANSFORM1/2`、`SENSOR_FORWARD_MATRIX1/2`、`SENSOR_CALIBRATION_TRANSFORM1/2`、`SENSOR_REFERENCE_ILLUMINANT1/2`）配合本帧 `SENSOR_NEUTRAL_COLOR_POINT` 解析色彩变换，输出线性 sRGB；相机不提供可用标定时回退到帧的 Camera2 增益与色彩矩阵。`SingleRawOptions(colorTransformSource = ColorTransformSource.CAMERA2_HAL)` 可强制走 Camera2 as-shot 路线做 A/B。相机发布了占位 ForwardMatrix 时，设置 `RawPipeline.cameraManager` 可从同传感器相机借用标定。显式传入 `CameraColorTransform` 时优先使用它。`highlightReconstruction = false` 可用同一张 RAW 做对照。高光重建使用软权重：`0.95 × clip` 到 0.987 clip 点线性过渡，clip 点及以上与原 opposed 一致。`SingleRawTimings` 提供各段耗时，负的 Vulkan 阶段耗时表示设备未提供该计时。`LinearRgbImage.developmentBackend` 标明实际路线。`LinearRgbImage.encodeSrgb8(DisplayTransformOptions)` 可选地把线性结果按 RawLens Basic / Photographic neutral 编码为传感器方向的 8-bit sRGB（已有 Vulkan 上下文时由 `display_encode.comp` 在 GPU 上完成，否则回退 CPU 实现）；线性曝光增益可由 `LinearRgbImage.meterExposure(ExposureMeterOptions)` 从线性图统计给出（几何平均亮度落到中灰目标，提亮受 p95/p99.5 相对中灰的 EV 预算约束，护栏不压暗画面），也可由调用方直接指定。不包含旋转、EXIF 或 JPEG 编码。

| 后端 | 前处理、FILCamera | RCD | 色度降噪 |
| --- | --- | --- | --- |
| `CPU` | CPU，ARM64 紧邻样本用向量指令解包 | CPU | CPU |
| `VULKAN_RAW` | Vulkan | CPU，映射支持 CPU 缓存时直接读 GPU 的 Bayer | Vulkan |
| `VULKAN` | Vulkan | Vulkan | Vulkan |
| `AUTO`（单帧默认） | 优先 `VULKAN_RAW`，该路径不可用时走 CPU | CPU | Vulkan |

在支持 Camera2 RAW 的 Android 10+ ARM64 设备上可使用 CPU。Vulkan 路线检查计算、存储和分配限制。Vulkan 前处理与重建在同一次提交内执行，缓冲区和管线可以在连续拍摄间复用。Vulkan 路线的色度降噪在共享 Vulkan 上下文里由计算着色器完成，RGB 域镜头阴影校正与线性色彩矩阵在其结束着色器里一并应用；设备不支持该管线或执行失败时回退到 CPU 移植（并在 CPU 上完成镜头阴影与颜色变换）。

色度降噪在 Vulkan 路线上是 rawr 算法的 GPU 移植（`vulkan/shaders/chroma_*.comp`、`vulkan/shaders/chroma_common.glsl` 与 `vulkan/chroma_pipeline.cpp`）：与 rawr 原始实现一样使用计算着色器，数据放在存储缓冲里，并按设备单缓冲上限把全分辨率 RGB 拆成两条行带。CPU 路线上保留同一算法的 CPU 参考实现（`chroma_denoise.cpp`），也用于回退和数值对照。两条路径都保留 rawr 的半分辨率六尺度结构，只改色度不改亮度，保留真实颜色和黑电平裁剪修正，并关闭了 rawr 默认丢弃中粗色度带的粗带阈值。噪声曲线缺失或无效时该阶段直接跳过。

小米 13 上的快门实测、相同 RAW 回放及优化前后对照见 [单帧管线真机测速](docs/FILCamera-单帧管线真机测速.md)。

### 历史双帧入口

独立 Android 库中保留双帧对照接口。`RawBurstCapture` 使用固定 ISO 采集 **0 EV 和 −0.7 EV**。调用方也可以向 BurstMerge 传入同一相机、相同 ISO 和光学设置、实际曝光时间不同的两帧。

- `RawPipeline.processBurstMerge()` 以短曝光为参考，将两帧 RAW 分成四个 Bayer 位置，经 Standard 局部配准和 Spatial 鲁棒融合后，使用参考帧的镜头增益并做一次 CPU RCD。色度降噪和色彩变换沿用现有实现。
- `RawPipeline.mergeBayer()` 返回独立持有的 `FloatBayerRaw`，提供裁切后的 CFA、参考曝光、ISO、配准和融合诊断。行内为紧密排列的浮点样本，零是黑电平，1 是短曝光的标称白电平。结果可含负数或大于 1 的值，相机图像用完即可关闭。
- `RawPipeline.process()` 提供旧 CalibRaw RGB 路径，用于对照和回退。两帧分别解包、校正、去马赛克，接着用 CalibRaw 合成。默认去马赛克同样使用 RCD。

下面的表格描述既有 CalibRaw 路径的各环节。

| 环节 | 模块行为 |
| --- | --- |
| Camera2 采集 | 两帧用一次 `captureBurst` 提交。ISO 固定为能容纳两档曝光且最接近测光结果的共同值。图像与元数据按传感器时间戳配对，检查实际 EV 差。 |
| RAW 解包及几何 | 直接读 `Image.Plane` 中的 RAW16，按行步幅和像素步幅解包。根据有效区偏移确定 RGGB、GRBG、GBRG、BGGR 的相位。 |
| 黑白电平与饱和 | 逐帧优先读取动态黑白电平，缺项时各自使用 CameraCharacteristics 中的固定值。根据增益前的 RAW 值标记饱和。HDR 使用每个像素周围 7 × 7 的最高归一值。 |
| 镜头阴影校正 | 默认打开。单帧路径先把未乘增益的相机 RGB 送去色度降噪，之后才按有效传感器坐标对 Camera2 增益表做双线性插值，把 R、偶数行 G、奇数行 G、B 的增益乘到 RGB（G 取两路平均）。Vulkan 路线会把这一步和随后的色彩矩阵并入色度降噪的结束着色器。旧的双帧路径仍在 Bayer 域应用。`lensShadingCorrection = false` 跳过本模块乘增益的步骤。逐帧报告应用、关闭或增益表缺失。若相机已在 RAW 输出中做了部分校正，输出的 `sensorLensShadingApplied` 会提供设备回报状态。 |
| 去马赛克 | 默认使用 RCD。旧代码可显式选择 AMaZE。两种算法接收经镜头增益调整的线性 RAW 值。 |
| CalibRaw HDR | 按曝光时间、ISO、光圈对齐曝光，做全局配准、运动区域抑制和高光权重融合。配准失败或短曝光无一致区域时保留 0 EV 图像，并在 `frames[1].hdrUse` 提供原因。 |
| 色度降噪 | 移植 rawr ChromaDenoise：CPU 参考路径和 Vulkan GPU 路径（Vulkan 路线默认）。由 `SENSOR_NOISE_PROFILE` 推得的绿色通道噪声模型（`方差 = a×信号 + b`）驱动，半分辨率方差稳定平面 + 6 尺度 à-trous + 局部维纳收缩 + 亮度引导上采样，只改色度不改亮度，保留真实颜色（`keepReal`）与黑电平裁剪修正；关闭了 rawr 默认丢弃中粗色度带的粗带阈值。噪声曲线缺失或无效时跳过降噪。 |
| 白平衡及色彩 | 默认用相机静态 DNG 风格标定 + 本帧 as-shot neutral 解析双光源插值，输出线性 sRGB（从 rawr/RawLens 的 DNG 路线移植）；不可用时回退到 0 EV 的 Camera2 增益和色彩矩阵。两路绿增益取平均用于去马赛克后的 G 通道。显式提供 `CameraColorTransform` 时优先使用它。 |

输出为传感器方向、行内交错的 RGB float32。像素可以为负或大于 1，供后续算法处理。结果包含实际图像在传感器上的坐标、色彩空间以及逐帧曝光、饱和和融合状态。

## 接入

当前构建面向 Android 10 及以上的 ARM64 设备，使用 Camera2 的常规 Bayer `RAW_SENSOR` 流。采集需要手动传感器控制。适配完整像素阵列及仅含有效区的输出，最大分辨率特殊像素模式和 `CROPPED_RAW` 暂未接入。

1. 用目标 Camera2 设备的 `CameraCharacteristics` 和 `RAW_SENSOR` 尺寸创建 `RawBurstCapture`，将其 `surface` 加到已有 Camera2 会话的输出中。使用默认传感器时间戳，且只把此 Surface 用于该模块的包围曝光。
2. 从同一设备的取景流取得测光已稳定的 `TotalCaptureResult`，调用 `capture(session, previewResult, workerExecutor, callback)`。在回调返回之前调用 `RawPipeline.processBurstMerge(bracket)` 或 `RawPipeline.mergeBayer(bracket)`。回调结束会归还相机缓冲区。
3. 获得 `LinearRgbImage` 后用 `copyRowsTo(FloatBuffer, firstRow, rowCount)` 读取所需行。需要运行多个处理选项对照时，可以在同一个采集回调中分别调用 `process`。每个输出使用结束后调用 `close()`。
4. 用自己的 Camera2 采集逻辑时，可直接把两个已按时间戳配对的 `RawSensorFrame` 和 `CameraCharacteristics` 传给上述方法。调用方负责在同步处理期间保持两张 `Image` 打开。

```kotlin
capture.capture(session, previewResult, workerExecutor) { result ->
    val developed = result.mapCatching { bracket ->
        RawPipeline.processBurstMerge(bracket)
    }
    developed.onFailure(::showCaptureError).onSuccess { rgb ->
        rgb.use { consumeLinearImage(it) }
    }
}
```

`processBurstMerge()` 返回短曝光参考下的线性 RGB，`LinearRgbImage.burstMerge` 包含分阶段耗时、位移、融合格点数和 Bayer 范围。使用独立 `mergeBayer()` 时可用 `FloatBayerRaw.copyRowsTo()` 读取所需行，用完调用 `close()`。`BurstMergeOptions(maxThreads = 1..4)` 控制 RAW 合并的 OpenMP 上限。镜头校正和 RCD 在融合之后执行。

## RAW 显影算法与后端

本节选项适用于 `RawPipeline.process()`。用 `RawPipelineOptions(demosaic = RawDemosaic.AMAZE)` 可显式选择既有 AMaZE，通过 `developmentBackend` 选择执行路径。Vulkan 路径按原始步幅读取 RAW16，并完成逐帧扣黑、白电平归一化、饱和统计和镜头阴影校正。饱和权重来自乘镜头增益前的 RAW，并支持 `lensShadingCorrection = false`。

| 选项 | RAW 前处理 | 去马赛克 |
| --- | --- | --- |
| `RawDevelopmentBackend.CPU`（默认） | CPU | CPU RCD 或显式 AMaZE |
| `RawDevelopmentBackend.VULKAN_RAW` | Vulkan | CPU AMaZE 或 RCD |
| `RawDevelopmentBackend.VULKAN` | Vulkan | Vulkan AMaZE 或 RCD |
| `RawDevelopmentBackend.VULKAN_AMAZE` | Vulkan | Vulkan AMaZE |
| `RawDevelopmentBackend.AUTO` | 优先 Vulkan，失败时回退 CPU | CPU AMaZE 或 RCD |

Vulkan 路径要求 Vulkan 1.1 计算。显式选择 Vulkan 路径时，设备能力不足或执行失败会返回错误。选择 `AUTO` 时，同一双帧任务按同一后端和算法运行，返回的 `LinearRgbImage.developmentBackend` 是实际使用的后端。安装或运行 CPU 路径无需 Vulkan 计算设备。

原生库加载时把 libomp 的 blocktime 设为 0（等价 `KMP_BLOCKTIME=0`），OpenMP 工作线程在并行区之间立即休眠：CPU 自旋为空转等待，不再占用核心和电量，各阶段实际耗时不变。Vulkan 按设备报告的最大绑定范围和单次分配上限划分 RGB32F 行带。前处理和去马赛克之间的马赛克留在 GPU，上下文与着色器可跨拍摄复用。最终每帧统一同步并将 RGB 交给 CPU HDR。Rawr Vulkan AMaZE 在画面最外侧 8 像素使用它自己的 Bayer 边缘插值。Vulkan RCD 每条行带只提交一个计算着色器调度，邻域插值的中间量保存在工作组共享内存。CPU RCD 按图块直接写入交错 RGB，CPU 和 Vulkan 的 RCD 都保留镜头增益产生的大于 1 的线性信号。

旧 CalibRaw 基线在小米 13 上回放 4096 × 3072 的 0 EV / −0.7 EV 静态和轻动双帧。CPU RCD 用时 1.31 秒，Vulkan RAW 前处理加 CPU RCD 用时 1.24 秒，Vulkan RCD 用时 1.50–1.52 秒。第二阶段的同输入对照、耗时和内存见 [BurstMerge 移植验收报告](docs/BurstMerge-Android-第二阶段验收.md)。

## 构建

环境使用 JDK 17 或 21、Android SDK 36、NDK 28.2.13676358、CMake 3.22.1。

```powershell
.\gradlew.bat assembleRelease
```

Android 工程可引用 `build/outputs/aar/rawpipeline-release.aar`。直接引用 AAR 时，宿主需要 Kotlin 标准库。Google Maven 如需使用本地镜像，可传入 `-PflashGoogleMaven=<地址>`。

源代码归档命令、固定版本以及完整原始许可见 [THIRD_PARTY_LICENSES.md](THIRD_PARTY_LICENSES.md)。

## 既有实拍参考

- 旧测试 A 在小米 13 主摄记录了 4096 × 3072 RAW_SENSOR、手动曝光和同帧时间戳。它确定了本模块优先适配的设备和数据格式。 [测试 A](../exports/2026-11-15-camera2-test/测试A-Camera2-RAW能力实机报告.md)
- 旧测试 B 静态组的 0 EV 和 −0.7 EV 分别为 10.273 ms 和 6.324 ms，ISO 都为 800。DNG 记录 BGGR、黑电平约 64、白电平 1023。旧测试 B 包含的 +0.7 EV 源帧不进入初版管线。 [测试 B](../exports/2026-11-15-raw-bracket-test/测试B-RAW多档曝光包围-阶段报告.md)
- 旧红杯同帧对照提供了色度滤波的基线。该对照使用旧显影和输出链路，不能视为新版在合成后的降噪实测。 [旧引擎技术评审](../直闪引擎阶段技术评审-0.1.2.md)

旧测试有静态和轻微手部运动样片。B 组静态主样本的 0 EV 只有约 0.005% 的传感器像素饱和，−0.7 EV 未发现饱和像素。两组双帧已在小米 13 回放至线性 RGB，用于检查显影时延、饱和标记和 HDR 接入。强运动和接入宿主后的快门总耗时需要单独实拍。

## 上游源码

- RAW16 解包和相机元数据读取参考 [Rawr RAW16 入口](https://github.com/adityawarmanfw/rawr/blob/5b9f5cef0f03dbef2dab7fdc9d2664bbcc518078/app/src/main/cpp/imaging/Raw16CpuSnapshot.cpp) 和 [Rawr 相机元数据](https://github.com/adityawarmanfw/rawr/blob/5b9f5cef0f03dbef2dab7fdc9d2664bbcc518078/app/src/main/cpp/metadata/CameraMetadataReader.cpp)。
- CPU AMaZE 和 RCD 源自 librtprocess。 [版本及许可](vendor/librtprocess/UPSTREAM.md) · [Vulkan RCD 改动](vendor/librtprocess/RCD-VULKAN.md)
- Vulkan 前处理参考 [Rawr 饱和标记和镜头增益](https://github.com/adityawarmanfw/rawr/blob/5b9f5cef0f03dbef2dab7fdc9d2664bbcc518078/native/raw_demosaic/common/shaders/sensor_clip_pack.comp)。Vulkan AMaZE 使用同一版本的 Rawr 实现。 [Rawr AMaZE 版本及许可](vendor/rawr-amaze/UPSTREAM.md)
- CalibRaw 的配准及融合核心移植到 C++。移动端配准用最长边 1024 的金字塔，曝光校准在大图上均匀抽样。 [CalibRaw 版本、改动及许可](vendor/calibraw/NOTICE.md)
