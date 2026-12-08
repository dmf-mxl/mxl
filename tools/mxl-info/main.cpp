// SPDX-FileCopyrightText: 2025 Contributors to the Media eXchange Layer project.
// SPDX-License-Identifier: Apache-2.0

#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>
#include <ada.h>
#include <unistd.h>
#include <uuid.h>
#include <sys/file.h>
#include <CLI/CLI.hpp>
#include <fmt/color.h>
#include <fmt/format.h>
#include <gsl/span>
#include <mxl-tools/Status.hpp>
#include <picojson/wrapper.h>
#include <mxl/dataformat.h>
#include <mxl/flow.h>
#include <mxl/flowinfo.h>
#include <mxl/mxl.h>
#include <mxl/rational.h>
#include <mxl/time.h>
#include "Latency.hpp"

namespace
{
    namespace detail
    {
        /// Helper class to parse the domain definition JSON file and extract relevant information for display.
        class DomainDefParser
        {
        public:
            /// Construct the parser and parse the domain definition JSON file at the given path.
            /// \param domainDefPath The path to the domain definition JSON file.
            /// \throws std::runtime_error if the file cannot be read or parsed.
            explicit DomainDefParser(std::filesystem::path const& domainDefPath)
            {
                // Read the whole file into a string
                auto file = std::ifstream{domainDefPath};
                if (!file)
                {
                    throw std::runtime_error{"Failed to open domain definition file: " + domainDefPath.string()};
                }

                // Read the whole file
                auto buffer = std::stringstream{};
                buffer << file.rdbuf();

                // Parse JSON
                auto jsonText = buffer.str();
                auto const err = picojson::parse(_doc, jsonText);
                if (!err.empty())
                {
                    throw std::runtime_error{"JSON parse error: " + err};
                }

                if (!_doc.is<picojson::object>())
                {
                    throw std::runtime_error{"Root is not an object"};
                }
            }

            std::ostream& print(std::ostream& os) const
            {
                os << "Domain Definition:" << std::endl;
                os << "\tid: " << getStringField("id") << std::endl;
                os << "\tlabel: " << getStringField("label") << std::endl;
                os << "\tdescription: " << getStringField("description") << std::endl;
                return os;
            }

        private:
            std::string getStringField(std::string const& fieldName) const
            {
                auto const& obj = _doc.get<picojson::object>();
                auto const it = obj.find(fieldName);

                if (it == obj.end())
                {
                    return "-- Required field missing --";
                }
                else if (!it->second.is<std::string>())
                {
                    return "-- Invalid type --";
                }
                else
                {
                    return it->second.get<std::string>();
                }
            }

            picojson::value _doc;
        };

        /// Holds a flow's info, its open reader and the reader's instance so that operator<< can print the info and
        /// measure latency.
        struct LatencyPrinter
        {
            /**
             * @param[in] instance Instance that created @p reader. It must outlive the printer.
             * @param[in] reader Reader open on the flow. It must stay open while the printer is used.
             * @param[in] info Flow info to print. It must outlive the printer.
             */
            constexpr LatencyPrinter(::mxlInstance instance, ::mxlFlowReader reader, ::mxlFlowInfo const& info) noexcept
                : instance{instance}
                , flowReader{reader}
                , flowInfo{&info}
            {}

            ::mxlInstance instance;        ///< Instance used to create the synchronization group.
            ::mxlFlowReader flowReader;    ///< Reader used to wait for the next commit.
            ::mxlFlowInfo const* flowInfo; ///< Flow info to print. Not owned.
        };

        bool isTerminal(std::ostream& os) noexcept
        {
            if (&os == &std::cout)
            {
                return ::isatty(::fileno(stdout)) != 0;
            }
            if ((&os == &std::cerr) || (&os == &std::clog))
            {
                return ::isatty(::fileno(stderr)) != 0;
            }
            return false; // treat all other ostreams as non-terminal
        }

