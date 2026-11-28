package com.yg.storageisolation.ipc

import java.io.IOException
import java.io.InputStream
import yg.storage_isolation.v1.Envelope
import yg.storage_isolation.v1.Event
import yg.storage_isolation.v1.MsgType

/**
 * Wire level constants shared by the manager app and the root daemon.
 *
 * The values here must match `daemon/src/core/protocol.h` and
 * `daemon/src/core/framing.h`.
 */
object Protocol {
    /** Protocol version carried in every envelope. */
    const val PROTOCOL_VERSION: Int = 1

    /** Abstract namespace socket name used by the daemon (no leading NUL). */
    const val DAEMON_SOCKET_NAME: String = "yg_storage_isolation"

    /** Maximum accepted frame payload in bytes. */
    const val MAX_FRAME_BYTES: Int = 4 * 1024 * 1024

    /** Default timeout for a single request/response exchange. */
    const val DEFAULT_REQUEST_TIMEOUT_MS: Long = 5_000

    /** Timeout for establishing the socket connection. */
    const val DEFAULT_CONNECT_TIMEOUT_MS: Long = 3_000

    fun readEnvelope(input: InputStream): Envelope {
        val envelope = Envelope.parseFrom(FrameCodec.readFrame(input))
        if (envelope.protocolVersion != PROTOCOL_VERSION) {
            throw IOException("unsupported daemon protocol version")
        }
        return envelope
    }

    fun readResponse(input: InputStream, requestId: Long, onEvent: (Event) -> Unit): Envelope {
        while (true) {
            val envelope = readEnvelope(input)
            if (envelope.type == MsgType.MSG_EVENT && envelope.requestId == 0L) {
                onEvent(Event.parseFrom(envelope.payload))
                continue
            }
            if (envelope.requestId != requestId) {
                throw IOException("response request id mismatch: ${envelope.requestId} != $requestId")
            }
            return envelope
        }
    }
}
