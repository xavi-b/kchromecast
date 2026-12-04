#include "SystemAudioCapture.h"

#include "Log.h"
#include "MonotonicClock.h"

#include <QElapsedTimer>

#include <pulse/pulseaudio.h>

SystemAudioCapture::SystemAudioCapture() = default;

SystemAudioCapture::~SystemAudioCapture()
{
    stop();
}

bool SystemAudioCapture::start(QString *error)
{
    stop();
    m_loop = pa_mainloop_new();
    if (!m_loop) {
        if (error)
            *error = QStringLiteral("Could not start audio capture.");
        return false;
    }

    pa_mainloop_api *api = pa_mainloop_get_api(m_loop);
    m_context = pa_context_new(api, "KChromecast");
    if (!m_context || pa_context_connect(m_context, nullptr, PA_CONTEXT_NOFLAGS, nullptr) < 0) {
        if (error)
            *error = QStringLiteral("Could not connect to PipeWire.");
        stop();
        return false;
    }
    if (!waitFor(1500, &SystemAudioCapture::contextReady)) {
        if (error)
            *error = m_error.isEmpty() ? QStringLiteral("PipeWire did not answer.") : m_error;
        stop();
        return false;
    }

    pa_sample_spec spec;
    spec.format = PA_SAMPLE_S16LE;
    spec.rate = kSampleRate;
    spec.channels = kChannels;
    m_stream = pa_stream_new(m_context, "System audio", &spec, nullptr);
    if (!m_stream) {
        if (error)
            *error = QStringLiteral("Could not open the system audio stream.");
        stop();
        return false;
    }
    pa_stream_set_read_callback(m_stream, &SystemAudioCapture::onRead, this);

    pa_buffer_attr attr;
    attr.maxlength = uint32_t(-1);
    attr.tlength = uint32_t(-1);
    attr.prebuf = uint32_t(-1);
    attr.minreq = uint32_t(-1);
    attr.fragsize = pa_usec_to_bytes(20 * PA_USEC_PER_MSEC, &spec);

    // Timing updates make pa_stream_get_latency() report how long ago these
    // samples were heard. @DEFAULT_MONITOR@ is the mix playing on the output.
    const auto flags = static_cast<pa_stream_flags_t>(PA_STREAM_ADJUST_LATENCY | PA_STREAM_AUTO_TIMING_UPDATE
                                                       | PA_STREAM_INTERPOLATE_TIMING);
    if (pa_stream_connect_record(m_stream, "@DEFAULT_MONITOR@", &attr, flags) < 0) {
        if (error)
            *error = QStringLiteral("Could not record the computer's audio output.");
        stop();
        return false;
    }
    if (!waitFor(1500, &SystemAudioCapture::streamReady)) {
        if (error)
            *error = m_error.isEmpty() ? QStringLiteral("The audio output did not start.") : m_error;
        stop();
        return false;
    }

    pa_stream_update_timing_info(m_stream, nullptr, nullptr);
    qCInfo(lcCast) << "Capturing system audio from" << pa_stream_get_device_name(m_stream);
    return true;
}

void SystemAudioCapture::stop()
{
    if (m_stream) {
        pa_stream_disconnect(m_stream);
        pa_stream_unref(m_stream);
        m_stream = nullptr;
    }
    if (m_context) {
        pa_context_disconnect(m_context);
        pa_context_unref(m_context);
        m_context = nullptr;
    }
    if (m_loop) {
        pa_mainloop_free(m_loop);
        m_loop = nullptr;
    }
    m_pending.clear();
    m_unstamped.clear();
    m_loggedLatency = false;
}

void SystemAudioCapture::pump()
{
    if (!m_loop)
        return;
    for (int i = 0; i < 4; ++i) {
        if (pa_mainloop_prepare(m_loop, 0) < 0)
            return;
        if (pa_mainloop_poll(m_loop) < 0)
            return;
        if (pa_mainloop_dispatch(m_loop) < 0)
            return;
    }
}

