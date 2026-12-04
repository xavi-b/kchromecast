#include "EncoderPipeline.h"

#include "Log.h"
#include "MonotonicClock.h"
#include "SystemAudioCapture.h"

#include <QFile>
#include <QThread>
#include <QTimer>

extern "C" {
#include <libavutil/channel_layout.h>
}

namespace {

constexpr int kVideoTimescale = 90000;

QSize evenSize(QSize input, int maxHeight)
{
    if (input.width() < 2 || input.height() < 2)
        return {};
    int width = input.width();
    int height = input.height();
    if (maxHeight > 0 && height > maxHeight) {
        width = int(qint64(width) * maxHeight / height);
        height = maxHeight;
    }
    width &= ~1;
    height &= ~1;
    if (width < 2 || height < 2)
        return {};
    return {width, height};
}

} // namespace

EncoderPipeline::EncoderPipeline(QObject *parent)
    : QObject(parent)
{
}

EncoderPipeline::~EncoderPipeline()
{
    closeCodec();
}

bool EncoderPipeline::writeTestFile(const QString &path, QString *error)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        if (error)
            *error = QStringLiteral("Could not open %1").arg(path);
        return false;
    }

    EncoderPipeline pipeline;
    QString failure;
    const auto remember = [&](const QString &message) { failure = message; };
    QObject::connect(&pipeline, &EncoderPipeline::failed, &pipeline, remember);
    QObject::connect(&pipeline,
                     &EncoderPipeline::initSegmentReady,
                     &pipeline,
                     [&](const QByteArray &bytes) { file.write(bytes); });
    QObject::connect(&pipeline,
                     &EncoderPipeline::mediaChunkReady,
                     &pipeline,
                     [&](const QByteArray &bytes, bool) { file.write(bytes); });

    pipeline.arm(240, 10, 500000);
    QImage image(320, 240, QImage::Format_ARGB32);
    for (int i = 0; i < 10; ++i) {
        image.fill(i % 2 == 0 ? Qt::red : Qt::blue);
        pipeline.encode(image);
        if (!failure.isEmpty())
            break;
        QThread::msleep(40);
    }
    pipeline.stop();
    file.close();
    if (!failure.isEmpty()) {
        if (error)
            *error = failure;
        return false;
    }
    if (file.size() < 1024) {
        if (error)
            *error = QStringLiteral("Encode produced no media");
        return false;
    }
    return true;
}

void EncoderPipeline::arm(int maxHeight, int fps, int bitrate)
{
    m_maxHeight = maxHeight;
    m_fps = qMax(1, fps);
    m_bitrate = bitrate;
    m_intervalMs = qMax(1, 1000 / m_fps);
    m_frameIndex = 0;
    m_lastVideoPts = -1;
    m_lastAudioPts = -1;
    m_syncOriginUs = -1;
    m_encodingUs = -1;
    m_pcmBlocks.clear();
    m_running = true;
    m_failed = false;
    m_readyEmitted = false;
    m_clock.start();
    m_nextDue = 0;
}

void EncoderPipeline::offerFrame(QImage image, qint64 capturedUs)
{
    bool poke = false;
    {
        QMutexLocker lock(&m_mutex);
        m_latest = std::move(image);
        m_latestUs = capturedUs;
        m_haveFrame = true;
        poke = !m_pokeQueued;
        m_pokeQueued = true;
    }
    if (!poke)
        return;
    QMetaObject::invokeMethod(this, [this] {
        {
            QMutexLocker lock(&m_mutex);
            m_pokeQueued = false;
        }
        if (m_running)
            schedule();
    }, Qt::QueuedConnection);
}

void EncoderPipeline::stop()
{
    m_running = false;
    {
        QMutexLocker lock(&m_mutex);
        m_haveFrame = false;
        m_latest = {};
        m_latestUs = -1;
    }
    closeCodec();
}

EncoderPipeline::CapturedImage EncoderPipeline::takeLatest()
{
    QMutexLocker lock(&m_mutex);
    return {m_latest, m_latestUs};
}

