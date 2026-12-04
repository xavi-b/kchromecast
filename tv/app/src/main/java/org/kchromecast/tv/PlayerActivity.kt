package org.kchromecast.tv

import android.media.MediaFormat
import android.net.Uri
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.util.Log
import android.view.View
import android.widget.TextView
import androidx.appcompat.app.AppCompatActivity
import androidx.media3.common.MediaItem
import androidx.media3.common.PlaybackException
import androidx.media3.common.Player
import androidx.media3.common.util.UnstableApi
import androidx.media3.datasource.DataSource
import androidx.media3.exoplayer.DefaultLoadControl
import androidx.media3.exoplayer.DefaultRenderersFactory
import androidx.media3.exoplayer.ExoPlayer
import androidx.media3.exoplayer.mediacodec.MediaCodecAdapter
import androidx.media3.exoplayer.source.ProgressiveMediaSource
import androidx.media3.extractor.ExtractorsFactory
import androidx.media3.extractor.mp4.FragmentedMp4Extractor
import androidx.media3.ui.PlayerView
import java.net.Inet4Address
import java.net.InetSocketAddress
import java.net.NetworkInterface
import java.net.ServerSocket
import java.net.Socket
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicInteger

@UnstableApi
class PlayerActivity : AppCompatActivity() {
    private val main = Handler(Looper.getMainLooper())
    private val running = AtomicBoolean(false)
    private val generation = AtomicInteger(0)

