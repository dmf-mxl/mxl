// SPDX-FileCopyrightText: 2026 Contributors to the Media eXchange Layer project.
//
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "AudioBounceBuffer.hpp"
#include "DataLayout.hpp"
#include "Protocol.hpp"

namespace mxl::lib::fabrics::ofi
{
    /** \brief Ingress protocol for RMA writer endpoint.
     *
     * Handles processing of completions when paired with an endpoint that does remote write to our buffers without bounce buffering.
     */
    class RMAGrainIngressProtocol final : public IngressProtocol
    {
    public:
        /** \param maxRecvCount See selectIngressProtocol().
         */
        RMAGrainIngressProtocol(std::vector<Region> regions, std::size_t maxRecvCount);

        /** \copydoc IngressProtocol::registerMemory()
         */
        [[nodiscard]]
        virtual std::vector<RemoteRegion> registerMemory(std::shared_ptr<Domain> domain) override;

        /** \copydoc IngressProtocol::bounceBufferInfo()
         *\note This protocol does not use a bounce buffer, so this function returns an empty optional.
         */
        [[nodiscard]]
        virtual std::optional<TargetInfoBounceBufferInfo> bounceBufferInfo() const override;

        /** \copydoc IngressProtocol::start()
         */
        virtual void start(Endpoint const& endpoint) override;

        /** \copydoc IngressProtocol::processCompletion()
         */
        [[nodiscard]]
        virtual std::optional<Target::ReadResult> read(Endpoint const& endpoint, Completion const& completion) override;

        /**\brief This protocol can read grains, but not samples, since it is designed for remote writes of grain buffers.
         */
        [[nodiscard]]
        virtual bool canReadGrains() const noexcept override;

        /** \brief This protocol cannot read samples, since it is designed for remote writes of grain buffers.
         */
        [[nodiscard]]
        virtual bool canReadSamples() const noexcept override;

        /** \copydoc IngressProtocol::destroy()
         */
        virtual void reset() override;

    private:
        LocalRegion immDataRegion();

    private:
        std::vector<Region> _regions;
        std::size_t _recvCount;
        bool _isMemoryRegistered{false};
        std::optional<Target::ImmediateDataLocation> _immDataBuffer{};
    };

    /** \brief Ingress protocol for RMA writer endpoint for audio samples.
     */
    class RMASampleIngressProtocol final : public IngressProtocol
    {
    public:
        /** Construct an RMASampleIngressProtocol with the given region and data layout.
         * \param region The memory region containing audio. The audio samples will be first received in one of the bounce buffer entry and will then
         * be copied to this region.
         * \param maxRecvCount See selectIngressProtocol().
         */
        RMASampleIngressProtocol(Region region, DataLayout::Continuous const& dataLayout, std::uint32_t maxSyncBatchSize, std::size_t maxRecvCount);

        /** \copydoc IngressProtocol::registerMemory()
         * \note This actually registers the memory of the internal bounce buffer, not the region passed in the constructor.
         */
        [[nodiscard]]
        virtual std::vector<RemoteRegion> registerMemory(std::shared_ptr<Domain> domain) override;

        /** \copydoc IngressProtocol::bounceBufferInfo()
         */
        [[nodiscard]]
        virtual std::optional<TargetInfoBounceBufferInfo> bounceBufferInfo() const override;

        virtual void start(Endpoint const& endpoint) override;

        /** \copydoc IngressProtocol::processCompletion()
         */
        [[nodiscard]]
        virtual std::optional<Target::ReadResult> read(Endpoint const& endpoint, Completion const& completion) override;

        /** \brief This protocol cannot read grains, since it is designed for remote writes of audio samples.
         */
        [[nodiscard]]
        virtual bool canReadGrains() const noexcept override;

        /** \brief This protocol can read samples, since it is designed for remote writes of audio samples.
         */
        [[nodiscard]]
        virtual bool canReadSamples() const noexcept override;

        /** \copydoc IngressProtocol::destroy()
         */
        virtual void reset() override;

    private:
        LocalRegion immDataRegion();

        /** \brief Helper function to create an AudioBounceBuffer based on the given audio data layout and maximum synchronous batch size.
         * Entries are as big as the maximum number of samples that can be transferred in a single batch, which is determined by maxSyncBatchSize.
         * The number of entries is determined by how many batches are needed to cover the entire history buffer.
         */
        AudioBounceBuffer makeAudioBounceBuffer(DataLayout::Continuous const& layout, std::uint32_t maxSyncBatchSize);

    private:
        AudioBounceBuffer _bounceBuffer;
        Region _region;
        std::size_t _recvCount;
        bool _isMemoryRegistered = false;
        std::optional<Target::ImmediateDataLocation> _immDataBuffer{};
    };
}
