// SPDX-FileCopyrightText: 2026 Contributors to the Media eXchange Layer project.
//
// SPDX-License-Identifier: Apache-2.0

#include "WriteQueue.hpp"
#include "Exception.hpp"

namespace mxl::lib::fabrics::ofi
{
    WriteQueue::WriteQueue(std::size_t capacity)
        : _slots(capacity)
    {
        if (capacity == 0)
        {
            throw Exception::invalidArgument("A write queue needs room for at least one write.");
        }
    }

    void WriteQueue::push(std::span<LocalRegion const> local, RemoteRegion const& remote, ::fi_addr_t destAddr, std::optional<std::uint32_t> immData)
    {
        if (_size == _slots.size())
        {
            throw Exception::invalidState("The write queue is full.");
        }

        auto& slot = _slots[(_head + _size) % _slots.size()];
        slot.local.assign(local.begin(), local.end());
        slot.remote = remote;
        slot.destAddr = destAddr;
        slot.immData = immData;
        ++_size;
    }

    QueuedWrite const& WriteQueue::front() const
    {
        if (_size == 0)
        {
            throw Exception::invalidState("The write queue is empty.");
        }

        return _slots[_head];
    }

    void WriteQueue::pop() noexcept
    {
        if (_size == 0)
        {
            return;
        }

        _head = (_head + 1) % _slots.size();
        --_size;
    }

    void WriteQueue::clear() noexcept
    {
        _head = 0;
        _size = 0;
    }

    bool WriteQueue::empty() const noexcept
    {
        return _size == 0;
    }

    std::size_t WriteQueue::size() const noexcept
    {
        return _size;
    }

    std::size_t WriteQueue::capacity() const noexcept
    {
        return _slots.size();
    }

    std::size_t WriteQueue::available() const noexcept
    {
        return _slots.size() - _size;
    }
}
