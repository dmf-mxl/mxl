// SPDX-FileCopyrightText: 2026 Contributors to the Media eXchange Layer project.
//
// SPDX-License-Identifier: Apache-2.0

#include <cstdint>
#include <span>
#include <vector>
#include <catch2/catch_test_macros.hpp>
#include "LocalRegion.hpp"
#include "RemoteRegion.hpp"
#include "TransferWriter.hpp"

using namespace mxl::lib::fabrics::ofi;

namespace
{
    constexpr auto remoteBase = std::uint64_t{0x80000};

    std::vector<LocalRegion> makeRegions(std::vector<std::size_t> const& lengths)
    {
        auto regions = std::vector<LocalRegion>{};
        auto addr = std::uint64_t{0x1000};
        for (auto const length : lengths)
        {
            regions.push_back(LocalRegion{.addr = addr, .len = length, .desc = nullptr});
            addr += 0x1000;
        }
        return regions;
    }

    struct Chunk
    {
        std::size_t begin;
        std::size_t size;
        RemoteRegion remote;
        bool isLast;
    };

    std::vector<Chunk> collectChunks(std::vector<LocalRegion> const& regions, std::size_t remoteLength, std::size_t iovLimit)
    {
        auto const write = RmaWrite{
            .local = regions, .remote = RemoteRegion{.addr = remoteBase, .len = remoteLength, .rkey = 7}
        };

        auto chunks = std::vector<Chunk>{};
        forEachChunk(write,
            iovLimit,
            [&](std::span<LocalRegion const> local, RemoteRegion const& remote, bool isLast)
            {
                auto const begin = static_cast<std::size_t>(local.data() - regions.data());
                chunks.push_back(Chunk{.begin = begin, .size = local.size(), .remote = remote, .isLast = isLast});
            });
        return chunks;
    }
}

TEST_CASE("ofi: forEachChunk keeps a write that fits in one chunk", "[ofi][TransferWriter]")
{
    auto const regions = makeRegions({16, 32, 8});
    auto const chunks = collectChunks(regions, 128, 4);

    REQUIRE(chunks.size() == 1);
    REQUIRE(chunks[0].begin == 0);
    REQUIRE(chunks[0].size == 3);
    REQUIRE(chunks[0].remote == RemoteRegion{.addr = remoteBase, .len = 56, .rkey = 7});
    REQUIRE(chunks[0].isLast);
}

TEST_CASE("ofi: forEachChunk splits by the iov limit and places chunks back to back", "[ofi][TransferWriter]")
{
    auto const regions = makeRegions({10, 20, 30, 40, 50});
    auto const chunks = collectChunks(regions, 150, 2);

    REQUIRE(chunks.size() == 3);
    REQUIRE(chunks[0].begin == 0);
    REQUIRE(chunks[0].size == 2);
    REQUIRE(chunks[0].remote == RemoteRegion{.addr = remoteBase, .len = 30, .rkey = 7});
    REQUIRE_FALSE(chunks[0].isLast);
    REQUIRE(chunks[1].begin == 2);
    REQUIRE(chunks[1].size == 2);
    REQUIRE(chunks[1].remote == RemoteRegion{.addr = remoteBase + 30, .len = 70, .rkey = 7});
    REQUIRE_FALSE(chunks[1].isLast);
    REQUIRE(chunks[2].begin == 4);
    REQUIRE(chunks[2].size == 1);
    REQUIRE(chunks[2].remote == RemoteRegion{.addr = remoteBase + 100, .len = 50, .rkey = 7});
    REQUIRE(chunks[2].isLast);
}

TEST_CASE("ofi: forEachChunk rejects invalid writes", "[ofi][TransferWriter]")
{
    SECTION("local regions larger than the remote region")
    {
        REQUIRE_THROWS(collectChunks(makeRegions({64, 64}), 100, 4));
    }

    SECTION("no local regions")
    {
        REQUIRE_THROWS(collectChunks(makeRegions({}), 100, 4));
    }

    SECTION("iov limit of zero")
    {
        REQUIRE_THROWS(collectChunks(makeRegions({8}), 100, 0));
    }
}
