// SPDX-FileCopyrightText: 2026 Contributors to the Media eXchange Layer project.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstddef>
#include <cstdint>
#include "DataLayout.hpp"

namespace mxl::lib::fabrics::ofi
{
    /** \brief Return the number of bytes that count samples of every channel take. */
    [[nodiscard]]
    std::size_t sampleBytes(DataLayout::Continuous const& layout, std::size_t count) noexcept;

    /** \brief Return the largest number of fragments of an AudioSampleRange, which is two per channel. */
    [[nodiscard]]
    std::size_t maxFragmentCount(DataLayout::Continuous const& layout) noexcept;

    /** \brief The samples [headIndex - count, headIndex) of every channel of an audio ring buffer.
     *
     * The ring buffer stores the channels one after the other, each bufferLength samples long. In each channel the range is one fragment,
     * or two when it wraps around the end of the channel.
     */
    class AudioSampleRange
    {
    public:
        /** \brief Throws an Exception if count is 0 or larger than the buffer length. */
        AudioSampleRange(DataLayout::Continuous const& layout, std::uint64_t headIndex, std::size_t count);

        /** \brief Call fn(byteOffset, byteSize) for every fragment. The offset is relative to the start of the ring buffer.
         *
         * All fragments of a channel come before the fragments of the next channel. The initiator writes the fragments in order into a bounce
         * buffer entry, and the target copies them out in the same order. The order has to be the same on both sides. The fragment sizes
         * can differ between the two sides when their ring buffers wrap at different points, so going fragment by fragment over all
         * channels would mix up the channel data.
         */
        template<typename Fn>
        void forEachFragment(Fn&& fn) const
        {
            auto const channelStride = _sampleSize * _bufferLength;
            for (auto channel = std::size_t{0}; channel < _channelCount; ++channel)
            {
                auto const channelOffset = channel * channelStride;
                fn(channelOffset + (_startOffset * _sampleSize), _firstLength * _sampleSize);
                if (_secondLength > 0)
                {
                    fn(channelOffset, _secondLength * _sampleSize);
                }
            }
        }

        /** \brief Return the size of all fragments together. */
        [[nodiscard]]
        std::size_t byteSize() const noexcept;

    private:
        std::size_t _sampleSize;
        std::size_t _channelCount;
        std::size_t _bufferLength;
        std::size_t _startOffset{0};  /**< Sample offset of the first fragment in each channel. */
        std::size_t _firstLength{0};  /**< Samples in the first fragment. */
        std::size_t _secondLength{0}; /**< Samples in the second fragment, which starts at offset 0. 0 when the range does not wrap. */
    };
}