        /**
         * @brief Print the latency line of a flow.
         * @param[in,out] os Stream to print to. The line is colored when the stream is a terminal.
         * @param[in] headIndex Head index to measure from.
         * @param[in] nowNs TAI time in ns at which to measure.
         * @param[in] grainRate Grain or sample rate of the flow.
         * @param[in] limit Number of indices a reader can reach behind the head. A latency above it is red, and a
         *            latency above half of it is yellow.
         * @param[in] atCommit True when @p nowNs is the time the reader saw the commit of @p headIndex. The line then
         *            has one ms value. False for a snapshot, where the line has a ms range.
         */
        void outputLatency(std::ostream& os, std::uint64_t headIndex, std::uint64_t nowNs, ::mxlRational const& grainRate, std::uint64_t limit,
            bool atCommit)
        {
            auto const currentIndex = ::mxlTimestampToIndex(&grainRate, nowNs);

            // Grain headIndex spans [timestamp(headIndex), timestamp(headIndex + 1)).
            // A snapshot is taken at any point in that interval, so its latency is a range. At a commit, the latency
            // is the time from the head grain's timestamp, which is its start, to when the reader saw the commit.
            auto const grainStartNs = mxlIndexToTimestamp(&grainRate, headIndex);
            auto const grainEndNs = mxlIndexToTimestamp(&grainRate, headIndex + 1);

            bool inTheFuture;
            std::uint64_t latencyGrains;
            if (currentIndex >= headIndex)
            {
                inTheFuture = false;
                latencyGrains = currentIndex - headIndex;
            }
            else
            {
                inTheFuture = true;
                latencyGrains = headIndex - currentIndex;
            }

            auto const signedDiffMs = [](std::uint64_t a, std::uint64_t b) -> double
            {
                return (a >= b) ? static_cast<double>(a - b) / 1'000'000.0 : -static_cast<double>(b - a) / 1'000'000.0;
            };

            auto const latencyMinMs = signedDiffMs(nowNs, grainEndNs);
            auto const latencyMaxMs = signedDiffMs(nowNs, grainStartNs);
            auto const latencyText = atCommit ? fmt::format("{:.2f}", latencyMaxMs) : fmt::format("[{:.2f} .. {:.2f}]", latencyMinMs, latencyMaxMs);

            char const* sign = (inTheFuture ? "-" : "");

            if (isTerminal(os))
            {
                auto color = fmt::color::green;
                switch (mxl::info::latencyLevel(latencyGrains, limit, inTheFuture))
                {
                    case mxl::info::LatencyLevel::Error:   color = fmt::color::red; break;
                    case mxl::info::LatencyLevel::Warning: color = fmt::color::yellow; break;
                    case mxl::info::LatencyLevel::Normal:  break;
                }

                os << '\t' << fmt::format(fmt::fg(color), "{: >20}: {}{}, {}", "Latency (grains, ms)", sign, latencyGrains, latencyText) << std::endl;
            }
            else
            {
                os << '\t' << fmt::format("{: >20}: {}{}, {}", "Latency (grains, ms)", sign, latencyGrains, latencyText) << std::endl;
            }
        }

        /**
         * @brief Describe a stored flow format without narrowing its numeric representation.
         * @param format Unsigned format value from the common flow configuration.
         * @return Format name, or UNKNOWN for an unrecognized value.
         */
        constexpr char const* getFormatString(std::uint32_t format) noexcept
        {
            switch (format)
            {
                case MXL_DATA_FORMAT_UNSPECIFIED: return "UNSPECIFIED";
                case MXL_DATA_FORMAT_VIDEO:       return "Video";
                case MXL_DATA_FORMAT_AUDIO:       return "Audio";
                case MXL_DATA_FORMAT_DATA:        return "Data";
                case MXL_DATA_FORMAT_EVENT:       return "Event";
                default:                          return "UNKNOWN";
            }
        }

        constexpr char const* getPayloadLocationString(std::uint32_t payloadLocation) noexcept
        {
            switch (payloadLocation)
            {
                case MXL_PAYLOAD_LOCATION_HOST_MEMORY:   return "Host";
                case MXL_PAYLOAD_LOCATION_DEVICE_MEMORY: return "Device";
                default:                                 return "UNKNOWN";
            }
        }

