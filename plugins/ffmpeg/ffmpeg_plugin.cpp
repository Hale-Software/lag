// The only file in the project that knows FFmpeg exists.
#define _CRT_SECURE_NO_WARNINGS  // allow getenv() in Visual Studio
#include "lag_plugin.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/display.h>
#include <libavutil/hwcontext.h>
#include <libavutil/log.h>
#include <libavutil/pixdesc.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace {
    struct AvDeleter {
        void operator()(AVPacket* p) const { av_packet_free(&p); }
        void operator()(AVFrame* p) const { av_frame_free(&p); }
        void operator()(AVCodecContext* p) const { avcodec_free_context(&p); }
        void operator()(AVCodecParameters* p) const { avcodec_parameters_free(&p); }
        void operator()(AVFormatContext* p) const { avformat_close_input(&p); }
        void operator()(SwrContext* p) const { swr_free(&p); }
        void operator()(SwsContext* p) const { sws_freeContext(p); }
    };
    template <class T> using AvPtr = std::unique_ptr<T, AvDeleter>;

    std::string errorText(int error) {
        char text[AV_ERROR_MAX_STRING_SIZE] = {};
        av_strerror(error, text, sizeof text);
        return text;
    }

    // Receives everything FFmpeg has to say, from any of its threads.
    void onFFmpegLog(void* object, int level, const char* format, va_list args) {
        level &= 0xff;  // the bits above hold a color
        if (level > AV_LOG_VERBOSE) return;
        char text[1024];
        int prefix = 0;  // we write our own: FFmpeg's has a memory address in it
        av_log_format_line2(object, level, format, args, text, sizeof text, &prefix);

        // Some messages arrive in pieces. Only the last one ends with a line break.
        thread_local std::string line;
        if (line.empty() && object)
            if (const AVClass* c = *static_cast<AVClass**>(object)) line = std::string(c->item_name(object)) + ": ";
        line += text;
        if (!line.ends_with('\n') && line.size() < 4000) return;
        theLog->write(level <= AV_LOG_ERROR ? LogLevel::Error
            : level <= AV_LOG_WARNING ? LogLevel::Warning
            : level <= AV_LOG_INFO ? LogLevel::Info
            : LogLevel::Debug, "ffmpeg", line);
        line.clear();
    }

    // Decoders count time in microseconds; the API uses seconds.
    int64_t toUs(std::optional<double> s) { return s ? int64_t(std::llround(*s * 1e6)) : AV_NOPTS_VALUE; }
    std::optional<double> fromUs(int64_t t) {
        return t == AV_NOPTS_VALUE ? std::nullopt : std::optional<double>(t / 1e6);
    }

    // --------------------------------------------------------------------- demuxer

    class FFmpegDemuxer final : public Demuxer {
    public:
        bool open(const std::string& path) {
            AVFormatContext* raw = avformat_alloc_context();
            if (!raw) return false;
            raw->interrupt_callback = { [](void* self) -> int { return static_cast<FFmpegDemuxer*>(self)->abort_; }, this };
            if (const int err = avformat_open_input(&raw, path.c_str(), nullptr, nullptr); err < 0) {
                logWarning("ffmpeg", "Can't open " + path + ": " + errorText(err));
                return false;
            }
            format_.reset(raw);
            if (const int err = avformat_find_stream_info(raw, nullptr); err < 0) {
                logWarning("ffmpeg", "Can't read the streams: " + errorText(err));
                return false;
            }
            if (raw->start_time != AV_NOPTS_VALUE) start_ = raw->start_time / double(AV_TIME_BASE);

            int bestVideo = av_find_best_stream(raw, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
            int bestAudio = av_find_best_stream(raw, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
            for (int i = 0; i < int(raw->nb_streams); ++i) addStream(raw->streams[i], i == bestVideo || i == bestAudio);
            return !streams_.empty();
        }

        const std::vector<StreamInfo>& streams() const override { return streams_; }
        double duration() const override { return format_->duration > 0 ? format_->duration / double(AV_TIME_BASE) : 0; }

        void select(const std::vector<int>& ids) override {
            for (int i = 0; i < int(format_->nb_streams); ++i)
                format_->streams[i]->discard =
                std::find(ids.begin(), ids.end(), i) == ids.end() ? AVDISCARD_ALL : AVDISCARD_DEFAULT;
        }

        ReadResult read(Packet& out) override {
            av_packet_unref(packet_.get());
            int err = av_read_frame(format_.get(), packet_.get());
            if (err == AVERROR(EAGAIN)) return ReadResult::Again;
            if (err < 0) {
                if (err != AVERROR_EOF && !abort_) logError("ffmpeg", "Reading stopped: " + errorText(err));
                return ReadResult::End;
            }
            const double unit = av_q2d(format_->streams[packet_->stream_index]->time_base);
            auto seconds = [&](int64_t t) {
                return t == AV_NOPTS_VALUE ? std::nullopt : std::optional<double>(t * unit - start_);
                };
            out.streamId = packet_->stream_index;
            out.data.assign(packet_->data, packet_->data + packet_->size);
            out.pts = seconds(packet_->pts);
            out.dts = seconds(packet_->dts);
            out.keyframe = packet_->flags & AV_PKT_FLAG_KEY;
            return ReadResult::Ok;
        }

        bool seek(double s) override {
            return av_seek_frame(format_.get(), -1, int64_t((s + start_) * AV_TIME_BASE), AVSEEK_FLAG_BACKWARD) >= 0;
        }
        void interrupt() override { abort_ = true; }

    private:
        void addStream(AVStream* st, bool preferred) {
            const AVCodecParameters* p = st->codecpar;
            const bool video = p->codec_type == AVMEDIA_TYPE_VIDEO;
            if (!video && p->codec_type != AVMEDIA_TYPE_AUDIO) return;
            if (st->disposition & AV_DISPOSITION_ATTACHED_PIC) return;  // album art, not a video
            StreamInfo s;
            s.id = st->index;
            s.type = video ? MediaType::Video : MediaType::Audio;
            s.preferred = preferred;
            s.codec = avcodec_get_name(p->codec_id);
            if (p->extradata_size > 0) s.extraData.assign(p->extradata, p->extradata + p->extradata_size);
            s.codecTag = p->codec_tag;
            s.bitsPerSample = p->bits_per_coded_sample;
            s.blockAlign = p->block_align;
            s.bitRate = p->bit_rate;
            s.sampleRate = p->sample_rate;
            s.channels = p->ch_layout.nb_channels;
            if (video) {
                s.width = p->width;
                s.height = p->height;
                AVRational fps = av_guess_frame_rate(format_.get(), st, nullptr);
                if (fps.num > 0 && fps.den > 0) s.frameDuration = double(fps.den) / fps.num;
                AVRational sar = av_guess_sample_aspect_ratio(format_.get(), st, nullptr);
                double pixelAspect = sar.num > 0 && sar.den > 0 ? av_q2d(sar) : 1.0;
                s.displayAspect = float(p->width * pixelAspect / std::max(1, p->height));
                // Phones record sideways and store a rotation next to the video.
                for (int i = 0; i < p->nb_coded_side_data; ++i) {
                    const AVPacketSideData& sd = p->coded_side_data[i];
                    if (sd.type != AV_PKT_DATA_DISPLAYMATRIX) continue;
                    double ccw = av_display_rotation_get(reinterpret_cast<const int32_t*>(sd.data));
                    if (!std::isnan(ccw)) s.rotation = -ccw;
                }
            }
            streams_.push_back(std::move(s));
        }

        std::atomic<bool> abort_{ false };
        AvPtr<AVFormatContext> format_;
        AvPtr<AVPacket> packet_{ av_packet_alloc() };
        std::vector<StreamInfo> streams_;
        double start_ = 0;
    };

    // -------------------------------------------------------------------- decoders

    // What the audio and video decoders share.
    class Codec {
    public:
        bool open(const StreamInfo& s) {
            const AVCodecDescriptor* desc = avcodec_descriptor_get_by_name(s.codec.c_str());
            const AVCodec* codec = desc ? avcodec_find_decoder(desc->id) : nullptr;
            if (!codec) return false;
            AvPtr<AVCodecParameters> p(avcodec_parameters_alloc());
            p->codec_type = codec->type;
            p->codec_id = codec->id;
            p->codec_tag = s.codecTag;
            p->bits_per_coded_sample = s.bitsPerSample;
            p->block_align = s.blockAlign;
            p->bit_rate = s.bitRate;
            p->width = s.width;
            p->height = s.height;
            p->sample_rate = s.sampleRate;
            if (s.channels > 0) av_channel_layout_default(&p->ch_layout, s.channels);
            if (!s.extraData.empty()) {
                p->extradata = static_cast<uint8_t*>(av_mallocz(s.extraData.size() + AV_INPUT_BUFFER_PADDING_SIZE));
                if (!p->extradata) return false;
                std::memcpy(p->extradata, s.extraData.data(), s.extraData.size());
                p->extradata_size = int(s.extraData.size());
            }
            context_.reset(avcodec_alloc_context3(codec));
            if (avcodec_parameters_to_context(context_.get(), p.get()) < 0) return false;
            context_->pkt_timebase = { 1, 1000000 };
            context_->thread_count = 0;  // one decoding thread per CPU core
            if (codec->type == AVMEDIA_TYPE_VIDEO) enableHardware(codec);
            const int err = avcodec_open2(context_.get(), codec, nullptr);
            if (err < 0) logWarning("ffmpeg", "Can't start the " + s.codec + " decoder: " + errorText(err));
            return err >= 0;
        }

        // Errors are ignored: a damaged packet should not stop playback.
        void send(const Packet* in) {
            if (!in) {
                avcodec_send_packet(context_.get(), nullptr);
                return;
            }
            AvPtr<AVPacket> p(av_packet_alloc());
            if (in->data.empty() || av_new_packet(p.get(), int(in->data.size())) < 0) return;
            std::memcpy(p->data, in->data.data(), in->data.size());
            p->pts = toUs(in->pts);
            p->dts = toUs(in->dts);
            if (in->keyframe) p->flags |= AV_PKT_FLAG_KEY;
            avcodec_send_packet(context_.get(), p.get());
        }
        AvPtr<AVFrame> receive() {
            AvPtr<AVFrame> f(av_frame_alloc());
            if (avcodec_receive_frame(context_.get(), f.get()) < 0) f.reset();
            return f;
        }
        void flush() { avcodec_flush_buffers(context_.get()); }

    private:
        // Gives FFmpeg a graphics device to decode on. It uses it when the chip can
        // handle this video, and quietly decodes on the CPU when it cannot.
        // Set the environment variable LAG_SOFTWARE=1 to always use the CPU.
        void enableHardware(const AVCodec* codec) {
#ifdef _WIN32
            constexpr AVHWDeviceType type = AV_HWDEVICE_TYPE_D3D11VA;
#else
            constexpr AVHWDeviceType type = AV_HWDEVICE_TYPE_VAAPI;
#endif
            if (std::getenv("LAG_SOFTWARE")) return;
            for (int i = 0; const AVCodecHWConfig * c = avcodec_get_hw_config(codec, i); ++i) {
                if (c->device_type != type || !(c->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX)) continue;
                // On failure hw_device_ctx stays null, which means "use the CPU".
                const int err = av_hwdevice_ctx_create(&context_->hw_device_ctx, type, nullptr, nullptr, 0);
                if (err < 0) logInfo("ffmpeg", "No graphics chip to decode on: " + errorText(err));
                return;
            }
        }

        AvPtr<AVCodecContext> context_;
    };

    class FFmpegVideoDecoder final : public VideoDecoder {
    public:
        bool open(const StreamInfo& s) { return codec_.open(s); }
        void send(const Packet* p) override { codec_.send(p); }
        void flush() override { codec_.flush(); }

        bool receive(Picture& out) override {
            while (AvPtr<AVFrame> f = codec_.receive()) {
                out.hardware = f->hw_frames_ctx != nullptr;
                if (out.hardware && !(f = download(std::move(f)))) continue;
                if (f->format != AV_PIX_FMT_YUV420P && !(f = convert(std::move(f)))) continue;
                out.width = f->width;
                out.height = f->height;
                for (int i = 0; i < 3; ++i) {
                    out.plane[i] = f->data[i];
                    out.stride[i] = f->linesize[i];
                }
                out.fullRange = f->color_range == AVCOL_RANGE_JPEG;
                out.matrix = f->colorspace == AVCOL_SPC_UNSPECIFIED ? ColorMatrix::Unspecified
                    : f->colorspace == AVCOL_SPC_BT709 ? ColorMatrix::Bt709
                    : f->colorspace == AVCOL_SPC_BT2020_NCL ? ColorMatrix::Bt2020
                    : ColorMatrix::Bt601;
                out.pts = fromUs(f->best_effort_timestamp);
                out.owner = std::shared_ptr<AVFrame>(f.release(), AvDeleter{});
                return true;
            }
            return false;
        }

    private:
        // Copies a frame from graphics memory to normal memory. It arrives as NV12
        // (or P010 for 10-bit video), which convert() then turns into YUV420P.
        AvPtr<AVFrame> download(AvPtr<AVFrame> in) {
            AvPtr<AVFrame> out(av_frame_alloc());
            if (av_hwframe_transfer_data(out.get(), in.get(), 0) < 0 || av_frame_copy_props(out.get(), in.get()) < 0)
                out.reset();
            return out;
        }

        AvPtr<AVFrame> convert(AvPtr<AVFrame> in) {
            AvPtr<AVFrame> out(av_frame_alloc());
            av_frame_copy_props(out.get(), in.get());
            out->format = AV_PIX_FMT_YUV420P;
            out->width = in->width;
            out->height = in->height;
            out->color_range = AVCOL_RANGE_MPEG;
            const AVPixFmtDescriptor* d = av_pix_fmt_desc_get(AVPixelFormat(in->format));
            if (d && (d->flags & AV_PIX_FMT_FLAG_RGB)) out->colorspace = AVCOL_SPC_SMPTE170M;
            sws_.reset(sws_getCachedContext(sws_.release(), in->width, in->height, AVPixelFormat(in->format), out->width,
                out->height, AV_PIX_FMT_YUV420P, SWS_BILINEAR, nullptr, nullptr, nullptr));
            if (!sws_ || av_frame_get_buffer(out.get(), 0) < 0 || sws_scale_frame(sws_.get(), out.get(), in.get()) < 0)
                out.reset();
            return out;
        }

        Codec codec_;
        AvPtr<SwsContext> sws_;
    };

    class FFmpegAudioDecoder final : public AudioDecoder {
    public:
        bool open(const StreamInfo& s) { return codec_.open(s); }
        void send(const Packet* p) override { codec_.send(p); }
        void flush() override {
            codec_.flush();
            swr_.reset();
        }

        // Any layout and sample format in, stereo float out. The sample rate is kept.
        bool receive(AudioBlock& out) override {
            while (AvPtr<AVFrame> f = codec_.receive()) {
                if (!prepare(*f)) continue;
                out.sampleRate = f->sample_rate;
                out.channels = 2;
                out.pts = fromUs(f->best_effort_timestamp);
                out.samples.resize(size_t(std::max(0, swr_get_out_samples(swr_.get(), f->nb_samples))) * 2);
                uint8_t* dst = reinterpret_cast<uint8_t*>(out.samples.data());
                int n = swr_convert(swr_.get(), &dst, int(out.samples.size() / 2),
                    const_cast<const uint8_t**>(f->extended_data), f->nb_samples);
                if (n <= 0) continue;
                out.samples.resize(size_t(n) * 2);
                return true;
            }
            return false;
        }

    private:
        bool prepare(AVFrame& f) {
            const int channels = f.ch_layout.nb_channels;
            if (swr_ && rate_ == f.sample_rate && format_ == f.format && channels_ == channels) return true;
            if (f.ch_layout.order == AV_CHANNEL_ORDER_UNSPEC) {
                av_channel_layout_uninit(&f.ch_layout);
                av_channel_layout_default(&f.ch_layout, channels);
            }
            AVChannelLayout stereo{};
            av_channel_layout_default(&stereo, 2);
            SwrContext* raw = nullptr;
            swr_alloc_set_opts2(&raw, &stereo, AV_SAMPLE_FMT_FLT, f.sample_rate, &f.ch_layout, AVSampleFormat(f.format),
                f.sample_rate, 0, nullptr);
            swr_.reset(raw);
            if (!raw || swr_init(raw) < 0) {
                swr_.reset();
                return false;
            }
            rate_ = f.sample_rate;
            format_ = f.format;
            channels_ = channels;
            return true;
        }

        Codec codec_;
        AvPtr<SwrContext> swr_;
        int rate_ = 0, format_ = -1, channels_ = 0;
    };

    template <class Base, class T, class Arg> std::unique_ptr<Base> tryOpen(const Arg& arg) {
        auto p = std::make_unique<T>();
        if (!p->open(arg)) return nullptr;
        return p;
    }
}  // namespace

// Low scores: FFmpeg opens nearly everything, so let specialists go first.
LAG_PLUGIN(registry) {
    av_log_set_callback(onFFmpegLog);
    registry.addDemuxer("ffmpeg", 10, tryOpen<Demuxer, FFmpegDemuxer, std::string>);
    registry.addVideoDecoder("ffmpeg", 10, tryOpen<VideoDecoder, FFmpegVideoDecoder, StreamInfo>);
    registry.addAudioDecoder("ffmpeg", 10, tryOpen<AudioDecoder, FFmpegAudioDecoder, StreamInfo>);
}
