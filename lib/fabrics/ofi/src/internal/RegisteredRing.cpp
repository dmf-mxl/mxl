// SPDX-FileCopyrightText: 2026 Contributors to the Media eXchange Layer project.
//
// SPDX-License-Identifier: Apache-2.0

#include "RegisteredRing.hpp"
#include "Exception.hpp"
#include "Region.hpp"

namespace mxl::lib::fabrics::ofi
{
    RegisteredRing::RegisteredRing(std::size_t entryCount, std::size_t entrySize)
        : _entryCount{entryCount}
        , _entrySize{entrySize}
    {
        if ((_entryCount == 0) || (_entrySize == 0))
        {
            throw Exception::invalidArgument("A ring needs at least one entry of at least one byte.");
        }

        _buffer.resize(_entryCount * _entrySize);
    }

    void RegisteredRing::registerMemory(Domain& domain, std::uint64_t access)
    {
        if (_region)
        {
            throw Exception::invalidState("Memory already registered.");
        }

        _region = domain.registerRegion(
            Region{reinterpret_cast<std::uintptr_t>(_buffer.data()), _buffer.size(), nullptr, nullptr, Region::Location::host()}, access);
    }

    std::size_t RegisteredRing::next() noexcept
    {
        auto const index = _nextEntry;
        _nextEntry = (_nextEntry + 1) % _entryCount;
        return index;
    }

    std::uint8_t* RegisteredRing::data(std::size_t index) noexcept
    {
        return _buffer.data() + (index * _entrySize);
    }

    LocalRegion RegisteredRing::region(std::size_t index) const
    {
        if (!_region)
        {
            throw Exception::invalidState("The ring is not registered.");
        }

        return _region->sub(index * _entrySize, _entrySize);
    }

    std::size_t RegisteredRing::entryCount() const noexcept
    {
        return _entryCount;
    }

    std::size_t RegisteredRing::entrySize() const noexcept
    {
        return _entrySize;
    }
}
