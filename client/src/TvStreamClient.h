#pragma once

#include <QByteArray>
#include <QObject>
#include <QString>

class QTcpSocket;
class QTimer;

class TvStreamClient : public QObject
{
    Q_OBJECT

public:
    explicit TvStreamClient(QObject *parent = nullptr);

    void start(const QString &host, int port);
    void stop();
    void writeInit(const QByteArray &segment);
    void writeMedia(const QByteArray &chunk);

signals:
    void connected();
    void streaming();
    void failed(const QString &message);

private:
    void flush();
    void fail(const QString &message);
    void noteError(const QString &message);

    QTcpSocket *m_socket = nullptr;
    QTimer *m_connectTimer = nullptr;
    QString m_host;
    int m_port = 0;
    QByteArray m_init;
    QByteArray m_pending;
    QString m_pendingError;
    bool m_started = false;
    bool m_stopping = false;
    bool m_sentInit = false;
    bool m_signaledStreaming = false;
};
