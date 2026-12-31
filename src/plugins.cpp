#include "plugins.h"

#include <SDL3/SDL_messagebox.h>

#include <algorithm>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace {
    using VersionFn = int (*)();
    using RegisterFn = void (*)(PluginRegistry&);

    // Libraries stay loaded until the program exits, because objects made by a
    // plugin run that plugin's code.
#ifdef _WIN32
    constexpr const char* kSuffix = "_plugin.dll";
    void* openLibrary(const std::filesystem::path& p) {
        // Also look for the plugin's own DLLs (avcodec-NN.dll ...) in its folder.
        return LoadLibraryExW(p.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    }
    void* findSymbol(void* lib, const char* name) {
        return reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(lib), name));
    }
    std::string lastError() { return "Windows error " + std::to_string(GetLastError()); }
#else
    constexpr const char* kSuffix = "_plugin.so";
    void* openLibrary(const std::filesystem::path& p) { return dlopen(p.c_str(), RTLD_NOW | RTLD_LOCAL); }
    void* findSymbol(void* lib, const char* name) { return dlsym(lib, name); }
    std::string lastError() {
        const char* e = dlerror();
        return e ? e : "unknown error";
    }
#endif
}  // namespace

void Plugins::loadFolder(const std::filesystem::path& folder) {
    std::error_code ec;
    for (const auto& dir : std::filesystem::directory_iterator(folder, ec)) {
        if (!dir.is_directory(ec)) continue;
        const std::string name = dir.path().filename().string();
        const auto file = dir.path() / (name + kSuffix);
        if (!std::filesystem::exists(file, ec)) continue;

        void* lib = openLibrary(std::filesystem::absolute(file));
        if (!lib) {
            logError("plugins", name + ": cannot load (" + lastError() + ")");
            continue;
        }
        auto version = reinterpret_cast<VersionFn>(findSymbol(lib, "lag_plugin_version"));
        auto registerAll = reinterpret_cast<RegisterFn>(findSymbol(lib, "lag_plugin_register"));
        if (!version || !registerAll) {
            logError("plugins", name + ": missing entry points");
        }
        else if (version() != kPluginApiVersion) {
            logError("plugins", name + ": built for API " + std::to_string(version()) + ", player has " + std::to_string(kPluginApiVersion));
        }
        else {
            const std::u8string utf8 = std::filesystem::absolute(dir.path()).u8string();
            loadingFolder_.assign(utf8.begin(), utf8.end());
            registerAll(*this);
            logInfo("plugins", name + ": loaded");
        }
    }
}

template <class Open> void Plugins::insert(std::vector<Entry<Open>>& list, Entry<Open> entry) {
    auto pos = std::find_if(list.begin(), list.end(), [&](const auto& e) { return e.score < entry.score; });
    list.insert(pos, std::move(entry));
}

template <class Open, class Arg>
auto Plugins::firstMatch(const std::vector<Entry<Open>>& list, const char* kind, const Arg& arg) {
    for (const auto& e : list) {
        if (auto result = e.open(arg)) {
            logInfo("plugins", std::string(kind) + ": using " + e.name + " (score " + std::to_string(e.score) + ")");
            return result;
        }
        logDebug("plugins", std::string(kind) + ": " + e.name + " declined");
    }
    return decltype(list.front().open(arg)){};
}

void Plugins::addDemuxer(const char* n, int s, OpenDemuxer o) { insert(demuxers_, { n, s, o, loadingFolder_ }); }
void Plugins::addVideoDecoder(const char* n, int s, OpenVideoDecoder o) { insert(video_, { n, s, o, loadingFolder_ }); }
void Plugins::addAudioDecoder(const char* n, int s, OpenAudioDecoder o) { insert(audio_, { n, s, o, loadingFolder_ }); }
void Plugins::addInterface(const char* n, int s, OpenInterface o) { insert(interfaces_, { n, s, o, loadingFolder_ }); }
void Plugins::addController(const char* n, OpenController o) { insert(controllers_, { n, 0, o, loadingFolder_ }); }

std::unique_ptr<Controller> Plugins::openController(const std::string& name) const {
    for (const auto& e : controllers_)
        if (e.name == name) return e.open();
    return nullptr;
}

int Plugins::runInterface(const std::string& name, PlayerControl& player, LaunchInfo info) const {
    for (const auto& e : interfaces_) {
        if (!name.empty() && name != e.name) continue;
        if (auto ui = e.open()) {
            logInfo("plugins", "interface: using " + e.name + " (score " + std::to_string(e.score) + ")");
            info.pluginFolder = e.folder;
            return ui->run(player, info);
        }
    }
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "LAG", ("No interface called \"" + name + "\"").c_str(), nullptr);
    return 1;
}

std::unique_ptr<Demuxer> Plugins::openDemuxer(const std::string& p) const { return firstMatch(demuxers_, "demuxer", p); }
std::unique_ptr<VideoDecoder> Plugins::openVideoDecoder(const StreamInfo& i) const {
    return firstMatch(video_, "video decoder", i);
}
std::unique_ptr<AudioDecoder> Plugins::openAudioDecoder(const StreamInfo& i) const {
    return firstMatch(audio_, "audio decoder", i);
}
