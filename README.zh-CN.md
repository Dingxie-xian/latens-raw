# Latens — Android RAW 影像处理管线

**面向 Android 的极简单帧 RAW 管线——场景线性 RGB、自然的次表面散射细节，以及内置的 8-bit sRGB 显示路径。**

Latens（原名 RAW Pipeline）将一帧 Android Camera2 Bayer `RAW_SENSOR` 和同帧相机元数据转换为场景线性的 Float32 RGB。全部处理都基于**单帧**：一次曝光和它的元数据，没有多帧合成、对齐或鬼影问题。它保留传感器方向、负值和超过 1.0 的高光余量，供 HDR 和其他计算摄影算法自行决定后续渲染。显影路径为自然观感而调校：色度降噪由传感器噪声模型驱动，不会抹平承载皮肤**次表面散射（SSS）**的低频色度渐变；默认色彩变换解算 DNG 风格标定，而不是依赖 HAL 的 as-shot 矩阵。需要直接显示时，同一帧线性结果也可以在内置的测光与显示编码下直接输出 8-bit sRGB（GPU 或 CPU），遵循 RawLens Basic（“Photographic neutral”）显示变换。项目遵循“最小必要处理”：采集 UI、旋转/EXIF、JPEG/HEIF 编码与文件保存留给宿主应用。

[English](README.md) · [技术与实现](docs/TECHNOLOGY.md) · [性能及测试边界](docs/PERFORMANCE.md) · [第三方来源与许可证](THIRD_PARTY_NOTICES.md)

## 单帧管线

```text
场景线性主路径：
Camera2 RAW_SENSOR 与同帧元数据
  → RAW16 解包、CFA/传感器几何、黑白电平与饱和标记
  → FILCamera 单帧高光重建
  → RCD 去马赛克
  → 色度降噪
  → 可选镜头阴影校正（在降噪之后的相机 RGB 域）
  → 白平衡与色彩变换
  → 传感器方向的线性 RGB Float32

可选显示路径（同一张图，传感器方向）：
  → meterExposure：场景参考的曝光增益
  → encodeSrgb8：RawLens Basic / Photographic neutral → 8-bit sRGB
```

**色彩变换。** 默认用 `CameraCharacteristics` 的静态色彩标签和本帧 as-shot neutral 按 DNG 风格解算，目标是线性 sRGB；相机没有可用标定时回退到 Camera2 白平衡与色彩矩阵，`ColorTransformSource.CAMERA2_HAL` 可强制走该路线，也可以直接传入显式的 `CameraColorTransform`。

**高光重建。** FILCamera 的 opposed 通道结果使用软权重过渡：权重从 `0.95 × clip` 线性升到 0.987 clip 点，clip 点及以上与原 opposed 结果一致，近剪切像素连续过渡而不是被硬阈值切成条纹。高光重建和镜头阴影校正可以各自关闭。单帧中完全剪切丢失的信息无法恢复。

**色度降噪。** 由 `SENSOR_NOISE_PROFILE` 推得的绿色通道噪声模型驱动 rawr ChromaDenoise 移植；相机未报告噪声曲线时跳过降噪。Vulkan 路线上色度降噪在 GPU 上运行，RGB 域镜头阴影与线性色彩矩阵在它的最终着色器阶段一并完成。

## 单帧自然渲染

- **一帧即可，无需堆栈。** 一次 RAW_SENSOR 曝光与同帧元数据就能得到整张线性图：没有 burst、没有对齐、没有多帧鬼影，按一次快门就够。
- **保留 SSS 细节的色度降噪。** rawr 移植在半分辨率方差稳定平面上运行，做六个尺度的 à-trous 局部自适应 Wiener 收缩，再用全分辨率亮度引导上采样，且从不改变线性亮度。粗尺度阈值设为 `1.0` 而不是 rawr 默认的 `1000`——后者会丢掉皮肤明暗所依赖的中粗色度带（3–6）；`keepReal` 保留强色度边缘。降噪由相机的噪声模型驱动，相机未报告时跳过而非猜测。
- **DNG 风格色彩标定。** 默认变换用相机静态色彩标签和本帧 as-shot neutral 解算双光源 DNG 模型，并修复占位 ForwardMatrix 而不是直接信任它。HAL 的 as-shot 矩阵是文档化的回退路线，`ColorTransformSource.CAMERA2_HAL` 可强制走它做 A/B。
- **高光余量保留到显示阶段。** 软权重高光重建与超过 1.0 的线性余量让高光过渡连续；曝光测光护栏只限制提亮，不会压暗已经明亮的画面，从而保护阴影和中间调的 SSS 细节；显示肩部只做压缩而不硬剪。

