// SPDX-FileCopyrightText: 2026 Contributors to the Media eXchange Layer project.
//
// SPDX-License-Identifier: Apache-2.0

#include "StagedTransferWriter.hpp"
#include <cstring>
#include "Exception.hpp"

namespace mxl::lib::fabrics::ofi
{
    StagedTransferWriter::StagedTransferWriter(Completion::Token token, std::size_t entryCount, std::size_t entrySize, std::size_t immQueueCapacity)
        : TransferWriter{token, immQueueCapacity}
        , _ring{entryCount, entrySize}
    {}

    void StagedTransferWriter::registerMemory(std::shared_ptr<Domain> domain)
    {
        _ring.registerMemory(*domain, FI_WRITE);
    }

    void StagedTransferWriter::post(Endpoint const& ep, RmaTransfer const& transfer, ::fi_addr_t destAddr)
    {
        if (transfer.writes.size() != 1)
        {
            throw Exception::invalidArgument("A staged transfer must have exactly one write, it has {}.", transfer.writes.size());
        }

        auto const& write = transfer.writes.front();
        auto const byteSize = validateWrite(write, write.local.size());
        requireQueueRoom(1);
        if (write.local.size() <= ep.info().txIovLimit())
        {
            submitChunk(ep, write.local, write.remote.sub(0, byteSize), destAddr, transfer.immData);
            return;
        }

        auto const staged = stage(write);
        submitChunk(ep, std::span{&staged, 1}, write.remote.sub(0, staged.len), destAddr, transfer.immData);
    }

    LocalRegion StagedTransferWriter::stage(RmaWrite const& write)
    {
        auto const index = _ring.next();
        auto const entry = _ring.region(index);

        auto* dst = _ring.data(index);
        auto written = std::size_t{0};
        for (auto const& piece : write.local)
        {
            if ((written + piece.len) > _ring.entrySize())
            {
                throw Exception::invalidArgument("A write of more than {} bytes does not fit in a staging entry.", _ring.entrySize());
            }

            std::memcpy(dst + written, reinterpret_cast<void const*>(piece.addr), piece.len); // NOLINT(performance-no-int-to-ptr)
            written += piece.len;
        }

        return entry.sub(0, written);
    }
}
