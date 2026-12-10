#include "aurora-session-privacy.h"
#include "../AuroraStreamEntry.h"
#include "../AuroraStreamSessionProtocol.h"
#include "../backend/aurora-bitrate.h"
#include "../backend/aurora-paired-control.h"
#include "../backend/nvaddress.h"
#include "../qt-session/AuroraPrivacyArtwork.h"

#include <QAbstractEventDispatcher>
#include <QEventLoop>
#include <QBuffer>
#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QDebug>
#include <QFileInfo>
#include <QHostAddress>
#include <QImageReader>
#include <QProcess>
#include <QRegularExpression>

#include <algorithm>

AuroraPrivacyTarget makeAuroraPrivacyTarget(const NvAddress& address, int httpsPort,
                                           const QString& uuid, bool hasPinnedCertificate)
{
    const QHostAddress host(address.address());
    static const QRegularExpression uuidPattern(QStringLiteral(
        R"(\A[0-9A-Fa-f]{8}(?:-[0-9A-Fa-f]{4}){3}-[0-9A-Fa-f]{12}\z)"));
    if (!hasPinnedCertificate || !uuidPattern.match(uuid).hasMatch() || host.isNull() ||
        !host.scopeId().isEmpty() || !address.port() || httpsPort <= 0 || httpsPort > 65535 ||
        httpsPort != address.port() + DEFAULT_HTTPS_PORT - DEFAULT_HTTP_PORT) {
        return {};
    }

    constexpr auto relayHostKey = "AURORA_GAMESTREAM_HOST_UUID";
    const int relayPort = auroraGameStreamRelayBase();
    const auto relayHost = qEnvironmentVariable(relayHostKey);
    if (relayPort < 0 || (relayPort == 0 && qEnvironmentVariableIsSet(relayHostKey)) ||
        (relayPort > 0 && (address != NvAddress(QStringLiteral("127.0.0.1"), static_cast<uint16_t>(relayPort)) ||
                          uuid.compare(relayHost, Qt::CaseInsensitive) != 0))) {
        return {};
    }

    static const QRegularExpression safetyIdPattern(QStringLiteral(R"(\A[0-9a-f]{32}\z)"));
    const auto safetySessionId = qEnvironmentVariable("AURORA_STREAM_SAFETY_SESSION");
    return {NvAddress(host, address.port()).toString(), uuid,
            safetyIdPattern.match(safetySessionId).hasMatch() ? safetySessionId : QString()};
}

struct SessionCommandOutcome {
    bool started = false;
    int exitCode = -1;
};

static constexpr int PrivacyStatusTimeoutMs = 4000;

static AuroraPairedControlResult runLegacyPairedControl(const QStringList& arguments, bool binaryImage,
    const QDeadlineTimer& deadline, int maxOutput, const std::function<bool()>& cancelled)
{
    const QFileInfo executable(QCoreApplication::applicationFilePath());
    if (!executable.isAbsolute() || !executable.isExecutable() || executable.fileName() != QLatin1String("AuroraStream"))
        return {3, {}};

    QProcess child;
    child.setStandardInputFile(QProcess::nullDevice());
    child.setStandardErrorFile(QProcess::nullDevice());
    if (binaryImage) {
        auto environment = QProcessEnvironment::systemEnvironment();
        environment.insert(QStringLiteral("AURORA_PRIVACY_APPEARANCE_BINARY"), QStringLiteral("1"));
        child.setProcessEnvironment(environment);
    }
    child.start(executable.absoluteFilePath(), QStringList{QStringLiteral("--aurora-runtime")} + arguments);
    const auto waitMs = [&] { return static_cast<int>(std::clamp<qint64>(deadline.remainingTime(), 1, 80)); };
    while (child.state() == QProcess::Starting && !deadline.hasExpired() && !cancelled())
        child.waitForStarted(waitMs());
    const bool started = child.state() == QProcess::Running || child.error() != QProcess::FailedToStart;
    QByteArray output;
    while (child.state() == QProcess::Running && !deadline.hasExpired() && !cancelled() && output.size() <= maxOutput) {
        child.waitForReadyRead(waitMs());
        output += child.readAllStandardOutput();
    }
    if (child.state() != QProcess::NotRunning) {
        child.kill();
        child.waitForFinished(300);
        return {started ? -1 : 3, {}};
    }
    if (!started) return {3, {}};
    output += child.readAllStandardOutput();
    if (child.exitStatus() != QProcess::NormalExit || output.size() > maxOutput)
        return {-1, {}};
    return {child.exitCode(), output};
}

