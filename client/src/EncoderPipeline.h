#pragma once

#include <QByteArray>
#include <QElapsedTimer>
#include <QImage>
#include <QMutex>
#include <QObject>
#include <QSize>

#include <memory>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}

class SystemAudioCapture;

class EncoderPipeline : public QObject
{
    Q_OBJECT

public:
    explicit EncoderPipeline(QObject *parent = nullptr);
    ~EncoderPipeline() override;

    static bool writeTestFile(const QString &path, QString *error);

    void arm(int maxHeight, int fps, int bitrate);
    void offerFrame(QImage image);
    void stop();

signals:
    void initSegmentReady(const QByteArray &segment);
    void mediaChunkReady(const QByteArray &chunk, bool keyframe);
    void systemAudioReady(bool active);
    void ready();
    void failed(const QString &message);

private:
    static int writeAvio(void *opaque, const uint8_t *buf, int bufSize);
    QImage takeLatest();
    void schedule();
    bool encode(const QImage &image);
    bool open(const QImage &image);
    bool openAudio();
    void drainAudio();
    bool encodeAudioFrame(const char *pcm, int bytes);
    bool writeMuxPacket(AVPacket *packet, AVRational sourceTimeBase, AVStream *stream, bool keyframe);
    void closeCodec();
    void fail(const QString &message);
    QByteArray takeAvio();
    QString avError(int error) const;
    QSize outputSize(const QSize &input) const;

    QMutex m_mutex;
    QImage m_latest;
    bool m_haveFrame = false;
    bool m_pokeQueued = false;
    bool m_running = false;
    bool m_scheduled = false;
    bool m_opened = false;
    bool m_failed = false;
    bool m_readyEmitted = false;

    int m_maxHeight = 720;
    int m_fps = 30;
    int m_bitrate = 4000000;
    int m_intervalMs = 33;
    qint64 m_frameIndex = 0;
    qint64 m_lastVideoPts = -1;
    qint64 m_syncOriginMs = -1;
    qint64 m_nextDue = 0;
    QElapsedTimer m_clock;

    int m_srcWidth = 0;
    int m_srcHeight = 0;
    QByteArray m_avioBuffer;

    AVFormatContext *m_fmt = nullptr;
    AVCodecContext *m_codec = nullptr;
    AVStream *m_stream = nullptr;
    AVCodecContext *m_audioCodec = nullptr;
    AVStream *m_audioStream = nullptr;
    AVFrame *m_audioFrame = nullptr;
    SwrContext *m_swr = nullptr;
    AVIOContext *m_avio = nullptr;
    AVFrame *m_frame = nullptr;
    SwsContext *m_sws = nullptr;
    std::unique_ptr<SystemAudioCapture> m_audioCapture;
    QByteArray m_pcm;
    qint64 m_audioPts = 0;
};
