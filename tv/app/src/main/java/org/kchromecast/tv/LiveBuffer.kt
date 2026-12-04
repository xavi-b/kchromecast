package org.kchromecast.tv

import java.io.ByteArrayOutputStream
import java.io.InterruptedIOException
import java.util.ArrayDeque
import java.util.concurrent.locks.ReentrantLock
import kotlin.concurrent.withLock

/**
 * Bytes pushed by the computer. Reads block at the live edge and can still
 * revisit the opening segment after later bytes have been discarded.
 */
class LiveBuffer {
    private class Piece(val offset: Long, val data: ByteArray)

    private val lock = ReentrantLock()
    private val ready = lock.newCondition()
    private val headStream = ByteArrayOutputStream()
    private var head = ByteArray(0)
    private val pieces = ArrayDeque<Piece>()
    private var end = 0L
    private var firstPiece = 0L
    private var delivered = 0L
    private var retained = 0
    private var closed = false

    fun write(src: ByteArray, length: Int) {
        if (length <= 0) return
        val data = src.copyOf(length)
        lock.withLock {
            if (headStream.size() < HEAD_BYTES) {
                val n = minOf(HEAD_BYTES - headStream.size(), data.size)
                headStream.write(data, 0, n)
                head = headStream.toByteArray()
            }
            pieces.addLast(Piece(end, data))
            end += data.size
            retained += data.size
            trim()
            ready.signalAll()
        }
    }

    fun close() {
        lock.withLock {
            closed = true
            ready.signalAll()
        }
    }

    fun buffered(): Long = lock.withLock { end }

    /**
     * Copies bytes at [position]. Returns [EOF] when the computer has hung up
     * and nothing remains, or [GAP] when that position was already discarded.
     */
    fun read(position: Long, dst: ByteArray, offset: Int, length: Int): Int {
        lock.lock()
        try {
            while (position >= end && !closed) ready.await()
            if (position >= end) return EOF
            if (position < firstPiece) {
                if (position >= head.size) return GAP
                val n = minOf(length.toLong(), head.size - position).toInt()
                System.arraycopy(head, position.toInt(), dst, offset, n)
                noteDelivered(position + n)
                return n
            }
            for (piece in pieces) {
                val pieceEnd = piece.offset + piece.data.size
                if (position < piece.offset || position >= pieceEnd) continue
                val local = (position - piece.offset).toInt()
                val n = minOf(length, piece.data.size - local)
                System.arraycopy(piece.data, local, dst, offset, n)
                noteDelivered(position + n)
                return n
            }
            return if (closed) EOF else GAP
        } catch (interrupted: InterruptedException) {
            Thread.currentThread().interrupt()
            throw InterruptedIOException("stopped")
        } finally {
            lock.unlock()
        }
    }

    private fun noteDelivered(next: Long) {
        if (next > delivered) delivered = next
        trim()
    }

    private fun trim() {
        val keepFrom = (delivered - BACK_BYTES).coerceAtLeast(0L)
        while (pieces.size > 1) {
            val first = pieces.first()
            val firstEnd = first.offset + first.data.size
            val overCap = retained > MAX_BYTES
            if (firstEnd > keepFrom && !overCap) break
            if (firstEnd > delivered && !overCap) break
            pieces.removeFirst()
            retained -= first.data.size
        }
        firstPiece = pieces.firstOrNull()?.offset ?: end
    }

    companion object {
        const val EOF = -1
        const val GAP = -2
        private const val HEAD_BYTES = 256 * 1024
        private const val BACK_BYTES = 1024 * 1024
        private const val MAX_BYTES = 32 * 1024 * 1024
    }
}
