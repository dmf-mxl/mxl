// SPDX-FileCopyrightText: 2026 Contributors to the Media eXchange Layer project.
// SPDX-License-Identifier: Apache-2.0

#include "VerbsDevice.hpp"
#include <cerrno>
#include <cstring>
#include <algorithm>
#include <memory>
#include <span>
#include <infiniband/verbs.h>
#include "Exception.hpp"

namespace mxl::lib::fabrics::ofi
{
    namespace
    {
        /** \brief Deleter that releases a list returned by ibv_get_device_list(). */
        struct DeviceListDeleter
        {
            void operator()(::ibv_device** list) const noexcept
            {
                ::ibv_free_device_list(list);
            }
        };

        /** \brief Deleter that closes a device context returned by ibv_open_device(). */
        struct ContextDeleter
        {
            void operator()(::ibv_context* context) const noexcept
            {
                ::ibv_close_device(context);
            }
        };
    }

    std::size_t queryVerbsMaxSge(std::string const& deviceName)
    {
        auto deviceCount = 0;
        auto const deviceList = std::unique_ptr<::ibv_device*, DeviceListDeleter>{::ibv_get_device_list(&deviceCount)};
        if (!deviceList)
        {
            throw Exception::internal("Failed to get the ibverbs device list: {}", std::strerror(errno));
        }

        auto const devices = std::span{deviceList.get(), static_cast<std::size_t>(deviceCount)};
        auto const device = std::ranges::find_if(devices, [&](::ibv_device* dev) { return deviceName == ::ibv_get_device_name(dev); });
        if (device == devices.end())
        {
            throw Exception::notFound("ibverbs device '{}' not found", deviceName);
        }

        auto const context = std::unique_ptr<::ibv_context, ContextDeleter>{::ibv_open_device(*device)};
        if (!context)
        {
            throw Exception::internal("Failed to open ibverbs device '{}': {}", deviceName, std::strerror(errno));
        }

        auto attr = ::ibv_device_attr{};
        if (auto const ret = ::ibv_query_device(context.get(), &attr); ret != 0)
        {
            throw Exception::internal("Failed to query ibverbs device '{}': {}", deviceName, std::strerror(ret));
        }

        if (attr.max_sge <= 0)
        {
            throw Exception::internal("ibverbs device '{}' reports an invalid max_sge of {}", deviceName, attr.max_sge);
        }

        return static_cast<std::size_t>(attr.max_sge);
    }
}
