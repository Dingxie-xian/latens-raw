package app.flash.filprobe

import android.os.Trace
import android.annotation.SuppressLint
import android.app.Activity
import android.graphics.ImageFormat
import android.graphics.SurfaceTexture
import android.hardware.camera2.CameraCaptureSession
import android.hardware.camera2.CameraCharacteristics
import android.hardware.camera2.CameraDevice
import android.hardware.camera2.CameraManager
import android.hardware.camera2.CaptureRequest
import android.hardware.camera2.CaptureResult
import android.hardware.camera2.TotalCaptureResult
import android.media.MediaCodecInfo
import android.media.MediaCodecList
import android.os.Bundle
import android.os.Handler
import android.os.HandlerThread
import android.os.SystemClock
import android.util.Log
import android.util.Size
import android.view.Surface
import android.view.TextureView
import app.flash.rawpipeline.DisplayTransformOptions
import app.flash.rawpipeline.ExposureMeterOptions
import app.flash.rawpipeline.LinearRgbImage
import app.flash.rawpipeline.RawSingleCapture
import app.flash.rawpipeline.RawDevelopmentBackend
import app.flash.rawpipeline.RawPipeline
import app.flash.rawpipeline.SingleRawOptions
import java.util.Locale
import java.util.concurrent.Executors

@Suppress("DEPRECATION")
class ProbeActivity : Activity(), TextureView.SurfaceTextureListener {
    private val worker = Executors.newSingleThreadExecutor()
    private val cameraThread = HandlerThread("CameraProbe").apply { start() }
    private val handler = Handler(cameraThread.looper)
    private var camera: CameraDevice? = null
    private var session: CameraCaptureSession? = null
    private var raw: RawSingleCapture? = null
    private var preview: Surface? = null
    private var latest: TotalCaptureResult? = null
    private var shot = 0
    private var started = false
    private lateinit var options: SingleRawOptions
    private var runs = 1

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.addFlags(android.view.WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        runs = intent.getIntExtra("runs", 9).coerceIn(1, 20)
        options = SingleRawOptions(
            lensShadingCorrection = intent.getBooleanExtra("shading", true),
            developmentBackend = RawDevelopmentBackend.valueOf(intent.getStringExtra("backend") ?: "AUTO"),
        )
        setContentView(android.widget.TextView(this).apply { text = "Flash RAW timing probe" })
        logCodecCapabilities()
        awaitCameraPermission(45)
    }

    private fun logCodecCapabilities() {
        for (info in MediaCodecList(MediaCodecList.REGULAR_CODECS).codecInfos) {
            if (!info.isEncoder) continue
            for (type in info.supportedTypes) {
                if (type != "video/hevc" && !type.contains("heic")) continue
                val capabilities = info.getCapabilitiesForType(type)
                val profiles = capabilities.profileLevels.map { it.profile }.distinct().sorted()
                val main10 = capabilities.profileLevels.any {
                    it.profile == MediaCodecInfo.CodecProfileLevel.HEVCProfileMain10 ||
                        it.profile == MediaCodecInfo.CodecProfileLevel.HEVCProfileMain10HDR10
                }
                val formats = capabilities.colorFormats.map { Integer.toHexString(it) }.distinct()
                Log.i(TAG, "CODEC $type name=${info.name} main10=$main10 profiles=$profiles formats=$formats")
            }
        }
    }

    private fun awaitCameraPermission(remaining: Int) {
        if (checkSelfPermission(android.Manifest.permission.CAMERA) == android.content.pm.PackageManager.PERMISSION_GRANTED) {
            setContentView(TextureView(this).apply { surfaceTextureListener = this@ProbeActivity })
        } else if (remaining > 0) {
            window.decorView.postDelayed({ awaitCameraPermission(remaining - 1) }, 120)
        } else {
            end(IllegalStateException("The test app did not receive camera permission"))
        }
    }

