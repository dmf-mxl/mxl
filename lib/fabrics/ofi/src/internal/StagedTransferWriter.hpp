// SPDX-FileCopyrightText: 2026 Contributors to the Media eXchange Layer project.
//
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include "RegisteredRing.hpp"
#include "TransferWriter.hpp"

namespace mxl::lib::fabrics::ofi
{
    /** \brief Transfer writer for providers without write ordering, for transfers that consist of a single write.
     *
     * When the write has more local regions than the tx iov_limit, it would be split into several writes, and the target could see the
     * last one before the others. Such a write is copied into a staging buffer and posted as one write instead. Writes that fit are
     * posted without a copy.
     *
     * The staging buffer has entryCount entries of entrySize bytes, which are used in turn. An entry is reused after entryCount staged
     * transfers. This assumes that the write from its previous use has completed by then. The completions carry no per-write id and can
     * arrive out of order, so this is not checked. The target bounce buffer makes the same assumption for its entries.
     *
     * The local regions must be host memory.
     */
    class StagedTransferWriter final : public TransferWriter
    {
    public:
        StagedTransferWriter(Completion::Token token, std::size_t entryCount, std::size_t entrySize);

        /** \brief Register the staging buffer. */
        void registerMemory(std::shared_ptr<Domain> domain) override;

        /** \brief Post a transfer. Throws an Exception if the transfer has more than one write. */
        void post(Endpoint const& ep, RmaTransfer const& transfer, ::fi_addr_t destAddr) override;

    private:
        /** \brief Copy the local regions of a write into the next staging entry, and return the filled part of the entry. */
        [[nodiscard]]
        LocalRegion stage(RmaWrite const& write);

        RegisteredRing _ring;
    };
}
