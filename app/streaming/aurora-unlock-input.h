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
#include <cstring>

// Owned by one SDL playback loop. Teardown cancels both delayed input events.
class AuroraUnlockInput {
    static constexpr int PrefixSize = sizeof(Aurora::StreamSession::UnlockInputPrefix) - 1;
    static constexpr int EncodedLimit = 4 * ((Aurora::StreamSession::UnlockInputLimit + 2) / 3);
    std::array<char, PrefixSize + EncodedLimit> line_{};
    std::array<unsigned char, EncodedLimit / 4 * 3> secret_{};
    int used_ = 0, length_ = 0;
    bool discard_ = false;
    enum class Stage { Ready, Text, Enter, Done } stage_ = Stage::Ready;
    QDeadlineTimer delay_;
    void (*const acknowledge_)(const char*);

    bool isUnlockFrame() const {
        return used_ >= PrefixSize &&
            std::memcmp(line_.data(), Aurora::StreamSession::UnlockInputPrefix, PrefixSize) == 0;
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
        if (!size || size % 4) return false;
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

    static bool tap(short vk) {
        const short key = static_cast<short>(0x8000 | vk);
        if (LiSendKeyboardEvent(key, KEY_ACTION_DOWN, 0) != 0) return false;
        return LiSendKeyboardEvent(key, KEY_ACTION_UP, 0) == 0;
    }
public:
    explicit AuroraUnlockInput(void (*acknowledge)(const char*)) : acknowledge_(acknowledge) {}
    AuroraUnlockInput(const AuroraUnlockInput &) = delete;
    ~AuroraUnlockInput() { cancel(); }

    void cancel() {
        const bool incompleteUnlock = isUnlockFrame();
        wipeLine();
        wipeSecret();
        if (pending()) finish(false);
        else stage_ = Stage::Done;
        if (incompleteUnlock) acknowledge_(Aurora::StreamSession::UnlockInputRejected);
    }

    template<class Command>
    void feed(char byte, bool active, Command command) {
        if (byte != '\n') {
            if (discard_) return;
            if (used_ < int(line_.size())) line_[used_++] = byte;
            else {
                discard_ = true;
                const bool unlock = isUnlockFrame();
                wipeLine();
                if (unlock) acknowledge_(Aurora::StreamSession::UnlockInputRejected);
            }
            return;
        }
        if (!discard_) {
            if (isUnlockFrame()) {
                if (active && stage_ == Stage::Ready) {
                    const bool decoded = decode(line_.data() + PrefixSize, used_ - PrefixSize);
                    wipeLine();
                    if (decoded && printableUtf8() && tap(0x20)) { // Space opens the sign-in screen.
                        stage_ = Stage::Text;
                        delay_.setRemainingTime(450, Qt::PreciseTimer);
                    } else {
                        wipeSecret();
                        acknowledge_(Aurora::StreamSession::UnlockInputRejected);
                    }
                } else {
                    wipeLine();
                    acknowledge_(Aurora::StreamSession::UnlockInputRejected);
                }
            } else if (used_ <= Aurora::StreamSession::PairedControlRequestLimit) {
                command(QByteArray::fromRawData(line_.data(), used_));
            }
        }
        wipeLine();
        discard_ = false;
    }

    bool pending() const { return stage_ == Stage::Text || stage_ == Stage::Enter; }
    void advance(bool active) {
        if (!pending()) return;
        if (!active) {
            wipeSecret();
            finish(false);
            return;
        }
        if (!delay_.hasExpired()) return;
        if (stage_ == Stage::Text) {
            // Remove the wake space if Windows already had a password field focused.
            const bool sent = tap(0x08) &&
                LiSendUtf8TextEvent(reinterpret_cast<const char *>(secret_.data()), length_) == 0;
            wipeSecret();
            if (!sent) {
                finish(false);
                return;
            }
            stage_ = Stage::Enter;
            delay_.setRemainingTime(80, Qt::PreciseTimer);
        } else {
            finish(tap(0x0d)); // Return
        }
    }
};
