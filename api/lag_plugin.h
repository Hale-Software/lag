// The contract between the player and its plugins.
//
// The player includes only this header, never FFmpeg's. A plugin includes this
// header plus whatever library it wraps, and translates between the two.
//
// Change anything here -> raise kPluginApiVersion and rebuild everything.
#pragma once

#include "lag_log.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

constexpr int kPluginApiVersion = 7;

// ------------------------------------------------------------------ data types
// All times are in seconds from the start of the file.

enum class MediaType { Video, Audio };

struct StreamInfo {
    int id = -1;
    MediaType type = MediaType::Video;
    bool preferred = false;           // the demuxer's pick when there are several
    std::string codec;                // FFmpeg's names: "h264", "aac", "pcm_s16le"
    std::vector<uint8_t> extraData;   // codec setup data stored in the file header
    uint32_t codecTag = 0;
    int bitsPerSample = 0, blockAlign = 0;
    int64_t bitRate = 0;
    // video
    int width = 0, height = 0;
    double frameDuration = 0.04;
    float displayAspect = 0;
    double rotation = 0;              // clockwise degrees
    // audio
    int sampleRate = 0, channels = 0;
};

struct Packet {                       // compressed data
    int streamId = -1;
    std::vector<uint8_t> data;
    std::optional<double> pts, dts;   // when to show it / when to decode it
    bool keyframe = false;
};

enum class ColorMatrix { Unspecified, Bt601, Bt709, Bt2020 };

struct Picture {                      // decoded video, planar YUV 4:2:0, 8 bits
    int width = 0, height = 0;
    const uint8_t* plane[3] = {};
    int stride[3] = {};
    ColorMatrix matrix = ColorMatrix::Unspecified;
    bool fullRange = false;
    bool hardware = false;            // decoded by the graphics chip, not the CPU
    std::optional<double> pts;
    std::shared_ptr<void> owner;      // keeps the memory behind plane[] alive
};

struct AudioBlock {                   // decoded audio, interleaved float
    int sampleRate = 0, channels = 0; // 1 or 2 channels
    std::vector<float> samples;
    std::optional<double> pts;
};

// ------------------------------------------------------- what a plugin can offer

enum class ReadResult { Ok, Again, End };

class Demuxer {
public:
    virtual ~Demuxer() = default;
    virtual const std::vector<StreamInfo>& streams() const = 0;
    virtual double duration() const = 0;                      // 0 = unknown
    virtual void select(const std::vector<int>& streamIds) = 0;  // the rest may be skipped
    virtual ReadResult read(Packet& out) = 0;
    virtual bool seek(double seconds) = 0;                    // to a keyframe at or before
    virtual void interrupt() = 0;                             // called from another thread
};

template <class Output> class Decoder {
public:
    virtual ~Decoder() = default;
    virtual void send(const Packet* packet) = 0;  // null = end of file, hand over the rest
    virtual bool receive(Output& out) = 0;        // false = needs another packet
    virtual void flush() = 0;                     // forget everything (after a seek)
};
using VideoDecoder = Decoder<Picture>;
using AudioDecoder = Decoder<AudioBlock>;

// ------------------------------------------------------------------- interfaces
// The player as a user interface sees it. Call everything from the thread that
// called Interface::run().

// Things only the interface can do. It fills in the ones it supports.
struct UiActions {
    std::function<void(const std::string& pathOrUrl)> open;     // play this now
    std::function<void(const std::string& pathOrUrl)> enqueue;  // add to the playlist
    std::function<void()> next, previous, quit;
    std::function<void(bool on)> setFullscreen;
};

// Getting a newer LAG goes through these from top to bottom.
enum class UpdateStage {
    Idle,         // not asked yet, or cancelled
    Checking,
    UpToDate,
    Available,    // ask the user, then downloadUpdate()
    Downloading,
    Ready,        // installUpdate(), then return from run()
    Failed,
};

struct UpdateStatus {
    UpdateStage stage = UpdateStage::Idle;
    std::string version;              // the newest one, once we know
    int percent = 0;                  // while downloading
    std::string error;                // after failing
};

class PlayerControl {
public:
    // The interface calls this at the start of run(), and with {} before it returns.
    virtual void setActions(UiActions actions) = 0;
    virtual const UiActions& actions() const = 0;

