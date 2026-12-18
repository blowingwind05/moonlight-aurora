#include "nvcomputer.h"
#ifdef AURORA_STREAM_RUNTIME
#include "../qt-session/AuroraPrivacyArtwork.h"
#endif
#ifdef AURORA_STREAM_RUNTIME
#include "../AuroraStreamEntry.h"
#include "../AuroraStreamSessionProtocol.h"
#include "../AuroraStreamSessionSafety.h"
#include "aurora-bitrate.h"
#include "aurora_video.h"
#include "aurora_session.h"
#include "aurora_presence.h"
#include "aurora_identity.h"
#endif
#include <Limelight.h>

#include <QCryptographicHash>
#include <QDebug>
#include <QUuid>
#include <QtNetwork/QNetworkReply>
#include <QEventLoop>
#include <QTimer>
#include <algorithm>
#include <limits>
#include <utility>
#if defined(Q_OS_DARWIN) && defined(AURORA_STREAM_RUNTIME)
#include <QThread>
#endif
#include <QXmlStreamReader>
#include <QSslKey>
#include <QSslSocket>
#include <QImageReader>
#include <QtEndian>
#include <QNetworkProxy>

#define FAST_FAIL_TIMEOUT_MS 2000
#define REQUEST_TIMEOUT_MS 5000
#define LAUNCH_TIMEOUT_MS 120000
#define RESUME_TIMEOUT_MS 30000
#define QUIT_TIMEOUT_MS 30000

static constexpr qint64 AURORA_PAIRED_RESPONSE_LIMIT = 64;

#ifdef AURORA_STREAM_RUNTIME
static bool isAuroraSafetySessionId(const QString& sessionId)
{
    return AuroraBitrate::validSession(sessionId.toLatin1());
}
#endif

NvHTTP::NvHTTP(NvAddress address, uint16_t httpsPort, QSslCertificate serverCert, bool exactEndpoint) :
    m_ServerCert(serverCert),
    m_ExactEndpoint(exactEndpoint || gameStreamRelayBase(address) != 0)
{
    m_BaseUrlHttp.setScheme("http");
    m_BaseUrlHttps.setScheme("https");

    setAddress(address);
    setHttpsPort(httpsPort);

    // Never use a proxy server
    QNetworkProxy noProxy(QNetworkProxy::NoProxy);
    m_Nam.setProxy(noProxy);

    connect(&m_Nam, &QNetworkAccessManager::sslErrors, this, &NvHTTP::handleSslErrors);
    if (m_ExactEndpoint) {
        // Check the peer before transmitting the request, even if system trust accepts its certificate.
        connect(&m_Nam, &QNetworkAccessManager::encrypted, this, [this](QNetworkReply* reply) {
            if (!matchesServerCertificate(reply->sslConfiguration().peerCertificate())) {
                reply->setProperty("auroraCertificateMismatch", true);
                reply->abort();
            } else if (auroraPairedControlStopped()) {
                reply->abort();
            }
        });
    }
}

NvHTTP::NvHTTP(NvComputer* computer) :
    NvHTTP(computer->activeAddress, computer->activeHttpsPort, computer->serverCert,
           qEnvironmentVariableIsSet("AURORA_GAMESTREAM_PAIRED_HOST_UUID"))
{

}

void NvHTTP::setServerCert(QSslCertificate serverCert)
{
    m_ServerCert = serverCert;
}

bool NvHTTP::hasAuthenticatedHostFingerprint()
{
#ifdef AURORA_STREAM_HOST_IDENTITY
    const auto fingerprint = qgetenv("AURORA_GAMESTREAM_HOST_CERTIFICATE_SHA256");
    return aurora_certificate_pin(fingerprint.constData(), fingerprint.size(), true, nullptr);
#else
    return false;
#endif
}

bool NvHTTP::matchesServerCertificate(const QSslCertificate& certificate) const
{
    if (certificate.isNull())
        return false;
    if (!m_ServerCert.isNull())
        return certificate == m_ServerCert;
    return m_ExactEndpoint && hasAuthenticatedHostFingerprint() &&
        certificate.digest(QCryptographicHash::Sha256).toHex() ==
            qgetenv("AURORA_GAMESTREAM_HOST_CERTIFICATE_SHA256");
}

void NvHTTP::setAddress(NvAddress address)
{
    Q_ASSERT(!address.isNull());

    m_Address = address;

    m_BaseUrlHttp.setHost(address.address());
    m_BaseUrlHttps.setHost(address.address());

    m_BaseUrlHttp.setPort(address.port());
}

NvAddress NvHTTP::gameStreamRelayAddress()
{
#ifdef AURORA_STREAM_RUNTIME
    const int base = auroraGameStreamRelayBase();
    if (base > 0) {
        return NvAddress(QStringLiteral("127.0.0.1"), static_cast<uint16_t>(base));
    }
#endif
    return NvAddress();
}

uint16_t NvHTTP::gameStreamRelayBase(const NvAddress& address)
{
    const auto relayAddress = gameStreamRelayAddress();
    return !relayAddress.isNull() && address == relayAddress ? relayAddress.port() : 0;
}

void NvHTTP::setHttpsPort(uint16_t port)
{
    const auto relayBase = gameStreamRelayBase(m_Address);
    m_BaseUrlHttps.setPort(relayBase != 0 ? relayBase - 5 : port);
}

NvAddress NvHTTP::address()
{
    return m_Address;
}

QSslCertificate NvHTTP::serverCert()
{
    return m_ServerCert;
}

uint16_t NvHTTP::httpPort()
{
    return m_BaseUrlHttp.port();
}

