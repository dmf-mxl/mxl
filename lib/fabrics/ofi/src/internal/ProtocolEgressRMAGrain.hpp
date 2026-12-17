// SPDX-FileCopyrightText: 2026 Contributors to the Media eXchange Layer project.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <memory>
#include <optional>
#include <vector>
#include <rdma/fabric.h>
#include "DataLayout.hpp"
#include "Endpoint.hpp"
#include "Protocol.hpp"
#include "TransferWriter.hpp"

namespace mxl::lib::fabrics::ofi
{
    class RMAGrainEgressProtocol /*final*/ : public EgressProtocol
    {
    public:
        /** \copydoc EgressProtocol::registerMemory()
         * \note The grain regions are registered by the template.
         */
        virtual void registerMemory(std::shared_ptr<Domain> domain) final;

        /** \copydoc EgressProtocol::transferGrain()
         */
        virtual void transferGrain(Endpoint const& ep, std::uint64_t localIndex, std::uint64_t remoteIndex, std::uint32_t payloadOffset,
            SliceRange const& sliceRange, ::fi_addr_t destAddr = FI_ADDR_UNSPEC) final;

        /** \copydoc EgressProtocol::transferSamples()
         * \note This is unsupported in this protocol since it is designed for grain data. Calling this function will result in an
         * Exception::invalidState being thrown.
         */
        virtual void transferSamples(Endpoint const&, std::uint64_t, std::size_t, ::fi_addr_t) final;

        /** \copydoc EgressProtocol::processCompletion()
         */
        virtual void processCompletion(Completion const&) final;

        /** \copydoc EgressProtocol::progress()
         * \note This posts any deferred writes that the TransferWriter still has queued, if any.
         */
        virtual void progress(Endpoint const& ep) final;

        /** \copydoc EgressProtocol::hasPendingWork()
         */
        [[nodiscard]]
        virtual bool hasPendingWork() const final;

        /** \copydoc EgressProtocol::reset()
         */
        virtual std::size_t reset() final;

    private:
        friend class RMAGrainEgressProtocolTemplate;

        RMAGrainEgressProtocol(TargetInfo info, DataLayout::Discrete dataLayout, std::vector<LocalRegion> localRegions,
            std::unique_ptr<TransferWriter> writer);

    private:
        TargetInfo _remoteInfo;
        DataLayout::Discrete _layout;
        std::vector<LocalRegion> _localRegions;
        std::unique_ptr<TransferWriter> _writer; /**< Posts the writes and counts the pending ones. */
    };

    /** \brief Template for creating an Egress protocol for RMA writer endpoint to handle transferring grains to remote targets using remote write
     * operations.
     */
    class RMAGrainEgressProtocolTemplate final : public EgressProtocolTemplate
    {
    public:
        RMAGrainEgressProtocolTemplate(DataLayout::Discrete layout, std::vector<Region> regions, WriteOrdering writeOrdering);

        virtual void registerMemory(std::shared_ptr<Domain> domain) override;
        virtual std::unique_ptr<EgressProtocol> createInstance(Completion::Token, TargetInfo remoteInfo) override;

    private:
        DataLayout::Discrete _layout;
        std::vector<Region> _regions;
        WriteOrdering _writeOrdering;
        std::optional<std::vector<LocalRegion>> _localRegions{};
    };
}
