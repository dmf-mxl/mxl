// SPDX-FileCopyrightText: 2026 Contributors to the Media eXchange Layer project.
//
// SPDX-License-Identifier: Apache-2.0

#include <cstdint>
#include <optional>
#include <catch2/catch_test_macros.hpp>
#include <rdma/fabric.h>
#include <rdma/fi_errno.h>
#include <mxl/fabrics.h>
#include "Endpoint.hpp"
#include "Exception.hpp"
#include "FabricInfo.hpp"
#include "FabricInfoHelpers.hpp"
#include "Util.hpp"

using namespace mxl::lib::fabrics::ofi;

namespace
{
    /** \brief libfabricTrafficClass() of a target config with the given version and trafficClass field. */
    std::optional<std::uint32_t> targetClass(int version, std::uint32_t trafficClass)
    {
        auto config = mxlFabricsTargetConfig{};
        config.version = version;
        config.trafficClass = trafficClass;
        return libfabricTrafficClass(config);
    }

    /** \brief libfabricTrafficClass() of an initiator config with the given version and trafficClass field. */
    std::optional<std::uint32_t> initiatorClass(int version, std::uint32_t trafficClass)
    {
        auto config = mxlFabricsInitiatorConfig{};
        config.version = version;
        config.trafficClass = trafficClass;
        return libfabricTrafficClass(config);
    }

    /** \brief The status fiOpenCall() reports when the call it wraps returns \p fiErrno for an object opened from \p info.
     * MXL_STATUS_OK when the call succeeds.
     */
    mxlStatus statusOfRefusal(::fi_info const* info, int fiErrno)
    {
        try
        {
            fiOpenCall(info, [fiErrno]() { return fiErrno; }, "open");
        }
        catch (Exception const& e)
        {
            return e.status();
        }
        return MXL_STATUS_OK;
    }
}

TEST_CASE("ofi: TrafficClass - a version 0 config has no class, whatever the field holds", "[ofi][TrafficClass]")
{
    REQUIRE(targetClass(0, MXL_FABRICS_TC_UNSPEC) == std::nullopt);
    REQUIRE(targetClass(0, MXL_FABRICS_TC_DSCP(34)) == std::nullopt);
    REQUIRE(targetClass(0, 0xdeadbeefu) == std::nullopt);
    REQUIRE(initiatorClass(0, 0xdeadbeefu) == std::nullopt);
}

TEST_CASE("ofi: TrafficClass - unspecified keeps the provider default", "[ofi][TrafficClass]")
{
    REQUIRE(targetClass(1, MXL_FABRICS_TC_UNSPEC) == std::nullopt);
    REQUIRE(initiatorClass(1, MXL_FABRICS_TC_UNSPEC) == std::nullopt);
}

TEST_CASE("ofi: TrafficClass - labels map to libfabric's FI_TC_*", "[ofi][TrafficClass]")
{
    REQUIRE(targetClass(1, MXL_FABRICS_TC_BEST_EFFORT) == FI_TC_BEST_EFFORT);
    REQUIRE(targetClass(1, MXL_FABRICS_TC_LOW_LATENCY) == FI_TC_LOW_LATENCY);
    REQUIRE(targetClass(1, MXL_FABRICS_TC_DEDICATED_ACCESS) == FI_TC_DEDICATED_ACCESS);
    REQUIRE(targetClass(1, MXL_FABRICS_TC_BULK_DATA) == FI_TC_BULK_DATA);
    REQUIRE(targetClass(1, MXL_FABRICS_TC_SCAVENGER) == FI_TC_SCAVENGER);
    REQUIRE(targetClass(1, MXL_FABRICS_TC_NETWORK_CTRL) == FI_TC_NETWORK_CTRL);
    REQUIRE(initiatorClass(1, MXL_FABRICS_TC_BULK_DATA) == FI_TC_BULK_DATA);
}

