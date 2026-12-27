package com.mg.wirelesscam.core

import android.content.Context
import android.content.SharedPreferences
import org.json.JSONObject
import java.security.SecureRandom
import java.util.UUID

internal fun normalizePin(value: String?): String? {
    if (value == null || value.length != 6) return null
    return buildString {
        for (digit in value) append(digit.digitToIntOrNull() ?: return null)
    }
}

/** Persistent app data: pairing code, paired-computer tokens, last camera settings. */
class Prefs(ctx: Context) {
    private val sp: SharedPreferences = ctx.getSharedPreferences("wcam", Context.MODE_PRIVATE)
    private val rnd = SecureRandom()

    // A public routing hint. Never announce the complete transfer ID or a pairing secret.
    val pairingHint: String get() = sourceId.replace("-", "").take(12)

    // A local job can be resumed only on its source installation, even after an address change.
    val sourceId: String by lazy {
        sp.getString("sourceId", null) ?: UUID.randomUUID().toString().also {
            sp.edit().putString("sourceId", it).apply()
        }
    }

    /** Six-digit code shown on the phone; a computer must send it once to pair. */
    val pin: String
        @Synchronized get() {
            val saved = sp.getString(KEY_PIN, null)
            val normalized = normalizePin(saved) ?: return newPin()
            if (saved != normalized) sp.edit().putString(KEY_PIN, normalized).apply()
            return normalized
        }

    @Synchronized
    fun newPin(): String {
        // Both the Windows entry field and the wire protocol use ASCII digits.
        val p = rnd.nextInt(1_000_000).toString().padStart(6, '0')
        sp.edit().putString(KEY_PIN, p).apply()
        return p
    }

    /** Creates a token for a newly paired computer. At most [MAX_TOKENS] are kept. */
    @Synchronized
    fun newToken(): String {
        val bytes = ByteArray(24)
        rnd.nextBytes(bytes)
        val token = bytes.joinToString("") { "%02x".format(it) }
        val list = tokens().toMutableList()
        list.add(0, token)
        sp.edit().putString(KEY_TOKENS, list.take(MAX_TOKENS).joinToString(",")).apply()
        return token
    }

    fun isValidToken(token: String?): Boolean = !token.isNullOrEmpty() && token in tokens()

    /** Forgets every paired computer (they will need the pairing code again). */
    fun clearTokens() {
        sp.edit().remove(KEY_TOKENS).apply()
    }

    private fun tokens(): List<String> = sp.getString(KEY_TOKENS, "")!!.split(',').filter { it.isNotEmpty() }

    fun loadSettings(): CamSettings = try {
        sp.getString(KEY_SETTINGS, null)?.let { CamSettings().merge(JSONObject(it)) } ?: CamSettings()
    } catch (_: Exception) {
        CamSettings()
    }

    fun saveSettings(s: CamSettings) {
        sp.edit().putString(KEY_SETTINGS, s.toJson().toString()).apply()
    }

    fun loadString(key: String): String? = sp.getString(key, null)

    fun saveString(key: String, value: String) {
        sp.edit().putString(key, value).apply()
    }

    companion object {
        private const val KEY_PIN = "pin"
        private const val KEY_TOKENS = "tokens"
        private const val KEY_SETTINGS = "settings"
        private const val MAX_TOKENS = 5
    }
}