## 显示编码与曝光

两者都是线性结果上的可选步骤；线性图在调用显示变换之前始终保留高光余量。

`LinearRgbImage.encodeSrgb8(DisplayTransformOptions)` 把线性图编码为传感器方向的交错 8-bit sRGB，遵循 RawLens Basic（“Photographic neutral”）映射（`agx_srgb8.glsl basic_encoded`）：线性曝光增益（默认 `1`）、峰值比例的高光肩部压缩（拐点 `0.76 - 0.16 × highlightShoulder`，默认 `1` 即 `0.60`）、拐点以上的向白去饱和、sRGB OETF、可选的 ±0.5 LSB hash 抖动，以及 8-bit 量化。已有共享 Vulkan 上下文时（例如 `VULKAN_RAW` 或 `AUTO` 显影之后）由 `display_encode.comp` 计算着色器执行；CPU 实现（4096 项 OETF 查找表）是回退路径。负值和非有限样本在变换前处理。它不负责旋转、选择曝光、JPEG/HEIF 编码或写 EXIF/文件，这些由宿主完成。

`LinearRgbImage.meterExposure(ExposureMeterOptions)` 从线性图给出建议曝光增益：最多采样 65,536 个像素，把 Rec.709 亮度的几何平均放到中灰（默认 `0.18`），然后限制提亮幅度，使峰值通道的 p95 和 p99.5 相对中灰分别不超过 `highlightSoftHeadroomEv`（`5.5`）和 `highlightHeadroomEv`（`7.5`）档；护栏只限制提亮，不会压暗已经明亮的高光。自动 EV 限幅在 `±maxLiftEv` / `±maxDarkenEv`（默认各 `4` 档）以内，之后再加 `biasEv`。结果包含 `exposureGain`、`correctionEv`、`meterEv`、`baselineEv`、`logAverageLuminance`、`highlightP95`、`highlightP995` 和 `sampleCount`；把 `exposureGain` 直接传给 `encodeSrgb8` 即可。这是单帧全局增益，不含局部色调映射或增强。

```kotlin
val meter = image.meterExposure()
val srgb8 = image.encodeSrgb8(DisplayTransformOptions(exposureGain = meter.exposureGain))
// srgb8：width * height * 3 字节的 8-bit sRGB RGB，传感器方向
```

## 执行路线

| 选项 | RAW / 高光重建 / 镜头阴影 | 去马赛克与其余阶段 |
|---|---|---|
| `CPU` | CPU | CPU RCD、CPU 色度降噪与色彩变换 |
| `VULKAN_RAW` | Vulkan | CPU RCD，Vulkan 色度降噪并在最终着色器阶段完成镜头阴影与色彩矩阵（可回退 CPU） |
| `VULKAN` | Vulkan | Vulkan RCD，Vulkan 色度降噪并在最终着色器阶段完成镜头阴影与色彩矩阵（可回退 CPU） |
| `AUTO` | 优先 `VULKAN_RAW`，必要时回退 CPU | CPU RCD，可用时 Vulkan 色度降噪与收尾，否则 CPU |

`AUTO` 是默认路线。`LinearRgbImage.developmentBackend` 报告实际选用的路线。显式 GPU 路线在不支持的设备上可能失败，`AUTO` 提供回退。

## 性能与支持

- 面向 ARM64：关键运算使用 FP32 NEON，并使用有上限的 OpenMP 并行；空闲 worker 在并行区之间立即休眠（`kmp_set_blocktime(0)`）；`-PrawPipelineOpenMp=OFF` 构建串行版本。
- 融合 RAW 校准、合并色彩运算、复用缓冲和直接访问原生内存，减少不必要的运算与拷贝。
- v0.2.0 在三台手机上用同一份 3840×2880 合成 RAW 做前台测试，普通场景 `AUTO` 热态中位数为 **174–241 毫秒**。这是包含 GPU 同步与读回的处理时间，不是快门到成片的时间；硬件、温度、画面内容和路线都会影响结果，见[性能说明与测试条件](docs/PERFORMANCE.md)。
- 支持 Android 10 / API 29 及以上、`arm64-v8a`，以及提供兼容 Bayer `RAW_SENSOR` 流的 Camera2 设备。CPU 路线不要求 Vulkan。真实 Camera2 拍摄与输出已在小米 13 验证；其他设备和传感器仍需验证。