uint16_t NvHTTP::httpsPort()
{
    return m_BaseUrlHttps.port();
}

QVector<int>
NvHTTP::parseQuad(QString quad)
{
    QVector<int> ret;

    // Return an empty vector for old GFE versions
    // that were missing GfeVersion.
    if (quad.isEmpty()) {
        return ret;
    }

    QStringList parts = quad.split(".");
    ret.reserve(parts.length());
    for (int i = 0; i < parts.length(); i++)
    {
        ret.append(parts.at(i).toInt());
    }

    return ret;
}

int
NvHTTP::getCurrentGame(QString serverInfo)
{
    // GFE 2.8 started keeping currentgame set to the last game played. As a result, it no longer
    // has the semantics that its name would indicate. To contain the effects of this change as much
    // as possible, we'll force the current game to zero if the server isn't in a streaming session.
    QString serverState = getXmlString(serverInfo, "state");
    if (serverState != nullptr && serverState.endsWith("_SERVER_BUSY"))
    {
        return getXmlString(serverInfo, "currentgame").toInt();
    }
    else
    {
        return 0;
    }
}

QString
NvHTTP::getServerInfo(NvLogLevel logLevel, bool fastFail)
{
    return getServerInfo(logLevel, fastFail, nullptr);
}

#ifdef AURORA_STREAM_RUNTIME
QString NvHTTP::getAuroraPairedServerInfo(const QSslConfiguration& clientIdentity)
{
    if (!m_ExactEndpoint || (m_ServerCert.isNull() && !hasAuthenticatedHostFingerprint()) || !httpsPort())
        throw GfeHttpResponseException(400, "Invalid Aurora paired endpoint");
    return getServerInfo(NVLL_NONE, true, &clientIdentity);
}

void NvHTTP::setAuroraPairedControlDeadline(QDeadlineTimer deadline, std::function<bool()> cancelled)
{
    m_AuroraControlDeadline = deadline;
    m_AuroraControlCancelled = std::move(cancelled);
}
#endif

bool NvHTTP::auroraPairedControlStopped() const
{
#ifdef AURORA_STREAM_RUNTIME
    return m_AuroraControlDeadline.hasExpired() || (m_AuroraControlCancelled && m_AuroraControlCancelled());
#else
    return false;
#endif
}

QString NvHTTP::getServerInfo(NvLogLevel logLevel, bool fastFail, const QSslConfiguration* clientIdentity)
{
#ifdef AURORA_STREAM_RUNTIME
    m_PinnedServerInfo = false;
#endif
    QString serverInfo;

    // Check if we have a pinned cert and HTTPS port for this host yet
    if ((!m_ServerCert.isNull() || (m_ExactEndpoint && hasAuthenticatedHostFingerprint())) && httpsPort() != 0)
    {
        try
        {
            // Always try HTTPS first, since it properly reports
            // pairing status (and a few other attributes).
            serverInfo = openConnectionToString(m_BaseUrlHttps,
                                                "serverinfo",
                                                nullptr,
                                                fastFail ? FAST_FAIL_TIMEOUT_MS : REQUEST_TIMEOUT_MS,
                                                logLevel,
                                                clientIdentity);
            // Throws if the request failed
            verifyResponseStatus(serverInfo, !clientIdentity);
#ifdef AURORA_STREAM_RUNTIME
            m_PinnedServerInfo = true;
#endif
        }
        catch (const GfeHttpResponseException& e)
        {
            if (e.getStatusCode() == 401 && !m_ExactEndpoint)
            {
                // Certificate validation error, fallback to HTTP
                serverInfo = openConnectionToString(m_BaseUrlHttp,
                                                    "serverinfo",
                                                    nullptr,
                                                    fastFail ? FAST_FAIL_TIMEOUT_MS : REQUEST_TIMEOUT_MS,
                                                    logLevel);
                verifyResponseStatus(serverInfo);
            }
            else
            {
                // Rethrow real errors
                throw e;
            }
        }
    }
    else
    {
        // Only use HTTP prior to pairing or fetching HTTPS port
        serverInfo = openConnectionToString(m_BaseUrlHttp,
                                            "serverinfo",
                                            nullptr,
                                            fastFail ? FAST_FAIL_TIMEOUT_MS : REQUEST_TIMEOUT_MS,
                                            logLevel);
        verifyResponseStatus(serverInfo);

        // Populate the HTTPS port
        uint16_t httpsPort = getXmlString(serverInfo, "HttpsPort").toUShort();
        if (httpsPort == 0) {
            httpsPort = DEFAULT_HTTPS_PORT;
        }
        setHttpsPort(httpsPort);

        // If we just needed to determine the HTTPS port, we'll try again over
        // HTTPS now that we have the port number
        if (!m_ServerCert.isNull()) {
            return getServerInfo(logLevel, fastFail);
        }
    }

    if (gameStreamRelayBase(m_Address) != 0 &&
        getXmlString(serverInfo, "uniqueid") != qEnvironmentVariable("AURORA_GAMESTREAM_HOST_UUID")) {
        throw GfeHttpResponseException(409, QStringLiteral("GameStream relay reached an unexpected host UUID"));
    }
    return serverInfo;
}

