// Finds, downloads and installs a newer LAG from the project's GitHub releases.
//
//   check()    asks GitHub for the newest release
//   download() fetches it, verifies it and unpacks it into <LAG>/update/new
//   install()  swaps the files; call it last, when nothing is playing
//
// Windows can't overwrite a program that is running, but it can rename one. So the
// old files move to <LAG>/update/old-VERSION, and the next start deletes them.
#pragma once

#include "lag_plugin.h"

#include <array>
#include <atomic>
#include <filesystem>
#include <mutex>
#include <thread>

class Updater {
public:
    explicit Updater(std::filesystem::path programFolder);  // also deletes what the last update left
    ~Updater();

    // These return at once and work in the background; follow along with status().
    void check();
    void download();  // only after check() found something
    void cancel();
    void wait();      // until the background work is done
    UpdateStatus status() const;

    // Throws std::runtime_error, with the old version back in place, if it fails.
    void install();
    void startProgram() const;  // the version that is on disk now

private:
    void start(UpdateStage stage, void (Updater::*work)());
    void findRelease();
    void fetchRelease();
    void set(UpdateStage stage, int percent = 0);

    const std::filesystem::path program_, work_;
    std::thread thread_;
    std::atomic<bool> cancel_ = false;
    mutable std::mutex mutex_;  // guards status_
    UpdateStatus status_;
    std::string tag_;           // of the release, such as "v0.2.0"
};

// "v1.2.3" or "1.2.3" -> {1, 2, 3}. Anything else, such as "v1.2.3-beta", is refused.
std::optional<std::array<int, 3>> parseVersion(const std::string& text);

// Moves every file in `from` to the same place in `to`. Files it replaces go to
// `backup`; other files in `to` stay. If anything fails, it undoes everything and throws.
void swapFiles(const std::filesystem::path& from, const std::filesystem::path& to, const std::filesystem::path& backup);
