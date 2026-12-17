// SPDX-FileCopyrightText: 2026 Contributors to the Media eXchange Layer project.
//
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>
#include <rdma/fabric.h>
#include "AudioBounceBuffer.hpp"
#include "DataLayout.hpp"
#include "Endpoint.hpp"
#include "Protocol.hpp"
#include "RegisteredRing.hpp"
#include "TransferWriter.hpp"

namespace mxl::lib::fabrics::ofi
{
    class RMASampleEgressProtocol /*final*/ : public EgressProtocol
    {
    public:
        /** \copydoc EgressProtocol::registerMemory()
         * \note With this protocol, the audio entry headers will get registered.
         */
        virtual void registerMemory(std::shared_ptr<Domain> domain) final;

        /** \copydoc EgressProtocol::transferGrain()
         *\note This is unsupported in this protocol since it is designed for audio data. Calling this function will result in an
         * Exception::invalidState being thrown.
         */
        virtual void transferGrain(Endpoint const& ep, std::uint64_t localIndex, std::uint64_t remoteIndex, std::uint32_t payloadOffset,
            SliceRange const& sliceRange, ::fi_addr_t destAddr = FI_ADDR_UNSPEC) final;

        /** \copydoc EgressProtocol::transferSamples() */
        virtual void transferSamples(Endpoint const& ep, std::uint64_t headIndex, std::size_t count, ::fi_addr_t destAddr = FI_ADDR_UNSPEC) final;

        /** \copydoc EgressProtocol::processCompletion() */
        virtual void processCompletion(Completion const&) final;

        /** \copydoc EgressProtocol::progress()
         * \note This posts any deferred writes that the TransferWriter still has queued, if any.
         */
        virtual void progress(Endpoint const& ep) final;

        /** \copydoc EgressProtocol::hasPendingWork() */
        [[nodiscard]]
        virtual bool hasPendingWork() const final;

        /** \copydoc EgressProtocol::reset() */
        virtual std::size_t reset() final;

    private:
        friend class RMASampleEgressProtocolTemplate;

    private:
        RMASampleEgressProtocol(TargetInfo info, DataLayout::Continuous dataLayout, LocalRegion localRegion, std::size_t bounceBufferEntryCount,
            std::unique_ptr<TransferWriter> writer);

    private:
        TargetInfo _remoteInfo;
        DataLayout::Continuous _layout;
        LocalRegion _localRegion;      /**< Registered local region corresponding to the user provided audio region.  */
        RegisteredRing _entryHeaders;  /**< One AudioEntryHeader per target bounce buffer entry. Its index is the index of the target entry. */
        std::vector<LocalRegion> _sgl; /**< Scatter-gather list of the current transfer. Reused, so transfers do not allocate. */
        std::unique_ptr<TransferWriter> _writer; /**< Posts the writes and counts the pending ones. */
    };

    /** \brief Template for creating an Egress protocol for RMA writer endpoint to handles transferring audio data to remote targets using remote
     * write operations.
     */
    class RMASampleEgressProtocolTemplate final : public EgressProtocolTemplate
    {
    public:
        RMASampleEgressProtocolTemplate(DataLayout::Continuous layout, Region region, WriteOrdering writeOrdering);

        virtual void registerMemory(std::shared_ptr<Domain> domain) override;
        virtual std::unique_ptr<EgressProtocol> createInstance(Completion::Token, TargetInfo remoteInfo) override;

    private:
        DataLayout::Continuous _layout;
        Region _region;                          /**< Region provided by the user. */
        WriteOrdering _writeOrdering;            /**< Write ordering of the selected provider. */
        std::size_t _txIovLimit{0};              /**< Tx iov_limit of the domain, read in registerMemory(). */
        std::optional<LocalRegion> _localRegion; /**< Registered local region corresponding to the user provided region. This is what will actually be
                                                    used for remote writes. */
    };
}
