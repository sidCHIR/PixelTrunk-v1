#include "platform/diagnostics_log.hpp"
#include "platform/windows_platform.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifdef _WIN32
#include <windows.h>
#include <dbghelp.h>
#else
#include <csignal>
#include <execinfo.h>
#include <fcntl.h>
#include <sys/syscall.h>
#include <unistd.h>
namespace { unsigned long GetCurrentThreadId() { return static_cast<unsigned long>(::syscall(SYS_gettid)); } }
#endif

#include <QDateTime>
#include <QString>
#include <QtGlobal>

#include <cstdio>
#include <filesystem>
#include <mutex>

namespace iao::platform {

namespace {

constexpr std::uintmax_t kMaxLogBytes = 2ULL * 1024 * 1024;
constexpr int kKeepRotated = 3;

std::mutex g_log_mutex;
std::FILE* g_log = nullptr;
std::wstring g_log_path;
std::wstring g_log_dir;
QtMessageHandler g_prev_handler = nullptr;

#ifndef _WIN32
int g_log_fd = -1;  // the log's descriptor, for the crash-signal handler
#endif

FILE* openLogFile(const std::wstring& path) {
#ifdef _WIN32
    return _wfopen(path.c_str(), L"ab");
#else
    return std::fopen(wideToUtf8(path).c_str(), "ab");
#endif
}

void rotateIfNeededLocked() {
    std::error_code ec;
    const auto sz = std::filesystem::file_size(g_log_path, ec);
    if (ec || sz < kMaxLogBytes) return;
    if (g_log != nullptr) {
        std::fclose(g_log);
        g_log = nullptr;
    }
    for (int i = kKeepRotated - 1; i >= 1; --i) {
        const std::wstring from = g_log_path + L"." + std::to_wstring(i);
        const std::wstring to = g_log_path + L"." + std::to_wstring(i + 1);
        std::filesystem::remove(to, ec);
        std::filesystem::rename(from, to, ec);
    }
    std::filesystem::rename(g_log_path, g_log_path + L".1", ec);
    g_log = openLogFile(g_log_path);
#ifndef _WIN32
    g_log_fd = g_log ? ::fileno(g_log) : -1;
#endif
}

const char* levelName(QtMsgType t) {
    switch (t) {
        case QtDebugMsg: return "DEBUG";
        case QtInfoMsg: return "INFO ";
        case QtWarningMsg: return "WARN ";
        case QtCriticalMsg: return "ERROR";
        case QtFatalMsg: return "FATAL";
    }
    return "?    ";
}

void messageHandler(QtMsgType type, const QMessageLogContext& ctx, const QString& msg) {
    {
        std::lock_guard lk(g_log_mutex);
        if (g_log != nullptr) {
            rotateIfNeededLocked();
            if (g_log != nullptr) {
                const QByteArray ts = QDateTime::currentDateTime().toString(Qt::ISODateWithMs).toUtf8();
                const QByteArray text = msg.toUtf8();
                std::fprintf(g_log, "%s [%s] t%lu %s%s%s\n", ts.constData(), levelName(type),
                             static_cast<unsigned long>(GetCurrentThreadId()), ctx.category ? ctx.category : "",
                             ctx.category ? ": " : "", text.constData());
                if (type != QtDebugMsg && type != QtInfoMsg) std::fflush(g_log);
            }
        }
    }
    if (g_prev_handler != nullptr && type >= QtWarningMsg) {
        g_prev_handler(type, ctx, msg);
    }
}

#ifdef _WIN32
LONG WINAPI crashHandler(EXCEPTION_POINTERS* info) {
    // Keep this path allocation-light: the process is in an unknown state.
    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t name[96];
    std::swprintf(name, 96, L"\\crash-%04u%02u%02u-%02u%02u%02u.dmp", st.wYear, st.wMonth, st.wDay, st.wHour,
                  st.wMinute, st.wSecond);
    const std::wstring path = g_log_dir + name;
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f != INVALID_HANDLE_VALUE) {
        MINIDUMP_EXCEPTION_INFORMATION mei{};
        mei.ThreadId = GetCurrentThreadId();
        mei.ExceptionPointers = info;
        mei.ClientPointers = FALSE;
        MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), f,
                          static_cast<MINIDUMP_TYPE>(MiniDumpWithThreadInfo | MiniDumpWithIndirectlyReferencedMemory),
                          &mei, nullptr, nullptr);
        CloseHandle(f);
    }
    {
        std::lock_guard lk(g_log_mutex);
        if (g_log != nullptr) {
            std::fprintf(g_log, "FATAL unhandled exception 0x%08lx; minidump written to log folder\n",
                         static_cast<unsigned long>(info && info->ExceptionRecord ? info->ExceptionRecord->ExceptionCode : 0));
            std::fflush(g_log);
        }
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
#else
// Linux: on a fatal signal, append the signal and a raw backtrace to the log (async-signal-safe calls only: write and
// backtrace_symbols_fd), then re-raise with the default action so the system still records the crash.
void crashSignal(int sig) {
    if (g_log_fd >= 0) {
        char msg[64];
        const int n = std::snprintf(msg, sizeof msg, "FATAL signal %d; backtrace:\n", sig);
        if (n > 0) (void)::write(g_log_fd, msg, static_cast<size_t>(n));
        void* frames[64];
        const int count = ::backtrace(frames, 64);
        ::backtrace_symbols_fd(frames, count, g_log_fd);
    }
    std::signal(sig, SIG_DFL);
    std::raise(sig);
}
#endif

}  // namespace

void installDiagnostics(const std::wstring& data_dir, const char* app_version) {
    std::lock_guard lk(g_log_mutex);
    if (g_log != nullptr) return;
    g_log_dir = normalizeSeparators(data_dir) + nat(L"\\logs");
    std::error_code ec;
    std::filesystem::create_directories(g_log_dir, ec);
    g_log_path = g_log_dir + nat(L"\\pixeltrunk.log");
    g_log = openLogFile(g_log_path);
    if (g_log == nullptr) {
        g_log_path.clear();
        return;
    }
    std::fprintf(g_log, "---- PixelTrunk %s started (pid %lu) ----\n", app_version ? app_version : "?",
#ifdef _WIN32
                 static_cast<unsigned long>(GetCurrentProcessId()));
#else
                 static_cast<unsigned long>(::getpid()));
#endif
    std::fflush(g_log);
    g_prev_handler = qInstallMessageHandler(messageHandler);
#ifdef _WIN32
    SetUnhandledExceptionFilter(crashHandler);
#else
    g_log_fd = ::fileno(g_log);
    for (int sig : {SIGSEGV, SIGABRT, SIGBUS, SIGFPE, SIGILL}) std::signal(sig, crashSignal);
#endif
}

std::wstring diagnosticsLogPath() {
    std::lock_guard lk(g_log_mutex);
    return g_log_path;
}

void shutdownDiagnostics() {
    qInstallMessageHandler(g_prev_handler);
    std::lock_guard lk(g_log_mutex);
    if (g_log != nullptr) {
        std::fprintf(g_log, "---- PixelTrunk exited cleanly ----\n");
        std::fclose(g_log);
        g_log = nullptr;
    }
}

}  // namespace iao::platform
