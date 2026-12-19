// SPDX-FileCopyrightText: 2026 Contributors to the Media eXchange Layer project.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <string_view>
#include <rdma/fabric.h>

namespace mxl::tests
{
    /** \brief Return true if libfabric has the shm provider. */
    [[nodiscard]]
    inline bool isShmProviderAvailable()
    {
        auto* info = static_cast<::fi_info*>(nullptr);
        if (::fi_getinfo(FI_VERSION(FI_MAJOR_VERSION, FI_MINOR_VERSION), nullptr, nullptr, 0, nullptr, &info) != 0)
        {
            return false;
        }

        auto found = false;
        for (auto const* entry = info; entry != nullptr; entry = entry->next)
        {
            if (std::string_view{entry->fabric_attr->prov_name} == "shm")
            {
                found = true;
                break;
            }
        }
        ::fi_freeinfo(info);
        return found;
    }
}
