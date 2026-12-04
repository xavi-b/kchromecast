#include "CasterController.h"

#include "EncoderPipeline.h"
#include "Log.h"
#include "MonotonicClock.h"
#include "TvStreamClient.h"

#include <QGuiApplication>
#include <QMediaCaptureSession>
#include <QMetaObject>
#include <QQmlEngine>
#include <QScreen>
#include <QScreenCapture>
#include <QSettings>
#include <QThread>
#include <QVideoFrame>
#include <QVideoSink>

CasterController::CasterController(QObject *parent)
    : QObject(parent)
    , m_qualityLabels({tr("720p · 30 fps · 4 Mb/s"), tr("1080p · 30 fps · 8 Mb/s")})
    , m_status(tr("Open KChromecast on the TV, then cast a screen."))
{
    QSettings settings;
    m_host = settings.value(QStringLiteral("host"), QStringLiteral("192.168.1.78")).toString();
    m_port = settings.value(QStringLiteral("port"), 8945).toInt();
    if (m_port == 8765 || m_port < 1 || m_port > 65535) {
        m_port = 8945;
        settings.setValue(QStringLiteral("port"), m_port);
    }

    m_client = new TvStreamClient(this);
    m_capture = new QScreenCapture(this);
    m_session = new QMediaCaptureSession(this);
    m_sink = new QVideoSink(this);
    m_session->setScreenCapture(m_capture);
    m_session->setVideoSink(m_sink);

    m_thread = new QThread(this);
    m_thread->setObjectName(QStringLiteral("kchromecast-encoder"));
    m_pipeline = new EncoderPipeline;
    m_pipeline->moveToThread(m_thread);
    m_thread->start();

    connect(m_sink, &QVideoSink::videoFrameChanged, this, [this](const QVideoFrame &frame) { onFrame(frame); });
    connect(m_capture, &QScreenCapture::errorOccurred, this, [this](QScreenCapture::Error error, const QString &text) {
        if (error == QScreenCapture::NoError || m_phase == Phase::Idle)
            return;
        fail(text.isEmpty() ? tr("Screen capture failed.") : text);
    });
    connect(m_capture, &QScreenCapture::activeChanged, this, [this](bool active) {
        if (active && m_phase == Phase::WaitingForShare)
            setStatus(tr("Receiving the screen…"));
    });

    connect(m_pipeline, &EncoderPipeline::initSegmentReady, m_client, &TvStreamClient::writeInit);
    connect(m_pipeline, &EncoderPipeline::mediaChunkReady, m_client, [this](const QByteArray &chunk, bool) {
        m_client->writeMedia(chunk);
    });
    connect(m_pipeline, &EncoderPipeline::systemAudioReady, this, [this](bool active) {
        m_systemAudio = active;
        if (m_phase == Phase::Casting)
            setStatus(castingStatus());
    });
    connect(m_pipeline, &EncoderPipeline::failed, this, [this](const QString &message) { fail(message); });

    connect(m_client, &TvStreamClient::connected, this, [this] {
        if (m_phase == Phase::WaitingForShare)
            setStatus(tr("Connected to %1. Share a screen in the Plasma dialog.").arg(deviceName()));
    });
    connect(m_client, &TvStreamClient::streaming, this, [this] {
        if (m_phase == Phase::Idle)
            return;
        setPhase(Phase::Casting);
        setStatus(castingStatus());
    });
    connect(m_client, &TvStreamClient::failed, this, [this](const QString &message) { fail(message); });

    connect(qApp, &QGuiApplication::screenAdded, this, &CasterController::refreshScreens);
    connect(qApp, &QGuiApplication::screenRemoved, this, &CasterController::refreshScreens);
    refreshScreens();
}

CasterController::~CasterController()
{
    stopCast();
    if (!m_pipeline)
        return;
    QMetaObject::invokeMethod(m_pipeline, [this] {
        m_pipeline->stop();
        m_pipeline->moveToThread(qApp->thread());
    }, Qt::BlockingQueuedConnection);
    m_thread->quit();
    m_thread->wait();
    delete m_pipeline;
    m_pipeline = nullptr;
}

CasterController *CasterController::create(QQmlEngine *, QJSEngine *)
{
    return new CasterController;
}

void CasterController::setHost(const QString &host)
{
    if (m_phase != Phase::Idle || host == m_host)
        return;
    m_host = host;
    QSettings().setValue(QStringLiteral("host"), m_host);
    emit hostChanged();
    emit canCastChanged();
}

void CasterController::setPort(int port)
{
    if (m_phase != Phase::Idle || port == m_port || port < 1 || port > 65535)
        return;
    m_port = port;
    QSettings().setValue(QStringLiteral("port"), m_port);
    emit portChanged();
    emit canCastChanged();
}

void CasterController::setQualityIndex(int index)
{
    if (index == m_qualityIndex || index < 0 || index >= m_qualityLabels.size())
        return;
    m_qualityIndex = index;
    emit qualityIndexChanged();
}

void CasterController::setPreviewSink(QVideoSink *sink)
{
    if (m_previewSink == sink)
        return;
    m_previewSink = sink;
    emit previewSinkChanged();
}

bool CasterController::casting() const
{
    return m_phase != Phase::Idle;
}

bool CasterController::busy() const
{
    return m_phase == Phase::WaitingForShare;
}

