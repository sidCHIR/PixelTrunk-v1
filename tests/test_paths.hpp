#pragma once

// Tests spell paths the Windows way (base + L"\\sub\\file.png"). IAO_P turns those separators into the native one, so
// the same tests run on Linux, where a backslash is an ordinary file-name character. On Windows it changes nothing.

#include <string>

inline std::wstring IAO_P(std::wstring s) {
#ifndef _WIN32
    for (wchar_t& c : s)
        if (c == L'\\') c = L'/';
    // A Windows absolute path ("C:/ws/a.png") becomes a Linux absolute one ("/C/ws/a.png"), so code that resolves
    // relative paths against the current folder treats it the same way on both systems.
    if (s.size() >= 3 && ((s[0] >= L'A' && s[0] <= L'Z') || (s[0] >= L'a' && s[0] <= L'z')) && s[1] == L':' && s[2] == L'/')
        s = L"/" + s.substr(0, 1) + s.substr(2);
#endif
    return s;
}

#include <QString>

// Same as IAO_P for an expected value written as a QString.
inline QString IAO_QP(const QString& s) { return QString::fromStdWString(IAO_P(s.toStdWString())); }
