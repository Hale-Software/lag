// Startup: load the plugins, connect them to the player, hand over to an interface.
#include "player.h"
#include "sdl_interface.h"

#include <SDL3/SDL_main.h>

#include <stdexcept>

namespace {
    // What interfaces get to see: opening files and volume on top of Player.
    class Control final : public PlayerControl {
    public:
        explicit Control(const Plugins& plugins) : plugins_(plugins) {}

        bool open(const std::string& path, std::string& error) override {
            player_.reset();
            try {
                player_ = std::make_unique<Player>(plugins_, path);
            }
            catch (const std::exception& e) {
                error = e.what();
                return false;
            }
            applyVolume();
            return true;
        }
        void close() override { player_.reset(); }
        bool hasMedia() const override { return player_ != nullptr; }
        std::optional<Picture> update() override { return player_ ? player_->update() : std::nullopt; }
        void setPaused(bool p) override { if (player_) player_->setPaused(p); }
        bool paused() const override { return player_ && player_->paused(); }
        bool ended() override { return player_ && player_->ended(); }
        void seek(double s) override { if (player_) player_->seek(s); }
        double position() const override { return player_ ? player_->position() : 0; }
        double duration() const override { return player_ ? player_->duration() : 0; }
        float displayAspect() const override { return player_ ? player_->displayAspect() : 0; }
        double rotation() const override { return player_ ? player_->rotation() : 0; }
        void setVolume(float v) override { volume_ = v; applyVolume(); }
        float volume() const override { return volume_; }
        void setMuted(bool m) override { muted_ = m; applyVolume(); }
        bool muted() const override { return muted_; }

    private:
        void applyVolume() { if (player_) player_->setVolume(muted_ ? 0.0f : volume_); }

        const Plugins& plugins_;
        std::unique_ptr<Player> player_;
        float volume_ = 1.0f;
        bool muted_ = false;
    };
}  // namespace

// lag-player.exe [--intf NAME] [files...]
int main(int argc, char** argv) {
    if (!SDL_Init(SDL_INIT_AUDIO)) SDL_Log("No audio: %s", SDL_GetError());

    std::string interfaceName;
    std::vector<std::string> files;
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "--intf" && i + 1 < argc) interfaceName = argv[++i];
        else files.push_back(argv[i]);
    }

    int result = 0;
    {
        Plugins plugins;
        plugins.addInterface("sdl", 10, []() -> std::unique_ptr<Interface> { return std::make_unique<SdlInterface>(); });
        const std::string base = SDL_GetBasePath();  // folder of the .exe, as UTF-8
        plugins.loadFolder(std::filesystem::path(std::u8string(base.begin(), base.end())) / "plugins");
        if (!plugins.canPlay())
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "LAG Player", "No plugins found next to the program.", nullptr);

        Control player(plugins);
        result = plugins.runInterface(interfaceName, player, std::move(files));
    }  // stops playback before SDL goes away
    SDL_Quit();
    return result;
}
