// SPDX-FileCopyrightText: 2026 RawLens contributors (portions)
// SPDX-License-Identifier: GPL-3.0-or-later
//
// DNG-style dual-illuminant colour resolution, ported from RawLens
// SceneLinearColorProcessor.kt (matthew777777/RawLens, GPL-3.0-or-later), following
// Adobe DNG 1.7.1 chapter 6 and PhotonCamera's Converter.java dual-illuminant solver.
// The working space is linear sRGB (D65) instead of RawLens' ACEScg.
// See THIRD_PARTY_LICENSES.md.

package app.flash.rawpipeline

import kotlin.math.abs
import kotlin.math.max
import kotlin.math.pow

internal object SceneLinearColorResolver {
    enum class CameraToXyzPolicy { FORWARD_MATRIX, COLOR_MATRIX_BRADFORD_FALLBACK }
    enum class WhiteBalanceSource { AS_SHOT_NEUTRAL, CAMERA2_GAINS }

    class Resolved(
        /** Sensor/camera-space neutral white, normalised so the largest channel is 1. */
        val whiteBalance: DoubleArray,
        /** Row-major camera RGB to linear sRGB without the white-balance diagonal. */
        val cameraToWorking: DoubleArray,
        /** Row-major camera RGB to linear sRGB including the white balance. */
        val cameraToSrgb: DoubleArray,
        val cameraToXyzD50: DoubleArray,
        val interpolationFactor: Double,
        val cameraToXyzPolicy: CameraToXyzPolicy,
        val whiteBalanceSource: WhiteBalanceSource,
        val warnings: List<String>,
    )

    /** CameraMetadata illuminant codes and kelvin values (PhotonCamera Converter.java). */
    val illuminantKelvin: Map<Int, Int> = mapOf(
        1 to 6504, 21 to 6504, 23 to 5003, 20 to 5503, 22 to 7504,
        17 to 2856, 18 to 4874, 19 to 6774, 12 to 6430, 14 to 4230, 15 to 3450,
    )

    /**
     * Resolve the camera-to-linear-sRGB transform from the camera's static DNG-style
     * colour tags and this frame's as-shot neutral (or Camera2 WB gains). Returns null
     * when the camera does not publish usable calibration; callers fall back to the
     * Camera2 as-shot matrix path.
     */
    fun resolve(
        static: CameraColorRepair.StaticColor,
        neutralColorPoint: DoubleArray?,
        camera2Gains: FloatArray?,
    ): Resolved? {
        val warnings = mutableListOf<String>()
        val (neutral, neutralSource) = resolveNeutral(neutralColorPoint, camera2Gains, warnings) ?: return null
        val analogBalance = Matrix3.IDENTITY
        val calibration1 = matrixOrNull(static.calibration1)
        val calibration2 = matrixOrNull(static.calibration2)
        val calibrations = matrixPair(calibration1, calibration2, Matrix3.IDENTITY, "CameraCalibration", warnings)
        val forward1 = matrixOrNull(static.forwardMatrix1)?.normalizedForward()
        val forward2 = matrixOrNull(static.forwardMatrix2)?.normalizedForward()
        val color1 = matrixOrNull(static.colorMatrix1)
        val color2 = matrixOrNull(static.colorMatrix2)

        val interpolation = findInterpolationFactor(
            static.illuminant1, static.illuminant2, calibrations.first, calibrations.second,
            analogBalance, color1, color2, neutral,
        ) ?: run {
            warnings += "Dual-illuminant interpolation unavailable; using matrix set 1"
            0.0
        }

        val calibration = Matrix3.lerp(calibrations.first, calibrations.second, interpolation)
        val analogCalibration = analogBalance * calibration
        val inverseAnalogCalibration = analogCalibration.inverseOrNull() ?: return null
        val referenceNeutral = inverseAnalogCalibration * neutral
        if (!validNeutral(referenceNeutral)) return null
        val neutralScale = referenceNeutral.maxComponent()
        val whiteBalance = Vec3(
            neutralScale / referenceNeutral.x,
            neutralScale / referenceNeutral.y,
            neutralScale / referenceNeutral.z,
        )

        val forwardPair = validPairOrNull(forward1, forward2, "ForwardMatrix", warnings)
        val cameraToXyz: Matrix3
        val policy: CameraToXyzPolicy
        if (forwardPair != null) {
            val forward = Matrix3.lerp(forwardPair.first, forwardPair.second, interpolation)
            cameraToXyz = forward * Matrix3.diagonal(whiteBalance) * inverseAnalogCalibration
            policy = CameraToXyzPolicy.FORWARD_MATRIX
        } else {
            warnings += "ForwardMatrix missing or invalid; using ColorMatrix plus linear Bradford"
            val colorPair = validPairOrNull(color1, color2, "ColorMatrix", warnings) ?: return null
            val xyzToCamera = analogCalibration * Matrix3.lerp(colorPair.first, colorPair.second, interpolation)
            val cameraToSourceXyz = xyzToCamera.inverseOrNull() ?: return null
            val sourceWhite = cameraToSourceXyz * neutral
            if (!validNeutral(sourceWhite)) return null
            cameraToXyz = bradfordAdaptation(sourceWhite.normalizedY(), D50) * cameraToSourceXyz
            policy = CameraToXyzPolicy.COLOR_MATRIX_BRADFORD_FALLBACK
        }
        if (!cameraToXyz.isFinite()) return null

        val cameraToSrgb = XYZ_D65_TO_LINEAR_SRGB * D50_TO_D65 * cameraToXyz
        if (!cameraToSrgb.isFinite()) return null
        val srgb = cameraToSrgb.values()
        val wb = whiteBalance.values()
        if (wb.any { !it.isFinite() || it <= 0.0 }) return null
        val working = DoubleArray(9) { srgb[it] / wb[it % 3] }
        if (working.any { !it.isFinite() }) return null
        return Resolved(wb, working, srgb, cameraToXyz.values(), interpolation, policy, neutralSource, warnings.toList())
    }

