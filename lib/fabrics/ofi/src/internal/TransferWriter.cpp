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

    TransferWriter::TransferWriter(Completion::Token token) noexcept
        : _token{token}
    {}

    void TransferWriter::registerMemory(std::shared_ptr<Domain>)
    {}

    void TransferWriter::onCompletion() noexcept
    {
        if (_pending > 0)
        {
            --_pending;
        }
    }

    bool TransferWriter::hasPendingWork() const noexcept
    {
        return _pending > 0;
    }

    std::size_t TransferWriter::reset() noexcept
    {
        return std::exchange(_pending, 0);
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
        for (auto const& write : transfer.writes)
        {
            auto const isLastWrite = (&write == &transfer.writes.back());
            forEachChunk(write,
                iovLimit,
                [&](std::span<LocalRegion const> local, RemoteRegion const& remote, bool isLastChunk)
                {
                    auto const immData = (isLastWrite && isLastChunk) ? std::make_optional(transfer.immData) : std::nullopt;
                    postChunk(ep, local, remote, destAddr, immData);
                });
        }
    }
}
