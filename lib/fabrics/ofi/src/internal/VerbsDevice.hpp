// SPDX-FileCopyrightText: 2026 Contributors to the Media eXchange Layer project.
//
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstddef>
#include <string>

namespace mxl::lib::fabrics::ofi
{
    /** \brief Query libibverbs for the maximum number of scatter-gather entries per work request of a device.
     * \param deviceName The ibverbs device name. For the verbs provider this is fi_info::domain_attr::name.
     * \throws Exception when the device is not found or cannot be queried, or when libibverbs support is not built in.
     */
    [[nodiscard]]
    std::size_t queryVerbsMaxSge(std::string const& deviceName);
}