bool
NvHTTP::startApp(QString verb,
                 bool isGfe,
                 int appId,
                 PSTREAM_CONFIGURATION streamConfig,
                 bool sops,
                 bool localAudio,
                 int gamepadMask,
                 bool persistGameControllersOnDisconnect,
                 QString& rtspSessionUrl,
                 bool requestClientCursor,
                 bool requestDisplaySwitch)
{
#ifdef AURORA_STREAM_RUNTIME
    if (streamConfig->requireEncryption && (!m_ExactEndpoint || m_ServerCert.isNull() || !httpsPort())) {
        throw GfeHttpResponseException(401, "Encrypted streaming requires a verified host certificate");
    }
#endif
    const bool pairedEndpoint = streamConfig->requireEncryption && m_ExactEndpoint && !m_ServerCert.isNull() && httpsPort();
    const bool offerClientCursor = requestClientCursor && pairedEndpoint;
    const bool offerDisplaySwitch = requestDisplaySwitch && pairedEndpoint;
    QString auroraQuery;
#ifdef AURORA_STREAM_RUNTIME
    const bool offerSessionControls = pairedEndpoint && (verb == "launch" || verb == "resume");
    if (offerSessionControls) {
        const auto sessionId = qEnvironmentVariable("AURORA_STREAM_SAFETY_SESSION");
        if (isAuroraSafetySessionId(sessionId)) {
            auroraQuery += QStringLiteral("&auroraSafetySession=") + sessionId;
        }
    }
#endif
    int riKeyId;

    memcpy(&riKeyId, streamConfig->remoteInputAesIv, sizeof(riKeyId));
    riKeyId = qFromBigEndian(riKeyId);
#ifdef AURORA_STREAM_RUNTIME
    char fields[AURORA_LAUNCH_FIELDS_SIZE];
    const aurora_launch_options_t options{
        streamConfig->width, streamConfig->height, streamConfig->fps, isGfe,
        (streamConfig->supportedVideoFormats & VIDEO_FORMAT_MASK_10BIT) != 0, -1,
        sops, localAudio, uint32_t(SURROUNDAUDIOINFO_FROM_AUDIO_CONFIGURATION(streamConfig->audioConfiguration)),
        gamepadMask, persistGameControllersOnDisconnect, offerClientCursor, offerDisplaySwitch, offerSessionControls};
    if (!aurora_launch_fields(fields, sizeof(fields), &options))
        return false;
#endif

    QString response =
            openConnectionToString(m_BaseUrlHttps,
                                   verb,
                                   "appid="+QString::number(appId)+
#ifdef AURORA_STREAM_RUNTIME
                                   QString::fromLatin1(fields)+
#else
                                   "&mode="+QString::number(streamConfig->width)+"x"+
                                   QString::number(streamConfig->height)+"x"+
                                   // Using an FPS value over 60 causes SOPS to default to 720p60,
                                   // so force it to 0 to ensure the correct resolution is set. We
                                   // used to use 60 here but that locked the frame rate to 60 FPS
                                   // on GFE 3.20.3. We don't need this hack for Sunshine.
                                   QString::number((streamConfig->fps > 60 && isGfe) ? 0 : streamConfig->fps)+
                                   "&additionalStates=1&sops="+QString::number(sops ? 1 : 0)+
#endif
                                   "&rikey="+QByteArray(streamConfig->remoteInputAesKey, sizeof(streamConfig->remoteInputAesKey)).toHex()+
                                   "&rikeyid="+QString::number(riKeyId)+
#ifndef AURORA_STREAM_RUNTIME
                                   ((streamConfig->supportedVideoFormats & VIDEO_FORMAT_MASK_10BIT) ?
                                       "&hdrMode=1&clientHdrCapVersion=0&clientHdrCapSupportedFlagsInUint32=0&clientHdrCapMetaDataId=NV_STATIC_METADATA_TYPE_1&clientHdrCapDisplayData=0x0x0x0x0x0x0x0x0x0x0" :
                                        "")+
                                   "&localAudioPlayMode="+QString::number(localAudio ? 1 : 0)+
                                   "&surroundAudioInfo="+QString::number(SURROUNDAUDIOINFO_FROM_AUDIO_CONFIGURATION(streamConfig->audioConfiguration))+
                                   "&remoteControllersBitmap="+QString::number(gamepadMask)+
                                   "&gcmap="+QString::number(gamepadMask)+
                                   "&gcpersist="+QString::number(persistGameControllersOnDisconnect ? 1 : 0)+
                                   (offerClientCursor ? QStringLiteral("&auroraClientCursor=1") : QString())+
                                   (offerDisplaySwitch ? QStringLiteral("&auroraDisplaySwitch=1") : QString())+
#endif
                                   auroraQuery + LiGetLaunchUrlQueryParameters(),
                                   LAUNCH_TIMEOUT_MS);

    qInfo() << verb << "response received";

    // Throws if the request failed
    verifyResponseStatus(response);

#ifdef AURORA_STREAM_RUNTIME
    QXmlStreamReader reader(response);
    aurora_launch_reply_t reply{};
    while (!reader.atEnd() && !reader.isStartElement()) {
        if (reader.readNext() == QXmlStreamReader::DTD) reader.raiseError();
    }
    if (!reader.isStartElement() || reader.qualifiedName() != QStringLiteral("root") ||
        !reader.namespaceUri().isEmpty()) {
        throw GfeHttpResponseException(-1, "Malformed launch response");
    }
    const auto status = reader.attributes().value("status_code").toString().toUtf8();
    while (reader.readNextStartElement()) {
        if (!reader.namespaceUri().isEmpty()) {
            reader.raiseError();
            break;
        }
        const auto name = reader.qualifiedName().toString().toUtf8();
        const auto value = reader.readElementText().toUtf8();
        aurora_launch_child(&reply, name.constData(), value.constData());
    }
    while (!reader.atEnd()) reader.readNext();
    const char *url = aurora_launch_url(&reply, status.constData(), verb == "resume");
    if (reader.hasError() || !url || (verb != "launch" && verb != "resume"))
        throw GfeHttpResponseException(-1, "Invalid encrypted launch response");
    rtspSessionUrl = QString::fromLatin1(url);
    return offerClientCursor && reply.client_cursor;
#else
    rtspSessionUrl = getXmlString(response, "sessionUrl0");
    return offerClientCursor && getXmlString(response, "AuroraClientCursor") == QLatin1String("1");
#endif
}

