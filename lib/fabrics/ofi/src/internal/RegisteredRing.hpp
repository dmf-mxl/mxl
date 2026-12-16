// SPDX-FileCopyrightText: 2026 Contributors to the Media eXchange Layer project.
//
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>
#include "Domain.hpp"
#include "LocalRegion.hpp"

namespace mxl::lib::fabrics::ofi
{
    /** \brief A host buffer of entryCount entries of entrySize bytes, registered as one memory region.
     * The ring does not track when an entry is free again. */
    class RegisteredRing
    {
    public:
        /** \brief Allocate the buffer. Throws an Exception if entryCount or entrySize is 0. */
        RegisteredRing(std::size_t entryCount, std::size_t entrySize);

        /** \brief Register the buffer with the domain. Throws an Exception if it is already registered. */
        void registerMemory(Domain& domain, std::uint64_t access);

        /** \brief Return the index of the entry to use, and move on to the following entry. */
        std::size_t next() noexcept;

        /** \brief Return the start of an entry. */
        [[nodiscard]]
        std::uint8_t* data(std::size_t index) noexcept;

        /** \brief Return the registered local region of an entry. Throws an Exception if the buffer is not registered. */
        [[nodiscard]]
        LocalRegion region(std::size_t index) const;

        [[nodiscard]]
        std::size_t entryCount() const noexcept;

        [[nodiscard]]
        std::size_t entrySize() const noexcept;

    private:
        std::size_t _entryCount;
        std::size_t _entrySize;
        std::size_t _nextEntry{0};
        std::vector<std::uint8_t> _buffer;
        std::optional<LocalRegion> _region; /**< Registered local region of _buffer. */
    };
}
