// SPDX-FileCopyrightText: 2026 Contributors to the Media eXchange Layer project.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include "Endpoint.hpp"
#include "TargetInfo.hpp"

namespace mxl::lib::fabrics::ofi
{

    /** \brief Provider-independent tuning options for initiator setup.
     */
    struct InitiatorSetupOptions
    {
        /** \brief Desired completion-queue depth.
         *
         * When left empty the implementation default
         * (CompletionQueue::Attributes::DEFAULT_SIZE) is used.
         */
        std::optional<std::size_t> cqDepth;

        /** \brief libfabric tclass of the initiator's endpoints (fi_tx_attr::tclass), from mxlFabricsInitiatorConfig::trafficClass.
         * Empty keeps the provider default.
         */
        std::optional<std::uint32_t> trafficClass;
    };

    /** \brief Abstract base class for Initiator implementations.
     */
    class Initiator
    {
    public:
        struct Ready
        {};

        struct NotReady
        {};

        struct Interrupted
        {};

        using MakeProgressResult = std::variant<Ready, NotReady, Interrupted>;

    public:
        virtual ~Initiator() = default;

        /** \brief Add a target to the initiator.
         *
         * The is a non-blocking operation. The local endpoint for this target will only actively start connecting to its remote counterpart when
         * control is passed to makeProgress() or makeProgressBlocking(). The local endpoint for this target will only accept write requests after the
         * progress functions return false.
         */
        virtual void addTarget(TargetInfo const& targetInfo) = 0;

        /** \brief Remove a target from the initiator.
         *
         * This is a non-blocking operation. The target is only removed after makeProgress() or makeProgressBlocking() returns false.
         */
        virtual void removeTarget(TargetInfo const& targetInfo) = 0;

        /** \brief Transfer a grain to all targets.
         *
         * This is a non-blocking operation. The transfer is complete only after makeProgress() or makeProgressBlocking() returns false.
         *
         * \param grainIndex The index of the grain to transfer.
         * \param startSlice The start slice in the slice range to transfer. This is inclusive.
         * \param endSlice The end slice in the slice range to transfer. This is exclusive.
         */
        virtual void transferGrain(std::uint64_t grainIndex, std::uint16_t startSlice, std::uint16_t endSlice) = 0;

        /** \brief Transfer samples to all targets.
         *
         * This is a non-blocking operation. The transfer is complete only after makeProgress() or makeProgressBlocking() returns false.
         *
         * \param headIndex The head index to transfer.
         * \param count The number of samples per channel to transfer.
         */
        virtual void transferSamples(std::uint64_t headIndex, std::size_t count) = 0;

        /** \brief Transfer a grain to a specific target.
         *
         * This is a non-blocking operation. The transfer is complete only after makeProgress() or makeProgressBlocking() returns false.
         *
         * \param targetId The ID of the target to transfer the grain to.
         * \param localIndex The index of the local grain to transfer from.
         * \param remoteIndex The index of the remote grain to transfer to.
         * \param payloadOffset The payload offset within the grain.
         * \param startSlice The start slice in the slice range to transfer. This is inclusive.
         * \param endSlice The end slice in the slice range to transfer. This is exclusive.
         */
        virtual void transferGrainToTarget(Endpoint::Id targetId, std::uint64_t localIndex, std::uint64_t remoteIndex, std::uint64_t payloadOffset,
            std::uint16_t startSlice, std::uint16_t endSlice) = 0;

        /** \brief Attempts to progress execution, including connection management and data operations.
         *
         * This is the non-blocking version of the progress function.
         */
        virtual MakeProgressResult makeProgress() = 0;

        /** \brief Attempts to progress execution, including connection management and data operations.
         *
         * This is the blocking version of the progress function.
         */
        virtual MakeProgressResult makeProgressBlocking(std::chrono::steady_clock::duration) = 0;

        /** \brief Shut down the initiator gracefully.
         *
         * Initiates a graceful shutdown of the initiator and blocks until the shutdown is complete.
         * Can throw an exception if the shutdown is not successful. If this function throws the
         * initiator can no longer be used.
         */
        virtual void shutdown() = 0;

        /** \brief The traffic class (fi_tx_attr::tclass) of the info this initiator's endpoints are opened from, FI_TC_UNSPEC without one.
         * Lets tests check that a configured class reaches the endpoints.
         */
        [[nodiscard]]
        virtual std::uint32_t endpointTrafficClass() const noexcept = 0;
    };

    /** \brief A wrapper around Initiator implementations.
     *
     * This wrapper creates an unspecified initiator that can be configured for
     * a specific type by calling the setup() method.
     */
    class InitiatorWrapper
    {
    public:
        /** \brief Shut down the underlying initiator before it is destroyed.
         */
        ~InitiatorWrapper();

        /** \brief Convert an mxlFabricsInitiator API object to its underlying InitiatorWrapper.
         *
         * \param api The mxlFabricsInitiator to convert.
         * \return The InitiatorWrapper underlying the given mxlFabricsInitiator.
         */
        [[nodiscard]]
        static InitiatorWrapper* fromAPI(mxlFabricsInitiator api) noexcept;

        /** \brief Convert this InitiatorWrapper to its API representation.
         *
         * \return The mxlFabricsInitiator representing this InitiatorWrapper.
         */
        [[nodiscard]]
        mxlFabricsInitiator toAPI() noexcept;

        /** \brief Set up the initiator with the specified configuration.
         *
         * This method initializes the underlying initiator implementation
         * based on the provided configuration.
         *
         * \param config The configuration to use for setting up the initiator.
         * \param options Optional tuning parameters (e.g. completion queue depth).
         */
        void setup(mxlFabricsInitiatorConfig const& config, InitiatorSetupOptions const& options = {});

        /** \copydoc Initiator::addTarget()
         */
        void addTarget(TargetInfo const& targetInfo);

        /** \copydoc Initiator::removeTarget()
         */
        void removeTarget(TargetInfo const& targetInfo);

        /** \copydoc Initiator::transferGrain()
         */
        void transferGrain(std::uint64_t grainIndex, std::uint16_t startSlice, std::uint16_t endSlice);

        /** \copydoc Initiator::transferGrainToTarget()
         */
        void transferGrainToTarget(Endpoint::Id targetId, std::uint64_t localIndex, std::uint64_t remoteIndex, std::uint64_t payloadOffset,
            std::uint16_t startSlice, std::uint16_t endSlice);

        /** \copydoc Initiator::transferSamples()
         */
        void transferSamples(std::uint64_t headIndex, std::size_t count);

        /** \copydoc Initiator::makeProgress()
         */
        Initiator::MakeProgressResult makeProgress();

        /** \copydoc Initiator::makeProgressBlocking()
         */
        Initiator::MakeProgressResult makeProgressBlocking(std::chrono::steady_clock::duration);

        /** \copydoc Initiator::endpointTrafficClass()
         * Throws an invalid-state exception before setup.
         */
        [[nodiscard]]
        std::uint32_t endpointTrafficClass() const;

    private:
        /** \brief Shut down and destroy the underlying initiator. Errors are logged, because this runs in the destructor.
         */
        void destroyInner() noexcept;

        std::unique_ptr<Initiator> _inner; /**< The underlying initiator implementation. */
    };
}
