// SPDX-FileCopyrightText: 2026 Contributors to the Media eXchange Layer project.
//
// SPDX-License-Identifier: Apache-2.0

#include "Domain.hpp"
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>
#include <rdma/fabric.h>
#include "Exception.hpp"
#include "Fabric.hpp"
#include "MemoryRegion.hpp"
#include "Region.hpp"
#include "RegisteredRegion.hpp"

namespace mxl::lib::fabrics::ofi
{
    Domain::Domain(::fid_domain* raw, std::shared_ptr<Fabric> fabric, std::vector<RegisteredRegion> registeredRegions)
        : _raw(raw)
        , _fabric(std::move(fabric))
        , _registeredRegions(std::move(registeredRegions))
    {}

    Domain::~Domain()
    {
        catchAndLogFabricError([this]() { close(); }, "Failed to close domain");
    }

    std::shared_ptr<Domain> Domain::open(std::shared_ptr<Fabric> fabric)
    {
        ::fid_domain* domain;

        fiCall(::fi_domain2, "Failed to open domain", fabric->raw(), fabric->info().raw(), &domain, 0, nullptr);

        struct MakeSharedEnabler : public Domain
        {
            MakeSharedEnabler(::fid_domain* domain, std::shared_ptr<Fabric> fabric, std::vector<RegisteredRegion> registerRegions)
                : Domain(domain, std::move(fabric), std::move(registerRegions))
            {}
        };

        return std::make_shared<MakeSharedEnabler>(domain, std::move(fabric), std::vector<RegisteredRegion>{});
    }

    std::vector<LocalRegion> Domain::registerRegions(std::vector<Region> const& regions, std::uint64_t access)
    {
        auto localRegions = std::vector<LocalRegion>{};
        localRegions.reserve(regions.size());
        for (auto const& region : regions)
        {
            localRegions.push_back(registerRegion(region, access));
        }
        return localRegions;
    }

    LocalRegion Domain::registerRegion(Region const& region, std::uint64_t access)
    {
        return _registeredRegions.emplace_back(registerRegionImpl(region, access)).toLocal();
    }

    std::vector<LocalRegion> Domain::localRegions() const noexcept
    {
        return toLocal(_registeredRegions);
    }

    std::vector<RemoteRegion> Domain::remoteRegions() const noexcept
    {
        return toRemote(_registeredRegions, usingVirtualAddresses());
    }

    bool Domain::usingVirtualAddresses() const noexcept
    {
        return (_fabric->info().raw()->domain_attr->mr_mode & FI_MR_VIRT_ADDR) != 0;
    }

    bool Domain::usingRecvBufForCqData() const noexcept
    {
        return (_fabric->info().raw()->rx_attr->mode & FI_RX_CQ_DATA) != 0;
    }

    std::shared_ptr<Fabric> Domain::fabric() const noexcept
    {
        return _fabric;
    }

    RegisteredRegion Domain::registerRegionImpl(Region const& region, std::uint64_t access)
    {
        return RegisteredRegion{MemoryRegion::reg(*this, region, access), region};
    }

    void Domain::close()
    {
        _registeredRegions.clear();

        if (_raw != nullptr)
        {
            fiCall(::fi_close, "Failed to close domain", &_raw->fid);
            _raw = nullptr;
        }
    }

    Domain::Domain(Domain&& other) noexcept
        : _raw(other._raw)
        , _fabric(std::move(other._fabric))
        , _registeredRegions(std::move(other._registeredRegions))
    {
        other._raw = nullptr;
    }

    Domain& Domain::operator=(Domain&& other)
    {
        close();

        _raw = other._raw;
        other._raw = nullptr;

        _fabric = std::move(other._fabric);
        _registeredRegions = std::move(other._registeredRegions);

        return *this;
    }

    ::fid_domain* Domain::raw() noexcept
    {
        return _raw;
    }

    ::fid_domain const* Domain::raw() const noexcept
    {
        return _raw;
    }
}