void EncoderPipeline::schedule()
{
    if (m_scheduled || !m_running)
        return;
    m_scheduled = true;
    const qint64 now = m_clock.isValid() ? m_clock.elapsed() : 0;
    const int delay = m_opened ? int(qMax(qint64(0), m_nextDue - now)) : 0;
    QTimer::singleShot(delay, this, [this] {
        m_scheduled = false;
        if (!m_running)
            return;
        const CapturedImage pending = takeLatest();
        if (!pending.image.isNull())
            encode(pending.image, pending.capturedUs);
        if (m_running && m_opened)
            drainAudio();
        if (!m_running)
            return;
        const qint64 current = m_clock.elapsed();
        m_nextDue += m_intervalMs;
        if (m_nextDue < current)
            m_nextDue = current + m_intervalMs;
        schedule();
    });
}

bool EncoderPipeline::encode(const QImage &source, qint64 capturedUs)
{
    QImage image = source;
    if (image.format() != QImage::Format_ARGB32)
        image = image.convertToFormat(QImage::Format_ARGB32);
    if (image.isNull())
        return false;
    m_encodingUs = capturedUs;
    if (!m_opened && !open(image))
        return false;
    if (image.width() != m_srcWidth || image.height() != m_srcHeight) {
        fail(tr("The captured screen changed size."));
        return false;
    }
    const qint64 pts = videoPts(capturedUs);
    // The screen still shows this picture. Sending it again would move the
    // video clock without a new capture time.
    if (m_lastVideoPts >= 0 && pts <= m_lastVideoPts)
        return true;
    if (av_frame_make_writable(m_frame) < 0) {
        fail(tr("Could not lock a video frame."));
        return false;
    }

    const uint8_t *srcSlices[] = {image.constBits(), nullptr, nullptr, nullptr};
    const int srcStride[] = {int(image.bytesPerLine()), 0, 0, 0};
    sws_scale(m_sws, srcSlices, srcStride, 0, image.height(), m_frame->data, m_frame->linesize);
    m_frame->pts = pts;
    m_frame->duration = kVideoTimescale / m_fps;
    m_lastVideoPts = pts;

    int rc = avcodec_send_frame(m_codec, m_frame);
    if (rc < 0) {
        fail(tr("Could not encode the screen: %1").arg(avError(rc)));
        return false;
    }

    while (true) {
        AVPacket *packet = av_packet_alloc();
        rc = avcodec_receive_packet(m_codec, packet);
        if (rc == AVERROR(EAGAIN) || rc == AVERROR_EOF) {
            av_packet_free(&packet);
            break;
        }
        if (rc < 0) {
            av_packet_free(&packet);
            fail(tr("Could not read an encoded frame: %1").arg(avError(rc)));
            return false;
        }
        const bool keyframe = packet->flags & AV_PKT_FLAG_KEY;
        packet->duration = kVideoTimescale / m_fps;
        const bool wrote = writeMuxPacket(packet, m_codec->time_base, m_stream, keyframe);
        av_packet_free(&packet);
        if (!wrote)
            return false;
    }

    ++m_frameIndex;
    if (m_running && m_opened)
        drainAudio();
    return m_running;
}

qint64 EncoderPipeline::videoPts(qint64 capturedUs) const
{
    if (capturedUs < 0 || m_syncOriginUs < 0)
        return m_frameIndex * kVideoTimescale / qMax(1, m_fps);
    const qint64 relUs = capturedUs - m_syncOriginUs;
    if (relUs <= 0)
        return 0;
    return relUs * kVideoTimescale / 1000000;
}