void
NvHTTP::quitApp()
{
    QString response =
            openConnectionToString(m_BaseUrlHttps,
                                   "cancel",
                                   nullptr,
                                   QUIT_TIMEOUT_MS);

    qInfo() << "Quit response:" << response;

    // Throws if the request failed
    verifyResponseStatus(response);

    // Newer GFE versions will just return success even if quitting fails
    // if we're not the original requester.
    if (getCurrentGame(getServerInfo(NvHTTP::NVLL_ERROR)) != 0) {
        // Generate a synthetic GfeResponseException letting the caller know
        // that they can't kill someone else's stream.
        throw GfeHttpResponseException(599, "");
    }
}

QVector<NvDisplayMode>
NvHTTP::getDisplayModeList(QString serverInfo)
{
    QXmlStreamReader xmlReader(serverInfo);
    QVector<NvDisplayMode> modes;

    while (!xmlReader.atEnd()) {
        while (xmlReader.readNextStartElement()) {
            auto name = xmlReader.name();
            if (name == QString("DisplayMode")) {
                modes.append(NvDisplayMode());
            }
            else if (name == QString("Width")) {
                modes.last().width = xmlReader.readElementText().toInt();
            }
            else if (name == QString("Height")) {
                modes.last().height = xmlReader.readElementText().toInt();
            }
            else if (name == QString("RefreshRate")) {
                modes.last().refreshRate = xmlReader.readElementText().toInt();
            }
        }
    }

    return modes;
}

QVector<NvApp>
NvHTTP::getAppList()
{
    QString appxml = openConnectionToString(m_BaseUrlHttps,
                                            "applist",
                                            nullptr,
                                            REQUEST_TIMEOUT_MS,
                                            NvLogLevel::NVLL_ERROR);
    verifyResponseStatus(appxml);

    QXmlStreamReader xmlReader(appxml);
    QVector<NvApp> apps;
    while (!xmlReader.atEnd()) {
        while (xmlReader.readNextStartElement()) {
            auto name = xmlReader.name();
            if (name == QString("App")) {
                // We must have a valid app before advancing to the next one
                if (!apps.isEmpty() && !apps.last().isInitialized()) {
                    qWarning() << "Invalid applist XML";
                    Q_ASSERT(false);
                    return QVector<NvApp>();
                }
                apps.append(NvApp());
            }
            else if (name == QString("AppTitle")) {
                apps.last().name = xmlReader.readElementText();
            }
            else if (name == QString("ID")) {
                apps.last().id = xmlReader.readElementText().toInt();
            }
            else if (name == QString("IsHdrSupported")) {
                apps.last().hdrSupported = xmlReader.readElementText() == "1";
            }
            else if (name == QString("IsAppCollectorGame")) {
                apps.last().isAppCollectorGame = xmlReader.readElementText() == "1";
            }
        }
    }

    return apps;
}

void
NvHTTP::verifyResponseStatus(QString xml, bool logFailure)
{
    QXmlStreamReader xmlReader(xml);

    while (xmlReader.readNextStartElement())
    {
        if (xmlReader.name() == QString("root"))
        {
            // Status code can be 0xFFFFFFFF in some rare cases on GFE 3.20.3, and
            // QString::toInt() will fail in that case, so use QString::toUInt()
            // and cast the result to an int instead.
            int statusCode = (int)xmlReader.attributes().value("status_code").toUInt();
            if (statusCode == 200)
            {
                // Successful
                return;
            }
            else
            {
                QString statusMessage = xmlReader.attributes().value("status_message").toString();
                if (logFailure && statusCode != 401) {
                    // 401 is expected for unpaired PCs when we fetch serverinfo over HTTPS
                    qWarning() << "Request failed:" << statusCode << statusMessage;
                }
                if (statusCode == -1 && statusMessage == "Invalid") {
                    // Special case handling an audio capture error which GFE doesn't
                    // provide any useful status message for.
                    statusCode = 418;
                    statusMessage = tr("Missing audio capture device. Reinstalling GeForce Experience should resolve this error.");
                }
                throw GfeHttpResponseException(statusCode, statusMessage);
            }
        }
    }

    throw GfeHttpResponseException(-1, "Malformed XML (missing root element)");
}

QImage
NvHTTP::getBoxArt(int appId)
{
    QNetworkReply* reply = openConnection(m_BaseUrlHttps,
                                          "appasset",
                                          "appid="+QString::number(appId)+
                                          "&AssetType=2&AssetIdx=0",
                                          REQUEST_TIMEOUT_MS,
                                          NvLogLevel::NVLL_VERBOSE);
    QImage image = QImageReader(reply).read();
    delete reply;

    return image;
}

