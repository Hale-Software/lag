// The built-in interface: a plain SDL window, used when no better one is found.
#include "sdl_interface.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>

namespace {
    constexpr float kBarHeight = 6, kBarMargin = 16, kBarHitArea = 40;

    struct App {
        PlayerControl& player;
        const LaunchInfo& info;
        SDL_Window* window = nullptr;
        SDL_Renderer* renderer = nullptr;
        SDL_Texture* texture = nullptr;
        SDL_Colorspace colorspace = SDL_COLORSPACE_UNKNOWN;
        bool draggingBar = false, quit = false;
        Uint64 lastActivity = 0;
        Uint32 openFileEvent = 0;

        void open(const std::string& path) {
            SDL_DestroyTexture(texture);
            texture = nullptr;
            std::string error;
            if (player.open(path, error)) {
                size_t slash = path.find_last_of("/\\");
                SDL_SetWindowTitle(window, (path.substr(slash == std::string::npos ? 0 : slash + 1) + " - LAG").c_str());
            }
            else {
                SDL_SetWindowTitle(window, "LAG");
                SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "LAG", error.c_str(), window);
            }
        }

        void showOpenDialog() {
            // SDL may call back on another thread, so pass the path along as an event.
            SDL_ShowOpenFileDialog(
                [](void* self, const char* const* files, int) {
                    if (!files || !files[0]) return;  // failed or cancelled
                    SDL_Event e{};
                    e.type = static_cast<App*>(self)->openFileEvent;
                    e.user.data1 = SDL_strdup(files[0]);
                    SDL_PushEvent(&e);
                },
                this, window, nullptr, 0, nullptr, false);
        }

        void upload(const Picture& f) {
            // Files often leave the color matrix out; HD is then BT.709 by convention.
            ColorMatrix m = f.matrix;
            if (m == ColorMatrix::Unspecified) m = f.height >= 720 ? ColorMatrix::Bt709 : ColorMatrix::Bt601;
            bool full = f.fullRange;
            SDL_Colorspace cs = m == ColorMatrix::Bt2020 ? (full ? SDL_COLORSPACE_BT2020_FULL : SDL_COLORSPACE_BT2020_LIMITED)
                : m == ColorMatrix::Bt709 ? (full ? SDL_COLORSPACE_BT709_FULL : SDL_COLORSPACE_BT709_LIMITED)
                : (full ? SDL_COLORSPACE_BT601_FULL : SDL_COLORSPACE_BT601_LIMITED);
            if (!texture || texture->w != f.width || texture->h != f.height || cs != colorspace) {
                SDL_DestroyTexture(texture);
                SDL_PropertiesID p = SDL_CreateProperties();
                SDL_SetNumberProperty(p, SDL_PROP_TEXTURE_CREATE_FORMAT_NUMBER, SDL_PIXELFORMAT_IYUV);
                SDL_SetNumberProperty(p, SDL_PROP_TEXTURE_CREATE_ACCESS_NUMBER, SDL_TEXTUREACCESS_STREAMING);
                SDL_SetNumberProperty(p, SDL_PROP_TEXTURE_CREATE_COLORSPACE_NUMBER, cs);
                SDL_SetNumberProperty(p, SDL_PROP_TEXTURE_CREATE_WIDTH_NUMBER, f.width);
                SDL_SetNumberProperty(p, SDL_PROP_TEXTURE_CREATE_HEIGHT_NUMBER, f.height);
                texture = SDL_CreateTextureWithProperties(renderer, p);
                SDL_DestroyProperties(p);
                colorspace = cs;
                if (!texture) logError("sdl", std::string("Texture: ") + SDL_GetError());
            }
            if (texture)
                SDL_UpdateYUVTexture(texture, nullptr, f.plane[0], f.stride[0], f.plane[1], f.stride[1],
                    f.plane[2], f.stride[2]);
        }

        void draw() {
            int w = 0, h = 0;
            SDL_GetRenderOutputSize(renderer, &w, &h);
            SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
            SDL_RenderClear(renderer);

            if (texture && player.hasMedia()) {
                // Fit inside the window without stretching (black bars fill the rest).
                float aspect = player.displayAspect();
                bool sideways = std::abs(std::fmod(player.rotation(), 180.0)) > 45;
                float boxW = float(sideways ? h : w), boxH = float(sideways ? w : h);
                float dw = std::min(boxW, boxH * aspect), dh = dw / aspect;
                SDL_FRect dst{ (w - dw) / 2, (h - dh) / 2, dw, dh };
                SDL_RenderTextureRotated(renderer, texture, nullptr, &dst, player.rotation(), nullptr, SDL_FLIP_NONE);
            }
            if (!player.hasMedia()) {
                SDL_SetRenderDrawColor(renderer, 200, 200, 200, 255);
                SDL_RenderDebugText(renderer, 20, 20, "Drop a file here, or press O to open one");
            }
            else if (controlsVisible()) {
                drawControls(float(w), float(h));
            }
            SDL_RenderPresent(renderer);
        }

        bool controlsVisible() const {
            return player.hasMedia() && (player.paused() || draggingBar || player.displayAspect() == 0 ||
                SDL_GetTicks() - lastActivity < 2500);
        }

