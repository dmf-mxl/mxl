// SPDX-FileCopyrightText: 2025 Contributors to the Media eXchange Layer project.
// SPDX-License-Identifier: Apache-2.0

#include "AudioBounceBuffer.hpp"
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <bit>
#include "AudioSampleRange.hpp"
#include "Exception.hpp"

namespace mxl::lib::fabrics::ofi
{

    std::size_t audioEntrySize(DataLayout::Continuous const& layout, std::size_t count) noexcept
    {
        return sizeof(AudioEntryHeader) + sampleBytes(layout, count);
    }

    std::size_t maxCountPerEntry(DataLayout::Continuous const& layout, std::size_t entrySize) noexcept
    {
        auto const oneSampleSize = sampleBytes(layout, 1);
        if ((entrySize <= sizeof(AudioEntryHeader)) || (oneSampleSize == 0))
        {
            return 0;
        }
        return (entrySize - sizeof(AudioEntryHeader)) / oneSampleSize;
    }

    AudioBounceBufferEntry::AudioBounceBufferEntry(std::uint32_t size)
        : _data(sizeof(AudioEntryHeader) + size)
    {}

    AudioEntryHeader const* AudioBounceBufferEntry::header() const noexcept
    {
        // The header is located at the beginning of the buffer, so we can reinterpret the start of the data as an AudioEntryHeader
        return std::bit_cast<AudioEntryHeader const*>(_data.data());
    }

    std::uint8_t const* AudioBounceBufferEntry::samples() const noexcept
    {
        return _data.data() + sizeof(AudioEntryHeader); // Offset the pointer by the size of the header to get to the samples
    }

    std::uint8_t const* AudioBounceBufferEntry::data() const noexcept
    {
        return _data.data();
    }

    std::size_t AudioBounceBufferEntry::size() const noexcept
    {
        return _data.size();
    }

    AudioBounceBuffer::AudioBounceBuffer(std::size_t entryCount, std::size_t entrySize, DataLayout::Continuous layout)
        : _entries{entryCount, AudioBounceBufferEntry{static_cast<std::uint32_t>(entrySize)}}
        , _layout{layout}
    {}

    std::vector<Region> AudioBounceBuffer::getRegions() const noexcept
    {
        auto out = std::vector<Region>{};
        out.reserve(_entries.size());
        for (auto const& entry : _entries)
        {
            out.emplace_back(reinterpret_cast<std::uintptr_t>(entry.data()), entry.size(), nullptr, nullptr, Region::Location::host());
        }
        return out;
    }

    std::size_t AudioBounceBuffer::entryCount() const noexcept
    {
        return _entries.size();
    }

    std::size_t AudioBounceBuffer::entrySize() const noexcept
    {
        return _entries.empty() ? 0 : _entries.front().size();
    }

    AudioEntryHeader const& AudioBounceBuffer::unpack(std::size_t entryIndex, Region const& outRegion) const
    {
        auto const& entry = _entries.at(entryIndex);
        auto const* header = entry.header();

        if (header->count == 0)
        {
            // The header has not arrived yet.
            return *header;
        }

        if (header->count > _layout.bufferLength)
        {
            throw Exception::invalidArgument(
                "Invalid 'count' {} received in the header. More samples per channel than the ring holds ({}).", header->count, _layout.bufferLength);
        }

        if (header->count > maxCountPerEntry(_layout, entrySize()))
        {
            throw Exception::invalidArgument(
                "Invalid 'count' {} received in the header. That number of samples per channel would bust the bounce buffer entry.", header->count);
        }

        auto* outBase = reinterpret_cast<std::uint8_t*>(outRegion.base); // NOLINT(performance-no-int-to-ptr): base is the ring buffer address
        auto const* src = entry.samples();
        AudioSampleRange{_layout, header->headIndex, header->count}.forEachFragment(
            [&](std::size_t offset, std::size_t size)
            {
                std::memcpy(outBase + offset, src, size);
                src += size;
            });

        return *header;
    }
}