QByteArray NvHTTP::getAuroraWallpaper(const QString& revision)
{
#ifdef AURORA_STREAM_RUNTIME
    constexpr qint64 maxBytes = AURORA_WALLPAPER_MAX_BYTES;
    char query[AURORA_WALLPAPER_QUERY_SIZE];
    if (revision.contains(QChar::Null) || !aurora_wallpaper_query(revision.toLatin1().constData(), query, sizeof(query)))
        throw GfeHttpResponseException(400, "Invalid wallpaper revision");
    QScopedPointer<QNetworkReply> reply(openConnection(m_BaseUrlHttps, "aurora-wallpaper",
        QString::fromLatin1(query), AURORA_WALLPAPER_TIMEOUT_MS, NvLogLevel::NVLL_ERROR, maxBytes));
#else
    constexpr qint64 maxBytes = 512 * 1024;
    QScopedPointer<QNetworkReply> reply(openConnection(m_BaseUrlHttps, "aurora-wallpaper",
        "revision=" + revision, 3500, NvLogLevel::NVLL_ERROR, maxBytes));
#endif
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (status == 204) {
        return {};
    }
    if (status != 200 || reply->header(QNetworkRequest::ContentTypeHeader).toString() != "image/jpeg" ||
        reply->bytesAvailable() <= 0 || reply->bytesAvailable() > maxBytes) {
        throw GfeHttpResponseException(400, "Invalid wallpaper preview");
    }
    return reply->readAll();
}

QNetworkReply* NvHTTP::openAuroraPairedPost(const QString& command, const QString& query,
                                           const QSslConfiguration& clientIdentity, qint64 maxBytes,
                                           bool* pairedNotFound)
{
    if (!m_ExactEndpoint || m_ServerCert.isNull() || m_BaseUrlHttps.scheme() != "https") {
        throw GfeHttpResponseException(400, "Invalid Aurora paired endpoint");
    }

    return openConnection(m_BaseUrlHttps, command, query, REQUEST_TIMEOUT_MS, NVLL_NONE,
                          maxBytes, &clientIdentity, pairedNotFound);
}

void NvHTTP::sendAuroraPower(const QString& action, const QSslConfiguration& clientIdentity)
{
    if (action != "restart" && action != "shutdown") {
        throw GfeHttpResponseException(400, "Invalid Aurora power request");
    }

    QScopedPointer<QNetworkReply> reply(openAuroraPairedPost("aurora-power", "action=" + action,
        clientIdentity, AURORA_PAIRED_RESPONSE_LIMIT));
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (status < 200 || status >= 300 || reply->bytesAvailable() > AURORA_PAIRED_RESPONSE_LIMIT ||
            reply->readAll().trimmed() != "accepted") {
        throw GfeHttpResponseException(400, "Invalid Aurora power response");
    }
}

QByteArray NvHTTP::sendAuroraPrivacy(const QString& action, const QSslConfiguration& clientIdentity)
{
    if (action != "status" && action != "on" && action != "off" && action != "display-off") {
        throw GfeHttpResponseException(400, "Invalid Aurora privacy request");
    }

    bool notFound = false;
    QScopedPointer<QNetworkReply> reply(openAuroraPairedPost("aurora-session-privacy", "action=" + action,
        clientIdentity, AURORA_PAIRED_RESPONSE_LIMIT, &notFound));
    if (notFound) {
        if (action != "status")
            throw GfeHttpResponseException(404, "Privacy change unavailable");
        return QByteArrayLiteral("unsupported");
    }
    const auto response = reply->read(AURORA_PAIRED_RESPONSE_LIMIT + 1);
    if (reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() != 200 ||
            (response != QByteArrayLiteral("on") && response != QByteArrayLiteral("off") &&
             response != QByteArrayLiteral("display-off") && response != QByteArrayLiteral("unavailable"))) {
        throw GfeHttpResponseException(400, "Invalid Aurora privacy response");
    }
    return response;
}

#ifdef AURORA_STREAM_RUNTIME
QByteArray NvHTTP::sendAuroraDisplayControl(const QString& action, const QString& id,
                                          const QSslConfiguration& clientIdentity, int width, int height, int fps)
{
    constexpr qint64 maxResponse = Aurora::StreamSession::DisplaySnapshotMaxBytes;
    bool notFound = false;
    aurora_display_query_t request{};
    if ((!id.isEmpty() && (!id.toUInt() || QString::number(id.toUInt()) != id)) ||
        !aurora_display_query_build(action.toLatin1().constData(), id.toUInt(), width, height, fps, &request))
        throw GfeHttpResponseException(400, "Invalid display command");
    QScopedPointer<QNetworkReply> reply(openAuroraPairedPost(QString::fromLatin1(request.path),
        QString::fromLatin1(request.query), clientIdentity, maxResponse, &notFound));
    // A pinned 404 from an older host confirms that it did not handle the request.
    if (*request.legacy_query && notFound) {
        qInfo() << "session-displays-v2 create unsupported http 404";
        notFound = false;
        reply.reset(openAuroraPairedPost(QStringLiteral("aurora-session-displays"),
            QString::fromLatin1(request.legacy_query), clientIdentity, maxResponse, &notFound));
    }
    if (notFound)
        return QByteArrayLiteral("unsupported");
    const auto body = reply->read(maxResponse + 1);
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if ((status != 200 && status != 202 && status != 409 && status != 503) ||
            body.isEmpty() || body.size() > maxResponse || body.contains('\0')) {
        throw GfeHttpResponseException(400, "Invalid Aurora display control response");
    }
    return body;
}

