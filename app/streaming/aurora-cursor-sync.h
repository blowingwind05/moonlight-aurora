#pragma once

#include "aurora-cursor-shape-codec.h"

#include <QSslConfiguration>
#include <QThread>
#include <QUrl>

#include <functional>

class AuroraCursorSync : private QThread {
public:
    using UpdateCallback = std::function<void(AuroraCursor::Update)>;

    AuroraCursorSync(QSslCertificate serverCert, const QString& address, quint16 httpsPort,
                     UpdateCallback onUpdate);
    ~AuroraCursorSync() override;

    using QThread::start;
    void stop();

private:
    void run() override;

    QSslCertificate m_ServerCert;
    QSslConfiguration m_Identity;
    UpdateCallback m_OnUpdate;
    QUrl m_Url;
};
