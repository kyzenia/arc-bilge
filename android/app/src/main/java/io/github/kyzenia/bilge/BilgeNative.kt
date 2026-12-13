package io.github.kyzenia.bilge

/** Bilge's engine (bilge_core.c at the root of the repo), built into the app. */
object BilgeNative {
    init {
        System.loadLibrary("bilge")
    }

    // The same numbers as BilgeResult in bilge_core.h.
    const val OK = 0
    const val BAD_SEED = 1
    const val BAD_KEY = 2
    const val BAD_UTF8 = 3
    const val BAD_CHAR = 4
    const val NOT_PACKED = 5
    const val DAMAGED = 6
    const val NO_MEMORY = 7
    const val KDF_FAILED = 8
    const val BROKEN_LISTS = 9

    /**
     * Encrypts or decrypts [text] (UTF-8) exactly like the desktop version.
     * [info] (5 longs) gets {code, bad character, line, column, offset}, where
     * offset counts the characters before the bad one. Returns the result
     * (UTF-8) when the code is [OK], otherwise null. Takes about a second.
     */
    external fun crypt(
        text: ByteArray,
        seed: ByteArray,
        key: ByteArray,
        decrypt: Boolean,
        info: LongArray,
    ): ByteArray?
}
