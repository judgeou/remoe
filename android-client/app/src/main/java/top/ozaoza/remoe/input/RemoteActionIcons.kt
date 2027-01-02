package top.ozaoza.remoe.input

import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.Path
import android.graphics.RectF
import kotlin.math.cos
import kotlin.math.sin

/**
 * Glyphs for the remote-session action buttons.
 *
 * ## Why these are drawn instead of shipped
 *
 * Two alternatives were rejected on purpose:
 *
 *  * **Vector drawable assets** would need path data for a dozen icons. Hand-written path strings
 *    cannot be checked without looking at them, and a wrong one is a garbled shape — the same class
 *    of "looks fine in the diff, wrong on the device" failure this project keeps paying for.
 *  * **Font glyphs** (`"⌨"`, `"⏻"`, …) depend on what the device's font happens to cover. A missing
 *    glyph renders as a tofu box, and the coverage differs per OEM.
 *
 * Primitives (`drawLine` / `drawCircle` / `drawArc`) have no such failure mode: every coordinate
 * below is a number in a 0..1 box, so the shape can be reasoned about — and corrected — by reading
 * it, and it renders identically everywhere.
 *
 * Everything is authored in a **normalised 0..1 square** and scaled by [draw]. Coordinates are the
 * centre of the stroke, so a shape touching 0.06..0.94 stays inside the box.
 */
enum class RemoteActionIcon {
    /** 性能 — a rising bar chart. */
    PERFORMANCE,
    /** 滚轮速度 — a mouse with its wheel. */
    SCROLL_SPEED,
    /** 键盘 — a keypad. */
    KEYBOARD,
    /** 快捷键 — a lightning bolt. */
    SHORTCUT,
    /** 触屏 — a tap target (concentric rings + centre dot), i.e. "the finger goes straight through". */
    TOUCH,
    /** 旋转 — a circular arrow. */
    ROTATE,
    /** 分辨率 — a monitor with a resize arrow inside. */
    RESOLUTION,
    /** 屏幕 — two overlapping screens (pick which one to capture). */
    SCREEN,
    /** 编解码 — a chip with pins. */
    CODEC,
    /** 声音 — one speaker, with waves or a mute cross. */
    SOUND,
    MUTED,
    /** 打字 — a capital T with a caret under it. */
    TYPING,
    /** 剪贴板 — a clipboard with a sheet of paper clipped to it. */
    CLIPBOARD,
    /** 断开 — the power symbol. */
    DISCONNECT,
    /** 展开 — three dots, the closed state of the menu button. */
    MORE,
    /** 收起 — a cross, the open state of the menu button. */
    CLOSE,
    ;

