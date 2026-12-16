// SPDX-FileCopyrightText: 2026 Contributors to the Media eXchange Layer project.
// SPDX-License-Identifier: Apache-2.0

#include "Exception.hpp"
#include "VerbsDevice.hpp"

// Built instead of VerbsDevice.cpp when MXL_ENABLE_FABRICS_IBVERBS_QUERY is OFF.

namespace mxl::lib::fabrics::ofi
{
    std::size_t queryVerbsMaxSge(std::string const& deviceName)
    {
        throw Exception::make(
            MXL_ERR_UNSUPPORTED_OPERATION, "Cannot query ibverbs device '{}': built without support for extended verbs device queries", deviceName);
    }
}
