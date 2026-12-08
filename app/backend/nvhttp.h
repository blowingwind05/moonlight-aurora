#pragma once

#include "identitymanager.h"
#include "nvapp.h"
#include "nvaddress.h"

#include <Limelight.h>

#include <QUrl>
#ifdef AURORA_STREAM_RUNTIME
#include <QDeadlineTimer>
#include <functional>
#endif
#include <QNetworkAccessManager>
#include <QNetworkReply>

class NvComputer;

class NvDisplayMode
{
public:
    bool operator==(const NvDisplayMode& other) const
    {
        return width == other.width &&
                height == other.height &&
                refreshRate == other.refreshRate;
    }

    int width;
    int height;
    int refreshRate;
};
Q_DECLARE_TYPEINFO(NvDisplayMode, Q_PRIMITIVE_TYPE);

class GfeHttpResponseException : public std::exception
{
public:
    GfeHttpResponseException(int statusCode, QString message) :
        m_StatusCode(statusCode),
        m_StatusMessage(message)
    {

    }

    const char* what() const throw()
    {
        return m_StatusMessage.toLatin1();
    }

    const char* getStatusMessage() const
    {
        return m_StatusMessage.toLatin1();
    }

    int getStatusCode() const
    {
        return m_StatusCode;
    }

    QString toQString() const
    {
        return m_StatusMessage + " (Error " + QString::number(m_StatusCode) + ")";
    }

private:
    int m_StatusCode;
    QString m_StatusMessage;
};

class QtNetworkReplyException : public std::exception
{
public:
    QtNetworkReplyException(QNetworkReply::NetworkError error, QString errorText) :
        m_Error(error),
        m_ErrorText(errorText)
    {

    }

    const char* what() const throw()
    {
        return m_ErrorText.toLatin1();
    }

    const char* getErrorText() const
    {
        return m_ErrorText.toLatin1();
    }

    QNetworkReply::NetworkError getError() const
    {
        return m_Error;
    }

    QString toQString() const
    {
        return m_ErrorText + " (Error " + QString::number(m_Error) + ")";
    }

private:
    QNetworkReply::NetworkError m_Error;
    QString m_ErrorText;
};

#ifdef AURORA_STREAM_RUNTIME
namespace AuroraBitrate { struct Request; }
#endif

class NvHTTP : public QObject
{
    Q_OBJECT

public:
    enum NvLogLevel {
        NVLL_NONE,
        NVLL_ERROR,
        NVLL_VERBOSE
    };

    explicit NvHTTP(NvAddress address, uint16_t httpsPort, QSslCertificate serverCert, bool exactEndpoint = false);

    explicit NvHTTP(NvComputer* computer);

    static
    int
    getCurrentGame(QString serverInfo);

    QString
    getServerInfo(NvLogLevel logLevel, bool fastFail = false);

#ifdef AURORA_STREAM_RUNTIME
    bool hasPinnedServerInfo() const { return m_PinnedServerInfo; }
    int lastHttpStatus() const { return m_LastHttpStatus; }
    QString getAuroraPairedServerInfo(const QSslConfiguration& clientIdentity);
    void setAuroraPairedControlDeadline(QDeadlineTimer deadline, std::function<bool()> cancelled);
#endif

    static
    void
    verifyResponseStatus(QString xml, bool logFailure = true);

    static
    QString
    getXmlString(QString xml,
                 QString tagName);

    static
    QByteArray
    getXmlStringFromHex(QString xml,
                        QString tagName);

    QString
    openConnectionToString(QUrl baseUrl,
                           QString command,
                           QString arguments,
                           int timeoutMs,
                           NvLogLevel logLevel = NvLogLevel::NVLL_VERBOSE);

    void setServerCert(QSslCertificate serverCert);

    void setAddress(NvAddress address);
    void setHttpsPort(uint16_t port);

    NvAddress address();

    QSslCertificate serverCert();

    static NvAddress gameStreamRelayAddress();
    static uint16_t gameStreamRelayBase(const NvAddress& address);
    static bool hasAuthenticatedHostFingerprint();

    uint16_t httpPort();

    uint16_t httpsPort();

    static
    QVector<int>
    parseQuad(QString quad);

    void
    quitApp();

    bool
    startApp(QString verb,
             bool isGfe,
             int appId,
             PSTREAM_CONFIGURATION streamConfig,
             bool sops,
             bool localAudio,
             int gamepadMask,
             bool persistGameControllersOnDisconnect,
             QString& rtspSessionUrl,
             bool requestClientCursor = false,
             bool requestDisplaySwitch = false);

    QVector<NvApp>
    getAppList();

    QImage
    getBoxArt(int appId);

    QByteArray getAuroraWallpaper(const QString& revision);
    void sendAuroraPower(const QString& action, const QSslConfiguration& clientIdentity);
    QByteArray sendAuroraPrivacy(const QString& action, const QSslConfiguration& clientIdentity);
#ifdef AURORA_STREAM_RUNTIME
    static bool isValidAuroraSafetyRequest(const QString& sessionId, const QString& action);
    QByteArray sendAuroraSessionSafety(const QString& sessionId, const QString& action,
                                       const QSslConfiguration& clientIdentity);
    QByteArray sendAuroraBitrate(const AuroraBitrate::Request& request, const QSslConfiguration& clientIdentity);
    QByteArray sendAuroraDisplayControl(const QString& action, const QString& id,
                                        const QSslConfiguration& clientIdentity,
                                        int width = 0, int height = 0, int fps = 0);
    QByteArray sendAuroraPrivacyAppearance(const QString& action, const QByteArray& png,
                                          const QSslConfiguration& clientIdentity, bool binaryImage = false);
#endif

    static
    QVector<NvDisplayMode>
    getDisplayModeList(QString serverInfo);

    QUrl m_BaseUrlHttp;
    QUrl m_BaseUrlHttps;
private:
    bool matchesServerCertificate(const QSslCertificate& certificate) const;
    bool auroraPairedControlStopped() const;
    QString getServerInfo(NvLogLevel logLevel, bool fastFail, const QSslConfiguration* clientIdentity);
    QString openConnectionToString(QUrl baseUrl, QString command, QString arguments, int timeoutMs,
                                   NvLogLevel logLevel, const QSslConfiguration* clientIdentity);
    void
    handleSslErrors(QNetworkReply* reply, const QList<QSslError>& errors);

    QNetworkReply*
    openConnection(QUrl baseUrl,
                   QString command,
                   QString arguments,
                   int timeoutMs,
                   NvLogLevel logLevel,
                   qint64 maxBytes = 0,
                   const QSslConfiguration* pinnedPostIdentity = nullptr,
                   bool* pairedNotFound = nullptr,
                   const QByteArray& postData = {},
                   bool pairedGet = false,
                   const QSslConfiguration* serverInfoIdentity = nullptr);

    QNetworkReply* openAuroraPairedPost(const QString& command, const QString& query,
                                      const QSslConfiguration& clientIdentity, qint64 maxBytes,
                                      bool* pairedNotFound = nullptr);

    NvAddress m_Address;
    QNetworkAccessManager m_Nam;
    QSslCertificate m_ServerCert;
#ifdef AURORA_STREAM_RUNTIME
    bool m_PinnedServerInfo = false;
    QDeadlineTimer m_AuroraControlDeadline{QDeadlineTimer::Forever};
    int m_LastHttpStatus = 0;
    std::function<bool()> m_AuroraControlCancelled;
#endif
    bool m_ExactEndpoint;
};
