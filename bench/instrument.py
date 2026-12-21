"""Add trace slices to a disposable copy of the baseline or candidate project."""
from pathlib import Path
import sys


def instrument(project: Path):
    root = project / "source/src/main/cpp"
    if not (root / "raw_trace.h").is_file() or "out" not in project.resolve().parts:
        raise ValueError("Use a disposable project copy under out/")

    def replace(file, old, new, *, start=None):
        source = file.read_text(encoding="utf-8")
        offset = source.index(start) if start else 0
        before, after = source[:offset], source[offset:]
        if old not in after:
            raise ValueError(f"Missing audit point in {file.name}: {old}")
        file.write_text(before + after.replace(old, new, 1), encoding="utf-8", newline="\n")

    def span(file, expression, name, *, start=None):
        replace(file, expression, f'traceOperation("RAW audit {name}", [&] {{ return {expression}; }})', start=start)

    replace(root / "raw_trace.h", "} // namespace flash::rawpipeline", """template<class F>
decltype(auto) traceOperation(const char* name, const F& operation) {
    const TraceSection trace(name);
    return operation();
}

} // namespace flash::rawpipeline""")
    span(project / "bench/raw_bench.cpp",
         "processSingleFrame(raw, fixture.raster, fixture.balance, fixture.matrix, fixture.noise, backend, highlights, elapsed)",
         "replay", start="void benchmark")
    develop = root / "raw_develop.cpp"
    span(develop, "validateRawPlane(raw, raster)", "S0 core validation", start="SingleDevelopedFrame developSingleCpu")
    span(develop, "new float[size_t(width) * height]", "S1 S2 Bayer allocation", start="SingleDevelopedFrame developSingleCpu")

    highlights = root / "fil_highlights.cpp"
    replace(highlights, '#include "fil_highlights.h"', '#include "fil_highlights.h"\n#include "raw_trace.h"')
    for vector, expr in {
        "mask": "size_t(maskWidth) * maskHeight", "horizontal": "mask.size()", "expanded": "mask.size()",
    }.items():
        replace(highlights, f"std::vector<uint8_t> {vector}({expr});",
                f'auto {vector} = traceOperation("RAW audit S3 allocation", [&] {{ return std::vector<uint8_t>({expr}); }});')
    span(highlights, "new float[size_t(width) * height]", "S3 recovery allocation")

    replace(root / "amaze/demosaic.cpp", '#include "demosaic.h"', '#include "demosaic.h"\n#include "../raw_trace.h"')
    expr = "std::vector<float>(static_cast<std::size_t>(pixels) * kChannels)"
    replace(root / "amaze/demosaic.cpp",
            "std::vector<float> rgb(static_cast<std::size_t>(pixels) * kChannels);",
            f'auto rgb = traceOperation("RAW audit S5 RGB allocation and initialization", [&] {{ return {expr}; }});',
            start="std::vector<float> demosaicRcd")
    rcd = project / "source/vendor/librtprocess/src/demosaic/rcd.cc"
    replace(rcd, "#include", '#include "../../../../src/main/cpp/raw_trace.h"\n\n#include')
    for count in ("threadCount", "1"):
        expr = f"std::make_unique<TileScratch[]>({count})"
        replace(rcd, expr, f'flash::rawpipeline::traceOperation("RAW audit S5 RCD scratch allocation", [&] {{ return {expr}; }})')

    single = root / "single_frame.cpp"
    span(single, "denoiseChroma(developed.rgb, raster.width, raster.height, whiteBalance, noise)",
         "RAW audit S6 chroma denoise")
    span(single, "applyRgbShading(developed.rgb, raster, raw.shading)", "RAW audit S6 RGB lens shading")

    vulkan = root / "vulkan/raw_vulkan.cpp"
    where = "SingleBayerVulkan developSingle("
    span(vulkan, "std::make_unique<FilPipeline>(device_, cache_, properties_, memory_, bufferLimit_)",
         "Vulkan FIL initialization", start=where)
    span(vulkan, "std::make_unique<RgbReadback>(device_, memory_, geometry, bandRows)",
         "S5 GPU RGB allocation", start=where)
    span(vulkan, "vkWaitForFences(device_, 1, &fence_, VK_TRUE, UINT64_MAX)", "Vulkan fence wait")
    span(vulkan, "vkQueueSubmit(queue_, 1, &submit, fence_)", "Vulkan queue submit")
    span(vulkan, "std::make_unique<RawVulkan>()", "Vulkan context initialization")
    span(vulkan, "result.samples.assign(mappedBayer, mappedBayer + count)", "GPU Bayer host copy")
    span(vulkan, "result.reserve(size_t(view_.width) * view_.height * 3)", "S8 GPU output reservation")
    span(vulkan, "filRgb_->read()", "GPU RGB invalidate and copy", start=where)

    fil = root / "vulkan/fil_pipeline.cpp"
    replace(fil, '#include "fil_pipeline.h"', '#include "fil_pipeline.h"\n#include "../raw_trace.h"')
    span(fil, "std::make_unique<FrameBuffers>(device_, memory_, bufferLayout)", "Vulkan scratch allocation")
    span(fil, "makePipelines(highlights)", "Vulkan shader setup", start="void FilPipeline::upload")
    span(fil, "std::memcpy(buffers_->raw.mapped(), raw.samples, calibration.planeBytes)", "GPU RAW host copy")
    span(fil, "buffers_->raw.flush()", "GPU RAW flush")

    jni = root / "raw_pipeline_jni.cpp"
    where = "Java_app_flash_rawpipeline_NativePipeline_processSingle("
    span(jni, "readInput(env, frame, fields)", "S0 JNI RAW access", start=where)
    span(jni, "std::make_unique<std::vector<float>>(std::move(developed.rgb))",
         "S8 wrap Float32 allocation", start=where)
    kotlin = project / "source/src/main/java/app/flash/rawpipeline/RawPipeline.kt"
    replace(kotlin, "object RawPipeline {", """object RawPipeline {
    private inline fun <T> auditTrace(name: String, operation: () -> T): T {
        Trace.beginSection(name)
        try {
            return operation()
        } finally {
            Trace.endSection()
        }
    }
""")
    where = 'Trace.beginSection("RawPipeline.singleToLinearRgb")'
    replace(kotlin, "Camera2RawInput.from(frame, characteristics, options.lensShadingCorrection)",
            'auditTrace("RAW audit S0 Camera2 metadata") { Camera2RawInput.from(frame, characteristics, options.lensShadingCorrection) }',
            start=where)
    replace(kotlin, "val color = options.colorTransform ?: resolveColorTransform(",
            'val color = auditTrace("RAW audit S0 Camera2 color metadata") { options.colorTransform ?: resolveColorTransform(',
            start=where)
    replace(kotlin, "frame.result, characteristics, options.colorTransformSource\n            )",
            "frame.result, characteristics, options.colorTransformSource)\n            }", start=where)


if __name__ == "__main__":
    instrument(Path(sys.argv[1]))
