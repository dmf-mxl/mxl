// SPDX-FileCopyrightText: 2026 Contributors to the Media eXchange Layer project.
//
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>
#include <rdma/fabric.h>
#include "LocalRegion.hpp"
#include "RemoteRegion.hpp"

namespace mxl::lib::fabrics::ofi
{
    /** \brief A write that waits in a WriteQueue. The local regions are a copy.
     */
    struct QueuedWrite
    {
        std::vector<LocalRegion> local;
        RemoteRegion remote{};
        ::fi_addr_t destAddr{FI_ADDR_UNSPEC};
        std::optional<std::uint32_t> immData;
    };

    /** \brief A first in, first out queue of writes with a fixed capacity.
     *
     * The slots are allocated once and reused, including the vectors of local regions, so pushing does not allocate once a slot has
     * held a write with as many local regions before.
     */
    class WriteQueue
    {
    public:
        /** \brief Throws an Exception if capacity is 0.
         */
        explicit WriteQueue(std::size_t capacity);

        /** \brief Copy a write to the back of the queue. Throws an Exception if the queue is full.
         */
        void push(std::span<LocalRegion const> local, RemoteRegion const& remote, ::fi_addr_t destAddr, std::optional<std::uint32_t> immData);

        /** \brief Return the oldest write. Throws an Exception if the queue is empty.
         */
        [[nodiscard]]
        QueuedWrite const& front() const;

        /** \brief Remove the oldest write. Does nothing if the queue is empty.
         */
        void pop() noexcept;

        /** \brief Remove all writes.
         */
        void clear() noexcept;

        [[nodiscard]]
        bool empty() const noexcept;

        [[nodiscard]]
        std::size_t size() const noexcept;

        [[nodiscard]]
        std::size_t capacity() const noexcept;

        /** \brief Return how many more writes fit.
         */
        [[nodiscard]]
        std::size_t available() const noexcept;

    private:
        std::vector<QueuedWrite> _slots;
        std::size_t _head{0};
        std::size_t _size{0};
    };
}