bool EncoderPipeline::open(const QImage &image)
{
    const QSize size = outputSize(image.size());
    if (size.isEmpty()) {
        fail(tr("The captured picture is too small to cast."));
        return false;
    }

    const AVCodec *encoder = avcodec_find_encoder_by_name("libx264");
    if (!encoder) {
        fail(tr("libx264 is not available."));
        return false;
    }
    m_codec = avcodec_alloc_context3(encoder);
    m_codec->width = size.width();
    m_codec->height = size.height();
    m_codec->pix_fmt = AV_PIX_FMT_YUV420P;
    m_codec->time_base = AVRational{1, kVideoTimescale};
    m_codec->framerate = AVRational{m_fps, 1};
    m_codec->bit_rate = m_bitrate;
    m_codec->rc_max_rate = m_bitrate;
    m_codec->rc_buffer_size = m_bitrate;
    m_codec->gop_size = m_fps;
    m_codec->max_b_frames = 0;
    m_codec->thread_count = 1;
    m_codec->color_range = AVCOL_RANGE_MPEG;
    m_codec->colorspace = AVCOL_SPC_BT709;
    m_codec->color_primaries = AVCOL_PRI_BT709;
    m_codec->color_trc = AVCOL_TRC_BT709;
    // SPS/PPS go in the mp4 moov. The packets themselves stay length-prefixed.
    m_codec->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;

    av_opt_set(m_codec->priv_data, "preset", "ultrafast", 0);
    av_opt_set(m_codec->priv_data, "tune", "zerolatency", 0);
    av_opt_set(m_codec->priv_data, "profile", "baseline", 0);
    av_opt_set(m_codec->priv_data, "level", size.height() > 720 ? "4.0" : "3.1", 0);
    av_opt_set(m_codec->priv_data, "forced-idr", "1", 0);

    int rc = avcodec_open2(m_codec, encoder, nullptr);
    if (rc < 0) {
        fail(tr("Could not open the H.264 encoder: %1").arg(avError(rc)));
        return false;
    }

    rc = avformat_alloc_output_context2(&m_fmt, nullptr, "mp4", nullptr);
    if (rc < 0 || !m_fmt) {
        fail(tr("Could not create the MP4 muxer: %1").arg(avError(rc)));
        return false;
    }
    m_stream = avformat_new_stream(m_fmt, nullptr);
    m_stream->time_base = m_codec->time_base;
    m_stream->avg_frame_rate = m_codec->framerate;
    avcodec_parameters_from_context(m_stream->codecpar, m_codec);

    auto *buffer = static_cast<unsigned char *>(av_malloc(4096));
    m_avio = avio_alloc_context(buffer, 4096, 1, this, nullptr, &EncoderPipeline::writeAvio, nullptr);
    m_avio->seekable = 0;
    m_fmt->pb = m_avio;
    m_fmt->flags |= AVFMT_FLAG_CUSTOM_IO | AVFMT_FLAG_FLUSH_PACKETS;
    // empty_moov writes a header a live player can start on. frag_every_frame
    // keeps each picture in its own fragment so the TV does not wait for a GOP.
    av_opt_set(m_fmt->priv_data, "movflags", "empty_moov+default_base_moof+frag_every_frame", 0);
    // Each packet is its own fragment and already carries a timestamp.
    // Interleaving was rewriting those timestamps and dropping video frames.
    m_fmt->avoid_negative_ts = AVFMT_AVOID_NEG_TS_DISABLED;

    m_frame = av_frame_alloc();
    m_frame->format = AV_PIX_FMT_YUV420P;
    m_frame->width = size.width();
    m_frame->height = size.height();
    m_frame->color_range = AVCOL_RANGE_MPEG;
    m_frame->colorspace = AVCOL_SPC_BT709;
    rc = av_frame_get_buffer(m_frame, 32);
    if (rc < 0) {
        fail(tr("Could not allocate a video frame: %1").arg(avError(rc)));
        return false;
    }

    m_sws = sws_getContext(image.width(),
                           image.height(),
                           AV_PIX_FMT_BGRA,
                           size.width(),
                           size.height(),
                           AV_PIX_FMT_YUV420P,
                           SWS_BILINEAR,
                           nullptr,
                           nullptr,
                           nullptr);
    if (!m_sws) {
        fail(tr("Could not set up color conversion."));
        return false;
    }
    m_srcWidth = image.width();
    m_srcHeight = image.height();

    const bool audio = openAudio();
    // The first picture's capture time is zero on the stream clock. Audio
    // captured before that picture is dropped, so both tracks share it.
    m_syncOriginUs = m_encodingUs >= 0 ? m_encodingUs : monotonicMicroseconds();
    rc = avformat_write_header(m_fmt, nullptr);
    if (rc < 0) {
        fail(tr("Could not write the stream header: %1").arg(avError(rc)));
        return false;
    }
    m_opened = true;
    const QByteArray init = takeAvio();
    if (init.isEmpty()) {
        fail(tr("The stream header was empty."));
        return false;
    }
    emit initSegmentReady(init);
    emit systemAudioReady(audio && m_audioStream != nullptr);
    if (!m_readyEmitted) {
        m_readyEmitted = true;
        emit ready();
    }
    qCInfo(lcCast) << "Encoding" << size << "at" << m_fps << "fps";
    return true;
}

