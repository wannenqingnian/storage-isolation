package com.yg.storageisolation.ipc

import android.net.LocalSocket
import android.net.LocalSocketAddress
import android.net.LocalSocketAddress.Namespace
import com.google.protobuf.MessageLite
import yg.storage_isolation.v1.Envelope
import yg.storage_isolation.v1.Event
import yg.storage_isolation.v1.EventAck
import yg.storage_isolation.v1.ExportControlReply
import yg.storage_isolation.v1.ExportEngineConfig
import yg.storage_isolation.v1.MonitorConfig
import yg.storage_isolation.v1.MonitorControlReply
import yg.storage_isolation.v1.MonitorReadRequest
import yg.storage_isolation.v1.MonitorReadReply
import yg.storage_isolation.v1.MsgType
import yg.storage_isolation.v1.Status
import java.io.BufferedInputStream
import java.io.BufferedOutputStream
import java.io.Closeable
import java.io.IOException
import java.util.concurrent.atomic.AtomicLong
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import kotlinx.coroutines.withTimeout
import kotlinx.coroutines.delay
import kotlinx.coroutines.isActive

/**
 * Client for the root daemon IPC channel.
 *
 * The client owns one abstract namespace socket connection. It is used from
 * the UI layer through [com.yg.storageisolation.daemon.DaemonClient], which
 * adds coroutine helpers on top.
 *
 * Threading: the public methods are blocking. Call them from
 * `Dispatchers.IO`.
 */
class DaemonConnection(
    private val socketName: String = Protocol.DAEMON_SOCKET_NAME,
    private val onEvent: (Event) -> Unit = {},
) : Closeable {

    private val requestCounter = AtomicLong(1)

    private var socket: LocalSocket? = null
    private var input: BufferedInputStream? = null
    private var output: BufferedOutputStream? = null

    /** True when a socket is currently connected. */
    val isConnected: Boolean
        get() = socket != null

    /**
     * Opens the socket. Any previous connection is closed first.
     *
     * @throws IOException when the daemon is not running or the socket cannot
     *   be opened.
     */
    fun connect() {
        close()
        val newSocket = LocalSocket()
        try {
            newSocket.connect(LocalSocketAddress(socketName, Namespace.ABSTRACT))
        } catch (e: IOException) {
            newSocket.close()
            throw IOException("cannot connect to daemon socket @$socketName: ${e.message}", e)
        }
        socket = newSocket
        input = BufferedInputStream(newSocket.inputStream)
        output = BufferedOutputStream(newSocket.outputStream)
    }

    /**
     * Sends one request and waits for its response.
     *
     * @param type request type.
     * @param payload optional request payload.
     * @param timeoutMillis response timeout.
     * @return the response envelope.
     * @throws DaemonException when the daemon answered with a non-OK status.
     * @throws IOException on transport failures or timeouts.
     */
    @Throws(IOException::class)
    fun request(
        type: MsgType,
        payload: MessageLite? = null,
        timeoutMillis: Long = Protocol.DEFAULT_REQUEST_TIMEOUT_MS,
    ): Envelope {
        val out = output ?: throw IOException("not connected")
        val inputStream = input ?: throw IOException("not connected")

        val requestId = requestCounter.getAndIncrement()
        val envelope = Envelope.newBuilder()
            .setProtocolVersion(Protocol.PROTOCOL_VERSION)
            .setRequestId(requestId)
            .setType(type)
            .apply {
                if (payload != null) {
                    setPayload(payload.toByteString())
                }
            }
            .build()

        FrameCodec.writeFrame(out, envelope.toByteArray())

        socket?.soTimeout = timeoutMillis.coerceIn(1, Int.MAX_VALUE.toLong()).toInt()
        val response = Protocol.readResponse(inputStream, requestId, ::handleEvent)
        if (response.status != Status.STATUS_OK) {
            throw DaemonException(response.status, response.errorMessage)
        }
        return response
    }

    /**
     * Opens a connection, runs [block] with it and closes it afterwards.
     */
    fun <T> useConnection(
        timeoutMillis: Long = Protocol.DEFAULT_CONNECT_TIMEOUT_MS,
        block: (DaemonConnection) -> T,
    ): T {
        connect()
        return try {
            block(this)
        } finally {
            close()
        }
    }

    /** Closes the socket. Safe to call multiple times. */
    override fun close() {
        try {
            input?.close()
        } catch (_: IOException) {
            // ignored, the socket is going away anyway
        }
        try {
            output?.close()
        } catch (_: IOException) {
            // ignored
        }
        try {
            socket?.close()
        } catch (_: IOException) {
            // ignored
        }
        input = null
        output = null
        socket = null
    }

    fun readEvent(): Event {
        socket?.soTimeout = Protocol.DEFAULT_REQUEST_TIMEOUT_MS.toInt()
        val envelope = Protocol.readEnvelope(input ?: throw IOException("not connected"))
        if (envelope.type != MsgType.MSG_EVENT || envelope.requestId != 0L) {
            throw IOException("expected daemon event")
        }
        return Event.parseFrom(envelope.payload).also(::handleEvent)
    }

    private fun handleEvent(event: Event) {
        onEvent(event)
        val ack = Envelope.newBuilder()
            .setProtocolVersion(Protocol.PROTOCOL_VERSION)
            .setType(MsgType.MSG_EVENT_ACK)
            .setPayload(EventAck.newBuilder().setEventId(event.eventId).build().toByteString())
            .build()
        FrameCodec.writeFrame(output ?: throw IOException("not connected"), ack.toByteArray())
    }
}

