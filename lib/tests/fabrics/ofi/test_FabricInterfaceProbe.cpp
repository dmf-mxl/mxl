// SPDX-FileCopyrightText: 2026 Contributors to the Media eXchange Layer project.
// SPDX-License-Identifier: Apache-2.0

#include <cstring>
#include <optional>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <rdma/fabric.h>
#include <mxl/fabrics.h>
#include "FabricInfo.hpp"
#include "FabricInterfaceProbe.hpp"
#include "ProviderConfig.hpp"

using namespace mxl::lib::fabrics::ofi;

namespace
{
    FabricInfo infoWithFabricName(char const* name)
    {
        auto info = FabricInfo::empty();
        // fi_freeinfo() frees the name, so it must be allocated with malloc.
        info->fabric_attr->name = (name == nullptr) ? nullptr : ::strdup(name);
        return info;
    }
}

TEST_CASE("ofi: EFA provider config accepts only the efa fabric name", "[ofi][FabricInterfaceProbe]")
{
    auto const isTarget = GENERATE(true, false);
    auto const caps = ProviderCapabilities{.maxMessageSize = 0, .interfaceCaps = MXL_FABRICS_IFACE_CAP_REMOTE_WRITE};
    auto const config = ProviderConfig::efa(isTarget, caps);

    REQUIRE(config.isSupportedFabricName(infoWithFabricName("efa").view()));
    REQUIRE_FALSE(config.isSupportedFabricName(infoWithFabricName("efa-direct").view()));
    REQUIRE_FALSE(config.isSupportedFabricName(infoWithFabricName(nullptr).view()));
}

TEST_CASE("ofi: Provider configs without fabric names accept any fabric name", "[ofi][FabricInterfaceProbe]")
{
    auto const config = ProviderConfig::tcp(false, std::nullopt);

    REQUIRE(config.isSupportedFabricName(infoWithFabricName("192.168.0.0/24").view()));
    REQUIRE(config.isSupportedFabricName(infoWithFabricName(nullptr).view()));
}

TEST_CASE("ofi: selectSourceInterface returns a supported TCP interface", "[ofi][FabricInterfaceProbe]")
{
    auto const isTarget = GENERATE(true, false);

    auto config = mxlFabricsInterfaceConfig{};
    config.version = MXL_FABRICS_API_VERSION;
    config.provider = MXL_FABRICS_PROVIDER_TCP;
    config.caps.version = MXL_FABRICS_API_VERSION;
    config.caps.flags = MXL_FABRICS_IFACE_CAP_REMOTE_WRITE;
    config.address.node = "127.0.0.1";

    auto const [info, providerConfig] = selectSourceInterface(config, isTarget);
    REQUIRE(std::string{info->fabric_attr->prov_name}.starts_with("tcp"));
    REQUIRE(providerConfig.isSupportedFabricName(info.view()));
}
