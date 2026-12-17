// SPDX-FileCopyrightText: 2026 Contributors to the Media eXchange Layer project.
//
// SPDX-License-Identifier: Apache-2.0

#include <cstdint>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include "TransferSizing.hpp"

using namespace mxl::lib::fabrics::ofi;

namespace
{
    // 2 channels: one header and up to 4 fragments per transfer.
    constexpr auto Audio = DataLayout::Continuous{.sampleSize = 4, .channelCount = 2, .bufferLength = 48};
}

TEST_CASE("ofi: maxIovsPerTransfer counts the header and two fragments per channel", "[ofi][TransferSizing]")
{
    REQUIRE(maxIovsPerTransfer(Audio) == 5);
}

TEST_CASE("ofi: needsStaging only when writes are unordered and a transfer does not fit", "[ofi][TransferSizing]")
{
    REQUIRE(needsStaging(Audio, 4, WriteOrdering::Unordered));
    REQUIRE_FALSE(needsStaging(Audio, 5, WriteOrdering::Unordered));
    REQUIRE_FALSE(needsStaging(Audio, 4, WriteOrdering::Ordered));
}

TEST_CASE("ofi: maxWritesPerTransfer for audio", "[ofi][TransferSizing]")
{
    auto const layout = DataLayout::fromContinuous(Audio.sampleSize, Audio.channelCount, Audio.bufferLength);

    REQUIRE(maxWritesPerTransfer(layout, 5, WriteOrdering::Ordered) == 1);
    REQUIRE(maxWritesPerTransfer(layout, 4, WriteOrdering::Ordered) == 2);
    REQUIRE(maxWritesPerTransfer(layout, 1, WriteOrdering::Ordered) == 5);
    REQUIRE(maxWritesPerTransfer(layout, 4, WriteOrdering::Unordered) == 1);
    REQUIRE(maxWritesPerTransfer(layout, 5, WriteOrdering::Unordered) == 1);
}

TEST_CASE("ofi: maxWritesPerTransfer for video is one write per active plane", "[ofi][TransferSizing]")
{
    auto const onePlane = DataLayout::fromDiscrete(std::array<std::uint32_t, MXL_MAX_PLANES_PER_GRAIN>{5120}, 1080);
    auto const twoPlanes = DataLayout::fromDiscrete(std::array<std::uint32_t, MXL_MAX_PLANES_PER_GRAIN>{5120, 1920}, 1080);

    REQUIRE(maxWritesPerTransfer(onePlane, 1, WriteOrdering::Ordered) == 1);
    REQUIRE(maxWritesPerTransfer(twoPlanes, 1, WriteOrdering::Ordered) == 2);
    REQUIRE(maxWritesPerTransfer(twoPlanes, 4, WriteOrdering::Unordered) == 2);
}

TEST_CASE("ofi: initiatorCqDepth makes room for the writes of the default number of transfers", "[ofi][TransferSizing]")
{
    auto const audio = DataLayout::fromContinuous(Audio.sampleSize, Audio.channelCount, Audio.bufferLength);
    auto const twoPlanes = DataLayout::fromDiscrete(std::array<std::uint32_t, MXL_MAX_PLANES_PER_GRAIN>{5120, 1920}, 1080);

    // Ordered audio with 5 iovs and an iov_limit of 2 takes 3 writes per transfer. Unordered audio is staged into one write.
    REQUIRE(initiatorCqDepth(audio, 0, 2, WriteOrdering::Ordered) == defaultTransfersPerProgress * 3);
    REQUIRE(initiatorCqDepth(audio, 0, 2, WriteOrdering::Unordered) == defaultTransfersPerProgress);
    REQUIRE(initiatorCqDepth(audio, 0, 5, WriteOrdering::Ordered) == defaultTransfersPerProgress);
    REQUIRE(initiatorCqDepth(twoPlanes, 0, 4, WriteOrdering::Ordered) == defaultTransfersPerProgress * 2);
}

TEST_CASE("ofi: initiatorCqDepth is at least the transmit queue size", "[ofi][TransferSizing]")
{
    auto const twoPlanes = DataLayout::fromDiscrete(std::array<std::uint32_t, MXL_MAX_PLANES_PER_GRAIN>{5120, 1920}, 1080);

    // The transmit queue size counts writes, so it is not multiplied by the writes per transfer.
    REQUIRE(initiatorCqDepth(twoPlanes, 4096, 4, WriteOrdering::Unordered) == 4096);
    REQUIRE(initiatorCqDepth(twoPlanes, 4, 4, WriteOrdering::Ordered) == defaultTransfersPerProgress * 2);
}
