// SPDX-FileCopyrightText: 2026 Contributors to the Media eXchange Layer project.
//
// SPDX-License-Identifier: Apache-2.0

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