        std::ostream& operator<<(std::ostream& os, mxlFlowInfo const& info)
        {
            auto const span = uuids::span<std::uint8_t, sizeof info.config.common.id>{
                const_cast<std::uint8_t*>(info.config.common.id), sizeof info.config.common.id};
            auto const id = uuids::uuid(span);
            os << "- Flow [" << uuids::to_string(id) << ']' << '\n'
               << '\t' << fmt::format("{: >20}: {}", "Version", info.version) << '\n'
               << '\t' << fmt::format("{: >20}: {}", "Struct size", info.size) << '\n'
               << '\t' << fmt::format("{: >20}: {}", "Format", getFormatString(info.config.common.format)) << '\n'
               << '\t'
               << fmt::format("{: >20}: {}/{}", "Grain/sample rate", info.config.common.grainRate.numerator, info.config.common.grainRate.denominator)
               << '\n'
               << '\t' << fmt::format("{: >20}: {}", "Commit batch size", info.config.common.maxCommitBatchSizeHint) << '\n'
               << '\t' << fmt::format("{: >20}: {}", "Sync batch size", info.config.common.maxSyncBatchSizeHint) << '\n'
               << '\t' << fmt::format("{: >20}: {}", "Payload Location", getPayloadLocationString(info.config.common.payloadLocation)) << '\n'
               << '\t' << fmt::format("{: >20}: {}", "Device Index", info.config.common.deviceIndex) << '\n'
               << '\t' << fmt::format("{: >20}: {:0>8x}", "Flags", info.config.common.flags) << '\n';

            if (mxlIsDiscreteDataFormat(info.config.common.format))
            {
                os << '\t' << fmt::format("{: >20}: {}", "Grain count", info.config.discrete.grainCount) << '\n';
            }
            else if (mxlIsEventDataFormat(info.config.common.format))
            {
                os << '\t' << fmt::format("{: >20}: {}", "Event count", info.config.event.eventCount) << '\n'
                   << '\t' << fmt::format("{: >20}: {}", "Event capacity", info.config.event.eventPayloadSize) << '\n';
            }
            else if (mxlIsContinuousDataFormat(info.config.common.format))
            {
                os << '\t' << fmt::format("{: >20}: {}", "Channel count", info.config.continuous.channelCount) << '\n'
                   << '\t' << fmt::format("{: >20}: {}", "Buffer length", info.config.continuous.bufferLength) << '\n';
            }

            os << '\n' << '\t' << fmt::format("{: >20}: {}", "Head index", info.runtime.headIndex) << '\n';

            if (mxlIsDiscreteDataFormat(info.config.common.format))
            {
                os << '\t' << fmt::format("{: >20}: {}", "Last write time", info.runtime.lastWriteTime) << '\n'
                   << '\t' << fmt::format("{: >20}: {}", "Last read time", info.runtime.lastReadTime) << '\n';
            }

            return os;
        }

        std::ostream& operator<<(std::ostream& os, LatencyPrinter const& lp)
        {
            // Wait before printing, so the head index and write time printed above the latency line are the ones
            // the latency is measured from.
            auto info = *lp.flowInfo;
            auto const sample = mxl::info::waitForNextCommit(lp.instance, lp.flowReader, info);
            if (sample)
            {
                info.runtime = sample->runtime;
            }
            os << info;

            // Event flows have no rings of grains or samples, so they have no latency line.
            if (mxl::info::ringLength(info) == 0)
            {
                return os;
            }

            auto const limit = mxl::info::historyLength(info);
            auto const nowNs = sample ? sample->nowNs : ::mxlGetTime();
            outputLatency(os, info.runtime.headIndex, nowNs, info.config.common.grainRate, limit, sample.has_value());
            if (!sample)
            {
                os << '\t' << fmt::format("{: >20}: {}", "Next commit", "not seen, latency is a snapshot") << std::endl;
            }
            return os;
        }
    }

    /**
     * @brief Wrap a flow for printing with its latency line.
     * @param[in] instance Instance that created @p reader. It must outlive the result.
     * @param[in] reader Reader open on the flow. It must stay open until the result is printed.
     * @param[in] info Flow info to print. It must outlive the result.
     * @return Printer object for operator<<.
     */
    detail::LatencyPrinter formatWithLatency(::mxlInstance instance, ::mxlFlowReader reader, ::mxlFlowInfo const& info)
    {
        return detail::LatencyPrinter{instance, reader, info};
    }

    class ScopedMxlInstance
    {
    public:
        explicit ScopedMxlInstance(std::string const& domain)
            : _instance{::mxlCreateInstance(domain.c_str(), "")}
        {
            if (_instance == nullptr)
            {
                throw std::runtime_error{"Failed to create MXL instance."};
            }
        }

        ScopedMxlInstance(ScopedMxlInstance&&) = delete;
        ScopedMxlInstance(ScopedMxlInstance const&) = delete;

