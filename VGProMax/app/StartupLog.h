#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#pragma comment(lib, "Shell32.lib")
#pragma comment(lib, "Ole32.lib")
#pragma comment(lib, "Uuid.lib")

namespace vg::startup {
enum class Level { Info, Warning, Error, Fatal };
enum class Location { Disabled, ExeDirectory, LocalAppData, Unavailable };

namespace detail {
namespace fs = std::filesystem;

inline SRWLOCK logLock = SRWLOCK_INIT;
inline HANDLE productFile = INVALID_HANDLE_VALUE;
inline HANDLE stageFile = INVALID_HANDLE_VALUE;
inline std::atomic<Location> productLocation{Location::Disabled};
inline bool initialized = false;
inline DWORD productBytes = 0;
inline unsigned stageLines = 0;
inline bool fatalWritten = false;
inline constexpr DWORD maxProductBytes = 256 * 1024;
inline constexpr unsigned maxStageLines = 64;
inline constexpr std::size_t retainedLogs = 10;
inline constexpr std::wstring_view filePattern = L"vgpromax-########-######-###-pid##########.log";

struct LogLock {
    LogLock() noexcept { AcquireSRWLockExclusive(&logLock); }
    ~LogLock() { ReleaseSRWLockExclusive(&logLock); }
};

struct Line {
    char text[192];
    DWORD length = 0;

    void append(const char* part) noexcept {
        while (*part) text[length++] = *part++;
    }

