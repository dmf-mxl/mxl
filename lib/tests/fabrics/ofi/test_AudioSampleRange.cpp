// SPDX-FileCopyrightText: 2026 Contributors to the Media eXchange Layer project.
//
// SPDX-License-Identifier: Apache-2.0

#include <cstddef>
#include <cstdint>
#include <vector>
#include <catch2/catch_test_macros.hpp>
#include "AudioBounceBuffer.hpp"
#include "AudioSampleRange.hpp"

using namespace mxl::lib::fabrics::ofi;

namespace
{
    // 2 channels of 9 samples of 4 bytes. A channel is 36 bytes long.
    constexpr auto Layout = DataLayout::Continuous{.sampleSize = 4, .channelCount = 2, .bufferLength = 9};

    struct Fragment
    {
        std::size_t offset;
        std::size_t size;

        bool operator==(Fragment const&) const = default;
    };

    std::vector<Fragment> fragmentsOf(std::uint64_t headIndex, std::size_t count)
    {
        auto fragments = std::vector<Fragment>{};
        AudioSampleRange{Layout, headIndex, count}.forEachFragment([&](std::size_t offset, std::size_t size)
            { fragments.push_back(Fragment{.offset = offset, .size = size}); });
        return fragments;
    }
}

TEST_CASE("ofi: AudioSampleRange has one fragment per channel when it does not wrap", "[ofi][AudioSampleRange]")
{
    // Samples 2, 3 and 4 of each channel.
    REQUIRE(fragmentsOf(5, 3) == std::vector<Fragment>{
                                     {.offset = 8,  .size = 12},
                                     {.offset = 44, .size = 12}
    });
    REQUIRE(AudioSampleRange{Layout, 5, 3}.byteSize() == 24);
}

TEST_CASE("ofi: AudioSampleRange lists all fragments of a channel before the next channel", "[ofi][AudioSampleRange]")
{
    // Samples 6, 7, 8, then 0, 1 of each channel.
    REQUIRE(fragmentsOf(11, 5) ==
            std::vector<Fragment>{
                {.offset = 24, .size = 12},
                {.offset = 0,  .size = 8 },
                {.offset = 60, .size = 12},
                {.offset = 36, .size = 8 },
    });
    REQUIRE(AudioSampleRange{Layout, 11, 5}.byteSize() == 40);
}

TEST_CASE("ofi: AudioSampleRange covers the whole ring buffer", "[ofi][AudioSampleRange]")
{
    REQUIRE(fragmentsOf(9, 9) == std::vector<Fragment>{
                                     {.offset = 0,  .size = 36},
                                     {.offset = 36, .size = 36}
    });
    REQUIRE(fragmentsOf(13, 9) ==
            std::vector<Fragment>{
                {.offset = 16, .size = 20},
                {.offset = 0,  .size = 16},
                {.offset = 52, .size = 20},
                {.offset = 36, .size = 16},
    });
}

TEST_CASE("ofi: AudioSampleRange rejects empty and oversized ranges", "[ofi][AudioSampleRange]")
{
    REQUIRE_THROWS(AudioSampleRange{Layout, 5, 0});
    REQUIRE_THROWS(AudioSampleRange{Layout, 20, 10});
}

TEST_CASE("ofi: audio sample and entry sizes", "[ofi][AudioSampleRange][AudioBounceBuffer]")
{
    REQUIRE(sampleBytes(Layout, 5) == 40);
    REQUIRE(maxFragmentCount(Layout) == 4);

    REQUIRE(audioEntrySize(Layout, 5) == sizeof(AudioEntryHeader) + 40);
    REQUIRE(maxCountPerEntry(Layout, sizeof(AudioEntryHeader) + 40) == 5);
    REQUIRE(maxCountPerEntry(Layout, sizeof(AudioEntryHeader) + 47) == 5);
    REQUIRE(maxCountPerEntry(Layout, sizeof(AudioEntryHeader)) == 0);
    REQUIRE(maxCountPerEntry(Layout, 0) == 0);
}
