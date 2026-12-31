// A complete plugin with no outside libraries: reads .wav files and decodes the
// raw samples inside. Start from this one when writing your own.
#include "lagplayer_plugin.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace {
    // WAV stores numbers lowest byte first.
    uint32_t le(const uint8_t* p, int bytes) {
        uint32_t v = 0;
        for (int i = 0; i < bytes; ++i) v |= uint32_t(p[i]) << (8 * i);
        return v;
    }

    class WavDemuxer final : public Demuxer {
    public:
        bool open(const std::string& path) {
            file_.open(std::filesystem::path(std::u8string(path.begin(), path.end())), std::ios::binary);
            uint8_t h[12];
            if (!get(h, 12) || std::memcmp(h, "RIFF", 4) || std::memcmp(h + 8, "WAVE", 4)) return false;

            // The file is a list of chunks: 4-letter name, 4-byte size, contents.
            StreamInfo s;
            while (get(h, 8)) {
                uint32_t size = le(h + 4, 4);
                if (!std::memcmp(h, "fmt ", 4)) {
                    uint8_t f[40] = {};
                    if (size < 16 || !get(f, std::min<uint32_t>(size, 40))) return false;
                    uint32_t format = le(f, 2);
                    if (format == 0xFFFE) format = le(f + 24, 2);  // "extensible": real format is further in
                    s.channels = int(le(f + 2, 2));
                    s.sampleRate = int(le(f + 4, 4));
                    s.blockAlign = int(le(f + 12, 2));
                    s.bitsPerSample = int(le(f + 14, 2));
                    if (format == 1 && s.bitsPerSample == 16) s.codec = "pcm_s16le";
                    else if (format == 1 && s.bitsPerSample == 24) s.codec = "pcm_s24le";
                    else if (format == 3 && s.bitsPerSample == 32) s.codec = "pcm_f32le";
                    else return false;  // compressed or unusual: let another plugin try
                    if (s.sampleRate <= 0 || s.channels < 1 || s.channels > 2 ||
                        s.blockAlign != s.channels * s.bitsPerSample / 8)
                        return false;
                    if (size > 40) file_.seekg(size - 40, std::ios::cur);
                    if (size & 1) file_.seekg(1, std::ios::cur);
                }
                else if (!std::memcmp(h, "data", 4)) {
                    if (s.codec.empty()) return false;
                    dataStart_ = file_.tellg();
                    file_.seekg(0, std::ios::end);
                    dataSize_ = std::min<int64_t>(size, int64_t(file_.tellg()) - dataStart_);
                    dataSize_ -= dataSize_ % s.blockAlign;
                    file_.seekg(dataStart_);
                    s.id = 0;
                    s.type = MediaType::Audio;
                    s.preferred = true;
                    streams_.push_back(s);
                    return dataSize_ > 0;
                }
                else {
                    file_.seekg(int64_t(size) + (size & 1), std::ios::cur);  // chunks are padded to even sizes
                }
            }
            return false;
        }

        const std::vector<StreamInfo>& streams() const override { return streams_; }
        double duration() const override { return seconds(dataSize_); }
        void select(const std::vector<int>&) override {}
        void interrupt() override {}

        ReadResult read(Packet& out) override {
            const StreamInfo& s = streams_[0];
            int64_t want = std::min<int64_t>(int64_t(s.blockAlign) * 1024, dataSize_ - position_);
            if (want <= 0) return ReadResult::End;
            out.data.resize(size_t(want));
            if (!get(out.data.data(), size_t(want))) return ReadResult::End;
            out.streamId = 0;
            out.keyframe = true;
            out.pts = out.dts = seconds(position_);
            position_ += want;
            return ReadResult::Ok;
        }

        bool seek(double t) override {
            const StreamInfo& s = streams_[0];
            position_ = std::min<int64_t>(int64_t(t * s.sampleRate) * s.blockAlign, dataSize_);
            file_.clear();
            return bool(file_.seekg(dataStart_ + position_));
        }

    private:
        bool get(uint8_t* p, size_t n) { return bool(file_.read(reinterpret_cast<char*>(p), std::streamsize(n))); }
        double seconds(int64_t bytes) const {
            return double(bytes / streams_[0].blockAlign) / streams_[0].sampleRate;
        }

        std::ifstream file_;
        std::vector<StreamInfo> streams_;
        int64_t dataStart_ = 0, dataSize_ = 0, position_ = 0;
    };

    class PcmDecoder final : public AudioDecoder {
    public:
        bool open(const StreamInfo& s) {
            if (s.codec == "pcm_s16le") bytes_ = 2;
            else if (s.codec == "pcm_s24le") bytes_ = 3;
            else if (s.codec == "pcm_f32le") bytes_ = 4;
            else return false;
            rate_ = s.sampleRate;
            channels_ = s.channels;
            return rate_ > 0 && (channels_ == 1 || channels_ == 2);
        }

        void send(const Packet* p) override {
            ready_ = p != nullptr;
            if (!p) return;
            block_ = AudioBlock{ rate_, channels_, std::vector<float>(p->data.size() / bytes_), p->pts };
            const uint8_t* in = p->data.data();
            for (float& out : block_.samples) {
                uint32_t v = le(in, bytes_);
                if (bytes_ == 4) std::memcpy(&out, &v, 4);
                else out = float(int32_t(v << (32 - 8 * bytes_)) / 2147483648.0);  // scale to -1..1
                in += bytes_;
            }
        }
        bool receive(AudioBlock& out) override {
            if (!ready_) return false;
            ready_ = false;
            out = std::move(block_);
            return true;
        }
        void flush() override { ready_ = false; }

    private:
        int bytes_ = 0, rate_ = 0, channels_ = 0;
        bool ready_ = false;
        AudioBlock block_;
    };

    template <class Base, class T, class Arg> std::unique_ptr<Base> tryOpen(const Arg& arg) {
        auto p = std::make_unique<T>();
        if (!p->open(arg)) return nullptr;
        return p;
    }
}  // namespace

LAGPLAYER_PLUGIN(registry) {
    registry.addDemuxer("wav", 100, tryOpen<Demuxer, WavDemuxer, std::string>);
    registry.addAudioDecoder("pcm", 100, tryOpen<AudioDecoder, PcmDecoder, StreamInfo>);
}
