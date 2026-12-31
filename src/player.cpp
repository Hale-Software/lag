#include "player.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <stdexcept>

namespace {
    constexpr size_t kMaxPictures = 6;      // decoded pictures kept ready
    constexpr double kMaxAudioAhead = 0.4;  // seconds of audio kept ready
    constexpr size_t kEnoughPackets = 100;  // per track
    constexpr size_t kMaxPackets = 3000;    // safety cap for odd files

    const StreamInfo* pickStream(const Demuxer& demuxer, MediaType type) {
        const StreamInfo* first = nullptr;
        for (const StreamInfo& s : demuxer.streams()) {
            if (s.type != type) continue;
            if (s.preferred) return &s;
            if (!first) first = &s;
        }
        return first;
    }
}  // namespace

// ---------------------------------------------------------------- open / close

Player::Player(const Plugins& plugins, const std::string& path) {
    demuxer_ = plugins.openDemuxer(path);
    if (!demuxer_) throw std::runtime_error("No plugin can open " + path);
    duration_ = demuxer_->duration();

    if (const StreamInfo* s = pickStream(*demuxer_, MediaType::Video)) {
        video_.info = *s;
        video_.decoder = plugins.openVideoDecoder(*s);
        if (!video_) logWarning("player", "No plugin can decode the video (" + s->codec + ")");
    }
    if (const StreamInfo* s = pickStream(*demuxer_, MediaType::Audio)) {
        audio_.info = *s;
        audio_.decoder = plugins.openAudioDecoder(*s);
        if (!audio_) logWarning("player", "No plugin can decode the audio (" + s->codec + ")");
        else logInfo("player", "Audio: " + audioInfo());
    }
    if (audio_) {
        audioOut_ = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &audioIn_, nullptr, nullptr);
        if (!audioOut_) {  // no speakers: still play the picture
            logWarning("player", std::string("No audio output: ") + SDL_GetError());
            audio_.decoder.reset();
        }
    }
    if (!video_ && !audio_) throw std::runtime_error("Nothing playable in " + path);

    std::vector<int> wanted;
    if (video_) wanted.push_back(video_.info.id);
    if (audio_) wanted.push_back(audio_.info.id);
    demuxer_->select(wanted);

    lastTick_ = SDL_GetTicksNS();
    demuxThread_ = std::thread([this] { demuxLoop(); });
    if (video_) videoThread_ = std::thread([this] { decodeLoop(video_); });
    if (audio_) audioThread_ = std::thread([this] { decodeLoop(audio_); });
}

Player::~Player() {
    demuxer_->interrupt();
    {
        std::lock_guard lock(m_);
        quit_ = true;
    }
    cv_.notify_all();
    for (std::thread* t : { &demuxThread_, &videoThread_, &audioThread_ })
        if (t->joinable()) t->join();
    SDL_DestroyAudioStream(audioOut_);  // also closes the device; null is fine
}

// --------------------------------------------------------------- demux thread

void Player::demuxLoop() {
    int serial = 0;
    bool eof = false;
    while (true) {
        double target = 0;
        bool doSeek = false;
        {
            std::unique_lock lock(m_);
            cv_.wait(lock, [&] {
                if (quit_ || seekPending_) return true;
                if (eof) return false;
                bool videoFull = !video_ || video_.packets.size() >= kEnoughPackets;
                bool audioFull = !audio_ || audio_.packets.size() >= kEnoughPackets;
                bool overCap = std::max(video_.packets.size(), audio_.packets.size()) >= kMaxPackets;
                return !(videoFull && audioFull) && !overCap;
                });
            if (quit_) return;
            if (seekPending_) {
                seekPending_ = false;
                doSeek = true;
                target = seekTarget_;
                serial = serial_;
                eof = false;
            }
        }
        // Lands on a keyframe at or before the target. onOutput() then throws
        // away everything up to the exact position.
        if (doSeek && !demuxer_->seek(target)) logWarning("player", "Seek to " + std::to_string(target) + " s failed");

        auto packet = std::make_unique<Packet>();
        ReadResult result = demuxer_->read(*packet);

        std::lock_guard lock(m_);
        if (serial != serial_ || result == ReadResult::Again) continue;
        if (result == ReadResult::End) {
            eof = true;
            if (video_) video_.packets.push_back(nullptr);
            if (audio_) audio_.packets.push_back(nullptr);
        }
        else if (video_ && packet->streamId == video_.info.id) {
            video_.packets.push_back(std::move(packet));
        }
        else if (audio_ && packet->streamId == audio_.info.id) {
            audio_.packets.push_back(std::move(packet));
        }
        cv_.notify_all();
    }
}