## 接入

[v0.3.1 AAR](artifacts/latens-v0.3.1-release.aar) 面向 ARM64，SHA-256：`a505d00353fc928476beec006d5ffa1ca4308ef2df54340b9db156f87ca68953`。把它放进宿主应用的 `libs` 目录并作为本地依赖引入，宿主需要 Kotlin 标准库。

```kotlin
dependencies {
    implementation(files("libs/latens-v0.3.1-release.aar"))
}
```

按相机的 `CameraCharacteristics` 和 RAW 尺寸创建 `RawSingleCapture`，把它的 `surface` 加入 Camera2 会话，并提供稳定的预览 capture result。在 worker executor 上处理：

```kotlin
import com.dingxie.latens.DisplayTransformOptions
import com.dingxie.latens.RawPipeline
import com.dingxie.latens.RawSingleCapture
import com.dingxie.latens.SingleRawOptions
import java.nio.FloatBuffer

val rawCapture = RawSingleCapture(characteristics, rawSize)
// 创建会话时包含 rawCapture.surface，并使用稳定的 previewResult。
rawCapture.capture(session, previewResult, workerExecutor) { result ->
    result.mapCatching { captured ->
        RawPipeline.process(captured, SingleRawOptions()).use { image ->
            val firstRow = FloatBuffer.allocate(image.width * 3)
            image.copyRowsTo(firstRow, firstRow = 0, rowCount = 1)
            firstRow.flip()
            consumeLinearRgb(firstRow, image.width, image.workingColorSpace)

            val meter = image.meterExposure()
            val srgb8 = image.encodeSrgb8(DisplayTransformOptions(exposureGain = meter.exposureGain))
            consumeSrgb8(srgb8, image.width, image.height)
        }
    }.onFailure { error -> reportCaptureError(error) }
}
```

`characteristics`、`rawSize`、`session`、`previewResult`、`workerExecutor`、`consumeLinearRgb`、`consumeSrgb8` 和 `reportCaptureError` 属于宿主应用。在采集回调返回前处理或复制完捕获的 RAW，之后相机 `Image` 会自动释放；每个 `LinearRgbImage` 使用后关闭；`copyRowsTo` 复制请求的行，输出缓冲由宿主管理。旋转、EXIF、JPEG/HEIF 编码和文件保存由宿主完成。

从 v0.2.1 升级时，把 `app.flash.rawpipeline` 导入路径改为 `com.dingxie.latens` 并使用新 AAR；旧包名仍可使用 [v0.2.1 发行版](https://github.com/Dingxie-xian/latens-raw/releases/tag/v0.2.1)。

## 从源码构建

需要 JDK 17 或 21、Android SDK platform 36、Android NDK `28.2.13676358`、CMake `3.22.1`，以及随仓库提供的 Gradle 8.13 wrapper。设置 `ANDROID_HOME` 或配置本地 Android SDK 路径；首次构建可能下载 Gradle 与 Maven 依赖。

```sh
cd source
./gradlew assembleRelease
```

Windows 使用 `gradlew.bat assembleRelease`。输出为 `source/build/outputs/aar/latens-release.aar`。需要不带 OpenMP 的构建时使用 `./gradlew assembleRelease -PrawPipelineOpenMp=OFF`。重新构建的二进制可能与发布 AAR 哈希不同。

[验收记录](docs/VALIDATION.md) 描述本次单帧发布。[compat/v0.2.0 分支](https://github.com/Dingxie-xian/latens-raw/tree/compat/v0.2.0) 提供之前的双帧与去马赛克接口。

## 开源许可

v0.3.1 的项目原创部分采用 **GPL-3.0-only**，第三方代码沿用各自文件与组件的许可证。完整文本、致谢与来源见 [LICENSE](LICENSE) 和[第三方声明](THIRD_PARTY_NOTICES.md)。

发布页提供 AAR 的对应源码。再分发本库时请按 GPLv3 提供对应源码和许可声明。
