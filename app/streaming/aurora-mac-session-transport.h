// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "aurora-display-barrier.h"
#include "aurora-session-privacy.h"
#include "../backend/aurora-bitrate.h"
#include "../session-control/SessionControlCore.h"

#include <QThreadPool>

#include <memory>

namespace Aurora {

class MacSessionControlTransport final : public SessionControl::SessionControlTransport
{
    using Channel = SessionControl::Channel;
    using Request = SessionControl::Request;
    using Result = Stream::Control::Result;
    using Status = Stream::Control::Status;
    using Operation = Stream::Control::Operation;
    using SafetyAction = Stream::SessionSafetyAction;

public:
    using Dispatch = void (*)(std::function<void()>);

    MacSessionControlTransport(std::shared_ptr<AuroraSessionPrivacy> session, QJsonObject settings,
                               Dispatch dispatch, std::function<bool()> restoreVideoFormat, std::function<void()> stop)
        : preferences_(std::move(settings)), session_(std::move(session)), dispatch_(dispatch), stop_(std::move(stop)),
          core(*this, std::move(restoreVideoFormat))
    {
        core.initializePreferences(preferences_);
    }

    ~MacSessionControlTransport() override
    {
        lifetime_.reset();
        for (const auto& pending : pending_) {
            if (pending) pending->live = false;
        }
    }

    SessionControl::Context context() const override
    {
        SessionControl::Context state;
        state.streaming = session_ && session_->live;
        state.finishing = state.streaming && session_->safetyEnding;
        state.activePlayback = state.streaming && !state.finishing;
        state.controlsAvailable = state.activePlayback && session_->target.isValid();
        state.displayAvailable = state.controlsAvailable;
        state.privacyAvailable = state.controlsAvailable;
        state.privacyDisplayOffAvailable = state.privacyAvailable;
        state.safetyReadable = state.controlsAvailable && !session_->target.safetySessionId.isEmpty();
        state.safetyFinishAvailable = state.finishing && session_->target.isValid() && !session_->target.safetySessionId.isEmpty();
        state.videoSettingsPending = videoFormatPending || reconnecting;
        return state;
    }

    const QJsonObject& preferences() const override { return preferences_; }
    void savePreference(const QString& name, const QString& value) { preferences_.insert(name, value); }

    bool canSwitchDisplays() const
    {
        return context().displayAvailable && session_->pauseDisplayInput &&
            session_->presentDisplayAfter && session_->releaseDisplayInput;
    }

    void finishSession()
    {
        if (!session_ || !session_->live || !session_->target.isValid() || session_->target.safetySessionId.isEmpty()) {
            stop_();
            return;
        }
        if (session_->safetyEnding) return;
        session_->safetyEnding = true;
        if (pending_[index(Channel::Safety)])
            core.safety().revoke();
        else if (!core.safety().finishSession())
            stop_();
    }

    bool startRequest(Channel channel, const Request& request) override
    {
        const auto state = context();
        auto& slot = pending_[index(channel)];
        const bool finishing = request.safetyAction == SafetyAction::Finish;
        if (slot || (finishing ? !state.safetyFinishAvailable : !state.controlsAvailable || reconnecting))
            return false;

        const auto pending = std::make_shared<Pending>();
        pending->token = request.token;
        if (request.operation == Operation::AppearanceSave)
            pending->appearanceStorage = appearanceStorage;
        slot = pending;
        if (channel == Channel::Bitrate)
            session_->bitrateBusy = true;
        const std::weak_ptr<int> lifetime = lifetime_;
        const std::weak_ptr<AuroraSessionPrivacy> weakSession = session_;
        const auto dispatch = dispatch_;
        QThreadPool::globalInstance()->start([this, lifetime, weakSession, pending, channel, request, dispatch] {
            const auto session = weakSession.lock();
            Result result{Status::Cancelled};
            if (session && session->live && pending->live)
                result = run(*session, request, pending->live);

            dispatch([this, lifetime, pending, channel, request, result = std::move(result)] {
                if (lifetime.expired()) return;
                complete(channel, request, pending, result);
            });
        });
        return true;
    }

    void cancelRequest(Channel channel, const QUuid& token) override
    {
        const auto& pending = pending_[index(channel)];
        if (pending && pending->token == token)
            pending->live = false;
    }