// ------------------------------------------------------------- decode threads

template <class Output> void Player::decodeLoop(Track<Output>& track) {
    int serial = 0;
    double skipUntil = 0;
    while (true) {
        std::unique_ptr<Packet> packet;
        bool flush = false;
        {
            std::unique_lock lock(m_);
            cv_.wait(lock, [&] { return quit_ || !track.packets.empty(); });
            if (quit_) return;
            packet = std::move(track.packets.front());
            track.packets.pop_front();
            if (serial != serial_) {
                serial = serial_;
                skipUntil = seekTarget_;
                flush = true;
            }
        }
        cv_.notify_all();

        if (flush) track.decoder->flush();
        track.decoder->send(packet.get());
        for (Output out; track.decoder->receive(out); out = Output{})
            onOutput(std::optional<Output>(std::move(out)), serial, skipUntil);
        if (!packet) {
            onOutput(std::optional<Output>(), serial, skipUntil);  // end of file
            std::lock_guard lock(m_);
            if (serial == serial_) track.finished = true;
        }
    }
}

void Player::onOutput(std::optional<Picture> picture, int serial, double skipUntil) {
    if (picture) {
        if (!picture->pts) picture->pts = nextVideoPts_;
        nextVideoPts_ = *picture->pts + video_.info.frameDuration;
        if (nextVideoPts_ <= skipUntil) {
            skipped_ = std::move(picture);
            return;
        }
        skipped_.reset();
    }
    else {
        // End of file. After a seek past the last picture, show that one anyway.
        if (!skipped_) return;
        picture = std::move(skipped_);
        skipped_.reset();
    }
    std::unique_lock lock(m_);
    cv_.wait(lock, [&] { return quit_ || serial != serial_ || pictures_.size() < kMaxPictures; });
    if (quit_ || serial != serial_) return;
    pictures_.push_back(std::move(*picture));
}

void Player::onOutput(std::optional<AudioBlock> block, int serial, double skipUntil) {
    if (!block) {
        // End of file: let SDL play the last few samples its resampler holds back.
        std::lock_guard lock(m_);
        if (serial == serial_ && audioSerial_ == serial) SDL_FlushAudioStream(audioOut_);
        return;
    }
    if (block->sampleRate <= 0 || block->channels <= 0 || block->samples.empty()) return;
    double length = double(block->samples.size()) / block->channels / block->sampleRate;
    double end = block->pts.value_or(nextAudioPts_) + length;
    nextAudioPts_ = end;
    if (end <= skipUntil) return;

    std::unique_lock lock(m_);
    auto stop = [&] { return quit_ || serial != serial_; };
    // SDL does not signal our cv when it consumes audio, so re-check every 10 ms.
    while (!stop() && audioSerial_ == serial && audioQueuedSeconds() > kMaxAudioAhead)
        cv_.wait_for(lock, std::chrono::milliseconds(10), stop);
    if (stop()) return;
    if (audioSerial_ != serial) {
        SDL_ClearAudioStream(audioOut_);  // sound from before the seek
        audioSerial_ = serial;
    }
    if (audioIn_.freq != block->sampleRate || audioIn_.channels != block->channels) {
        audioIn_.freq = block->sampleRate;
        audioIn_.channels = block->channels;
        SDL_SetAudioStreamFormat(audioOut_, &audioIn_, nullptr);  // SDL resamples for us
    }
    SDL_PutAudioStreamData(audioOut_, block->samples.data(), int(block->samples.size() * sizeof(float)));
    audioEnd_ = end;
}

