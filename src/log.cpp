#include "log.h"

#include <SDL3/SDL_log.h>

#include <algorithm>
#include <filesystem>

namespace {
    constexpr size_t kMaxEntries = 5000;

    void SDLCALL fromSdl(void* log, int, SDL_LogPriority priority, const char* message) {
        const LogLevel level = priority >= SDL_LOG_PRIORITY_ERROR ? LogLevel::Error
            : priority == SDL_LOG_PRIORITY_WARN ? LogLevel::Warning
            : priority == SDL_LOG_PRIORITY_INFO ? LogLevel::Info
            : LogLevel::Debug;
        static_cast<AppLog*>(log)->write(level, "sdl", message);
    }

    void toTerminal(const LogEntry& e) {
        if (e.level == LogLevel::Debug) return;
        const SDL_LogPriority priority = e.level == LogLevel::Error ? SDL_LOG_PRIORITY_ERROR
            : e.level == LogLevel::Warning ? SDL_LOG_PRIORITY_WARN
            : SDL_LOG_PRIORITY_INFO;
        // On Windows this also finds the terminal LAG was started from.
        SDL_GetDefaultLogOutputFunction()(nullptr, SDL_LOG_CATEGORY_APPLICATION, priority, (e.source + ": " + e.text).c_str());
    }
}  // namespace

AppLog& AppLog::start() {
    // Never deleted: threads that plugins leave behind may write until the very end.
    static AppLog* log = new AppLog;
    theLog = log;
    SDL_SetLogOutputFunction(fromSdl, log);
    return *log;
}

bool AppLog::openFile(const std::string& path) {
    std::lock_guard lock(outputMutex_);
    file_.open(std::filesystem::path(std::u8string(path.begin(), path.end())));
    return file_.is_open();
}

void AppLog::write(LogLevel level, const std::string& source, const std::string& text) {
    // Libraries like to end their messages with a line break.
    LogEntry e{ {}, level, source, text.substr(0, text.find_last_not_of(" \r\n") + 1) };
    if (e.text.empty()) return;

    std::lock_guard output(outputMutex_);  // also keeps messages in order
    e.time = std::chrono::system_clock::now();
    if (file_.is_open()) file_ << logLine(e) << std::endl;  // flush: a crash must not lose anything
    toTerminal(e);

    std::lock_guard lock(m_);
    entries_.push_back(std::move(e));
    if (entries_.size() > kMaxEntries) {
        entries_.pop_front();
        ++first_;
    }
}

std::vector<LogEntry> AppLog::read(uint64_t& next) const {
    std::lock_guard lock(m_);
    const uint64_t end = first_ + entries_.size();
    const uint64_t from = std::clamp(next, first_, end);
    next = end;
    return { entries_.begin() + std::ptrdiff_t(from - first_), entries_.end() };
}
