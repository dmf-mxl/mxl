// SPDX-FileCopyrightText: 2026 Contributors to the Media eXchange Layer project.
//
// SPDX-License-Identifier: Apache-2.0

#include "ProtocolEgressRMASample.hpp"
#include <cstring>
#include <array>
#include <mxl-internal/Logging.hpp>
#include "AudioBounceBuffer.hpp"
#include "AudioSampleRange.hpp"
#include "Exception.hpp"
#include "Fabric.hpp"
#include "LocalRegion.hpp"
#include "StagedTransferWriter.hpp"

namespace mxl::lib::fabrics::ofi
{
    RMASampleEgressProtocol::RMASampleEgressProtocol(TargetInfo info, DataLayout::Continuous layout, LocalRegion localRegion,
        std::size_t bounceBufferEntryCount, std::unique_ptr<TransferWriter> writer)
        : _remoteInfo{std::move(info)}
        , _layout{layout}
        , _localRegion{localRegion}
        , _entryHeaders{bounceBufferEntryCount, sizeof(AudioEntryHeader)}
        , _writer{std::move(writer)}
    {
        _sgl.reserve(maxIovsPerTransfer(_layout));
    }

    void RMASampleEgressProtocol::registerMemory(std::shared_ptr<Domain> domain)
    {
        _entryHeaders.registerMemory(*domain, FI_WRITE);
        _writer->registerMemory(std::move(domain));
    }

    void RMASampleEgressProtocol::transferGrain(Endpoint const&, std::uint64_t, std::uint64_t, std::uint32_t, SliceRange const&, ::fi_addr_t)
    {
        throw Exception::invalidState("transferGrain is not supported in RMASampleEgressProtocol.");
    }

    void RMASampleEgressProtocol::transferSamples(Endpoint const& ep, std::uint64_t headIndex, std::size_t count, ::fi_addr_t destAddr)
    {
        auto const range = AudioSampleRange{_layout, headIndex, count};
        auto const entrySizeRequired = audioEntrySize(_layout, count);
        if (entrySizeRequired > _remoteInfo.bounceBufferInfo->entrySize)
        {
            throw Exception::invalidArgument("Count is too large for the bounce buffer entry size. Count {}, entry size {}, required entry size {}.",
                count,
                _remoteInfo.bounceBufferInfo->entrySize,
                entrySizeRequired);
        }

        // Check for room before taking the next header entry. A failed transfer must not take an entry, or the ring moves ahead of the queue and a
        // later transfer overwrites the header of a write that is still queued or in flight.
        _writer->requireQueueRoom(1);

        auto const entryIndex = _entryHeaders.next();
        auto const header = AudioEntryHeader{.headIndex = headIndex, .count = count};
        std::memcpy(_entryHeaders.data(entryIndex), &header, sizeof(header));

        _sgl.clear();
        _sgl.push_back(_entryHeaders.region(entryIndex));
        range.forEachFragment([&](std::size_t offset, std::size_t size) { _sgl.push_back(_localRegion.sub(offset, size)); });

        auto const remoteRegion = _remoteInfo.remoteRegions[entryIndex % _remoteInfo.remoteRegions.size()];

        _writer->post(ep,
            RmaTransfer{.writes = std::array{RmaWrite{.local = _sgl, .remote = remoteRegion}}, .immData = static_cast<std::uint32_t>(entryIndex)},
            destAddr);
    }

    void RMASampleEgressProtocol::processCompletion(Completion const&)
    {
        _writer->onCompletion();
    }

    void RMASampleEgressProtocol::progress(Endpoint const& ep)
    {
        _writer->postDeferred(ep);
    }

    bool RMASampleEgressProtocol::hasPendingWork() const
    {
        return _writer->hasPendingWork();
    }

    std::size_t RMASampleEgressProtocol::reset()
    {
        return (*_writer).reset();
    }

    RMASampleEgressProtocolTemplate::RMASampleEgressProtocolTemplate(DataLayout::Continuous layout, Region region, WriteOrdering writeOrdering)
        : _layout{layout}
        , _region{region}
        , _writeOrdering{writeOrdering}
    {}

    void RMASampleEgressProtocolTemplate::registerMemory(std::shared_ptr<Domain> domain)
    {
        if (_localRegion)
        {
            throw Exception::invalidState("Memory already registered.");
        }

        // Register the audio region provided by the user. When the actual protocol instance is created, the protocol will register additional
        // regions for the bounce buffer entry headers, but we can only do that once we have the actual protocol instance since the bounce buffer
        // entry count is a parameter of the protocol instance.
        _localRegion = domain->registerRegion(_region, FI_WRITE);
        _txIovLimit = domain->fabric()->info().txIovLimit();
    }

    std::unique_ptr<EgressProtocol> RMASampleEgressProtocolTemplate::createInstance(Completion::Token token, TargetInfo remoteInfo)
    {
        if (!_localRegion)
        {
            throw Exception::invalidState("Cannot create protocol before memory is registered.");
        }

        if (!remoteInfo.bounceBufferInfo)
        {
            throw Exception::invalidArgument("Remote target does not have bounce buffer info required for sample egress protocol.");
        }

        auto const entryCount = remoteInfo.bounceBufferInfo->entryCount;
        auto const entrySize = remoteInfo.bounceBufferInfo->entrySize;

        auto const queueCapacity = deferredWriteCapacity(_layout, entryCount, _writeOrdering);
        auto writer = std::unique_ptr<TransferWriter>{};
        if (needsStaging(_layout, _txIovLimit, _writeOrdering))
        {
            MXL_DEBUG("Writes are unordered and iov limit exceeed by iov count, using staging buffer. "
                      "tx_iov_limit={}, iov_count={}, staging_size={}",
                _txIovLimit,
                maxIovsPerTransfer(_layout),
                entryCount * entrySize);
            writer = std::make_unique<StagedTransferWriter>(token, entryCount, entrySize, queueCapacity);
        }
        else
        {
            writer = std::make_unique<DirectTransferWriter>(token, queueCapacity);
        }

        struct MakeUniqueEnabler : RMASampleEgressProtocol
        {
            MakeUniqueEnabler(TargetInfo info, DataLayout::Continuous layout, LocalRegion localRegion, std::uint32_t bounceBufferEntryCount,
                std::unique_ptr<TransferWriter> writer)
                : RMASampleEgressProtocol{std::move(info), layout, localRegion, bounceBufferEntryCount, std::move(writer)}
            {}
        };

        return std::make_unique<MakeUniqueEnabler>(std::move(remoteInfo), _layout, *_localRegion, entryCount, std::move(writer));
    };
}
