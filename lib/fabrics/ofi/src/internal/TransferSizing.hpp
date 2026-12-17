// SPDX-FileCopyrightText: 2026 Contributors to the Media eXchange Layer project.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstddef>
#include "DataLayout.hpp"

namespace mxl::lib::fabrics::ofi
{
    /** \brief Whether RMA writes to one target become visible there in the order they were posted.
     *
     * The egress protocols split one transfer into several writes and put the immediate data on the last one. A target treats that
     * completion as the end of the transfer, which is only correct with Ordered. With Unordered, the egress protocols must make sure
     * that the write with immediate data becomes visible after all data of the transfer.
     */
    enum class WriteOrdering
    {
        Ordered,
        Unordered,
    };

    /** \brief Return the largest number of local regions in one sample transfer: the entry header and the fragments of all channels. */
    [[nodiscard]]
    std::size_t maxIovsPerTransfer(DataLayout::Continuous const& layout) noexcept;

    /** \brief Return true when sample transfers must be copied into a staging buffer before they are posted.
     *
     * This is the case when writes are unordered and a transfer can have more local regions than the tx iov_limit, because splitting it
     * into several writes would let the target observe the last write before others.
     */
    [[nodiscard]]
    bool needsStaging(DataLayout::Continuous const& layout, std::size_t txIovLimit, WriteOrdering ordering) noexcept;

    /** \brief The number of grain transfers to one target that can wait in the queue of a TransferWriter. */
    constexpr inline auto maxDeferredGrainTransfers = std::size_t{64};

    /** \brief Return the queue capacity in writes of a grain TransferWriter: 0 with ordered writes, otherwise maxDeferredGrainTransfers
     * transfers of one write per active plane. */
    [[nodiscard]]
    std::size_t deferredWriteCapacity(DataLayout::Discrete const& layout, WriteOrdering ordering) noexcept;

    /** \brief Return the queue capacity in writes of a sample TransferWriter: 0 with ordered writes, otherwise one less than the number of
     * target bounce buffer entries, at least 1. */
    [[nodiscard]]
    std::size_t deferredWriteCapacity(DataLayout::Continuous const& layout, std::size_t bounceBufferEntryCount, WriteOrdering ordering) noexcept;
}
