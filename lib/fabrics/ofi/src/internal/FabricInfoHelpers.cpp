// SPDX-FileCopyrightText: 2026 Contributors to the Media eXchange Layer project.
//
// SPDX-License-Identifier: Apache-2.0

#include "FabricInfoHelpers.hpp"
#include <rdma/fabric.h>
#include <rdma/fi_errno.h>
#include <mxl/fabrics.h>
#include "Exception.hpp"

namespace mxl::lib::fabrics::ofi
{
    void requireCapability(FabricInfoView info, std::uint64_t cap, std::string_view message)
    {
        if ((info->caps & cap) != cap)
        {
            throw Exception::unsupportedOperation("{}", message);
        }
    }

    namespace
    {
        /** \brief Map an mxlFabricsTrafficClass value or an MXL_FABRICS_TC_DSCP(dscp) value to a libfabric tclass.
         * @param[in] trafficClass The value of a config's trafficClass field.
         * @return std::nullopt for MXL_FABRICS_TC_UNSPEC, otherwise the FI_TC_* label or fi_tc_dscp_set(dscp).
         * @throws Exception An invalid-argument exception for any other value.
         */
        std::optional<std::uint32_t> mapTrafficClass(std::uint32_t trafficClass)
        {
            if ((trafficClass & MXL_FABRICS_TC_DSCP_FLAG) != 0)
            {
                auto const dscp = trafficClass & ~MXL_FABRICS_TC_DSCP_FLAG;
                if (dscp > 63)
                {
                    throw Exception::invalidArgument("trafficClass 0x{:x}: a DSCP class carries a DSCP of 0..63", trafficClass);
                }
                return ::fi_tc_dscp_set(static_cast<std::uint8_t>(dscp));
            }

            switch (trafficClass)
            {
                case MXL_FABRICS_TC_UNSPEC:           return std::nullopt;
                case MXL_FABRICS_TC_BEST_EFFORT:      return FI_TC_BEST_EFFORT;
                case MXL_FABRICS_TC_LOW_LATENCY:      return FI_TC_LOW_LATENCY;
                case MXL_FABRICS_TC_DEDICATED_ACCESS: return FI_TC_DEDICATED_ACCESS;
                case MXL_FABRICS_TC_BULK_DATA:        return FI_TC_BULK_DATA;
                case MXL_FABRICS_TC_SCAVENGER:        return FI_TC_SCAVENGER;
                case MXL_FABRICS_TC_NETWORK_CTRL:     return FI_TC_NETWORK_CTRL;
                default:                              throw Exception::invalidArgument("trafficClass 0x{:x} is not a known class", trafficClass);
            }
        }

        /** \brief The libfabric tclass of a target or initiator config, honouring the config's version.
         * @param[in] config An mxlFabricsTargetConfig or an mxlFabricsInitiatorConfig.
         * @return std::nullopt for a version 0 config, otherwise mapTrafficClass() of the trafficClass field.
         */
        template<typename Config>
        std::optional<std::uint32_t> configTrafficClass(Config const& config)
        {
            // The field exists only from version 1: a version 0 caller's struct ends before it.
            if (config.version < 1)
            {
                return std::nullopt;
            }
            return mapTrafficClass(config.trafficClass);
        }
    }

    std::optional<std::uint32_t> libfabricTrafficClass(mxlFabricsTargetConfig const& config)
    {
        return configTrafficClass(config);
    }

    std::optional<std::uint32_t> libfabricTrafficClass(mxlFabricsInitiatorConfig const& config)
    {
        return configTrafficClass(config);
    }

    void applyTrafficClass(::fi_info* info, std::optional<std::uint32_t> tclass) noexcept
    {
        if (tclass && (info != nullptr) && (info->tx_attr != nullptr))
        {
            info->tx_attr->tclass = *tclass;
        }
    }

    std::optional<FabricInfo> withTrafficClass(FabricInfoView info, std::optional<std::uint32_t> tclass)
    {
        if (!tclass || (info->tx_attr == nullptr) || (info->tx_attr->tclass == *tclass))
        {
            return std::nullopt;
        }
        auto copy = info.owned();
        applyTrafficClass(copy.raw(), tclass);
        return copy;
    }

    std::optional<mxlStatus> trafficClassRefusalStatus(::fi_info const* info, int fiErrno) noexcept
    {
        if ((info == nullptr) || (info->tx_attr == nullptr) || (info->tx_attr->tclass == FI_TC_UNSPEC))
        {
            return std::nullopt;
        }
        switch (fiErrno)
        {
            case -FI_EINVAL:     return MXL_ERR_INVALID_ARG;
            case -FI_ENODATA:
            case -FI_EOPNOTSUPP: return MXL_ERR_UNSUPPORTED_OPERATION;
            default:             return std::nullopt;
        }
    }
}