    @SuppressLint("MissingPermission")
    override fun onSurfaceTextureAvailable(texture: SurfaceTexture, width: Int, height: Int) {
        handler.post {
            try {
                val manager = getSystemService(CameraManager::class.java)
                val rawSize = Size(4096, 3072)
                val cameraId = manager.cameraIdList.first { id ->
                    val metadata = manager.getCameraCharacteristics(id)
                    metadata[CameraCharacteristics.LENS_FACING] == CameraCharacteristics.LENS_FACING_BACK &&
                        metadata[CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP]
                            ?.getOutputSizes(ImageFormat.RAW_SENSOR)?.contains(rawSize) == true &&
                        metadata[CameraCharacteristics.REQUEST_AVAILABLE_CAPABILITIES]
                            ?.contains(CameraCharacteristics.REQUEST_AVAILABLE_CAPABILITIES_MANUAL_SENSOR) == true
                }
                val metadata = manager.getCameraCharacteristics(cameraId)
                val map = requireNotNull(metadata[CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP])
                val previewSize = map.getOutputSizes(SurfaceTexture::class.java)
                    .filter { it.width <= 1920 && it.height <= 1080 }
                    .minBy { kotlin.math.abs(it.width - 1280) + kotlin.math.abs(it.height - 960) }
                texture.setDefaultBufferSize(previewSize.width, previewSize.height)
                val displaySurface = Surface(texture).also { preview = it }
                val acquisition = RawSingleCapture(metadata, rawSize).also { raw = it }
                Log.i(TAG, "CONFIG id=" + cameraId + " raw=" + rawSize + " preview=" + previewSize)
                manager.openCamera(cameraId, object : CameraDevice.StateCallback() {
                    override fun onOpened(device: CameraDevice) {
                        camera = device
                        try {
                            device.createCaptureSession(listOf(displaySurface, acquisition.surface),
                                object : CameraCaptureSession.StateCallback() {
                                    override fun onConfigured(opened: CameraCaptureSession) {
                                        session = opened
                                        try {
                                            val request = device.createCaptureRequest(CameraDevice.TEMPLATE_PREVIEW)
                                            request.addTarget(displaySurface)
                                            request.set(CaptureRequest.CONTROL_AE_MODE, CaptureRequest.CONTROL_AE_MODE_ON)
                                            request.set(CaptureRequest.CONTROL_AF_MODE, CaptureRequest.CONTROL_AF_MODE_CONTINUOUS_PICTURE)
                                            opened.setRepeatingRequest(request.build(), metering, handler)
                                        } catch (failure: Exception) {
                                            end(failure)
                                        }
                                    }

                                    override fun onConfigureFailed(failed: CameraCaptureSession) {
                                        end(IllegalStateException("Could not configure preview and RAW"))
                                    }
                                }, handler)
                        } catch (failure: Exception) {
                            end(failure)
                        }
                    }

                    override fun onDisconnected(device: CameraDevice) {
                        device.close()
                        end(IllegalStateException("Camera disconnected"))
                    }

                    override fun onError(device: CameraDevice, error: Int) {
                        device.close()
                        end(IllegalStateException("Camera error " + error))
                    }
                }, handler)
            } catch (failure: Exception) {
                end(failure)
            }
        }
    }

    private val metering = object : CameraCaptureSession.CaptureCallback() {
        private var metered = 0

        override fun onCaptureCompleted(session: CameraCaptureSession, request: CaptureRequest, result: TotalCaptureResult) {
            if (result[CaptureResult.SENSOR_EXPOSURE_TIME] == null ||
                result[CaptureResult.SENSOR_SENSITIVITY] == null) return
            latest = result
            if (!started && ++metered >= 22) {
                started = true
                handler.post { capture() }
            }
        }
    }

