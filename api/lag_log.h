// The log, shared by the player and its plugins. From any thread:
//
//   logWarning("wav", "No data in " + path);
//
// The first argument says who is speaking. The Qt interface shows the log in a
// window, and --log-file writes it to disk.
#pragma once

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <string>
#include <vector>

enum class LogLevel { Error, Warning, Info, Debug };  // most important first

struct LogEntry {
    std::chrono::system_clock::time_point time;
    LogLevel level = LogLevel::Info;
    std::string source, text;
};

class Log {
public:
    virtual void write(LogLevel level, const std::string& source, const std::string& text) = 0;
    // Returns the messages from number `next` on, and moves `next` past them, so
    // calling it again gives only new ones. Start at 0. The oldest may be gone.
    virtual std::vector<LogEntry> read(uint64_t& next) const = 0;

protected:
    ~Log() = default;
};

// Every plugin has its own copy of this pointer. LAG_PLUGIN sets it.
inline Log* theLog = nullptr;

inline void logError(const std::string& source, const std::string& text) { theLog->write(LogLevel::Error, source, text); }
inline void logWarning(const std::string& source, const std::string& text) { theLog->write(LogLevel::Warning, source, text); }
inline void logInfo(const std::string& source, const std::string& text) { theLog->write(LogLevel::Info, source, text); }
inline void logDebug(const std::string& source, const std::string& text) { theLog->write(LogLevel::Debug, source, text); }

// "2026-12-30 23:38:01.042 warning  ffmpeg: h264: no frame!", in local time
inline std::string logLine(const LogEntry& e) {
    static constexpr const char* names[] = { "error", "warning", "info", "debug" };
    const std::time_t seconds = std::chrono::system_clock::to_time_t(e.time);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(e.time.time_since_epoch()).count() % 1000;
    std::tm t{};
#ifdef _WIN32
    localtime_s(&t, &seconds);
#else
    localtime_r(&seconds, &t);
#endif
    char date[32], start[64];
    std::strftime(date, sizeof date, "%Y-%m-%d %H:%M:%S", &t);
    std::snprintf(start, sizeof start, "%s.%03d %-8s ", date, int(ms), names[int(e.level)]);
    return start + e.source + ": " + e.text;
}