bool EncoderPipeline::openAudio()
{
    auto capture = std::make_unique<SystemAudioCapture>();
    QString error;
    if (!capture->start(&error)) {
        qCWarning(lcCast) << error;
        return false;
    }

    const AVCodec *encoder = avcodec_find_encoder(AV_CODEC_ID_AAC);
    const void *sampleFormats = nullptr;
    int sampleFormatCount = 0;
    bool supportsPlanar = false;
    if (encoder
        && avcodec_get_supported_config(nullptr, encoder, AV_CODEC_CONFIG_SAMPLE_FORMAT, 0, &sampleFormats, &sampleFormatCount) >= 0) {
        if (!sampleFormats) {
            supportsPlanar = true;
        } else {
            const auto *formats = static_cast<const AVSampleFormat *>(sampleFormats);
            for (int i = 0; i < sampleFormatCount; ++i) {
                if (formats[i] == AV_SAMPLE_FMT_FLTP)
                    supportsPlanar = true;
            }
        }
    }
    if (!encoder || !supportsPlanar) {
        qCWarning(lcCast) << "AAC encoder is not available";
        return false;
    }

    m_audioCodec = avcodec_alloc_context3(encoder);
    m_audioCodec->sample_fmt = AV_SAMPLE_FMT_FLTP;
    m_audioCodec->sample_rate = SystemAudioCapture::kSampleRate;
    m_audioCodec->bit_rate = 160000;
    m_audioCodec->profile = AV_PROFILE_AAC_LOW;
    m_audioCodec->time_base = AVRational{1, SystemAudioCapture::kSampleRate};
    m_audioCodec->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    av_channel_layout_default(&m_audioCodec->ch_layout, SystemAudioCapture::kChannels);

    int rc = avcodec_open2(m_audioCodec, encoder, nullptr);
    if (rc < 0) {
        qCWarning(lcCast) << "Could not open the AAC encoder:" << avError(rc);
        avcodec_free_context(&m_audioCodec);
        return false;
    }
    if (m_audioCodec->frame_size <= 0)
        m_audioCodec->frame_size = 1024;

    AVChannelLayout inputLayout;
    av_channel_layout_default(&inputLayout, SystemAudioCapture::kChannels);
    rc = swr_alloc_set_opts2(&m_swr,
                             &m_audioCodec->ch_layout,
                             m_audioCodec->sample_fmt,
                             m_audioCodec->sample_rate,
                             &inputLayout,
                             AV_SAMPLE_FMT_S16,
                             SystemAudioCapture::kSampleRate,
                             0,
                             nullptr);
    av_channel_layout_uninit(&inputLayout);
    if (rc < 0 || !m_swr || swr_init(m_swr) < 0) {
        qCWarning(lcCast) << "Could not set up audio conversion";
        avcodec_free_context(&m_audioCodec);
        if (m_swr)
            swr_free(&m_swr);
        return false;
    }

    m_audioFrame = av_frame_alloc();
    m_audioFrame->format = m_audioCodec->sample_fmt;
    m_audioFrame->nb_samples = m_audioCodec->frame_size;
    m_audioFrame->sample_rate = m_audioCodec->sample_rate;
    av_channel_layout_copy(&m_audioFrame->ch_layout, &m_audioCodec->ch_layout);
    rc = av_frame_get_buffer(m_audioFrame, 0);
    if (rc < 0) {
        qCWarning(lcCast) << "Could not allocate an audio frame";
        av_frame_free(&m_audioFrame);
        avcodec_free_context(&m_audioCodec);
        swr_free(&m_swr);
        return false;
    }

    m_audioStream = avformat_new_stream(m_fmt, nullptr);
    m_audioStream->time_base = m_audioCodec->time_base;
    avcodec_parameters_from_context(m_audioStream->codecpar, m_audioCodec);
    m_audioCapture = std::move(capture);
    m_audioCapture->take();
    m_pcmBlocks.clear();
    m_lastAudioPts = -1;
    return true;
}

