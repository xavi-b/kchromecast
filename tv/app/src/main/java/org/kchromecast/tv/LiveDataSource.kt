package org.kchromecast.tv

import android.net.Uri
import androidx.media3.common.C
import androidx.media3.common.util.UnstableApi
import androidx.media3.datasource.BaseDataSource
import androidx.media3.datasource.DataSpec
import java.io.IOException

@UnstableApi
class LiveDataSource(private val feed: LiveBuffer) : BaseDataSource(false) {
    private var uri: Uri? = null
    private var position = 0L
    private var opened = false

    override fun open(dataSpec: DataSpec): Long {
        uri = dataSpec.uri
        position = dataSpec.position
        transferInitializing(dataSpec)
        transferStarted(dataSpec)
        opened = true
        return C.LENGTH_UNSET.toLong()
    }

    override fun read(buffer: ByteArray, offset: Int, length: Int): Int {
        if (length == 0) return 0
        val n = feed.read(position, buffer, offset, length)
        if (n == LiveBuffer.GAP) throw IOException("The stream moved on before the player read it")
        if (n < 0) return C.RESULT_END_OF_INPUT
        position += n
        bytesTransferred(n)
        return n
    }

    override fun getUri(): Uri? = uri

    override fun close() {
        if (!opened) return
        opened = false
        transferEnded()
        uri = null
    }
}
