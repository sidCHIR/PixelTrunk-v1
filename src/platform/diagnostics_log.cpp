#include "platform/diagnostics_log.hpp"
#include "platform/windows_platform.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <dbghelp.h>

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
    g_log = _wfopen(g_log_path.c_str(), L"ab");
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

}  // namespace

void installDiagnostics(const std::wstring& data_dir, const char* app_version) {
    std::lock_guard lk(g_log_mutex);
    if (g_log != nullptr) return;
    g_log_dir = normalizeSeparators(data_dir) + L"\\logs";
    std::error_code ec;
    std::filesystem::create_directories(g_log_dir, ec);
    g_log_path = g_log_dir + L"\\pixeltrunk.log";
    g_log = _wfopen(g_log_path.c_str(), L"ab");
    if (g_log == nullptr) {
        g_log_path.clear();
        return;
    }
    std::fprintf(g_log, "---- PixelTrunk %s started (pid %lu) ----\n", app_version ? app_version : "?",
                 static_cast<unsigned long>(GetCurrentProcessId()));
    std::fflush(g_log);
    g_prev_handler = qInstallMessageHandler(messageHandler);
    SetUnhandledExceptionFilter(crashHandler);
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