static QByteArray runAuroraSessionCommand(const AuroraPrivacyTarget& target, const QString& command,
                                          const QStringList& options, int maxOutput, const std::atomic<bool>& live,
                                          int timeoutMs = AuroraSessionCommandTimeoutMs, const std::atomic<bool>* requestLive = nullptr,
                                          SessionCommandOutcome* outcome = nullptr, bool binaryImage = false)
{
    const auto cancelled = [&] { return !live || (requestLive && !*requestLive); };
    const QDeadlineTimer deadline(timeoutMs, Qt::PreciseTimer);
    // All callers supply a fixed command. Options can contain credentials or file paths.
    const auto failure = [&](const char* reason) -> QByteArray {
        qWarning() << command << reason << "timeout-ms" << timeoutMs;
        return {};
    };
    if (cancelled()) return failure("cancelled");
    if (!target.isValid() || !QCoreApplication::instance() || QCoreApplication::closingDown())
        return failure("unavailable");
    if (outcome) outcome->started = true;
    const auto arguments = QStringList{command, target.endpoint, target.uuid} + options;
    // QThreadPool worker threads initialize their Qt event dispatcher lazily when QEventLoop is constructed.
    QEventLoop ensureEventDispatcher;
    // Choose the legacy entry before dispatch so a lost response cannot replay a write.
    const bool inProcess = QAbstractEventDispatcher::instance() != nullptr;
    auto result = inProcess
        ? runAuroraPairedControl(arguments, binaryImage, deadline, cancelled)
        : runLegacyPairedControl(arguments, binaryImage, deadline, maxOutput + 2, cancelled);
    if (outcome) outcome->exitCode = result.exitCode;
    if (cancelled()) return failure("cancelled");
    if (deadline.hasExpired()) return failure("timeout");
    auto output = std::move(result.output);
    if (result.exitCode != 0) return inProcess ? QByteArray{} : failure("request-failed");
    if (binaryImage && output.startsWith("png\n"))
        return output.size() <= maxOutput ? output : failure("invalid-response");
    if (output.contains('\0')) return failure("invalid-response");

    if (output.endsWith("\r\n")) {
        output.chop(2);
    } else if (output.endsWith('\n')) {
        output.chop(1);
    }
    if (output.size() > maxOutput || output.contains('\r') || output.contains('\n')) {
        return failure("invalid-response");
    }
    if (!inProcess && output == "unsupported") failure("unsupported");
    return output;
}

QByteArray runAuroraDisplayCommand(const AuroraPrivacyTarget& target, const QString& operation, const QString& id,
                                   const std::atomic<bool>& live, const QStringList& parameters,
                                   const std::atomic<bool>* requestLive)
{
    QStringList options{operation};
    if (!id.isEmpty())
        options.append(id);
    options.append(parameters);
    return runAuroraSessionCommand(target, QStringLiteral("display-control"), options,
                                   Aurora::StreamSession::DisplaySnapshotMaxBytes, live,
                                   AuroraSessionCommandTimeoutMs, requestLive);
}

QByteArray runAuroraSessionSafetyCommand(const AuroraPrivacyTarget& target, const QString& sessionId,
                                        const QString& action, const std::atomic<bool>& live, int timeoutMs,
                                        const std::atomic<bool>* requestLive)
{
    if (sessionId.isEmpty() || sessionId != target.safetySessionId) return {};
    return runAuroraSessionCommand(target, QStringLiteral("session-safety"), {sessionId, action}, 64, live,
                                   timeoutMs, requestLive);
}

AuroraPrivacyState runAuroraPrivacyCommand(const AuroraPrivacyTarget& target, AuroraPrivacyOperation operation,
                                          const std::atomic<bool>& live, const std::atomic<bool>* requestLive)
{
    const char* verb = "status";
    switch (operation) {
    case AuroraPrivacyOperation::Status: break;
    case AuroraPrivacyOperation::Enable: verb = "on"; break;
    case AuroraPrivacyOperation::Disable: verb = "off"; break;
    case AuroraPrivacyOperation::DisplayOff: verb = "display-off"; break;
    }
    if (!live || !target.isValid()) {
        qWarning() << "session-privacy" << verb << (!live ? "cancelled" : "unavailable");
        return AuroraPrivacyState::Unavailable;
    }
    const auto output = runAuroraSessionCommand(target, QStringLiteral("privacy"),
        {QString::fromLatin1(verb)}, 16, live,
        operation == AuroraPrivacyOperation::Status ? PrivacyStatusTimeoutMs : AuroraSessionCommandTimeoutMs, requestLive);
    if (output == "on") return AuroraPrivacyState::On;
    if (output == "off") return AuroraPrivacyState::Off;
    if (output == "display-off") return AuroraPrivacyState::DisplayOff;
    if (output == "unavailable") return AuroraPrivacyState::Unavailable;
    if (output == "unsupported") return AuroraPrivacyState::Unsupported;
    if (!output.isEmpty()) qWarning() << "session-privacy unexpected-mode";
    return AuroraPrivacyState::Error;
}

