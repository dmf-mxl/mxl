// SPDX-FileCopyrightText: 2026 Contributors to the Media eXchange Layer project.
//
// SPDX-License-Identifier: Apache-2.0

#include "TransferSizing.hpp"
#include <algorithm>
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

    std::size_t deferredWriteCapacity(DataLayout::Discrete const& layout, WriteOrdering ordering) noexcept
    {
        if (ordering == WriteOrdering::Ordered)
        {
            return 0;
        }
        return maxDeferredGrainTransfers * std::max(layout.activePlaneCount(), std::size_t{1});
    }

    std::size_t deferredWriteCapacity(DataLayout::Continuous const&, std::size_t bounceBufferEntryCount, WriteOrdering ordering) noexcept
    {
        if (ordering == WriteOrdering::Ordered)
        {
            return 0;
        }
        return std::max(bounceBufferEntryCount, std::size_t{2}) - 1;
    }
}
