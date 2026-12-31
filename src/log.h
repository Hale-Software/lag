// Keeps the latest messages in memory, and passes them on to the terminal and a file.
#pragma once

#include "lag_log.h"

#include <deque>
#include <fstream>
#include <mutex>

class AppLog final : public Log {
public:
    // Makes logInfo() and friends work, and collects SDL's own messages too.
    static AppLog& start();

    bool openFile(const std::string& path);  // UTF-8; replaces an existing file

    void write(LogLevel level, const std::string& source, const std::string& text) override;
    std::vector<LogEntry> read(uint64_t& next) const override;

private:
    AppLog() = default;

    std::mutex outputMutex_;       // held while writing, which can be slow
    std::ofstream file_;           // guarded by outputMutex_
    mutable std::mutex m_;         // held only briefly, so read() never waits for a terminal
    std::deque<LogEntry> entries_; // guarded by m_
    uint64_t first_ = 0;           // guarded by m_: number of the message at the front
};