QByteArray runAuroraBitrateCommand(const AuroraPrivacyTarget& target, const AuroraBitrate::Request& request,
                                  const std::atomic<bool>& live, const std::atomic<bool>* requestLive)
{
    QStringList options{QStringLiteral("status")};
    if (request.setting()) {
        if (!AuroraBitrate::validSession(request.session) ||
                !AuroraBitrate::canonicalKbps(request.kbps, AuroraBitrate::MinRequestedKbps)) {
            return {};
        }
        options = QStringList{QStringLiteral("set"), QString::fromLatin1(request.session),
                              QString::fromLatin1(request.kbps), QString::number(request.revision)};
    }
    // Keep bitrate replies bound to the requested session and revision.
    const auto output = runAuroraSessionCommand(target, QStringLiteral("bitrate"),
         options, AuroraBitrate::MaxReplyBytes + 2, live, AuroraSessionCommandTimeoutMs, requestLive);
    return AuroraBitrate::validatedLine(request, output);
}

AuroraPrivacyAppearanceReply runAuroraPrivacyAppearance(const AuroraPrivacyTarget& target,
    AuroraPrivacyAppearanceAction action, const QString& file,
    const std::atomic<bool>& sessionLive, const std::atomic<bool>& editorLive)
{
    using State = AuroraPrivacyAppearanceState;
    const bool read = action == AuroraPrivacyAppearanceAction::Read;
    QStringList args;
    switch (action) {
    case AuroraPrivacyAppearanceAction::Read:
        args << QStringLiteral("read");
        break;
    case AuroraPrivacyAppearanceAction::Reset:
        args << QStringLiteral("reset");
        break;
    case AuroraPrivacyAppearanceAction::Save:
        if (file.isEmpty() || !QFileInfo(file).isAbsolute()) return {};
        args << QStringLiteral("save") << file;
        break;
    }

    constexpr int maxImageReply = 4 + AuroraPrivacyArtwork::MaxEncodedBytes;
    SessionCommandOutcome outcome;
    // The appearance HTTP command allows 10 seconds for the request itself.
    const auto reply = runAuroraSessionCommand(target, QStringLiteral("privacy-appearance"), args,
        read ? maxImageReply : 18, sessionLive, 20000, &editorLive, &outcome, read);
    if (reply == "unsupported") return {State::Unsupported, {}};
    if (!read && reply == "saved") return {State::Saved, {}};
    if (!read && reply == "saved-live") return {State::SavedLive, {}};
    if (read && reply == "default") return {State::Default, {}};
    if (read && reply.startsWith("png\n")) {
        const auto invalidImage = []() -> AuroraPrivacyAppearanceReply {
            qWarning() << "privacy-appearance invalid-image";
            return {};
        };
        const auto png = reply.mid(4);
        if (png.size() > AuroraPrivacyArtwork::MaxEncodedBytes ||
            !png.startsWith(QByteArray::fromHex("89504e470d0a1a0a"))) return invalidImage();
        QBuffer buffer;
        buffer.setData(png);
        if (!buffer.open(QIODevice::ReadOnly)) return invalidImage();
        QImageReader reader(&buffer, "png");
        const auto size = reader.size();
        if (size.isEmpty() || qMax(size.width(), size.height()) > AuroraPrivacyArtwork::MaxImageEdge ||
            reader.read().isNull()) return invalidImage();
        return {State::Image, png};
    }
    // The paired control uses the same exit status for a rejected request and
    // a lost response after submission. Only its preflight exits are definitive.
    if (!reply.isEmpty()) qWarning() << "privacy-appearance unexpected-status";
    if (!read && outcome.started && outcome.exitCode != 2 && outcome.exitCode != 3 && outcome.exitCode != 5)
        return {State::Unconfirmed, {}};
    return {};
}