    private fun resolveNeutral(
        neutralColorPoint: DoubleArray?,
        camera2Gains: FloatArray?,
        warnings: MutableList<String>,
    ): Pair<Vec3, WhiteBalanceSource>? {
        neutralColorPoint?.takeIf(::validTriple)?.let {
            val neutral = Vec3(it[0], it[1], it[2])
            if (validNeutral(neutral)) return neutral to WhiteBalanceSource.AS_SHOT_NEUTRAL
        }
        camera2Gains?.takeIf { gains ->
            gains.size == 4 && gains.all { it.isFinite() && it > 0f }
        }?.let { gains ->
            warnings += "AsShotNeutral missing or invalid; derived neutral from Camera2 WB gains"
            val green = 0.5 * (gains[1] + gains[2])
            return Vec3(1.0 / gains[0], 1.0 / green, 1.0 / gains[3]) to WhiteBalanceSource.CAMERA2_GAINS
        }
        return null
    }

    /** A Camera2 ColorSpaceTransform in row-major order (matrix[row * 3 + column] = getElement(column, row)). */
    private fun matrixOrNull(values: DoubleArray?): Matrix3? {
        val rowMajor = values ?: return null
        if (rowMajor.size != 9 || rowMajor.any { !it.isFinite() }) return null
        return Matrix3(rowMajor).takeIf { it.isUsable() }
    }

    private fun matrixPair(
        first: Matrix3?, second: Matrix3?, default: Matrix3, name: String, warnings: MutableList<String>,
    ): Pair<Matrix3, Matrix3> = when {
        first != null && second != null -> first to second
        first != null -> {
            warnings += "$name 2 missing or invalid; reusing $name 1"
            first to first
        }
        second != null -> {
            warnings += "$name 1 missing or invalid; reusing $name 2"
            second to second
        }
        else -> {
            warnings += "$name missing or invalid; using DNG identity default"
            default to default
        }
    }

