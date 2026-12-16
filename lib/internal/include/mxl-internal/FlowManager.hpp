// SPDX-FileCopyrightText: 2025 Contributors to the Media eXchange Layer project.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstddef>
#include <array>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>
#include <uuid.h>
#include <mxl/platform.h>
#include "ContinuousFlowData.hpp"
#include "DiscreteFlowData.hpp"
#include "EventFlowData.hpp"
#include "PayloadBackend.hpp"

namespace mxl::lib
{
    ///
    /// Performs Flow CRUD operations
    ///
    /// CREATE
    /// Creates the flow resources in the base path (the MXL 'domain'). Flow resource contain
    ///  - <mxl_domain>/<flow_id>.mxl-flow               : The toplevel for all files belonging to MXLs representation of a the flow
    ///  - <mxl_domain>/<flow_id>.mxl-flow/flow_def.json : A file containing the flow definition (NMOS Flow resource json)
    ///  - <mxl_domain>/<flow_id>.mxl-flow/access        : A file used for access notifications by consumers of the flow
    ///  - <mxl_domain>/<flow_id>.mxl-flow/data          : The shared memory segment containing the `Flow`
    ///  - <mxl_domain>/<flow_id>.mxl-flow/grains/       : A directory containing the per grain shared memory segments.
    ///
    /// After creation, the FlowData associated with the new flow is stored in an internal cache.
    ///
    /// GET
    /// Return a cached FlowData for a flowId.  The flow must opened first.
    ///
    /// DELETE
    /// Delete a flow by flowId.  If the flow is opened it is first closed than all physical resources (see above) are deleted
    ///
    /// LIST
    /// List all the flows found in the domain.
    ///
    class MXL_EXPORT FlowManager
    {
    public:
        ///
        /// Creates a FlowManager.  Ideally there should only be on instance of the manager per instance of the SDK.
        ///
        /// \in_mxlDomain : The directory where the flows are stored.
        /// \throws std::filesystem::filesystem_error if the directory does not exist or is not accessible.
        ///
        FlowManager(std::filesystem::path const& in_mxlDomain);

        ///
        /// Creates a FlowManager that loads payload backends with a specific loader. Used by tests.
        ///
        /// \param[in] in_mxlDomain The directory where the flows are stored.
        /// \param[in] backendLoader The loader for payload backends. Must outlive the manager.
        /// \throws std::filesystem::filesystem_error if the directory does not exist or is not accessible.
        ///
        FlowManager(std::filesystem::path const& in_mxlDomain, PayloadBackendLoader& backendLoader);

        ///
        /// Create a new discrete flow together with its associated grains and open it in read-write mode.
        ///
        /// \param[in] flowId The id of the flow.
        /// \param[in] flowDef The json definition of the flow (NMOS Resource format). The flow is not parsed or validated. It is written as is.
        /// \param[in] flowFormat The flow data format. Must be one of the discrete formats.
        /// \param[in] grainCount How many individual grains to create.
        /// \param[in] grainRate The grain rate.
        /// \param[in] grainPayloadSize Size of the grain in host memory.  0 if the grain payload lives in device memory.
        /// \param[in] grainNumOfSlices Number of slices per grain.
        /// \param[in] grainSliceLengths Length of each slice in bytes.
        /// \param[in] maxSyncBatchSizeHintOpt Optional max sync batch size hint.
        /// \param[in] maxCommitBatchSizeHintOpt Optional max commit batch size hint
        /// \return (created, flowData) If the flow was created, the first returnd value is true. If the flow was opened instead, false will be
        /// returned. The second returned value is the flow data of the opened or created flow.
        /// \throws UnsupportedFlowError if a flow with this id exists and is not discrete, or openFlow() cannot open it.
        ///
        std::pair<bool, std::unique_ptr<DiscreteFlowData>> createOrOpenDiscreteFlow(uuids::uuid const& flowId, std::string const& flowDef,
            mxlDataFormat flowFormat, std::size_t grainCount, mxlRational const& grainRate, std::size_t grainPayloadSize,
            std::size_t grainNumOfSlices, std::array<std::uint32_t, MXL_MAX_PLANES_PER_GRAIN> grainSliceLengths,
            std::uint32_t maxSyncBatchSizeHintOpt = 1, std::uint32_t maxCommitBatchSizeHintOpt = 1);

