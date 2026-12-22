# Latens v0.3.1 source

This is the buildable Android ARM64 source for the published Latens v0.3.1 AAR. Its default single-frame path is Camera2 RAW16 calibration → FILCamera-derived highlight reconstruction → RCD → chroma denoise → optional lens shading → white balance and linear Float32 RGB.

## Build

Use JDK 17 or 21, Android SDK 36, NDK 28.2.13676358 and CMake 3.22.1. Set the Android SDK path, then run `./gradlew assembleRelease` (Windows: `gradlew.bat assembleRelease`). The resulting ARM64 AAR is in `build/outputs/aar/`. For a serial build without OpenMP, add `-PrawPipelineOpenMp=OFF`.

## Single-frame API

Create `RawSingleCapture` from the target camera characteristics and RAW size. Add its surface to the Camera2 session and call `capture` with a settled preview result and worker executor. Inside the capture callback call `RawPipeline.process(captured, SingleRawOptions())`; process the borrowed camera image before returning. Close the resulting `LinearRgbImage` when finished. `copyRowsTo` copies Float32 RGB rows to the caller's buffer.

## Display encoding and exposure

`LinearRgbImage.encodeSrgb8(DisplayTransformOptions)` optionally encodes the linear image to interleaved 8-bit sRGB in sensor orientation following RawLens' Basic / Photographic neutral transform: exposure gain, a peak-ratio highlight shoulder with path-to-white desaturation, the sRGB OETF and hash dither. It runs on the Vulkan compute device when a Vulkan context already exists and falls back to the CPU implementation otherwise. `LinearRgbImage.meterExposure(ExposureMeterOptions)` derives the display exposure gain from the linear image (geometric-mean luminance on middle grey, brightening capped by p95/p99.5 highlight headroom relative to middle grey; guards never darken). Rotation, EXIF, JPEG/HEIF encoding and file saving remain the host's responsibility.

Highlight reconstruction uses a linear soft weight from `0.95 × clip` to the 0.987 clip point; at and above clip it matches the original opposed result. The default colour transform resolves DNG-style camera calibration from the camera's static colour tags with the frame's as-shot neutral, falling back to the Camera2 white balance and colour matrix (`SingleRawOptions(colorTransformSource = ColorTransformSource.CAMERA2_HAL)` forces the Camera2 path). Chroma denoising uses the green-channel noise model derived from `SENSOR_NOISE_PROFILE`; Vulkan routes run the rawr chroma denoiser on the GPU, whose final shader pass applies RGB-domain lens shading and the colour matrix.

## License and notices

Original project contributions in v0.3.1 are offered under [GPL-3.0-only](LICENSE). Upstream files retain their component licenses.

See [THIRD_PARTY_LICENSES.md](THIRD_PARTY_LICENSES.md), the license files and source headers under `vendor/`, and the supplementary [Boost-licensed helper notice](vendor/librtprocess/BOOST-NOTICE.md). The FILCamera directory includes its original notice inventory. Distributors should provide the corresponding source and notices and review their applicable obligations.

`SOURCE_MANIFEST.json` records the source hashes and the SHA-256 of the release AAR.
