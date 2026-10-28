#pragma once
// llfc_log.h : 服务端统一日志入口（header-only，基于 spdlog）
// 用法：main() 开头调用 llfc_log::Init("ChatServer") 初始化，
//       之后用 LOG_INFO / LOG_WARN / LOG_ERROR / LOG_DEBUG 打日志。
// 输出：控制台（彩色）+ 文件 logs/<name>.log（每天 0 点轮转）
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
    // 日志目录不存在则创建（基于运行目录，如 build/logs/）
    std::filesystem::create_directories("logs");

    // 控制台 sink + 按天轮转文件 sink
    auto console_sink = std::make_shared<spdlog::sinks::stdout_color_sink_mt>();
    auto file_sink = std::make_shared<spdlog::sinks::daily_file_sink_mt>(
        "logs/" + name + ".log", 0, 0);

    spdlog::sinks_init_list sinks{ console_sink, file_sink };
    auto logger = std::make_shared<spdlog::logger>(name, sinks.begin(), sinks.end());
    logger->set_level(lvl);
    logger->flush_on(spdlog::level::info);   // info 及以上立即刷盘
    spdlog::set_default_logger(logger);
    spdlog::flush_every(std::chrono::seconds(3));  // 兜底：每 3 秒刷一次
}

} // namespace llfc_log

#define LOG_DEBUG(...) spdlog::debug(__VA_ARGS__)
#define LOG_INFO(...)  spdlog::info(__VA_ARGS__)
#define LOG_WARN(...)  spdlog::warn(__VA_ARGS__)
#define LOG_ERROR(...) spdlog::error(__VA_ARGS__)