        void drawControls(float w, float h) {
            double pos = player.position(), dur = player.duration();
            char text[64];
            int p = int(pos), d = int(dur);
            SDL_snprintf(text, sizeof text, "%d:%02d:%02d / %d:%02d:%02d   vol %d%%%s", p / 3600, p / 60 % 60, p % 60,
                d / 3600, d / 60 % 60, d % 60, int(std::lround(player.volume() * 100)), player.muted() ? " (muted)" : "");
            float y = h - kBarMargin - kBarHeight;
            SDL_FRect back{ 0, y - 24, w, h - y + 24 }, track{ kBarMargin, y, w - 2 * kBarMargin, kBarHeight };
            SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
            SDL_SetRenderDrawColor(renderer, 0, 0, 0, 150);
            SDL_RenderFillRect(renderer, &back);
            SDL_SetRenderDrawColor(renderer, 255, 255, 255, 90);
            SDL_RenderFillRect(renderer, &track);
            SDL_SetRenderDrawColor(renderer, 255, 140, 0, 255);
            if (dur > 0) track.w *= float(pos / dur);
            else track.w = 0;
            SDL_RenderFillRect(renderer, &track);
            SDL_SetRenderDrawColor(renderer, 255, 255, 255, 255);
            SDL_RenderDebugText(renderer, kBarMargin, y - 14, text);
        }

        void seekToMouse(float x) {
            int w = 0;
            SDL_GetWindowSize(window, &w, nullptr);
            double t = std::clamp((x - kBarMargin) / std::max(1.0f, w - 2 * kBarMargin), 0.0f, 1.0f);
            player.seek(t * player.duration());
        }

        void togglePause() {
            if (player.ended()) {
                player.seek(0);
                player.setPaused(false);
            }
            else {
                player.setPaused(!player.paused());
            }
        }

        void toggleFullscreen() {
            SDL_SetWindowFullscreen(window, !(SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN));
        }

        void onKey(SDL_Keycode key) {
            lastActivity = SDL_GetTicks();
            switch (key) {
            case SDLK_O: showOpenDialog(); return;
            case SDLK_F: toggleFullscreen(); return;
            case SDLK_ESCAPE: SDL_SetWindowFullscreen(window, false); return;
            case SDLK_M: player.setMuted(!player.muted()); return;
            case SDLK_UP: player.setVolume(std::min(1.5f, player.volume() + 0.05f)); return;
            case SDLK_DOWN: player.setVolume(std::max(0.0f, player.volume() - 0.05f)); return;
            default: break;
            }
            if (!player.hasMedia()) return;
            switch (key) {
            case SDLK_SPACE: togglePause(); break;
            case SDLK_LEFT: player.seek(player.position() - 5); break;
            case SDLK_RIGHT: player.seek(player.position() + 5); break;
            default: break;
            }
        }

        bool handle(const SDL_Event& e) {  // false = quit
            if (e.type == openFileEvent) {
                open(static_cast<const char*>(e.user.data1));
                SDL_free(e.user.data1);
                return true;
            }
            switch (e.type) {
            case SDL_EVENT_QUIT: return false;
            case SDL_EVENT_DROP_FILE: open(e.drop.data); break;
            case SDL_EVENT_KEY_DOWN: onKey(e.key.key); break;
            case SDL_EVENT_MOUSE_MOTION:
                lastActivity = SDL_GetTicks();
                if (draggingBar && player.hasMedia()) seekToMouse(e.motion.x);
                break;
            case SDL_EVENT_MOUSE_BUTTON_DOWN: {
                if (e.button.button != SDL_BUTTON_LEFT) break;
                int h = 0;
                SDL_GetWindowSize(window, nullptr, &h);
                if (player.hasMedia() && player.duration() > 0 && e.button.y > h - kBarHitArea) {
                    draggingBar = true;
                    seekToMouse(e.button.x);
                }
                else if (e.button.clicks == 2) {
                    toggleFullscreen();
                }
                break;
            }
            case SDL_EVENT_MOUSE_BUTTON_UP: draggingBar = false; break;
            default: break;
            }
            return true;
        }

        void run() {
            while (!quit) {
                SDL_Event e;
                while (SDL_PollEvent(&e))
                    if (!handle(e)) return;
                if (auto picture = player.update()) upload(*picture);
                if (player.ended() && !player.paused()) {
                    if (info.playAndExit) return;
                    if (info.loop) player.seek(0);
                }
                draw();  // waits for the screen refresh (vsync)
                if (SDL_GetWindowFlags(window) & SDL_WINDOW_MINIMIZED) SDL_Delay(15);
            }
        }
    };
}  // namespace

int SdlInterface::run(PlayerControl& player, const LaunchInfo& info) {
    App app{ .player = player, .info = info };
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO) ||
        !SDL_CreateWindowAndRenderer("LAG", 1280, 720, SDL_WINDOW_RESIZABLE, &app.window, &app.renderer)) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "LAG", SDL_GetError(), nullptr);
        return 1;
    }
    SDL_SetRenderVSync(app.renderer, 1);
    app.openFileEvent = SDL_RegisterEvents(1);
    UiActions actions;  // no playlist here, so no enqueue, next or previous
    actions.open = [&app](const std::string& path) { app.open(path); };
    actions.quit = [&app] { app.quit = true; };
    actions.setFullscreen = [&app](bool on) { SDL_SetWindowFullscreen(app.window, on); };
    player.setActions(std::move(actions));
    if (info.fullscreen) app.toggleFullscreen();
    if (!info.files.empty()) app.open(info.files.front());
    app.run();

    player.setActions({});
    player.close();
    SDL_DestroyTexture(app.texture);
    SDL_DestroyRenderer(app.renderer);
    SDL_DestroyWindow(app.window);
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
    return 0;
}