    void number(unsigned long long value, unsigned width = 1) noexcept {
        char digits[20];
        unsigned count = 0;
        do {
            digits[count++] = static_cast<char>('0' + value % 10);
            value /= 10;
        } while (value || count < width);
        while (count) text[length++] = digits[--count];
    }
};

inline bool isLetter(char value) noexcept {
    return (value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z');
}

inline bool validCode(const char* code) noexcept {
    if (!code || !isLetter(*code)) return false;
    for (unsigned index = 1; code[index]; ++index) {
        const char value = code[index];
        if (index >= 80 || (!isLetter(value) && !(value >= '0' && value <= '9') &&
                            value != '.' && value != '_' && value != '-' && value != ':'))
            return false;
    }
    return true;
}

inline const char* levelName(Level level) noexcept {
    switch (level) {
    case Level::Warning: return "WARN";
    case Level::Error: return "ERROR";
    case Level::Fatal: return "FATAL";
    default: return "INFO";
    }
}

inline void appendDate(Line& line, const SYSTEMTIME& time, const char* separator) noexcept {
    line.number(time.wYear, 4);
    line.append(separator);
    line.number(time.wMonth, 2);
    line.append(separator);
    line.number(time.wDay, 2);
}

inline void appendTime(Line& line, const SYSTEMTIME& time, const char* separator) noexcept {
    line.number(time.wHour, 2);
    line.append(separator);
    line.number(time.wMinute, 2);
    line.append(separator);
    line.number(time.wSecond, 2);
}

inline bool writeLine(HANDLE file, const Line& line) noexcept {
    DWORD written = 0;
    return WriteFile(file, line.text, line.length, &written, nullptr) && written == line.length;
}

inline void closeFile(HANDLE& file) noexcept {
    if (file != INVALID_HANDLE_VALUE) {
        CloseHandle(file);
        file = INVALID_HANDLE_VALUE;
    }
}

inline HANDLE createFile(const fs::path& path) noexcept {
    return CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW,
                       FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, nullptr);
}

inline void writeStage(const char* code, bool stagePrefix = false) noexcept {
    if (stageFile == INVALID_HANDLE_VALUE || stageLines >= maxStageLines) return;
    Line line;
    if (stagePrefix) line.append("stage ");
    line.append(code);
    line.append("\n");
    if (writeLine(stageFile, line)) ++stageLines;
    else closeFile(stageFile);
}

inline bool writeProduct(Level level, const char* code, std::optional<long long> value = {}) noexcept {
    if (productFile == INVALID_HANDLE_VALUE) return true;
    if (level != Level::Fatal && productBytes >= maxProductBytes - 2 * sizeof(Line{}.text)) return true;

    SYSTEMTIME time{};
    GetLocalTime(&time);
    Line line;
    appendDate(line, time, "-");
    line.append("T");
    appendTime(line, time, ":");
    line.append(".");
    line.number(time.wMilliseconds, 3);
    line.append(" ");
    line.append(levelName(level));
    line.append(" ");
    line.append(code);
    line.append(" pid=");
    line.number(GetCurrentProcessId());
    line.append(" tid=");
    line.number(GetCurrentThreadId());
    if (value) {
        line.append(" value=");
        const auto magnitude = static_cast<unsigned long long>(*value);
        if (*value < 0) line.append("-");
        line.number(*value < 0 ? 0 - magnitude : magnitude);
    }
    line.append("\n");
    if (!writeLine(productFile, line)) return false;
    productBytes += line.length;
    return true;
}

inline void record(Level level, const char* code, std::optional<long long> value = {}) noexcept {
    if (!writeProduct(level, code, value)) {
        closeFile(productFile);
        writeStage("error.log.write-failed");
        OutputDebugStringW(L"VGProMax: product log write failed.\n");
    }
}

inline fs::path absolutePath(std::wstring path) {
    std::replace(path.begin(), path.end(), L'/', L'\\');
    if (path.starts_with(L"\\\\.\\") || !fs::path(path).is_absolute()) return {};
    if (path.starts_with(L"\\\\?\\")) return fs::path(path);
    path = fs::path(path).lexically_normal().native();
    if (path.starts_with(L"\\\\")) return fs::path(L"\\\\?\\UNC\\" + path.substr(2));
    return fs::path(L"\\\\?\\" + path);
}

inline fs::path exeLogDirectory() {
    std::wstring path(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (!length || length >= path.size()) return {};
    path.resize(length);
    const auto exe = absolutePath(std::move(path));
    return exe.empty() ? fs::path{} : exe.parent_path() / L"log";
}

inline fs::path localLogDirectory() {
    PWSTR native = nullptr;
    const HRESULT result = SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &native);
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> storage(native, CoTaskMemFree);
    if (FAILED(result) || !native) return {};
    const auto local = absolutePath(native);
    return local.empty() ? fs::path{} : local / L"VGProMax" / L"log";
}

inline std::wstring fileName() {
    SYSTEMTIME time{};
    GetLocalTime(&time);
    Line name;
    name.append("vgpromax-");
    appendDate(name, time, "");
    name.append("-");
    appendTime(name, time, "");
    name.append("-");
    name.number(time.wMilliseconds, 3);
    name.append("-pid");
    name.number(GetCurrentProcessId(), 10);
    name.append(".log");
    std::wstring result;
    result.reserve(name.length);
    for (DWORD index = 0; index < name.length; ++index)
        result.push_back(static_cast<wchar_t>(static_cast<unsigned char>(name.text[index])));
    return result;
}

inline bool isProductName(std::wstring_view name) noexcept {
    if (name.size() != filePattern.size()) return false;
    for (std::size_t index = 0; index < name.size(); ++index) {
        if (filePattern[index] == L'#' ? name[index] < L'0' || name[index] > L'9'
                                       : name[index] != filePattern[index]) return false;
    }
    return true;
}

inline void pruneLogs(const fs::path& directory, const fs::path& current) {
    struct OldLog { fs::path path; fs::file_time_type modified; };
    std::vector<OldLog> logs;
    std::error_code scanError;
    for (fs::directory_iterator entry(directory, scanError), end; !scanError && entry != end; entry.increment(scanError)) {
        const auto& path = entry->path();
        if (path == current || !isProductName(path.filename().native())) continue;
        const auto attributes = GetFileAttributesW(path.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES || attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))
            continue;
        std::error_code timeError;
        const auto modified = entry->last_write_time(timeError);
        if (!timeError) logs.push_back({path, modified});
    }
    std::sort(logs.begin(), logs.end(), [](const auto& left, const auto& right) { return left.modified > right.modified; });
    for (std::size_t index = retainedLogs - 1; index < logs.size(); ++index)
        DeleteFileW(logs[index].path.c_str());
}

inline bool openProduct(const fs::path& directory, const std::wstring& name, Location location) {
    if (directory.empty()) return false;
    std::error_code error;
    fs::create_directories(directory, error);
    if (error) return false;
    const auto path = directory / name;
    productFile = createFile(path);
    if (productFile == INVALID_HANDLE_VALUE) return false;
    const bool fallback = location == Location::LocalAppData;
    if (!writeProduct(fallback ? Level::Warning : Level::Info,
                      fallback ? "warning.log.fallback-localappdata" : "log.opened")) {
        closeFile(productFile);
        DeleteFileW(path.c_str());
        return false;
    }
    productLocation = location;
    if (fallback) writeStage("warning.log.fallback-localappdata");
    try { pruneLogs(directory, path); } catch (...) {}
    return true;
}

inline void openStage() {
    const DWORD size = GetEnvironmentVariableW(L"VGPRO_STARTUP_LOG", nullptr, 0);
    if (!size) return;
    std::wstring path(size, L'\0');
    const DWORD length = GetEnvironmentVariableW(L"VGPRO_STARTUP_LOG", path.data(), size);
    if (!length || length >= size) return;
    path.resize(length);
    const auto absolute = absolutePath(std::move(path));
    if (!absolute.empty()) stageFile = createFile(absolute);
}
}

