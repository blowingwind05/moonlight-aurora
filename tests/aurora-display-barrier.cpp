// SPDX-License-Identifier: GPL-3.0-only
#include "../app/streaming/aurora-display-barrier.h"
#include "../app/streaming/aurora-video-format.h"

#include <cstdlib>
#include <cstdio>
#include <string>
#include <tuple>
#include <vector>

static void require(bool result)
{
    if (!result) std::abort();
}

int main()
{
    using namespace Aurora;
    for (const int format : {VIDEO_FORMAT_H264, VIDEO_FORMAT_H265, VIDEO_FORMAT_H265_MAIN10,
                             VIDEO_FORMAT_AV1_MAIN8, VIDEO_FORMAT_AV1_MAIN10}) {
        require(canReconfigureVideo(format, true));
        require(!canReconfigureVideo(format, false));
    }
    require(!canReconfigureVideo(0, true));
    require(!canReconfigureVideo(VIDEO_FORMAT_AV1_MAIN8 | VIDEO_FORMAT_AV1_MAIN10, true));
    require(!canReconfigureVideo(VIDEO_FORMAT_MASK_AV1, true));
    require(!canReconfigureVideo(0x4000, true)); // Unrecognized AV1 profile.
    DisplayBarrier barrier;
    PresentedFrame renderer;
    uint32_t frame;
    std::vector<std::pair<uint32_t, uint32_t>> markers;
    auto sample = [&] {
        return renderer.latest(frame) && barrier.service(frame, [&](uint32_t generation, uint32_t presented) {
            markers.emplace_back(generation, presented);
            return true;
        });
    };

    require(!barrier.queue(1, 5));
    require(barrier.pause() && !barrier.pause());
    require(!barrier.queue(0, 5));
    require(barrier.queue(0xffffffffu, 0));
    require(!barrier.queue(1, 0));
    require(!sample());
    renderer.record(0xfffffffeu);
    require(!sample());
    renderer.record(1);
    renderer.record(0xffffffffu); // Late asynchronous callback.
    require(sample());
    require(markers.size() == 1 && markers[0].first == 0xffffffffu && markers[0].second == 1);
    require(!sample());
    require(!barrier.queue(1, 1)); // Host has yet to authorize release.
    require(barrier.releaseInput(true, true, true));
    require(barrier.releaseInput(false, false, false)); // Retry after a lost acknowledgment.
    require(!barrier.releaseInput(true, false, false));
    require(!barrier.releaseInput(false, false, true));
    require(barrier.pause());
    require(!barrier.queue(0xffffffffu, 1)); // Duplicate after release.
    require(!barrier.queue(0xfffffffeu, 1));
    require(barrier.queue(1, 2)); // 0 is reserved, generation wraps to 1.
    require(!barrier.releaseInput(true, true, true) && barrier.pending());
    require(!sample());
    require(barrier.release());
    renderer.record(2);
    require(!sample()); // Releasing a failed/rolled back switch cancels the request.

    DisplayBarrier newWorker;
    PresentedFrame replacementRenderer;
    require(!newWorker.canPrepareVideoFormat());
    require(newWorker.pause() && newWorker.canPrepareVideoFormat());
    require(newWorker.queue(1, 0) && !newWorker.canPrepareVideoFormat());
    require(!replacementRenderer.latest(frame));
    replacementRenderer.record(0);
    require(replacementRenderer.latest(frame) && frame == 0);
    require(!newWorker.service(frame, [](uint32_t, uint32_t) { return false; }));
    require(newWorker.pending() && !newWorker.sent());
    require(newWorker.service(frame, [](uint32_t generation, uint32_t frame) {
        require(generation == 1 && frame == 0);
        return true;
    }));
    require(newWorker.sent() && !newWorker.pending());

    PresentIds dxgi;
    dxgi.submit(0xffffffffu, 7);
    dxgi.submit(0, 8);
    dxgi.submit(2, 10);
    require(!dxgi.find(1, frame)); // A dropped/missing present cannot confirm a frame.
    require(dxgi.find(0, frame) && frame == 8);
    require(dxgi.find(2, frame) && frame == 10);
    dxgi.clear();
    require(!dxgi.find(2, frame));

    for (uint32_t fps : {30u, 50u, 60u, 75u, 90u, 120u, 144u, 165u, 240u})
        require(VideoFormat{2560, 1440, fps}.valid());
    require(!VideoFormat{0, 1440, 60}.valid());
    require(!VideoFormat{1920, 1081, 60}.valid());
    require(!VideoFormat{7682, 4320, 120}.valid());
    require(!VideoFormat{1920, 1080, 241}.valid());
    require(serialAtOrAfter(0, 0));
    require(!serialAtOrAfter(0xffffffffu, 0));
    require(serialAtOrAfter(0, 0xffffffffu));

    using Decision = VideoFormatInput::Decision;
    VideoFormatInput previousVideo;
    previousVideo.initialize({}, 1920, 1080, false);
    require(previousVideo.receive(1, true) == Decision::Accept);
    previousVideo.pause(true);
    require(previousVideo.receive(2, true) == Decision::Drop);
    require(previousVideo.decoded(1920, 1080, true) == Decision::Drop);
    previousVideo.pause(false);
    require(previousVideo.receive(3, false) == Decision::RequestIdr);
    require(previousVideo.receive(4, true) == Decision::RestartAtIdr);
    require(previousVideo.receive(5, false) == Decision::Accept);
    require(previousVideo.decoded(1920, 1080, true) == Decision::Accept);

    VideoFormatInput newVideo;
    newVideo.initialize(0, 2560, 1440, false);
    require(newVideo.receive(0xffffffffu, true) == Decision::Drop);
    require(newVideo.receive(1, false) == Decision::RequestIdr);
    require(newVideo.receive(2, true) == Decision::RestartAtIdr);
    require(newVideo.receive(1, true) == Decision::Drop);
    require(newVideo.decoded(1920, 1080, true) == Decision::RequestIdr);
    require(newVideo.decoded(2560, 1440, false) == Decision::RequestIdr);
    require(newVideo.decoded(2560, 1440, true) == Decision::Accept);

    DisplayControlReader reader;
    using Command = DisplayControlReader::Command;
    std::vector<std::tuple<Command, uint32_t, uint32_t, uint32_t>> commands;
    auto feed = [&](std::string_view bytes) {
        reader.feed(bytes, [&](Command command, uint32_t first, uint32_t second, uint32_t third) {
            commands.emplace_back(command, first, second, third);
        });
    };
    const std::string pause = StreamSession::DisplayPause;
    feed(pause.substr(0, 5));
    require(commands.empty());
    feed(pause.substr(5));
    const std::string present = StreamSession::DisplayPresent;
    feed(present + "4294967295,");
    feed("0\n");
    feed(present + "0,5\n" + present + "4294967296,0\n" + present + "1,4294967296\n");
    feed(present + "1,0\r\n" + present + "1,-1\n" + present + "01,0\n" + present + "2,0,5\n");
    feed(std::string(200, 'x') + pause);
    feed(StreamSession::DisplayRelease);
    require(commands.size() == 3);
    require(commands[0] == std::make_tuple(Command::Pause, 0u, 0u, 0u));
    require(commands[1] == std::make_tuple(Command::Present, 0xffffffffu, 0u, 0u));
    require(commands[2] == std::make_tuple(Command::Release, 0u, 0u, 0u));

    commands.clear();
    const std::string prepare = VideoFormatPrepare;
    feed(prepare + "2560,");
    require(commands.empty());
    feed("1440,144\n" + present + "3,0\n");
    feed(prepare + "1920,1080,60,4\n" + prepare + "4294967296,1080,60\n");
    require(commands.size() == 4);
    require(commands[0] == std::make_tuple(Command::PrepareVideoFormat, 2560u, 1440u, 144u));
    require(commands[1] == std::make_tuple(Command::Present, 3u, 0u, 0u));
    require(commands[2] == std::make_tuple(Command::PrepareVideoFormat, 0u, 0u, 0u));
    require(commands[3] == commands[2]);
    commands.clear();
    const std::string cadence = StreamSession::VideoCadence;
    require(cadence == "aurora-video-cadence,");
    feed("aurora-video-ca");
    feed("dence,12");
    require(commands.empty());
    feed("0\n" + cadence + "60\n" + cadence + "60\n");
    require(commands.size() == 3);
    require(commands[0] == std::make_tuple(Command::VideoCadence, 120u, 0u, 0u));
    require(commands[1] == std::make_tuple(Command::VideoCadence, 60u, 0u, 0u));
    require(commands[2] == commands[1]);
    commands.clear();
    for (const auto* invalid : {"", "0", "060", "-1", "+1", "60.0", "60 ", "60\r", "60,1",
                                "2147483648", "4294967296"}) {
        feed(cadence + invalid + "\n");
    }
    feed(cadence + std::string(100, '9') + "\n" + cadence + "144\n");
    require(commands.size() == 1);
    require(commands.front() == std::make_tuple(Command::VideoCadence, 144u, 0u, 0u));
    std::puts("PASS display barrier, format preparation, cadence, presentation IDs, and private pipe framing");
}
