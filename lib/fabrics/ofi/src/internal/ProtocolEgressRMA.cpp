// SPDX-FileCopyrightText: 2026 Contributors to the Media eXchange Layer project.
//
// SPDX-License-Identifier: Apache-2.0

#include "ProtocolEgressRMA.hpp"
#include <algorithm>
#include <mxl-internal/Logging.hpp>
#include "AudioBounceBuffer.hpp"
#include "DataLayout.hpp"
#include "Exception.hpp"
#include "ImmData.hpp"
#include "LocalRegion.hpp"

#if defined(MXL_HAS_CUDA) && MXL_HAS_CUDA
#   include <cuda_runtime.h>
#endif

namespace mxl::lib::fabrics::ofi
{

    RMAGrainEgressProtocol::RMAGrainEgressProtocol(Completion::Token token, TargetInfo info, DataLayout::Discrete layout,
        std::vector<LocalRegion> localRegions, std::vector<Region> sourceRegions, std::vector<Region> bounceRegions,
        std::vector<std::shared_ptr<void>> bounceOwners, std::size_t regionsPerGrain)
        : _token{token}
        , _remoteInfo{std::move(info)}
        , _layout{layout}
        , _localRegions{std::move(localRegions)}
        , _sourceRegions{std::move(sourceRegions)}
        , _bounceRegions{std::move(bounceRegions)}
        , _bounceOwners{std::move(bounceOwners)}
        , _regionsPerGrain{regionsPerGrain}
    {}

    void RMAGrainEgressProtocol::registerMemory(std::shared_ptr<Domain>)
    {
        // For this protocol, memory registration is completely handled at the protocol template level, so this function doesn't need to do anything.
    }

