# Technology and processing details

The single-frame API uses Camera2 RAW_SENSOR, per-capture metadata and Bayer geometry. It handles RAW16 strides, the CFA arrangement, per-frame black/white calibration and saturation before lens gain. The FILCamera-derived opposed-channel reconstruction runs on calibrated Bayer data; the reconstruction weight ramps linearly from 0 at `0.95 * clip` to 1 at the 0.987 clip point (a full reconstruction at or above it, matching the original opposed result). Lens shading then precedes RCD. Chroma denoise, white balance and a color transform finish the path. The result is interleaved RGB Float32 in sensor orientation and may contain negative or above-one values.

`RawSingleCapture` pairs the Camera2 image and metadata using sensor timestamps. Its callback borrows the camera image until the callback returns. `RawPipeline.process` is synchronous and returns an independently owned `LinearRgbImage` that must be closed. Alternatively, callers with their own capture code can provide a matching `RawSensorFrame` and `CameraCharacteristics`.

## Execution routes

| Option | RAW / reconstruction / lens shading | Demosaic and remaining stages |
|---|---|---|
| `CPU` | CPU | CPU RCD, CPU chroma denoise and color |
| `VULKAN_RAW` | Vulkan | CPU RCD, Vulkan chroma denoise with lens shading and colour matrix in the final pass (CPU fallback) |
| `VULKAN` | Vulkan | Vulkan RCD, Vulkan chroma denoise with lens shading and colour matrix in the final pass (CPU fallback) |
| `AUTO` | Prefer `VULKAN_RAW`; fallback to CPU when needed | CPU RCD, Vulkan chroma denoise and finishing when available, else CPU |

Query `LinearRgbImage.developmentBackend` for the route actually selected. Explicit GPU modes can fail on unsupported devices; `AUTO` provides the documented fallback. Device capabilities and memory limits are queried by the implementation. GPU synchronization and readback remain part of a complete processing-time measurement.

The implementation combines compatible per-pixel operations, uses ARM64 FP32 NEON for selected loops and bounded OpenMP CPU workers, and reuses buffers in supported paths. `rawPipelineOpenMp=OFF` provides a serial build. `rawPipelineMaxWorkers=1..6` controls the build-time maximum; the default is four. These choices do not make every stage GPU-accelerated, nor do they establish that one route will be fastest on every phone.

## Display encoding

`LinearRgbImage.encodeSrgb8(DisplayTransformOptions)` optionally converts the scene-linear result to interleaved 8-bit sRGB RGB in the same sensor orientation. It follows RawLens' Basic ("Photographic neutral") mapper (`agx_srgb8.glsl basic_encoded`): a linear exposure gain (default 1), a peak-proportional highlight shoulder whose knee is `0.76 - 0.16 * highlightShoulder` (RawLens' default 1 gives 0.60; 0 gives the Khronos PBR Neutral 0.76), path-to-white desaturation for pixels over the knee, the sRGB OETF, the RawLens per-pixel/channel hash dither and 8-bit quantization. Values whose peak stays at or below the knee are passed through the OETF unchanged. The encoder keeps negative values until the transform, handles non-finite samples, and does not rotate, choose exposure, encode JPEG, or write EXIF/files; callers provide the exposure gain and handle the output.

## Scope and dependencies

Core code is Kotlin plus C++17 / JNI, GLSL and SPIR-V, built by Android Gradle Plugin, CMake and the Android NDK. The library also provides compatibility interfaces for multi-frame processing and alternative demosaicing. Those multi-frame algorithms are not run by the single-frame call. See [third-party notices](../THIRD_PARTY_NOTICES.md) for the included components, provenance and licenses.

The source is a standalone Android library, not a capture UI, file decoder, JPEG encoder or full imaging application; `encodeSrgb8` is an optional scalar display encoder, not a JPEG writer. It requires a compatible Camera2 Bayer RAW stream; real sensor support, metadata quality and GPU behavior vary between devices.
