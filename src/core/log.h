#pragma once

#include <cstdio>
#include <mutex>
#include <string_view>

namespace voxel::log {

enum class Level {
    Debug,
    Info,
    Warn,
    Error
};

inline std::mutex& mutex() {
    static std::mutex m;
    return m;
}

inline const char* levelTag(Level lvl) {
    switch (lvl) {
        case Level::Debug: return "DEBUG";
        case Level::Info:  return "INFO ";
        case Level::Warn:  return "WARN ";
        case Level::Error: return "ERROR";
    }
    return "INFO ";
}

template <typename... Args>
inline void write(Level lvl, const char* fmt, Args... args) {
    std::lock_guard<std::mutex> lock(mutex());
    FILE* stream = (lvl == Level::Error || lvl == Level::Warn) ? stderr : stdout;
    std::fprintf(stream, "[%s] ", levelTag(lvl));
    if constexpr (sizeof...(Args) == 0) {
        std::fputs(fmt, stream);
    } else {
        std::fprintf(stream, fmt, args...);
    }
    std::fputc('\n', stream);
    std::fflush(stream);
}

template <typename... Args>
inline void debug(const char* fmt, Args... args) {
#ifndef NDEBUG
    write(Level::Debug, fmt, args...);
#else
    (void)fmt;
    ((void)args, ...);
#endif
}

template <typename... Args>
inline void info(const char* fmt, Args... args) {
    write(Level::Info, fmt, args...);
}

template <typename... Args>
inline void warn(const char* fmt, Args... args) {
    write(Level::Warn, fmt, args...);
}

template <typename... Args>
inline void error(const char* fmt, Args... args) {
    write(Level::Error, fmt, args...);
}

} // namespace voxel::log