        ScopedMxlInstance& operator=(ScopedMxlInstance&&) = delete;
        ScopedMxlInstance& operator=(ScopedMxlInstance const&) = delete;

        ~ScopedMxlInstance()
        {
            // Guarateed to be non-null if the destructor runs
            ::mxlDestroyInstance(_instance);
        }

        constexpr ::mxlInstance get() const noexcept
        {
            return _instance;
        }

        constexpr operator ::mxlInstance() const noexcept
        {
            return _instance;
        }

    private:
        ::mxlInstance _instance;
    };

    /// Release a flow reader when it goes out of scope.
    /// The reader must already be created. Creation stays with the caller so it can report its own error.
    class ScopedFlowReader
    {
    public:
        /**
         * @brief Take over the release of a reader that is already created.
         * @param[in] instance Instance that created the reader. It must outlive this object.
         * @param[in] reader Reader to release when this object is destroyed.
         */
        ScopedFlowReader(::mxlInstance instance, ::mxlFlowReader reader) noexcept
            : _instance{instance}
            , _reader{reader}
        {}

        ScopedFlowReader(ScopedFlowReader&&) = delete;
        ScopedFlowReader(ScopedFlowReader const&) = delete;

        ScopedFlowReader& operator=(ScopedFlowReader&&) = delete;
        ScopedFlowReader& operator=(ScopedFlowReader const&) = delete;

        /// Release the reader.
        ~ScopedFlowReader()
        {
            ::mxlReleaseFlowReader(_instance, _reader);
        }

        /// @return The reader handle. It is valid while this object exists.
        constexpr operator ::mxlFlowReader() const noexcept
        {
            return _reader;
        }

    private:
        ::mxlInstance _instance; ///< Instance that created the reader.
        ::mxlFlowReader _reader; ///< Reader released by the destructor.
    };

    /// Generate an MXL URI for a given domain and list of flow ids.  This is useful for users to copy and paste into the command line to quickly
    /// access specific flows.
    /// \param domain The MXL domain
    /// \param flowIds The list of flow ids to include in the URI query parameters.
    /// \return An MXL URI string that can be used to access the specified flows in the specified domain.
    std::string generateMxlAddress(std::string const& domain, std::vector<uuids::uuid> const& flowIds)
    {
        auto oss = std::ostringstream{};
        oss << "mxl://" << domain << "?";

        for (std::size_t i = 0; i < flowIds.size(); ++i)
        {
            oss << "id=" << uuids::to_string(flowIds[i]);
            if (i < (flowIds.size() - 1))
            {
                oss << "&";
            }
        }
        return oss.str();
    }

    /// Parse the flow definition JSON to extract detailed information.
    /// \param flowDef The flow definition JSON string.
    /// \return A tuple containing the flow label, group name, and role in group.
    /// \throws std::bad_alloc Allocating the returned strings fails.
    std::tuple<std::string, std::string, std::string> getFlowDetails(std::string const& flowDef)
    {
        auto label = std::string{"n/a"};
        auto groupName = std::string{};
        auto roleInGroup = std::string{};

        try
        {
            auto v = picojson::value{};
            if (auto const errorString = picojson::parse(v, flowDef); errorString.empty())
            {
                auto const& obj = v.get<picojson::object>();

                if (auto const labelIt = obj.find("label"); (labelIt != obj.end()) && labelIt->second.is<std::string>())
                {
                    label = labelIt->second.get<std::string>();
                }

                // try to get the group hint tag
                if (auto const tagsIt = obj.find("tags"); (tagsIt != obj.end()) && tagsIt->second.is<picojson::object>())
                {
                    auto const& tagsObj = tagsIt->second.get<picojson::object>();

                    if (auto const groupHintIt = tagsObj.find("urn:x-nmos:tag:grouphint/v1.0");
                        (groupHintIt != tagsObj.end()) && groupHintIt->second.is<picojson::array>())
                    {
                        auto const& groupHintArray = groupHintIt->second.get<picojson::array>();
                        if (!groupHintArray.empty() && groupHintArray[0].is<std::string>())
                        {
                            // split the string on the first colon to separate group name and role
                            auto const groupHintStr = groupHintArray[0].get<std::string>();
                            auto const colonPos = groupHintStr.find(':');
                            if (colonPos != std::string::npos)
                            {
                                groupName = groupHintStr.substr(0, colonPos);
                                roleInGroup = groupHintStr.substr(colonPos + 1);
                            }
                            else
                            {
                                groupName = groupHintStr;
                            }
                        }
                    }
                }
            }
        }
        catch (...)
        {
            std::cerr << "WARNING: Failed to parse flow details; displaying available fields.\n";
        }

        return {label, groupName, roleInGroup};
    }