inline Location openLog() noexcept {
    using namespace detail;
    const LogLock lock;
    if (initialized) return productLocation.load(std::memory_order_relaxed);
    initialized = true;
    try { openStage(); } catch (...) {}

    wchar_t option[2]{};
    if (GetEnvironmentVariableW(L"VGPRO_LOG", option, 2) == 1 && option[0] == L'0')
        return Location::Disabled;

    try {
        if (openProduct(exeLogDirectory(), fileName(), Location::ExeDirectory)) return Location::ExeDirectory;
    } catch (...) {}
    try {
        if (openProduct(localLogDirectory(), fileName(), Location::LocalAppData)) return Location::LocalAppData;
    } catch (...) {}
    productLocation = Location::Unavailable;
    writeStage("error.log.unavailable");
    return Location::Unavailable;
}

inline const wchar_t* locationNotice() noexcept {
    switch (detail::productLocation.load(std::memory_order_relaxed)) {
    case Location::LocalAppData: return L"软件目录无法写入，诊断日志位于 %LOCALAPPDATA%\\VGProMax\\log。";
    case Location::Unavailable: return L"无法写入诊断日志：请检查软件目录下的 log 和 %LOCALAPPDATA%\\VGProMax\\log。";
    default: return L"";
    }
}

inline void fatal(const char* code, std::optional<long long> value = {}) noexcept {
    using namespace detail;
    if (!validCode(code) || !TryAcquireSRWLockExclusive(&logLock)) return;
    if (!fatalWritten) {
        fatalWritten = true;
        writeProduct(Level::Fatal, code, value);
        writeStage(code);
    }
    ReleaseSRWLockExclusive(&logLock);
}

inline void event(Level level, const char* code, std::optional<long long> value = {}) noexcept {
    using namespace detail;
    if (level == Level::Fatal) {
        fatal(code, value);
        return;
    }
    if (!validCode(code)) return;
    const LogLock lock;
    record(level, code, value);
}

inline void mark(const char* stage, std::optional<long long> value = {}) noexcept {
    using namespace detail;
    const std::string_view text(stage ? stage : "");
    const bool stagePrefix = text.starts_with("stage ");
    const char* code = stagePrefix ? stage + 6 : stage;
    if (!validCode(code)) return;
    if (text.starts_with("fatal.")) {
        fatal(code, value);
        return;
    }
    const auto level = text.starts_with("error.") ? Level::Error :
                       text.starts_with("warning.") ? Level::Warning : Level::Info;
    const LogLock lock;
    record(level, code, value);
    writeStage(code, stagePrefix);
}

inline void closeLog() noexcept {
    using namespace detail;
    const LogLock lock;
    closeFile(productFile);
    closeFile(stageFile);
}
}
