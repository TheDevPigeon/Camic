package com.camic

import java.nio.ByteBuffer

/** Wire format shared with windows/core.h: [type u8][length u32 big-endian][payload]. */
object Frame {
    const val AUDIO = 0
    const val VIDEO = 1
    const val CONFIG = 2

    fun encode(type: Int, data: ByteArray, len: Int = data.size): ByteArray =
        ByteBuffer.allocate(5 + len).put(type.toByte()).putInt(len).put(data, 0, len).array()
}