    virtual std::string media() const = 0;      // path of the open file, or empty
    virtual std::string videoInfo() const = 0;  // "h264, 1920x1080, graphics chip", or empty
    virtual std::string audioInfo() const = 0;  // "aac, 48000 Hz, 2 channels", or empty
    virtual bool open(const std::string& pathOrUrl, std::string& error) = 0;  // starts playing
    virtual void close() = 0;
    virtual bool hasMedia() const = 0;

    // Call often (every few ms), even while the window is hidden: this drives the
    // clock. Returns a picture whenever the one on screen should be replaced.
    virtual std::optional<Picture> update() = 0;

    virtual void setPaused(bool paused) = 0;
    virtual bool paused() const = 0;
    virtual bool ended() = 0;                   // reached the end of the file
    virtual void seek(double seconds) = 0;
    virtual double position() const = 0;
    virtual double duration() const = 0;        // 0 = unknown
    virtual float displayAspect() const = 0;    // 0 = no video
    virtual double rotation() const = 0;        // clockwise degrees

    virtual void setVolume(float volume) = 0;   // 1 = normal; kept between files
    virtual float volume() const = 0;
    virtual void setMuted(bool muted) = 0;
    virtual bool muted() const = 0;

    // The first three return at once; watch updateStatus() to see how it goes.
    virtual void checkForUpdate() = 0;
    virtual void downloadUpdate() = 0;
    virtual void cancelUpdate() = 0;
    virtual void installUpdate() = 0;           // LAG restarts after run() returns
    virtual UpdateStatus updateStatus() const = 0;

protected:
    ~PlayerControl() = default;
};

struct LaunchInfo {
    std::string pluginFolder;         // where this plugin lives (UTF-8)
    // from the command line:
    std::vector<std::string> files;
    bool fullscreen = false;
    bool loop = false;                // start again after the last file
    bool playAndExit = false;         // close after the last file
};

class Interface {
public:
    virtual ~Interface() = default;
    virtual int run(PlayerControl& player, const LaunchInfo& info) = 0;  // returns when the user quits
};

// A second way to control the player, running next to the interface: a console, a
// web page, media keys...
class Controller {
public:
    virtual ~Controller() = default;
    // Called every few ms on the interface's thread. Collect input on your own
    // thread if you must wait for it, but only touch `player` in here.
    virtual void poll(PlayerControl& player) = 0;
};

// ---------------------------------------------------------------- registration
// A factory returns null for "not something I can handle". The player then tries
// the plugin with the next highest score. Never let an exception out of a plugin.

using OpenDemuxer = std::unique_ptr<Demuxer>(*)(const std::string& pathOrUrl);
using OpenVideoDecoder = std::unique_ptr<VideoDecoder>(*)(const StreamInfo&);
using OpenAudioDecoder = std::unique_ptr<AudioDecoder>(*)(const StreamInfo&);
using OpenInterface = std::unique_ptr<Interface>(*)();
using OpenController = std::unique_ptr<Controller>(*)();

class PluginRegistry {
public:
    virtual void addDemuxer(const char* name, int score, OpenDemuxer open) = 0;
    virtual void addVideoDecoder(const char* name, int score, OpenVideoDecoder open) = 0;
    virtual void addAudioDecoder(const char* name, int score, OpenAudioDecoder open) = 0;
    virtual void addInterface(const char* name, int score, OpenInterface open) = 0;
    virtual void addController(const char* name, OpenController open) = 0;
    virtual Log& log() = 0;

protected:
    ~PluginRegistry() = default;
};

#ifdef _WIN32
#define LAG_EXPORT extern "C" __declspec(dllexport)
#else
#define LAG_EXPORT extern "C" __attribute__((visibility("default")))
#endif

// Use once per plugin:  LAG_PLUGIN(registry) { registry.addDemuxer(...); }
#define LAG_PLUGIN(registry)                                              \
    LAG_EXPORT int lag_plugin_version() { return kPluginApiVersion; }     \
    static void lagRegisterAll(PluginRegistry& registry);                 \
    LAG_EXPORT void lag_plugin_register(PluginRegistry& registry) {       \
        theLog = &registry.log();                                         \
        lagRegisterAll(registry);                                         \
    }                                                                     \
    static void lagRegisterAll(PluginRegistry& registry)
