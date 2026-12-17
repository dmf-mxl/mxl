// SPDX-FileCopyrightText: 2026 Contributors to the Media eXchange Layer project.
// SPDX-License-Identifier: Apache-2.0

#include "AudioSampleRange.hpp"
#include <algorithm>
#include "Exception.hpp"

namespace mxl::lib::fabrics::ofi
{
    std::size_t sampleBytes(DataLayout::Continuous const& layout, std::size_t count) noexcept
    {
        return layout.sampleSize * layout.channelCount * count;
    }

    std::size_t maxFragmentCount(DataLayout::Continuous const& layout) noexcept
    {
        return 2 * layout.channelCount;
    }

    AudioSampleRange::AudioSampleRange(DataLayout::Continuous const& layout, std::uint64_t headIndex, std::size_t count)
        : _sampleSize{layout.sampleSize}
        , _channelCount{layout.channelCount}
        , _bufferLength{layout.bufferLength}
    {
        if ((count == 0) || (count > _bufferLength))
        {
            throw Exception::invalidArgument("A sample range needs between 1 and {} samples but has {}.", _bufferLength, count);
        }

        _startOffset = (headIndex + _bufferLength - count) % _bufferLength;
        _firstLength = std::min(count, _bufferLength - _startOffset);
        _secondLength = count - _firstLength;
    }

    std::size_t AudioSampleRange::byteSize() const noexcept
    {
        return _sampleSize * _channelCount * (_firstLength + _secondLength);
    }
}
