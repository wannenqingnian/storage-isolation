package com.yg.storageisolation.ipc

import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.ByteArrayInputStream
import java.io.ByteArrayOutputStream
import java.io.EOFException
import java.io.IOException

/**
 * Unit tests for the frame codec.
 *
 * These run on the JVM without an Android device because [FrameCodec] has no
 * Android dependencies.
 */
class FrameCodecTest {

    @Test
    fun `encodes a length prefixed frame`() {
        val payload = "hello".toByteArray()
        val frame = FrameCodec.encode(payload)

        assertEquals(payload.size + 4, frame.size)
        assertEquals(payload.size, frame[0].toInt() and 0xFF)
        assertEquals(0, frame[1].toInt() and 0xFF)
        assertEquals(0, frame[2].toInt() and 0xFF)
        assertEquals(0, frame[3].toInt() and 0xFF)
        assertArrayEquals(payload, frame.copyOfRange(4, frame.size))
    }

    @Test
    fun `round trips a payload`() {
        val payload = "storage isolation".toByteArray()
        val encoded = FrameCodec.encode(payload)

        val decoded = FrameCodec.decode(ByteArrayInputStream(encoded))
        assertArrayEquals(payload, decoded)
    }

    @Test
    fun `decodes an empty payload`() {
        val encoded = FrameCodec.encode(ByteArray(0))
        assertEquals(4, encoded.size)

        val decoded = FrameCodec.decode(ByteArrayInputStream(encoded))
        assertEquals(0, decoded.size)
    }

    @Test
    fun `decodes two consecutive frames`() {
        val first = FrameCodec.encode("first".toByteArray())
        val second = FrameCodec.encode("second".toByteArray())
        val stream = ByteArrayInputStream(first + second)

        assertEquals("first", String(FrameCodec.decode(stream)))
        assertEquals("second", String(FrameCodec.decode(stream)))
    }

    @Test
    fun `rejects a payload larger than the limit`() {
        val tooLarge = ByteArray(Protocol.MAX_FRAME_BYTES + 1)
        assertThrows(IllegalArgumentException::class.java) {
            FrameCodec.encode(tooLarge)
        }
    }

    @Test
    fun `rejects a declared size above the limit`() {
        // 0x7FFFFFFF is far above the 4 MiB limit.
        val header = byteArrayOf(0x7F, 0xFF.toByte(), 0xFF.toByte(), 0xFF.toByte())
        assertThrows(IOException::class.java) {
            FrameCodec.decode(ByteArrayInputStream(header))
        }
    }

    @Test
    fun `reports end of stream on a truncated frame`() {
        val encoded = FrameCodec.encode("truncated".toByteArray())
        val truncated = encoded.copyOfRange(0, 6)

        assertThrows(EOFException::class.java) {
            FrameCodec.decode(ByteArrayInputStream(truncated))
        }
    }

    @Test
    fun `writes a frame to a stream`() {
        val output = ByteArrayOutputStream()
        FrameCodec.writeFrame(output, "stream".toByteArray())

        val decoded = FrameCodec.readFrame(ByteArrayInputStream(output.toByteArray()))
        assertEquals("stream", String(decoded))
    }

    @Test
    fun `handles a large payload below the limit`() {
        val payload = ByteArray(1024 * 1024) { (it % 256).toByte() }
        val encoded = FrameCodec.encode(payload)
        assertTrue(encoded.size > payload.size)

        val decoded = FrameCodec.decode(ByteArrayInputStream(encoded))
        assertArrayEquals(payload, decoded)
    }
}