    private fun capture() {
        val acquisition = checkNotNull(raw)
        val opened = checkNotNull(session)
        val reference = checkNotNull(latest)
        val start = SystemClock.elapsedRealtimeNanos()
        Trace.beginAsyncSection("Flash shutter to linear RGB", shot)
        acquisition.capture(opened, reference, worker) { result ->
            try {
                val captured = result.getOrThrow()
                val processing = SystemClock.elapsedRealtimeNanos()
                val processed = RawPipeline.process(captured, options)
                val done = SystemClock.elapsedRealtimeNanos()
                Trace.endAsyncSection("Flash shutter to linear RGB", shot)
                processed.use { image ->
                    val meta = image.frames.single()
                    val timing = checkNotNull(image.singleRaw).timings
                    check(meta.timestampNs == captured.frame.image.timestamp)
                    val line = java.nio.FloatBuffer.allocate(image.width * 3)
                    image.copyRowsTo(line, image.height / 2, 1)
                    check(line.array().all(Float::isFinite) && line.array().any { it != 0f })
                    measureExposureMeter(image, shot)
                    measureDisplayEncoding(image, shot)
                    fun ms(ns: Long) = ns / 1e6
                    Log.i(TAG, String.format(Locale.US,
                        "FIL run=%d requested=%s backend=%s size=%dx%d capture_ms=%.4f worker_ms=%.4f process_ms=%.4f " +
                            "total_ms=%.4f iso=%d exposure_ms=%.4f saturated=%d shading=%s prepare_ms=%.4f highlight_ms=%.4f " +
                            "lsc_ms=%.4f rcd_ms=%.4f transfer_ms=%.4f denoise_ms=%.4f color_ms=%.4f native_ms=%.4f",
                        shot, options.developmentBackend, image.developmentBackend, image.width, image.height,
                        ms(captured.rawReadyNs - start), ms(processing - captured.rawReadyNs), ms(done - processing),
                        ms(done - start), meta.iso, ms(meta.exposureTimeNs), meta.saturatedPhotosites, meta.lensShading,
                        timing.prepareMs, timing.highlightMs, timing.lensShadingMs, timing.demosaicMs, timing.transferMs,
                        timing.denoiseMs, timing.colorMs, timing.totalNativeMs))
                }
                handler.postDelayed({ if (++shot == runs) end() else capture() }, 350)
            } catch (failure: Throwable) {
                Trace.endAsyncSection("Flash shutter to linear RGB", shot)
                end(IllegalStateException("Failed processing a live Camera2 image", failure))
            }
        }
    }

    private fun measureExposureMeter(image: LinearRgbImage, run: Int) {
        val meterStart = SystemClock.elapsedRealtimeNanos()
        val meter = image.meterExposure()
        val meterDone = SystemClock.elapsedRealtimeNanos()
        check(meter.exposureGain.isFinite() && meter.exposureGain > 0f)
        check(meter.sampleCount in 64..65536)
        check(kotlin.math.abs(meter.correctionEv - kotlin.math.log2(meter.exposureGain)) < 1e-4f)
        val biased = image.meterExposure(ExposureMeterOptions(biasEv = 1f))
        check(kotlin.math.abs(biased.correctionEv - (meter.correctionEv + 1f)) < 1e-4f)
        check(kotlin.math.abs(biased.exposureGain - meter.exposureGain * 2f) < 1e-3f * meter.exposureGain)
        val encodeStart = SystemClock.elapsedRealtimeNanos()
        val encoded = image.encodeSrgb8(DisplayTransformOptions(exposureGain = meter.exposureGain))
        val encodeDone = SystemClock.elapsedRealtimeNanos()
        check(encoded.size == image.width * image.height * 3)
        Log.i(TAG, String.format(Locale.US,
            "METER run=%d gain=%.6f correction_ev=%.4f meter_ev=%.4f baseline_ev=%.4f log_avg=%.6f " +
                "p95=%.4f p995=%.4f samples=%d bias_correction_ev=%.4f bias_gain=%.6f " +
                "meter_ms=%.4f encode_meter_ms=%.4f",
            run, meter.exposureGain, meter.correctionEv, meter.meterEv, meter.baselineEv,
            meter.logAverageLuminance, meter.highlightP95, meter.highlightP995, meter.sampleCount,
            biased.correctionEv, biased.exposureGain,
            (meterDone - meterStart) / 1e6, (encodeDone - encodeStart) / 1e6))
    }

