#include "options.h"

#include <SDL3/SDL_messagebox.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <stdexcept>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {
    double number(const std::string& text) {
        size_t used = 0;
        double v = -1;
        try {
            v = std::stod(text, &used);
        }
        catch (const std::exception&) {
        }
        if (used == 0 || used != text.size() || !std::isfinite(v) || v < 0) throw std::runtime_error("expected a number");
        return v;
    }

    // "90", "1:30" or "1:02:03"
    double timeValue(const std::string& text) {
        double total = 0;
        size_t start = 0;
        while (true) {
            size_t colon = text.find(':', start);
            total = total * 60 + number(text.substr(start, colon - start));
            if (colon == std::string::npos) return total;
            start = colon + 1;
        }
    }

    float volumeValue(const std::string& text) {
        double v = number(text);
        if (v > 150) throw std::runtime_error("the maximum is 150");
        return float(v / 100);
    }

    struct Option {
        std::string name;       // without the dashes
        char shortName;         // 0 = none
        std::string valueName;  // empty = takes no value
        std::string help;
        std::function<void(Options&, const std::string& value)> apply;
    };

    // To add an option, add a line here. --help updates itself.
    const std::vector<Option>& table() {
        static const std::vector<Option> options = {
            {"start-time", 0, "TIME", "Start here: 90, 1:30 or 1:02:03 (first file only)",
             [](Options& o, const std::string& v) { o.startTime = timeValue(v); }},
            {"start-paused", 0, "", "Open the first file paused",
             [](Options& o, const std::string&) { o.startPaused = true; }},
            {"volume", 0, "PERCENT", "Volume from 0 to 150",
             [](Options& o, const std::string& v) { o.volume = volumeValue(v); }},
            {"mute", 0, "", "Start with the sound off",
             [](Options& o, const std::string&) { o.muted = true; }},
            {"fullscreen", 'f', "", "Start in fullscreen",
             [](Options& o, const std::string&) { o.launch.fullscreen = true; }},
            {"loop", 'L', "", "Start again after the last file",
             [](Options& o, const std::string&) { o.launch.loop = true; }},
            {"play-and-exit", 0, "", "Close after the last file",
             [](Options& o, const std::string&) { o.launch.playAndExit = true; }},
            {"software", 0, "", "Decode on the CPU, not the graphics chip",
             [](Options& o, const std::string&) { o.software = true; }},
            {"intf", 'I', "NAME", "Interface to use: qt or sdl",
             [](Options& o, const std::string& v) { o.interfaceName = v; }},
            {"help", 'h', "", "Show this help",
             [](Options& o, const std::string&) { o.showHelp = true; }},
            {"version", 0, "", "Show the version",
             [](Options& o, const std::string&) { o.showVersion = true; }},
        };
        return options;
    }
}  // namespace

Options parseOptions(int argc, char** argv) {
    Options result;
    bool onlyFiles = false;  // everything after "--" is a file name
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (onlyFiles || arg.size() < 2 || arg[0] != '-') {
            result.launch.files.push_back(arg);
            continue;
        }
        if (arg == "--") {
            onlyFiles = true;
            continue;
        }

        const bool isLong = arg[1] == '-';
        const size_t equals = isLong ? arg.find('=') : std::string::npos;
        const std::string name = isLong ? arg.substr(2, equals == std::string::npos ? equals : equals - 2) : arg.substr(1);
        const Option* match = nullptr;
        for (const Option& o : table())
            if (isLong ? name == o.name : name.size() == 1 && name[0] == o.shortName) match = &o;
        if (!match) throw std::runtime_error("Unknown option: " + arg);

        std::string value;
        if (match->valueName.empty()) {
            if (equals != std::string::npos) throw std::runtime_error("--" + match->name + " doesn't take a value");
        }
        else if (equals != std::string::npos) {
            value = arg.substr(equals + 1);  // --name=value
        }
        else if (i + 1 < argc) {
            value = argv[++i];               // --name value
        }
        else {
            throw std::runtime_error("--" + match->name + " needs a value");
        }
        try {
            match->apply(result, value);
        }
        catch (const std::exception& e) {
            throw std::runtime_error("--" + match->name + " " + value + ": " + e.what());
        }
    }
    if (result.launch.loop && result.launch.playAndExit)
        throw std::runtime_error("--loop and --play-and-exit can't be used together");
    return result;
}

std::string helpText() {
    std::string text = "LAG - Lightweight Audiovisual Gadget\n\nUsage: lag [options] [files or URLs]\n\n";
    for (const Option& o : table()) {
        std::string left = o.shortName ? std::string("  -") + o.shortName + ", --" : "      --";
        left += o.name + (o.valueName.empty() ? "" : "=" + o.valueName);
        left.resize(std::max<size_t>(left.size() + 2, 30), ' ');
        text += left + o.help + "\n";
    }
    return text;
}

void printText(const std::string& text) {
#ifdef _WIN32
    // Windowed programs don't get a console, so borrow the one we were started
    // from. If output is redirected (lag --help > file), write there instead.
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    std::string message = text;
    if ((!out || out == INVALID_HANDLE_VALUE) && AttachConsole(ATTACH_PARENT_PROCESS)) {
        out = CreateFileW(L"CONOUT$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        message = "\n" + text;  // the prompt is already on this line
    }
    DWORD written = 0;
    if (out && out != INVALID_HANDLE_VALUE && WriteFile(out, message.data(), DWORD(message.size()), &written, nullptr)) return;
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_INFORMATION, "LAG", text.c_str(), nullptr);
#else
    std::fputs(text.c_str(), stdout);
#endif
}
