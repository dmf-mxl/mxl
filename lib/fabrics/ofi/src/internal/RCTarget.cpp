// SPDX-FileCopyrightText: 2026 Contributors to the Media eXchange Layer project.
//
// SPDX-License-Identifier: Apache-2.0

#include "RCTarget.hpp"
#include <mxl-internal/Logging.hpp>
#include <rdma/fabric.h>
#include "Exception.hpp"
#include "FabricAddress.hpp"
#include "FabricInfo.hpp"
#include "FabricInfoHelpers.hpp"
#include "Format.hpp" // IWYU pragma: keep; Includes template specializations of fmt::formatter for our types
#include "PassiveEndpoint.hpp"
#include "Protocol.hpp"
#include "Provider.hpp"
#include "Region.hpp"
#include "VariantUtils.hpp"

namespace mxl::lib::fabrics::ofi
{

    std::pair<std::unique_ptr<RCTarget>, std::unique_ptr<TargetInfo>> RCTarget::setup(mxlFabricsTargetConfig const& config, FabricInfoView info,
        TargetSetupOptions const& options)
    {
        requireCapability(info, FI_REMOTE_WRITE, "Interface is missing required remote write capability");
        auto provider = providerFromString(info->fabric_attr->prov_name);
        if (!provider)
        {
            throw Exception::invalidArgument("invalid provider: {}", info->fabric_attr->prov_name);
        }

        MXL_INFO("Setting up RC target with source address: {}", FabricAddress::fromSource(info).toString());

        // Open fabric and domain. These represent the context of the local network fabric adapter that will be used
        // to receive data.
        // See fi_domain(3) and fi_fabric(3) for more complete information about these concepts.
        auto fabric = Fabric::open(info);
        auto domain = Domain::open(fabric);

        auto pep = makeListener(fabric);

        auto const mxlRegions = MxlRegions::forWriter(config.writer);
        auto proto = selectIngressProtocol(mxlRegions.dataLayout(), mxlRegions.regions(), mxlRegions.maxSyncBatchSize());
        auto targetInfo = std::make_unique<TargetInfo>(
            pep.id(), pep.localAddress(), *provider, proto->registerMemory(domain), proto->bounceBufferInfo());

        // Helper struct to enable the std::make_unique function to access the private constructor of this class.
        struct MakeUniqueEnabler : RCTarget
        {
            MakeUniqueEnabler(PassiveEndpoint pep, std::unique_ptr<IngressProtocol> proto, std::shared_ptr<Domain> domain, TargetSetupOptions options)
                : RCTarget(std::move(pep), std::move(proto), std::move(domain), options)
            {}
        };

        // Return the constructed RCTarget and associated TargetInfo for remote peers to connect.
        return {std::make_unique<MakeUniqueEnabler>(std::move(pep), std::move(proto), std::move(domain), options), std::move(targetInfo)};
    }

    RCTarget::RCTarget(PassiveEndpoint pep, std::unique_ptr<IngressProtocol> proto, std::shared_ptr<Domain> domain, TargetSetupOptions options)
        : _pep(std::move(pep))
        , _proto(std::move(proto))
        , _domain(std::move(domain))
        , _setupOptions(options)
        , _state(WaitForConnectionRequest{})
    {}

    std::optional<Target::ReadResult> RCTarget::read()
    {
        return readNext<QueueReadMode::NonBlocking>(std::chrono::steady_clock::duration::zero());
    }

    std::optional<Target::ReadResult> RCTarget::readBlocking(std::chrono::steady_clock::duration timeout)
    {
        return readNext<QueueReadMode::Blocking>(timeout);
    }

    std::uint32_t RCTarget::endpointTrafficClass() const noexcept
    {
        // The passive endpoint is opened from the fabric info; accepted endpoints take the class from it too.
        return _domain->fabric()->info()->tx_attr->tclass;
    }

    void RCTarget::shutdown()
    {
        if (auto state = std::get_if<Connected>(&_state); state != nullptr)
        {
            MXL_INFO("Shutting down the connection.");
            state->ep.shutdown();

            auto const deadline = std::chrono::steady_clock::now() + ShutdownTimeout;
            for (;;)
            {
                auto const remaining = deadline - std::chrono::steady_clock::now();
                if (remaining <= std::chrono::steady_clock::duration::zero())
                {
                    MXL_WARN("Did not receive a shutdown event within {} ms.",
                        std::chrono::duration_cast<std::chrono::milliseconds>(ShutdownTimeout).count());
                    break;
                }

                auto const event = state->ep.eventQueue()->readBlocking(remaining);
                if (event && (event->isShutdown() || event->isError()))
                {
                    break;
                }
            }
        }

        _state = Closed{};
    }

