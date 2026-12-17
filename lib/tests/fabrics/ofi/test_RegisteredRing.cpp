// SPDX-FileCopyrightText: 2026 Contributors to the Media eXchange Layer project.
//
// SPDX-License-Identifier: Apache-2.0

#include <cstdint>
#include <catch2/catch_test_macros.hpp>
#include <rdma/fabric.h>
#include "RegisteredRing.hpp"
#include "Util.hpp"

using namespace mxl::lib::fabrics::ofi;

TEST_CASE("ofi: RegisteredRing returns the entries in turn", "[ofi][RegisteredRing]")
{
    auto ring = RegisteredRing{3, 16};

    REQUIRE(ring.next() == 0);
    REQUIRE(ring.next() == 1);
    REQUIRE(ring.next() == 2);
    REQUIRE(ring.next() == 0);
    REQUIRE(ring.data(2) == ring.data(0) + 32);
}

TEST_CASE("ofi: RegisteredRing regions point at their entries", "[ofi][RegisteredRing]")
{
    auto domain = getDomain();
    auto ring = RegisteredRing{4, 24};

    REQUIRE_THROWS(ring.region(0));

    ring.registerMemory(*domain, FI_WRITE);
    REQUIRE_THROWS(ring.registerMemory(*domain, FI_WRITE));

    for (auto index = std::size_t{0}; index < ring.entryCount(); ++index)
    {
        auto const region = ring.region(index);
        REQUIRE(region.addr == reinterpret_cast<std::uintptr_t>(ring.data(index)));
        REQUIRE(region.len == 24);
    }
}

TEST_CASE("ofi: RegisteredRing rejects empty rings", "[ofi][RegisteredRing]")
{
    REQUIRE_THROWS(RegisteredRing{0, 16});
    REQUIRE_THROWS(RegisteredRing{4, 0});
}