    private lateinit var status: TextView
    private lateinit var playerView: PlayerView
    private var player: ExoPlayer? = null
    @Volatile private var server: ServerSocket? = null
    @Volatile private var client: Socket? = null
    private var acceptThread: Thread? = null

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContentView(R.layout.activity_player)
        status = findViewById(R.id.status)
        playerView = findViewById(R.id.player_view)
        showWaiting(waitingText())
    }

    override fun onResume() {
        super.onResume()
        showWaiting(waitingText())
        startListening()
    }

    override fun onPause() {
        stopListening()
        super.onPause()
    }

    override fun onDestroy() {
        stopListening()
        super.onDestroy()
    }

    private fun startListening() {
        if (!running.compareAndSet(false, true)) return
        val thread = Thread({ acceptLoop() }, "kchromecast-accept")
        thread.isDaemon = true
        acceptThread = thread
        thread.start()
    }

    private fun stopListening() {
        if (!running.compareAndSet(true, false)) return
        generation.incrementAndGet()
        val currentServer = server
        val currentClient = client
        server = null
        client = null
        closeQuietly(currentServer)
        closeQuietly(currentClient)
        acceptThread?.join(1000)
        acceptThread = null
        releasePlayer()
    }

    private fun acceptLoop() {
        val socket = ServerSocket()
        try {
            socket.reuseAddress = true
            socket.bind(InetSocketAddress(PORT))
            server = socket
            Log.i(TAG, "Listening on $PORT")
            while (running.get()) {
                val accepted = socket.accept()
                if (!running.get()) {
                    closeQuietly(accepted)
                    break
                }
                startClient(accepted)
            }
        } catch (error: Exception) {
            if (running.get()) {
                Log.e(TAG, "Listener stopped", error)
                main.post { showWaiting(error.message ?: "Could not listen on port $PORT") }
            }
        } finally {
            closeQuietly(socket)
        }
    }

    private fun startClient(socket: Socket) {
        val ticket = generation.incrementAndGet()
        val previous = client
        client = socket
        closeQuietly(previous)
        socket.tcpNoDelay = true
        socket.keepAlive = true
        Log.i(TAG, "Computer connected from ${socket.inetAddress?.hostAddress}")
        main.post {
            if (ticket == generation.get() && running.get())
                showWaiting("Computer connected.\nWaiting for the picture…")
        }
        Thread({
            val feed = LiveBuffer()
            var started = false
            try {
                val input = socket.getInputStream()
                val scratch = ByteArray(64 * 1024)
                while (ticket == generation.get()) {
                    val n = input.read(scratch)
                    if (n < 0) break
                    feed.write(scratch, n)
                    if (!started) {
                        started = true
                        main.post { if (ticket == generation.get() && running.get()) play(feed) }
                    }
                }
            } catch (error: Exception) {
                if (ticket == generation.get()) Log.i(TAG, "Computer disconnected: ${error.message}")
            } finally {
                feed.close()
                closeQuietly(socket)
                main.post {
                    if (ticket == generation.get()) {
                        releasePlayer()
                        showWaiting(waitingText())
                    }
                }
            }
        }, "kchromecast-client").apply { isDaemon = true }.start()
    }

    private fun play(feed: LiveBuffer) {
        releasePlayer()
        val loadControl = DefaultLoadControl.Builder()
            .setBufferDurationsMs(1000, 2500, 400, 700)
            .setPrioritizeTimeOverSizeThresholds(true)
            .build()
        val created = ExoPlayer.Builder(this)
            .setRenderersFactory(LowLatencyRenderers(this))
            .setLoadControl(loadControl)
            .build()
        created.addListener(object : Player.Listener {
            override fun onPlaybackStateChanged(playbackState: Int) {
                if (playbackState == Player.STATE_READY) {
                    status.visibility = View.GONE
                    Log.i(TAG, "Playing")
                }
            }

            override fun onPlayerError(error: PlaybackException) {
                Log.e(TAG, "Playback failed", error)
                showWaiting(error.message ?: "Playback failed")
            }
        })
        val source = ProgressiveMediaSource.Factory(
            DataSource.Factory { LiveDataSource(feed) },
            ExtractorsFactory { arrayOf(FragmentedMp4Extractor()) }
        ).createMediaSource(MediaItem.fromUri(Uri.parse("kchromecast://live")))
        created.setMediaSource(source)
        created.playWhenReady = true
        created.prepare()
        playerView.player = created
        player = created
    }

    private fun releasePlayer() {
        playerView.player = null
        player?.release()
        player = null
    }

    private fun showWaiting(message: String) {
        status.text = message
        status.visibility = View.VISIBLE
    }

    private fun waitingText(): String {
        val address = localAddress()
        val where = if (address.isEmpty()) "port $PORT" else "$address:$PORT"
        return "Waiting for this computer\n\n$where"
    }

    private fun localAddress(): String {
        return try {
            NetworkInterface.getNetworkInterfaces().toList().flatMap { nic ->
                nic.inetAddresses.toList()
            }.firstOrNull { it is Inet4Address && !it.isLoopbackAddress }?.hostAddress.orEmpty()
        } catch (_: Exception) {
            ""
        }
    }

    private fun closeQuietly(socket: ServerSocket?) {
        try {
            socket?.close()
        } catch (_: Exception) {
        }
    }

    private fun closeQuietly(socket: Socket?) {
        try {
            socket?.close()
        } catch (_: Exception) {
        }
    }

    companion object {
        private const val TAG = "KChromecast"
        const val PORT = 8945
    }
}

@UnstableApi
private class LowLatencyRenderers(context: android.content.Context) : DefaultRenderersFactory(context) {
    init {
        setEnableDecoderFallback(true)
    }

    override fun getCodecAdapterFactory(): MediaCodecAdapter.Factory {
        return LowLatencyVideo(super.getCodecAdapterFactory())
    }
}

@UnstableApi
private class LowLatencyVideo(
    private val delegate: MediaCodecAdapter.Factory
) : MediaCodecAdapter.Factory {
    override fun createAdapter(configuration: MediaCodecAdapter.Configuration): MediaCodecAdapter {
        val mime = configuration.format.sampleMimeType.orEmpty()
        if (mime.startsWith("video/")) {
            val format = configuration.mediaFormat
            format.setInteger(MediaFormat.KEY_PRIORITY, 0)
            format.setInteger(MediaFormat.KEY_OPERATING_RATE, 120)
            // Amlogic boxes hold several decoded frames unless this is set,
            // which plays the sound ahead of the picture.
            format.setInteger("vendor.low-latency.enable", 1)
        }
        return delegate.createAdapter(configuration)
    }
}