QByteArray NvHTTP::sendAuroraPrivacyAppearance(const QString& action, const QByteArray& png,
                                              const QSslConfiguration& clientIdentity, bool binaryImage)
{
    const bool read = action == "read";
    const bool save = action == "save";
    if ((!read && !save && action != "reset") || !m_ExactEndpoint ||
            m_ServerCert.isNull() || m_BaseUrlHttps.scheme() != "https" ||
            (save ? (png.isEmpty() || png.size() > AuroraPrivacyArtwork::MaxEncodedBytes) : !png.isEmpty())) {
        throw GfeHttpResponseException(400, "Invalid Aurora privacy appearance request");
    }

    bool notFound = false;
    const qint64 limit = read ? AuroraPrivacyArtwork::MaxEncodedBytes : AURORA_PAIRED_RESPONSE_LIMIT;
    QScopedPointer<QNetworkReply> reply(openConnection(m_BaseUrlHttps, "aurora-privacy-appearance",
        read ? QString() : "action=" + action, 10000, NVLL_NONE, limit, &clientIdentity, &notFound, png, read));
    if (notFound) {
        return QByteArrayLiteral("unsupported");
    }
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (status == 204 && reply->bytesAvailable() == 0) {
        if (read) return QByteArrayLiteral("default");
        return reply->rawHeader("X-Aurora-Privacy-Apply") == "live-update"
            ? QByteArrayLiteral("saved-live") : QByteArrayLiteral("saved");
    }
    if (read && status == 200 && reply->header(QNetworkRequest::ContentTypeHeader).toString() == "image/png") {
        const auto image = reply->read(limit + 1);
        if (image.size() <= limit && image.startsWith(QByteArray::fromHex("89504e470d0a1a0a"))) {
            if (binaryImage)
                return QByteArrayLiteral("png\n") + image;
            return QByteArrayLiteral("image=") + image.toBase64();
        }
    }
    throw GfeHttpResponseException(400, "Invalid Aurora privacy appearance response");
}

bool NvHTTP::isValidAuroraSafetyRequest(const QString& sessionId, const QString& action)
{
    const auto name = action.toLatin1();
    return isAuroraSafetySessionId(sessionId) && aurora_safety_action_valid(name.constData(), name.size());
}

QByteArray NvHTTP::sendAuroraSessionSafety(const QString& sessionId, const QString& action,
                                          const QSslConfiguration& clientIdentity)
{
    if (!isValidAuroraSafetyRequest(sessionId, action)) {
        throw GfeHttpResponseException(400, "Invalid Aurora session safety request");
    }

    bool notFound = false;
    QScopedPointer<QNetworkReply> reply(openAuroraPairedPost(QStringLiteral("aurora-session-safety"),
        QStringLiteral("session=") + sessionId + QStringLiteral("&action=") + action,
        clientIdentity, AURORA_PAIRED_RESPONSE_LIMIT, &notFound));
    if (notFound) {
        return QByteArrayLiteral("unsupported");
    }

    const auto response = reply->read(AURORA_PAIRED_RESPONSE_LIMIT + 1);
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const bool gainRequest = action.startsWith(QLatin1String("gain-"));
    if (status == 202 && response == "pending") {
        return response;
    }
    if (status == 200) {
        if (response == "unavailable" || response == "rejected" || response == "failed" ||
                response == "pending" || response == "unsupported") {
            return response;
        }
        const std::string_view record(response.constData(), static_cast<std::size_t>(response.size()));
        if (gainRequest) {
            if (Aurora::StreamSession::parseCaptureGain(record)) return response;
            throw GfeHttpResponseException(400, "Invalid Aurora capture gain response");
        }
        if (Aurora::StreamSession::parseSafetyState(record)) {
            return response;
        }
    }
    throw GfeHttpResponseException(400, "Invalid Aurora session safety response");
}

QByteArray NvHTTP::sendAuroraBitrate(const AuroraBitrate::Request& request,
                                    const QSslConfiguration& clientIdentity)
{
    bool notFound = false;
    QScopedPointer<QNetworkReply> reply(openAuroraPairedPost("aurora-video-bitrate-v2",
        QString::fromLatin1(AuroraBitrate::query(request)), clientIdentity, AuroraBitrate::MaxReplyBytes, &notFound));
    if (notFound) {
        return QByteArrayLiteral("unsupported");
    }
    if (reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() != 200) {
        throw GfeHttpResponseException(400, "Invalid Aurora bitrate response status");
    }
    const auto line = AuroraBitrate::validatedLine(request, reply->read(AuroraBitrate::MaxReplyBytes + 1));
    if (line.isEmpty()) {
        throw GfeHttpResponseException(400, "Invalid Aurora bitrate response");
    }
    return line;
}
#endif

QByteArray
NvHTTP::getXmlStringFromHex(QString xml,
                            QString tagName)
{
    QString str = getXmlString(xml, tagName);
    if (str == nullptr)
    {
        return nullptr;
    }

    return QByteArray::fromHex(str.toLatin1());
}

QString
NvHTTP::getXmlString(QString xml,
                     QString tagName)
{
    QXmlStreamReader xmlReader(xml);

    while (!xmlReader.atEnd())
    {
        if (xmlReader.readNext() != QXmlStreamReader::StartElement)
        {
            continue;
        }

        if (xmlReader.name() == tagName)
        {
            return xmlReader.readElementText();
        }
    }

    return nullptr;
}

void NvHTTP::handleSslErrors(QNetworkReply* reply, const QList<QSslError>& errors)
{
    bool ignoreErrors = true;

    if ((m_ExactEndpoint || reply->operation() == QNetworkAccessManager::PostOperation) &&
            !matchesServerCertificate(reply->sslConfiguration().peerCertificate())) {
        return;
    }

    for (const QSslError& error : errors) {
        if (!matchesServerCertificate(error.certificate())) {
            ignoreErrors = false;
            break;
        }
    }

    if (ignoreErrors) {
        reply->ignoreSslErrors(errors);
    }
}

QString
NvHTTP::openConnectionToString(QUrl baseUrl,
                               QString command,
                               QString arguments,
                               int timeoutMs,
                               NvLogLevel logLevel)
{
    return openConnectionToString(baseUrl, command, arguments, timeoutMs, logLevel, nullptr);
}

