// SPDX-FileCopyrightText: 2026 Contributors to the Media eXchange Layer project.
// SPDX-License-Identifier: Apache-2.0

#include "FILogging.hpp"
#include <cctype>
#include <cstdlib>
#include <algorithm>
#include <atomic>
#include <string_view>
#include <rdma/fabric.h>
#include <rdma/fi_ext.h>
#include <rdma/providers/fi_log.h>
#include <spdlog/common.h>
#include "spdlog/spdlog.h"
#include "Exception.hpp"
#include "FabricVersion.hpp"

namespace mxl::lib::fabrics::ofi
{
    namespace
    {
        constexpr auto fiLogLevelStrings = std::array<std::pair<std::string_view, ::fi_log_level>, 4>{
            {{"trace", FI_LOG_TRACE}, {"debug", FI_LOG_DEBUG}, {"info", FI_LOG_INFO}, {"warn", FI_LOG_WARN}}
        };

        static int fiLogEnabled(const struct fi_provider* prov, enum fi_log_level level, enum fi_log_subsys subsys, std::uint64_t flags);
        static int fiLogReady(const struct fi_provider* prov, enum fi_log_level level, enum fi_log_subsys subsys, std::uint64_t flags,
            std::uint64_t* showtime);
        void fiLog(const struct fi_provider* prov, enum fi_log_level level, enum fi_log_subsys subsys, char const*, int line, char const* msgIn);

        std::atomic<::fi_log_level> fiLevel{FI_LOG_WARN};

        ::fi_log_level fiLogLevelFromEnv()
        {
            auto const* fiLogLevelCStr = ::getenv("FI_LOG_LEVEL");
            if (fiLogLevelCStr == nullptr)
            {
                return FI_LOG_WARN;
            }

            auto fiLogLevelStr = std::string{fiLogLevelCStr};
            std::ranges::transform(fiLogLevelStr, fiLogLevelStr.begin(), [](unsigned char const c) { return std::tolower(c); });
            auto it = std::ranges::find_if(fiLogLevelStrings,
                [&fiLogLevelStr](std::pair<std::string_view, ::fi_log_level> const& item) { return fiLogLevelStr == item.first; });
            return (it != fiLogLevelStrings.end()) ? it->second : FI_LOG_WARN;
        }

        /** \brief Imports the mxl logging callbacks into libfabric for the lifetime of the object.
         * libfabric keeps calling the imported callbacks until the fid passed to fi_import_log
         * is closed, so the fid closed in the destructor
         */
        class FILogging
        {
        public:
            FILogging()
                : _ops{
                      .size = sizeof(::fi_ops_log),
                      .enabled = &fiLogEnabled,
                      .ready = &fiLogReady,
                      .log = &fiLog,
                  }
                , _logging{
                      .fid = ::fid{},
                      .ops = &_ops,
                  }
            {
                fiLevel.store(fiLogLevelFromEnv(), std::memory_order_relaxed);
                fiCall(::fi_import_log, "Failed to initialize logging", fiVersion(), 0, &_logging);
            }

            // Restores libfabric's default logger. Without this, libfabric calls fiLog from
            // its destructor fi_fini, after spdlog's registry is destroyed.
            ~FILogging()
            {
                ::fi_close(&_logging.fid);
            }

            FILogging(FILogging const&) = delete;
            FILogging(FILogging&&) = delete;
            FILogging& operator=(FILogging const&) = delete;
            FILogging& operator=(FILogging&&) = delete;

        private:
            ::fi_ops_log _ops;
            ::fid_logging _logging;
        };

        char const* fiLogSubsystemName(enum fi_log_subsys subsys)
        {
            switch (subsys)
            {
                case FI_LOG_CORE:    return "core";
                case FI_LOG_FABRIC:  return "fabric";
                case FI_LOG_DOMAIN:  return "domain";
                case FI_LOG_EP_CTRL: return "ep_ctrl";
                case FI_LOG_EP_DATA: return "ep_data";
                case FI_LOG_AV:      return "av";
                case FI_LOG_CQ:      return "cq";
                case FI_LOG_EQ:      return "eq";
                case FI_LOG_MR:      return "mr";
                case FI_LOG_CNTR:    return "cntr";
                default:             return "";
            }
        }

        spdlog::level::level_enum fiLevelToSpdlogLevel(enum fi_log_level level)
        {
            switch (level)
            {
                case FI_LOG_WARN:  return spdlog::level::warn;
                case FI_LOG_TRACE: return spdlog::level::trace;
                case FI_LOG_INFO:  return spdlog::level::info;
                case FI_LOG_DEBUG: return spdlog::level::debug;
                default:           return spdlog::level::warn;
            }
        }

        int fiLogEnabled(const struct fi_provider*, enum fi_log_level level, enum fi_log_subsys, std::uint64_t)
        {
            auto const configured = fiLevel.load(std::memory_order_relaxed);
            return (level <= configured) || (configured == FI_LOG_TRACE);
        }

        int fiLogReady(const struct fi_provider*, enum fi_log_level, enum fi_log_subsys, std::uint64_t, std::uint64_t*)
        {
            return 0;
        }

        void fiLog(const struct fi_provider* prov, enum fi_log_level level, enum fi_log_subsys subsys, char const*, int line, char const* msgIn)
        {
            auto msg = std::string{msgIn};
            if (msg.ends_with('\n'))
            {
                msg.pop_back();
            }

            spdlog::log(
                {fmt::format("libfabric:{}:{}", fiLogSubsystemName(subsys), prov->name).c_str(), line, ""}, fiLevelToSpdlogLevel(level), "{}", msg);
        }

    }

    void fiInitLogging()
    {
        // Create spdlog's registry before FILogging so FILogging's destructor closes the imported
        // logger while spdlog still exists (reverse order destruction).
        static_cast<void>(spdlog::default_logger_raw());
        static auto const logging = FILogging{};
    }
}
