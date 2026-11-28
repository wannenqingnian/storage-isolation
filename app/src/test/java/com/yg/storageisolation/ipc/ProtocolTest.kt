package com.yg.storageisolation.ipc

import com.google.protobuf.ByteString
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import yg.storage_isolation.v1.Envelope
import yg.storage_isolation.v1.HelloAck
import yg.storage_isolation.v1.HelloRequest
import yg.storage_isolation.v1.MsgType
import yg.storage_isolation.v1.Ping
import yg.storage_isolation.v1.Pong
import yg.storage_isolation.v1.ServiceStatus
import yg.storage_isolation.v1.Status

/**
 * Unit tests for the protobuf protocol messages and their framing.
 */
class ProtocolTest {

    @Test
    fun `push events do not consume a pending response`() {
        val event = yg.storage_isolation.v1.Event.newBuilder()
            .setSource("export-engine").setKind(1).setDetail(ByteString.copyFromUtf8("/storage/a.jpg")).build()
        val push = Envelope.newBuilder().setProtocolVersion(1).setType(MsgType.MSG_EVENT)
            .setPayload(event.toByteString()).build()
        val response = Envelope.newBuilder().setProtocolVersion(1).setRequestId(7).setType(MsgType.MSG_PONG).build()
        val bytes = FrameCodec.encode(push.toByteArray()) + FrameCodec.encode(response.toByteArray())
        val events = mutableListOf<yg.storage_isolation.v1.Event>()
        assertEquals(response, Protocol.readResponse(java.io.ByteArrayInputStream(bytes), 7, events::add))
        assertEquals(listOf(event), events)
    }

    @Test(expected = java.io.IOException::class)
    fun `mismatched response id is rejected`() {
        val response = Envelope.newBuilder().setProtocolVersion(1).setRequestId(8).build()
        Protocol.readResponse(java.io.ByteArrayInputStream(FrameCodec.encode(response.toByteArray())), 7) {}
    }

    @Test(expected = java.io.IOException::class)
    fun `unsupported pushed protocol version is rejected`() {
        val push = Envelope.newBuilder().setProtocolVersion(2).setType(MsgType.MSG_EVENT).build()
        Protocol.readResponse(java.io.ByteArrayInputStream(FrameCodec.encode(push.toByteArray())), 7) {}
    }

    @Test
    fun `envelope survives a serialization round trip`() {
        val hello = HelloRequest.newBuilder()
            .setClientName("manager")
            .setClientVersion("1.1.0")
            .setMinProtocolVersion(Protocol.PROTOCOL_VERSION)
            .build()

        val envelope = Envelope.newBuilder()
            .setProtocolVersion(Protocol.PROTOCOL_VERSION)
            .setRequestId(42)
            .setType(MsgType.MSG_HELLO)
            .setStatus(Status.STATUS_OK)
            .setPayload(hello.toByteString())
            .build()

        val parsed = Envelope.parseFrom(envelope.toByteArray())

        assertEquals(Protocol.PROTOCOL_VERSION, parsed.protocolVersion)
        assertEquals(42L, parsed.requestId)
        assertEquals(MsgType.MSG_HELLO, parsed.type)
        assertEquals(Status.STATUS_OK, parsed.status)

        val decodedHello = HelloRequest.parseFrom(parsed.payload)
        assertEquals("manager", decodedHello.clientName)
        assertEquals("1.1.0", decodedHello.clientVersion)
    }

    @Test
    fun `framed envelope decodes back to the same message`() {
        val ping = Ping.newBuilder().setClientTimeMs(1_700_000_000_000L).build()

        val envelope = Envelope.newBuilder()
            .setProtocolVersion(Protocol.PROTOCOL_VERSION)
            .setRequestId(7)
            .setType(MsgType.MSG_PING)
            .setPayload(ping.toByteString())
            .build()

        val frame = FrameCodec.encode(envelope.toByteArray())
        val decodedEnvelope = Envelope.parseFrom(FrameCodec.decode(ByteArrayInputStreamOf(frame)))

        assertEquals(7L, decodedEnvelope.requestId)
        assertEquals(MsgType.MSG_PING, decodedEnvelope.type)

        val decodedPing = Ping.parseFrom(decodedEnvelope.payload)
        assertEquals(1_700_000_000_000L, decodedPing.clientTimeMs)
    }

    @Test
    fun `pong carries both timestamps`() {
        val pong = Pong.newBuilder()
            .setClientTimeMs(100L)
            .setDaemonTimeMs(150L)
            .build()

        val parsed = Pong.parseFrom(pong.toByteArray())
        assertEquals(100L, parsed.clientTimeMs)
        assertEquals(150L, parsed.daemonTimeMs)
    }

    @Test
    fun `hello ack reports authorization`() {
        val ack = HelloAck.newBuilder()
            .setProtocolVersion(Protocol.PROTOCOL_VERSION)
            .setDaemonVersion("0.1.0")
            .setAuthorized(true)
            .build()

        val parsed = HelloAck.parseFrom(ack.toByteArray())
        assertTrue(parsed.authorized)
        assertEquals("0.1.0", parsed.daemonVersion)
    }

    @Test
    fun `service status carries counters`() {
        val status = ServiceStatus.newBuilder()
            .setDaemonVersion("0.1.0")
            .setUptimeMs(1234L)
            .setActiveConnections(2)
            .setEventsPending(5)
            .build()

        val parsed = ServiceStatus.parseFrom(status.toByteArray())
        assertEquals(1234L, parsed.uptimeMs)
        assertEquals(2, parsed.activeConnections)
        assertEquals(5L, parsed.eventsPending)
    }

    @Test
    fun `an error status is preserved in the envelope`() {
        val envelope = Envelope.newBuilder()
            .setProtocolVersion(Protocol.PROTOCOL_VERSION)
            .setRequestId(1)
            .setType(MsgType.MSG_PING)
            .setStatus(Status.STATUS_BAD_REQUEST)
            .setErrorMessage("malformed Ping")
            .build()

        val parsed = Envelope.parseFrom(envelope.toByteArray())
        assertEquals(Status.STATUS_BAD_REQUEST, parsed.status)
        assertEquals("malformed Ping", parsed.errorMessage)
    }

    @Test
    fun `empty payload serializes to zero bytes`() {
        assertArrayEquals(ByteArray(0), ByteString.EMPTY.toByteArray())
    }

    @Test fun `runtime count distinguishes older daemon from recorded zero`() {
        val old = yg.storage_isolation.v1.ManagerRuntime.parseFrom(ByteArray(0))
        assertFalse(old.hasSuccessfulIsolations())
        val zero = yg.storage_isolation.v1.ManagerRuntime.newBuilder().setSuccessfulIsolations(0).build()
        assertTrue(yg.storage_isolation.v1.ManagerRuntime.parseFrom(zero.toByteArray()).hasSuccessfulIsolations())
        assertEquals(0L, zero.successfulIsolations)
    }

    private fun ByteArrayInputStreamOf(bytes: ByteArray) = java.io.ByteArrayInputStream(bytes)
}