TEST_CASE("ofi: TrafficClass - a DSCP maps to fi_tc_dscp_set, DSCP 0 included", "[ofi][TrafficClass]")
{
    REQUIRE(targetClass(1, MXL_FABRICS_TC_DSCP(34)) == ::fi_tc_dscp_set(34));
    REQUIRE(initiatorClass(1, MXL_FABRICS_TC_DSCP(10)) == ::fi_tc_dscp_set(10));
    REQUIRE(targetClass(1, MXL_FABRICS_TC_DSCP(0)) == ::fi_tc_dscp_set(0));
    REQUIRE(targetClass(1, MXL_FABRICS_TC_DSCP(0)) != FI_TC_UNSPEC);
    REQUIRE(::fi_tc_dscp_get(*targetClass(1, MXL_FABRICS_TC_DSCP(34))) == 34);
}

TEST_CASE("ofi: TrafficClass - unknown values are refused", "[ofi][TrafficClass]")
{
    REQUIRE_THROWS_AS(targetClass(1, 7), Exception);
    REQUIRE_THROWS_AS(initiatorClass(1, MXL_FABRICS_TC_DSCP_FLAG | 64), Exception);
    REQUIRE_THROWS_AS(targetClass(1, 0x200), Exception);
}

TEST_CASE("ofi: TrafficClass - a connection-request info is copied only when it lacks the class", "[ofi][TrafficClass]")
{
    auto domain = getDomain();
    auto info = domain->fabric()->info();
    info->tx_attr->tclass = FI_TC_UNSPEC;

    REQUIRE_FALSE(withTrafficClass(info, std::nullopt).has_value());

    auto const copy = withTrafficClass(info, ::fi_tc_dscp_set(34));
    REQUIRE(copy.has_value());
    REQUIRE((*copy)->tx_attr->tclass == ::fi_tc_dscp_set(34));
    REQUIRE(info->tx_attr->tclass == FI_TC_UNSPEC); // the provider's info is left as it was

    info->tx_attr->tclass = ::fi_tc_dscp_set(34);
    REQUIRE_FALSE(withTrafficClass(info, ::fi_tc_dscp_set(34)).has_value());
}

TEST_CASE("ofi: TrafficClass - a provider's refusal of the class is a proper status", "[ofi][TrafficClass]")
{
    auto domain = getDomain();
    auto info = domain->fabric()->info();

    info->tx_attr->tclass = ::fi_tc_dscp_set(34);
    REQUIRE(statusOfRefusal(info.raw(), -FI_EINVAL) == MXL_ERR_INVALID_ARG);
    REQUIRE(statusOfRefusal(info.raw(), -FI_ENODATA) == MXL_ERR_UNSUPPORTED_OPERATION);
    REQUIRE(statusOfRefusal(info.raw(), -FI_EOPNOTSUPP) == MXL_ERR_UNSUPPORTED_OPERATION);
    REQUIRE(statusOfRefusal(info.raw(), -FI_EAGAIN) == MXL_ERR_NOT_READY); // not a refusal: the generic mapping
    REQUIRE(statusOfRefusal(info.raw(), 0) == MXL_STATUS_OK);

    // Without a class the generic mapping stays.
    info->tx_attr->tclass = FI_TC_UNSPEC;
    REQUIRE(statusOfRefusal(info.raw(), -FI_EINVAL) == MXL_ERR_UNKNOWN);
}

TEST_CASE("ofi: TrafficClass - applied to the info, carried by the endpoints opened from it", "[ofi][TrafficClass][Endpoint]")
{
    auto domain = getDomain();
    auto const tclass = ::fi_tc_dscp_set(34);

    applyTrafficClass(domain->fabric()->info().raw(), std::nullopt);
    REQUIRE(domain->fabric()->info()->tx_attr->tclass == FI_TC_UNSPEC);

    applyTrafficClass(domain->fabric()->info().raw(), tclass);
    REQUIRE(domain->fabric()->info()->tx_attr->tclass == tclass);

    // The tcp provider opens an endpoint from an info with a DSCP class (of the classes it reads FI_TC_BULK_DATA only, for TCP_NODELAY).
    auto endpoint = Endpoint::create(domain);
    REQUIRE(endpoint.info()->tx_attr->tclass == tclass);
}
