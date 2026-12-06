#include "aurora-session-privacy.h"
#include "../AuroraStreamEntry.h"
#include "../backend/aurora-bitrate.h"
#include "../backend/aurora-paired-control.h"
#include "../backend/nvaddress.h"
#include "../qt-session/AuroraPrivacyArtwork.h"

#include <QBuffer>
#include <QDeadlineTimer>
#include <QFileInfo>
#include <QHostAddress>
#include <QImageReader>
#include <QRegularExpression>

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

static QByteArray runAuroraSessionCommand(const AuroraPrivacyTarget& target, const QString& command,
                                          const QStringList& options, int maxOutput, const std::atomic<bool>& live,
                                          int timeoutMs = AuroraSessionCommandTimeoutMs, const std::atomic<bool>* editorLive = nullptr,
                                          SessionCommandOutcome* outcome = nullptr, bool binaryImage = false)
{
    const auto cancelled = [&] { return !live || (editorLive && !*editorLive); };
    if (cancelled() || !target.isValid()) return {};

    const QDeadlineTimer deadline(timeoutMs, Qt::PreciseTimer);
    if (outcome) outcome->started = true;
    auto result = runAuroraPairedControl(QStringList{command, target.endpoint, target.uuid} + options,
                                         binaryImage, deadline, cancelled);
    if (deadline.hasExpired() || cancelled()) return {};
    if (outcome) outcome->exitCode = result.exitCode;
    auto output = std::move(result.output);
    if (result.exitCode != 0 || output.size() > maxOutput) return {};
    if (binaryImage && output.startsWith("png\n")) return output;
    if (output.contains('\0')) return {};

    if (output.endsWith("\r\n")) {
        output.chop(2);
    } else if (output.endsWith('\n')) {
        output.chop(1);
    }
    if (output.contains('\r') || output.contains('\n')) {
        return {};
    }
    return output;
}

QByteArray runAuroraDisplayCommand(const AuroraPrivacyTarget& target, const QString& operation, const QString& id,
                                   const std::atomic<bool>& live, const QStringList& parameters)
{
    QStringList options{operation};
    if (!id.isEmpty())
        options.append(id);
    options.append(parameters);
    return runAuroraSessionCommand(target, QStringLiteral("display-control"), options, 8194, live);
}

QByteArray runAuroraSessionSafetyCommand(const AuroraPrivacyTarget& target, const QString& sessionId,
                                        const QString& action, const std::atomic<bool>& live, int timeoutMs)
{
    if (sessionId.isEmpty() || sessionId != target.safetySessionId) return {};
    return runAuroraSessionCommand(target, QStringLiteral("session-safety"), {sessionId, action}, 64, live, timeoutMs);
}

AuroraPrivacyState runAuroraPrivacyCommand(const AuroraPrivacyTarget& target, AuroraPrivacyOperation operation,
                                          const std::atomic<bool>& live)
{
    if (!live || !target.isValid()) {
        return AuroraPrivacyState::Unavailable;
    }

    const char* verb = "status";
    switch (operation) {
    case AuroraPrivacyOperation::Status: break;
    case AuroraPrivacyOperation::Enable: verb = "on"; break;
    case AuroraPrivacyOperation::Disable: verb = "off"; break;
    case AuroraPrivacyOperation::DisplayOff: verb = "display-off"; break;
    }
    const auto output = runAuroraSessionCommand(target, QStringLiteral("privacy"),
        {QString::fromLatin1(verb)}, 16, live,
        operation == AuroraPrivacyOperation::Status ? PrivacyStatusTimeoutMs : AuroraSessionCommandTimeoutMs);
    if (output == "on") return AuroraPrivacyState::On;
    if (output == "off") return AuroraPrivacyState::Off;
    if (output == "display-off") return AuroraPrivacyState::DisplayOff;
    if (output == "unavailable") return AuroraPrivacyState::Unavailable;
    if (output == "unsupported") return AuroraPrivacyState::Unsupported;
    return AuroraPrivacyState::Error;
}

QByteArray runAuroraBitrateCommand(const AuroraPrivacyTarget& target, const AuroraBitrate::Request& request,
                                  const std::atomic<bool>& live)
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
        options, AuroraBitrate::MaxReplyBytes + 2, live);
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
        const auto png = reply.mid(4);
        if (png.size() > AuroraPrivacyArtwork::MaxEncodedBytes ||
            !png.startsWith(QByteArray::fromHex("89504e470d0a1a0a"))) return {};
        QBuffer buffer;
        buffer.setData(png);
        if (!buffer.open(QIODevice::ReadOnly)) return {};
        QImageReader reader(&buffer, "png");
        const auto size = reader.size();
        if (size.isEmpty() || qMax(size.width(), size.height()) > AuroraPrivacyArtwork::MaxImageEdge ||
            reader.read().isNull()) return {};
        return {State::Image, png};
    }
    // The paired control uses the same exit status for a rejected request and
    // a lost response after submission. Only its preflight exits are definitive.
    if (!read && outcome.started && outcome.exitCode != 2 && outcome.exitCode != 3 && outcome.exitCode != 5)
        return {State::Unconfirmed, {}};
    return {};
}
