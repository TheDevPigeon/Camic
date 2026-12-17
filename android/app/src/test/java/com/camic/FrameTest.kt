package com.camic

import org.junit.Assert.assertArrayEquals
import org.junit.Test

class FrameTest {
    @Test
    fun encodesTypeBigEndianLengthAndPayload() {
        val out = Frame.encode(Frame.VIDEO, byteArrayOf(9, 8, 7, 6), 3)
        assertArrayEquals(byteArrayOf(1, 0, 0, 0, 3, 9, 8, 7), out)
    }

    @Test
    fun encodesLengthsAbove255() {
        val out = Frame.encode(Frame.AUDIO, ByteArray(960))
        assertArrayEquals(byteArrayOf(0, 0, 0, 3, 0xC0.toByte()), out.copyOf(5))
    }
}
