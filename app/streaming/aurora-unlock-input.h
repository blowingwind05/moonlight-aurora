// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "../AuroraStreamSessionProtocol.h"
#include <Limelight.h>
#include <QByteArray>
#include <QDeadlineTimer>
#include <openssl/asn1.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <array>
#include <string_view>

// Owned by one SDL playback loop. Teardown cancels all delayed input events.
class AuroraUnlockInput {
    using Mode = Aurora::UnlockInputMode;
    struct PasswordFrame {
        std::string_view prefix;
        Mode mode;
    };
    static constexpr PasswordFrame PasswordFrames[] = {
        {Aurora::StreamSession::UnlockInputPrefix, Mode::Generic},
        {Aurora::StreamSession::UnlockDirectInputPrefix, Mode::Direct},
        {Aurora::StreamSession::UnlockWindowsInputPrefix, Mode::WindowsFallback},
    };
    static constexpr int MaxPrefixSize = sizeof(Aurora::StreamSession::UnlockDirectInputPrefix) - 1;
    static constexpr int EncodedLimit = 4 * ((Aurora::StreamSession::UnlockInputLimit + 2) / 3);
    std::array<char, MaxPrefixSize + EncodedLimit> line_{};
    std::array<unsigned char, EncodedLimit / 4 * 3> secret_{};
    int used_ = 0, length_ = 0;
    bool discard_ = false;
    bool woke_ = false;
    enum class Stage { Ready, Clear, Text, Enter, Done } stage_ = Stage::Ready;
    QDeadlineTimer delay_;
    void (*const acknowledge_)(const char*);

    std::string_view line() const {
        return {line_.data(), static_cast<std::size_t>(used_)};
    }

    const PasswordFrame *passwordFrame() const {
        for (const auto &frame : PasswordFrames) {
            if (line().rfind(frame.prefix, 0) == 0) return &frame;
        }
        return nullptr;
    }

    const char *incompleteFrameRejection() const {
        using namespace Aurora::StreamSession;
        if (line().rfind(UnlockWakeCommand, 0) == 0) return UnlockWakeRejected;
        return passwordFrame() ? UnlockInputRejected : nullptr;
    }

    void wipeLine() {
        OPENSSL_cleanse(line_.data(), used_);
        used_ = 0;
    }

    void wipeSecret() {
        OPENSSL_cleanse(secret_.data(), secret_.size());
        length_ = 0;
    }

    void finish(bool delivered) {
        stage_ = Stage::Done;
        acknowledge_(delivered ? Aurora::StreamSession::UnlockInputDelivered
                               : Aurora::StreamSession::UnlockInputRejected);
    }

