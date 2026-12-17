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

    std::size_t maxWritesPerTransfer(DataLayout const& layout, std::size_t txIovLimit, WriteOrdering ordering)
    {
        if (layout.isDiscrete())
        {
            return std::max(layout.asDiscrete().activePlaneCount(), std::size_t{1});
        }

        auto const& continuous = layout.asContinuous();
        if (needsStaging(continuous, txIovLimit, ordering))
        {
            return 1;
        }

        auto const iovLimit = std::max(txIovLimit, std::size_t{1});
        return (maxIovsPerTransfer(continuous) + iovLimit - 1) / iovLimit;
    }

    std::size_t initiatorCqDepth(DataLayout const& layout, std::size_t txSize, std::size_t txIovLimit, WriteOrdering ordering)
    {
        return std::max(txSize, defaultTransfersPerProgress * maxWritesPerTransfer(layout, txIovLimit, ordering));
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