void EncoderPipeline::drainAudio()
{
    if (!m_audioCapture || !m_audioCodec || !m_opened)
        return;
    const int bytesPerSample = SystemAudioCapture::kChannels * 2;
    const int bytesPerFrame = m_audioCodec->frame_size * bytesPerSample;
    if (bytesPerFrame <= 0)
        return;
    for (const auto &block : m_audioCapture->take())
        queuePcm(block.pcm, block.startUs);

    constexpr int kMaxBytes = SystemAudioCapture::kSampleRate * SystemAudioCapture::kChannels;
    int total = 0;
    for (const PcmBlock &block : m_pcmBlocks)
        total += block.pcm.size();
    while (total > kMaxBytes && !m_pcmBlocks.isEmpty()) {
        PcmBlock &front = m_pcmBlocks.first();
        int drop = int(qMin(front.pcm.size(), qsizetype(total - kMaxBytes)));
        drop -= drop % bytesPerSample;
        if (drop <= 0)
            break;
        front.pcm.remove(0, drop);
        front.startUs += qint64(drop / bytesPerSample) * 1000000 / SystemAudioCapture::kSampleRate;
        total -= drop;
        if (front.pcm.isEmpty())
            m_pcmBlocks.removeFirst();
    }

    while (!m_pcmBlocks.isEmpty() && m_running) {
        PcmBlock &front = m_pcmBlocks.first();
        if (front.pcm.size() < bytesPerFrame) {
            // A later block is a gap, so this tail cannot fill a frame on this timeline.
            if (m_pcmBlocks.size() == 1)
                break;
            m_pcmBlocks.removeFirst();
            continue;
        }
        const qint64 startUs = front.startUs;
        if (!encodeAudioFrame(front.pcm.constData(), startUs)) {
            qCWarning(lcCast) << "System audio encoding stopped";
            if (m_audioCapture)
                m_audioCapture->stop();
            m_audioCapture.reset();
            m_pcmBlocks.clear();
            return;
        }
        front.pcm.remove(0, bytesPerFrame);
        front.startUs += qint64(m_audioCodec->frame_size) * 1000000 / SystemAudioCapture::kSampleRate;
        if (front.pcm.isEmpty())
            m_pcmBlocks.removeFirst();
    }
}

void EncoderPipeline::queuePcm(QByteArray pcm, qint64 startUs)
{
    const int bytesPerSample = SystemAudioCapture::kChannels * 2;
    if (pcm.size() < bytesPerSample)
        return;
    pcm.truncate(pcm.size() - pcm.size() % bytesPerSample);
    if (m_syncOriginUs >= 0 && startUs < m_syncOriginUs) {
        const qint64 lateUs = m_syncOriginUs - startUs;
        const int skipSamples = int((lateUs * SystemAudioCapture::kSampleRate) / 1000000);
        const int skipBytes = skipSamples * bytesPerSample;
        if (skipBytes >= pcm.size())
            return;
        pcm.remove(0, skipBytes);
        startUs += qint64(skipSamples) * 1000000 / SystemAudioCapture::kSampleRate;
    }
    if (!m_pcmBlocks.isEmpty()) {
        PcmBlock &last = m_pcmBlocks.last();
        const qint64 samples = last.pcm.size() / bytesPerSample;
        const qint64 expectedUs = last.startUs + samples * 1000000 / SystemAudioCapture::kSampleRate;
        // Latency reports jitter by a few milliseconds. The samples themselves stay contiguous.
        if (qAbs(startUs - expectedUs) <= 50000) {
            last.pcm.append(pcm);
            return;
        }
    }
    m_pcmBlocks.append(PcmBlock{std::move(pcm), startUs});
}

