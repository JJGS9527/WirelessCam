package com.mg.wirelesscam.media

// The HAL can deliver fixed 30 fps at 30.23 fps (33.08 ms). Sampling it
// against a second 30 Hz clock creates a 66 ms gap about every 4 seconds.
// Keep all frames of a known low-rate session. Limit fast or variable sources.
internal fun previewFpsLimit(fixedFps: Int?): Int =
    if (fixedFps != null && fixedFps in 1..30) 0 else 30

/**
 * Pace only the preview. Anchor the deadline to the output clock so one
 * slightly early sensor frame cannot force us to discard every other frame.
 * Late bursts do not create a catch-up queue. A timestamp reset starts afresh.
 */
internal class FrameCadence(fps: Int) {
    private val period = if (fps > 0) 1_000_000_000L / fps else 0L
    private var previous = Long.MIN_VALUE
    private var due = 0L

    fun accept(timestamp: Long): Boolean {
        if (period == 0L) return true
        if (previous == Long.MIN_VALUE || timestamp < previous || timestamp - due >= period) {
            previous = timestamp
            due = timestamp + period
            return true
        }
        if (timestamp == previous) return false
        previous = timestamp
        if (timestamp + period / 5 < due) return false
        due += period
        return true
    }
}
