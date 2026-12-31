#include "updater.h"

#include "web.h"

#include <chrono>
#include <stdexcept>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace fs = std::filesystem;

namespace {
    // The names CPack gives them, see CMakeLists.txt.
    const std::string kPackage = "lag-windows-x64.zip";
    const std::string kChecksum = kPackage + ".sha256";
    const std::string kReleases = LAG_UPDATE_URL "/releases";

    // Virus scanners like to hold on to new files for a moment, so try for a while.
    void moveFile(const fs::path& from, const fs::path& to) {
        for (int attempt = 1;; ++attempt) {
            std::error_code ec;
            fs::rename(from, to, ec);
            if (!ec) return;
            if (attempt == 20)
                throw std::runtime_error("can't replace " + to.filename().string() + " (" + ec.message() + ")");
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    }

#ifdef _WIN32
    PROCESS_INFORMATION startProcess(const fs::path& exe, const std::wstring& arguments, DWORD flags) {
        std::wstring command = L"\"" + exe.wstring() + L"\"" + arguments;
        STARTUPINFOW si{};
        si.cb = sizeof si;
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, flags, nullptr, nullptr, &si, &pi))
            throw std::runtime_error("can't start " + exe.filename().string() + " (Windows error " + std::to_string(GetLastError()) + ")");
        CloseHandle(pi.hThread);
        return pi;
    }

    // Windows 10 and later come with a tar that reads zip files. It refuses paths
    // that lead out of the folder.
    void unpack(const fs::path& zip, const fs::path& folder) {
        wchar_t system[MAX_PATH];
        const UINT length = GetSystemDirectoryW(system, MAX_PATH);
        if (length == 0 || length >= MAX_PATH) throw std::runtime_error("can't find the Windows folder");
        const auto pi = startProcess(fs::path(system) / "tar.exe",
            L" -xf \"" + zip.wstring() + L"\" -C \"" + folder.wstring() + L"\"", CREATE_NO_WINDOW);
        DWORD result = 1;
        WaitForSingleObject(pi.hProcess, INFINITE);
        GetExitCodeProcess(pi.hProcess, &result);
        CloseHandle(pi.hProcess);
        if (result != 0) throw std::runtime_error("can't unpack the download");
    }
#else
    void unpack(const fs::path&, const fs::path&) { throw std::runtime_error("updating only works on Windows"); }
#endif
}  // namespace

std::optional<std::array<int, 3>> parseVersion(const std::string& text) {
    std::array<int, 3> v{};
    size_t i = !text.empty() && text[0] == 'v' ? 1 : 0;
    for (size_t part = 0; part < v.size(); ++part) {
        if (part > 0 && (i >= text.size() || text[i++] != '.')) return std::nullopt;
        const size_t first = i;
        for (; i < text.size() && text[i] >= '0' && text[i] <= '9'; ++i) v[part] = v[part] * 10 + (text[i] - '0');
        if (i == first || i - first > 6) return std::nullopt;
    }
    return i == text.size() ? std::optional(v) : std::nullopt;
}

void swapFiles(const fs::path& from, const fs::path& to, const fs::path& backup) {
    std::vector<fs::path> files;  // listed first, because moving files changes the folder
    for (const auto& entry : fs::recursive_directory_iterator(from))
        if (entry.is_regular_file()) files.push_back(entry.path().lexically_relative(from));

    std::vector<std::pair<fs::path, fs::path>> done;  // from, to
    auto move = [&](const fs::path& a, const fs::path& b) {
        fs::create_directories(b.parent_path());
        moveFile(a, b);
        done.emplace_back(a, b);
        };
    try {
        for (const fs::path& file : files) {
            if (fs::exists(to / file)) move(to / file, backup / file);
            move(from / file, to / file);
        }
    }
    catch (const std::exception& e) {
        std::string error = e.what();
        for (auto it = done.rbegin(); it != done.rend(); ++it) {
            try {
                moveFile(it->second, it->first);
            }
            catch (const std::exception& undo) {
                error += std::string("; ") + undo.what();
            }
        }
        throw std::runtime_error(error);
    }
}

