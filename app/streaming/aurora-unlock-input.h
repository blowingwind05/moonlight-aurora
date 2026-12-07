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

    void wipeLine() {
        OPENSSL_cleanse(line_.data(), used_);
        used_ = 0;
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
    AuroraUnlockInput() = default;
    AuroraUnlockInput(const AuroraUnlockInput &) = delete;
    ~AuroraUnlockInput() { cancel(); }

    void cancel() {
        wipeLine();
        OPENSSL_cleanse(secret_.data(), secret_.size());
        length_ = 0;
        stage_ = Stage::Done;
    }

    template<class Command>
    void feed(char byte, bool active, Command command) {
        if (byte != '\n') {
            if (discard_) return;
            if (used_ < int(line_.size())) line_[used_++] = byte;
            else { discard_ = true; wipeLine(); }
            return;
        }
        if (!discard_) {
            const auto frame = QByteArray::fromRawData(line_.data(), used_);
            if (frame.startsWith(Aurora::StreamSession::UnlockInputPrefix)) {
                if (active && stage_ == Stage::Ready) {
                    const bool decoded = decode(line_.data() + PrefixSize, used_ - PrefixSize);
                    wipeLine();
                    if (decoded && printableUtf8() && tap(0xa0)) { // left Shift
                        stage_ = Stage::Text;
                        delay_.setRemainingTime(450, Qt::PreciseTimer);
                    } else {
                        OPENSSL_cleanse(secret_.data(), secret_.size());
                        length_ = 0;
                    }
                }
            } else if (used_ <= Aurora::StreamSession::PairedControlRequestLimit) {
                command(frame);
            }
        }
        wipeLine();
        discard_ = false;
    }

    bool pending() const { return stage_ == Stage::Text || stage_ == Stage::Enter; }
    void advance(bool active) {
        if (!pending()) return;
        if (!active) { cancel(); return; }
        if (!delay_.hasExpired()) return;
        if (stage_ == Stage::Text) {
            const int result = LiSendUtf8TextEvent(reinterpret_cast<const char *>(secret_.data()), length_);
            OPENSSL_cleanse(secret_.data(), secret_.size());
            length_ = 0;
            stage_ = result == 0 ? Stage::Enter : Stage::Done;
            delay_.setRemainingTime(80, Qt::PreciseTimer);
        } else {
            tap(0x0d); // Return
            stage_ = Stage::Done;
        }
    }
};
