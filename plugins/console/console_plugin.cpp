// Type commands while LAG plays:  lag --extraintf=console movie.mp4
//
//   reader thread --line--> poll(), on the interface's thread --> PlayerControl
//
// The reader waits for each command to finish before it reads the next one.
#include "lag_plugin.h"
#include "lag_time.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <thread>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace {

    // ------------------------------------------------------------------- terminal
    // Uses the system calls directly: a thread stuck in std::getline() holds a lock
    // that can stop the program from exiting.

    class Terminal {
    public:
#ifdef _WIN32
        Terminal() {
            in_ = GetStdHandle(STD_INPUT_HANDLE);
            out_ = GetStdHandle(STD_OUTPUT_HANDLE);
            const DWORD kind = in_ && in_ != INVALID_HANDLE_VALUE ? GetFileType(in_) : FILE_TYPE_UNKNOWN;
            if (kind == FILE_TYPE_PIPE || kind == FILE_TYPE_DISK) {  // commands from a file or program
                if (!out_ || out_ == INVALID_HANDLE_VALUE) {
                    AttachConsole(ATTACH_PARENT_PROCESS);  // answer where LAG was started, if we can
                    out_ = openOutput();
                }
                return;
            }

            // Windowed programs have no console. Sharing Command Prompt's would mean
            // fighting it for the keyboard, so open a window of our own. SDL_Log() may
            // have joined Command Prompt's already, and a program can only have one.
            FreeConsole();
            AllocConsole();
            SetConsoleTitleW(L"LAG console");
            in_ = CreateFileW(L"CONIN$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
            out_ = openOutput();
            console_ = true;
        }
        bool interactive() const { return console_; }

        void write(const std::string& text) {
            DWORD n = 0;
            if (!console_) {
                WriteFile(out_, text.data(), DWORD(text.size()), &n, nullptr);
                return;
            }
            std::wstring wide(text.size(), L'\0');  // never needs more units than bytes
            wide.resize(size_t(MultiByteToWideChar(CP_UTF8, 0, text.data(), int(text.size()), wide.data(), int(wide.size()))));
            WriteConsoleW(out_, wide.data(), DWORD(wide.size()), &n, nullptr);
        }

    private:
        static HANDLE openOutput() {
            return CreateFileW(L"CONOUT$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        }

        // Adds some UTF-8 text to `buffer`. False = no more input.
        bool readSome(std::string& buffer) {
            DWORD n = 0;
            if (!console_) {
                char bytes[512];
                if (!ReadFile(in_, bytes, sizeof bytes, &n, nullptr) || n == 0) return false;
                buffer.append(bytes, n);
                return true;
            }
            wchar_t wide[1024];
            if (!ReadConsoleW(in_, wide, 1024, &n, nullptr) || n == 0) return false;
            std::string utf8(size_t(n) * 3, '\0');
            utf8.resize(size_t(WideCharToMultiByte(CP_UTF8, 0, wide, int(n), utf8.data(), int(utf8.size()), nullptr, nullptr)));
            buffer += utf8;
            return true;
        }
        HANDLE in_ = nullptr, out_ = nullptr;
        bool console_ = false;
#else
        bool interactive() const { return isatty(0); }
        void write(const std::string& text) {
            std::fputs(text.c_str(), stdout);
            std::fflush(stdout);
        }

    private:
        bool readSome(std::string& buffer) {
            char bytes[512];
            ssize_t n = ::read(0, bytes, sizeof bytes);
            if (n <= 0) return false;
            buffer.append(bytes, size_t(n));
            return true;
        }
#endif

    public:
        bool readLine(std::string& line) {
            size_t end;
            while ((end = buffer_.find('\n')) == std::string::npos) {
                if (readSome(buffer_)) continue;
                if (buffer_.empty()) return false;
                buffer_ += '\n';  // last line without a line break
            }
            line = buffer_.substr(0, end);
            buffer_.erase(0, end + 1);
            return true;
        }

    private:
        std::string buffer_;
    };

    std::string trim(const std::string& s) {
        const size_t first = s.find_first_not_of(" \t\r"), last = s.find_last_not_of(" \t\r");
        return first == std::string::npos ? "" : s.substr(first, last - first + 1);
    }

    // "seek 1:30" -> {"seek", "1:30"}
    std::pair<std::string, std::string> splitCommand(const std::string& line) {
        const std::string t = trim(line);
        const size_t space = t.find_first_of(" \t");
        std::string name = t.substr(0, space);
        std::transform(name.begin(), name.end(), name.begin(), [](char c) { return c >= 'A' && c <= 'Z' ? char(c + 32) : c; });
        return { name, space == std::string::npos ? "" : trim(t.substr(space)) };
    }

    // ------------------------------------------------------------------- commands
    // Each returns the text to print. All of them run on the interface's thread.

    struct Command {
        std::string name, argument, help;
        std::string(*run)(PlayerControl& player, const std::string& argument);
    };

    std::string timeText(double seconds) {
        const int s = int(seconds);
        char text[32];
        std::snprintf(text, sizeof text, "%d:%02d:%02d", s / 3600, s / 60 % 60, s % 60);
        return text;
    }

    const std::string kNoMedia = "Nothing is open. Try: add FILE";
    const std::string kUnsupported = "This window can't do that.";

    std::string path(const std::string& a) {  // files dropped on a console arrive in quotes
        return a.size() >= 2 && a.front() == '"' && a.back() == '"' ? a.substr(1, a.size() - 2) : a;
    }
    std::string setPaused(PlayerControl& p, bool paused) {
        if (!p.hasMedia()) return kNoMedia;
        if (!paused && p.ended()) p.seek(0);
        p.setPaused(paused);
        return paused ? "Paused" : "Playing";
    }
    std::string volumeText(PlayerControl& p) {
        return "Volume " + std::to_string(std::lround(p.volume() * 100)) + "%" + (p.muted() ? " (muted)" : "");
    }

    std::string help(PlayerControl&, const std::string&);

    // To add a command, add an entry here. "help" updates itself.
    const std::vector<Command>& commands() {
        static const std::vector<Command> list = {
            {"add", "FILE", "Play a file or URL now", [](PlayerControl& p, const std::string& a) -> std::string {
                 if (a.empty()) return "Usage: add FILE";
                 if (!p.actions().open) return kUnsupported;
                 p.actions().open(path(a));
                 return p.hasMedia() ? "Playing " + p.media() : "Can't open " + path(a);
             }},
            {"enqueue", "FILE", "Add a file or URL to the playlist", [](PlayerControl& p, const std::string& a) -> std::string {
                 if (a.empty()) return "Usage: enqueue FILE";
                 if (!p.actions().enqueue) return kUnsupported;
                 p.actions().enqueue(path(a));
                 return "Added " + path(a);
             }},
            {"play", "", "Resume, or start again at the end",
             [](PlayerControl& p, const std::string&) { return setPaused(p, false); }},
            {"pause", "", "Pause or resume",
             [](PlayerControl& p, const std::string&) { return setPaused(p, !p.paused() && !p.ended()); }},
            {"seek", "TIME", "Go to 90 or 1:30, or move by +10 or -10", [](PlayerControl& p, const std::string& a) -> std::string {
                 if (!p.hasMedia()) return kNoMedia;
                 const bool relative = !a.empty() && (a[0] == '+' || a[0] == '-');
                 const auto t = parseTime(relative ? a.substr(1) : a);
                 if (!t) return "Usage: seek 90, seek 1:30, seek +10 or seek -10";
                 p.seek(!relative ? *t : a[0] == '+' ? p.position() + *t : p.position() - *t);
                 return "At " + timeText(p.position());
             }},
            {"next", "", "Next file in the playlist", [](PlayerControl& p, const std::string&) -> std::string {
                 if (!p.actions().next) return kUnsupported;
                 p.actions().next();
                 return p.media();
             }},
            {"prev", "", "Previous file in the playlist", [](PlayerControl& p, const std::string&) -> std::string {
                 if (!p.actions().previous) return kUnsupported;
                 p.actions().previous();
                 return p.media();
             }},
            {"volume", "[PERCENT]", "Show or set the volume, 0 to 150", [](PlayerControl& p, const std::string& a) -> std::string {
                 if (!a.empty()) {
                     const auto v = parseNumber(a);
                     if (!v || *v > 150) return "Usage: volume 0 to 150";
                     p.setVolume(float(*v / 100));
                 }
                 return volumeText(p);
             }},
            {"mute", "", "Turn the sound off or on", [](PlayerControl& p, const std::string&) {
                 p.setMuted(!p.muted());
                 return volumeText(p);
             }},
            {"fullscreen", "[on|off]", "Enter or leave fullscreen", [](PlayerControl& p, const std::string& a) -> std::string {
                 if (!a.empty() && a != "on" && a != "off") return "Usage: fullscreen on, or fullscreen off";
                 if (!p.actions().setFullscreen) return kUnsupported;
                 p.actions().setFullscreen(a != "off");
                 return "";
             }},
            {"status", "", "What is playing, and where", [](PlayerControl& p, const std::string&) -> std::string {
                 if (!p.hasMedia()) return kNoMedia;
                 const std::string video = p.videoInfo(), audio = p.audioInfo();
                 return p.media() + "\nVideo: " + (video.empty() ? "none" : video) +
                        "\nAudio: " + (audio.empty() ? "none" : audio) + "\n" + (p.ended() ? "Ended" : p.paused() ? "Paused" : "Playing") + " at " +
                        timeText(p.position()) + " of " + timeText(p.duration()) + "\n" + volumeText(p);
             }},
            {"wait", "SECONDS", "Do nothing for a while (for scripts)", nullptr},  // the reader thread does this
            {"help", "", "Show this list", help},
            {"quit", "", "Close LAG", [](PlayerControl& p, const std::string&) -> std::string {
                 if (!p.actions().quit) return kUnsupported;
                 p.actions().quit();
                 return "Bye!";
             }},
        };
        return list;
    }

    std::string help(PlayerControl&, const std::string&) {
        std::string text;
        for (const Command& c : commands()) {
            std::string left = "  " + c.name + " " + c.argument;
            left.resize(std::max<size_t>(left.size() + 1, 24), ' ');
            text += left + c.help + "\n";
        }
        text.pop_back();
        return text;
    }

    std::string execute(PlayerControl& player, const std::string& line) {
        const auto [name, argument] = splitCommand(line);
        for (const Command& c : commands())
            if (c.name == name && c.run) return c.run(player, argument);
        return "Unknown command: " + name + ". Type help for a list.";
    }

    // ----------------------------------------------------------------- controller

    class ConsoleController final : public Controller {
    public:
        ConsoleController() : shared_(std::make_shared<Shared>()) {
            // Nothing can wake a thread that waits for the keyboard, so let it go. It
            // only uses `shared`, and ends with the program.
            std::thread([shared = shared_] { readLoop(*shared); }).detach();
        }

        void poll(PlayerControl& player) override {
            std::string line;
            {
                std::lock_guard lock(shared_->m);
                if (!shared_->waiting) return;
                line = shared_->line;
            }
            const std::string answer = execute(player, line);
            if (!answer.empty()) shared_->terminal.write(answer + "\n");
            {
                std::lock_guard lock(shared_->m);
                shared_->waiting = false;
            }
            shared_->cv.notify_one();
        }

    private:
        struct Shared {
            Terminal terminal;
            std::mutex m;
            std::condition_variable cv;
            std::string line;      // guarded by m
            bool waiting = false;  // guarded by m: `line` still has to be carried out
        };

        static void readLoop(Shared& s) {
            const bool interactive = s.terminal.interactive();
            if (interactive) s.terminal.write("LAG console. Type help for a list of commands.\n");
            std::string line;
            while (true) {
                if (interactive) s.terminal.write("> ");
                if (!s.terminal.readLine(line)) return;  // end of a script: LAG plays on
                const auto [name, argument] = splitCommand(line);
                if (name.empty()) continue;
                if (name == "wait") {
                    const auto seconds = parseNumber(argument);
                    if (seconds && *seconds <= 86400) std::this_thread::sleep_for(std::chrono::duration<double>(*seconds));
                    else s.terminal.write("Usage: wait SECONDS\n");
                    continue;
                }
                std::unique_lock lock(s.m);
                s.line = line;
                s.waiting = true;
                s.cv.wait(lock, [&] { return !s.waiting; });
            }
        }

        std::shared_ptr<Shared> shared_;
    };
}  // namespace

LAG_PLUGIN(registry) {
    registry.addController("console", []() -> std::unique_ptr<Controller> { return std::make_unique<ConsoleController>(); });
}