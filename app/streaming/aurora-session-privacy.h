#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>

#include <atomic>
#include <functional>
#include <utility>

class NvAddress;
namespace AuroraBitrate { struct Request; }

inline constexpr int AuroraSessionStatusTimeoutMs = 2500;
inline constexpr int AuroraSessionCommandTimeoutMs = 8000;

enum class AuroraPrivacyOperation {
    Status,
    Enable,
    Disable,
    DisplayOff,
};

enum class AuroraPrivacyState {
    Unknown,
    On,
    Off,
    DisplayOff,
    Unavailable,
    Unsupported,
    Error,
};

struct AuroraPrivacyTarget {
    QString endpoint;
    QString uuid;
    QString safetySessionId;

    bool isValid() const { return !endpoint.isEmpty() && !uuid.isEmpty(); }
};

AuroraPrivacyTarget makeAuroraPrivacyTarget(const NvAddress& address, int httpsPort,
                                           const QString& uuid, bool hasPinnedCertificate);

AuroraPrivacyState runAuroraPrivacyCommand(const AuroraPrivacyTarget& target, AuroraPrivacyOperation operation,
                                          const std::atomic<bool>& live, const std::atomic<bool>* requestLive = nullptr);
QByteArray runAuroraBitrateCommand(const AuroraPrivacyTarget& target, const AuroraBitrate::Request& request,
                                  const std::atomic<bool>& live, const std::atomic<bool>* requestLive = nullptr);

enum class AuroraPrivacyAppearanceAction { Read, Reset, Save };
enum class AuroraPrivacyAppearanceState { Default, Image, Saved, SavedLive, Unsupported, Failed, Unconfirmed };

struct AuroraPrivacyAppearanceReply {
    AuroraPrivacyAppearanceState state = AuroraPrivacyAppearanceState::Failed;
    QByteArray png;
};

AuroraPrivacyAppearanceReply runAuroraPrivacyAppearance(const AuroraPrivacyTarget& target,
    AuroraPrivacyAppearanceAction action, const QString& file,
    const std::atomic<bool>& sessionLive, const std::atomic<bool>& editorLive);

QByteArray runAuroraDisplayCommand(const AuroraPrivacyTarget& target, const QString& operation, const QString& id,
                                   const std::atomic<bool>& live, const QStringList& parameters = {},
                                   const std::atomic<bool>* requestLive = nullptr);

QByteArray runAuroraSessionSafetyCommand(const AuroraPrivacyTarget& target, const QString& sessionId,
                                        const QString& action, const std::atomic<bool>& live,
                                        int timeoutMs = AuroraSessionCommandTimeoutMs, const std::atomic<bool>* requestLive = nullptr);

struct AuroraSessionPrivacy {
    explicit AuroraSessionPrivacy(AuroraPrivacyTarget target) : target(std::move(target)) {}

    const AuroraPrivacyTarget target;
    std::atomic<bool> live{true};

    // Menu state belongs to the AppKit thread. The worker only reads live and target.
    AuroraPrivacyState state = AuroraPrivacyState::Unknown;
    bool busy = false;
    bool bitrateBusy = false;
    bool safetyEnding = false;
    bool displayBusy = false;

    // Installed by the live SDL worker, used only from its owner thread.
    std::function<bool()> pauseDisplayInput;
    std::function<bool(int, int, int)> prepareVideoFormat;
    std::function<bool(quint32, quint32)> presentDisplayAfter;
    std::function<void()> releaseDisplayInput;

    bool canKeepApplication() const {
        return live && !busy && !bitrateBusy && !displayBusy && !safetyEnding &&
            (state == AuroraPrivacyState::Off || state == AuroraPrivacyState::Unsupported);
    }
};