    bool decode(const char *encoded, int size) {
        if (size == 0 || size > EncodedLimit || size % 4) return false;
        int padding = (encoded[size - 1] == '=') + (encoded[size - 2] == '=');
        for (int i = 0; i < size - padding; ++i) {
            const char c = encoded[i];
            if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                  (c >= '0' && c <= '9') || c == '+' || c == '/')) return false;
        }
        if (padding && encoded[size - 1] != '=') return false;
        length_ = EVP_DecodeBlock(secret_.data(), reinterpret_cast<const unsigned char *>(encoded), size) - padding;
        return length_ > 0 && length_ <= Aurora::StreamSession::UnlockInputLimit;
    }

    bool printableUtf8() const {
        for (int i = 0; i < length_;) {
            unsigned long cp;
            const int count = UTF8_getc(secret_.data() + i, length_ - i, &cp);
            if (count <= 0 || cp < 0x20 || (cp >= 0x7f && cp <= 0x9f) || cp == 0x2028 || cp == 0x2029 ||
                (cp >= 0xd800 && cp <= 0xdfff) || cp > 0x10ffff) return false;
            i += count;
        }
        return true;
    }

    static bool sendKey(short vk, char action) {
        return LiSendKeyboardEvent(static_cast<short>(0x8000 | vk), action, 0) == 0;
    }

    static bool tap(short vk) {
        return sendKey(vk, KEY_ACTION_DOWN) && sendKey(vk, KEY_ACTION_UP);
    }

    static bool clearWindowsField() {
        constexpr short LeftControl = 0xa2;
        if (!sendKey(LeftControl, KEY_ACTION_DOWN)) return false;
        const bool selected = tap(0x41); // A
        const bool released = sendKey(LeftControl, KEY_ACTION_UP);
        return selected && released && tap(0x08); // Backspace
    }

    void sendText() {
        const int result = LiSendUtf8TextEvent(reinterpret_cast<const char *>(secret_.data()), length_);
        wipeSecret();
        if (result != 0) {
            finish(false);
            return;
        }
        stage_ = Stage::Enter;
        delay_.setRemainingTime(80, Qt::PreciseTimer);
    }

    void handlePassword(const PasswordFrame &frame, bool active) {
        if (!active || stage_ != Stage::Ready) {
            wipeLine();
            acknowledge_(Aurora::StreamSession::UnlockInputRejected);
            return;
        }
        const int prefixSize = static_cast<int>(frame.prefix.size());
        const bool decoded = decode(line_.data() + prefixSize, used_ - prefixSize);
        wipeLine();
        if (decoded && printableUtf8()) {
            if (frame.mode == Mode::Direct) {
                sendText();
                return;
            }
            const bool windows = frame.mode == Mode::WindowsFallback;
            if (tap(windows ? 0x20 : 0x08)) { // Space or Backspace
                stage_ = windows ? Stage::Clear : Stage::Text;
                delay_.setRemainingTime(windows ? 480 : 450, Qt::PreciseTimer);
                return;
            }
        }
        wipeSecret();
        acknowledge_(Aurora::StreamSession::UnlockInputRejected);
    }
public:
    explicit AuroraUnlockInput(void (*acknowledge)(const char*)) : acknowledge_(acknowledge) {}
    AuroraUnlockInput(const AuroraUnlockInput &) = delete;
    ~AuroraUnlockInput() { cancel(); }

    void cancel() {
        const char *rejection = incompleteFrameRejection();
        wipeLine();
        wipeSecret();
        if (pending()) finish(false);
        else stage_ = Stage::Done;
        if (rejection) acknowledge_(rejection);
    }

    template<class Command>
    void feed(char byte, bool active, Command command) {
        using namespace Aurora::StreamSession;
        if (byte != '\n') {
            if (discard_) return;
            if (used_ < int(line_.size())) line_[used_++] = byte;
            else {
                discard_ = true;
                const char *rejection = incompleteFrameRejection();
                wipeLine();
                if (rejection) acknowledge_(rejection);
            }
            return;
        }
        if (!discard_) {
            if (line().rfind(UnlockWakeCommand, 0) == 0) {
                bool delivered = false;
                if (line() == UnlockWakeCommand && active && stage_ == Stage::Ready && !woke_) {
                    woke_ = true;
                    delivered = tap(0x20); // Space
                }
                acknowledge_(delivered ? UnlockWakeDelivered : UnlockWakeRejected);
            } else if (const auto *frame = passwordFrame()) {
                handlePassword(*frame, active);
            } else if (used_ <= PairedControlRequestLimit) {
                command(QByteArray::fromRawData(line_.data(), used_));
            }
        }
        wipeLine();
        discard_ = false;
    }

    bool pending() const { return stage_ != Stage::Ready && stage_ != Stage::Done; }
    void advance(bool active) {
        if (!pending()) return;
        if (!active) {
            wipeSecret();
            finish(false);
            return;
        }
        if (!delay_.hasExpired()) return;
        if (stage_ == Stage::Clear) {
            if (!clearWindowsField()) {
                wipeSecret();
                finish(false);
                return;
            }
            stage_ = Stage::Text;
            delay_.setRemainingTime(60, Qt::PreciseTimer);
        } else if (stage_ == Stage::Text) {
            sendText();
        } else {
            finish(tap(0x0d)); // Return
        }
    }
};
