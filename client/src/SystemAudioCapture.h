#pragma once

#include <QByteArray>
#include <QString>

struct pa_mainloop;
struct pa_context;
struct pa_stream;

class SystemAudioCapture
{
public:
    SystemAudioCapture();
    ~SystemAudioCapture();

    bool start(QString *error);
    void stop();
    void pump();
    QByteArray take();
    bool active() const { return m_stream != nullptr; }

    static constexpr int kSampleRate = 48000;
    static constexpr int kChannels = 2;

private:
    bool waitFor(int timeoutMs, bool (*ready)(SystemAudioCapture *));
    static bool contextReady(SystemAudioCapture *self);
    static bool streamReady(SystemAudioCapture *self);
    static void onRead(pa_stream *stream, size_t bytes, void *userdata);

    pa_mainloop *m_loop = nullptr;
    pa_context *m_context = nullptr;
    pa_stream *m_stream = nullptr;
    QByteArray m_pending;
    QString m_error;
};