    /// Print a list of all flows in the specified MXL domain, grouped by their group name (if specified in the flow definition tags).
    // For each flow, also print the flow label and role in group (if specified).
    // If there are multiple flows with the same role in group within a group, flag this as a conflict in the output.
    // \param in_domain The MXL domain to list flows from.
    // \return EXIT_SUCCESS if the operation was successful, EXIT_FAILURE otherwise.
    int listAllFlows(std::string const& in_domain)
    {
        auto const opts = "{}";
        auto instance = mxlCreateInstance(in_domain.c_str(), opts);
        if (instance == nullptr)
        {
            std::cerr << "ERROR" << ": "
                      << "Failed to create MXL instance." << std::endl;
            return EXIT_FAILURE;
        }

        // maps the group name to a tuple of (flow id, flow label, role in group)
        std::map<std::string, std::vector<std::tuple<uuids::uuid, std::string, std::string>>> groups;

        // List all flows in the domain by iterating over the flow directories.
        if (auto const base = std::filesystem::path{in_domain}; is_directory(base))
        {
            for (auto const& entry : std::filesystem::directory_iterator{base})
            {
                if (is_directory(entry) && (entry.path().extension().string() == ".mxl-flow"))
                {
                    // this looks like a uuid. try to parse it an confirm it is valid.
                    auto const idStr = entry.path().stem().string();
                    auto const id = uuids::uuid::from_string(idStr);
                    if (id.has_value())
                    {
                        char fourKBuffer[4096];
                        auto fourKBufferSize = sizeof(fourKBuffer);
                        auto requiredBufferSize = fourKBufferSize;

                        if (auto const status = mxlGetFlowDef(instance, idStr.c_str(), fourKBuffer, &requiredBufferSize); status != MXL_STATUS_OK)
                        {
                            std::cerr
                                << "ERROR" << ": "
                                << "Failed to get flow definition for flow id " << idStr << ": " << mxl::tools::statusToString(status) << std::endl;
                            continue;
                        }

                        // parse the flow details.
                        auto flowDef = std::string{fourKBuffer, requiredBufferSize - 1};
                        auto const [label, groupName, roleInGroup] = getFlowDetails(flowDef);

                        // add the flow details to the appropriate group.
                        groups[groupName].emplace_back(*id, label, roleInGroup);
                    }
                }
            }
        }

        // Print the groups and their associated flow ids and labels.  Display the everything in a tree structure based on the group name, and show
        // the role in group as well.
        for (auto const& [groupName, groupInfo] : groups)
        {
            auto flowIds = std::vector<uuids::uuid>{};
            for (auto const& [flowId, label, roleInGroup] : groupInfo)
            {
                flowIds.push_back(flowId);
            }

            auto const mxlAddress = generateMxlAddress(in_domain, flowIds);
            auto hasRoleInGroupConflicts = false;
            auto seenRolesInGroup = std::set<std::string>{};

            // A group name is considered invalid if empty
            auto const invalidGroup = groupName.empty();

            // Print the group name and mxl address for the group.
            // Pretty print if we are in a terminal, otherwise just print plain text.
            if (detail::isTerminal(std::cout))
            {
                auto color = invalidGroup ? fmt::color::red : fmt::color::white;
                std::cout << fmt::format(fmt::fg(color), "{}: ", groupName) << mxlAddress << std::endl;
            }
            else
            {
                if (invalidGroup)
                {
                    std::cout << "Invalid group name (empty string)";
                }
                else
                {
                    std::cout << groupName;
                }
                std::cout << ": " << mxlAddress << std::endl;
            }

            // Iterate over the flows in the group and print their details.
            // Also check for any role in group conflicts (i.e. multiple flows with the same non-empty role in group or empty role in group)
            // and flag those in the output.
            for (auto const& [flowId, label, roleInGroup] : groupInfo)
            {
                // If the role is not empty and already exists in the set of seen roles, we have a conflict.
                if (!roleInGroup.empty() && !seenRolesInGroup.insert(roleInGroup).second)
                {
                    hasRoleInGroupConflicts = true;
                }

                // A flow is considered to have issues if it has an invalid group, a role in group conflict, or an empty role in group (since that is
                // not ideal for grouping).
                auto const flowHasIssues = (invalidGroup || hasRoleInGroupConflicts) || roleInGroup.empty();

                // Print the flow details, flagging any issues in red if we are in a terminal.
                auto const style = (detail::isTerminal(std::cout) && flowHasIssues) ? fmt::text_style{fmt::fg(fmt::color::red)} : fmt::text_style{};
                std::cout << fmt::format(style, "\t{} : {} - {}", roleInGroup.empty() ? "MISSING ROLE" : roleInGroup, uuids::to_string(flowId), label)
                          << std::endl;
            }

            // Add an extra newline after each group for readability.
            std::cout << std::endl;
        }

        // Clean up the MXL instance before exiting.
        if ((instance != nullptr) && (mxlDestroyInstance(instance)) != MXL_STATUS_OK)
        {
            std::cerr << "ERROR" << ": "
                      << "Failed to destroy MXL instance." << std::endl;
            return EXIT_FAILURE;
        }

        std::cout << std::endl;
        return EXIT_SUCCESS;
    }