    private fun validPairOrNull(
        first: Matrix3?, second: Matrix3?, name: String, warnings: MutableList<String>,
    ): Pair<Matrix3, Matrix3>? = when {
        first != null && second != null -> first to second
        first != null -> {
            warnings += "$name 2 missing or invalid; reusing $name 1"
            first to first
        }
        second != null -> {
            warnings += "$name 1 missing or invalid; reusing $name 2"
            second to second
        }
        else -> null
    }

    private fun findInterpolationFactor(
        illuminant1: Int?, illuminant2: Int?, calibration1: Matrix3, calibration2: Matrix3,
        analogBalance: Matrix3, color1: Matrix3?, color2: Matrix3?, cameraNeutral: Vec3,
    ): Double? {
        val temperature1 = illuminantKelvin[illuminant1] ?: return null
        val temperature2 = illuminantKelvin[illuminant2] ?: return null
        if (temperature1 == temperature2) return 0.0
        val cm1 = color1?.normalizedForward() ?: return null
        val cm2 = color2?.normalizedForward() ?: return null
        val xyzToCamera1 = analogBalance * calibration1 * cm1
        val xyzToCamera2 = analogBalance * calibration2 * cm2
        var factor = 0.5
        var previous = factor
        var difference = Double.MAX_VALUE
        var remaining = 30
        val lower = minOf(temperature1, temperature2).toDouble()
        val upper = maxOf(temperature1, temperature2).toDouble()
        while (difference > 0.0001 && remaining-- > 0) {
            val inverse = Matrix3.lerp(xyzToCamera1, xyzToCamera2, factor).inverseOrNull() ?: return null
            val xyz = inverse * cameraNeutral
            val sum = xyz.x + xyz.y + xyz.z
            if (!sum.isFinite() || abs(sum) < MATRIX_EPSILON) return null
            val x = xyz.x / sum
            val y = xyz.y / sum
            val denominator = y - 0.1858
            if (abs(denominator) < MATRIX_EPSILON) return null
            val n = (x - 0.332) / denominator
            val cct = -449.0 * n.pow(3) + 3525.0 * n.pow(2) - 6823.3 * n + 5520.33
            if (!cct.isFinite() || cct <= 0.0) return null
            factor = when {
                cct <= lower -> 1.0
                cct >= upper -> 0.0
                else -> ((1.0 / cct) - (1.0 / upper)) / ((1.0 / lower) - (1.0 / upper))
            }
            if (lower == temperature1.toDouble()) factor = 1.0 - factor
            factor = 0.5 * (factor + previous)
            difference = abs(previous - factor)
            previous = factor
        }
        return factor.takeIf { it.isFinite() && it in 0.0..1.0 }
    }

    private fun bradfordAdaptation(sourceWhite: Vec3, destinationWhite: Vec3): Matrix3 {
        val sourceCone = BRADFORD * sourceWhite
        val destinationCone = BRADFORD * destinationWhite
        require(validNeutral(sourceCone) && validNeutral(destinationCone)) {
            "Bradford adaptation received an invalid white point"
        }
        return BRADFORD_INVERSE * Matrix3.diagonal(
            Vec3(
                destinationCone.x / sourceCone.x,
                destinationCone.y / sourceCone.y,
                destinationCone.z / sourceCone.z,
            )
        ) * BRADFORD
    }

    private fun validTriple(values: DoubleArray): Boolean =
        values.size == 3 && values.all(Double::isFinite)

    private fun validNeutral(value: Vec3): Boolean =
        value.isFinite() && value.x > MATRIX_EPSILON && value.y > MATRIX_EPSILON && value.z > MATRIX_EPSILON

    private const val MATRIX_EPSILON = 1e-10

    private val D50 = Vec3(0.96422, 1.0, 0.82521)
    private val D65 = Vec3(0.95047, 1.0, 1.08883)
    private val BRADFORD = Matrix3(doubleArrayOf(
        0.8951, 0.2664, -0.1614,
        -0.7502, 1.7135, 0.0367,
        0.0389, -0.0685, 1.0296,
    ))
    private val BRADFORD_INVERSE = checkNotNull(BRADFORD.inverseOrNull())
    private val D50_TO_D65 = bradfordAdaptation(D50, D65)
    private val XYZ_D65_TO_LINEAR_SRGB = Matrix3(doubleArrayOf(
        3.2404541621141045, -1.537138512797716, -0.498531409556016,
        -0.969266030505187, 1.8760108454466944, 0.0415560175303498,
        0.0556434309591147, -0.2040259135167538, 1.0572251882231791,
    ))
}