    bool sendDisplayCommand(const QByteArray& command) override
    {
        if (!context().displayAvailable) return false;
        using Command = DisplayControlReader::Command;
        DisplayControlReader reader;
        bool sent = false;
        reader.feed({command.constData(), static_cast<std::size_t>(command.size())},
            [&](Command action, quint32 first, quint32 second, quint32 third) {
                switch (action) {
                case Command::Pause:
                    if (canSwitchDisplays() && session_->pauseDisplayInput()) {
                        sent = true;
                        QTimer::singleShot(0, &core, [this] {
                            core.display().beginPausedDisplaySwitch(session_->live);
                        });
                    }
                    break;
                case Command::PrepareVideoFormat: {
                    const bool prepared = session_->prepareVideoFormat &&
                        session_->prepareVideoFormat(static_cast<int>(first), static_cast<int>(second), static_cast<int>(third));
                    sent = true;
                    QTimer::singleShot(0, &core, [this, prepared] {
                        core.display().beginPreparedVideoFormat(prepared && session_->live);
                    });
                    break;
                }
                case Command::Present:
                    sent = session_->presentDisplayAfter && session_->presentDisplayAfter(first, second);
                    break;
                case Command::Release:
                    if (session_->releaseDisplayInput) {
                        session_->releaseDisplayInput();
                        sent = true;
                    }
                    break;
                }
            });
        return sent;
    }

private:
    struct Pending {
        QUuid token;
        std::atomic<bool> live{true};
        std::shared_ptr<void> appearanceStorage;
    };

    static std::size_t index(Channel channel) { return static_cast<std::size_t>(channel); }

    void complete(Channel channel, const Request& request, const std::shared_ptr<Pending>& pending, const Result& result)
    {
        auto& slot = pending_[index(channel)];
        if (slot != pending) return;
        slot.reset();
        if (channel == Channel::Bitrate)
            session_->bitrateBusy = false;
        if (!session_->live) return;
        core.complete(channel, request.token, pending->live ? result : Result{Status::Cancelled});
        if (session_->safetyEnding && channel == Channel::Safety &&
            (request.safetyAction == SafetyAction::Finish || !core.safety().finishSession()))
            stop_();
    }

    static Result run(const AuroraSessionPrivacy& session, const Request& request, const std::atomic<bool>& live)
    {
        switch (request.operation) {
        case Operation::PrivacyStatus: return privacyResult(session, AuroraPrivacyOperation::Status, live);
        case Operation::PrivacyOn: return privacyResult(session, AuroraPrivacyOperation::Enable, live);
        case Operation::PrivacyOff: return privacyResult(session, AuroraPrivacyOperation::Disable, live);
        case Operation::PrivacyDisplayOff: return privacyResult(session, AuroraPrivacyOperation::DisplayOff, live);
        case Operation::AppearanceRead: return appearanceResult(session, AuroraPrivacyAppearanceAction::Read, {}, live);
        case Operation::AppearanceSave:
            return appearanceResult(session, AuroraPrivacyAppearanceAction::Save, request.appearanceFile, live);
        case Operation::AppearanceReset: return appearanceResult(session, AuroraPrivacyAppearanceAction::Reset, {}, live);
        case Operation::DisplayControl: {
            const auto& display = request.display;
            const auto id = display.createRequest ? display.createRequest : display.id;
            const AuroraDisplayControls::VideoFormat format{display.width, display.height, display.fps};
            const auto reply = runAuroraDisplayCommand(session.target, display.operation,
                id ? QString::number(id) : QString(), session.live, format.valid() ? format.arguments() : QStringList{}, &live);
            if (reply == "unsupported") return {Status::CapabilityUnavailable};
            Result result{Status::DisplayReported};
            result.displaySnapshot = reply;
            return result;
        }
        case Operation::BitrateStatus:
        case Operation::BitrateSet:
            return bitrateResult(session, request.bitrate, live);
        case Operation::SessionSafety:
            return safetyResult(session, request, live);
        case Operation::Restart:
        case Operation::Shutdown:
            return {Status::InvalidAuthorization};
        }
        return {Status::InvalidAuthorization};
    }

    static Result privacyResult(const AuroraSessionPrivacy& session, AuroraPrivacyOperation operation,
                                const std::atomic<bool>& live)
    {
        using PrivacyState = Stream::Control::PrivacyState;
        switch (runAuroraPrivacyCommand(session.target, operation, session.live, &live)) {
        case AuroraPrivacyState::Off: return {Status::PrivacyReported, PrivacyState::Off};
        case AuroraPrivacyState::On: return {Status::PrivacyReported, PrivacyState::On};
        case AuroraPrivacyState::DisplayOff: return {Status::PrivacyReported, PrivacyState::DisplayOff};
        case AuroraPrivacyState::Unavailable: return {Status::PrivacyReported, PrivacyState::Unavailable};
        case AuroraPrivacyState::Unsupported: return {Status::CapabilityUnavailable};
        default: return {Status::Unconfirmed};
        }
    }