QList<SystemAudioCapture::SampleBlock> SystemAudioCapture::take()
{
    pump();
    QList<SampleBlock> out;
    out.swap(m_pending);
    return out;
}

bool SystemAudioCapture::heardEndUs(qint64 *endUs)
{
    pa_usec_t latency = 0;
    int negative = 0;
    if (!m_stream || pa_stream_get_latency(m_stream, &latency, &negative) < 0)
        return false;
    if (!m_loggedLatency) {
        m_loggedLatency = true;
        qCInfo(lcCast) << "System audio latency" << qint64(latency) << "us"
                       << (negative ? "(samples not played yet)" : "(samples already played)");
    }
    const qint64 now = monotonicMicroseconds();
    // A monitor stream can be negative: the samples just read are heard later.
    *endUs = negative ? now + qint64(latency) : now - qint64(latency);
    return true;
}

bool SystemAudioCapture::waitFor(int timeoutMs, bool (*ready)(SystemAudioCapture *))
{
    QElapsedTimer timer;
    timer.start();
    while (!ready(this) && m_error.isEmpty() && timer.elapsed() < timeoutMs) {
        if (pa_mainloop_prepare(m_loop, 50 * 1000) < 0)
            return false;
        if (pa_mainloop_poll(m_loop) < 0)
            return false;
        if (pa_mainloop_dispatch(m_loop) < 0)
            return false;
    }
    return ready(this);
}

bool SystemAudioCapture::contextReady(SystemAudioCapture *self)
{
    const pa_context_state_t state = pa_context_get_state(self->m_context);
    if (state == PA_CONTEXT_FAILED || state == PA_CONTEXT_TERMINATED) {
        self->m_error = QStringLiteral("Could not connect to PipeWire.");
        return false;
    }
    return state == PA_CONTEXT_READY;
}

bool SystemAudioCapture::streamReady(SystemAudioCapture *self)
{
    const pa_stream_state_t state = pa_stream_get_state(self->m_stream);
    if (state == PA_STREAM_FAILED || state == PA_STREAM_TERMINATED) {
        self->m_error = QStringLiteral("Could not record the computer's audio output.");
        return false;
    }
    return state == PA_STREAM_READY;
}

void SystemAudioCapture::onRead(pa_stream *stream, size_t, void *userdata)
{
    auto *self = static_cast<SystemAudioCapture *>(userdata);
    QList<QByteArray> pieces;
    int total = 0;
    for (;;) {
        const void *data = nullptr;
        size_t nbytes = 0;
        if (pa_stream_peek(stream, &data, &nbytes) < 0 || nbytes == 0)
            break;
        if (data)
            pieces.append(QByteArray(static_cast<const char *>(data), int(nbytes)));
        else
            pieces.append(QByteArray(int(nbytes), '\0'));
        total += int(nbytes);
        pa_stream_drop(stream);
    }
    if (total <= 0)
        return;

    qint64 heardEnd = 0;
    if (!self->heardEndUs(&heardEnd)) {
        for (const QByteArray &piece : pieces)
            self->m_unstamped.append(piece);
        return;
    }
    if (!self->m_unstamped.isEmpty()) {
        total += self->m_unstamped.size();
        pieces.prepend(self->m_unstamped);
        self->m_unstamped.clear();
    }

    const int bytesPerSample = kChannels * 2;
    const qint64 samples = bytesPerSample > 0 ? qint64(total) / bytesPerSample : 0;
    qint64 cursor = heardEnd - samples * 1000000 / kSampleRate;
    for (const QByteArray &piece : pieces) {
        SampleBlock block;
        block.pcm = piece;
        block.startUs = cursor;
        const int samples = bytesPerSample > 0 ? piece.size() / bytesPerSample : 0;
        cursor += qint64(samples) * 1000000 / kSampleRate;
        self->m_pending.append(block);
    }
}
