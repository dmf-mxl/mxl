// SPDX-FileCopyrightText: 2026 Contributors to the Media eXchange Layer project.
//
// SPDX-License-Identifier: Apache-2.0

#include <cstdint>
#include <array>
#include <optional>
#include <catch2/catch_test_macros.hpp>
#include "WriteQueue.hpp"

using namespace mxl::lib::fabrics::ofi;

namespace
{
    RemoteRegion remoteAt(std::uint64_t addr)
    {
        return RemoteRegion{.addr = addr, .len = 64, .rkey = 7};
    }
}

TEST_CASE("ofi: WriteQueue returns writes in the same order they were pushed in", "[ofi][WriteQueue]")
{
    auto queue = WriteQueue{3};
    auto const local = std::array{
        LocalRegion{.addr = 0x1000, .len = 16, .desc = nullptr},
        LocalRegion{.addr = 0x2000, .len = 32, .desc = nullptr},
    };

    queue.push(local, remoteAt(0x100), 5, std::nullopt);
    queue.push(std::span{local}.first(1), remoteAt(0x200), 6, 42U);
    REQUIRE(queue.size() == 2);
    REQUIRE(queue.available() == 1);

    REQUIRE(queue.front().local.size() == 2);
    REQUIRE(queue.front().local[1].addr == 0x2000);
    REQUIRE(queue.front().remote == remoteAt(0x100));
    REQUIRE(queue.front().destAddr == 5);
    REQUIRE_FALSE(queue.front().immData);
    queue.pop();

    REQUIRE(queue.front().local.size() == 1);
    REQUIRE(queue.front().remote == remoteAt(0x200));
    REQUIRE(queue.front().immData == 42U);
    queue.pop();

    REQUIRE(queue.empty());
}

TEST_CASE("ofi: WriteQueue wraps around and keeps the order", "[ofi][WriteQueue]")
{
    auto queue = WriteQueue{2};
    auto const local = std::array{
        LocalRegion{.addr = 0x1000, .len = 16, .desc = nullptr}
    };

    for (auto addr = std::uint64_t{0}; addr < 10; ++addr)
    {
        queue.push(local, remoteAt(addr), 0, std::nullopt);
        if (queue.available() == 0)
        {
            REQUIRE(queue.front().remote.addr == addr - 1);
            queue.pop();
        }
    }

    REQUIRE(queue.size() == 1);
    REQUIRE(queue.front().remote.addr == 9);
}

TEST_CASE("ofi: WriteQueue rejects pushing when full and reading when empty", "[ofi][WriteQueue]")
{
    auto queue = WriteQueue{1};
    auto const local = std::array{
        LocalRegion{.addr = 0x1000, .len = 16, .desc = nullptr}
    };

    REQUIRE_THROWS(queue.front());
    queue.pop();
    REQUIRE(queue.empty());

    queue.push(local, remoteAt(0), 0, std::nullopt);
    REQUIRE_THROWS(queue.push(local, remoteAt(1), 0, std::nullopt));
    REQUIRE(queue.front().remote.addr == 0);

    queue.clear();
    REQUIRE(queue.empty());
    REQUIRE(queue.available() == 1);
}

TEST_CASE("ofi: WriteQueue needs a capacity", "[ofi][WriteQueue]")
{
    REQUIRE_THROWS(WriteQueue{0});
}
