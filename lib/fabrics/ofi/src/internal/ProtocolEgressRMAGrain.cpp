// SPDX-FileCopyrightText: 2026 Contributors to the Media eXchange Layer project.
//
// SPDX-License-Identifier: Apache-2.0

#include "ProtocolEgressRMAGrain.hpp"
#include <array>
#include <span>
#include "Exception.hpp"
#include "ImmData.hpp"
#include "LocalRegion.hpp"

namespace mxl::lib::fabrics::ofi
{
    RMAGrainEgressProtocol::RMAGrainEgressProtocol(TargetInfo info, DataLayout::Discrete layout, std::vector<LocalRegion> localRegions,
        std::unique_ptr<TransferWriter> writer)
        : _remoteInfo{std::move(info)}
        , _layout{layout}
        , _localRegions{std::move(localRegions)}
        , _writer{std::move(writer)}
    {}

    void RMAGrainEgressProtocol::registerMemory(std::shared_ptr<Domain> domain)
    {
        _writer->registerMemory(std::move(domain));
    }

    void RMAGrainEgressProtocol::transferGrain(Endpoint const& ep, std::uint64_t localIndex, std::uint64_t remoteIndex, std::uint32_t payloadOffset,
        SliceRange const& sliceRange, ::fi_addr_t destAddr)
    {
        auto const localGrain = _localRegions[localIndex % _localRegions.size()];
        auto const remoteGrain = _remoteInfo.remoteRegions[remoteIndex % _remoteInfo.remoteRegions.size()];
        auto const remoteSlot = remoteIndex % _remoteInfo.remoteRegions.size();

        // Fast path: a full grain is transferred, can do one write no matter how many planes
        if ((sliceRange.start() == 0) && (sliceRange.end() == _layout.totalSlices))
        {
            // clang-format off
            _writer->post(ep,
                RmaTransfer{
                    .writes = std::array{RmaWrite{.local = std::span{&localGrain, 1}, .remote = remoteGrain}},
                    .immData = ImmDataGrain{remoteSlot, _layout.totalSlices}.data(),
                },
                destAddr);
            // clang-format on
            return;
        }

        // "Slow" path, a transfer of a range of slices was requested.
        auto locals = std::array<LocalRegion, MXL_MAX_PLANES_PER_GRAIN>{};
        auto writes = std::array<RmaWrite, MXL_MAX_PLANES_PER_GRAIN>{};
        auto const planeCount = _layout.activePlaneCount();
        for (std::size_t plane = 0; plane < planeCount; ++plane)
        {
            auto const sliceSize = _layout.sliceSizes[plane];
            auto offset = std::uint32_t{0};
            auto size = std::uint32_t{0};

            if (plane == 0)
            {
                // need to include header with slice 0-x
                if (sliceRange.start() == 0)
                {
                    offset = sliceRange.transferOffset(0, sliceSize);
                    size = sliceRange.transferSize(sliceSize) + payloadOffset;
                }
                else
                {
                    offset = sliceRange.transferOffset(payloadOffset, sliceSize);
                    size = sliceRange.transferSize(sliceSize);
                }
            }
            else
            {
                auto const planeBase = _layout.planePayloadOffset(plane, payloadOffset);
                offset = sliceRange.transferOffset(planeBase, sliceSize);
                size = sliceRange.transferSize(sliceSize);
            }

            locals[plane] = localGrain.sub(offset, size);
            writes[plane] = RmaWrite{
                .local = std::span{&locals[plane], 1},
                .remote = remoteGrain.sub(offset, size),
            };
        }

        // clang-format off
        auto const transfer = RmaTransfer{
            .writes = std::span{writes.data(), planeCount},
            .immData = ImmDataGrain{remoteSlot, sliceRange.end()}.data(),
        };
        // clang-format on
        _writer->post(ep, transfer, destAddr);
    }

    void RMAGrainEgressProtocol::transferSamples(Endpoint const&, std::uint64_t, std::size_t, ::fi_addr_t)
    {
        throw Exception::invalidState("transferSamples is not supported in RMAGrainEgressProtocol.");
    }

    void RMAGrainEgressProtocol::processCompletion(Completion const&)
    {
        _writer->onCompletion();
    }

    void RMAGrainEgressProtocol::progress(Endpoint const& ep)
    {
        _writer->postDeferred(ep);
    }

    bool RMAGrainEgressProtocol::hasPendingWork() const
    {
        return _writer->hasPendingWork();
    }

    std::size_t RMAGrainEgressProtocol::reset()
    {
        return (*_writer).reset();
    }

    RMAGrainEgressProtocolTemplate::RMAGrainEgressProtocolTemplate(DataLayout::Discrete layout, std::vector<Region> regions,
        WriteOrdering writeOrdering)
        : _layout{layout}
        , _regions{std::move(regions)}
        , _writeOrdering{writeOrdering}
    {}

    void RMAGrainEgressProtocolTemplate::registerMemory(std::shared_ptr<Domain> domain)
    {
        if (_localRegions)
        {
            throw Exception::invalidState("Memory already registered.");
        }

        _localRegions = domain->registerRegions(_regions, FI_WRITE);
    }

    std::unique_ptr<EgressProtocol> RMAGrainEgressProtocolTemplate::createInstance(Completion::Token token, TargetInfo remoteInfo)
    {
        if (!_localRegions)
        {
            throw Exception::invalidState("Cannot create protocol before memory is registered.");
        }

        struct MakeUniqueEnabler : RMAGrainEgressProtocol
        {
            MakeUniqueEnabler(TargetInfo info, DataLayout::Discrete layout, std::vector<LocalRegion> localRegions,
                std::unique_ptr<TransferWriter> writer)
                : RMAGrainEgressProtocol{std::move(info), layout, std::move(localRegions), std::move(writer)}
            {}
        };

        auto writer = std::make_unique<DirectTransferWriter>(token, deferredWriteCapacity(_layout, _writeOrdering));
        return std::make_unique<MakeUniqueEnabler>(std::move(remoteInfo), _layout, *_localRegions, std::move(writer));
    }
}