    void RMAGrainEgressProtocol::transferGrain(Endpoint const& ep, std::uint64_t localIndex, std::uint64_t remoteIndex, std::uint32_t payloadOffset,
        SliceRange const& sliceRange, ::fi_addr_t destAddr)
    {
        if ((_regionsPerGrain != 1) && (_regionsPerGrain != 2))
        {
            throw Exception::invalidState("Unsupported regionsPerGrain {}", _regionsPerGrain);
        }
        if ((_localRegions.size() % _regionsPerGrain != 0) || (_remoteInfo.remoteRegions.size() % _regionsPerGrain != 0))
        {
            throw Exception::invalidState("Region counts {}/{} are not a multiple of regionsPerGrain {}",
                _localRegions.size(),
                _remoteInfo.remoteRegions.size(),
                _regionsPerGrain);
        }

        auto const localSlot = localIndex % (_localRegions.size() / _regionsPerGrain);
        auto const remoteSlot = remoteIndex % (_remoteInfo.remoteRegions.size() / _regionsPerGrain);

        if (_regionsPerGrain == 2)
        {
            transferSplitGrain(ep, localSlot, remoteSlot, sliceRange, destAddr);
            return;
        }

        auto const localGrain = _localRegions[localSlot];
        auto const remoteGrain = _remoteInfo.remoteRegions[remoteSlot];

        // Fast path: a full grain is transferred, can do one write no matter how many planes
        if ((sliceRange.start() == 0) && (sliceRange.end() == _layout.totalSlices))
        {
            _pending += ep.write(_token, localGrain, remoteGrain, destAddr, std::make_optional(ImmDataGrain{remoteSlot, _layout.totalSlices}.data()));
            return;
        }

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

            auto const localRegion = localGrain.sub(offset, size);
            auto const remoteRegion = remoteGrain.sub(offset, size);

            auto const isLastPlane = (plane == planeCount - 1);
            auto const immData = isLastPlane ? std::make_optional(ImmDataGrain{remoteSlot, sliceRange.end()}.data()) : std::nullopt;

            _pending += ep.write(_token, localRegion, remoteRegion, destAddr, immData);
        }
    }

    void RMAGrainEgressProtocol::transferSplitGrain(Endpoint const& ep, std::size_t localSlot, std::size_t remoteSlot, SliceRange const& sliceRange,
        ::fi_addr_t destAddr)
    {
        auto const headerLocal = _localRegions[localSlot * _regionsPerGrain];
        auto const payloadLocal = _localRegions[localSlot * _regionsPerGrain + 1];
        auto const headerRemote = _remoteInfo.remoteRegions[remoteSlot * _regionsPerGrain];
        auto const payloadRemote = _remoteInfo.remoteRegions[remoteSlot * _regionsPerGrain + 1];
        auto const immData = ImmDataGrain{remoteSlot, sliceRange.end()}.data();

        // The header is written once, with the first slice. Plane offsets are relative to the start of the payload region.
        auto const includeHeader = (sliceRange.start() == 0);

        // Byte range of each plane that the slice range covers in the payload region.
        auto payloadWrites = std::vector<std::pair<std::uint64_t, std::size_t>>{};
        auto const planeCount = _layout.activePlaneCount();
        payloadWrites.reserve(planeCount);
        for (std::size_t plane = 0; plane < planeCount; ++plane)
        {
            auto const sliceSize = _layout.sliceSizes[plane];
            auto const planeBase = _layout.planePayloadOffset(plane, 0);
            auto const offset = sliceRange.transferOffset(planeBase, sliceSize);
            auto const size = sliceRange.transferSize(sliceSize);
            if (size > 0)
            {
                payloadWrites.emplace_back(offset, size);
            }
        }

        if (payloadWrites.empty())
        {
            if (includeHeader)
            {
                // Header-only transfer (e.g. invalid grain).
                _pending += ep.write(_token, headerLocal, headerRemote, destAddr, immData);
            }
            return;
        }

        if (includeHeader)
        {
            _pending += ep.write(_token, headerLocal, headerRemote, destAddr, std::nullopt);
        }

        for (std::size_t i = 0; i < payloadWrites.size(); ++i)
        {
            auto const [offset, size] = payloadWrites[i];
            refreshBounceBuffer(localSlot, offset, size);

            auto const localPayload = payloadLocal.sub(offset, size);
            auto const remotePayload = payloadRemote.sub(offset, size);
            auto const isLastWrite = (i == payloadWrites.size() - 1);
            _pending += ep.write(_token, localPayload, remotePayload, destAddr, isLastWrite ? std::make_optional(immData) : std::nullopt);
        }
    }

    void RMAGrainEgressProtocol::refreshBounceBuffer(std::size_t localSlot, std::uint64_t offset, std::size_t size)
    {
        auto const& source = _sourceRegions[localSlot * _regionsPerGrain + 1];
        if (source.loc.isHost())
        {
            return;
        }

#if defined(MXL_HAS_CUDA) && MXL_HAS_CUDA
        // The bounce buffer is on the device of the payload. The copy is device to device and runs before the RDMA write reads the buffer.
        auto const& bounce = _bounceRegions[localSlot * _regionsPerGrain + 1];
        if (auto const err = ::cudaSetDevice(static_cast<int>(source.loc.id())); err != cudaSuccess)
        {
            throw Exception::make(MXL_ERR_UNKNOWN, "cudaSetDevice failed before egress bounce copy: {}", cudaGetErrorString(err));
        }
        auto* dst = reinterpret_cast<void*>(bounce.base + offset);
        auto const* src = reinterpret_cast<void const*>(source.base + offset);
        if (auto const err = ::cudaMemcpy(dst, src, size, cudaMemcpyDeviceToDevice); err != cudaSuccess)
        {
            throw Exception::make(MXL_ERR_UNKNOWN, "cudaMemcpy to egress bounce buffer failed: {}", cudaGetErrorString(err));
        }
#else
        (void)offset;
        (void)size;
        throw Exception::make(MXL_ERR_UNSUPPORTED_OPERATION, "Device grain payloads require MXL built with CUDA for fabrics egress");
#endif
    }

    void RMAGrainEgressProtocol::transferSamples(Endpoint const&, std::uint64_t, std::size_t, ::fi_addr_t)
    {
        throw Exception::invalidState("transferSamples is not supported in RMAGrainEgressProtocol.");
    }

    void RMAGrainEgressProtocol::processCompletion(Completion const&)
    {
        if (_pending > 0)
        {
            --_pending;
        }
    }

    bool RMAGrainEgressProtocol::hasPendingWork() const
    {
        return _pending > 0;
    }

    std::size_t RMAGrainEgressProtocol::reset()
    {
        return std::exchange(_pending, 0);
    }

    RMAGrainEgressProtocolTemplate::RMAGrainEgressProtocolTemplate(DataLayout::Discrete layout, std::vector<Region> regions,
        std::size_t regionsPerGrain)
        : _layout{layout}
        , _sourceRegions{regions}
        , _regions{std::move(regions)}
        , _regionsPerGrain{regionsPerGrain}
    {}

    void RMAGrainEgressProtocolTemplate::prepareRegisterableCudaRegions()
    {
#if defined(MXL_HAS_CUDA) && MXL_HAS_CUDA
        auto needsBounce = std::ranges::any_of(_regions, [](Region const& region) { return !region.loc.isHost(); });
        if (!needsBounce)
        {
            return;
        }

        MXL_INFO("Preparing process-local CUDA bounce buffers for fabrics egress registration "
                 "(CUDA IPC imports are not registerable with nvidia_peermem)");

        auto registerable = std::vector<Region>{};
        registerable.reserve(_regions.size());

        for (auto const& region : _regions)
        {
            if (region.loc.isHost())
            {
                registerable.push_back(region);
                continue;
            }

            if (auto const err = ::cudaSetDevice(static_cast<int>(region.loc.id())); err != cudaSuccess)
            {
                throw Exception::make(
                    MXL_ERR_UNKNOWN, "cudaSetDevice({}) failed while preparing egress bounce buffers: {}", region.loc.id(), cudaGetErrorString(err));
            }

            void* bounce = nullptr;
            if (auto const err = ::cudaMalloc(&bounce, region.size); err != cudaSuccess)
            {
                throw Exception::make(
                    MXL_ERR_UNKNOWN, "cudaMalloc({} bytes) for egress bounce buffer failed: {}", region.size, cudaGetErrorString(err));
            }
            _bounceOwners.emplace_back(bounce, [](void* ptr) { (void)::cudaFree(ptr); });

            registerable.emplace_back(reinterpret_cast<std::uintptr_t>(bounce), region.size, region.grainIndexPtr, region.validSlicesPtr, region.loc);
        }

        _regions = std::move(registerable);
#else
        for (auto const& region : _regions)
        {
            if (!region.loc.isHost())
            {
                throw Exception::make(MXL_ERR_UNSUPPORTED_OPERATION,
                    "Device grain payloads require MXL built with CUDA to register fabrics egress buffers");
            }
        }
#endif
    }

    void RMAGrainEgressProtocolTemplate::registerMemory(std::shared_ptr<Domain> domain)
    {
        if (_localRegions)
        {
            throw Exception::invalidState("Memory already registered.");
        }

        prepareRegisterableCudaRegions();
        domain->registerRegions(_regions, FI_WRITE);
        _localRegions = domain->localRegions();
    }

    std::unique_ptr<EgressProtocol> RMAGrainEgressProtocolTemplate::createInstance(Completion::Token token, TargetInfo remoteInfo)
    {
        if (!_localRegions)
        {
            throw Exception::invalidState("Cannot create protocol before memory is registered.");
        }

        if (remoteInfo.remoteRegions.size() != _localRegions->size())
        {
            throw Exception::invalidArgument(
                "Remote region count {} does not match local region count {}", remoteInfo.remoteRegions.size(), _localRegions->size());
        }

        struct MakeUniqueEnabler : RMAGrainEgressProtocol
        {
            MakeUniqueEnabler(Completion::Token token, TargetInfo info, DataLayout::Discrete layout, std::vector<LocalRegion> localRegions,
                std::vector<Region> sourceRegions, std::vector<Region> bounceRegions, std::vector<std::shared_ptr<void>> bounceOwners,
                std::size_t regionsPerGrain)
                : RMAGrainEgressProtocol{token,
                      std::move(info),
                      layout,
                      std::move(localRegions),
                      std::move(sourceRegions),
                      std::move(bounceRegions),
                      std::move(bounceOwners),
                      regionsPerGrain}
            {}
        };

        return std::make_unique<MakeUniqueEnabler>(
            token, std::move(remoteInfo), _layout, *_localRegions, _sourceRegions, _regions, _bounceOwners, _regionsPerGrain);
    }

    RMASampleEgressProtocol::RMASampleEgressProtocol(Completion::Token token, TargetInfo info, DataLayout::Continuous layout, LocalRegion localRegion,
        std::size_t bounceBufferEntryCount)
        : _token{token}
        , _remoteInfo{std::move(info)}
        , _layout{layout}
        , _localRegion{localRegion}
        , _entryHeaders{bounceBufferEntryCount}
        , _bounceBufferEntryCount{bounceBufferEntryCount}
    {}

    void RMASampleEgressProtocol::registerMemory(std::shared_ptr<Domain> domain)
    {
        if (_entryHeaders.empty())
        {
            throw Exception::invalidState("Entry headers buffer are not initialized.");
        }

        auto entryHeaderRegions = std::vector<Region>{};
        entryHeaderRegions.reserve(_entryHeaders.size());
        for (auto& header : _entryHeaders)
        {
            entryHeaderRegions.emplace_back(reinterpret_cast<std::uintptr_t>(&header),
                sizeof(AudioEntryHeader),
                nullptr,
                nullptr,
                Region::Location::host()); // Host, because the bounce buffer will always be stored on host memory.
        }

        // The domain is shared with all endpoints, if there's more than 1 target, we can't assume that the first audio header entry for this target
        // will be at index 1 (right after the audio samples buffer). Read the number of regions already registered to the domain, then
        // register the entry header regions, and finally get the local regions again to retrieve the actual regions corresponding to the entry
        // headers we just registered. Use the offset to correctly get the entry header regions in the list of local regions.
        auto const offset = domain->localRegions().size();
        domain->registerRegions(entryHeaderRegions, FI_WRITE);
        auto const localRegions = domain->localRegions();

        _entryHeaderRegions = std::vector(localRegions.cbegin() + static_cast<std::ptrdiff_t>(offset), localRegions.cend());
    }

    void RMASampleEgressProtocol::transferGrain(Endpoint const&, std::uint64_t, std::uint64_t, std::uint32_t, SliceRange const&, ::fi_addr_t)
    {
        throw Exception::invalidState("transferGrain is not supported in RMASampleEgressProtocol.");
    }

    void RMASampleEgressProtocol::transferSamples(Endpoint const& ep, std::uint64_t headIndex, std::size_t count, ::fi_addr_t destAddr)
    {
        if (count == 0)
        {
            throw Exception::invalidArgument("Count must be greater than 0.");
        }

        auto const entrySizeRequired = (_layout.sampleSize * _layout.channelCount * count) + sizeof(AudioEntryHeader);
        if (entrySizeRequired > _remoteInfo.bounceBufferInfo->entrySize)
        {
            throw Exception::invalidArgument("Count is too large for the bounce buffer entry size. Count {}, entry size {}, required entry size {}.",
                count,
                _remoteInfo.bounceBufferInfo->entrySize,
                entrySizeRequired);
        }

        // 1- Create the scatter-gather list for the transfer and prepend the audio header.
        auto sgl = makeScatterGatherList(_layout, headIndex, count, _localRegion);
        // set the header and prepend it to the scatter-gather list.
        _entryHeaders[_bounceBufferEntryIndex].headIndex = headIndex;
        _entryHeaders[_bounceBufferEntryIndex].count = count;
        sgl.insert(sgl.begin(), _entryHeaderRegions[_bounceBufferEntryIndex]);

        // 2- Get the remote region
        auto const remoteRegion = _remoteInfo.remoteRegions[_bounceBufferEntryIndex % _remoteInfo.remoteRegions.size()];

        // 3- Send the remote write
        _pending += ep.write(_token, sgl, remoteRegion, destAddr, _bounceBufferEntryIndex);

        // 4- update bounce buffer entry index for the next transfer
        _bounceBufferEntryIndex = (_bounceBufferEntryIndex + 1) % _bounceBufferEntryCount;
    }

    void RMASampleEgressProtocol::processCompletion(Completion const&)
    {
        if (_pending > 0)
        {
            --_pending;
        }
    }

    bool RMASampleEgressProtocol::hasPendingWork() const
    {
        return _pending > 0;
    }

    std::size_t RMASampleEgressProtocol::reset()
    {
        return std::exchange(_pending, 0);
    }

    std::vector<LocalRegion> RMASampleEgressProtocol::makeScatterGatherList(DataLayout::Continuous const& layout, std::uint64_t headIndex,
        std::size_t count, LocalRegion const& region)
    {
        auto slice = mxlMutableWrappedMultiBufferSlice{};
        AudioBounceBuffer::getMutableMultiBufferSlices(headIndex,
            count,
            layout.bufferLength,
            layout.sampleSize,
            layout.channelCount,
            reinterpret_cast<std::uint8_t*>(region.addr), // NOLINT
            slice);

        // Double the scatter-gather list length if the second fragment is present.
        auto const sgListLen = (slice.base.fragments[1].size > 0) ? 2 * slice.count : slice.count;

        // Create the scatter-gather list using the slices. We create at least one scatter-gather entry per channel. We potentially create an
        // additional one per channel if 2 fragments are present (wrap-around). When a fragment is not present its size will be 0.
        auto sgList = std::vector<LocalRegion>{};
        sgList.reserve(sgListLen);
        // Write all fragments for one channel before moving to the next channel.
        // Doing otherwise (fragment first) only works when source and target wrapped slices split at the same fragment sizes.
        // If source and target have different ring positions, the target consumes the bytes with different fragment sizes and "stitches" the channel
        // data back together incorrectly.
        for (auto chan = std::size_t{0}; chan < slice.count; chan++)
        {
            for (auto const& fragment : slice.base.fragments)
            {
                // check if the fragment present
                if (fragment.size > 0)
                {
                    auto const srcAddr = reinterpret_cast<std::uintptr_t>(fragment.pointer) + (slice.stride * chan);

                    sgList.emplace_back(LocalRegion{.addr = srcAddr, .len = fragment.size, .desc = region.desc});
                }
            }
        }

        return sgList;
    }

    RMASampleEgressProtocolTemplate::RMASampleEgressProtocolTemplate(DataLayout::Continuous layout, Region region)
        : _layout{layout}
        , _region{region}
    {}

    void RMASampleEgressProtocolTemplate::registerMemory(std::shared_ptr<Domain> domain)
    {
        // This function should be called once during setup and be the first memory to register, otherwise it's a bug.
        if (_localRegion)
        {
            throw Exception::invalidState("Memory already registered.");
        }
        if (!domain->localRegions().empty())
        {
            throw Exception::invalidState("No memory should be previously registered.");
        }

        // Register the audio region provided by the user. When the actual protocol instance is created, the protocol will register additional
        // regions for the bounce buffer entry headers, but we can only do that once we have the actual protocol instance since the bounce buffer
        // entry count is a parameter of the protocol instance.
        domain->registerRegion(_region, FI_WRITE);

        _localRegion = domain->localRegions().front();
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

        struct MakeUniqueEnabler : RMASampleEgressProtocol
        {
            MakeUniqueEnabler(Completion::Token token, TargetInfo info, DataLayout::Continuous layout, LocalRegion localRegion,
                std::uint32_t bounceBufferEntryCount)
                : RMASampleEgressProtocol{token, std::move(info), layout, localRegion, bounceBufferEntryCount}
            {}
        };

        return std::make_unique<MakeUniqueEnabler>(token, std::move(remoteInfo), _layout, *_localRegion, remoteInfo.bounceBufferInfo->entryCount);
    };
}
