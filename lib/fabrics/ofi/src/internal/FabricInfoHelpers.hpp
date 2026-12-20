// SPDX-FileCopyrightText: 2026 Contributors to the Media eXchange Layer project.
//
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
#include <mxl/fabrics.h>
#include "Exception.hpp"
#include "FabricInfo.hpp"

namespace mxl::lib::fabrics::ofi
{
    void requireCapability(FabricInfoView info, std::uint64_t cap, std::string_view message);

    /** \brief The libfabric tclass (fi_tx_attr::tclass) for a config's trafficClass field.
     *
     * This is the one place that decides whether a class is applied: the field is read only from a config whose version is 1 or
     * above (a version 0 caller has a shorter struct). Version 0 and MXL_FABRICS_TC_UNSPEC give std::nullopt: the provider default.
     * Labels map to FI_TC_*, MXL_FABRICS_TC_DSCP(dscp) to fi_tc_dscp_set(dscp). Any other value throws an invalid-argument exception.
     */
    [[nodiscard]]
    std::optional<std::uint32_t> libfabricTrafficClass(mxlFabricsTargetConfig const& config);
    /** \copydoc libfabricTrafficClass(mxlFabricsTargetConfig const&) */
    [[nodiscard]]
    std::optional<std::uint32_t> libfabricTrafficClass(mxlFabricsInitiatorConfig const& config);

    /** \brief Set the class on the endpoints opened from this info: tx_attr->tclass. Nothing changes for std::nullopt.
     */
    void applyTrafficClass(::fi_info* info, std::optional<std::uint32_t> tclass) noexcept;

    /** \brief A copy of \p info that carries \p tclass, for an info the provider made (a connection request's).
     *
     * std::nullopt, and no copy, when there is no class or the info already carries it: the caller then uses \p info as it is.
     */
    [[nodiscard]]
    std::optional<FabricInfo> withTrafficClass(FabricInfoView info, std::optional<std::uint32_t> tclass);

    /** \brief The status of a provider's refusal, when an object opened from an info that carries a traffic class fails.
     *
     * -FI_EINVAL is MXL_ERR_INVALID_ARG (the provider calls the class invalid), -FI_ENODATA and -FI_EOPNOTSUPP are
     * MXL_ERR_UNSUPPORTED_OPERATION (the provider, or the core provider under a utility provider, has no such class).
     * std::nullopt for an info without a class or another error: the status stays as fiCall made it.
     */
    [[nodiscard]]
    std::optional<mxlStatus> trafficClassRefusalStatus(::fi_info const* info, int fiErrno) noexcept;

    /** \brief fiCall() for a call that opens a fabric object (domain, endpoint, passive endpoint) from \p info.
     *
     * When the call fails and \p info carries a traffic class, the error is reported with trafficClassRefusalStatus() instead of
     * the generic mapping, and the message names the class.
     */
    template<typename F, typename... T>
    int fiOpenCall(::fi_info const* info, F&& fun, std::string_view msg, T&&... args)
    {
        try
        {
            return fiCall(std::forward<F>(fun), msg, std::forward<T>(args)...);
        }
        catch (FabricException const& e)
        {
            if (auto const status = trafficClassRefusalStatus(info, e.fiErrno()); status)
            {
                throw FabricException{
                    fmt::format("{} (the endpoint info carries traffic class 0x{:x})", e.what(), info->tx_attr->tclass), *status, e.fiErrno()};
            }
            throw;
        }
    }
}
