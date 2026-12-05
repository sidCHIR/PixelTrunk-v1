#pragma once

#include <string>

namespace iao::platform {

// Production diagnostics for field issues:
//  * routes qDebug/qInfo/qWarning/qCritical/qFatal into <data_dir>\logs\pixeltrunk.log
//    (UTF-8, timestamped, thread id, size-rotated: 2 MB x 3 files);
//  * writes a minidump to <data_dir>\logs\crash-<timestamp>.dmp on an unhandled exception, so a crash
//    report can be symbolized against the matching PDB.
// Both are best-effort and never throw. Safe to call once, early in main().
void installDiagnostics(const std::wstring& data_dir, const char* app_version);

// Path of the active log file (empty if logging is unavailable).
std::wstring diagnosticsLogPath();

// Flushes and closes the log (called on orderly shutdown).
void shutdownDiagnostics();

}  // namespace iao::platform