    /// Print detailed information about a specific flow in the MXL domain, including its configuration and runtime status. For discrete and
    /// continuous flows, also print the latency, measured when the grain or sample after the head index arrives. A grain arrives when all its
    /// slices are committed. If it does not arrive within one history duration, the latency is taken from the current state of the flow.
    /// \param in_domain The MXL domain the flow belongs to.
    /// \param in_id The id of the flow to print information about.
    /// \return EXIT_SUCCESS if the operation was successful, EXIT_FAILURE otherwise.
    int printFlow(std::string const& in_domain, std::string const& in_id)
    {
        // Create the SDK instance with a specific domain.
        auto const instance = ScopedMxlInstance{in_domain};

        // Create a flow reader for the given flow id.
        auto reader = ::mxlFlowReader{};
        if (auto const createStatus = ::mxlCreateFlowReader(instance, in_id.c_str(), "", &reader); createStatus == MXL_STATUS_OK)
        {
            // Extract the mxlFlowInfo structure.
            auto info = ::mxlFlowInfo{};
            auto const readerGuard = ScopedFlowReader{instance, reader};
            auto const getInfoStatus = ::mxlFlowReaderGetInfo(reader, &info);

            if (getInfoStatus == MXL_STATUS_OK)
            {
                std::cout << formatWithLatency(instance, reader, info);

                auto active = false;
                if (auto const status = ::mxlIsFlowActive(instance, in_id.c_str(), &active); status == MXL_STATUS_OK)
                {
                    // Print the status of the flow.
                    std::cout << '\t' << fmt::format("{: >20}: {}", "Active", active) << std::endl;
                }
                else
                {
                    std::cerr << "ERROR" << ": "
                              << "Failed to check if flow is active: " << mxl::tools::statusToString(status) << std::endl;
                }

                return EXIT_SUCCESS;
            }
            else
            {
                std::cerr << "ERROR: " << "Failed to get flow info: " << mxl::tools::statusToString(getInfoStatus) << std::endl;
            }
        }
        else
        {
            std::cerr << "ERROR" << ": "
                      << "Failed to create flow reader: " << mxl::tools::statusToString(createStatus) << std::endl;
        }

        return EXIT_FAILURE;
    }

    // Perform garbage collection on the MXL domain.
    int garbageCollect(std::string const& in_domain)
    {
        // Create the SDK instance with a specific domain.
        auto const instance = ScopedMxlInstance{in_domain};

        if (auto const status = ::mxlGarbageCollectFlows(instance); status == MXL_STATUS_OK)
        {
            return EXIT_SUCCESS;
        }
        else
        {
            std::cerr << "ERROR" << ": "
                      << "Failed to perform garbage collection" << ": " << mxl::tools::statusToString(status) << std::endl;
            return EXIT_FAILURE;
        }
    }

    template<typename F>
    int tryRun(F&& f)
    {
        try
        {
            return f();
        }
        catch (std::exception const& ex)
        {
            std::cerr << "ERROR: Caught exception: " << ex.what() << std::endl;
            return EXIT_FAILURE;
        }
    }
}

