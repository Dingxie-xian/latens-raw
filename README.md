# Latens — Android RAW Image Processing Pipeline

**A minimal single-frame RAW pipeline for Android — scene-linear RGB, natural subsurface-scattering detail, and a built-in display path to 8-bit sRGB.**

Latens is an Android RAW development library that turns one Camera2 Bayer `RAW_SENSOR` frame and its per-frame metadata into interleaved Float32 RGB in scene-linear light. Everything works on a **single frame**: one exposure plus its metadata, with no burst stacking, alignment or multi-frame ghosting. It keeps the sensor orientation and preserves negative values and highlight headroom above 1.0, so downstream algorithms can make their own rendering decisions. The development path is tuned for natural-looking results: chroma denoising is driven by the sensor noise model and does not smooth away the low-frequency colour gradients that carry skin's **subsurface scattering (SSS)**, and the default colour transform resolves DNG-style calibration rather than relying on the HAL's as-shot matrix. When a ready-to-view image is needed, the same linear result can be metered and encoded straight to 8-bit sRGB on the GPU or CPU, following RawLens' Basic ("Photographic neutral") transform. Formerly named RAW Pipeline, it follows one rule: **minimal necessary processing**; capture UI, rotation/EXIF, JPEG/HEIF encoding and file saving remain the host's responsibility.

[中文说明](README.zh-CN.md) · [Technology and implementation](docs/TECHNOLOGY.md) · [Performance and measurement limits](docs/PERFORMANCE.md) · [Snapshot validation](docs/VALIDATION.md) · [Third-party notices](THIRD_PARTY_NOTICES.md)

## Single-frame pipeline

```text
Scene-linear core:
Camera2 RAW_SENSOR + matching per-frame metadata
  → RAW16 unpack, CFA / geometry, black and white levels, saturation
  → FILCamera-derived highlight reconstruction
  → RCD demosaic
  → chroma denoise
  → optional lens shading correction (in camera RGB, after denoising)
  → white balance + color transform
  → scene-linear RGB Float32, in sensor orientation

Optional display path (same image, sensor orientation):
  → meterExposure: scene-referred exposure gain
  → encodeSrgb8: RawLens Basic / Photographic neutral → 8-bit sRGB
```

**Color transform.** By default the transform is resolved DNG-style from the camera's static color tags and this frame's as-shot neutral, targeting linear sRGB. When the camera does not publish usable calibration it falls back to the Camera2 white balance and color matrix; `ColorTransformSource.CAMERA2_HAL` forces that path, and an explicit `CameraColorTransform` can be passed instead.

**Highlight reconstruction.** The FILCamera-derived opposed-channel result is blended with a linear soft weight from `0.95 × clip` to the 0.987 clip point: at and above clip it matches the original opposed result, and near-clipped pixels ramp continuously instead of switching at a hard threshold. Highlight reconstruction and lens shading correction can each be disabled. Information lost above full clip cannot be recovered from a single frame.

**Chroma denoise.** A green-channel noise model derived from `SENSOR_NOISE_PROFILE` drives the rawr ChromaDenoise port; cameras that do not report a noise profile skip denoising. On Vulkan routes the denoiser runs on the GPU, and RGB-domain lens shading plus the linear color matrix are applied in its final shader pass.

## Natural rendering on a single frame

