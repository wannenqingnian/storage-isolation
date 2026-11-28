package com.yg.storageisolation.ipc

import java.io.EOFException
import java.io.IOException
import java.io.InputStream
import java.io.OutputStream

/**
 * Frame codec for the daemon IPC channel.
 *
 * Wire format: a 32 bit little endian byte count followed by exactly that
 * many payload bytes. The payload is a serialized
 * `yg.storage_isolation.v1.Envelope`.
 *
 * This class is deliberately free of Android dependencies so it can be unit
 * tested on the JVM.
 */
object FrameCodec {

    /**
     * Encodes [payload] into a length prefixed frame.
     *
     * @throws IllegalArgumentException when the payload exceeds
     *   [Protocol.MAX_FRAME_BYTES].
     */
    fun encode(payload: ByteArray): ByteArray {
        require(payload.size <= Protocol.MAX_FRAME_BYTES) {
            "payload too large: ${payload.size} > ${Protocol.MAX_FRAME_BYTES}"
        }
        val frame = ByteArray(4 + payload.size)
        writeIntLe(frame, 0, payload.size)
        payload.copyInto(frame, 4)
        return frame
    }

    /**
     * Reads exactly one frame from [input].
     *
     * @throws EOFException when the stream ends before a complete frame was
     *   received.
     * @throws IOException when the declared frame size is out of range.
     */
    fun decode(input: InputStream): ByteArray {
        val header = ByteArray(4)
        readFully(input, header, 0, header.size)

        val size = readIntLe(header, 0)
        if (size < 0 || size > Protocol.MAX_FRAME_BYTES) {
            throw IOException("invalid frame size: $size")
        }

        val payload = ByteArray(size)
        if (size > 0) {
            readFully(input, payload, 0, size)
        }
        return payload
    }

    /** Writes a length prefixed frame to [output] and flushes it. */
    fun writeFrame(output: OutputStream, payload: ByteArray) {
        output.write(encode(payload))
        output.flush()
    }

    /** Reads a length prefixed frame from [input]. */
    fun readFrame(input: InputStream): ByteArray = decode(input)

    private fun readFully(input: InputStream, buffer: ByteArray, offset: Int, length: Int) {
        var read = 0
        while (read < length) {
            val count = input.read(buffer, offset + read, length - read)
            if (count < 0) {
                throw EOFException("stream ended after $read of $length bytes")
            }
            read += count
        }
    }

    private fun writeIntLe(target: ByteArray, offset: Int, value: Int) {
        target[offset] = (value and 0xFF).toByte()
        target[offset + 1] = ((value ushr 8) and 0xFF).toByte()
        target[offset + 2] = ((value ushr 16) and 0xFF).toByte()
        target[offset + 3] = ((value ushr 24) and 0xFF).toByte()
    }

    private fun readIntLe(source: ByteArray, offset: Int): Int {
        return (source[offset].toInt() and 0xFF) or
            ((source[offset + 1].toInt() and 0xFF) shl 8) or
            ((source[offset + 2].toInt() and 0xFF) shl 16) or
            ((source[offset + 3].toInt() and 0xFF) shl 24)
    }
}
