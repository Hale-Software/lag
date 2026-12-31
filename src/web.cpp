#include "web.h"

#include <cstdint>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winhttp.h>
#include <bcrypt.h>

namespace {
    struct CloseInternet {
        using pointer = HINTERNET;
        void operator()(HINTERNET h) const { WinHttpCloseHandle(h); }
    };
    using Internet = std::unique_ptr<void, CloseInternet>;

    [[noreturn]] void fail(const char* what) {
        const DWORD error = GetLastError();
        if (error == ERROR_WINHTTP_NAME_NOT_RESOLVED || error == ERROR_WINHTTP_CANNOT_CONNECT)
            throw std::runtime_error("can't reach the update server, are you online?");
        throw std::runtime_error(std::string(what) + " (Windows error " + std::to_string(error) + ")");
    }

    class Response {
    public:
        explicit Response(const std::string& address, bool followRedirects = true) {
            const std::wstring url(address.begin(), address.end());  // ours are always ASCII
            URL_COMPONENTS parts{};
            parts.dwStructSize = sizeof parts;
            parts.dwHostNameLength = parts.dwUrlPathLength = DWORD(-1);  // point into `url`
            if (!WinHttpCrackUrl(url.c_str(), 0, 0, &parts)) fail("bad update address");
            const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);

            session_.reset(WinHttpOpen(L"LAG/" LAG_VERSION, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, 0));
            if (!session_) fail("can't go online");
            // Short, because closing LAG waits for whatever is still running.
            WinHttpSetTimeouts(session_.get(), 5000, 5000, 10000, 10000);
            connection_.reset(WinHttpConnect(session_.get(), host.c_str(), parts.nPort, 0));
            if (!connection_) fail("can't connect");
            // Follows redirects, but never from https to http.
            request_.reset(WinHttpOpenRequest(connection_.get(), L"GET", parts.lpszUrlPath, nullptr, nullptr, nullptr,
                parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0));
            if (!request_) fail("can't connect");
            DWORD off = WINHTTP_DISABLE_REDIRECTS;
            if (!followRedirects && !WinHttpSetOption(request_.get(), WINHTTP_OPTION_DISABLE_FEATURE, &off, sizeof off))
                fail("can't connect");
            if (!WinHttpSendRequest(request_.get(), nullptr, 0, nullptr, 0, 0, 0) || !WinHttpReceiveResponse(request_.get(), nullptr))
                fail("the update server didn't answer");
            if (const uint64_t status = number(WINHTTP_QUERY_STATUS_CODE); status != 200 && (followRedirects || status / 100 != 3))
                throw std::runtime_error("the update server answered with error " + std::to_string(status));
        }

        uint64_t length() const { return number(WINHTTP_QUERY_CONTENT_LENGTH); }  // 0 = unknown

        std::string location() const {
            wchar_t text[2048];
            DWORD size = sizeof text;
            if (!WinHttpQueryHeaders(request_.get(), WINHTTP_QUERY_LOCATION, nullptr, text, &size, nullptr)) return "";
            std::string result;
            for (const wchar_t* c = text; *c; ++c) result += *c < 128 ? char(*c) : '?';
            return result;
        }

        size_t read(char* buffer, size_t size) {  // 0 = done
            DWORD n = 0;
            if (!WinHttpReadData(request_.get(), buffer, DWORD(size), &n)) fail("the connection broke");
            return n;
        }

    private:
        uint64_t number(DWORD header) const {
            wchar_t text[32];
            DWORD size = sizeof text;
            if (!WinHttpQueryHeaders(request_.get(), header, nullptr, text, &size, nullptr)) return 0;
            return wcstoull(text, nullptr, 10);
        }
        Internet session_, connection_, request_;  // closed in reverse order
    };

    class Sha256 {
    public:
        Sha256() {
            if (BCryptOpenAlgorithmProvider(&algorithm_, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0 ||
                BCryptCreateHash(algorithm_, &hash_, nullptr, 0, nullptr, 0, 0) < 0)
                throw std::runtime_error("SHA-256 isn't available");
        }
        ~Sha256() {
            BCryptDestroyHash(hash_);
            BCryptCloseAlgorithmProvider(algorithm_, 0);
        }
        void add(char* data, size_t size) {
            if (BCryptHashData(hash_, reinterpret_cast<PUCHAR>(data), ULONG(size), 0) < 0) throw std::runtime_error("SHA-256 failed");
        }
        std::string hex() {
            UCHAR bytes[32];
            if (BCryptFinishHash(hash_, bytes, sizeof bytes, 0) < 0) throw std::runtime_error("SHA-256 failed");
            std::string text;
            for (UCHAR b : bytes) {
                text += "0123456789abcdef"[b >> 4];
                text += "0123456789abcdef"[b & 15];
            }
            return text;
        }

    private:
        BCRYPT_ALG_HANDLE algorithm_ = nullptr;
        BCRYPT_HASH_HANDLE hash_ = nullptr;
    };
}  // namespace

std::string web::redirect(const std::string& url) { return Response(url, false).location(); }

std::string web::getText(const std::string& url) {
    Response response(url);
    std::string text;
    char buffer[4096];
    while (size_t n = response.read(buffer, sizeof buffer)) {
        text.append(buffer, n);
        if (text.size() > 1 << 20) throw std::runtime_error("the update server sent too much");
    }
    return text;
}

std::string web::download(const std::string& url, const std::filesystem::path& file, const std::function<bool(int)>& progress) {
    Response response(url);
    std::ofstream out(file, std::ios::binary);
    Sha256 hash;
    std::vector<char> buffer(64 * 1024);
    const uint64_t total = response.length();
    uint64_t done = 0;
    while (size_t n = response.read(buffer.data(), buffer.size())) {
        hash.add(buffer.data(), n);
        out.write(buffer.data(), std::streamsize(n));
        done += n;
        if (!progress(total ? int(done * 100 / total) : 0)) throw std::runtime_error("cancelled");
    }
    out.close();
    if (!out) throw std::runtime_error("can't save the download, is the disk full?");
    return hash.hex();
}

#else
// Only Windows gets packages, see CMakeLists.txt.
std::string web::redirect(const std::string&) { throw std::runtime_error("updating only works on Windows"); }
std::string web::getText(const std::string&) { throw std::runtime_error("updating only works on Windows"); }
std::string web::download(const std::string&, const std::filesystem::path&, const std::function<bool(int)>&) {
    throw std::runtime_error("updating only works on Windows");
}
#endif
