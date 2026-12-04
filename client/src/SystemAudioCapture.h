#pragma once

#include <QByteArray>
#include <QList>
#include <QString>

struct pa_mainloop;
struct pa_context;
struct pa_stream;

class SystemAudioCapture
{
public:
    struct SampleBlock {
        QByteArray pcm;
        qint64 startUs = 0;
    };

    SystemAudioCapture();
    ~SystemAudioCapture();

    bool start(QString *error);
    void stop();
    void pump();
    QList<SampleBlock> take();
    bool active() const { return m_stream != nullptr; }

    static constexpr int kSampleRate = 48000;
    static constexpr int kChannels = 2;

private:
    bool waitFor(int timeoutMs, bool (*ready)(SystemAudioCapture *));
    bool heardEndUs(qint64 *endUs);
    static bool contextReady(SystemAudioCapture *self);
    static bool streamReady(SystemAudioCapture *self);
    static void onRead(pa_stream *stream, size_t bytes, void *userdata);

    pa_mainloop *m_loop = nullptr;
    pa_context *m_context = nullptr;
    pa_stream *m_stream = nullptr;
    QList<SampleBlock> m_pending;
    QByteArray m_unstamped;
    QString m_error;
    bool m_loggedLatency = false;
};