bool EncoderPipeline::encodeAudioFrame(const char *pcm, qint64 startUs)
{
    if (av_frame_make_writable(m_audioFrame) < 0)
        return false;
    const uint8_t *source[] = {reinterpret_cast<const uint8_t *>(pcm)};
    const int converted = swr_convert(m_swr, m_audioFrame->data, m_audioFrame->nb_samples, source, m_audioFrame->nb_samples);
    if (converted < 0)
        return false;
    qint64 pts = 0;
    if (m_syncOriginUs >= 0 && startUs > m_syncOriginUs)
        pts = (startUs - m_syncOriginUs) * SystemAudioCapture::kSampleRate / 1000000;
    if (m_lastAudioPts >= 0 && pts <= m_lastAudioPts)
        pts = m_lastAudioPts + 1;
    m_audioFrame->pts = pts;
    m_lastAudioPts = pts;

    int rc = avcodec_send_frame(m_audioCodec, m_audioFrame);
    if (rc < 0) {
        qCWarning(lcCast) << "Could not encode audio:" << avError(rc);
        return false;
    }
    while (true) {
        AVPacket *packet = av_packet_alloc();
        rc = avcodec_receive_packet(m_audioCodec, packet);
        if (rc == AVERROR(EAGAIN) || rc == AVERROR_EOF) {
            av_packet_free(&packet);
            return true;
        }
        if (rc < 0) {
            av_packet_free(&packet);
            qCWarning(lcCast) << "Could not read encoded audio:" << avError(rc);
            return false;
        }
        // The encoder moves the timestamp back by its own priming delay.
        // Adding that figure back keeps the packet at the time the samples were heard.
        const int64_t priming = m_audioCodec->initial_padding > 0 ? m_audioCodec->initial_padding : 0;
        const int64_t delay = priming;
        if (packet->pts == AV_NOPTS_VALUE)
            packet->pts = delay;
        else
            packet->pts += delay;
        if (packet->dts == AV_NOPTS_VALUE)
            packet->dts = packet->pts;
        else
            packet->dts += delay;
        if (packet->pts < 0)
            packet->pts = 0;
        if (packet->dts < 0)
            packet->dts = packet->pts;
        if (packet->duration <= 0)
            packet->duration = m_audioCodec->frame_size;
        const bool wrote = writeMuxPacket(packet, m_audioCodec->time_base, m_audioStream, false);
        av_packet_free(&packet);
        if (!wrote)
            return false;
    }
}

bool EncoderPipeline::writeMuxPacket(AVPacket *packet, AVRational sourceTimeBase, AVStream *stream, bool keyframe)
{
    av_packet_rescale_ts(packet, sourceTimeBase, stream->time_base);
    packet->stream_index = stream->index;
    const int rc = av_write_frame(m_fmt, packet);
    if (rc < 0) {
        fail(tr("Could not mux the stream: %1").arg(avError(rc)));
        return false;
    }
    avio_flush(m_fmt->pb);
    const QByteArray chunk = takeAvio();
    if (!chunk.isEmpty())
        emit mediaChunkReady(chunk, keyframe);
    return m_running;
}

void EncoderPipeline::closeCodec()
{
    if (m_audioCapture)
        m_audioCapture->stop();
    if (m_opened && m_fmt) {
        av_write_trailer(m_fmt);
        takeAvio();
    }
    m_opened = false;
    if (m_frame)
        av_frame_free(&m_frame);
    if (m_audioFrame)
        av_frame_free(&m_audioFrame);
    if (m_codec)
        avcodec_free_context(&m_codec);
    if (m_audioCodec)
        avcodec_free_context(&m_audioCodec);
    if (m_swr)
        swr_free(&m_swr);
    if (m_sws) {
        sws_freeContext(m_sws);
        m_sws = nullptr;
    }
    m_pcmBlocks.clear();
    m_lastAudioPts = -1;
    m_lastVideoPts = -1;
    m_syncOriginUs = -1;
    m_encodingUs = -1;
    m_audioCapture.reset();
    if (m_fmt) {
        m_fmt->pb = nullptr;
        avformat_free_context(m_fmt);
        m_fmt = nullptr;
        m_stream = nullptr;
        m_audioStream = nullptr;
    }
    if (m_avio) {
        unsigned char *buffer = m_avio->buffer;
        avio_context_free(&m_avio);
        av_free(buffer);
    }
    m_srcWidth = 0;
    m_srcHeight = 0;
}

void EncoderPipeline::fail(const QString &message)
{
    m_running = false;
    qCWarning(lcCast) << message;
    closeCodec();
    if (!m_failed) {
        m_failed = true;
        emit failed(message);
    }
}

QByteArray EncoderPipeline::takeAvio()
{
    QByteArray out;
    out.swap(m_avioBuffer);
    return out;
}

QString EncoderPipeline::avError(int error) const
{
    char buffer[AV_ERROR_MAX_STRING_SIZE];
    av_strerror(error, buffer, sizeof(buffer));
    return QString::fromUtf8(buffer);
}

QSize EncoderPipeline::outputSize(const QSize &input) const
{
    return evenSize(input, m_maxHeight);
}

int EncoderPipeline::writeAvio(void *opaque, const uint8_t *buf, int bufSize)
{
    auto *self = static_cast<EncoderPipeline *>(opaque);
    self->m_avioBuffer.append(reinterpret_cast<const char *>(buf), bufSize);
    return bufSize;
}
