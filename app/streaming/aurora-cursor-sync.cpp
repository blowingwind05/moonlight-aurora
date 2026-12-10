#include "aurora-cursor-sync.h"
#include "backend/identitymanager.h"

#include <QHash>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QSslSocket>
#include <QTimer>
#include <QUrlQuery>

#include <algorithm>
#include <utility>

namespace {

class CursorPoller : public QObject {
public:
    CursorPoller(const QUrl& url, const QSslConfiguration& ssl, const QSslCertificate& serverCert,
                 const AuroraCursorSync::UpdateCallback& onUpdate)
        : m_Url(url), m_Ssl(ssl), m_ServerCert(serverCert), m_OnUpdate(onUpdate)
    {
        m_Network.setProxy(QNetworkProxy::NoProxy);
        connect(&m_Network, &QNetworkAccessManager::sslErrors, this,
                [this](QNetworkReply* reply, const QList<QSslError>& errors) {
            if (reply->sslConfiguration().peerCertificate() != m_ServerCert) {
                QThread::currentThread()->quit();
                reply->abort();
                return;
            }
            if (std::all_of(errors.cbegin(), errors.cend(), [this](const QSslError& error) {
                if (error.certificate() != m_ServerCert) return false;
                switch (error.error()) {
                case QSslError::SelfSignedCertificate:
                case QSslError::HostNameMismatch:
                case QSslError::CertificateUntrusted:
                case QSslError::UnableToGetLocalIssuerCertificate:
                    return true;
                default:
                    return false;
                }
            })) {
                reply->ignoreSslErrors(errors);
            }
        });
        // Every new connection is checked before Qt sends the first GET. Reused
        // connections have already passed this check in this private manager.
        connect(&m_Network, &QNetworkAccessManager::encrypted, this, [this](QNetworkReply* reply) {
            if (reply->sslConfiguration().peerCertificate() != m_ServerCert) {
                QThread::currentThread()->quit();
                reply->abort();
            }
        });
    }

    ~CursorPoller() override
    {
        if (m_Reply) {
            disconnect(m_Reply, nullptr, this, nullptr);
            m_Reply->abort();
        }
    }

    void poll()
    {
        if (QThread::currentThread()->isInterruptionRequested()) return;

        QUrl url(m_Url);
        QUrlQuery query;
        query.addQueryItem(QStringLiteral("since"), QString::number(m_Since));
        query.addQueryItem(QStringLiteral("wait"), QStringLiteral("2500"));
        query.addQueryItem(QStringLiteral("cached"), m_CacheOrder.buildCachedQueryParam());
        url.setQuery(query);

        QNetworkRequest request(url);
        request.setSslConfiguration(m_Ssl);
        request.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
        request.setRawHeader("Accept-Encoding", "identity");
        request.setRawHeader("X-Aurora-Cursor-Version", "2");
        request.setTransferTimeout(6000);

        auto* reply = m_Reply = m_Network.get(request);
        reply->setReadBufferSize(AuroraCursor::MaxReplyBytes + 1);
        connect(reply, &QNetworkReply::readyRead, this, [reply] {
            if (reply->bytesAvailable() > AuroraCursor::MaxReplyBytes) reply->abort();
        });
        connect(reply, &QNetworkReply::finished, this, [this, reply] {
            m_Reply = nullptr;
            reply->deleteLater();
            if (QThread::currentThread()->isInterruptionRequested()) return;

            const auto status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            switch (status) {
            case 401:
            case 403:
                QThread::currentThread()->quit();
                return;
            case 404:
            case 405:
            case 501:
                if (m_UnsupportedReply) QThread::currentThread()->quit();
                else {
                    m_UnsupportedReply = true;
                    QTimer::singleShot(500, this, &CursorPoller::poll);
                }
                return;
            }
            m_UnsupportedReply = false;

            if (status == 200 && reply->error() == QNetworkReply::NoError) {
                auto update = AuroraCursor::parseResponse(reply->read(AuroraCursor::MaxReplyBytes + 1));
                if (update && resolveShape(*update)) {
                    m_Since = update->seq;
                    m_BackoffMs = 250;
                    if (!update->unchanged) m_OnUpdate(std::move(*update));
                    poll();
                    return;
                }
            }

            QTimer::singleShot(m_BackoffMs, this, &CursorPoller::poll);
            m_BackoffMs = qMin(m_BackoffMs * 2, 1000);
        });
    }

private:
    bool resolveShape(AuroraCursor::Update& update)
    {
        if (update.unchanged || !update.visible) return true;

        const auto id = update.shape.id;
        if (update.shape.rgba.isEmpty()) {
            const auto cached = m_Cache.constFind(id);
            if (cached == m_Cache.cend()) {
                // Ask for the current snapshot again if the host omitted an unknown shape.
                m_Since = 0;
                return false;
            }
            update.shape = *cached;
        } else {
            m_Cache.insert(id, update.shape);
        }

        const auto evicted = m_CacheOrder.touch(id);
        if (!evicted.isEmpty()) m_Cache.remove(evicted);
        return true;
    }

    const QUrl& m_Url;
    const QSslConfiguration& m_Ssl;
    const QSslCertificate& m_ServerCert;
    const AuroraCursorSync::UpdateCallback& m_OnUpdate;
    QNetworkAccessManager m_Network;
    QNetworkReply* m_Reply = nullptr;
    QHash<QString, AuroraCursor::Shape> m_Cache;
    AuroraCursor::LruOrder m_CacheOrder;
    quint64 m_Since = 0;
    bool m_UnsupportedReply = false;
    int m_BackoffMs = 250;
};

} // namespace

AuroraCursorSync::AuroraCursorSync(QSslCertificate serverCert, const QString& address, quint16 httpsPort,
                                   UpdateCallback onUpdate)
    : m_ServerCert(std::move(serverCert)), m_Identity(IdentityManager::get()->getSslConfig()),
      m_OnUpdate(std::move(onUpdate))
{
    m_Url.setScheme(QStringLiteral("https"));
    m_Url.setHost(address);
    m_Url.setPort(httpsPort);
    m_Url.setPath(QStringLiteral("/aurora-cursor-shape"));

    m_Identity.setCaCertificates({m_ServerCert});
    m_Identity.setPeerVerifyMode(QSslSocket::VerifyPeer);
    m_Identity.setSslOption(QSsl::SslOptionDisableSessionTickets, true);
    m_Identity.setSslOption(QSsl::SslOptionDisableSessionSharing, true);
}

AuroraCursorSync::~AuroraCursorSync()
{
    stop();
}

void AuroraCursorSync::stop()
{
    requestInterruption();
    quit();
    wait();
}

void AuroraCursorSync::run()
{
    if (isInterruptionRequested()) return;
    CursorPoller poller(m_Url, m_Identity, m_ServerCert, m_OnUpdate);
    QTimer::singleShot(0, &poller, &CursorPoller::poll);
    exec();
    // CursorPoller aborts its in-flight reply here, on the network thread.
}