internal data class Vec3(val x: Double, val y: Double, val z: Double) {
    operator fun times(scale: Double) = Vec3(x * scale, y * scale, z * scale)
    fun values() = doubleArrayOf(x, y, z)
    fun isFinite() = x.isFinite() && y.isFinite() && z.isFinite()
    fun maxComponent() = max(x, max(y, z))
    fun normalizedY() = this * (1.0 / y)

    companion object {
        val ONE = Vec3(1.0, 1.0, 1.0)
    }
}

internal class Matrix3(values: DoubleArray) {
    private val m = values.copyOf()

    init {
        require(m.size == 9)
    }

    fun values() = m.copyOf()
    fun isFinite() = m.all(Double::isFinite)
    fun isUsable() = isFinite() && inverseOrNull() != null

    operator fun times(vector: Vec3) = Vec3(
        m[0] * vector.x + m[1] * vector.y + m[2] * vector.z,
        m[3] * vector.x + m[4] * vector.y + m[5] * vector.z,
        m[6] * vector.x + m[7] * vector.y + m[8] * vector.z,
    )

    operator fun times(other: Matrix3): Matrix3 = Matrix3(DoubleArray(9) { index ->
        val row = index / 3
        val column = index % 3
        (0..2).sumOf { k -> m[row * 3 + k] * other.m[k * 3 + column] }
    })

    fun inverseOrNull(): Matrix3? {
        val a00 = m[0]; val a01 = m[1]; val a02 = m[2]
        val a10 = m[3]; val a11 = m[4]; val a12 = m[5]
        val a20 = m[6]; val a21 = m[7]; val a22 = m[8]
        val t00 = a11 * a22 - a21 * a12
        val t01 = a21 * a02 - a01 * a22
        val t02 = a01 * a12 - a11 * a02
        val t10 = a20 * a12 - a10 * a22
        val t11 = a00 * a22 - a20 * a02
        val t12 = a10 * a02 - a00 * a12
        val t20 = a10 * a21 - a20 * a11
        val t21 = a20 * a01 - a00 * a21
        val t22 = a00 * a11 - a10 * a01
        val determinant = a00 * t00 + a01 * t10 + a02 * t20
        if (!determinant.isFinite() || abs(determinant) < 1e-10) return null
        return Matrix3(doubleArrayOf(
            t00 / determinant, t01 / determinant, t02 / determinant,
            t10 / determinant, t11 / determinant, t12 / determinant,
            t20 / determinant, t21 / determinant, t22 / determinant,
        )).takeIf(Matrix3::isFinite)
    }

    fun normalizedForward(): Matrix3? {
        val white = this * Vec3.ONE
        if (!white.isFinite() || abs(white.x) < 1e-10 || abs(white.y) < 1e-10 || abs(white.z) < 1e-10) return null
        return diagonal(Vec3(D50_X / white.x, 1.0 / white.y, D50_Z / white.z)) * this
    }

    companion object {
        val IDENTITY = Matrix3(doubleArrayOf(
            1.0, 0.0, 0.0,
            0.0, 1.0, 0.0,
            0.0, 0.0, 1.0,
        ))

        fun diagonal(value: Vec3) = Matrix3(doubleArrayOf(
            value.x, 0.0, 0.0,
            0.0, value.y, 0.0,
            0.0, 0.0, value.z,
        ))

        fun lerp(first: Matrix3, second: Matrix3, factor: Double) = Matrix3(
            DoubleArray(9) { index -> first.m[index] * (1.0 - factor) + second.m[index] * factor }
        )

        private const val D50_X = 0.96422
        private const val D50_Z = 0.82521
    }
}
