// SPDX-FileCopyrightText: 2026 Contributors to the Media eXchange Layer project.
//
// SPDX-License-Identifier: Apache-2.0

#include "TransferWriter.hpp"
#include <utility>
#include "Exception.hpp"

namespace mxl::lib::fabrics::ofi
{
    std::size_t validateWrite(RmaWrite const& write, std::size_t iovLimit)
    {
        if (write.local.empty())
        {
            throw Exception::invalidArgument("A write needs at least one local region.");
        }
        if (iovLimit == 0)
        {
            throw Exception::invalidArgument("The iov limit must be greater than 0.");
        }

        auto byteSize = std::size_t{0};
        for (auto const& region : write.local)
        {
            byteSize += region.len;
        }

        if (byteSize > write.remote.len)
        {
            throw Exception::invalidArgument("Local region group is too large for the remote region.");
        }

        return byteSize;
    }

    TransferWriter::TransferWriter(Completion::Token token, std::size_t immQueueCapacity)
        : _token{token}
    {
        if (immQueueCapacity > 0)
        {
            _queue.emplace(immQueueCapacity);
        }
    }

    void TransferWriter::registerMemory(std::shared_ptr<Domain>)
    {}

    void TransferWriter::postDeferred(Endpoint const& ep)
    {
        if (!_queue)
        {
            return;
        }

        while (!_queue->empty())
        {
            auto const& chunk = _queue->front();
            if (chunk.immData && (_pending > 0))
            {
                return;
            }

            try
            {
                postChunk(ep, chunk.local, chunk.remote, chunk.destAddr, chunk.immData);
            }
            catch (Exception const& e)
            {
                if (e.status() == MXL_ERR_NOT_READY)
                {
                    return;
                }

                _queue->pop();
                throw;
            }

            _queue->pop();
        }
    }

    void TransferWriter::onCompletion() noexcept
    {
        if (_pending > 0)
        {
            --_pending;
        }
    }

    bool TransferWriter::hasPendingWork() const noexcept
    {
        return (_pending > 0) || (_queue && !_queue->empty());
    }

    std::size_t TransferWriter::reset() noexcept
    {
        if (_queue)
        {
            _queue->clear();
        }
        return std::exchange(_pending, 0);
    }

    void TransferWriter::requireQueueRoom(std::size_t chunkCount) const
    {
        if (_queue && (chunkCount > _queue->available()))
        {
            throw Exception::make(MXL_ERR_NOT_READY,
                "A transfer of {} writes does not fit in the queue, {} of {} writes are queued.",
                chunkCount,
                _queue->size(),
                _queue->capacity());
        }
    }

    void TransferWriter::submitChunk(Endpoint const& ep, std::span<LocalRegion const> local, RemoteRegion const& remote, ::fi_addr_t destAddr,
        std::optional<std::uint32_t> immData)
    {
        if (!_queue)
        {
            postChunk(ep, local, remote, destAddr, immData);
            return;
        }

        if (!_queue->empty() || (immData && (_pending > 0)))
        {
            _queue->push(local, remote, destAddr, immData);
            return;
        }

        try
        {
            postChunk(ep, local, remote, destAddr, immData);
        }
        catch (Exception const& e)
        {
            if (e.status() != MXL_ERR_NOT_READY)
            {
                throw;
            }

            _queue->push(local, remote, destAddr, immData);
        }
    }

    void TransferWriter::postChunk(Endpoint const& ep, std::span<LocalRegion const> local, RemoteRegion const& remote, ::fi_addr_t destAddr,
        std::optional<std::uint32_t> immData)
    {
        _iovs.clear();
        _descs.clear();
        for (auto const& region : local)
        {
            _iovs.push_back(region.toIovec());
            _descs.push_back(region.desc);
        }

        ep.write(_token, _iovs, _descs, remote, destAddr, immData);
        ++_pending;
    }

    void DirectTransferWriter::post(Endpoint const& ep, RmaTransfer const& transfer, ::fi_addr_t destAddr)
    {
        if (transfer.writes.empty())
        {
            throw Exception::invalidArgument("A transfer needs at least one write.");
        }

        auto const iovLimit = ep.info().txIovLimit();
        auto chunkCount = std::size_t{0};
        for (auto const& write : transfer.writes)
        {
            validateWrite(write, iovLimit);
            chunkCount += (write.local.size() + iovLimit - 1) / iovLimit;
        }
        requireQueueRoom(chunkCount);

        for (auto const& write : transfer.writes)
        {
            auto const isLastWrite = (&write == &transfer.writes.back());
            forEachChunk(write,
                iovLimit,
                [&](std::span<LocalRegion const> local, RemoteRegion const& remote, bool isLastChunk)
                {
                    auto const immData = (isLastWrite && isLastChunk) ? std::make_optional(transfer.immData) : std::nullopt;
                    submitChunk(ep, local, remote, destAddr, immData);
                });
        }
    }
}