        ///
        /// Ask the backend that will hold a flow's payload for the geometry of its grains, for a flow whose media type
        /// libmxl does not define. See describeGrainGeometry() in PayloadBackend.hpp.
        ///
        /// \param[in] backend The name of the backend.
        /// \param[in] flowDef The json definition of the flow.
        /// \param[in] format The flow data format. Must be one of the discrete formats.
        /// \param[in] grainLines For video, the number of lines a grain holds. Zero otherwise.
        /// \return The geometry.
        /// \throws PayloadStorageError with MXL_ERR_UNSUPPORTED_OPERATION if the backend is not available or does not define
        ///     the media type, with MXL_ERR_INTERNAL if its answer is not a valid geometry, or with the backend's status if
        ///     it fails.
        ///
        [[nodiscard]]
        GrainGeometry describeGrainGeometry(std::string const& backend, std::string const& flowDef, mxlDataFormat format, std::size_t grainLines);

        ///
        /// Create a new discrete flow whose payload uses a specific storage, or open the existing flow. Works like
        /// createOrOpenDiscreteFlow(), which uses the built-in host storage.
        ///
        /// With a backend, the flow uses flow data version 2, grain files hold only their header, libmxl writes the payload
        /// descriptor, and the backend prepares its storage in the temporary directory before the flow is published.
        ///
        /// \param[in] flowId The id of the flow.
        /// \param[in] flowDef The json definition of the flow (NMOS Resource format). Written as is.
        /// \param[in] flowFormat The flow data format. Must be one of the discrete formats.
        /// \param[in] grainCount How many individual grains to create.
        /// \param[in] grainRate The grain rate.
        /// \param[in] grainPayloadSize Size of the payload of one grain in bytes.
        /// \param[in] grainNumOfSlices Number of slices per grain.
        /// \param[in] grainSliceLengths Length of each slice in bytes.
        /// \param[in] maxSyncBatchSizeHintOpt Max sync batch size hint.
        /// \param[in] maxCommitBatchSizeHintOpt Max commit batch size hint.
        /// \param[in] storageSpec Where the payload lives, which backend holds it, and the options for that backend.
        /// \return (created, flowData) as for createOrOpenDiscreteFlow().
        /// \throws PayloadStorageError with MXL_ERR_UNSUPPORTED_OPERATION if the storage is not possible for this flow or the backend
        ///     is not available, with MXL_ERR_CONFLICT if the flow exists and either flow uses a backend, and with the backend's status
        ///     if the backend fails, for example MXL_ERR_INVALID_ARG for invalid backend options.
        ///
        std::pair<bool, std::unique_ptr<DiscreteFlowData>> createOrOpenDiscreteFlowWithStorage(uuids::uuid const& flowId, std::string const& flowDef,
            mxlDataFormat flowFormat, std::size_t grainCount, mxlRational const& grainRate, std::size_t grainPayloadSize,
            std::size_t grainNumOfSlices, std::array<std::uint32_t, MXL_MAX_PLANES_PER_GRAIN> grainSliceLengths,
            std::uint32_t maxSyncBatchSizeHintOpt, std::uint32_t maxCommitBatchSizeHintOpt, PayloadStorageSpec const& storageSpec);

        ///
        /// Create a new continuous flow together with its associated channel store and open it in read-write mode.
        ///
        /// \param[in] flowId The id of the flow.
        /// \param[in] flowDef The json definition of the flow (NMOS Resource format). The flow is not parsed or validated. It is written as is.
        /// \param[in] flowFormat The flow data format. Must be one of the continuous formats.
        /// \param[in] sampleRate The sample rate.
        /// \param[in] channelCount The number of channels in the flow.
        /// \param[in] sampleWordSize The size of one sample in bytes.
        /// \param[in] bufferLength The length of each channel buffer in samples.
        /// \param[in] maxSyncBatchSizeHintOpt Optional max sync batch size hint.
        /// \param[in] maxCommitBatchSizeHintOpt Optional max commit batch size hint

