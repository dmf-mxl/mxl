// SPDX-FileCopyrightText: 2026 Contributors to the Media eXchange Layer project.
//
// SPDX-License-Identifier: Apache-2.0

#include "Initiator.hpp"
#include <algorithm>
#include <exception>
#include <mxl-internal/Logging.hpp>
#include "mxl/fabrics.h"
#include "Exception.hpp"
#include "FabricInfo.hpp"
#include "FabricInterfaceProbe.hpp"
#include "Protocol.hpp"
#include "RCInitiator.hpp"
#include "RDMInitiator.hpp"
#include "Region.hpp"
#include "TransferSizing.hpp"
#include "VerbsDevice.hpp"

namespace mxl::lib::fabrics::ofi
{
    namespace
    {
        std::pair<FabricInfo, ProviderConfig> selectVerbsInitiatorSourceInterface(mxlFabricsInitiatorConfig const& config,
            std::pair<FabricInfo, ProviderConfig> selected)
        {
            auto const layout = MxlRegions::forReader(config.reader).dataLayout();
            if (!layout.isContinuous())
            {
                return selected;
            }

            auto const deviceName = std::string{selected.first->domain_attr->name};
            auto const currentLimit = selected.first.view().txIovLimit();

            auto maxSge = std::size_t{0};
            try
            {
                maxSge = queryVerbsMaxSge(deviceName);
            }
            catch (std::exception const& e)
            {
                MXL_WARN("Could not query max_sge for device '{}', keeping the provider iov_limit of {}: {}", deviceName, currentLimit, e.what());
                return selected;
            }

            auto const iovLimit = std::min(maxIovsPerTransfer(layout.asContinuous()), maxSge);
            if (iovLimit <= currentLimit)
            {
                return selected;
            }

            MXL_INFO("Requesting a tx iov_limit of {} on device '{}' (max_sge {}, provider default {})", iovLimit, deviceName, maxSge, currentLimit);
            return selectSourceInterface(config.interface, /* target */ false, iovLimit);
        }

        /** \brief Select the source interface for an initiator. */
        std::pair<FabricInfo, ProviderConfig> selectInitiatorSourceInterface(mxlFabricsInitiatorConfig const& config)
        {
            auto selected = selectSourceInterface(config.interface, /* target */ false);
            if (config.interface.provider != MXL_FABRICS_PROVIDER_VERBS)
            {
                return selected;
            }

            return selectVerbsInitiatorSourceInterface(config, std::move(selected));
        }
    }

    WriteOrdering selectWriteOrdering(FabricInfoView info, InitiatorSetupOptions const& options)
    {
        if (options.forceUnorderedWrites)
        {
            MXL_DEBUG("Treating remote writes as unordered (forced).");
            return WriteOrdering::Unordered;
        }

        if (info.hasWriteAfterWriteOrdering())
        {
            MXL_DEBUG("Treating RMA writes as ordered.");
            return WriteOrdering::Ordered;
        }

        MXL_DEBUG("Treating RMA writes as unordered.");
        return WriteOrdering::Unordered;
    }

    InitiatorWrapper::~InitiatorWrapper()
    {
        destroyInner();
    }

    void InitiatorWrapper::destroyInner() noexcept
    {
        if (!_inner)
        {
            return;
        }

        try
        {
            _inner->shutdown();
        }
        catch (std::exception const& e)
        {
            MXL_ERROR("Failed to shut down the initiator: {}", e.what());
        }

        _inner.reset();
    }

    InitiatorWrapper* InitiatorWrapper::fromAPI(mxlFabricsInitiator api) noexcept
    {
        return reinterpret_cast<InitiatorWrapper*>(api);
    }

    mxlFabricsInitiator InitiatorWrapper::toAPI() noexcept
    {
        return reinterpret_cast<mxlFabricsInitiator>(this);
    }

    void InitiatorWrapper::setup(mxlFabricsInitiatorConfig const& config, InitiatorSetupOptions const& options)
    {
        destroyInner();

        auto const [info, providerConfig] = selectInitiatorSourceInterface(config);
        switch (info.view().endpointType())
        {
            case FI_EP_MSG: _inner = RCInitiator::setup(config, info.view(), options); break;
            case FI_EP_RDM: _inner = RDMInitiator::setup(config, info.view(), options); break;
            default:        throw Exception::invalidState("unsupported endpoint type");
        }
    }

    void InitiatorWrapper::addTarget(TargetInfo const& targetInfo)
    {
        if (!_inner)
        {
            throw Exception::invalidState("Initiator is not set up");
        }

        _inner->addTarget(targetInfo);
    }

    void InitiatorWrapper::removeTarget(TargetInfo const& targetInfo)
    {
        if (!_inner)
        {
            throw Exception::invalidState("Initiator is not set up");
        }

        _inner->removeTarget(targetInfo);
    }

    void InitiatorWrapper::transferGrain(std::uint64_t grainIndex, std::uint16_t startSlice, std::uint16_t endSlice)
    {
        if (!_inner)
        {
            throw Exception::invalidState("Initiator is not set up");
        }

        _inner->transferGrain(grainIndex, startSlice, endSlice);
    }

    void InitiatorWrapper::transferGrainToTarget(Endpoint::Id targetId, std::uint64_t localIndex, std::uint64_t remoteIndex,
        std::uint64_t payloadOffset, std::uint16_t startSlice, std::uint16_t endSlice)
    {
        if (!_inner)
        {
            throw Exception::invalidState("Initiator is not set up");
        }

        _inner->transferGrainToTarget(targetId, localIndex, remoteIndex, payloadOffset, startSlice, endSlice);
    }

    void InitiatorWrapper::transferSamples(std::uint64_t headIndex, std::size_t count)
    {
        if (!_inner)
        {
            throw Exception::invalidState("Initiator is not set up");
        }

        _inner->transferSamples(headIndex, count);
    }

    Initiator::MakeProgressResult InitiatorWrapper::makeProgress()
    {
        if (!_inner)
        {
            throw Exception::invalidState("Initiator is not set up");
        }

        return _inner->makeProgress();
    }

    Initiator::MakeProgressResult InitiatorWrapper::makeProgressBlocking(std::chrono::steady_clock::duration timeout)
    {
        if (!_inner)
        {
            throw Exception::invalidState("Initiator is not set up");
        }

        return _inner->makeProgressBlocking(timeout);
    }

}
