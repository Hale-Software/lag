// Startup: load the plugins, connect them to the player, hand over to an interface.
#include "log.h"
#include "options.h"
#include "player.h"
#include "sdl_interface.h"
#include "updater.h"

#include <SDL3/SDL_main.h>

#include <cstdlib>
#include <stdexcept>

namespace {
    // What interfaces get to see: opening files and volume on top of Player.
    class Control final : public PlayerControl {
    public:
        Control(const Plugins& plugins, const Options& options, Updater& updater)
            : plugins_(plugins), updater_(updater), volume_(options.volume), muted_(options.muted),
            startTime_(options.startTime), startPaused_(options.startPaused) {
        }

        void setController(std::unique_ptr<Controller> c) { controller_ = std::move(c); }

        void setActions(UiActions a) override { actions_ = std::move(a); }
        const UiActions& actions() const override { return actions_; }
        std::string media() const override { return player_ ? path_ : ""; }
        std::string videoInfo() const override { return player_ ? player_->videoInfo() : ""; }
        std::string audioInfo() const override { return player_ ? player_->audioInfo() : ""; }

        bool open(const std::string& path, std::string& error) override {
            player_.reset();
            path_ = path;
            logInfo("player", "Opening " + path);
            try {
                player_ = std::make_unique<Player>(plugins_, path);
            }
            catch (const std::exception& e) {
                error = e.what();
                logError("player", error);
                return false;
            }
            applyVolume();
            // These two are for the first file only.
            if (startTime_ > 0) player_->seek(startTime_);
            if (startPaused_) player_->setPaused(true);
            startTime_ = 0;
            startPaused_ = false;
            return true;
        }
        void close() override { player_.reset(); }
        bool hasMedia() const override { return player_ != nullptr; }
        std::optional<Picture> update() override {
            // A command can show a message box, which may call update() again.
            if (controller_ && !polling_) {
                polling_ = true;
                controller_->poll(*this);  // may open or close files
                polling_ = false;
            }
            return player_ ? player_->update() : std::nullopt;
        }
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

        void checkForUpdate() override { updater_.check(); }
        void downloadUpdate() override { updater_.download(); }
        void cancelUpdate() override { updater_.cancel(); }
        void installUpdate() override { installUpdate_ = true; }
        UpdateStatus updateStatus() const override { return updater_.status(); }
        bool wantsInstall() const { return installUpdate_; }

    private:
        void applyVolume() { if (player_) player_->setVolume(muted_ ? 0.0f : volume_); }

        const Plugins& plugins_;
        Updater& updater_;
        bool installUpdate_ = false;
        std::unique_ptr<Controller> controller_;
        UiActions actions_;
        std::string path_;
        bool polling_ = false;
        std::unique_ptr<Player> player_;
        float volume_;
        bool muted_;
        double startTime_;
        bool startPaused_;
    };

    std::filesystem::path programFolder() {
        const std::string base = SDL_GetBasePath();  // as UTF-8
        return std::u8string(base.begin(), base.end());
    }

    // lag --update
    int updateNow(Updater& updater) {
        updater.check();
        updater.wait();
        if (updater.status().stage == UpdateStage::Available) {
            printText("Downloading LAG " + updater.status().version + "...\n");
            updater.download();
            updater.wait();
        }
        const UpdateStatus status = updater.status();
        std::string error = status.error;
        if (status.stage == UpdateStage::UpToDate) {
            printText("LAG " LAG_VERSION " is the newest version.\n");
            return 0;
        }
        if (status.stage == UpdateStage::Ready) {
            try {
                updater.install();
                printText("Updated LAG from " LAG_VERSION " to " + status.version + ".\n");
                return 0;
            }
            catch (const std::exception& e) {
                error = e.what();
            }
        }
        printText("Can't update LAG: " + error + "\n");
        return 1;
    }
}  // namespace

int main(int argc, char** argv) {
    Options options;
    try {
        options = parseOptions(argc, argv);
    }
    catch (const std::exception& e) {
        printText(std::string(e.what()) + "\nRun lag --help to see the options.\n");
        return 2;
    }
    if (options.showHelp || options.showVersion) {
        printText(options.showHelp ? helpText() : "LAG " LAG_VERSION "\n");
        return 0;
    }
    Updater updater(programFolder());
    if (options.update) return updateNow(updater);
    AppLog& log = AppLog::start();
    if (!options.logFile.empty() && !log.openFile(options.logFile)) {
        printText("--log-file: can't write to " + options.logFile + "\n");
        return 2;
    }
    logInfo("player", "LAG 0.1.0");
    if (options.software) {  // the FFmpeg plugin looks for this
#ifdef _WIN32
        _putenv_s("LAG_SOFTWARE", "1");
#else
        setenv("LAG_SOFTWARE", "1", 1);
#endif
    }

    // Otherwise SDL turns Ctrl+C into an event that only the SDL interface reads.
    SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
    if (!SDL_Init(SDL_INIT_AUDIO)) logWarning("player", std::string("No audio: ") + SDL_GetError());

    int result = 0;
    bool install = false;
    {
        Plugins plugins;
        plugins.addInterface("sdl", 10, []() -> std::unique_ptr<Interface> { return std::make_unique<SdlInterface>(); });
        plugins.loadFolder(programFolder() / "plugins");
        if (!plugins.canPlay())
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "LAG", "No plugins found next to the program.", nullptr);

        Control player(plugins, options, updater);
        if (!options.controllerName.empty()) {
            auto controller = plugins.openController(options.controllerName);
            if (!controller) {
                printText("--extraintf: nothing called " + options.controllerName + "\n");
                return 2;
            }
            player.setController(std::move(controller));
        }
        result = plugins.runInterface(options.interfaceName, player, options.launch);
        install = player.wantsInstall();
    }  // stops playback before SDL goes away
    SDL_Quit();
    if (install) {
        try {
            updater.install();
            updater.startProgram();
        }
        catch (const std::exception& e) {
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "LAG", (std::string("Can't update LAG: ") + e.what()).c_str(), nullptr);
            return 1;
        }
    }
    return result;
}