/** Raised when the daemon answered with an error status. */
class DaemonException(
    val status: Status,
    override val message: String,
) : IOException("daemon error [$status]: $message")

/**
 * Suspending wrapper around [DaemonConnection].
 *
 * Every call opens a connection, performs the request and closes the
 * connection again. The daemon is a short-lived root process from the app's
 * point of view, and short lived connections avoid stale state after a daemon
 * restart.
 */
class DaemonClient(
    private val socketName: String = Protocol.DAEMON_SOCKET_NAME,
    private val onEvent: (Event) -> Unit = {},
) {

    suspend fun <T> call(
        type: MsgType,
        payload: MessageLite? = null,
        timeoutMillis: Long = Protocol.DEFAULT_REQUEST_TIMEOUT_MS,
        block: (Envelope) -> T,
    ): T = withContext(Dispatchers.IO) {
        withTimeout(timeoutMillis + Protocol.DEFAULT_CONNECT_TIMEOUT_MS) {
            DaemonConnection(socketName, onEvent).useConnection {
                block(it.request(type, payload, timeoutMillis))
            }
        }
    }

    suspend fun startExport(config: ExportEngineConfig): ExportControlReply =
        call(MsgType.MSG_EXPORT_START, config) { ExportControlReply.parseFrom(it.payload) }

    suspend fun stopExport(config: ExportEngineConfig? = null): ExportControlReply =
        call(MsgType.MSG_EXPORT_STOP, config) { ExportControlReply.parseFrom(it.payload) }

    suspend fun exportStatus(): ExportControlReply =
        call(MsgType.MSG_EXPORT_STATUS) { ExportControlReply.parseFrom(it.payload) }

    suspend fun startMonitor(config: MonitorConfig): MonitorControlReply =
        call(MsgType.MSG_MONITOR_START, config) { MonitorControlReply.parseFrom(it.payload) }

    suspend fun stopMonitor(): MonitorControlReply =
        call(MsgType.MSG_MONITOR_STOP) { MonitorControlReply.parseFrom(it.payload) }

    suspend fun monitorStatus(): MonitorControlReply =
        call(MsgType.MSG_MONITOR_STATUS) { MonitorControlReply.parseFrom(it.payload) }

    suspend fun monitorEvents(afterSequence: Long = 0, limit: Int = 100): MonitorReadReply {
        require(afterSequence >= 0 && limit in 1..128)
        val request = MonitorReadRequest.newBuilder().setAfterSequence(afterSequence).setLimit(limit).build()
        return call(MsgType.MSG_MONITOR_EVENTS, request) { MonitorReadReply.parseFrom(it.payload) }
    }

    // A separate connection receives pushes while requests remain short lived.
    suspend fun observeEvents() = withContext(Dispatchers.IO) {
        while (isActive) {
            try {
                DaemonConnection(socketName, onEvent).useConnection { connection ->
                    connection.request(MsgType.MSG_HELLO)
                    while (isActive) connection.readEvent()
                }
            } catch (_: IOException) {
                // Reconnect after daemon restart, idle timeout or transport failure.
            }
            delay(1_000)
        }
    }
}
