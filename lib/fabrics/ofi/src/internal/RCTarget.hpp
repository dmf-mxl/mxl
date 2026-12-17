// SPDX-FileCopyrightText: 2026 Contributors to the Media eXchange Layer project.
//
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstddef>
#include <memory>
#include <variant>
#include "mxl/fabrics.h"
#include "Endpoint.hpp"
#include "PassiveEndpoint.hpp"
#include "Protocol.hpp"
#include "QueueHelpers.hpp"
#include "Target.hpp"

namespace mxl::lib::fabrics::ofi
{
    /** \brief Reliable Connected (RC) Target implementation.
     *
     * An RC Target uses connection-oriented endpoint type. It listens for incoming connection requests from an Initiator to establish connection.
     * Once connected, it polls its completion queues to see if new data can be consumed. be read from the connected endpoint.
     */
    class RCTarget : public Target
    {
    public:
        /** \brief Set up a fresh RCTarget and its associated TargetInfo based on the given configuration.
         *
         * \param config The configuration to use for setting up the target.
         * \param options Optional tuning parameters (e.g. completion queue depth).
         * \return A pair consisting of the newly setup RCTarget and its associated TargetInfo.
         */
        [[nodiscard]]
        static std::pair<std::unique_ptr<RCTarget>, std::unique_ptr<TargetInfo>> setup(mxlFabricsTargetConfig const& config, FabricInfoView info,
            TargetSetupOptions const& options = {});

        virtual std::optional<Target::ReadResult> read();
        virtual std::optional<Target::ReadResult> readBlocking(std::chrono::steady_clock::duration timeout) final;

        /** \copydoc Target::shutdown()
         *
         * Closes the connection if there is one and waits for the local shutdown event. The target can no longer be used afterwards.
         */
        virtual void shutdown() final;

    private:
        /** \brief The wait for connection request state.
         *
         * The RCTarget is waiting for an incoming connection request on its passive endpoint.
         */
        struct WaitForConnectionRequest
        {};

        /** \brief The wait for connection state.
         *
         * The RCTarget has accepted a connection request, and is waiting for the connected event.
         */
        struct WaitForConnection
        {
            Endpoint ep;
        };

        /** \brief The connected state.
         *
         * The RCTarget is now connected to an Initiator, and can receive data.
         */
        struct Connected
        {
            Endpoint ep;
        };

        /** \brief The draining state.
         *
         * The Initiator has closed the connection. The RCTarget reads the completions that are still in the completion queue, and then
         * listens for a new connection request.
         */
        struct Draining
        {
            Endpoint ep;
        };

        /** \brief The closed state.
         *
         * The target was shut down and can no longer be used.
         */
        struct Closed
        {};

        /** \brief The internal state of the RCTarget.
         */
        using State = std::variant<WaitForConnectionRequest, WaitForConnection, Connected, Draining, Closed>;

        /** \brief Upper bound for waiting on the local shutdown event in shutdown().
         */
        constexpr static auto ShutdownTimeout = std::chrono::seconds(2);

    private:
        /** \brief Construct a new RCTarget associated with the given domain and passive endpoint.
         *
         * \param domain The domain to create the RCTarget on.
         * \param pep The passive endpoint to use for listening for incoming connection requests.
         * \param options The setup options applied when the completion queue is created for the accepted connection.
         */
        RCTarget(PassiveEndpoint pep, std::unique_ptr<IngressProtocol> proto, std::shared_ptr<Domain> domain, TargetSetupOptions options);

        /** \brief Internal method to drive progress based on the current state.
         *
         * \param timeout The maximum duration to block waiting for progress.
         * \return The result of the read operation.
         */
        template<QueueReadMode>
        std::optional<Target::ReadResult> readNext(std::chrono::steady_clock::duration timeout);

        /** \brief Read the completions that are left after the Initiator closed the connection.
         *
         * \param state The draining state.
         * \param result Receives the result of the first completion that produces one.
         * \return The draining state if a result was found, otherwise a new WaitForConnectionRequest state.
         */
        [[nodiscard]]
        State drain(Draining state, std::optional<Target::ReadResult>& result);

        [[nodiscard]]
        static PassiveEndpoint makeListener(std::shared_ptr<Fabric> const& fabric);

        /** \brief Reject all connection requests that are queued on the passive endpoint.
         *
         * The passive endpoint keeps listening while a connection is established. Requests that arrive in that time
         * are rejected when the target goes back to waiting for a connection request.
         */
        void rejectPendingConnectionRequests();

        /** \brief The depth of the completion queue that is created for each accepted connection.
         */
        [[nodiscard]]
        static std::size_t cqDepth(TargetSetupOptions const& options) noexcept;

    private:
        /** The passive endpoint lives as long as the target. Its address and id are published in the TargetInfo, so
         * it is not re-created after a disconnect. A new passive endpoint can bind to a different port.
         */
        PassiveEndpoint _pep;
        std::unique_ptr<IngressProtocol> _proto;
        std::shared_ptr<Domain> _domain;
        TargetSetupOptions _setupOptions; /**< Setup options applied when accepting connections. */
        State _state;                     /**< The current state of the RCTarget. */
    };
}