        /// \return (created, flowData) If the flow was created, the first returnd value is true. If the flow was opened instead, false will be
        /// returned. The second returned value is the flow data of the opened or created flow.
        /// \throws UnsupportedFlowError if a flow with this id exists and is not continuous, or openFlow() cannot open it.
        ///
        std::pair<bool, std::unique_ptr<ContinuousFlowData>> createOrOpenContinuousFlow(uuids::uuid const& flowId, std::string const& flowDef,
            mxlDataFormat flowFormat, mxlRational const& sampleRate, std::size_t channelCount, std::size_t sampleWordSize, std::size_t bufferLength,
            std::uint32_t maxSyncBatchSizeHintOpt = 1, std::uint32_t maxCommitBatchSizeHintOpt = 1);

        /**
         * @brief Create an event flow atomically, or open the existing flow with the same ID.
         * @param flowId Identifier of the flow to create or open.
         * @param flowDef Flow descriptor JSON to store when creating the flow.
         * @param eventCount Number of slots to create, in the range 2 through 65536.
         * @param grainRate Rate recorded in the common configuration.
         * @param eventPayloadSize Per-entry payload capacity, in the range 1 through 1048576 bytes.
         * @return Creation flag and owned read/write mappings. Existing flows retain their geometry.
         * @throws std::invalid_argument The requested geometry is invalid.
         * @throws std::filesystem::filesystem_error Flow files cannot be created or opened.
         * @throws UnsupportedFlowError A flow with this ID exists and is not an event flow, or openFlow() cannot open it.
         * @throws std::runtime_error The stored headers of the existing flow are incompatible.
         * @note This creates mappings; the caller must guarantee one event writer per flow.
         */
        std::pair<bool, std::unique_ptr<EventFlowData>> createOrOpenEventFlow(uuids::uuid const& flowId, std::string const& flowDef,
            std::size_t eventCount, mxlRational const& grainRate, std::size_t eventPayloadSize);

        /// Open an existing flow by id.
        ///
        /// \param[in] flowId The flow to open
        /// \param[in] mode The flow access mode
        /// \throws UnsupportedFlowError if the flow data, or the header of one of its grains, has another version, or the flow has
        ///     a payload location other than 0, or a data format this library does not know.
        ///
        std::unique_ptr<FlowData> openFlow(uuids::uuid const& flowId, AccessMode mode);

        /// Open an existing flow by id, and pass options to the backend that holds its payload. Works like openFlow().
        ///
        /// \param[in] flowId The flow to open.
        /// \param[in] mode The flow access mode.
        /// \param[in] payloadOptions Options for the backend, as JSON object text, or empty. Ignored for the built-in host storage.
        /// \throws PayloadStorageError with the backend's status if the backend rejects the options.
        ///
        std::unique_ptr<FlowData> openFlowWithPayloadOptions(uuids::uuid const& flowId, AccessMode mode, std::string const& payloadOptions);

        ///
        /// Delete all resources associated to a flow
        /// \param flowData The flowdata resource if the flow was previously opened or created
        /// \return success or failure.
        ///
        bool deleteFlow(std::unique_ptr<FlowData>&& flowData);

        ///
        /// Delete all resources associated to a flow
        /// \param flowId The ID of the flow to delete.
        /// \return success or failure.
        ///
        bool deleteFlow(uuids::uuid const& flowId);

        ///
        /// \return List all flows on disk.
        ///
        std::vector<uuids::uuid> listFlows() const;

        ///
        /// \param flowId The ID of the flow to get the information about.
        /// \return The requested json flow definition.
        /// \throws std::filesystem::filesystem_error on flow not found
        /// \throws std::runtime_error on any other error
        ///
        std::string getFlowDef(uuids::uuid const& flowId) const;

        ///
        /// Accessor for the mxl domain (base path where shared memory will be stored)
        /// \return The base path
        std::filesystem::path const& getDomain() const;

    private:
        std::unique_ptr<DiscreteFlowData> openDiscreteFlow(std::filesystem::path const& flowDir, SharedMemoryInstance<Flow>&& sharedFlowInstance,
            std::string const& payloadOptions);
        std::unique_ptr<ContinuousFlowData> openContinuousFlow(std::filesystem::path const& flowDir, SharedMemoryInstance<Flow>&& sharedFlowInstance);

    private:
        std::filesystem::path _mxlDomain;
        /// Loads the payload backends named by flows. Not owned.
        PayloadBackendLoader* _backendLoader;
    };
} // namespace mxl::lib