/**
 * @brief Run the command-line tool and report unexpected exceptions as failures.
 * @param argc Number of command-line arguments, including the executable name.
 * @param argv Command-line argument strings.
 * @return EXIT_SUCCESS on success, a CLI parse status, or EXIT_FAILURE on an unexpected error.
 */
int main(int argc, char** argv)
try
{
    auto app = CLI::App{"mxl-info"};
    app.allow_extras();
    app.footer("MXL URI format:\n"
               "    mxl://[authority[:port]]/domain[?id=...]\n"
               "    See: https://github.com/dmf-mxl/mxl/docs/Addressability.md");

    auto version = ::mxlVersionType{};
    ::mxlGetVersion(&version);
    app.set_version_flag("--version", version.full);

    auto domain = std::string{};
    auto domainOpt = app.add_option("-d,--domain", domain, "The MXL domain directory");
    domainOpt->check(CLI::ExistingDirectory);

    auto flowId = std::string{};
    app.add_option("-f,--flow", flowId, "The flow id to analyse");

    auto listOpt = app.add_flag("-l,--list", "List all flows in the MXL domain");
    auto gcOpt = app.add_flag("-g,--garbage-collect", "Garbage collect inactive flows found in the MXL domain");

    auto address = std::vector<std::string>{};
    app.add_option("ADDRESS", address, "MXL URI")->expected(-1);

    CLI11_PARSE(app, argc, argv);

    // URI will overwrite any other redudant options.  Parse the URI after CLI11 parsing.
    if (!address.empty())
    {
        auto parsedUri = ada::parse<ada::url_aggregator>(address.at(0));
        if (!parsedUri)
        {
            std::cerr << "ERROR: Invalid MXL URI." << std::endl;
            return EXIT_FAILURE;
        }

        auto const path = parsedUri->get_pathname();
        if (path.empty())
        {
            std::cerr << "ERROR: Domain must be specified in the MXL URI." << std::endl;
            return EXIT_FAILURE;
        }

        if (!parsedUri->get_hostname().empty() || !parsedUri->get_port().empty())
        {
            std::cerr << "ERROR: Authority/port not currently supported in MXL URI." << std::endl;
            return EXIT_FAILURE;
        }

        // We know that there won't be any error since the URI passed CLI11 validation.
        domain = std::string{path};

        // Check for the first flow id in the query parameters.
        auto query = ada::url_search_params{parsedUri->get_search()};
        if (auto const id = query.get("id"))
        {
            flowId = std::string{*id};
        }
    }

    // At this point we must have a domain.
    if (domain.empty())
    {
        std::cerr << "ERROR: Domain must be specified either via --domain or in the URI." << std::endl;
        return EXIT_FAILURE;
    }
    else
    {
        try
        {
            auto const domainDefPath = std::filesystem::path{domain} / "domain_def.json";
            if (std::filesystem::exists(domainDefPath))
            {
                auto parser = detail::DomainDefParser{domainDefPath};
                parser.print(std::cout);
                std::cout << std::endl;
            }
        }
        catch (std::exception const& ex)
        {
            std::cerr << "ERROR: Caught exception while validating domain: " << ex.what() << std::endl;
            return EXIT_FAILURE;
        }
    }

    auto status = EXIT_SUCCESS;

    // If garbage collect is specified, do that first.
    if (gcOpt->count() > 0)
    {
        status = tryRun([&]() { return garbageCollect(domain); });
    }
    // If list all is specified or if we don't have a flow id specified through option or URI: list all flows.
    else if (listOpt->count() > 0 || flowId.empty())
    {
        status = tryRun([&]() { return listAllFlows(domain); });
    }
    // The user specified a flow id (through the URI or command line option): print info for that flow.
    else if (!flowId.empty())
    {
        status = tryRun([&]() { return printFlow(domain, flowId); });
    }
    else
    {
        std::cerr << "No action specified. Use --help for usage information." << std::endl;
        status = EXIT_FAILURE;
    }

    return status;
}
catch (std::exception const& ex)
{
    std::cerr << "ERROR: " << ex.what() << '\n';
    return EXIT_FAILURE;
}
catch (...)
{
    std::cerr << "ERROR: Unexpected exception.\n";
    return EXIT_FAILURE;
}