QString NvHTTP::openConnectionToString(QUrl baseUrl, QString command, QString arguments, int timeoutMs,
                                      NvLogLevel logLevel, const QSslConfiguration* clientIdentity)
{
    QNetworkReply* reply = openConnection(baseUrl, command, arguments, timeoutMs, logLevel,
                                         0, nullptr, nullptr, {}, false, clientIdentity);
    QString ret;

    QTextStream stream(reply);

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    stream.setEncoding(QStringConverter::Utf8);
#else
    stream.setCodec("UTF-8");
#endif

    ret = stream.readAll();
    delete reply;

    return ret;
}

QNetworkReply*
NvHTTP::openConnection(QUrl baseUrl,
                       QString command,
                       QString arguments,
                       int timeoutMs,
                       NvLogLevel logLevel,
                       qint64 maxBytes,
                       const QSslConfiguration* pinnedPostIdentity,
                       bool* pairedNotFound,
                       const QByteArray& postData,
                       bool pairedGet,
                       const QSslConfiguration* serverInfoIdentity)
{
    // Port must be set
    Q_ASSERT(baseUrl.port(0) != 0);
#ifdef AURORA_STREAM_RUNTIME
    m_LastHttpStatus = 0;
#endif
#ifdef AURORA_STREAM_HOST_IDENTITY
    if (qEnvironmentVariableIsSet("AURORA_GAMESTREAM_HOST_CERTIFICATE_SHA256")) {
        const auto expected = qgetenv("AURORA_GAMESTREAM_HOST_CERTIFICATE_SHA256");
        const bool discovering = m_ServerCert.isNull() && command == "serverinfo" && !pinnedPostIdentity;
        if (!m_ExactEndpoint || baseUrl.scheme() != "https" || !hasAuthenticatedHostFingerprint() ||
            (!discovering && m_ServerCert.digest(QCryptographicHash::Sha256).toHex() != expected)) {
            throw GfeHttpResponseException(401, "Host certificate does not match the authenticated Aurora device");
        }
    }
#endif

    // Build a URL for the request
    QUrl url(baseUrl);
    url.setPath("/" + command);

    // Use a common UID for Moonlight clients to allow them to quit
    // games for each other (otherwise GFE gets screwed up and it requires
    // manual intervention to solve).
    if (pinnedPostIdentity) {
        url.setQuery(arguments);
    } else {
        url.setQuery("uniqueid=0123456789ABCDEF&uuid=" +
                     QUuid::createUuid().toRfc4122().toHex() +
                     ((arguments != nullptr) ? ("&" + arguments) : ""));
    }

    QNetworkRequest request(url);
    if (maxBytes > 0) {
        request.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);
        request.setRawHeader("Accept-Encoding", "identity");
        request.setRawHeader("Connection", "close");
    }

    if (m_ExactEndpoint) {
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    }

    // Add our client certificate
    if (pinnedPostIdentity) {
        // Trust only the paired leaf, even when another leaf has a system-trusted chain.
        auto sslConfig = *pinnedPostIdentity;
        sslConfig.setCaCertificates({});
        sslConfig.setPeerVerifyMode(QSslSocket::VerifyPeer);
        sslConfig.setSslOption(QSsl::SslOptionDisableSessionTickets, true);
        sslConfig.setSslOption(QSsl::SslOptionDisableSessionSharing, true);
        request.setSslConfiguration(sslConfig);
        if (!pairedGet) {
            request.setHeader(QNetworkRequest::ContentTypeHeader,
                              postData.isEmpty() ? "application/x-www-form-urlencoded" : "image/png");
        }
        m_Nam.clearConnectionCache();
    } else {
        request.setSslConfiguration(serverInfoIdentity ? *serverInfoIdentity : IdentityManager::get()->getSslConfig());
    }

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    // Disable HTTP/2 (GFE 3.22 doesn't like it) and Qt 6 enables it by default
    request.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);
#endif

#if QT_VERSION >= QT_VERSION_CHECK(5, 14, 0) && QT_VERSION < QT_VERSION_CHECK(5, 15, 1) && !defined(QT_NO_BEARERMANAGEMENT)
    // HACK: Set network accessibility to work around QTBUG-80947 (introduced in Qt 5.14.0 and fixed in Qt 5.15.1)
    QT_WARNING_PUSH
    QT_WARNING_DISABLE_DEPRECATED
    m_Nam.setNetworkAccessible(QNetworkAccessManager::Accessible);
    QT_WARNING_POP
#endif

    if (auroraPairedControlStopped())
        throw QtNetworkReplyException(QNetworkReply::OperationCanceledError, "Aurora paired control cancelled");
#ifdef AURORA_STREAM_RUNTIME
    const auto remainingMs = m_AuroraControlDeadline.remainingTime();
    if (remainingMs == 0)
        throw QtNetworkReplyException(QNetworkReply::TimeoutError, "Aurora paired control deadline expired");
    if (remainingMs > 0 && (!timeoutMs || remainingMs < timeoutMs))
        timeoutMs = static_cast<int>((std::min)(remainingMs, qint64((std::numeric_limits<int>::max)())));
