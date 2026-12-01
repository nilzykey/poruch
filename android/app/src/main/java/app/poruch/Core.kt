package app.poruch

/** JNI bindings of the shared C++ core. See core/include/poruch.h. */
object Core {
    init { System.loadLibrary("poruchjni") }
    const val MUTED = 0; const val DENOISE = 1; const val OWN_VOICE = 2; const val SENSITIVITY = 3; const val VOLUME = 4
    external fun create(code: ByteArray): Long
    external fun destroy(h: Long)
    external fun set(h: Long, what: Int, v: Float)
    external fun capture(h: Long, a: FloatArray, n: Int, rate: Int)
    external fun render(h: Long, a: FloatArray, n: Int)
    external fun nextPacket(h: Long): ByteArray?
    external fun receive(h: Long, a: ByteArray, n: Int): Int
    external fun hello(h: Long, text: ByteArray)
    external fun peerText(h: Long): ByteArray
    external fun stats(h: Long): FloatArray
}