- **One frame, no stacking.** A single RAW_SENSOR capture and its metadata produce the whole linear image — no burst, no alignment and no multi-frame ghosting, so one shutter press is enough.
- **Chroma denoising that keeps SSS detail.** The rawr port runs on a half-resolution variance-stabilised plane, six à-trous scales with locally adaptive Wiener shrinkage, and a full-resolution luma-guided upsample that never changes linear luma. Its coarse-band threshold is set to `1.0` instead of rawr's default `1000`, which discards the mid/coarse chroma bands (3–6) that skin shading relies on, and `keepReal` preserves strong chroma edges. Denoising is driven by the camera's noise model and is skipped, not guessed, when no profile is reported.
- **DNG-style colour calibration.** The default transform solves a dual-illuminant DNG model from the camera's static colour tags and the frame's as-shot neutral, repairing placeholder ForwardMatrix values instead of trusting them. The HAL's as-shot matrix is the documented fallback, and `ColorTransformSource.CAMERA2_HAL` forces it for A/B.
- **Headroom kept until display.** Soft-weight highlight reconstruction and above-1.0 linear headroom keep highlight transitions continuous; exposure metering guards only limit brightening and never darken an already-bright frame, which protects shadow and midtone SSS detail; the display shoulder compresses instead of clipping.

## Display encoding and exposure

Both are optional steps on the linear result; the scene-linear image keeps its highlight headroom until a display transform is requested.

`LinearRgbImage.encodeSrgb8(DisplayTransformOptions)` encodes the image to interleaved 8-bit sRGB in sensor orientation, following RawLens' Basic ("Photographic neutral") mapper (`agx_srgb8.glsl basic_encoded`): a linear exposure gain (default `1`), a peak-proportional highlight shoulder whose knee is `0.76 - 0.16 × highlightShoulder` (default `1` → `0.60`), path-to-white desaturation above the knee, the sRGB OETF, an optional ±0.5 LSB hash dither and 8-bit quantization. When the shared Vulkan context is already active (for example after a `VULKAN_RAW` or `AUTO` development) it runs as the `display_encode.comp` compute shader; the CPU implementation with a 4096-entry OETF table is the fallback. Negative values and non-finite samples are handled before the transform. It does not rotate, choose exposure, encode JPEG/HEIF or write EXIF/files — that remains the host's job.

`LinearRgbImage.meterExposure(ExposureMeterOptions)` suggests that exposure gain from the linear image. It samples up to 65,536 pixels, places the geometric mean of their Rec.709 luminance on middle grey (default `0.18`), then caps brightening so the p95 and p99.5 peak-channel levels stay within `highlightSoftHeadroomEv` (`5.5`) and `highlightHeadroomEv` (`7.5`) stops above middle grey. The guards only limit brightening and never darken an already-bright highlight; automatic EV is clamped to `±maxLiftEv` / `±maxDarkenEv` (default `4` stops each) and `biasEv` is added afterwards. The result reports `exposureGain`, `correctionEv`, `meterEv`, `baselineEv`, `logAverageLuminance`, `highlightP95`, `highlightP995` and `sampleCount`. Pass `exposureGain` straight to `encodeSrgb8`. This is a single global gain — no local tone mapping or enhancement.

```kotlin
val meter = image.meterExposure()
val srgb8 = image.encodeSrgb8(DisplayTransformOptions(exposureGain = meter.exposureGain))
// srgb8: width * height * 3 bytes of 8-bit sRGB RGB, sensor orientation
```

## Execution routes

| Option | RAW / reconstruction / lens shading | Demosaic and remaining stages |
|---|---|---|
| `CPU` | CPU | CPU RCD, CPU chroma denoise and color |
| `VULKAN_RAW` | Vulkan | CPU RCD, Vulkan chroma denoise with lens shading and color matrix in the final pass (CPU fallback) |
| `VULKAN` | Vulkan | Vulkan RCD, Vulkan chroma denoise with lens shading and color matrix in the final pass (CPU fallback) |
| `AUTO` | Prefer `VULKAN_RAW`; fall back to CPU when needed | CPU RCD, Vulkan chroma denoise and finishing when available, else CPU |

`AUTO` is the default. `LinearRgbImage.developmentBackend` reports the route actually selected. Explicit GPU modes can fail on unsupported devices; `AUTO` provides the fallback.

## Performance and support

