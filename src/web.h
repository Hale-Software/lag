// Just enough HTTP for the updater. Uses what Windows has built in; throws
// std::runtime_error with a readable message when something goes wrong.
#pragma once

#include <filesystem>
#include <functional>
#include <string>

namespace web {
    std::string redirect(const std::string& url);  // where `url` sends us, or empty if it is a page
    std::string getText(const std::string& url);   // for small files

    // Saves `url` as `file` and returns its SHA-256 in lowercase hex. `progress`
    // gets 0 to 100, or stops the download by returning false.
    std::string download(const std::string& url, const std::filesystem::path& file,
                         const std::function<bool(int percent)>& progress);
}