bool CasterController::canCast() const
{
    return m_phase == Phase::Idle && !m_host.trimmed().isEmpty() && m_port > 0 && m_port <= 65535;
}

void CasterController::startCast()
{
    if (!canCast())
        return;
    m_systemAudio = false;
    resetFrameClock();
    setPhase(Phase::WaitingForShare);
    setStatus(tr("Connecting to %1…").arg(deviceName()));
    m_client->start(m_host, m_port);
    beginPipeline();
    // Wayland does not let an app pick a monitor. Plasma's portal dialog does.
    m_capture->start();
}

void CasterController::stopCast()
{
    if (m_phase == Phase::Idle && !m_capture->isActive())
        return;
    const bool wasCasting = m_phase != Phase::Idle;
    resetFrameClock();
    setPhase(Phase::Idle);
    m_capture->stop();
    QMetaObject::invokeMethod(m_pipeline, [this] { m_pipeline->stop(); }, Qt::BlockingQueuedConnection);
    m_client->stop();
    if (wasCasting)
        setStatus(tr("Stopped."));
    emit canCastChanged();
}

void CasterController::refreshScreens()
{
    QStringList labels;
    const QScreen *primary = QGuiApplication::primaryScreen();
    const auto screens = QGuiApplication::screens();
    for (QScreen *screen : screens) {
        const QString name = screen->name().isEmpty() ? tr("Screen") : screen->name();
        const QSize size = screen->size();
        if (screen == primary) {
            labels.append(tr("%1 — %2×%3, primary").arg(name, QString::number(size.width()), QString::number(size.height())));
        } else {
            labels.append(tr("%1 — %2×%3").arg(name, QString::number(size.width()), QString::number(size.height())));
        }
    }
    if (labels == m_screenLabels)
        return;
    m_screenLabels = labels;
    emit screenLabelsChanged();
}

QString CasterController::castingStatus() const
{
    if (m_systemAudio)
        return tr("Casting to %1, with this computer's sound.").arg(deviceName());
    return tr("Casting to %1. This computer's sound was not captured.").arg(deviceName());
}

void CasterController::setStatus(const QString &status)
{
    if (m_status == status)
        return;
    m_status = status;
    emit statusChanged();
}

void CasterController::setPhase(Phase phase)
{
    if (m_phase == phase)
        return;
    const bool wasCasting = casting();
    const bool wasBusy = busy();
    m_phase = phase;
    if (wasCasting != casting())
        emit castingChanged();
    if (wasBusy != busy())
        emit busyChanged();
    emit canCastChanged();
}

void CasterController::beginPipeline()
{
    const Quality quality = currentQuality();
    QMetaObject::invokeMethod(m_pipeline, [this, quality] {
        m_pipeline->arm(quality.maxHeight, quality.fps, quality.bitrate);
    }, Qt::QueuedConnection);
}

void CasterController::onFrame(const QVideoFrame &frame)
{
    if (m_phase == Phase::Idle)
        return;
    if (m_previewSink)
        m_previewSink->setVideoFrame(frame);
    QImage image = frame.toImage();
    if (image.isNull())
        return;
    if (image.format() != QImage::Format_ARGB32)
        image = image.convertToFormat(QImage::Format_ARGB32);
    m_pipeline->offerFrame(std::move(image), frameCapturedUs(frame));
}

qint64 CasterController::frameCapturedUs(const QVideoFrame &frame)
{
    const qint64 now = monotonicMicroseconds();
    const qint64 start = frame.startTime();
    if (!m_loggedFrameClock) {
        m_loggedFrameClock = true;
        qCInfo(lcCast) << "First screen frame startTime" << start;
    }
    if (start < 0)
        return now;
    // PipeWire's clock is CLOCK_MONOTONIC. Use it when Qt already stored it.
    if (qAbs(start - now) < 5000000)
        return start;
    if (qAbs(start / 1000 - now) < 5000000)
        return start / 1000;

    // A private media clock. Lock the unit from the first real frame step,
    // and keep arrival time until that step is visible.
    if (m_frameScale == 0) {
        if (m_frameClockOrigin < 0) {
            m_frameClockOrigin = start;
            m_frameMonoOrigin = now;
            return now;
        }
        const qint64 step = start - m_frameClockOrigin;
        if (step > 1000 && step < 100000) {
            m_frameScale = 1;
            qCInfo(lcCast) << "Screen time is a private microsecond clock";
        } else if (step > 1000000 && step < 100000000) {
            m_frameScale = 2;
            qCInfo(lcCast) << "Screen time is a private nanosecond clock";
        } else {
            m_frameClockOrigin = start;
            m_frameMonoOrigin = now;
            return now;
        }
    }
    qint64 delta = start - m_frameClockOrigin;
    if (m_frameScale == 2)
        delta /= 1000;
    return m_frameMonoOrigin + delta;
}

void CasterController::resetFrameClock()
{
    m_loggedFrameClock = false;
    m_frameScale = 0;
    m_frameClockOrigin = -1;
    m_frameMonoOrigin = -1;
}

void CasterController::fail(const QString &message)
{
    if (m_phase == Phase::Idle)
        return;
    stopCast();
    setStatus(message);
}

CasterController::Quality CasterController::currentQuality() const
{
    if (m_qualityIndex == 1)
        return {1080, 30, 8000000};
    return {720, 30, 4000000};
}
