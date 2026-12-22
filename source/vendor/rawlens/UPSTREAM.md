# RawLens colour calibration port

Upstream: [matthew777777/RawLens](https://github.com/matthew777777/RawLens) at commit
`42b61383831a2b23030ce03b7e44e66fdfad8650` (GPL-3.0-or-later; license text in `LICENSE.txt`).

Ported files (Kotlin, in `src/main/java/app/flash/rawpipeline/`):

- `SceneLinearColorResolver.kt` from `SceneLinearColorProcessor.kt`: the DNG 1.7.1 chapter 6
  dual-illuminant resolution (`AsShotNeutral` / Camera2 WB gains, CameraCalibration1/2,
  ColorMatrix1/2, ForwardMatrix1/2, ReferenceIlluminant1/2, the PhotonCamera-derived
  interpolation iteration and the Bradford fallback). Changes: all matrices are row-major,
  the working space is linear sRGB (D65) instead of ACEScg, the pre-transform highlight
  neutralisation used by RawLens' display shader is not included, and the resolver returns
  `null` instead of a unity fallback so this module can fall back to the Camera2 as-shot matrix.
- `CameraColorRepair.kt`: placeholder ForwardMatrix repair from ColorMatrix and sibling-camera
  borrowing for the same sensor (rawr-derived in RawLens). Changes: matrices are row-major,
  the `CameraManager` comes from `RawPipeline.cameraManager`, and the helper is internal.

Display encoding (C++, in `src/main/cpp/`):

- `display_transform.h` / `display_transform.cpp`: the "Basic" / Photographic neutral
  mapper from `app/src/main/assets/shaders/display/agx_srgb8.glsl` (`basic_encoded`):
  Khronos PBR Neutral highlight compression without the PBR shadow offset, peak-proportional
  compression, path-to-white desaturation over the knee and the sRGB OETF. Changes: float32
  C++ implementation and OpenMP rows, options for the linear exposure gain and the
  `u_highlight_shoulder` knee control (default 1), the shader's `hash01` +/-0.5 LSB dither,
  explicit 8-bit quantization and defined NaN/infinity handling. The highlight compression
  itself is from Khronos PBR Neutral (Apache-2.0, noted in the RawLens shader header).
  The `vulkan/shaders/display_encode.comp` compute shader mirrors the same transform for
  the GPU path of `encodeSrgb8`; it writes RGBA8 and unpacks to the RGB output.

Exposure metering (C++, in `src/main/cpp/`):

- `exposure_meter.h` / `exposure_meter.cpp`: the idea of placing the geometric-mean
  luminance on middle grey and capping brightening with p95/p99.5 highlight headroom
  guards follows RawLens' `AdaptiveDevelopmentExposure.kt` (GPL-3.0-or-later). This is an
  independent C++ implementation; it does not include RawLens' learned `SceneExposureModel`
  or weights. Changes: samples scene-linear sRGB pixels instead of camera RAW, uses Rec.709
  luminance, expresses headroom as stops above middle grey (RawLens' `highlightHeadroom` /
  `highlightSoftHeadroom` defaults are absolute scene-linear levels tied to normalized RAW
  white), guards only cap brightening and never darken, automatic EV limits are ±4 stops and
  user bias is applied after metering.
