// SPDX-FileCopyrightText: 2026 Contributors to the Media eXchange Layer project.
//
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstddef>
#include <cstdint>
#include <algorithm>
#include <memory>
#include <optional>
#include <span>
#include <vector>
#include <sys/uio.h>
#include <rdma/fabric.h>
#include "Completion.hpp"
#include "Domain.hpp"
#include "Endpoint.hpp"
#include "LocalRegion.hpp"
#include "RemoteRegion.hpp"

namespace mxl::lib::fabrics::ofi
{
    /** \brief One write of a transfer: the local regions are written back to back into a contiguous remote region. */
    struct RmaWrite
    {
        std::span<LocalRegion const> local;
        RemoteRegion remote;
    };

    /** \brief The writes of one transfer to one target.
     *
     * The immediate data is always transferred only with the last write. The target treats its completion as the end of the whole transfer.
     */
    struct RmaTransfer
    {
        std::span<RmaWrite const> writes;
        std::uint32_t immData;
    };

    /** \brief Check that a write can be split with iovLimit, and return the total size of its local regions.
     *
     * Throws an Exception if the write has no local regions, if iovLimit is 0, or if the local regions are larger than the remote region.
     */
    std::size_t validateWrite(RmaWrite const& write, std::size_t iovLimit);

    /** \brief Split a write into chunks of at most iovLimit local regions, and call fn for each chunk.
     *
     * The remote regions of the chunks follow each other from the start of RmaWrite::remote, and each is exactly as long as the local regions of its
     * chunk. Throws an Exception before calling fn if validateWrite() fails.
     */
    template<typename Fn>
    void forEachChunk(RmaWrite const& write, std::size_t iovLimit, Fn&& fn)
    {
        validateWrite(write, iovLimit);

        auto remoteOffset = std::size_t{0};
        for (auto begin = std::size_t{0}; begin < write.local.size(); begin += iovLimit)
        {
            auto const chunk = write.local.subspan(begin, std::min(iovLimit, write.local.size() - begin));

            auto byteSize = std::size_t{0};
            for (auto const& region : chunk)
            {
                byteSize += region.len;
            }

            fn(chunk, write.remote.sub(remoteOffset, byteSize), (begin + chunk.size()) == write.local.size());
            remoteOffset += byteSize;
        }
    }

    /** \brief Posts the writes of transfers to one target, and counts the writes that have not completed yet.
     *
     * Implementations decide how a transfer is posted, depending on the write ordering of the provider. A writer must not keep
     * references to the RmaTransfer passed to post() after post() returns.
     */
    class TransferWriter
    {
    public:
        explicit TransferWriter(Completion::Token token) noexcept;
        virtual ~TransferWriter() = default;

        TransferWriter(TransferWriter const&) = delete;
        TransferWriter& operator=(TransferWriter const&) = delete;

        /** \brief Register memory that the writer needs. The default does nothing. */
        virtual void registerMemory(std::shared_ptr<Domain> domain);

        /** \brief Post a transfer. */
        virtual void post(Endpoint const& ep, RmaTransfer const& transfer, ::fi_addr_t destAddr) = 0;

        /** \brief Count one completed write. */
        void onCompletion() noexcept;

        /** \brief Return true while writes are pending. */
        [[nodiscard]]
        bool hasPendingWork() const noexcept;

        /** \brief Forget all pending writes, and return how many there were. */
        std::size_t reset() noexcept;

    protected:
        /** \brief Post one write of at most tx iov_limit local regions, and count it as pending */
        void postChunk(Endpoint const& ep, std::span<LocalRegion const> local, RemoteRegion const& remote, ::fi_addr_t destAddr,
            std::optional<std::uint32_t> immData);

    private:
        Completion::Token _token;
        std::size_t _pending{0};
        std::vector<::iovec> _iovs; /**< A buffer of re-used iovecs */
        std::vector<void*> _descs;  /**< A buffer of re-used memory region descriptors */
    };

    /** \brief Posts all chunks of a transfer at once, with the immediate data on the last one.
     * This is only correct when the provider orders writes.
     */
    class DirectTransferWriter final : public TransferWriter
    {
    public:
        using TransferWriter::TransferWriter;

        void post(Endpoint const& ep, RmaTransfer const& transfer, ::fi_addr_t destAddr) override;
    };
}
