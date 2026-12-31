// Finds plugins on disk and picks the right one for each job.
#pragma once

#include "lagplayer_plugin.h"

#include <filesystem>

class Plugins final : public PluginRegistry {
public:
    // Loads every plugins/<name>/<name>_plugin.dll (.so on Linux).
    void loadFolder(const std::filesystem::path& folder);
    bool canPlay() const { return !demuxers_.empty(); }

    // Each tries candidates from the highest score down; null if all decline.
    std::unique_ptr<Demuxer> openDemuxer(const std::string& pathOrUrl) const;
    std::unique_ptr<VideoDecoder> openVideoDecoder(const StreamInfo& info) const;
    std::unique_ptr<AudioDecoder> openAudioDecoder(const StreamInfo& info) const;

    // Runs the interface called `name`, or the highest scoring one if empty.
    int runInterface(const std::string& name, PlayerControl& player, std::vector<std::string> files) const;

    void addDemuxer(const char* name, int score, OpenDemuxer open) override;
    void addVideoDecoder(const char* name, int score, OpenVideoDecoder open) override;
    void addAudioDecoder(const char* name, int score, OpenAudioDecoder open) override;
    void addInterface(const char* name, int score, OpenInterface open) override;

private:
    template <class Open> struct Entry {
        std::string name;
        int score;
        Open open;
        std::string folder;  // of the plugin that added it
    };
    template <class Open> static void insert(std::vector<Entry<Open>>& list, Entry<Open> entry);
    template <class Open, class Arg>
    static auto firstMatch(const std::vector<Entry<Open>>& list, const char* kind, const Arg& arg);

    std::vector<Entry<OpenDemuxer>> demuxers_;
    std::vector<Entry<OpenVideoDecoder>> video_;
    std::vector<Entry<OpenAudioDecoder>> audio_;
    std::vector<Entry<OpenInterface>> interfaces_;
    std::string loadingFolder_;
};
