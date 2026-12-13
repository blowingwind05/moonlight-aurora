// SPDX-License-Identifier: GPL-3.0-only
#include "../app/streaming/aurora-unlock-input.h"

#include <QThread>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

using namespace Aurora::StreamSession;

#define CHECK(...) do { \
    if (!(__VA_ARGS__)) { \
        std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #__VA_ARGS__); \
        std::abort(); \
    } \
} while (false)

namespace {

constexpr int Up = 0x100;
constexpr int Text = 0x200;
constexpr int Space = 0x20;
constexpr int Control = 0xa2;
constexpr int A = 0x41;
constexpr int Backspace = 0x08;
constexpr int Enter = 0x0d;
const QByteArray Password = QByteArray::fromHex("6669e4b8ad");
std::vector<int> events;
std::vector<std::string> acks;
QByteArray sentText;
int failEvent = 0;

void acknowledge(const char *line)
{
    acks.emplace_back(line);
}

void feed(AuroraUnlockInput &input, const QByteArray &line, bool active = true)
{
    for (char byte : line) input.feed(byte, active, [](const QByteArray &) { CHECK(false); });
}

QByteArray passwordLine(const char *prefix)
{
    return QByteArray(prefix) + Password.toBase64() + '\n';
}

void advance(AuroraUnlockInput &input, unsigned long milliseconds)
{
    QThread::msleep(milliseconds);
    input.advance(true);
}

void wakeThenDirect()
{
    AuroraUnlockInput input(acknowledge);
    const QByteArray wake = QByteArray(UnlockWakeCommand) + '\n';
    feed(input, wake);
    CHECK(acks == std::vector<std::string>{UnlockWakeDelivered});
    CHECK(events == std::vector<int>{Space, Space + Up});
    CHECK(!input.pending());
    feed(input, wake);
    CHECK(acks == std::vector<std::string>{UnlockWakeDelivered, UnlockWakeRejected});
    CHECK(events == std::vector<int>{Space, Space + Up});
    feed(input, passwordLine(UnlockDirectInputPrefix));
    CHECK(events == std::vector<int>{Space, Space + Up, Text});
    CHECK(sentText == Password);
    advance(input, 100);
    CHECK(events == std::vector<int>{Space, Space + Up, Text, Enter, Enter + Up});
    CHECK(acks == std::vector<std::string>{UnlockWakeDelivered, UnlockWakeRejected, UnlockInputDelivered});
}

void direct()
{
    AuroraUnlockInput input(acknowledge);
    feed(input, passwordLine(UnlockDirectInputPrefix));
    CHECK(input.pending() && acks.empty());
    CHECK(events == std::vector<int>{Text});
    CHECK(sentText == Password);
    feed(input, QByteArray(UnlockWakeCommand) + '\n');
    CHECK(events == std::vector<int>{Text});
    advance(input, 100);
    CHECK(!input.pending());
    feed(input, passwordLine(UnlockDirectInputPrefix));
    CHECK(events == std::vector<int>{Text, Enter, Enter + Up});
    CHECK(acks == std::vector<std::string>{UnlockWakeRejected, UnlockInputDelivered, UnlockInputRejected});
}

void windowsFallback()
{
    AuroraUnlockInput input(acknowledge);
    feed(input, passwordLine(UnlockWindowsInputPrefix));
    CHECK(events == std::vector<int>{Space, Space + Up});
    advance(input, 500);
    CHECK(events == std::vector<int>{Space, Space + Up, Control, A, A + Up, Control + Up, Backspace, Backspace + Up});
    advance(input, 80);
    CHECK(sentText == Password && events.back() == Text);
    CHECK(acks.empty());
    advance(input, 100);
    CHECK(events == std::vector<int>{Space, Space + Up, Control, A, A + Up, Control + Up,
                                     Backspace, Backspace + Up, Text, Enter, Enter + Up});
    CHECK(acks == std::vector<std::string>{UnlockInputDelivered});
}

void genericFallback()
{
    AuroraUnlockInput input(acknowledge);
    feed(input, passwordLine(UnlockInputPrefix));
    CHECK(events == std::vector<int>{Backspace, Backspace + Up});
    advance(input, 470);
    CHECK(sentText == Password && events == std::vector<int>{Backspace, Backspace + Up, Text});
    advance(input, 100);
    CHECK(events == std::vector<int>{Backspace, Backspace + Up, Text, Enter, Enter + Up});
    CHECK(acks == std::vector<std::string>{UnlockInputDelivered});
}

void rejectedWake()
{
    AuroraUnlockInput input(acknowledge);
    const QByteArray wake = QByteArray(UnlockWakeCommand) + '\n';
    feed(input, wake, false);
    feed(input, QByteArray(UnlockWakeCommand) + " extra\n");
    CHECK(events.empty());
    failEvent = Space + Up;
    feed(input, wake);
    feed(input, wake);
    CHECK(events == std::vector<int>{Space, Space + Up});
    CHECK(acks == std::vector<std::string>(4, UnlockWakeRejected));
}

void failedClearReleasesControl()
{
    AuroraUnlockInput input(acknowledge);
    feed(input, passwordLine(UnlockWindowsInputPrefix));
    failEvent = A;
    advance(input, 500);
    CHECK(events == std::vector<int>{Space, Space + Up, Control, A, Control + Up});
    CHECK(!input.pending() && sentText.isEmpty());
    CHECK(acks == std::vector<std::string>{UnlockInputRejected});
}

void failedTextDoesNotPressEnter()
{
    AuroraUnlockInput input(acknowledge);
    failEvent = Text;
    feed(input, passwordLine(UnlockDirectInputPrefix));
    CHECK(!input.pending());
    input.advance(true);
    feed(input, passwordLine(UnlockDirectInputPrefix));
    CHECK(events == std::vector<int>{Text});
    CHECK(acks == std::vector<std::string>{UnlockInputRejected, UnlockInputRejected});
}

void invalidPasswords()
{
    AuroraUnlockInput input(acknowledge);
    const std::vector<QByteArray> invalid = {
        {}, "YQ=Z", "/w==", "Cg==", QByteArray(UnlockInputLimit + 1, 'a').toBase64(),
        QByteArray(UnlockInputLimit + 4, 'a').toBase64(), QByteArray(850, 'A'),
    };
    for (const char *prefix : {UnlockInputPrefix, UnlockDirectInputPrefix, UnlockWindowsInputPrefix}) {
        for (const auto &encoded : invalid) feed(input, QByteArray(prefix) + encoded + '\n');
        feed(input, passwordLine(prefix), false);
    }
    CHECK(acks == std::vector<std::string>(3 * (invalid.size() + 1), UnlockInputRejected));
    CHECK(events.empty() && !input.pending());

    const QByteArray maxPassword(UnlockInputLimit, 'a');
    feed(input, QByteArray(UnlockDirectInputPrefix) + maxPassword.toBase64() + '\n');
    CHECK(input.pending() && sentText == maxPassword);
    input.cancel();
}

void cancellation()
{
    AuroraUnlockInput input(acknowledge);
    feed(input, passwordLine(UnlockWindowsInputPrefix));
    feed(input, QByteArray(UnlockDirectInputPrefix) + "Zm");
    input.cancel();
    input.cancel();
    input.advance(true);
    CHECK(events == std::vector<int>{Space, Space + Up});
    CHECK(!input.pending() && sentText.isEmpty());
    CHECK(acks == std::vector<std::string>{UnlockInputRejected, UnlockInputRejected});
}

void otherCommands()
{
    AuroraUnlockInput input(acknowledge);
    const QByteArray command = PairedControlRequest;
    std::vector<QByteArray> received;
    const auto receive = [&](const QByteArray &frame) {
        received.emplace_back(frame.constData(), frame.size());
    };
    for (char byte : command + '\n') input.feed(byte, true, receive);
    for (char byte : QByteArray(PairedControlRequestLimit + 1, 'a') + '\n') input.feed(byte, true, receive);
    CHECK(received == std::vector<QByteArray>{command});
    CHECK(events.empty() && acks.empty());
}

} // namespace

extern "C" int LiSendKeyboardEvent(short key, char action, char modifiers)
{
    CHECK((key & 0xff00) == 0x8000);
    CHECK(action == KEY_ACTION_DOWN || action == KEY_ACTION_UP);
    CHECK(modifiers == 0);
    const int event = (key & 0xff) + (action == KEY_ACTION_UP ? Up : 0);
    events.push_back(event);
    return event == failEvent ? -1 : 0;
}

extern "C" int LiSendUtf8TextEvent(const char *text, unsigned int size)
{
    sentText = QByteArray(text, size);
    events.push_back(Text);
    return failEvent == Text ? -1 : 0;
}

int main()
{
    const auto tests = {wakeThenDirect, direct, windowsFallback, genericFallback, rejectedWake,
                        failedClearReleasesControl, failedTextDoesNotPressEnter, invalidPasswords,
                        cancellation, otherCommands};
    for (const auto test : tests) {
        events.clear();
        acks.clear();
        sentText.clear();
        failEvent = 0;
        test();
    }
    std::printf("%zu unlock input cases passed\n", tests.size());
}