    static Result appearanceResult(const AuroraSessionPrivacy& session, AuroraPrivacyAppearanceAction action,
                                   const QString& file, const std::atomic<bool>& live)
    {
        const auto reply = runAuroraPrivacyAppearance(session.target, action, file, session.live, live);
        using State = AuroraPrivacyAppearanceState;
        switch (reply.state) {
        case State::Default: return {Status::AppearanceReported};
        case State::Image: {
            Result result{Status::AppearanceReported};
            result.appearanceImage = reply.png.toBase64();
            return result;
        }
        case State::Saved: return {Status::Accepted};
        case State::SavedLive: return {Status::AppearanceRefreshQueued};
        case State::Unsupported: return {Status::CapabilityUnavailable};
        case State::Unconfirmed: return {Status::TimedOut};
        default: return {Status::Unconfirmed};
        }
    }

    static Result bitrateResult(const AuroraSessionPrivacy& session, const std::optional<Stream::BitrateChange>& change,
                                const std::atomic<bool>& live)
    {
        AuroraBitrate::Request request;
        if (change)
            request = {change->session.toLatin1(), QByteArray::number(change->kbps), change->revision};
        const auto reply = runAuroraBitrateCommand(session.target, request, session.live, &live);
        if (reply == "unsupported") return {Status::CapabilityUnavailable};
        if (reply == "stale") return {Status::BitrateStale};
        if (reply == "busy") return {Status::BitrateBusy};
        if (reply == "pending") return {Status::BitratePending};
        if (reply == "expired") return {Status::BitrateExpired};
        if (reply == "rejected") return {Status::BitrateRejected};
        if (reply == "failed") return {Status::BitrateFailed};
        AuroraBitrate::Confirmation confirmation;
        if (!AuroraBitrate::parseConfirmation(request, reply, confirmation))
            return {Status::Unconfirmed};
        Result result{change ? Status::BitrateApplied : Status::BitrateReported};
        result.bitrate = Stream::Control::VideoBitrate{QString::fromLatin1(confirmation.session),
            confirmation.requestedKbps, confirmation.encoderKbps, confirmation.maximumKbps, confirmation.revision};
        return result;
    }

    static Result safetyResult(const AuroraSessionPrivacy& session, const Request& request, const std::atomic<bool>& live)
    {
        QString action;
        int timeout = AuroraSessionCommandTimeoutMs;
        switch (request.safetyAction) {
        case SafetyAction::Status: action = QStringLiteral("status"); timeout = AuroraSessionStatusTimeoutMs; break;
        case SafetyAction::MuteOn: action = QStringLiteral("mute-on"); break;
        case SafetyAction::MuteOff: action = QStringLiteral("mute-off"); break;
        case SafetyAction::RestoreOn: action = QStringLiteral("restore-on"); break;
        case SafetyAction::RestoreOff: action = QStringLiteral("restore-off"); break;
        case SafetyAction::LockOn: action = QStringLiteral("lock-on"); break;
        case SafetyAction::LockOff: action = QStringLiteral("lock-off"); break;
        case SafetyAction::Finish: action = QStringLiteral("finish"); timeout = 1200; break;
        case SafetyAction::GainStatus: action = QStringLiteral("gain-status"); timeout = AuroraSessionStatusTimeoutMs; break;
        case SafetyAction::GainSet:
            if (!request.audioGain) return {Status::InvalidAuthorization};
            action = QStringLiteral("gain-%1").arg(*request.audioGain);
            timeout = AuroraSessionStatusTimeoutMs;
            break;
        }
        const auto reply = runAuroraSessionSafetyCommand(session.target, session.target.safetySessionId, action,
                                                        session.live, timeout, &live);
        if (reply == "unsupported") return {Status::CapabilityUnavailable};
        if (reply == "unavailable") return {Status::SafetyUnavailable};
        if (reply == "pending") return {Status::SafetyPending};
        if (reply == "rejected") return {Status::SafetyRejected};
        if (reply == "failed") return {Status::SafetyFailed};
        const std::string_view response(reply.constData(), static_cast<std::size_t>(reply.size()));
        Result result{Status::SafetyReported};
        if (request.safetyAction == SafetyAction::GainStatus || request.safetyAction == SafetyAction::GainSet)
            result.audioGain = StreamSession::parseCaptureGain(response);
        else
            result.safety = StreamSession::parseSafetyState(response);
        return result.audioGain || result.safety ? result : Result{Status::Unconfirmed};
    }

    QJsonObject preferences_;
    const std::shared_ptr<AuroraSessionPrivacy> session_;
    const Dispatch dispatch_;
    const std::function<void()> stop_;
    std::array<std::shared_ptr<Pending>, static_cast<std::size_t>(Channel::Count)> pending_;
    std::shared_ptr<int> lifetime_ = std::make_shared<int>(0);

public:
    bool videoFormatPending = false;
    bool reconnecting = false;
    std::shared_ptr<void> appearanceStorage;
    SessionControl::SessionControlCore core;
};

} // namespace Aurora