    fun draw(canvas: Canvas, size: Float, color: Int, occluder: Int) {
        val pen = Pen(canvas, size, color, occluder)
        when (this) {
            PERFORMANCE -> {
                pen.line(0.18f, 0.82f, 0.84f, 0.82f)
                pen.line(0.30f, 0.82f, 0.30f, 0.60f)
                pen.line(0.50f, 0.82f, 0.50f, 0.42f)
                pen.line(0.70f, 0.82f, 0.70f, 0.22f)
            }
            SCROLL_SPEED -> {
                pen.roundRect(0.28f, 0.14f, 0.72f, 0.86f, 0.22f)
                pen.line(0.50f, 0.26f, 0.50f, 0.42f)
            }
            KEYBOARD -> {
                pen.roundRect(0.10f, 0.30f, 0.90f, 0.70f, 0.09f)
                for (x in listOf(0.28f, 0.50f, 0.72f)) {
                    pen.dot(x, 0.43f, 0.045f)
                    pen.dot(x, 0.57f, 0.045f)
                }
            }
            SHORTCUT -> pen.polygon(
                listOf(
                    0.58f to 0.10f, 0.30f to 0.54f, 0.48f to 0.54f,
                    0.42f to 0.90f, 0.70f to 0.46f, 0.52f to 0.46f,
                ),
            )
            TOUCH -> {
                pen.circle(0.50f, 0.50f, 0.34f)
                pen.circle(0.50f, 0.50f, 0.19f)
                pen.dot(0.50f, 0.50f, 0.075f)
            }
            ROTATE -> {
                pen.arc(0.16f, 0.16f, 0.84f, 0.84f, 30f, 290f)
                // The arc ends at 320°, so the head belongs there, not at its start.
                pen.head(0.5f, 0.5f, 0.34f, 320f)
            }
            RESOLUTION -> {
                pen.roundRect(0.08f, 0.16f, 0.92f, 0.68f, 0.07f)
                pen.line(0.50f, 0.68f, 0.50f, 0.82f)
                pen.line(0.32f, 0.84f, 0.68f, 0.84f)
                pen.line(0.32f, 0.54f, 0.68f, 0.30f)
                pen.line(0.32f, 0.54f, 0.46f, 0.54f)
                pen.line(0.32f, 0.54f, 0.32f, 0.40f)
                pen.line(0.68f, 0.30f, 0.54f, 0.30f)
                pen.line(0.68f, 0.30f, 0.68f, 0.44f)
            }
            SCREEN -> {
                pen.roundRect(0.08f, 0.14f, 0.62f, 0.52f, 0.07f)
                pen.occlude(0.34f, 0.34f, 0.94f, 0.76f, 0.07f)
                pen.roundRect(0.34f, 0.34f, 0.94f, 0.76f, 0.07f)
                pen.line(0.64f, 0.76f, 0.64f, 0.88f)
                pen.line(0.48f, 0.90f, 0.80f, 0.90f)
            }
            CODEC -> {
                pen.roundRect(0.24f, 0.24f, 0.76f, 0.76f, 0.10f)
                for (at in listOf(0.37f, 0.50f, 0.63f)) {
                    pen.line(at, 0.10f, at, 0.24f)
                    pen.line(at, 0.76f, at, 0.90f)
                    pen.line(0.10f, at, 0.24f, at)
                    pen.line(0.76f, at, 0.90f, at)
                }
            }
            SOUND, MUTED -> {
                pen.polygon(listOf(
                    0.10f to 0.37f, 0.27f to 0.37f, 0.49f to 0.18f,
                    0.49f to 0.82f, 0.27f to 0.63f, 0.10f to 0.63f,
                ))
                if (this == SOUND) {
                    pen.arc(0.30f, 0.30f, 0.70f, 0.70f, -45f, 90f)
                    pen.arc(0.13f, 0.13f, 0.87f, 0.87f, -45f, 90f)
                } else {
                    pen.line(0.65f, 0.39f, 0.87f, 0.61f)
                    pen.line(0.65f, 0.61f, 0.87f, 0.39f)
                }
            }
            TYPING -> {
                pen.line(0.24f, 0.24f, 0.76f, 0.24f)
                pen.line(0.50f, 0.24f, 0.50f, 0.74f)
                // The caret line underneath is what makes this read as "typing" rather than "text";
                // a plain T on its own is ambiguous next to the keyboard glyph.
                pen.line(0.24f, 0.90f, 0.76f, 0.90f)
            }
            CLIPBOARD -> {
                // A clipboard sheet with its clamp. The two lines are deliberately inside the
                // sheet: without them the glyph reads as a plain rounded rectangle next to 屏幕.
                pen.roundRect(0.20f, 0.14f, 0.80f, 0.90f, 0.09f)
                pen.roundRect(0.38f, 0.06f, 0.62f, 0.24f, 0.05f)
                pen.line(0.34f, 0.44f, 0.66f, 0.44f)
                pen.line(0.34f, 0.61f, 0.66f, 0.61f)
                pen.line(0.34f, 0.78f, 0.56f, 0.78f)
            }
            DISCONNECT -> {
                pen.arc(0.16f, 0.16f, 0.84f, 0.84f, -60f, 300f)
                pen.line(0.50f, 0.10f, 0.50f, 0.50f)
            }
            MORE -> {
                pen.dot(0.50f, 0.26f, 0.070f)
                pen.dot(0.50f, 0.50f, 0.070f)
                pen.dot(0.50f, 0.74f, 0.070f)
            }
            CLOSE -> {
                pen.line(0.28f, 0.28f, 0.72f, 0.72f)
                pen.line(0.72f, 0.28f, 0.28f, 0.72f)
            }
        }
    }

