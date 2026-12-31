// The playback engine: no window code, and no FFmpeg either.
//
//   demux thread --packets--> video decode thread --pictures--> UI thread
//               \--packets--> audio decode thread --samples---> SDL audio device
//
// One mutex guards all shared state and one condition variable announces changes.
#pragma once

#include "plugins.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

class Player {
public:
    Player(const Plugins& plugins, const std::string& pathOrUrl);  // throws std::runtime_error
    ~Player();
    Player(const Player&) = delete;
    Player& operator=(const Player&) = delete;

    // Call once per screen refresh. Returns a picture when it should change.
    std::optional<Picture> update();

    void seek(double seconds);
    void setPaused(bool paused);
    void setVolume(float gain);  // 0 = silent, 1 = normal

    bool paused() const { return paused_; }
    bool ended();
    double position() const {  // some files run slightly past their stated length
        return duration_ > 0 ? std::min(clock_, duration_) : clock_;
    }
    double duration() const { return duration_; }  // 0 if unknown (live streams)
    float displayAspect() const { return video_ ? video_.info.displayAspect : 0; }
    double rotation() const { return video_.info.rotation; }
    std::string videoInfo() const;
    std::string audioInfo() const;

private:
    template <class Output> struct Track {
        StreamInfo info;
        std::unique_ptr<Decoder<Output>> decoder;      // null = not present
        std::deque<std::unique_ptr<Packet>> packets;   // a null entry means "end of file"
        bool finished = false;                         // everything has been decoded
        explicit operator bool() const { return decoder != nullptr; }
    };

    void demuxLoop();
    template <class Output> void decodeLoop(Track<Output>& track);
    void onOutput(std::optional<Picture> picture, int serial, double skipUntil);
    void onOutput(std::optional<AudioBlock> block, int serial, double skipUntil);
    double audioQueuedSeconds() const;
    bool readyToStart() const;
    void applyAudioPause();

    std::unique_ptr<Demuxer> demuxer_;
    Track<Picture> video_;
    Track<AudioBlock> audio_;
    double duration_ = 0;

    std::mutex m_;
    std::condition_variable cv_;
    // --- guarded by m_ ---
    bool quit_ = false;
    int serial_ = 0;  // bumped by every seek; data from an older serial is stale
    bool seekPending_ = false;
    double seekTarget_ = 0;
    std::deque<Picture> pictures_;  // pts is always set here
    SDL_AudioSpec audioIn_{ SDL_AUDIO_F32, 2, 48000 };
    double audioEnd_ = 0;  // timestamp of the last sample handed to SDL
    int audioSerial_ = -1;
    // ---------------------

    // UI thread only
    double clock_ = 0;
    Uint64 lastTick_ = 0;
    bool paused_ = false;
    std::optional<bool> hardware_;  // how the latest picture was decoded; empty = none yet
    bool buffering_ = true;  // after open/seek, until there is something to play

    // decoder threads only
    std::optional<Picture> skipped_;  // newest picture before the seek target
    double nextVideoPts_ = 0, nextAudioPts_ = 0;

    SDL_AudioStream* audioOut_ = nullptr;
    std::thread demuxThread_, videoThread_, audioThread_;
};
