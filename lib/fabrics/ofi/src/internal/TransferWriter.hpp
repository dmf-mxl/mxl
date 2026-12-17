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
#include "WriteQueue.hpp"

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
     * Implementations decide how a transfer is split into chunks. A writer must not keep references to the RmaTransfer passed to post()
     * after post() returns.
     *
     * When the provider does not order writes, the writer is created with a queue capacity greater than 0. The chunk that carries the
     * immediate data is then posted only after all earlier writes to the target have completed, and it is queued until then. While the
     * queue is not empty, all chunks of later transfers are queued behind it. The target therefore sees the immediate data of each
     * transfer after the data of that transfer and of all earlier ones, and in posting order. postDeferred() posts the queued chunks
     * that are ready and must be called after completions were processed.
     */
    class TransferWriter
    {
    public:
        /** \brief Create a writer. With immQueueCapacity 0, chunks are posted at once. Otherwise up to immQueueCapacity chunks can be
         * queued.
         */
        explicit TransferWriter(Completion::Token token, std::size_t immQueueCapacity = 0);
        virtual ~TransferWriter() = default;

        TransferWriter(TransferWriter const&) = delete;
        TransferWriter& operator=(TransferWriter const&) = delete;

        /** \brief Register memory that the writer needs. The default does nothing.
         */
        virtual void registerMemory(std::shared_ptr<Domain> domain);

        /** \brief Post a transfer. Throws an Exception with MXL_ERR_NOT_READY, before anything is posted, when the queue has no room
         * for all chunks of the transfer.
         */
        virtual void post(Endpoint const& ep, RmaTransfer const& transfer, ::fi_addr_t destAddr) = 0;

        /** \brief Post the queued chunks that no longer have to wait.
         *
         * When the provider is busy (MXL_ERR_NOT_READY), the chunk stays queued for the next call. On other errors the chunk is
         * dropped and the exception is passed on.
         */
        void postDeferred(Endpoint const& ep);

        /** \brief Count one completed write.
         */
        void onCompletion() noexcept;

        /** \brief Return true while writes are pending or chunks are queued.
         */
        [[nodiscard]]
        bool hasPendingWork() const noexcept;

        /** \brief Drop the queued chunks, forget all pending writes, and return how many writes were pending.
         */
        std::size_t reset() noexcept;

        /** \brief Throw an Exception with MXL_ERR_NOT_READY if chunkCount more chunks might not fit in the queue. Does nothing without
         * a queue. */
        void requireQueueRoom(std::size_t chunkCount) const;

    protected:
        /** \brief Post one chunk of at most tx iov_limit local regions, or queue it. See the class description.
         *
         * With a queue, a chunk that the provider refuses with MXL_ERR_NOT_READY is queued and posted by a later postDeferred().
         */
        void submitChunk(Endpoint const& ep, std::span<LocalRegion const> local, RemoteRegion const& remote, ::fi_addr_t destAddr,
            std::optional<std::uint32_t> immData);

    private:
        /** \brief Post one chunk and count it as pending.
         */
        void postChunk(Endpoint const& ep, std::span<LocalRegion const> local, RemoteRegion const& remote, ::fi_addr_t destAddr,
            std::optional<std::uint32_t> immData);

        Completion::Token _token;
        std::size_t _pending{0};
        std::vector<::iovec> _iovs;       /**< A buffer of re-used iovecs */
        std::vector<void*> _descs;        /**< A buffer of re-used memory region descriptors */

        std::optional<WriteQueue> _queue; /**< Chunks that wait for earlier writes. Only set when the provider does not order writes. */
    };

    /** \brief Splits each write of a transfer into chunks of at most tx iov_limit local regions, with the immediate data on the last
     * chunk of the last write.
     */
    class DirectTransferWriter final : public TransferWriter
    {
    public:
        using TransferWriter::TransferWriter;

        void post(Endpoint const& ep, RmaTransfer const& transfer, ::fi_addr_t destAddr) override;
    };
}