    private fun measureDisplayEncoding(image: LinearRgbImage, run: Int) {
        val plainSamples = LongArray(3)
        var plain = ByteArray(0)
        for (i in plainSamples.indices) {
            val start = SystemClock.elapsedRealtimeNanos()
            plain = image.encodeSrgb8(DisplayTransformOptions(dither = false))
            plainSamples[i] = SystemClock.elapsedRealtimeNanos() - start
        }
        check(plain.size == image.width * image.height * 3)
        val ditherSamples = LongArray(3)
        var dithered = ByteArray(0)
        for (i in ditherSamples.indices) {
            val start = SystemClock.elapsedRealtimeNanos()
            dithered = image.encodeSrgb8(DisplayTransformOptions())
            ditherSamples[i] = SystemClock.elapsedRealtimeNanos() - start
        }
        check(dithered.size == plain.size)
        val sum = dithered.sumOf { (it.toInt() and 255).toLong() }
        check(sum > 0L && sum < dithered.size.toLong() * 255L)
        val encodeMs = plainSamples.sorted()[1] / 1e6
        val ditherMs = ditherSamples.sorted()[1] / 1e6
        if (run == 0) {
            val row = java.nio.FloatBuffer.allocate(image.width * 3)
            image.copyRowsTo(row, image.height / 2, 1)
            val pixels = row.array()
            val rowOffset = (image.height / 2) * image.width * 3
            var mismatches = 0
            var maxDifference = 0
            for (x in 0 until image.width) {
                val base = x * 3
                val expected = displayReference(pixels[base], pixels[base + 1], pixels[base + 2])
                for (channel in 0..2) {
                    val actual = plain[rowOffset + base + channel].toInt() and 255
                    val difference = kotlin.math.abs(actual - expected[channel])
                    if (difference > 0) mismatches++
                    maxDifference = maxOf(maxDifference, difference)
                }
            }
            check(maxDifference <= 1) { "Display encoding differs from the reference by $maxDifference" }
            Log.i(TAG, String.format(Locale.US,
                "DISPLAY run=%d size=%dx%d encode_ms=%.4f dither_ms=%.4f row_diff_bytes=%d row_max_diff=%d sum=%d",
                run, image.width, image.height, encodeMs, ditherMs, mismatches, maxDifference, sum))
        } else {
            Log.i(TAG, String.format(Locale.US,
                "DISPLAY run=%d size=%dx%d encode_ms=%.4f dither_ms=%.4f sum=%d",
                run, image.width, image.height, encodeMs, ditherMs, sum))
        }
    }

    // RawLens Basic / Photographic neutral reference for the no-dither comparison row.
    private fun displayReference(r: Float, g: Float, b: Float): IntArray {
        val values = floatArrayOf(maxOf(r, 0f), maxOf(g, 0f), maxOf(b, 0f))
        val peak = maxOf(values[0], maxOf(values[1], values[2]))
        val knee = 0.76f - 0.16f
        if (peak > knee) {
            val d = 1f - knee
            val mapped = 1f - d * (d / (peak + d - knee))
            val scale = mapped / peak
            for (channel in 0..2) values[channel] *= scale
            val white = 1f - 1f / (1f + 0.15f * (peak - mapped))
            for (channel in 0..2) values[channel] += (mapped - values[channel]) * white
        }
        return IntArray(3) { channel ->
            val value = values[channel].coerceIn(0f, 1f)
            val encoded = if (value <= 0.0031308f) 12.92f * value
                          else 1.055f * Math.pow(value.toDouble(), 1.0 / 2.4).toFloat() - 0.055f
            kotlin.math.floor(encoded.coerceIn(0f, 1f) * 255f + 0.5f).toInt()
        }
    }

    private fun end(failure: Exception? = null) {
        if (failure == null) Log.i(TAG, "DONE") else Log.e(TAG, "FAILED", failure)
        runOnUiThread { finish() }
    }

    override fun onSurfaceTextureSizeChanged(texture: SurfaceTexture, width: Int, height: Int) = Unit
    override fun onSurfaceTextureUpdated(texture: SurfaceTexture) = Unit
    override fun onSurfaceTextureDestroyed(texture: SurfaceTexture): Boolean = true

    override fun onDestroy() {
        handler.post {
            session?.close()
            camera?.close()
            raw?.close()
            preview?.release()
            worker.shutdown()
            cameraThread.quitSafely()
        }
        super.onDestroy()
    }

    companion object {
        private const val TAG = "FlashRawV020"
    }
}