    template<QueueReadMode queueReadMode>
    std::optional<Target::ReadResult> RCTarget::readNext(std::chrono::steady_clock::duration timeout)
    {
        auto result = std::optional<Target::ReadResult>{std::nullopt};

        _state = std::visit(
            overloaded{
                [](std::monostate) -> State { throw Exception::invalidState("Target is in an invalid state and can no longer make progress"); },
                [&](WaitForConnectionRequest state) -> State
                {
                    try
                    {
                        auto event = readEventQueue<queueReadMode>(*_pep.eventQueue(), timeout);

                        // Check if the entry is available and is a connection request
                        if (event && event->isConnReq())
                        {
                            auto remoteAddr = FabricAddress::fromDestination(event->connReq().info());
                            MXL_INFO("Accept connection from: {}", remoteAddr.toString());

                            auto cqAttr = CompletionQueue::Attributes::defaults();
                            cqAttr.size = _setupOptions.cqDepth.value_or(CompletionQueue::Attributes::DEFAULT_SIZE);
                            auto cq = CompletionQueue::open(_domain, cqAttr);
                            // A provider may build the connection-request info without our class (verbs does): the accepted
                            // endpoint then gets the target's class on a copy. No copy without a class, or when the info has it (tcp).
                            auto const classedInfo = withTrafficClass(event->connReq().info(), _setupOptions.trafficClass);
                            auto endpoint = Endpoint::create(_domain, _pep.id(), classedInfo ? classedInfo->view() : event->connReq().info());
                            endpoint.bind(cq, FI_RECV);

                            auto eq = EventQueue::open(_domain->fabric(), EventQueue::Attributes::defaults());
                            endpoint.bind(eq);

                            // we are now ready to accept the connection
                            endpoint.accept();
                            MXL_DEBUG("Accepted the connection waiting for connected event notification.");

                            // Return the new state as the variant type
                            return RCTarget::WaitForConnection{std::move(endpoint)};
                        }

                        return state;
                    }
                    catch (FabricException const& ex)
                    {
                        if (ex.isInterrupted())
                        {
                            result = std::make_optional<Target::Interrupted>();
                            return state;
                        }

                        throw;
                    }
                },
                [&](WaitForConnection state) -> State
                {
                    try
                    {
                        auto event = readEventQueue<queueReadMode>(*state.ep.eventQueue(), timeout);

                        if (event && event->isConnected())
                        {
                            MXL_INFO("Received connected event notification, now connected.");

                            // We have a connected event, so we can transition to the connected state
                            auto connected = Connected{.ep = std::move(state.ep)};

                            // The endpoint is now ready, initialize the protocol.
                            _proto->start(connected.ep);

                            return connected;
                        }

                        return WaitForConnection{std::move(state.ep)};
                    }
                    catch (FabricException const& ex)
                    {
                        if (ex.isInterrupted())
                        {
                            result = std::make_optional<Target::Interrupted>();
                            return WaitForConnection{.ep = std::move(state.ep)};
                        }

                        throw;
                    }
                },
                [&](RCTarget::Connected state) -> State
                {
                    try
                    {
                        auto [completion, event] = readEndpointQueues<queueReadMode>(state.ep, timeout);

                        // A completion that was read together with the shutdown event belongs to data that has already arrived.
                        if (completion)
                        {
                            result = _proto->read(state.ep, *completion);
                        }

                        if (event && event.value().isShutdown())
                        {
                            MXL_INFO("Remote endpoint has shutdown the connection.");
                            catchAndLogFabricError([&]() { state.ep.shutdown(); },
                                "Failed to shut down the endpoint after the remote endpoint closed it");
                            return Draining{.ep = std::move(state.ep)};
                        }

                        return Connected{.ep = std::move(state.ep)};
                    }
                    catch (FabricException const& ex)
                    {
                        if (ex.isInterrupted())
                        {
                            result = std::make_optional<Target::Interrupted>();
                            return Connected{.ep = std::move(state.ep)};
                        }

                        throw;
                    }
                },
                [&](RCTarget::Draining state) -> State { return drain(std::move(state), result); },
                [](RCTarget::Closed) -> State { throw Exception::invalidState("Target has been shut down and can no longer be used."); },
            },
            std::move(_state));

        return result;
    }

    RCTarget::State RCTarget::drain(Draining state, std::optional<Target::ReadResult>& result)
    {
        // The connection is closed, so no new completions are expected. Read the queue without blocking until it returns a result or is
        // empty. Completions of receive buffers that were cancelled by the shutdown produce no result.
        while (auto completion = state.ep.completionQueue()->read())
        {
            try
            {
                result = _proto->read(state.ep, *completion);
            }
            catch (FabricException const& ex)
            {
                // The protocol posts a new receive buffer before it decodes the completion. Some providers refuse new receive buffers on a
                // closed connection.
                MXL_WARN("Failed to read a completion after the connection was shut down: {}", ex.what());
            }

            if (result)
            {
                return state;
            }
        }

        MXL_INFO("Transitioning to listening to new connection.");
        rejectPendingConnectionRequests();
        return WaitForConnectionRequest{};
    }

    void RCTarget::rejectPendingConnectionRequests()
    {
        while (auto event = _pep.eventQueue()->read())
        {
            if (event->isConnReq())
            {
                MXL_INFO("Reject connection request from {} that arrived while connected.",
                    FabricAddress::fromDestination(event->connReq().info()).toString());
                _pep.reject(*event);
            }
        }
    }

    PassiveEndpoint RCTarget::makeListener(std::shared_ptr<Fabric> const& fabric)
    {
        // Create a passive endpoint. A passive endpoint can be viewed like a bound TCP socket listening for
        // incoming connections.
        auto pep = PassiveEndpoint::create(fabric);

        // Create an event queue for the passive endpoint. Incoming connections generate an entry in the event queue
        // and be picked up when the Target tries to make progress.
        pep.bind(EventQueue::open(fabric, EventQueue::Attributes::defaults()));

        // Transition the PassiveEndpoint into a listening state. Connections will be accepted from now on.
        pep.listen();

        return pep;
    }
}
