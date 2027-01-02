package top.ozaoza.remoe.rtc

import android.media.MediaCodecInfo
import android.media.MediaCodecList
import android.media.MediaFormat
import android.os.Build
import android.view.Display

/** Runtime capabilities only; starting and rendering on the caller’s Surface is checked separately. */
object Hdr10Support {
    internal const val AV1 = 1
    internal const val HEVC = 2

    fun hasHdrDisplay(display: Display?): Boolean = try {
        Build.VERSION.SDK_INT >= Build.VERSION_CODES.UPSIDE_DOWN_CAKE && display != null &&
            display.isValid && Display.HdrCapabilities.HDR_TYPE_HDR10 in display.mode.supportedHdrTypes
    } catch (_: Exception) {
        false
    }

    fun codecMask(display: Display?, width: Int, height: Int, fps: Int): Int {
        if (!hasHdrDisplay(display) || width <= 0 || height <= 0 || fps <= 0) return 0
        return try {
            val codecs = MediaCodecList(MediaCodecList.REGULAR_CODECS).codecInfos
            var mask = 0
            for (bit in intArrayOf(AV1, HEVC)) {
                if (decoders(bit, width, height, fps, codecs).isNotEmpty()) mask = mask or bit
            }
            mask
        } catch (_: Exception) {
            0
        }
    }

    internal data class Decoder(val name: String, val lowLatency: Boolean)

    internal fun mime(codecBit: Int): String = when (codecBit) {
        AV1 -> MediaFormat.MIMETYPE_VIDEO_AV1
        HEVC -> MediaFormat.MIMETYPE_VIDEO_HEVC
        else -> throw IllegalArgumentException("不支持的 HDR10 编码格式")
    }

    internal fun format(codecBit: Int, width: Int, height: Int, fps: Int): MediaFormat =
        MediaFormat.createVideoFormat(mime(codecBit), width, height).apply {
            setInteger(MediaFormat.KEY_FRAME_RATE, fps)
            setInteger(MediaFormat.KEY_PROFILE, when (codecBit) {
                AV1 -> MediaCodecInfo.CodecProfileLevel.AV1ProfileMain10HDR10
                HEVC -> MediaCodecInfo.CodecProfileLevel.HEVCProfileMain10HDR10
                else -> error("不支持的 HDR10 编码格式")
            })
        }

    internal fun decoders(
        codecBit: Int,
        width: Int,
        height: Int,
        fps: Int,
        codecs: Array<MediaCodecInfo> = MediaCodecList(MediaCodecList.REGULAR_CODECS).codecInfos,
    ): List<Decoder> {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.Q || width <= 0 || height <= 0 || fps <= 0) {
            return emptyList()
        }
        val mime = mime(codecBit)
        val requested = format(codecBit, width, height, fps)
        val profile = requested.getInteger(MediaFormat.KEY_PROFILE)
        return codecs.mapNotNull { info ->
            if (info.isEncoder || !info.isHardwareAccelerated || info.isSoftwareOnly) return@mapNotNull null
            val actualMime = info.supportedTypes.firstOrNull { it.equals(mime, ignoreCase = true) }
                ?: return@mapNotNull null
            val caps = info.getCapabilitiesForType(actualMime)
            val video = caps.videoCapabilities ?: return@mapNotNull null
            if (caps.profileLevels.none { it.profile == profile } ||
                !video.areSizeAndRateSupported(width, height, fps.toDouble()) ||
                !caps.isFormatSupported(requested)
            ) return@mapNotNull null

            // Performance points, when published, are the decoder’s guaranteed real-time limits.
            val points = video.supportedPerformancePoints
            if (points != null) {
                val point = MediaCodecInfo.VideoCapabilities.PerformancePoint(width, height, fps)
                if (points.none { it.covers(point) }) return@mapNotNull null
            }
            val lowLatency = Build.VERSION.SDK_INT >= Build.VERSION_CODES.R &&
                caps.isFeatureSupported(MediaCodecInfo.CodecCapabilities.FEATURE_LowLatency)
            Decoder(info.name, lowLatency)
        }.sortedByDescending { it.lowLatency }
    }
}