#endif
    QNetworkReply* reply = pinnedPostIdentity && !pairedGet ? m_Nam.post(request, postData) : m_Nam.get(request);
    if (pinnedPostIdentity) {
        reply->setReadBufferSize(maxBytes + 1);
        connect(reply, &QNetworkReply::encrypted, reply, [this, reply, handshakeSeen = false]() mutable {
            // Qt emits this before writing the HTTP request. Do not resend a paired POST
            // on a new connection if the response was interrupted.
            if (handshakeSeen || reply->sslConfiguration().peerCertificate() != m_ServerCert ||
                    auroraPairedControlStopped()) {
                reply->abort();
            }
            handshakeSeen = true;
        });
    }
    if (maxBytes > 0) {
        connect(reply, &QIODevice::readyRead, reply, [reply, maxBytes]() {
            if (reply->bytesAvailable() > maxBytes) {
                reply->setProperty("auroraResponseTooLarge", true);
                reply->abort();
            }
        });
    }

    // Run the request with a timeout if requested
    QEventLoop loop;
    if (pairedNotFound && pinnedPostIdentity && m_ExactEndpoint && url.scheme() == "https") {
        // Old paired hosts may return an HTML 404. Authenticate the headers and
        // stop reading the body so it cannot exceed the control response limit.
        connect(reply, &QNetworkReply::metaDataChanged, &loop, [this, reply, pairedNotFound]() {
            if (!*pairedNotFound && reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 404 &&
                    !reply->attribute(QNetworkRequest::RedirectionTargetAttribute).isValid() &&
                    reply->sslConfiguration().peerCertificate() == m_ServerCert) {
                *pairedNotFound = true;
                reply->abort();
            }
        });
    }
    connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    connect(QCoreApplication::instance(), &QCoreApplication::aboutToQuit, &loop, &QEventLoop::quit);
#ifdef AURORA_STREAM_RUNTIME
    QTimer controlCancelPoll;
    if (m_AuroraControlCancelled) {
        connect(&controlCancelPoll, &QTimer::timeout, &loop, [this, &loop]() {
            if (auroraPairedControlStopped()) loop.quit();
        });
        controlCancelPoll.start(25);
    }
#endif
#if defined(Q_OS_DARWIN) && defined(AURORA_STREAM_RUNTIME)
    // The native connection window can cancel while the worker awaits /launch or /resume.
    QTimer cancelTimer;
    if (command == QStringLiteral("launch") || command == QStringLiteral("resume")) {
        connect(&cancelTimer, &QTimer::timeout, &loop, [&loop]() {
            if (QThread::currentThread()->isInterruptionRequested()) loop.quit();
        });
        cancelTimer.start(50);
    }
#endif
    if (timeoutMs) {
        QTimer::singleShot(timeoutMs, &loop, &QEventLoop::quit);
    }
    if (logLevel >= NvLogLevel::NVLL_VERBOSE) {
        qInfo() << "Executing request:" << command;
    }
    loop.exec(QEventLoop::ExcludeUserInputEvents);
#ifdef AURORA_STREAM_RUNTIME
    m_LastHttpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
#endif

    // Abort the request if it timed out
    if (!reply->isFinished())
    {
        if (logLevel >= NvLogLevel::NVLL_ERROR) {
            qWarning() << "Aborting timed out request for" << command;
        }
        reply->abort();
    }

    // We must clear out cached authentication and connections or
    // GFE will puke next time
    m_Nam.clearAccessCache();

    if (auroraPairedControlStopped()) {
        delete reply;
        throw QtNetworkReplyException(QNetworkReply::OperationCanceledError, "Aurora paired control cancelled");
    }

    if (m_ExactEndpoint && reply->property("auroraCertificateMismatch").toBool()) {
        delete reply;
        throw GfeHttpResponseException(401, "Server certificate mismatch");
    }

    if (pairedNotFound && *pairedNotFound) {
        return reply;
    }
    if (reply->property("auroraResponseTooLarge").toBool()) {
        delete reply;
        throw GfeHttpResponseException(400, "Response exceeds size limit");
    }

    // Display control can return an authenticated topology together with a rejection.
    // Retain it through the exact-endpoint verification below.
    const int responseStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const auto replyError = reply->error();
    const bool displayRejection = pinnedPostIdentity && !pairedGet && m_ExactEndpoint && url.scheme() == "https" &&
        (command == "aurora-session-displays" || command == "aurora-session-displays-v2") &&
        ((responseStatus == 409 && replyError == QNetworkReply::ContentConflictError) ||
         (responseStatus == 503 && replyError == QNetworkReply::ServiceUnavailableError));

    // Handle error
    if (replyError != QNetworkReply::NoError && !displayRejection)
    {
        if (logLevel >= NvLogLevel::NVLL_ERROR) {
            qWarning() << command << "request failed with error:" << reply->error();
        }

        if (reply->error() == QNetworkReply::SslHandshakeFailedError) {
            // This will trigger falling back to HTTP for the serverinfo query
            // then pairing again to get the updated certificate.
            GfeHttpResponseException exception(401, "Server certificate mismatch");
            delete reply;
            throw exception;
        }
        else if (reply->error() == QNetworkReply::OperationCanceledError) {
            QtNetworkReplyException exception(QNetworkReply::TimeoutError, "Request timed out");
            delete reply;
            throw exception;
        }
        else {
            QtNetworkReplyException exception(reply->error(), reply->errorString());
            delete reply;
            throw exception;
        }
    }

    if (m_ExactEndpoint) {
        if (reply->attribute(QNetworkRequest::RedirectionTargetAttribute).isValid()) {
            delete reply;
            throw GfeHttpResponseException(400, "Unexpected redirect from the requested pairing endpoint");
        }
        if (url.scheme() == "https") {
            const auto certificate = reply->sslConfiguration().peerCertificate();
            if (!matchesServerCertificate(certificate)) {
                delete reply;
                throw GfeHttpResponseException(401, "Server certificate mismatch");
            }
            // The TLS peer has already matched the supplied fingerprint before the GET.
            m_ServerCert = certificate;
        }
    }

    return reply;
}
