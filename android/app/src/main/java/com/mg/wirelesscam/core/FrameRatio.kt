package com.mg.wirelesscam.core

/** User-facing ratios are in display order. Codecs use landscape pixels plus
 * the standard clockwise display matrix for portrait (also on iPhone). */
object FrameRatio {
    const val NATIVE = "native"
    val choices = listOf("16:9", "9:16", "1:1", "4:3", "3:4")
    fun mode(ratio: String, fallback: String = CamSettings.FRAME_AUTO) = when (ratio) {
        "16:9", "4:3", "1:1" -> CamSettings.FRAME_LANDSCAPE
        "9:16", "3:4" -> CamSettings.FRAME_PORTRAIT
        else -> fallback
    }

    fun family(ratio: String) = when (ratio) {
        "9:16" -> "16:9"
        "3:4" -> "4:3"
        else -> ratio
    }

    /** Integer ratio in codec order. */
    fun units(ratio: String, w: Int, h: Int): Pair<Int, Int> = when (family(ratio)) {
        "16:9" -> 16 to 9
        "4:3" -> 4 to 3
        "1:1" -> 1 to 1
        else -> {
            require(w > 0 && h > 0)
            var a = w
            var b = h
            while (b != 0) { val r = a % b; a = b; b = r }
            w / a to h / a
        }
    }

    /** Keep the largest exact even dimensions inside the chosen format. */
    fun coded(ratio: String, w: Int, h: Int): Pair<Int, Int> {
        if (ratio == NATIVE) return w to h
        val (a,b) = units(ratio, w, h)
        val n = minOf(w / a, h / b) / 2 * 2
        require(n > 0)
        return n * a to n * b
    }
}
