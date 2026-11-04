#pragma once
// llfc_log.h : server logging entry (header-only, wraps spdlog).
// Usage: call llfc_log::Init("ChatServer") at the beginning of main(),
//        then log with LOG_INFO / LOG_WARN / LOG_ERROR / LOG_DEBUG.
// Output: colored console + logs/<name>.log rotated daily at 00:00.
#include <spdlog/spdlog.h>
#include <spdlog/sinks/stdout_color_sinks.h>
#include <spdlog/sinks/daily_file_sink.h>
#include <filesystem>
#include <string>
#include <chrono>
#include <memory>

namespace llfc_log {

inline void Init(const std::string& name,
                 spdlog::level::level_enum lvl = spdlog::level::debug) {
    // Create the log directory if missing (relative to the working directory).
    std::filesystem::create_directories("logs");

    // console sink + daily rotating file sink
    auto console_sink = std::make_shared<spdlog::sinks::stdout_color_sink_mt>();
    auto file_sink = std::make_shared<spdlog::sinks::daily_file_sink_mt>(
        "logs/" + name + ".log", 0, 0);

    spdlog::sinks_init_list sinks{ console_sink, file_sink };
    auto logger = std::make_shared<spdlog::logger>(name, sinks.begin(), sinks.end());
    logger->set_level(lvl);
    logger->flush_on(spdlog::level::info);   // flush immediately for info and above
    spdlog::set_default_logger(logger);
    spdlog::flush_every(std::chrono::seconds(3));  // fallback: flush every 3s
}

} // namespace llfc_log

#define LOG_DEBUG(...) spdlog::debug(__VA_ARGS__)
#define LOG_INFO(...)  spdlog::info(__VA_ARGS__)
#define LOG_WARN(...)  spdlog::warn(__VA_ARGS__)
#define LOG_ERROR(...) spdlog::error(__VA_ARGS__)