    /**
     * Everything the glyphs need, in one place.
     *
     * [occluder] exists for [SCREEN] alone: the front screen has to hide the part of the back one it
     * covers, and "hide" means painting over it with the button's own background colour — the only
     * colour that is guaranteed to match whatever is behind the icon.
     */
    private class Pen(canvas: Canvas, val size: Float, color: Int, occluder: Int) {
        private val stroke = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            this.color = color
            style = Paint.Style.STROKE
            strokeWidth = size * 0.085f
            strokeCap = Paint.Cap.ROUND
            strokeJoin = Paint.Join.ROUND
        }
        private val fill = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            this.color = color
            style = Paint.Style.FILL
        }
        private val occludePaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            this.color = if (Color.alpha(occluder) == 0) Color.TRANSPARENT else occluder
            style = Paint.Style.FILL
        }
        private val bounds = RectF()
        private val path = Path()
        private val target = canvas

        fun line(x1: Float, y1: Float, x2: Float, y2: Float) =
            target.drawLine(x1 * size, y1 * size, x2 * size, y2 * size, stroke)

        fun dot(cx: Float, cy: Float, radius: Float) =
            target.drawCircle(cx * size, cy * size, radius * size, fill)

        fun circle(cx: Float, cy: Float, radius: Float) =
            target.drawCircle(cx * size, cy * size, radius * size, stroke)

        fun roundRect(left: Float, top: Float, right: Float, bottom: Float, radius: Float) {
            bounds.set(left * size, top * size, right * size, bottom * size)
            target.drawRoundRect(bounds, radius * size, radius * size, stroke)
        }

        fun occlude(left: Float, top: Float, right: Float, bottom: Float, radius: Float) {
            bounds.set(left * size, top * size, right * size, bottom * size)
            // A little overlap so the stroke of the shape in front never shows a hairline seam.
            val grow = stroke.strokeWidth
            bounds.inset(-grow, -grow)
            target.drawRoundRect(bounds, radius * size, radius * size, occludePaint)
        }

        fun arc(
            left: Float,
            top: Float,
            right: Float,
            bottom: Float,
            startDegrees: Float,
            sweepDegrees: Float,
        ) {
            bounds.set(left * size, top * size, right * size, bottom * size)
            target.drawArc(bounds, startDegrees, sweepDegrees, false, stroke)
        }

        fun polygon(points: List<Pair<Float, Float>>) {
            path.reset()
            points.forEachIndexed { index, (x, y) ->
                if (index == 0) path.moveTo(x * size, y * size) else path.lineTo(x * size, y * size)
            }
            path.close()
            target.drawPath(path, fill)
        }

        /** Small filled triangle sitting on a circle of [radius] at [degrees] — an arrowhead. */
        fun head(cx: Float, cy: Float, radius: Float, degrees: Float) {
            val angle = Math.toRadians(degrees.toDouble())
            val tipX = cx + radius * cos(angle).toFloat()
            val tipY = cy + radius * sin(angle).toFloat()
            val spread = 0.16f
            val backAngle = angle + Math.PI - 0.5
            val backAngle2 = angle + Math.PI + 0.5
            path.reset()
            path.moveTo(tipX * size, tipY * size)
            path.lineTo(
                (tipX + spread * cos(backAngle).toFloat()) * size,
                (tipY + spread * sin(backAngle).toFloat()) * size,
            )
            path.lineTo(
                (tipX + spread * cos(backAngle2).toFloat()) * size,
                (tipY + spread * sin(backAngle2).toFloat()) * size,
            )
            path.close()
            target.drawPath(path, fill)
        }
    }
}
