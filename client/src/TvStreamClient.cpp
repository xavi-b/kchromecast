#include "TvStreamClient.h"

#include "Log.h"

#include <QTcpSocket>
#include <QTimer>

namespace {
constexpr int kConnectTimeoutMs = 5000;
constexpr qint64 kMaxQueuedBytes = 8 * 1024 * 1024;
}

TvStreamClient::TvStreamClient(QObject *parent)
    : QObject(parent)
{
    m_socket = new QTcpSocket(this);
    m_socket->setSocketOption(QAbstractSocket::LowDelayOption, 1);
    m_connectTimer = new QTimer(this);
    m_connectTimer->setSingleShot(true);

    connect(m_socket, &QTcpSocket::connected, this, [this] {
        m_connectTimer->stop();
        qCInfo(lcCast) << "Connected to TV" << m_host << m_port;
        emit connected();
        flush();
    });
    connect(m_socket, &QTcpSocket::errorOccurred, this, [this](QAbstractSocket::SocketError error) {
        if (m_stopping || !m_started || error == QAbstractSocket::RemoteHostClosedError)
            return;
        if (error == QAbstractSocket::ConnectionRefusedError) {
            noteError(tr("The TV refused the connection. Open KChromecast on the TV."));
            return;
        }
        noteError(tr("Could not reach the TV: %1").arg(m_socket->errorString()));
    });
    connect(m_socket, &QTcpSocket::disconnected, this, [this] {
        if (m_stopping || !m_started)
            return;
        const QString message = m_pendingError.isEmpty() ? tr("The TV closed the connection.") : m_pendingError;
        fail(message);
    });
    connect(m_connectTimer, &QTimer::timeout, this, [this] {
        if (!m_started || m_socket->state() == QAbstractSocket::ConnectedState)
            return;
        noteError(tr("Could not reach the TV at %1 port %2. Open KChromecast on the TV.").arg(m_host).arg(m_port));
        m_socket->abort();
    });
}

void TvStreamClient::start(const QString &host, int port)
{
    stop();
    m_host = host.trimmed();
    m_port = port;
    m_started = true;
    m_stopping = false;
    m_pendingError.clear();
    qCInfo(lcCast) << "Connecting to TV" << m_host << m_port;
    m_socket->connectToHost(m_host, static_cast<quint16>(m_port));
    m_connectTimer->start(kConnectTimeoutMs);
}

void TvStreamClient::stop()
{
    m_stopping = true;
    m_connectTimer->stop();
    m_socket->abort();
    m_init.clear();
    m_pending.clear();
    m_pendingError.clear();
    m_sentInit = false;
    m_signaledStreaming = false;
    m_started = false;
    m_stopping = false;
}

void TvStreamClient::writeInit(const QByteArray &segment)
{
    if (!m_started || segment.isEmpty())
        return;
    m_init = segment;
    m_sentInit = false;
    flush();
}

void TvStreamClient::writeMedia(const QByteArray &chunk)
{
    if (!m_started || chunk.isEmpty())
        return;
    if (m_socket->state() == QAbstractSocket::ConnectedState && m_sentInit) {
        if (m_socket->bytesToWrite() > kMaxQueuedBytes) {
            fail(tr("The TV is not keeping up with the stream."));
            return;
        }
        if (m_socket->write(chunk) < 0)
            fail(tr("Could not send the stream: %1").arg(m_socket->errorString()));
        return;
    }
    if (m_pending.size() > kMaxQueuedBytes) {
        fail(tr("The TV is not keeping up with the stream."));
        return;
    }
    m_pending.append(chunk);
}

void TvStreamClient::flush()
{
    if (!m_started || m_socket->state() != QAbstractSocket::ConnectedState)
        return;
    if (!m_sentInit) {
        if (m_init.isEmpty())
            return;
        if (m_socket->write(m_init) < 0) {
            fail(tr("Could not send the stream: %1").arg(m_socket->errorString()));
            return;
        }
        m_init.clear();
        m_sentInit = true;
    }
    if (!m_pending.isEmpty()) {
        if (m_socket->write(m_pending) < 0) {
            fail(tr("Could not send the stream: %1").arg(m_socket->errorString()));
            return;
        }
        m_pending.clear();
    }
    if (m_sentInit && !m_signaledStreaming) {
        m_signaledStreaming = true;
        emit streaming();
    }
}

void TvStreamClient::fail(const QString &message)
{
    if (!m_started || m_stopping)
        return;
    qCWarning(lcCast) << message;
    stop();
    emit failed(message);
}

void TvStreamClient::noteError(const QString &message)
{
    if (m_pendingError.isEmpty())
        m_pendingError = message;
}