double Player::audioQueuedSeconds() const {
    return std::max(0, SDL_GetAudioStreamQueued(audioOut_)) /
        (double(audioIn_.freq) * audioIn_.channels * sizeof(float));
}

// ------------------------------------------------------------------ UI thread

bool Player::readyToStart() const {
    bool v = !video_ || !pictures_.empty() || video_.finished;
    bool a = !audio_ || (audioSerial_ == serial_ && audioQueuedSeconds() > 0) || audio_.finished;
    return !seekPending_ && v && a;
}

std::optional<Picture> Player::update() {
    Uint64 now = SDL_GetTicksNS();
    double dt = (now - lastTick_) / 1e9;
    lastTick_ = now;

    std::optional<Picture> result;
    bool started = false;
    {
        std::lock_guard lock(m_);
        if (buffering_ && readyToStart()) {
            buffering_ = false;
            started = true;
            // Show the new picture straight away, even while paused.
            if (!pictures_.empty()) {
                result = std::move(pictures_.front());
                pictures_.pop_front();
            }
        }
        else if (!buffering_ && !paused_) {
            // Ears notice glitches that eyes forgive, so audio is the master clock.
            // It advances in small jumps; run on the system timer and steer
            // towards it to keep the picture smooth.
            bool haveAudio = audio_ && audioSerial_ == serial_ && !(audio_.finished && audioQueuedSeconds() <= 0);
            if (haveAudio) {
                double error = audioEnd_ - audioQueuedSeconds() - (clock_ + dt);
                clock_ += dt + (std::abs(error) > 0.1 ? error : error * 0.05);
            }
            else if (!pictures_.empty()) {  // empty = waiting for the decoder, or the end
                clock_ += dt;
            }
        }
        // Take every picture that is due and keep the newest: late ones are dropped.
        while (!buffering_ && !pictures_.empty() && *pictures_.front().pts <= clock_) {
            result = std::move(pictures_.front());
            pictures_.pop_front();
        }
    }
    cv_.notify_all();
    if (started) applyAudioPause();
    if (result && hardware_ != result->hardware) {  // the first picture, or FFmpeg changed its mind
        hardware_ = result->hardware;
        logInfo("player", "Video: " + videoInfo());
    }
    return result;
}

std::string Player::videoInfo() const {
    if (!video_) return "";
    const StreamInfo& i = video_.info;
    return i.codec + ", " + std::to_string(i.width) + "x" + std::to_string(i.height) + ", " +
        (!hardware_ ? "starting" : *hardware_ ? "graphics chip" : "CPU");
}

std::string Player::audioInfo() const {
    if (!audio_) return "";
    const StreamInfo& i = audio_.info;
    return i.codec + ", " + std::to_string(i.sampleRate) + " Hz, " + std::to_string(i.channels) +
        (i.channels == 1 ? " channel" : " channels");
}

void Player::seek(double seconds) {
    double limit = duration_ > 0 ? duration_ : 1e9;
    {
        std::lock_guard lock(m_);
        ++serial_;
        seekTarget_ = std::clamp(seconds, 0.0, limit);
        seekPending_ = true;
        clock_ = seekTarget_;
        pictures_.clear();
        video_.packets.clear();
        audio_.packets.clear();
        video_.finished = audio_.finished = false;
    }
    buffering_ = true;
    applyAudioPause();
    cv_.notify_all();
}

void Player::setPaused(bool p) {
    paused_ = p;
    applyAudioPause();
}

void Player::applyAudioPause() {
    if (!audioOut_) return;
    if (paused_ || buffering_) SDL_PauseAudioStreamDevice(audioOut_);
    else SDL_ResumeAudioStreamDevice(audioOut_);
}

void Player::setVolume(float gain) {
    if (audioOut_) SDL_SetAudioStreamGain(audioOut_, gain);
}

bool Player::ended() {
    std::lock_guard lock(m_);
    if (buffering_) return false;
    bool v = !video_ || (video_.finished && pictures_.empty());
    bool a = !audio_ || (audio_.finished && (audioSerial_ != serial_ || audioQueuedSeconds() <= 0));
    return v && a;
}
