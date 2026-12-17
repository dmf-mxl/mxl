// SPDX-FileCopyrightText: 2026 Contributors to the Media eXchange Layer project.
//
// SPDX-License-Identifier: Apache-2.0

#include "TransferSizing.hpp"
#include "AudioSampleRange.hpp"

namespace mxl::lib::fabrics::ofi
{
    std::size_t maxIovsPerTransfer(DataLayout::Continuous const& layout) noexcept
    {
        return 1 + maxFragmentCount(layout);
    }

    bool needsStaging(DataLayout::Continuous const& layout, std::size_t txIovLimit, WriteOrdering ordering) noexcept
    {
        return (ordering == WriteOrdering::Unordered) && (maxIovsPerTransfer(layout) > txIovLimit);
    }
}
