// SPDX-FileCopyrightText: 2026 Contributors to the Media eXchange Layer project.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstddef>
#include "DataLayout.hpp"

namespace mxl::lib::fabrics::ofi
{
    /** \brief Return the largest number of local regions in one sample transfer: the entry header and the fragments of all channels. */
    [[nodiscard]]
    std::size_t maxIovsPerTransfer(DataLayout::Continuous const& layout) noexcept;
}
