#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

constexpr int kPluginApiVersion = 1;

// Data types -------------------------------------------
// All times are in seconds from the start of the file.

enum class MediaType { Video, Audio };

struct StreamInfo {
	int id = -1;							// Unique stream ID, assigned by the demuxer.
	MediaType type = MediaType::Video;		// Video or audio.
	bool preferred = false;					// The demuxer's pick when there are several.
	std::string codec;						// FFmpeg's codec name, e.g. "h264", "aac", etc.
	std::vector<uint8_t> extraData;			// Codec setup data stored in the file header, e.g. SPS/PPS for H.264, or AudioSpecificConfig for AAC.
	uint32_t codecTag = 0;					// Codec tag from the file header, e.g. 'avc1' for H.264, 'mp4a' for AAC, etc.
	int bitsPerSample = 0;					// Audio only: bits per sample, e.g. 16 for PCM16.
	int blockAlign = 0;						// Audio only: block alignment in bytes, e.g. 4 for PCM16 stereo.
	int64_t bitRate = 0;					// Bit rate in bits per second, or 0 if unknown.

	// Video specific
	int width = 0;							// Width in pixels.
	int height = 0;							// Height in pixels.
	double frameDuration = 0.04;			// Duration of a single frame in seconds, e.g. 0.04 for 25 fps.
	float displayAspect = 0;				// Display aspect ratio, e.g. 1.77778 for 16:9. 0 means unknown.
	double rotation = 0;					// Clockwise rotation in degrees, e.g. 90, 180, 270. 0 means no rotation.

	// Audio specific
	int sampleRate = 0;						// Sample rate in Hz, e.g. 44100.
	int channels = 0;						// Number of audio channels, e.g. 2 for stereo.
};

struct Packet {								// Compressed data packet, e.g. a video frame or an audio frame.
	int streamId = -1;						// The stream this packet belongs to.
	std::vector<uint8_t> data;				// Compressed data.
	std::optional<double> pts;				// Presentation timestamp in seconds.
	std::optional<double> dts;				// Decoding timestamp in seconds.
	bool keyframe = false;					// True if this packet is a keyframe (video) or a sync frame (audio).
};

enum class ColorMatrix {
	Unspecified,
	Bt601,
	Bt709,
	Bt2020
};

struct Picture {							// Uncompressed video frame in YUV format.
	int width = 0;							// Width in pixels.
	int height = 0;							// Height in pixels.
	const uint8_t* plane[3] = {};			// Pointers to the Y, U, and V planes.
	int stride[3] = {};						// Strides (in bytes) for the Y, U, and V planes.
	ColorMatrix matrix = ColorMatrix::Unspecified; // Color matrix, e.g. BT.601, BT.709, BT.2020.
	bool fullRange = false;					// True if the YUV values are full range (0-255), false if limited range (16-235 for Y, 16-240 for U/V).
	std::optional<double> pts;				// Presentation timestamp in seconds.
	std::shared_ptr<void> owner;			// Shared ownership of the underlying buffer, e.g. a std::shared_ptr<AVFrame> from FFmpeg.
};

struct AudioBlock {							// Uncompressed audio block in planar float format.
	int sampleRate = 0;						// Sample rate in Hz, e.g. 44100.
	int channels = 0;						// Number of audio channels, e.g. 2 for stereo.
	std::vector<float> samples;				// Interleaved samples, e.g. [L0, R0, L1, R1, ...] for stereo.
	std::optional<double>pts;				// Presentation timestamp in seconds.
};

// What a plugin can offer -------------------------------------------

enum class ReadResult {
	Ok,
	Again,
	End
};

class Demuxer {														// Abstract interface for a demuxer plugin.
public:
	virtual ~Demuxer() = default;									// Virtual destructor for proper cleanup of derived classes.
	virtual const std::vector<StreamInfo>& streams() const = 0;		// Returns the list of streams in the media file.
	virtual double duration() const = 0;							// Returns the duration of the media file in seconds, or 0 if unknown.
	virtual void select(const std::vector<int>& streamIds) = 0;		// Selects the streams to be read. If empty, all streams are selected.
	virtual ReadResult read(Packet& out) = 0;						// Reads the next packet from the selected streams. Returns ReadResult::Ok if a packet was read, ReadResult::Again if no packet is available yet, or ReadResult::End if the end of the file was reached.
	virtual bool seek(double seconds) = 0;							// Seeks to the specified time in seconds. Returns true if successful, false otherwise.
	virtual void interrupt() = 0;									// Interrupts any blocking read or seek operation. The next call to read() or seek() will return immediately with ReadResult::Again or false, respectively.
};

template <class Output> class Decoder {								// Abstract interface for a decoder plugin. Output is either Picture (video) or AudioBlock (audio).
public:
	virtual ~Decoder() = default;									// Virtual destructor for proper cleanup of derived classes.
	virtual void send(const Packet* packet) = 0;					// Sends a packet to the decoder. If packet is nullptr, it signals the end of the stream.
	virtual bool receive(Output& out) = 0;							// Receives a decoded output from the decoder. Returns true if an output was received, false if no output is available yet.
	virtual void flush() = 0;										// Flushes the decoder, discarding any buffered packets and outputs.
};
using VideoDecoder = Decoder<Picture>;								// Video decoder interface.
using AudioDecoder = Decoder<AudioBlock>;							// Audio decoder interface.

// Interfaces -------------------------------------------
// The player as a user interface sees it. Call everything from the thread that
// called Interface::run().

class PlayerControl {								// Abstract interface for controlling the player.
public:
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

protected:
	~PlayerControl() = default;
};

struct LaunchInfo {
	std::string pluginFolder;
	std::vector<std::string> files;
};

class Interface {
public:
	virtual ~Interface() = default;
	virtual int run(PlayerControl& player, const LaunchInfo& info) = 0;
};

// Registration -------------------------------------------
// A factory returns null for "not something I can handle". The player then tries
// the plugin with the next highest score. Never let an exception out of a plugin.

using OpenDemuxer = std::unique_ptr<Demuxer>(*)(const std::string& pathOrUrl);
using OpenVideoDecoder = std::unique_ptr<VideoDecoder>(*)(const StreamInfo&);
using OpenAudioDecoder = std::unique_ptr<AudioDecoder>(*)(const StreamInfo&);
using OpenInterface = std::unique_ptr<Interface>(*)();

class PluginRegistry {
public:
	virtual void addDemuxer(const char* name, int score, OpenDemuxer open) = 0;
	virtual void addVideoDecoder(const char* name, int score, OpenVideoDecoder open) = 0;
	virtual void addAudioDecoder(const char* name, int score, OpenAudioDecoder open) = 0;
	virtual void addInterface(const char* name, int score, OpenInterface open) = 0;

protected:
	~PluginRegistry() = default;
};

#ifdef _WIN32
#define LAGPLAYER_EXPORT extern "C" __declspec(dllexport)
#else
#define LAGPLAYER_EXPORT extern "C" __attribute__((visibility("default")))
#endif

// Use once per plugin:  LAGPLAYER_PLUGIN(registry) { registry.addDemuxer(...); }
#define LAGPLAYER_PLUGIN(registry)                                              \
    LAGPLAYER_EXPORT int lagplayer_plugin_version() { return kPluginApiVersion; } \
    LAGPLAYER_EXPORT void lagplayer_plugin_register(PluginRegistry& registry)
