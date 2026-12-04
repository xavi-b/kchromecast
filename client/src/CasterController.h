#pragma once

#include <QObject>
#include <QStringList>
#include <QVideoSink>
#include <QtQmlIntegration/qqmlintegration.h>

class EncoderPipeline;
class QJSEngine;
class QMediaCaptureSession;
class QQmlEngine;
class QScreenCapture;
class QThread;
class QVideoFrame;
class TvStreamClient;

class CasterController : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

    Q_PROPERTY(QString host READ host WRITE setHost NOTIFY hostChanged)
    Q_PROPERTY(int port READ port WRITE setPort NOTIFY portChanged)
    Q_PROPERTY(QStringList screenLabels READ screenLabels NOTIFY screenLabelsChanged)
    Q_PROPERTY(QStringList qualityLabels READ qualityLabels CONSTANT)
    Q_PROPERTY(int qualityIndex READ qualityIndex WRITE setQualityIndex NOTIFY qualityIndexChanged)
    Q_PROPERTY(QString status READ status NOTIFY statusChanged)
    Q_PROPERTY(bool casting READ casting NOTIFY castingChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
    Q_PROPERTY(bool canCast READ canCast NOTIFY canCastChanged)
    Q_PROPERTY(QString deviceName READ deviceName NOTIFY hostChanged)
    Q_PROPERTY(QVideoSink *previewSink READ previewSink WRITE setPreviewSink NOTIFY previewSinkChanged)

public:
    explicit CasterController(QObject *parent = nullptr);
    ~CasterController() override;

    static CasterController *create(QQmlEngine *qmlEngine, QJSEngine *jsEngine);

    QString host() const { return m_host; }
    void setHost(const QString &host);
    int port() const { return m_port; }
    void setPort(int port);
    QStringList screenLabels() const { return m_screenLabels; }
    QStringList qualityLabels() const { return m_qualityLabels; }
    int qualityIndex() const { return m_qualityIndex; }
    void setQualityIndex(int index);
    QString status() const { return m_status; }
    bool casting() const;
    bool busy() const;
    bool canCast() const;
    QString deviceName() const { return m_host.trimmed(); }
    QVideoSink *previewSink() const { return m_previewSink; }
    void setPreviewSink(QVideoSink *sink);

    Q_INVOKABLE void startCast();
    Q_INVOKABLE void stopCast();

signals:
    void hostChanged();
    void portChanged();
    void screenLabelsChanged();
    void qualityIndexChanged();
    void statusChanged();
    void castingChanged();
    void busyChanged();
    void canCastChanged();
    void previewSinkChanged();

private:
    enum class Phase {
        Idle,
        WaitingForShare,
        Casting,
    };

    struct Quality {
        int maxHeight;
        int fps;
        int bitrate;
    };

    void refreshScreens();
    void setStatus(const QString &status);
    void setPhase(Phase phase);
    void beginPipeline();
    void onFrame(const QVideoFrame &frame);
    void fail(const QString &message);
    QString castingStatus() const;
    Quality currentQuality() const;
    qint64 frameCapturedUs(const QVideoFrame &frame);
    void resetFrameClock();

    TvStreamClient *m_client = nullptr;
    QScreenCapture *m_capture = nullptr;
    QMediaCaptureSession *m_session = nullptr;
    QVideoSink *m_sink = nullptr;
    QVideoSink *m_previewSink = nullptr;
    QThread *m_thread = nullptr;
    EncoderPipeline *m_pipeline = nullptr;

    Phase m_phase = Phase::Idle;
    int m_qualityIndex = 0;
    int m_port = 8945;
    QStringList m_qualityLabels;
    QString m_status;
    QString m_host;
    QStringList m_screenLabels;
    bool m_systemAudio = false;
    bool m_loggedFrameClock = false;
    int m_frameScale = 0;
    qint64 m_frameClockOrigin = -1;
    qint64 m_frameMonoOrigin = -1;
};