- ARM64 CPU path with FP32 NEON on selected operations and bounded OpenMP workers. Idle workers sleep immediately between parallel regions (`kmp_set_blocktime(0)`); `-PrawPipelineOpenMp=OFF` builds a serial version.
- Fused RAW calibration, combined color operations, reusable buffers and direct native-memory access reduce unnecessary work and copies.
- On three phones, v0.2.0 foreground tests with the same 3840×2880 synthetic RAW measured an `AUTO` warm median of **174–241 ms** in the normal scene. That is processing time including GPU synchronization and readback, not shutter-to-photo time; hardware, temperature, image content and route matter. See the [measurement details and test conditions](docs/PERFORMANCE.md).
- Target: Android 10 / API 29 or later, `arm64-v8a`, and a Camera2 device exposing a compatible Bayer `RAW_SENSOR` stream. Vulkan is optional for the CPU path. Real-camera capture and output have been tested on Xiaomi 13; other devices and sensors need validation.

## Use the AAR

The [v0.3.1 AAR](artifacts/latens-v0.3.1-release.aar) targets ARM64. SHA-256: `a505d00353fc928476beec006d5ffa1ca4308ef2df54340b9db156f87ca68953`. Add it to the host application's `libs` folder and include it as a local dependency. The host needs the Kotlin standard library.

```kotlin
dependencies {
    implementation(files("libs/latens-v0.3.1-release.aar"))
}
```

Create `RawSingleCapture` for the camera's `CameraCharacteristics` and RAW size, include its `surface` in the Camera2 session, and supply a settled preview capture result. Perform processing on a worker executor:

```kotlin
import com.dingxie.latens.DisplayTransformOptions
import com.dingxie.latens.RawPipeline
import com.dingxie.latens.RawSingleCapture
import com.dingxie.latens.SingleRawOptions
import java.nio.FloatBuffer

val rawCapture = RawSingleCapture(characteristics, rawSize)
// Include rawCapture.surface when creating the session, then use a settled previewResult.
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

`characteristics`, `rawSize`, `session`, `previewResult`, `workerExecutor`, `consumeLinearRgb`, `consumeSrgb8` and `reportCaptureError` belong to the host app. Process or copy the captured RAW before the capture callback returns; the camera `Image` is then released automatically. Close each `LinearRgbImage` after use. `copyRowsTo` copies the requested rows; the host manages its own output buffer. Rotation, EXIF, JPEG/HEIF encoding and file saving remain the host's responsibility.

When upgrading from v0.2.1, replace imports from `app.flash.rawpipeline` with `com.dingxie.latens` and use the new AAR. The previous package remains available in the [v0.2.1 release](https://github.com/Dingxie-xian/latens-raw/releases/tag/v0.2.1).

## Build from source

Requirements: JDK 17 or 21, Android SDK platform 36, Android NDK `28.2.13676358`, CMake `3.22.1`, and Gradle 8.13 through the supplied wrapper. Set `ANDROID_HOME` or configure a local Android SDK path. The first build may download Gradle and Maven dependencies.

```sh
cd source
./gradlew assembleRelease
```

On Windows use `gradlew.bat assembleRelease`. The output is `source/build/outputs/aar/latens-release.aar`. To build without OpenMP, use `./gradlew assembleRelease -PrawPipelineOpenMp=OFF`. Rebuilt binaries may have a different hash from the release AAR.

The [validation notes](docs/VALIDATION.md) describe the single-frame release. The [compat/v0.2.0 branch](https://github.com/Dingxie-xian/latens-raw/tree/compat/v0.2.0) provides the previous bracket and demosaicing APIs.

## License and attribution

Original project contributions in v0.3.1 are licensed under **GPL-3.0-only**. Third-party code retains its file and component licenses. See [LICENSE](LICENSE) and [third-party notices](THIRD_PARTY_NOTICES.md) for the full texts, credits and provenance.

Corresponding source for the AAR is provided with the release. Follow GPLv3's source and notice requirements when distributing the library.
