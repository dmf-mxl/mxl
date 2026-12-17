// SPDX-FileCopyrightText: 2026 Contributors to the Media eXchange Layer project.
//
// SPDX-License-Identifier: Apache-2.0

#include "Protocol.hpp"
#include <cassert>
#include "Exception.hpp"
#include "ProtocolEgressRMAGrain.hpp"
#include "ProtocolEgressRMASample.hpp"
#include "ProtocolIngressRMA.hpp"

namespace mxl::lib::fabrics::ofi
{
    std::unique_ptr<IngressProtocol> selectIngressProtocol(DataLayout const& layout, std::vector<Region> regions, std::uint32_t maxSyncBatchSize)
    {
        if (layout.isDiscrete())
        {
            return std::make_unique<RMAGrainIngressProtocol>(std::move(regions));
        }
        else if (layout.isContinuous())
        {
            if (regions.size() != 1)
            {
                throw Exception::invalidArgument("Expected exactly 1 region for sample protocol.");
            }
            return std::make_unique<RMASampleIngressProtocol>(regions.front(), layout.asContinuous(), maxSyncBatchSize);
        }
        else
        {
            throw Exception::invalidArgument("Unsupported data layout");
        }
    }

    std::unique_ptr<EgressProtocolTemplate> selectEgressProtocol(DataLayout const& layout, std::vector<Region> regions, WriteOrdering writeOrdering)
    {
        if (layout.isDiscrete())
        {
            return std::make_unique<RMAGrainEgressProtocolTemplate>(layout.asDiscrete(), std::move(regions), writeOrdering);
        }
        else if (layout.isContinuous())
        {
            if (regions.size() != 1)
            {
                throw Exception::invalidArgument("Expected exactly 1 region for sample protocol.");
            }
            return std::make_unique<RMASampleEgressProtocolTemplate>(layout.asContinuous(), regions.front(), writeOrdering);
        }
        else
        {
            throw Exception::invalidArgument("Unsupported data layout");
        }
    }

}