Updater::Updater(fs::path programFolder) : program_(std::move(programFolder)), work_(program_ / "update") {
    // The version we replaced may still be closing. Then the next start gets it.
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(work_, ec)) {
        std::error_code ignored;
        if (entry.path().filename().string().starts_with("old-")) fs::remove_all(entry.path(), ignored);
    }
    fs::remove(work_, ec);  // only works if it is empty
}

Updater::~Updater() {
    cancel_ = true;
    wait();
}

void Updater::check() { start(UpdateStage::Checking, &Updater::findRelease); }

void Updater::download() {
    if (status().stage == UpdateStage::Available) start(UpdateStage::Downloading, &Updater::fetchRelease);
}

void Updater::cancel() { cancel_ = true; }

void Updater::wait() {
    if (thread_.joinable()) thread_.join();
}

UpdateStatus Updater::status() const {
    std::lock_guard lock(mutex_);
    return status_;
}

void Updater::set(UpdateStage stage, int percent) {
    std::lock_guard lock(mutex_);
    status_.stage = stage;
    status_.percent = percent;
}

void Updater::start(UpdateStage stage, void (Updater::*work)()) {
    const UpdateStage now = status().stage;
    if (now == UpdateStage::Checking || now == UpdateStage::Downloading) return;  // already busy
    wait();
    cancel_ = false;
    set(stage);
    thread_ = std::thread([this, work] {
        try {
            (this->*work)();
        }
        catch (const std::exception& e) {
            std::lock_guard lock(mutex_);
            status_.stage = cancel_ ? UpdateStage::Idle : UpdateStage::Failed;
            status_.error = e.what();
        }
        });
}

void Updater::findRelease() {
    // GitHub sends /releases/latest on to /releases/tag/v1.2.3, or to /releases if
    // there are none. Drafts and pre-releases don't count. A renamed repository
    // adds a step in between.
    const std::string marker = "/releases/tag/";
    std::string url = kReleases + "/latest";
    size_t at = std::string::npos;
    for (int step = 0; step < 5 && !url.empty() && at == std::string::npos; ++step) {
        url = web::redirect(url);
        at = url.find(marker);
    }
    if (at == std::string::npos) throw std::runtime_error("no release has been published yet");
    tag_ = url.substr(at + marker.size());
    const auto newest = parseVersion(tag_);
    if (!newest) throw std::runtime_error("the newest release has an odd version: " + tag_);

    const bool newer = *newest > *parseVersion(LAG_VERSION);
    std::lock_guard lock(mutex_);
    status_.version = tag_[0] == 'v' ? tag_.substr(1) : tag_;
    status_.stage = newer ? UpdateStage::Available : UpdateStage::UpToDate;
}

void Updater::fetchRelease() {
    const fs::path fresh = work_ / "new", zip = work_ / kPackage;
    std::error_code ec;
    fs::remove_all(fresh, ec);
    if (!ec) fs::create_directories(fresh, ec);
    if (ec) throw std::runtime_error("LAG can't write to its own folder. Get the new version from " + kReleases);

    const std::string base = kReleases + "/download/" + tag_ + "/";
    const std::string expected = web::getText(base + kChecksum).substr(0, 64);  // "HASH  FILE"
    const std::string actual = web::download(base + kPackage, zip, [this](int percent) {
        set(UpdateStage::Downloading, percent);
        return !cancel_;
        });
    if (actual != expected) {
        fs::remove(zip, ec);
        throw std::runtime_error("the download is damaged, please try again");
    }
    unpack(zip, fresh);
    fs::remove(zip, ec);
    if (!fs::exists(fresh / "lag.exe")) throw std::runtime_error("the download has no lag.exe in it");
    if (cancel_) throw std::runtime_error("cancelled");
    set(UpdateStage::Ready, 100);
}

void Updater::install() {
    if (status().stage != UpdateStage::Ready) throw std::runtime_error("there is no update to install");
    const fs::path fresh = work_ / "new";
    // A second LAG may have started its own download into the same folder.
    if (!fs::exists(fresh / "lag.exe")) throw std::runtime_error("the downloaded files are gone");
    swapFiles(fresh, program_, work_ / ("old-" LAG_VERSION));
    std::error_code ec;
    fs::remove_all(fresh, ec);
    set(UpdateStage::Idle);
}

void Updater::startProgram() const {
#ifdef _WIN32
    CloseHandle(startProcess(program_ / "lag.exe", L"", 0).hProcess);
#endif
}
