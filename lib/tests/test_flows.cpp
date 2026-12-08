// SPDX-FileCopyrightText: 2025 Contributors to the Media eXchange Layer project.
// SPDX-License-Identifier: Apache-2.0

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <fcntl.h>
#include <unistd.h>
#include <uuid.h>
#include <sys/mman.h>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <picojson/wrapper.h>
#include <mxl/flow.h>
#include <mxl/mxl.h>
#include <mxl/time.h>
#include "../internal/include/mxl-internal/Flow.hpp"
#include "../internal/include/mxl-internal/MediaUtils.hpp"
#include "PcapReader.hpp"
#include "Utils.hpp"

namespace fs = std::filesystem;

namespace
{
    // Changes the flow information stored in the data file of a flow, as software other than this library could.
    void editFlowInfo(fs::path const& dataFile, std::function<void(mxlFlowInfo&)> const& edit)
    {
        auto const fd = ::open(dataFile.c_str(), O_RDWR | O_CLOEXEC);
        REQUIRE(fd >= 0);
        auto* const mapping = ::mmap(nullptr, sizeof(mxl::lib::Flow), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        ::close(fd);
        REQUIRE(mapping != MAP_FAILED);
        edit(static_cast<mxl::lib::Flow*>(mapping)->info);
        ::munmap(mapping, sizeof(mxl::lib::Flow));
    }

    // Changes the header stored in the data file of a grain, as software other than this library could.
    void editGrainInfo(fs::path const& grainFile, std::function<void(mxlGrainInfo&)> const& edit)
    {
        auto const fd = ::open(grainFile.c_str(), O_RDWR | O_CLOEXEC);
        REQUIRE(fd >= 0);
        auto* const mapping = ::mmap(nullptr, sizeof(mxlGrainInfo), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        ::close(fd);
        REQUIRE(mapping != MAP_FAILED);
        edit(*static_cast<mxlGrainInfo*>(mapping));
        ::munmap(mapping, sizeof(mxlGrainInfo));
    }
}

TEST_CASE_PERSISTENT_FIXTURE(mxl::tests::mxlDomainFixture, "Video Flow : Create/Destroy", "[mxl flows]")
{
    auto const opts = "{}";
    auto const flowId = "5fbec3b1-1b0f-417d-9059-8b94a47197ed";
    auto flowDef = mxl::tests::readFile("data/v210_flow.json");
    bool active = false;

    auto instanceReader = mxlCreateInstance(domain.string().c_str(), opts);
    REQUIRE(instanceReader != nullptr);

    auto instanceWriter = mxlCreateInstance(domain.string().c_str(), opts);
    REQUIRE(instanceWriter != nullptr);

    mxlFlowWriter writer;
    mxlFlowConfigInfo configInfo;
    bool flowWasCreated = false;
    REQUIRE(mxlCreateFlowWriter(instanceWriter, flowDef.c_str(), "", &writer, &configInfo, &flowWasCreated) == MXL_STATUS_OK);
    REQUIRE(flowWasCreated);

    mxlFlowReader reader;
    REQUIRE(mxlCreateFlowReader(instanceReader, flowId, "", &reader) == MXL_STATUS_OK);

    // The writer is now created. The flow should be active.
    REQUIRE(mxlIsFlowActive(instanceReader, flowId, &active) == MXL_STATUS_OK);
    REQUIRE(active == true);

    /// Compute the grain index for the flow rate and current TAI time.
    auto const rate = mxlRational{60000, 1001};
    auto const now = mxlGetTime();
    uint64_t index = mxlTimestampToIndex(&rate, now);
    REQUIRE(index != MXL_UNDEFINED_INDEX);

    /// Open the grain.
    mxlGrainInfo gInfo;
    uint8_t* buffer = nullptr;
    /// Open the grain for writing.
    REQUIRE(mxlFlowWriterOpenGrain(writer, index, &gInfo, &buffer) == MXL_STATUS_OK);

    // Confirm that the grain index is set in the grain info
    REQUIRE(gInfo.index == index);

    // Confirm that the grain size and stride lengths are what we expect.
    constexpr auto w = 1920;
    constexpr auto h = 1080;

    auto fillPayloadStrideSize = mxl::lib::getV210LineLength(w);
    REQUIRE(configInfo.discrete.sliceSizes[0] == fillPayloadStrideSize);
    REQUIRE(configInfo.discrete.sliceSizes[1] == 0);
    REQUIRE(configInfo.discrete.sliceSizes[2] == 0);
    REQUIRE(configInfo.discrete.sliceSizes[3] == 0);

    auto fillPayloadSize = fillPayloadStrideSize * h;
    REQUIRE(gInfo.grainSize == fillPayloadSize);

    /// Set a mark at the beginning and the end of the grain payload.
    buffer[0] = 0xCA;
    buffer[gInfo.grainSize - 1] = 0xFE;

    /// Get some info about the freshly created flow.  Since no grains have been commited, the head should still be at 0.
    mxlFlowRuntimeInfo runtimeInfo1;
    REQUIRE(mxlFlowReaderGetRuntimeInfo(reader, &runtimeInfo1) == MXL_STATUS_OK);
    REQUIRE(runtimeInfo1.headIndex == 0);

    /// Mark the grain as invalid
    gInfo.flags |= MXL_GRAIN_FLAG_INVALID;
    REQUIRE(mxlFlowWriterCommitGrain(writer, &gInfo) == MXL_STATUS_OK);

    /// Read back the grain using a flow reader.
    REQUIRE(mxlFlowReaderGetGrain(reader, index, 16, &gInfo, &buffer) == MXL_STATUS_OK);

    // Give some time to the inotify message to reach the directorywatcher.
    std::this_thread::sleep_for(std::chrono::milliseconds(5));

    /// Confirm that the flags are preserved.
    REQUIRE(gInfo.flags == MXL_GRAIN_FLAG_INVALID);

    /// Confirm that the marks are still present.
    REQUIRE(buffer[0] == 0xCA);
    REQUIRE(buffer[gInfo.grainSize - 1] == 0xFE);

    /// Get the updated flow info
    mxlFlowRuntimeInfo runtimeInfo2;
    REQUIRE(mxlFlowReaderGetRuntimeInfo(reader, &runtimeInfo2) == MXL_STATUS_OK);

    /// Confirm that that head has moved.
    REQUIRE(runtimeInfo2.headIndex == index);

    // We accessed the grain using mxlFlowReaderGetGrain. This should have increased the lastReadTime field.
    REQUIRE(runtimeInfo2.lastReadTime > runtimeInfo1.lastReadTime);

    // We commited a new grain. This should have increased the lastWriteTime field.
    REQUIRE(runtimeInfo2.lastWriteTime > runtimeInfo1.lastWriteTime);

    /// Release the reader
    REQUIRE(mxlReleaseFlowReader(instanceReader, reader) == MXL_STATUS_OK);

    // Use the writer after closing the reader.
    buffer = nullptr;
    REQUIRE(mxlFlowWriterOpenGrain(writer, ++index, &gInfo, &buffer) == MXL_STATUS_OK);
    /// Set a mark at the beginning and the end of the grain payload.
    buffer[0] = 0xCA;
    buffer[gInfo.grainSize - 1] = 0xFE;

    REQUIRE(mxlReleaseFlowWriter(instanceWriter, writer) == MXL_STATUS_OK);

    mxlDestroyInstance(instanceReader);
    mxlDestroyInstance(instanceWriter);
}

TEST_CASE_PERSISTENT_FIXTURE(mxl::tests::mxlDomainFixture, "Video Flow (With Alpha) : Create/Destroy", "[mxl flows]")
{
    auto const opts = "{}";
    auto const flowId = "5fbec3b1-1b0f-417d-9059-8b94a47197ed";
    auto flowDef = mxl::tests::readFile("data/v210a_flow.json");
    bool active = false;

    auto instanceReader = mxlCreateInstance(domain.string().c_str(), opts);
    REQUIRE(instanceReader != nullptr);

    auto instanceWriter = mxlCreateInstance(domain.string().c_str(), opts);
    REQUIRE(instanceWriter != nullptr);

    mxlFlowWriter writer;
    mxlFlowConfigInfo configInfo;
    bool flowWasCreated = false;
    REQUIRE(mxlCreateFlowWriter(instanceWriter, flowDef.c_str(), "", &writer, &configInfo, &flowWasCreated) == MXL_STATUS_OK);
    REQUIRE(flowWasCreated);

    mxlFlowReader reader;
    REQUIRE(mxlCreateFlowReader(instanceReader, flowId, "", &reader) == MXL_STATUS_OK);

    // The writer is now created. The flow should be active.
    REQUIRE(mxlIsFlowActive(instanceReader, flowId, &active) == MXL_STATUS_OK);
    REQUIRE(active == true);

    /// Compute the grain index for the flow rate and current TAI time.
    auto const rate = mxlRational{60000, 1001};
    auto const now = mxlGetTime();
    uint64_t index = mxlTimestampToIndex(&rate, now);
    REQUIRE(index != MXL_UNDEFINED_INDEX);

    /// Open the grain.
    mxlGrainInfo gInfo;
    uint8_t* buffer = nullptr;
    /// Open the grain for writing.
    REQUIRE(mxlFlowWriterOpenGrain(writer, index, &gInfo, &buffer) == MXL_STATUS_OK);

    // Confirm that the grain size and stride lengths are what we expect.
    constexpr auto w = 1920;
    constexpr auto h = 1080;

    auto fillPayloadStrideSize = mxl::lib::getV210LineLength(w);
    auto fillPayloadSize = fillPayloadStrideSize * h;
    REQUIRE(configInfo.discrete.sliceSizes[0] == fillPayloadStrideSize);

    auto keyPayloadStrideSize = static_cast<std::size_t>((w + 2) / 3 * 4);
    auto keyPayloadSize = keyPayloadStrideSize * h;
    REQUIRE(configInfo.discrete.sliceSizes[1] == keyPayloadStrideSize);
    REQUIRE(configInfo.discrete.sliceSizes[2] == 0);
    REQUIRE(configInfo.discrete.sliceSizes[3] == 0);

    REQUIRE(gInfo.grainSize == (fillPayloadSize + keyPayloadSize));

    /// Set a mark at the beginning and the end of the grain payload.
    buffer[0] = 0xCA;
    buffer[gInfo.grainSize - 1] = 0xFE;

    /// Get some info about the freshly created flow.  Since no grains have been commited, the head should still be at 0.
    mxlFlowRuntimeInfo runtimeInfo1;
    REQUIRE(mxlFlowReaderGetRuntimeInfo(reader, &runtimeInfo1) == MXL_STATUS_OK);
    REQUIRE(runtimeInfo1.headIndex == 0);

    /// Mark the grain as invalid
    gInfo.flags |= MXL_GRAIN_FLAG_INVALID;
    REQUIRE(mxlFlowWriterCommitGrain(writer, &gInfo) == MXL_STATUS_OK);

    /// Read back the grain using a flow reader.
    REQUIRE(mxlFlowReaderGetGrain(reader, index, 16, &gInfo, &buffer) == MXL_STATUS_OK);

    // Give some time to the inotify message to reach the directorywatcher.
    std::this_thread::sleep_for(std::chrono::milliseconds(5));

    /// Confirm that the flags are preserved.
    REQUIRE(gInfo.flags == MXL_GRAIN_FLAG_INVALID);

    /// Confirm that the marks are still present.
    REQUIRE(buffer[0] == 0xCA);
    REQUIRE(buffer[gInfo.grainSize - 1] == 0xFE);

    /// Get the updated flow info
    mxlFlowRuntimeInfo runtimeInfo2;
    REQUIRE(mxlFlowReaderGetRuntimeInfo(reader, &runtimeInfo2) == MXL_STATUS_OK);

    /// Confirm that that head has moved.
    REQUIRE(runtimeInfo2.headIndex == index);

    // We accessed the grain using mxlFlowReaderGetGrain. This should have increased the lastReadTime field.
    REQUIRE(runtimeInfo2.lastReadTime > runtimeInfo1.lastReadTime);

    // We commited a new grain. This should have increased the lastWriteTime field.
    REQUIRE(runtimeInfo2.lastWriteTime > runtimeInfo1.lastWriteTime);

    /// Release the reader
    REQUIRE(mxlReleaseFlowReader(instanceReader, reader) == MXL_STATUS_OK);

    // Use the writer after closing the reader.
    buffer = nullptr;
    REQUIRE(mxlFlowWriterOpenGrain(writer, ++index, &gInfo, &buffer) == MXL_STATUS_OK);
    /// Set a mark at the beginning and the end of the grain payload.
    buffer[0] = 0xCA;
    buffer[gInfo.grainSize - 1] = 0xFE;

    REQUIRE(mxlReleaseFlowWriter(instanceWriter, writer) == MXL_STATUS_OK);

    mxlDestroyInstance(instanceReader);
    mxlDestroyInstance(instanceWriter);
}

TEST_CASE_PERSISTENT_FIXTURE(mxl::tests::mxlDomainFixture, "Video Flow : Invalid flow (discrete)", "[mxl flows]")
{
    auto const opts = "{}";
    auto const flowId = "5fbec3b1-1b0f-417d-9059-8b94a47197ed";
    auto flowDef = mxl::tests::readFile("data/v210_flow.json");

    auto instanceReader = mxlCreateInstance(domain.string().c_str(), opts);
    REQUIRE(instanceReader != nullptr);

    auto instanceWriter = mxlCreateInstance(domain.string().c_str(), opts);
    REQUIRE(instanceWriter != nullptr);

    mxlFlowWriter writer;
    mxlFlowConfigInfo configInfo;
    bool flowWasCreated = false;
    REQUIRE(mxlCreateFlowWriter(instanceWriter, flowDef.c_str(), "", &writer, &configInfo, &flowWasCreated) == MXL_STATUS_OK);
    REQUIRE(flowWasCreated);

    mxlFlowReader reader;
    REQUIRE(mxlCreateFlowReader(instanceReader, flowId, "", &reader) == MXL_STATUS_OK);

    // The writer is now created. The flow should be active.
    bool active = false;
    REQUIRE(mxlIsFlowActive(instanceReader, flowId, &active) == MXL_STATUS_OK);
    REQUIRE(active == true);

    REQUIRE(mxlReleaseFlowWriter(instanceWriter, writer) == MXL_STATUS_OK);

    /// Compute the grain index for the flow rate and current TAI time.
    auto const rate = mxlRational{60000, 1001};
    auto const now = mxlGetTime();
    uint64_t index = mxlTimestampToIndex(&rate, now);
    REQUIRE(index != MXL_UNDEFINED_INDEX);

    /// Open the grain.
    mxlGrainInfo gInfo;
    uint8_t* buffer = nullptr;

    REQUIRE(mxlFlowReaderGetGrain(reader, index, 16, &gInfo, &buffer) == MXL_ERR_FLOW_INVALID);

    mxlDestroyInstance(instanceReader);
    mxlDestroyInstance(instanceWriter);
}

TEST_CASE_PERSISTENT_FIXTURE(mxl::tests::mxlDomainFixture, "Flow definitions and options with numbers that do not fit", "[mxl flows]")
{
    auto const opts = "{}";
    auto instance = mxlCreateInstance(domain.string().c_str(), opts);
    REQUIRE(instance != nullptr);

    auto parse = [](char const* file)
    {
        auto jsonValue = picojson::value{};
        REQUIRE(picojson::parse(jsonValue, mxl::tests::readFile(file)).empty());
        return jsonValue.get<picojson::object>();
    };
    auto const video = parse("data/v210_flow.json");
    auto const audio = parse("data/audio_flow.json");

    auto tryCreate = [&](picojson::object const& flowObj, std::string const& options)
    {
        auto const flowDef = picojson::value(flowObj).serialize();
        auto writer = mxlFlowWriter{};
        auto configInfo = mxlFlowConfigInfo{};
        auto const status = mxlCreateFlowWriter(instance, flowDef.c_str(), options.c_str(), &writer, &configInfo, nullptr);
        if (status == MXL_STATUS_OK)
        {
            REQUIRE(mxlReleaseFlowWriter(instance, writer) == MXL_STATUS_OK);
        }
        return status;
    };

    for (auto const value : {1e300, -1.0, 1920.5})
    {
        CAPTURE(value);
        auto flowObj = video;
        flowObj["frame_width"] = picojson::value{value};
        REQUIRE(tryCreate(flowObj, opts) != MXL_STATUS_OK);

        flowObj = video;
        flowObj["frame_height"] = picojson::value{value};
        REQUIRE(tryCreate(flowObj, opts) != MXL_STATUS_OK);

        flowObj = audio;
        flowObj["channel_count"] = picojson::value{value};
        REQUIRE(tryCreate(flowObj, opts) != MXL_STATUS_OK);
    }

    for (auto const value : {1e20, -1e20, 25.5})
    {
        CAPTURE(value);
        auto flowObj = video;
        flowObj.find("grain_rate")->second.get<picojson::object>()["numerator"] = picojson::value{value};
        REQUIRE(tryCreate(flowObj, opts) != MXL_STATUS_OK);
    }

    for (auto const* key : {"maxCommitBatchSizeHint", "maxSyncBatchSizeHint"})
    {
        CAPTURE(key);
        auto optsObj = picojson::object{};
        optsObj[key] = picojson::value{1e12};
        REQUIRE(tryCreate(video, picojson::value(optsObj).serialize()) != MXL_STATUS_OK);
    }

    // Duplicate keys and trailing content are rejected.
    auto const flowDef = picojson::value(video).serialize();
    auto writer = mxlFlowWriter{};
    auto configInfo = mxlFlowConfigInfo{};
    auto const duplicate = flowDef.substr(0, flowDef.size() - 1U) + R"(,"label":"other"})";
    REQUIRE(mxlCreateFlowWriter(instance, duplicate.c_str(), opts, &writer, &configInfo, nullptr) != MXL_STATUS_OK);
    auto const trailing = flowDef + " {}";
    REQUIRE(mxlCreateFlowWriter(instance, trailing.c_str(), opts, &writer, &configInfo, nullptr) != MXL_STATUS_OK);

    // The valid definition is still accepted.
    REQUIRE(tryCreate(video, opts) == MXL_STATUS_OK);

    REQUIRE(mxlDestroyInstance(instance) == MXL_STATUS_OK);
}

TEST_CASE_PERSISTENT_FIXTURE(mxl::tests::mxlDomainFixture, "Invalid flow definitions", "[mxl flows]")
{
    // Create the instance
    char const* opts = "{}";
    auto instance = mxlCreateInstance(domain.string().c_str(), opts);
    REQUIRE(instance != nullptr);

    //
    // Parse a valid flow definition and keep it as a reference picojson object.
    //
    auto const flowDef = mxl::tests::readFile("data/v210_flow.json");
    auto jsonValue = picojson::value{};
    auto const err = picojson::parse(jsonValue, flowDef);
    REQUIRE(err.empty());
    REQUIRE(jsonValue.is<picojson::object>());
    auto const validFlowObj = jsonValue.get<picojson::object>();

    mxlFlowConfigInfo configInfo;
    mxlFlowWriter writer;

    // Create a flow definition with no grain rate
    auto noGrainRateObj = validFlowObj;
    noGrainRateObj.erase("grain_rate");
    auto const noGrainRate = picojson::value(noGrainRateObj).serialize();
    REQUIRE(mxlCreateFlowWriter(instance, noGrainRate.c_str(), opts, &writer, &configInfo, nullptr) != MXL_STATUS_OK);

    // Create a flow definition with no id
    auto noIdObj = validFlowObj;
    noIdObj.erase("id");
    auto const noId = picojson::value(noIdObj).serialize();
    REQUIRE(mxlCreateFlowWriter(instance, noId.c_str(), opts, &writer, &configInfo, nullptr) != MXL_STATUS_OK);

    // Create a flow definition with no media type
    auto noMediaTypeObj = validFlowObj;
    noMediaTypeObj.erase("media_type");
    auto const noMediaType = picojson::value(noMediaTypeObj).serialize();
    REQUIRE(mxlCreateFlowWriter(instance, noMediaType.c_str(), opts, &writer, &configInfo, nullptr) != MXL_STATUS_OK);

    // Create a flow definition without label
    auto labelObj = validFlowObj;
    labelObj.erase("label");
    auto const noLabel = picojson::value(labelObj).serialize();
    REQUIRE(mxlCreateFlowWriter(instance, noLabel.c_str(), opts, &writer, &configInfo, nullptr) != MXL_STATUS_OK);

    // Create an invalid flow definition with an empty label
    labelObj["label"] = picojson::value{""};
    auto const emptyLabel = picojson::value(labelObj).serialize();
    REQUIRE(mxlCreateFlowWriter(instance, emptyLabel.c_str(), opts, &writer, &configInfo, nullptr) != MXL_STATUS_OK);

    // Create a flow definition with an invalid tag
    auto invalidTagObj = validFlowObj;
    auto& tagObj = invalidTagObj.find("tags")->second.get<picojson::object>();
    auto& tagArray = tagObj["urn:x-nmos:tag:grouphint/v1.0"].get<picojson::array>();
    tagArray.push_back(picojson::value{"a/b/c"});
    auto const invalidTag = picojson::value(invalidTagObj).serialize();
    REQUIRE(mxlCreateFlowWriter(instance, invalidTag.c_str(), opts, &writer, &configInfo, nullptr) != MXL_STATUS_OK);

    // Create a flow definition without tags
    auto noTagsObj = validFlowObj;
    noTagsObj.erase("tags");
    auto const noTags = picojson::value(noTagsObj).serialize();
    REQUIRE(mxlCreateFlowWriter(instance, noTags.c_str(), opts, &writer, &configInfo, nullptr) != MXL_STATUS_OK);

    // Create an interlaced flow definition with an invalid grain rate
    auto invalidInterlacedRateObj = validFlowObj;
    invalidInterlacedRateObj["interlace_mode"] = picojson::value{"interlaced_tff"};
    auto& rate = invalidInterlacedRateObj.find("grain_rate")->second.get<picojson::object>();
    rate["numerator"] = picojson::value{60000.0};
    auto const invalidInterlaced = picojson::value(invalidInterlacedRateObj).serialize();
    REQUIRE(mxlCreateFlowWriter(instance, invalidInterlaced.c_str(), opts, &writer, &configInfo, nullptr) != MXL_STATUS_OK);

    // Create an interlaced flow definition with an invalid height
    auto invalidInterlacedHeightObj = validFlowObj;
    invalidInterlacedHeightObj["interlace_mode"] = picojson::value{"interlaced_tff"};
    invalidInterlacedHeightObj["frame_height"] = picojson::value{1081.0};
    auto const invalidInterlacedHeight = picojson::value(invalidInterlacedHeightObj).serialize();
    REQUIRE(mxlCreateFlowWriter(instance, invalidInterlacedHeight.c_str(), opts, &writer, &configInfo, nullptr) != MXL_STATUS_OK);

    // Create a flow definition that is not json
    char const* malformed = "{ this is not json";
    REQUIRE(mxlCreateFlowWriter(instance, malformed, opts, &writer, &configInfo, nullptr) != MXL_STATUS_OK);

    // Create a flow definition that has a non-normalized grain rate. it creating the flow
    // should succeed but the grain rate should be normalized when we read the flow info back.
    {
        bool flowWasCreated = false;
        auto nonNormalizedRateObj = validFlowObj;
        auto& rate = nonNormalizedRateObj.find("grain_rate")->second.get<picojson::object>();
        // This is a dumb way to express 50/1.
        rate["numerator"] = picojson::value{100000.0};
        rate["denominator"] = picojson::value{2000.0};
        auto const nonNormalizedRate = picojson::value(nonNormalizedRateObj).serialize();
        REQUIRE(mxlCreateFlowWriter(instance, nonNormalizedRate.c_str(), opts, &writer, &configInfo, &flowWasCreated) == MXL_STATUS_OK);
        REQUIRE(flowWasCreated);

        // the rational value found in the json should be normalized to 50/1.
        REQUIRE(configInfo.common.grainRate.numerator == 50);
        REQUIRE(configInfo.common.grainRate.denominator == 1);
        REQUIRE(mxlReleaseFlowWriter(instance, writer) == MXL_STATUS_OK);
    }

    mxlDestroyInstance(instance);
}

TEST_CASE_PERSISTENT_FIXTURE(mxl::tests::mxlDomainFixture, "Data Flow : Create/Destroy", "[mxl flows]")
{
    // Read some RFC-8331 packets from a pcap file downloaded from https://github.com/NEOAdvancedTechnology/ST2110_pcap_zoo
    auto const datagrams = mxl::tests::readUdpDatagrams("data/ST2110-40-Closed_Captions.cap");

    // We know that in the pcap file the first packet is an empty packet with a marker bit. Skip it and read the second one.
    REQUIRE(datagrams.size() >= 2);
    auto const* rtpData = datagrams[1].payload.data();
    auto rtpSize = datagrams[1].payload.size();
    REQUIRE(rtpSize > 14);
    rtpData += 14; // skip packet header until Length field, as defined in RFC-8331, section 2.
    rtpSize -= 14;
    uint8_t ancCount = rtpData[2];
    REQUIRE(ancCount == 1);

    char const* opts = "{}";
    auto flowDef = mxl::tests::readFile("data/data_flow.json");
    char const* flowId = "db3bd465-2772-484f-8fac-830b0471258b";

    auto instanceReader = mxlCreateInstance(domain.string().c_str(), opts);
    REQUIRE(instanceReader != nullptr);

    auto instanceWriter = mxlCreateInstance(domain.string().c_str(), opts);
    REQUIRE(instanceWriter != nullptr);

    mxlFlowWriter writer;
    mxlFlowConfigInfo configInfo;
    bool flowWasCreated = false;
    REQUIRE(mxlCreateFlowWriter(instanceWriter, flowDef.c_str(), "", &writer, &configInfo, &flowWasCreated) == MXL_STATUS_OK);
    REQUIRE(flowWasCreated);

    mxlFlowReader reader;
    REQUIRE(mxlCreateFlowReader(instanceReader, flowId, "", &reader) == MXL_STATUS_OK);

    /// Compute the grain index for the flow rate and current TAI time.
    auto const rate = mxlRational{60000, 1001};
    auto const now = mxlGetTime();
    uint64_t index = mxlTimestampToIndex(&rate, now);
    REQUIRE(index != MXL_UNDEFINED_INDEX);

    /// Open the grain.
    mxlGrainInfo gInfo;
    uint8_t* buffer = nullptr;
    /// Open the grain for writing.
    REQUIRE(mxlFlowWriterOpenGrain(writer, index, &gInfo, &buffer) == MXL_STATUS_OK);

    /// ANC Grains are always 4KiB
    REQUIRE(gInfo.grainSize == 4096);

    // Copy the RFC-8331 packet in the grain
    memcpy(buffer, rtpData, rtpSize);

    /// Get some info about the freshly created flow.  Since no grains have been commited, the head should still be at 0.
    mxlFlowRuntimeInfo runtimeInfo1;
    REQUIRE(mxlFlowReaderGetRuntimeInfo(reader, &runtimeInfo1) == MXL_STATUS_OK);
    REQUIRE(runtimeInfo1.headIndex == 0);

    /// Mark the grain as invalid
    gInfo.flags |= MXL_GRAIN_FLAG_INVALID;
    REQUIRE(mxlFlowWriterCommitGrain(writer, &gInfo) == MXL_STATUS_OK);

    /// Read back the grain using a flow reader.
    REQUIRE(mxlFlowReaderGetGrain(reader, index, 16, &gInfo, &buffer) == MXL_STATUS_OK);

    /// Confirm that the flags are preserved.
    REQUIRE(gInfo.flags == MXL_GRAIN_FLAG_INVALID);

    /// Confirm that our original RFC-8331 packet is still there
    REQUIRE(0 == memcmp(buffer, rtpData, reinterpret_cast<size_t>(rtpSize)));

    // Give some time to the inotify message to reach the directorywatcher.
    std::this_thread::sleep_for(std::chrono::milliseconds(5));

    /// Get the updated flow info
    mxlFlowRuntimeInfo runtimeInfo2;
    REQUIRE(mxlFlowReaderGetRuntimeInfo(reader, &runtimeInfo2) == MXL_STATUS_OK);

    /// Confirm that that head has moved.
    REQUIRE(runtimeInfo2.headIndex == index);

    // We accessed the grain using mxlFlowReaderGetGrain. This should have increased the lastReadTime field.
    REQUIRE(runtimeInfo2.lastReadTime > runtimeInfo1.lastReadTime);

    // We commited a new grain. This should have increased the lastWriteTime field.
    REQUIRE(runtimeInfo2.lastWriteTime > runtimeInfo1.lastWriteTime);

    /// Delete the reader
    REQUIRE(mxlReleaseFlowReader(instanceReader, reader) == MXL_STATUS_OK);

    // Use the writer after closing the reader.
    uint8_t* buffer2 = nullptr;
    REQUIRE(mxlFlowWriterOpenGrain(writer, ++index, &gInfo, &buffer2) == MXL_STATUS_OK);

    REQUIRE(mxlReleaseFlowWriter(instanceWriter, writer) == MXL_STATUS_OK);

    mxlDestroyInstance(instanceReader);
    mxlDestroyInstance(instanceWriter);
}

TEST_CASE_PERSISTENT_FIXTURE(mxl::tests::mxlDomainFixture, "Video Flow : Options", "[mxl flows]")
{
    auto flowDef = mxl::tests::readFile("data/v210_flow.json");

    auto instanceOpts = "";
    auto instanceWriter = mxlCreateInstance(domain.string().c_str(), instanceOpts);
    REQUIRE(instanceWriter != nullptr);

    mxlFlowWriter writer;
    mxlFlowConfigInfo configInfo;

    picojson::object optsObj;
    optsObj["maxCommitBatchSizeHint"] = picojson::value{0.0}; // Invalid value

    auto optsStr = picojson::value(optsObj).serialize();
    REQUIRE(mxlCreateFlowWriter(instanceWriter, flowDef.c_str(), optsStr.c_str(), &writer, &configInfo, nullptr) == MXL_ERR_UNKNOWN);

    optsObj.clear();
    optsObj["maxSyncBatchSizeHint"] = picojson::value{-1.0}; // Invalid value
    optsStr = picojson::value(optsObj).serialize();
    REQUIRE(mxlCreateFlowWriter(instanceWriter, flowDef.c_str(), optsStr.c_str(), &writer, &configInfo, nullptr) == MXL_ERR_UNKNOWN);

    optsObj.clear();
    optsObj["maxCommitBatchSizeHint"] = picojson::value{5.0};
    optsObj["maxSyncBatchSizeHint"] = picojson::value{6.0}; // Not a multiple of maxCommitBatchSizeHint
    optsStr = picojson::value(optsObj).serialize();
    REQUIRE(mxlCreateFlowWriter(instanceWriter, flowDef.c_str(), optsStr.c_str(), &writer, &configInfo, nullptr) == MXL_ERR_UNKNOWN);

    optsObj.clear();
    optsObj["maxCommitBatchSizeHint"] = picojson::value{5.0};
    optsObj["maxSyncBatchSizeHint"] = picojson::value{10.0};
    optsStr = picojson::value(optsObj).serialize();
    bool flowWasCreated = false;
    REQUIRE(mxlCreateFlowWriter(instanceWriter, flowDef.c_str(), optsStr.c_str(), &writer, &configInfo, &flowWasCreated) == MXL_STATUS_OK);
    REQUIRE(flowWasCreated);
    REQUIRE(configInfo.common.maxCommitBatchSizeHint == 5U);
    REQUIRE(configInfo.common.maxSyncBatchSizeHint == 10U);
    REQUIRE(mxlReleaseFlowWriter(instanceWriter, writer) == MXL_STATUS_OK);

    flowWasCreated = false;
    REQUIRE(mxlCreateFlowWriter(instanceWriter, flowDef.c_str(), nullptr, &writer, &configInfo, &flowWasCreated) == MXL_STATUS_OK);
    REQUIRE(flowWasCreated);
    REQUIRE(configInfo.common.maxCommitBatchSizeHint == 1080U);
    REQUIRE(configInfo.common.maxSyncBatchSizeHint == 1080U);
    REQUIRE(mxlReleaseFlowWriter(instanceWriter, writer) == MXL_STATUS_OK);
    REQUIRE(mxlDestroyInstance(instanceWriter) == MXL_STATUS_OK);
}

TEST_CASE_PERSISTENT_FIXTURE(mxl::tests::mxlDomainFixture, "Video Flow : Slices", "[mxl flows]")
{
    char const* opts = "{}";
    auto flowDef = mxl::tests::readFile("data/v210_flow.json");
    char const* flowId = "5fbec3b1-1b0f-417d-9059-8b94a47197ed";

    auto instanceReader = mxlCreateInstance(domain.string().c_str(), opts);
    REQUIRE(instanceReader != nullptr);

    auto instanceWriter = mxlCreateInstance(domain.string().c_str(), opts);
    REQUIRE(instanceWriter != nullptr);

    mxlFlowConfigInfo configInfo;
    mxlFlowWriter writer;
    bool flowWasCreated = false;
    REQUIRE(mxlCreateFlowWriter(instanceWriter, flowDef.c_str(), opts, &writer, &configInfo, &flowWasCreated) == MXL_STATUS_OK);
    REQUIRE(flowWasCreated);

    mxlFlowReader reader;
    REQUIRE(mxlCreateFlowReader(instanceReader, flowId, "", &reader) == MXL_STATUS_OK);

    /// Compute the grain index for the flow rate and current TAI time.
    auto const rate = mxlRational{60000, 1001};
    auto const now = mxlGetTime();
    uint64_t index = mxlTimestampToIndex(&rate, now);
    REQUIRE(index != MXL_UNDEFINED_INDEX);

    /// Open the grain.
    mxlGrainInfo gInfo;
    uint8_t* buffer = nullptr;
    REQUIRE(mxlFlowWriterOpenGrain(writer, index, &gInfo, &buffer) == MXL_STATUS_OK);

    /// Get some info about the freshly created flow.  Since no grains have been commited, the head should still be at 0.
    mxlFlowInfo flowInfo1;
    REQUIRE(mxlFlowReaderGetInfo(reader, &flowInfo1) == MXL_STATUS_OK);
    REQUIRE(flowInfo1.runtime.headIndex == 0);

    // Total number of batches that will be written
    auto const numBatches =
        (gInfo.totalSlices + flowInfo1.config.common.maxCommitBatchSizeHint - 1U) / flowInfo1.config.common.maxCommitBatchSizeHint;
    auto defaultBatchSize = std::size_t{flowInfo1.config.common.maxCommitBatchSizeHint};

    for (auto batchIndex = std::size_t{0}; batchIndex < numBatches; batchIndex++)
    {
        auto batchSize = defaultBatchSize;

        // If the total number of slices is not a multiple of the default batch size, the last batch must
        // be the number of remaining slices
        if ((batchIndex + 1) * batchSize > gInfo.totalSlices)
        {
            batchSize = gInfo.totalSlices - gInfo.validSlices;
        }

        /// Write a slice to the grain.
        gInfo.validSlices += batchSize;
        REQUIRE(mxlFlowWriterCommitGrain(writer, &gInfo) == MXL_STATUS_OK);

        mxlFlowRuntimeInfo sliceRuntimeInfo;
        REQUIRE(mxlFlowReaderGetRuntimeInfo(reader, &sliceRuntimeInfo) == MXL_STATUS_OK);
        REQUIRE(sliceRuntimeInfo.headIndex == index);

        // We commited data to a grain. This should have increased the lastWriteTime field.
        REQUIRE(sliceRuntimeInfo.lastWriteTime > flowInfo1.runtime.lastWriteTime);

        /// Read back the partial grain using the flow reader.
        std::uint8_t* readBuffer = nullptr;
        auto const expectedValidSlices = std::min(defaultBatchSize * (batchIndex + 1), static_cast<std::size_t>(gInfo.totalSlices));
        REQUIRE(mxlFlowReaderGetGrainSlice(reader, index, expectedValidSlices, 8, &gInfo, &readBuffer) == MXL_STATUS_OK);

        // Validate the commited size
        REQUIRE(gInfo.validSlices == expectedValidSlices);

        // Give some time to the inotify message to reach the directorywatcher.
        std::this_thread::sleep_for(std::chrono::milliseconds(5));

        // We accessed the grain using mxlFlowReaderGetGrain. This should have increased the lastReadTime field.
        REQUIRE(mxlFlowReaderGetRuntimeInfo(reader, &sliceRuntimeInfo) == MXL_STATUS_OK);
        REQUIRE(sliceRuntimeInfo.lastReadTime > flowInfo1.runtime.lastReadTime);
    }

    REQUIRE(mxlReleaseFlowReader(instanceReader, reader) == MXL_STATUS_OK);
    REQUIRE(mxlReleaseFlowWriter(instanceWriter, writer) == MXL_STATUS_OK);
    REQUIRE(mxlDestroyInstance(instanceReader) == MXL_STATUS_OK);
    REQUIRE(mxlDestroyInstance(instanceWriter) == MXL_STATUS_OK);
}

TEST_CASE_PERSISTENT_FIXTURE(mxl::tests::mxlDomainFixture, "Audio Flow : Create/Destroy", "[mxl flows]")
{
    auto const opts = "{}";
    auto const flowId = "b3bb5be7-9fe9-4324-a5bb-4c70e1084449";
    auto const flowDef = mxl::tests::readFile("data/audio_flow.json");

    auto instanceReader = mxlCreateInstance(domain.string().c_str(), opts);
    REQUIRE(instanceReader != nullptr);

    auto instanceWriter = mxlCreateInstance(domain.string().c_str(), opts);
    REQUIRE(instanceWriter != nullptr);

    mxlFlowWriter writer;
    {
        mxlFlowConfigInfo configInfo;
        bool flowWasCreated = false;
        REQUIRE(mxlCreateFlowWriter(instanceWriter, flowDef.c_str(), opts, &writer, &configInfo, &flowWasCreated) == MXL_STATUS_OK);
        REQUIRE(flowWasCreated);

        REQUIRE(configInfo.common.grainRate.numerator == 48000U);
        REQUIRE(configInfo.common.grainRate.denominator == 1U);
        REQUIRE(configInfo.continuous.channelCount == 2U);
        REQUIRE(configInfo.continuous.bufferLength > 128U);
    }

    mxlFlowReader reader;
    REQUIRE(mxlCreateFlowReader(instanceReader, flowId, "", &reader) == MXL_STATUS_OK);

    /// Compute the grain index for the flow rate and current TAI time.
    auto const rate = mxlRational{48000, 1};
    auto const now = mxlGetTime();
    auto const index = mxlTimestampToIndex(&rate, now);
    REQUIRE(index != MXL_UNDEFINED_INDEX);

    {
        /// Open a range of samples for writing
        mxlMutableWrappedMultiBufferSlice payloadBuffersSlices;
        REQUIRE(mxlFlowWriterOpenSamples(writer, index, 64U, &payloadBuffersSlices) == MXL_STATUS_OK);

        // Verify that the returned info looks alright
        REQUIRE(payloadBuffersSlices.count == 2U);
        REQUIRE((payloadBuffersSlices.base.fragments[0].size + payloadBuffersSlices.base.fragments[1].size) == 256U);

        // Fill some test data
        for (auto i = 0U; i < payloadBuffersSlices.base.fragments[0].size; ++i)
        {
            static_cast<std::uint8_t*>(payloadBuffersSlices.base.fragments[0].pointer)[i] = i;
        }
        for (auto i = 0U; i < payloadBuffersSlices.base.fragments[1].size; ++i)
        {
            static_cast<std::uint8_t*>(payloadBuffersSlices.base.fragments[1].pointer)[i] = payloadBuffersSlices.base.fragments[0].size + i;
        }

        /// Get some info about the freshly created flow.  Since no grains have been commited, the head should still be at 0.
        mxlFlowRuntimeInfo runtimeInfo;
        REQUIRE(mxlFlowReaderGetRuntimeInfo(reader, &runtimeInfo) == MXL_STATUS_OK);

        // Verify that the headindex is yet to be modified
        REQUIRE(runtimeInfo.headIndex == 0);

        /// Commit the sample range
        REQUIRE(mxlFlowWriterCommitSamples(writer) == MXL_STATUS_OK);
    }

    {
        /// Open a range of samples for reading
        mxlWrappedMultiBufferSlice payloadBuffersSlices;
        REQUIRE(mxlFlowReaderGetSamplesNonBlocking(reader, index, 64U, &payloadBuffersSlices) == MXL_STATUS_OK);

        // Verify that the returned info looks alright
        REQUIRE(payloadBuffersSlices.count == 2U);
        REQUIRE((payloadBuffersSlices.base.fragments[0].size + payloadBuffersSlices.base.fragments[1].size) == 256U);

        for (auto i = 0U; i < payloadBuffersSlices.base.fragments[0].size; ++i)
        {
            REQUIRE(static_cast<std::uint8_t const*>(payloadBuffersSlices.base.fragments[0].pointer)[i] == i);
        }
        for (auto i = 0U; i < payloadBuffersSlices.base.fragments[1].size; ++i)
        {
            REQUIRE(static_cast<std::uint8_t const*>(payloadBuffersSlices.base.fragments[1].pointer)[i] ==
                    payloadBuffersSlices.base.fragments[0].size + i);
        }

        // Get the updated flow info
        mxlFlowRuntimeInfo runtimeInfo;
        REQUIRE(mxlFlowReaderGetRuntimeInfo(reader, &runtimeInfo) == MXL_STATUS_OK);

        // Confirm that that head has moved.
        REQUIRE(runtimeInfo.headIndex == index);
    }

    /// Release the reader
    REQUIRE(mxlReleaseFlowReader(instanceReader, reader) == MXL_STATUS_OK);

    {
        // Use the writer after closing the reader.
        mxlMutableWrappedMultiBufferSlice payloadBuffersSlices;
        REQUIRE(mxlFlowWriterOpenSamples(writer, index + 64U, 64U, &payloadBuffersSlices) == MXL_STATUS_OK);

        // Verify that the returned info looks alright
        REQUIRE(payloadBuffersSlices.count == 2U);
        REQUIRE((payloadBuffersSlices.base.fragments[0].size + payloadBuffersSlices.base.fragments[1].size) == 256U);
    }

    REQUIRE(mxlReleaseFlowWriter(instanceWriter, writer) == MXL_STATUS_OK);

    mxlDestroyInstance(instanceReader);
    mxlDestroyInstance(instanceWriter);
}

TEST_CASE_PERSISTENT_FIXTURE(mxl::tests::mxlDomainFixture, "Audio Flow : Invalid Flow (continuous)", "[mxl flows]")
{
    auto const opts = "{}";
    auto const flowId = "b3bb5be7-9fe9-4324-a5bb-4c70e1084449";
    auto const flowDef = mxl::tests::readFile("data/audio_flow.json");

    auto instanceReader = mxlCreateInstance(domain.string().c_str(), opts);
    REQUIRE(instanceReader != nullptr);

    auto instanceWriter = mxlCreateInstance(domain.string().c_str(), opts);
    REQUIRE(instanceWriter != nullptr);

    mxlFlowWriter writer;
    {
        mxlFlowConfigInfo configInfo;
        bool flowWasCreated = false;
        REQUIRE(mxlCreateFlowWriter(instanceWriter, flowDef.c_str(), opts, &writer, &configInfo, &flowWasCreated) == MXL_STATUS_OK);
        REQUIRE(flowWasCreated);

        REQUIRE(configInfo.common.grainRate.numerator == 48000U);
        REQUIRE(configInfo.common.grainRate.denominator == 1U);
        REQUIRE(configInfo.continuous.channelCount == 2U);
        REQUIRE(configInfo.continuous.bufferLength > 128U);
    }

    mxlFlowReader reader;
    REQUIRE(mxlCreateFlowReader(instanceReader, flowId, "", &reader) == MXL_STATUS_OK);

    // This should be gone from the filesystem.
    REQUIRE(mxlReleaseFlowWriter(instanceWriter, writer) == MXL_STATUS_OK);

    /// Compute the grain index for the flow rate and current TAI time.
    auto const rate = mxlRational{48000, 1};
    auto const now = mxlGetTime();
    auto const index = mxlTimestampToIndex(&rate, now);
    REQUIRE(index != MXL_UNDEFINED_INDEX);

    // Recreate the flow with the same id.
    mxlFlowConfigInfo configInfo;
    bool flowWasCreated = false;
    REQUIRE(mxlCreateFlowWriter(instanceWriter, flowDef.c_str(), opts, &writer, &configInfo, &flowWasCreated) == MXL_STATUS_OK);
    REQUIRE(flowWasCreated);

    {
        /// Open a range of samples for reading.
        /// Since we never commited to the stale stream this read attempt should
        /// come early, thus triggering the validity check, which in turn should
        /// detect the stream to be stale.
        mxlWrappedMultiBufferSlice payloadBuffersSlices;
        REQUIRE(mxlFlowReaderGetSamplesNonBlocking(reader, index, 64U, &payloadBuffersSlices) == MXL_ERR_FLOW_INVALID);
    }

    /// Release the reader
    REQUIRE(mxlReleaseFlowReader(instanceReader, reader) == MXL_STATUS_OK);
    REQUIRE(mxlReleaseFlowWriter(instanceWriter, writer) == MXL_STATUS_OK);

    mxlDestroyInstance(instanceReader);
    mxlDestroyInstance(instanceWriter);
}

struct BatchIndexAndSize
{
    std::uint64_t index;
    std::size_t size;
};

/// Prepares reading or writing batches in a way that the given numOfSamples are split into numOfBatches batches, which can be read or written. The
/// batch with the lowest index (containing the "oldest" data) is the first one.
std::vector<BatchIndexAndSize> planAudioBatches(std::size_t numOfBatches, std::size_t numOfSamples, std::uint64_t lastBatchIndex)
{
    std::vector<BatchIndexAndSize> result;
    auto const batchSize = numOfSamples / numOfBatches;
    auto const remainder = numOfSamples % numOfBatches;

    std::size_t samplesSoFar = 0U;
    for (std::size_t i = 0; i < numOfBatches; ++i)
    {
        BatchIndexAndSize batch;
        batch.size = batchSize + (i < remainder ? 1 : 0);
        samplesSoFar += batch.size;
        batch.index = lastBatchIndex - numOfSamples + samplesSoFar;
        result.push_back(batch);
    }

    return result;
}

TEST_CASE_PERSISTENT_FIXTURE(mxl::tests::mxlDomainFixture, "Audio Flow : Different writer / reader batch size", "[mxl flows]")
{
    auto const opts = "{}";
    auto instance = mxlCreateInstance(domain.string().c_str(), opts);
    REQUIRE(instance != nullptr);

    auto flowDef = mxl::tests::readFile("data/audio_flow.json");
    mxlFlowWriter writer;
    mxlFlowConfigInfo configInfo;
    bool flowWasCreated = false;
    REQUIRE(mxlCreateFlowWriter(instance, flowDef.c_str(), opts, &writer, &configInfo, &flowWasCreated) == MXL_STATUS_OK);
    REQUIRE(flowWasCreated);
    auto const flowId = uuids::to_string(configInfo.common.id);
    REQUIRE(
        configInfo.continuous.bufferLength > 11U); // To have at least 2 samples per batch in our second part of the test with reading in 3 batches.

    // We write the whole buffer worth of data in 4 batches, and then we try to read the second half back in both equally-sized batches and in
    // different-sized batches.
    auto const lastIndex = mxlGetCurrentIndex(&configInfo.common.grainRate);
    auto writeBatches = planAudioBatches(4, configInfo.continuous.bufferLength, lastIndex);

    for (auto const& batch : writeBatches)
    {
        mxlMutableWrappedMultiBufferSlice payloadBuffersSlices;
        REQUIRE(mxlFlowWriterOpenSamples(writer, batch.index, batch.size, &payloadBuffersSlices) == MXL_STATUS_OK);
        REQUIRE((payloadBuffersSlices.base.fragments[0].size + payloadBuffersSlices.base.fragments[1].size) / 4 == batch.size);
        std::uint64_t index = batch.index - batch.size + 1;
        for (std::size_t i = 0U; i < payloadBuffersSlices.base.fragments[0].size / 4; ++i)
        {
            static_cast<std::uint32_t*>(payloadBuffersSlices.base.fragments[0].pointer)[i] = static_cast<std::uint32_t>(index++);
        }
        for (std::size_t i = 0U; i < payloadBuffersSlices.base.fragments[1].size / 4; ++i)
        {
            static_cast<std::uint32_t*>(payloadBuffersSlices.base.fragments[1].pointer)[i] = static_cast<std::uint32_t>(index++);
        }
        REQUIRE(index == batch.index + 1);
        REQUIRE(mxlFlowWriterCommitSamples(writer) == MXL_STATUS_OK);
    }

    mxlFlowReader reader;
    REQUIRE(mxlCreateFlowReader(instance, flowId.c_str(), "", &reader) == MXL_STATUS_OK);
    auto const readCheckFn = [](mxlFlowReader reader, std::vector<BatchIndexAndSize> const& batches)
    {
        for (auto const& batch : batches)
        {
            mxlWrappedMultiBufferSlice payloadBuffersSlices;
            REQUIRE(mxlFlowReaderGetSamplesNonBlocking(reader, batch.index, batch.size, &payloadBuffersSlices) == MXL_STATUS_OK);
            REQUIRE((payloadBuffersSlices.base.fragments[0].size + payloadBuffersSlices.base.fragments[1].size) / 4 == batch.size);
            std::uint64_t index = batch.index - batch.size + 1;
            for (std::size_t i = 0U; i < payloadBuffersSlices.base.fragments[0].size / 4; ++i)
            {
                REQUIRE(static_cast<std::uint32_t const*>(payloadBuffersSlices.base.fragments[0].pointer)[i] == static_cast<std::uint32_t>(index++));
            }
            for (std::size_t i = 0U; i < payloadBuffersSlices.base.fragments[1].size / 4; ++i)
            {
                REQUIRE(static_cast<std::uint32_t const*>(payloadBuffersSlices.base.fragments[1].pointer)[i] == static_cast<std::uint32_t>(index++));
            }
            REQUIRE(index == batch.index + 1);
        }
    };
    // When checking the batches, we can only check the second half of the buffer (this is what mxlFlowReaderGetSamples and friends allow us).
    writeBatches.erase(writeBatches.begin(), writeBatches.begin() + writeBatches.size() / 2);
    readCheckFn(reader, writeBatches);
    auto const readBatches = planAudioBatches(writeBatches.size() + 1, configInfo.continuous.bufferLength / 2, lastIndex);
    readCheckFn(reader, readBatches);
    REQUIRE(mxlReleaseFlowReader(instance, reader) == MXL_STATUS_OK);
    REQUIRE(mxlReleaseFlowWriter(instance, writer) == MXL_STATUS_OK);

    REQUIRE(mxlDestroyInstance(instance) == MXL_STATUS_OK);
}

TEST_CASE_PERSISTENT_FIXTURE(mxl::tests::mxlDomainFixture, "Audio Flow : Options", "[mxl flows]")
{
    auto flowDef = mxl::tests::readFile("data/audio_flow.json");

    auto instanceOpts = "";
    auto instanceWriter = mxlCreateInstance(domain.string().c_str(), instanceOpts);
    REQUIRE(instanceWriter != nullptr);

    mxlFlowWriter writer;
    mxlFlowConfigInfo configInfo;

    picojson::object optsObj;
    optsObj["maxCommitBatchSizeHint"] = picojson::value{-1.0}; // Invalid value

    auto optsStr = picojson::value(optsObj).serialize();
    REQUIRE(mxlCreateFlowWriter(instanceWriter, flowDef.c_str(), optsStr.c_str(), &writer, &configInfo, nullptr) == MXL_ERR_UNKNOWN);

    optsObj.clear();
    optsObj["maxSyncBatchSizeHint"] = picojson::value{0.0}; // Invalid value
    optsStr = picojson::value(optsObj).serialize();
    REQUIRE(mxlCreateFlowWriter(instanceWriter, flowDef.c_str(), optsStr.c_str(), &writer, &configInfo, nullptr) == MXL_ERR_UNKNOWN);

    optsObj.clear();
    optsObj["maxCommitBatchSizeHint"] = picojson::value{10.0};
    optsObj["maxSyncBatchSizeHint"] = picojson::value{2.0}; // Not a multiple of maxCommitBatchSizeHint
    optsStr = picojson::value(optsObj).serialize();
    REQUIRE(mxlCreateFlowWriter(instanceWriter, flowDef.c_str(), optsStr.c_str(), &writer, &configInfo, nullptr) == MXL_ERR_UNKNOWN);

    optsObj.clear();
    optsObj["maxCommitBatchSizeHint"] = picojson::value{5.0};
    optsObj["maxSyncBatchSizeHint"] = picojson::value{10.0};
    optsStr = picojson::value(optsObj).serialize();
    bool flowWasCreated = false;
    REQUIRE(mxlCreateFlowWriter(instanceWriter, flowDef.c_str(), optsStr.c_str(), &writer, &configInfo, &flowWasCreated) == MXL_STATUS_OK);
    REQUIRE(flowWasCreated);
    REQUIRE(configInfo.common.maxCommitBatchSizeHint == 5U);
    REQUIRE(configInfo.common.maxSyncBatchSizeHint == 10U);
    REQUIRE(mxlReleaseFlowWriter(instanceWriter, writer) == MXL_STATUS_OK);

    flowWasCreated = false;
    REQUIRE(mxlCreateFlowWriter(instanceWriter, flowDef.c_str(), nullptr, &writer, &configInfo, &flowWasCreated) == MXL_STATUS_OK);
    REQUIRE(flowWasCreated);
    REQUIRE(configInfo.common.maxCommitBatchSizeHint == 480U);
    REQUIRE(configInfo.common.maxSyncBatchSizeHint == 480U);
    REQUIRE(mxlReleaseFlowWriter(instanceWriter, writer) == MXL_STATUS_OK);
    REQUIRE(mxlDestroyInstance(instanceWriter) == MXL_STATUS_OK);
}

TEST_CASE_PERSISTENT_FIXTURE(mxl::tests::mxlDomainFixture, "mxlGetFlowDef", "[mxl flows]")
{
    auto const opts = "{}";
    auto instance = mxlCreateInstance(domain.string().c_str(), opts);
    REQUIRE(instance != nullptr);

    auto flowDef = mxl::tests::readFile("data/v210_flow.json");
    mxlFlowWriter writer;
    mxlFlowConfigInfo configInfo;
    bool flowWasCreated = false;
    REQUIRE(mxlCreateFlowWriter(instance, flowDef.c_str(), opts, &writer, &configInfo, &flowWasCreated) == MXL_STATUS_OK);
    REQUIRE(flowWasCreated);
    auto const flowId = uuids::to_string(configInfo.common.id);

    char fourKBuffer[4096];
    auto fourKBufferSize = sizeof(fourKBuffer);

    REQUIRE(mxlGetFlowDef(nullptr, flowId.c_str(), fourKBuffer, &fourKBufferSize) == MXL_ERR_INVALID_ARG);
    REQUIRE(fourKBufferSize == sizeof(fourKBuffer));

    REQUIRE(mxlGetFlowDef(instance, nullptr, fourKBuffer, &fourKBufferSize) == MXL_ERR_INVALID_ARG);
    REQUIRE(fourKBufferSize == sizeof(fourKBuffer));
    REQUIRE(mxlGetFlowDef(instance, "this is not UUID", fourKBuffer, &fourKBufferSize) == MXL_ERR_INVALID_ARG);
    REQUIRE(fourKBufferSize == sizeof(fourKBuffer));
    REQUIRE(mxlGetFlowDef(instance, "75f369f9-6814-48a3-b827-942bc24c3d25", fourKBuffer, &fourKBufferSize) == MXL_ERR_FLOW_NOT_FOUND);
    REQUIRE(fourKBufferSize == sizeof(fourKBuffer));

    REQUIRE(mxlGetFlowDef(instance, flowId.c_str(), fourKBuffer, nullptr) == MXL_ERR_INVALID_ARG);

    auto requiredBufferSize = size_t{0U};
    REQUIRE(mxlGetFlowDef(instance, flowId.c_str(), nullptr, &requiredBufferSize) == MXL_ERR_INVALID_ARG);
    REQUIRE(requiredBufferSize == flowDef.size() + 1);
    auto requiredBufferSize2 = size_t{10U};
    REQUIRE(mxlGetFlowDef(instance, flowId.c_str(), fourKBuffer, &requiredBufferSize2) == MXL_ERR_INVALID_ARG);
    REQUIRE(requiredBufferSize == requiredBufferSize2);

    requiredBufferSize = fourKBufferSize;
    REQUIRE(mxlGetFlowDef(instance, flowId.c_str(), fourKBuffer, &requiredBufferSize) == MXL_STATUS_OK);
    REQUIRE(requiredBufferSize == requiredBufferSize2);
    REQUIRE(flowDef == std::string{fourKBuffer});

    REQUIRE(mxlReleaseFlowWriter(instance, writer) == MXL_STATUS_OK);
    REQUIRE(mxlDestroyInstance(instance) == MXL_STATUS_OK);
}

// Verify that we obtain a proper error code when attempting to create a flow
// in an unwritable domain.
TEST_CASE_PERSISTENT_FIXTURE(mxl::tests::mxlDomainFixture, "mxlCreateFlow: unwritable domain", "[mxl flows]")
{
    // remove write perms on domain
    permissions(domain, std::filesystem::perms::owner_write, std::filesystem::perm_options::remove);

    auto const opts = "{}";
    auto instance = mxlCreateInstance(domain.string().c_str(), opts);
    REQUIRE(instance != nullptr);

    auto flowDef = mxl::tests::readFile("data/v210_flow.json");
    mxlFlowWriter writer;
    mxlFlowConfigInfo configInfo;
    REQUIRE(mxlCreateFlowWriter(instance, flowDef.c_str(), opts, &writer, &configInfo, nullptr) == MXL_ERR_PERMISSION_DENIED);

    // restore perms so we can clean up
    permissions(domain, std::filesystem::perms::owner_all, std::filesystem::perm_options::add);
    remove_all(domain);
}

// Verify that a reader that may not open the files of a flow gets a proper error
// code. The reader uses an instance of its own, as a reading process would.
TEST_CASE_PERSISTENT_FIXTURE(mxl::tests::mxlDomainFixture, "mxlCreateFlowReader: unreadable flow directory", "[mxl flows]")
{
    auto const opts = "{}";
    auto const instance = mxlCreateInstance(domain.string().c_str(), opts);
    REQUIRE(instance != nullptr);
    auto const readerInstance = mxlCreateInstance(domain.string().c_str(), opts);
    REQUIRE(readerInstance != nullptr);

    auto const flowDef = mxl::tests::readFile("data/v210_flow.json");
    mxlFlowWriter writer = nullptr;
    auto configInfo = mxlFlowConfigInfo{};
    REQUIRE(mxlCreateFlowWriter(instance, flowDef.c_str(), opts, &writer, &configInfo, nullptr) == MXL_STATUS_OK);
    auto const flowId = uuids::to_string(configInfo.common.id);
    auto const flowDirectory = mxl::lib::makeFlowDirectoryName(domain, flowId);

    // Restore the permissions before checking, so the domain can be removed whatever the outcome.
    permissions(flowDirectory, std::filesystem::perms::owner_read | std::filesystem::perms::owner_exec, std::filesystem::perm_options::remove);
    mxlFlowReader reader = nullptr;
    auto const status = mxlCreateFlowReader(readerInstance, flowId.c_str(), "", &reader);
    permissions(flowDirectory, std::filesystem::perms::owner_all, std::filesystem::perm_options::add);
    REQUIRE(status == MXL_ERR_PERMISSION_DENIED);

    REQUIRE(mxlReleaseFlowWriter(instance, writer) == MXL_STATUS_OK);
    REQUIRE(mxlDestroyInstance(readerInstance) == MXL_STATUS_OK);
    REQUIRE(mxlDestroyInstance(instance) == MXL_STATUS_OK);
}

// Verify that a reader of a continuous flow whose descriptor it may not read gets
// a proper error code.
TEST_CASE_PERSISTENT_FIXTURE(mxl::tests::mxlDomainFixture, "mxlCreateFlowReader: unreadable continuous flow descriptor", "[mxl flows]")
{
    auto const opts = "{}";
    auto const instance = mxlCreateInstance(domain.string().c_str(), opts);
    REQUIRE(instance != nullptr);
    auto const readerInstance = mxlCreateInstance(domain.string().c_str(), opts);
    REQUIRE(readerInstance != nullptr);

    auto const flowDef = mxl::tests::readFile("data/audio_flow.json");
    mxlFlowWriter writer = nullptr;
    auto configInfo = mxlFlowConfigInfo{};
    REQUIRE(mxlCreateFlowWriter(instance, flowDef.c_str(), opts, &writer, &configInfo, nullptr) == MXL_STATUS_OK);
    auto const flowId = uuids::to_string(configInfo.common.id);
    auto const flowDescriptor = mxl::lib::makeFlowDescriptorFilePath(domain, flowId);

    permissions(flowDescriptor, std::filesystem::perms::owner_read, std::filesystem::perm_options::remove);
    mxlFlowReader reader = nullptr;
    auto const status = mxlCreateFlowReader(readerInstance, flowId.c_str(), "", &reader);
    permissions(flowDescriptor, std::filesystem::perms::owner_read, std::filesystem::perm_options::add);
    REQUIRE(status == MXL_ERR_PERMISSION_DENIED);

    REQUIRE(mxlReleaseFlowWriter(instance, writer) == MXL_STATUS_OK);
    REQUIRE(mxlDestroyInstance(readerInstance) == MXL_STATUS_OK);
    REQUIRE(mxlDestroyInstance(instance) == MXL_STATUS_OK);
}

// Verify that readers and writers get a proper error code for a flow that this library
// cannot open. Each uses an instance of its own, as another process would.
TEST_CASE_PERSISTENT_FIXTURE(mxl::tests::mxlDomainFixture, "mxlCreateFlowReader and mxlCreateFlowWriter: unsupported flow", "[mxl flows]")
{
    auto const flowDefFile = GENERATE("data/v210_flow.json", "data/audio_flow.json", "data/event_flow.json");
    CAPTURE(flowDefFile);

    auto const opts = "{}";
    auto const instance = mxlCreateInstance(domain.string().c_str(), opts);
    REQUIRE(instance != nullptr);
    auto const otherInstance = mxlCreateInstance(domain.string().c_str(), opts);
    REQUIRE(otherInstance != nullptr);

    auto const flowDef = mxl::tests::readFile(flowDefFile);
    mxlFlowWriter writer = nullptr;
    auto configInfo = mxlFlowConfigInfo{};
    REQUIRE(mxlCreateFlowWriter(instance, flowDef.c_str(), opts, &writer, &configInfo, nullptr) == MXL_STATUS_OK);
    auto const flowId = uuids::to_string(configInfo.common.id);
    auto const dataFile = mxl::lib::makeFlowDataFilePath(domain, flowId);

    SECTION("Another flow data version")
    {
        // No release of this library writes this version.
        editFlowInfo(dataFile, [](mxlFlowInfo& info) { info.version = std::numeric_limits<std::uint32_t>::max(); });
    }
    SECTION("A payload location other than 0")
    {
        editFlowInfo(dataFile, [](mxlFlowInfo& info) { info.config.common.payloadLocation = 1U; });
    }

    mxlFlowReader reader = nullptr;
    auto const readerStatus = mxlCreateFlowReader(otherInstance, flowId.c_str(), "", &reader);
    mxlFlowWriter otherWriter = nullptr;
    auto const writerStatus = mxlCreateFlowWriter(otherInstance, flowDef.c_str(), opts, &otherWriter, nullptr, nullptr);

    // Restore the flow information so that the flow can be released and deleted whatever the outcome.
    editFlowInfo(dataFile,
        [](mxlFlowInfo& info)
        {
            info.version = mxl::lib::FLOW_DATA_VERSION;
            info.config.common.payloadLocation = 0U;
        });
    if (readerStatus == MXL_STATUS_OK)
    {
        mxlReleaseFlowReader(otherInstance, reader);
    }
    if (writerStatus == MXL_STATUS_OK)
    {
        mxlReleaseFlowWriter(otherInstance, otherWriter);
    }
    REQUIRE(readerStatus == MXL_ERR_UNSUPPORTED_OPERATION);
    REQUIRE(writerStatus == MXL_ERR_UNSUPPORTED_OPERATION);

    REQUIRE(mxlReleaseFlowWriter(instance, writer) == MXL_STATUS_OK);
    REQUIRE(mxlDestroyInstance(otherInstance) == MXL_STATUS_OK);
    REQUIRE(mxlDestroyInstance(instance) == MXL_STATUS_OK);
}

// Verify that readers and writers get a proper error code for a discrete flow whose grain
// headers have a version that this library does not know.
TEST_CASE_PERSISTENT_FIXTURE(mxl::tests::mxlDomainFixture, "mxlCreateFlowReader and mxlCreateFlowWriter: unsupported grain version", "[mxl flows]")
{
    auto const opts = "{}";
    auto const instance = mxlCreateInstance(domain.string().c_str(), opts);
    REQUIRE(instance != nullptr);
    auto const otherInstance = mxlCreateInstance(domain.string().c_str(), opts);
    REQUIRE(otherInstance != nullptr);

    auto const flowDef = mxl::tests::readFile("data/v210_flow.json");
    mxlFlowWriter writer = nullptr;
    auto configInfo = mxlFlowConfigInfo{};
    REQUIRE(mxlCreateFlowWriter(instance, flowDef.c_str(), opts, &writer, &configInfo, nullptr) == MXL_STATUS_OK);
    auto const flowId = uuids::to_string(configInfo.common.id);
    auto const grainFile = mxl::lib::makeGrainDataFilePath(domain, flowId, 0U);

    // No release of this library writes this version.
    editGrainInfo(grainFile, [](mxlGrainInfo& info) { info.version = std::numeric_limits<std::uint32_t>::max(); });

    mxlFlowReader reader = nullptr;
    auto const readerStatus = mxlCreateFlowReader(otherInstance, flowId.c_str(), "", &reader);
    mxlFlowWriter otherWriter = nullptr;
    auto const writerStatus = mxlCreateFlowWriter(otherInstance, flowDef.c_str(), opts, &otherWriter, nullptr, nullptr);

    editGrainInfo(grainFile, [](mxlGrainInfo& info) { info.version = mxl::lib::GRAIN_HEADER_VERSION; });
    if (readerStatus == MXL_STATUS_OK)
    {
        mxlReleaseFlowReader(otherInstance, reader);
    }
    if (writerStatus == MXL_STATUS_OK)
    {
        mxlReleaseFlowWriter(otherInstance, otherWriter);
    }
    REQUIRE(readerStatus == MXL_ERR_UNSUPPORTED_OPERATION);
    REQUIRE(writerStatus == MXL_ERR_UNSUPPORTED_OPERATION);

    REQUIRE(mxlReleaseFlowWriter(instance, writer) == MXL_STATUS_OK);
    REQUIRE(mxlDestroyInstance(otherInstance) == MXL_STATUS_OK);
    REQUIRE(mxlDestroyInstance(instance) == MXL_STATUS_OK);
}

// Verify that a writer gets a proper error code when its flow definition has the id of an
// existing flow of another kind (discrete, continuous or event).
TEST_CASE_PERSISTENT_FIXTURE(mxl::tests::mxlDomainFixture, "mxlCreateFlowWriter: existing flow of another kind", "[mxl flows]")
{
    struct KindCase
    {
        char const* existingFlowDefFile;
        char const* flowDefFile;
    };

    auto const [existingFlowDefFile, flowDefFile] = GENERATE(KindCase{"data/v210_flow.json", "data/audio_flow.json"},
        KindCase{"data/audio_flow.json", "data/v210_flow.json"},
        KindCase{"data/v210_flow.json", "data/event_flow.json"},
        KindCase{"data/event_flow.json", "data/data_flow.json"},
        KindCase{"data/audio_flow.json", "data/event_flow.json"},
        KindCase{"data/event_flow.json", "data/audio_flow.json"});
    CAPTURE(existingFlowDefFile, flowDefFile);

    auto const opts = "{}";
    auto const instance = mxlCreateInstance(domain.string().c_str(), opts);
    REQUIRE(instance != nullptr);
    auto const otherInstance = mxlCreateInstance(domain.string().c_str(), opts);
    REQUIRE(otherInstance != nullptr);

    auto const existingFlowDef = mxl::tests::readFile(existingFlowDefFile);
    mxlFlowWriter writer = nullptr;
    auto configInfo = mxlFlowConfigInfo{};
    REQUIRE(mxlCreateFlowWriter(instance, existingFlowDef.c_str(), opts, &writer, &configInfo, nullptr) == MXL_STATUS_OK);
    auto const flowId = uuids::to_string(configInfo.common.id);

    // A flow definition of another kind, with the id of the existing flow.
    auto flowDefValue = picojson::value{};
    REQUIRE(picojson::parse(flowDefValue, mxl::tests::readFile(flowDefFile)).empty());
    flowDefValue.get<picojson::object>()["id"] = picojson::value{flowId};
    auto const flowDef = flowDefValue.serialize();

    mxlFlowWriter otherWriter = nullptr;
    auto const status = mxlCreateFlowWriter(otherInstance, flowDef.c_str(), opts, &otherWriter, nullptr, nullptr);
    if (status == MXL_STATUS_OK)
    {
        mxlReleaseFlowWriter(otherInstance, otherWriter);
    }
    REQUIRE(status == MXL_ERR_UNSUPPORTED_OPERATION);

    REQUIRE(mxlReleaseFlowWriter(instance, writer) == MXL_STATUS_OK);
    REQUIRE(mxlDestroyInstance(otherInstance) == MXL_STATUS_OK);
    REQUIRE(mxlDestroyInstance(instance) == MXL_STATUS_OK);
}

TEST_CASE_PERSISTENT_FIXTURE(mxl::tests::mxlDomainFixture, "mxlFlowWriterCommitSamples should notify the reader", "[mxl flows][futex]")
{
    constexpr auto const startIndex = 1000;
    constexpr auto const blockSize = 480;
    constexpr auto const iterations = std::uint64_t{50};
    constexpr auto const readTimeout = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::milliseconds(150));
    auto flowDef = mxl::tests::readFile("data/audio_flow.json");
    auto configInfo = mxlFlowConfigInfo{};
    auto instance = mxlCreateInstance(domain.c_str(), nullptr);
    mxlFlowWriter writer = nullptr;
    mxlFlowReader reader = nullptr;

    REQUIRE(instance != nullptr);
    REQUIRE(mxlCreateFlowWriter(instance, flowDef.c_str(), nullptr, &writer, &configInfo, nullptr) == MXL_STATUS_OK);
    REQUIRE(mxlCreateFlowReader(instance, "b3bb5be7-9fe9-4324-a5bb-4c70e1084449", nullptr, &reader) == MXL_STATUS_OK);

    auto stillWriting = std::atomic_flag{true};
    auto writerThread = std::thread{[&]()
        {
            auto slice = mxlMutableWrappedMultiBufferSlice{};
            for (auto i = std::uint64_t{0}; i < iterations; ++i)
            {
                REQUIRE(mxlFlowWriterOpenSamples(writer, startIndex + (i * blockSize), blockSize, &slice) == MXL_STATUS_OK);
                REQUIRE(mxlFlowWriterCommitSamples(writer) == MXL_STATUS_OK);
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            stillWriting.clear();
        }};

    // read in a loop until `stillWriting` is cleared
    auto slices = mxlWrappedMultiBufferSlice{};
    auto currentBlockIndex = std::uint64_t{0};
    for (;;)
    {
        auto const status = mxlFlowReaderGetSamples(reader, startIndex + (currentBlockIndex * blockSize), blockSize, readTimeout.count(), &slices);
        if (!stillWriting.test_and_set())
        {
            break;
        }

        REQUIRE(status == MXL_STATUS_OK);
        ++currentBlockIndex;
    }

    writerThread.join();
    REQUIRE(currentBlockIndex == iterations);

    REQUIRE(mxlReleaseFlowReader(instance, reader) == MXL_STATUS_OK);
    REQUIRE(mxlReleaseFlowWriter(instance, writer) == MXL_STATUS_OK);

    REQUIRE(mxlDestroyInstance(instance) == MXL_STATUS_OK);
}

TEST_CASE_PERSISTENT_FIXTURE(mxl::tests::mxlDomainFixture, "Audio Flow : Jump forward", "[mxl flows]")
{
    auto const opts = "{}";
    constexpr std::uint64_t samplesPerCommit = 480;

    auto instanceReader = mxlCreateInstance(domain.string().c_str(), opts);
    REQUIRE(instanceReader != nullptr);

    auto instanceWriter = mxlCreateInstance(domain.string().c_str(), opts);
    REQUIRE(instanceWriter != nullptr);

    auto flowDef = mxl::tests::readFile("data/audio_flow.json");
    mxlFlowWriter writer;
    mxlFlowConfigInfo configInfo;
    bool flowWasCreated = false;
    REQUIRE(mxlCreateFlowWriter(instanceWriter, flowDef.c_str(), opts, &writer, &configInfo, &flowWasCreated) == MXL_STATUS_OK);
    REQUIRE(flowWasCreated);

    mxlFlowReader reader;
    auto const flowId = uuids::to_string(configInfo.common.id);
    REQUIRE(mxlCreateFlowReader(instanceReader, flowId.c_str(), "", &reader) == MXL_STATUS_OK);

    mxlMutableWrappedMultiBufferSlice writeSlices{};
    auto const groupToSampleIndex = [](std::uint64_t groupIndex)
    {
        return ((groupIndex + 1U) * samplesPerCommit) - 1U;
    };

    // Write initial groups 42-46.
    for (auto writerGroupIndex = std::uint64_t{42}; writerGroupIndex <= std::uint64_t{46}; ++writerGroupIndex)
    {
        auto const writerSampleIndex = groupToSampleIndex(writerGroupIndex);
        REQUIRE(mxlFlowWriterOpenSamples(writer, writerSampleIndex, samplesPerCommit, &writeSlices) == MXL_STATUS_OK);
        auto const firstSamples = writeSlices.base.fragments[0].size / sizeof(std::uint32_t);
        for (std::size_t i = 0U; i < firstSamples; ++i)
        {
            static_cast<std::uint32_t*>(writeSlices.base.fragments[0].pointer)[i] = static_cast<std::uint32_t>(writerGroupIndex);
        }
        auto const secondSamples = writeSlices.base.fragments[1].size / sizeof(std::uint32_t);
        for (std::size_t i = 0U; i < secondSamples; ++i)
        {
            static_cast<std::uint32_t*>(writeSlices.base.fragments[1].pointer)[i] = static_cast<std::uint32_t>(writerGroupIndex);
        }
        REQUIRE(mxlFlowWriterCommitSamples(writer) == MXL_STATUS_OK);
    }

    // Jump forward to group 100, skipping groups 47-99.
    std::uint64_t writerGroupIndex = 100;
    std::uint64_t writerSampleIndex = groupToSampleIndex(writerGroupIndex);
    REQUIRE(mxlFlowWriterOpenSamples(writer, writerSampleIndex, samplesPerCommit, &writeSlices) == MXL_STATUS_OK);

    // Before commit, the earlier groups should still have their original values because invalidation happens on commit.
    mxlWrappedMultiBufferSlice readSlices{};
    for (auto readGroupIndex = std::uint64_t{42}; readGroupIndex <= std::uint64_t{46}; ++readGroupIndex)
    {
        auto const sampleIndex = groupToSampleIndex(readGroupIndex);
        auto const returnCode = mxlFlowReaderGetSamplesNonBlocking(reader, sampleIndex, 1U, &readSlices);
        // This condition lines up because we picked 480 samples (10ms), which is a divider of the default history duration (200 ms).
        if (sampleIndex % configInfo.continuous.bufferLength == writerSampleIndex % configInfo.continuous.bufferLength)
        {
            REQUIRE(returnCode == MXL_ERR_OUT_OF_RANGE_TOO_EARLY);
        }
        else
        {
            REQUIRE(returnCode == MXL_STATUS_OK);
            // Before commit, data should still have original values (group index).
            if (readSlices.base.fragments[0].size > 0U)
            {
                REQUIRE(static_cast<std::uint32_t const*>(readSlices.base.fragments[0].pointer)[0] == readGroupIndex);
            }
            if (readSlices.base.fragments[1].size > 0U)
            {
                REQUIRE(static_cast<std::uint32_t const*>(readSlices.base.fragments[1].pointer)[0] == readGroupIndex);
            }
        }
    }

    auto const firstSamples = writeSlices.base.fragments[0].size / sizeof(std::uint32_t);
    for (std::size_t i = 0U; i < firstSamples; ++i)
    {
        static_cast<std::uint32_t*>(writeSlices.base.fragments[0].pointer)[i] = static_cast<std::uint32_t>(writerGroupIndex);
    }
    auto const secondSamples = writeSlices.base.fragments[1].size / sizeof(std::uint32_t);
    for (std::size_t i = 0U; i < secondSamples; ++i)
    {
        static_cast<std::uint32_t*>(writeSlices.base.fragments[1].pointer)[i] = static_cast<std::uint32_t>(writerGroupIndex);
    }
    REQUIRE(mxlFlowWriterCommitSamples(writer) == MXL_STATUS_OK);

    // After commit, the gap between group 46 and 100 should be invalidated (zeroed out).
    // Check a sample right before group 100 to verify the gap was cleared.
    auto const gapSampleIndex = groupToSampleIndex(99U);
    REQUIRE(mxlFlowReaderGetSamplesNonBlocking(reader, gapSampleIndex, 1U, &readSlices) == MXL_STATUS_OK);
    if (readSlices.base.fragments[0].size > 0U)
    {
        REQUIRE(static_cast<std::uint32_t const*>(readSlices.base.fragments[0].pointer)[0] == 0U);
    }
    if (readSlices.base.fragments[1].size > 0U)
    {
        REQUIRE(static_cast<std::uint32_t const*>(readSlices.base.fragments[1].pointer)[0] == 0U);
    }

    // Group 100 endpoint should contain the latest write after commit
    REQUIRE(mxlFlowReaderGetSamplesNonBlocking(reader, writerSampleIndex, 1U, &readSlices) == MXL_STATUS_OK);
    REQUIRE(static_cast<std::uint32_t const*>(readSlices.base.fragments[0].pointer)[0] == 100U);

    REQUIRE(mxlReleaseFlowReader(instanceReader, reader) == MXL_STATUS_OK);
    REQUIRE(mxlReleaseFlowWriter(instanceWriter, writer) == MXL_STATUS_OK);
    REQUIRE(mxlDestroyInstance(instanceReader) == MXL_STATUS_OK);
    REQUIRE(mxlDestroyInstance(instanceWriter) == MXL_STATUS_OK);
}

TEST_CASE_PERSISTENT_FIXTURE(mxl::tests::mxlDomainFixture, "Video Flow : Jump forward", "[mxl flows]")
{
    auto const opts = "{}";
    auto instanceReader = mxlCreateInstance(domain.string().c_str(), opts);
    REQUIRE(instanceReader != nullptr);

    auto instanceWriter = mxlCreateInstance(domain.string().c_str(), opts);
    REQUIRE(instanceWriter != nullptr);

    auto flowDef = mxl::tests::readFile("data/v210_flow.json");
    mxlFlowWriter writer;
    mxlFlowConfigInfo configInfo;
    bool flowWasCreated = false;
    REQUIRE(mxlCreateFlowWriter(instanceWriter, flowDef.c_str(), opts, &writer, &configInfo, &flowWasCreated) == MXL_STATUS_OK);
    REQUIRE(flowWasCreated);

    mxlFlowReader reader;
    auto const flowId = uuids::to_string(configInfo.common.id);
    REQUIRE(mxlCreateFlowReader(instanceReader, flowId.c_str(), "", &reader) == MXL_STATUS_OK);

    mxlGrainInfo gInfo;
    std::uint8_t* buffer = nullptr;
    // Write initial grains 42-46.
    for (auto writerGrainIndex = std::uint64_t{42}; writerGrainIndex <= std::uint64_t{46}; ++writerGrainIndex)
    {
        REQUIRE(mxlFlowWriterOpenGrain(writer, writerGrainIndex, &gInfo, &buffer) == MXL_STATUS_OK);
        REQUIRE(buffer != nullptr);
        std::memcpy(buffer, &writerGrainIndex, sizeof(std::uint64_t));
        gInfo.validSlices = gInfo.totalSlices;
        REQUIRE(mxlFlowWriterCommitGrain(writer, &gInfo) == MXL_STATUS_OK);
    }

    // Jump forward to grain 100, skipping grains 47-99
    auto writerGrainIndex = std::uint64_t{100};
    REQUIRE(mxlFlowWriterOpenGrain(writer, writerGrainIndex, &gInfo, &buffer) == MXL_STATUS_OK);

    // From the moment we open grain 100, the whole ring buffer should be invalidated. The head does not move until grain 100 is committed though, so
    // we have to check grains 46 and earlier.
    for (auto grainIndex = std::max(std::uint64_t{46} - configInfo.discrete.grainCount + 2, std::uint64_t{42}); grainIndex <= std::uint64_t{46};
        ++grainIndex)
    {
        mxlGrainInfo readGrainInfo;
        std::uint8_t* readBuffer = nullptr;

        auto returnCode = mxlFlowReaderGetGrain(reader, grainIndex, 0, &readGrainInfo, &readBuffer);
        if (grainIndex % configInfo.discrete.grainCount == writerGrainIndex % configInfo.discrete.grainCount)
        {
            REQUIRE(returnCode == MXL_ERR_OUT_OF_RANGE_TOO_EARLY);
        }
        else
        {
            REQUIRE(returnCode == MXL_STATUS_OK);
        }
        REQUIRE((readGrainInfo.flags & MXL_GRAIN_FLAG_INVALID) != 0);
    }

    // Commit grain 100 and verify that it is readable.
    std::memcpy(buffer, &writerGrainIndex, sizeof(std::uint64_t));
    gInfo.validSlices = gInfo.totalSlices;
    REQUIRE(mxlFlowWriterCommitGrain(writer, &gInfo) == MXL_STATUS_OK);
    REQUIRE(mxlFlowReaderGetGrain(reader, writerGrainIndex, 0, &gInfo, &buffer) == MXL_STATUS_OK);
    REQUIRE(reinterpret_cast<std::uint64_t*>(buffer)[0] == writerGrainIndex);

    REQUIRE(mxlReleaseFlowReader(instanceReader, reader) == MXL_STATUS_OK);
    REQUIRE(mxlReleaseFlowWriter(instanceWriter, writer) == MXL_STATUS_OK);
    REQUIRE(mxlDestroyInstance(instanceReader) == MXL_STATUS_OK);
    REQUIRE(mxlDestroyInstance(instanceWriter) == MXL_STATUS_OK);
}

// Verify that opening a new grain resets validSlices to zero when the
// underlying ring-buffer slot is reused, while reopening the same
// incomplete grain preserves its existing validSlices value.
TEST_CASE_PERSISTENT_FIXTURE(mxl::tests::mxlDomainFixture, "Flow definitions with a non-positive rate", "[mxl flows]")
{
    auto const opts = "{}";
    auto instance = mxlCreateInstance(domain.string().c_str(), opts);
    REQUIRE(instance != nullptr);

    struct RateCase
    {
        char const* file;
        char const* key;
    };

    for (auto const [file, key] : {
             RateCase{"data/v210_flow.json",  "grain_rate" },
             RateCase{"data/data_flow.json",  "grain_rate" },
             RateCase{"data/audio_flow.json", "sample_rate"}
    })
    {
        auto const flowDef = mxl::tests::readFile(file);
        auto jsonValue = picojson::value{};
        REQUIRE(picojson::parse(jsonValue, flowDef).empty());
        auto const validFlowObj = jsonValue.get<picojson::object>();

        for (auto const [numerator, denominator] : {
                 std::pair{0.0,   1.0 },
                 std::pair{-25.0, 1.0 },
                 std::pair{25.0,  0.0 },
                 std::pair{25.0,  -1.0}
        })
        {
            CAPTURE(file, numerator, denominator);
            auto flowObj = validFlowObj;
            auto& rate = flowObj.find(key)->second.get<picojson::object>();
            rate["numerator"] = picojson::value{numerator};
            rate["denominator"] = picojson::value{denominator};
            auto const invalidRate = picojson::value(flowObj).serialize();

            auto writer = mxlFlowWriter{};
            auto configInfo = mxlFlowConfigInfo{};
            REQUIRE(mxlCreateFlowWriter(instance, invalidRate.c_str(), opts, &writer, &configInfo, nullptr) != MXL_STATUS_OK);
        }
    }

    REQUIRE(mxlDestroyInstance(instance) == MXL_STATUS_OK);
}

TEST_CASE_PERSISTENT_FIXTURE(mxl::tests::mxlDomainFixture, "Video Flow : commit rejects an inconsistent grain header", "[mxl flows]")
{
    auto const opts = "{}";
    auto const flowId = "5fbec3b1-1b0f-417d-9059-8b94a47197ed";
    auto flowDef = mxl::tests::readFile("data/v210_flow.json");

    auto instance = mxlCreateInstance(domain.string().c_str(), opts);
    REQUIRE(instance != nullptr);

    auto writer = mxlFlowWriter{};
    auto configInfo = mxlFlowConfigInfo{};
    REQUIRE(mxlCreateFlowWriter(instance, flowDef.c_str(), opts, &writer, &configInfo, nullptr) == MXL_STATUS_OK);

    auto reader = mxlFlowReader{};
    REQUIRE(mxlCreateFlowReader(instance, flowId, "", &reader) == MXL_STATUS_OK);

    auto const index = std::uint64_t{100};
    auto gInfo = mxlGrainInfo{};
    auto buffer = static_cast<std::uint8_t*>(nullptr);
    REQUIRE(mxlFlowWriterOpenGrain(writer, index, &gInfo, &buffer) == MXL_STATUS_OK);
    auto const validInfo = gInfo;

    // grainSize larger than the mapped payload.
    gInfo.grainSize = validInfo.grainSize + 1U;
    gInfo.validSlices = gInfo.totalSlices;
    REQUIRE(mxlFlowWriterCommitGrain(writer, &gInfo) == MXL_ERR_INVALID_ARG);
    gInfo.grainSize = UINT32_MAX;
    REQUIRE(mxlFlowWriterCommitGrain(writer, &gInfo) == MXL_ERR_INVALID_ARG);

    // validSlices larger than totalSlices.
    gInfo = validInfo;
    gInfo.totalSlices = 0;
    gInfo.validSlices = 8;
    REQUIRE(mxlFlowWriterCommitGrain(writer, &gInfo) == MXL_ERR_INVALID_ARG);
    gInfo = validInfo;
    gInfo.validSlices = UINT16_MAX;
    REQUIRE(mxlFlowWriterCommitGrain(writer, &gInfo) == MXL_ERR_INVALID_ARG);

    // A rejected commit publishes nothing.
    auto readInfo = mxlGrainInfo{};
    auto readBuffer = static_cast<std::uint8_t*>(nullptr);
    REQUIRE(mxlFlowReaderGetGrain(reader, index, 16, &readInfo, &readBuffer) == MXL_ERR_OUT_OF_RANGE_TOO_EARLY);

    // The grain stays open and a valid header can still be committed.
    gInfo = validInfo;
    gInfo.validSlices = gInfo.totalSlices;
    REQUIRE(mxlFlowWriterCommitGrain(writer, &gInfo) == MXL_STATUS_OK);
    REQUIRE(mxlFlowReaderGetGrain(reader, index, 16, &readInfo, &readBuffer) == MXL_STATUS_OK);

    REQUIRE(mxlReleaseFlowReader(instance, reader) == MXL_STATUS_OK);
    REQUIRE(mxlReleaseFlowWriter(instance, writer) == MXL_STATUS_OK);
    REQUIRE(mxlDestroyInstance(instance) == MXL_STATUS_OK);
}

TEST_CASE_PERSISTENT_FIXTURE(mxl::tests::mxlDomainFixture, "Video Flow : reader rejects an inconsistent grain header", "[mxl flows]")
{
    auto const opts = "{}";
    auto const flowId = "5fbec3b1-1b0f-417d-9059-8b94a47197ed";
    auto flowDef = mxl::tests::readFile("data/v210_flow.json");

    auto instance = mxlCreateInstance(domain.string().c_str(), opts);
    REQUIRE(instance != nullptr);

    auto writer = mxlFlowWriter{};
    auto configInfo = mxlFlowConfigInfo{};
    REQUIRE(mxlCreateFlowWriter(instance, flowDef.c_str(), opts, &writer, &configInfo, nullptr) == MXL_STATUS_OK);

    auto reader = mxlFlowReader{};
    REQUIRE(mxlCreateFlowReader(instance, flowId, "", &reader) == MXL_STATUS_OK);

    auto const grainCount = static_cast<std::uint64_t>(configInfo.discrete.grainCount);

    // Commit a valid grain, then overwrite its header in the grain file. This is what a process with write access to the
    // flow files can do without going through the SDK.
    auto commitAndCorrupt = [&](std::uint64_t index, auto&& corrupt)
    {
        auto gInfo = mxlGrainInfo{};
        auto buffer = static_cast<std::uint8_t*>(nullptr);
        REQUIRE(mxlFlowWriterOpenGrain(writer, index, &gInfo, &buffer) == MXL_STATUS_OK);
        gInfo.validSlices = gInfo.totalSlices;
        REQUIRE(mxlFlowWriterCommitGrain(writer, &gInfo) == MXL_STATUS_OK);

        corrupt(gInfo);
        auto const grainPath = domain / (std::string{flowId} + ".mxl-flow") / "grains" / ("data." + std::to_string(index % grainCount));
        auto file = std::fstream{grainPath, std::ios::in | std::ios::out | std::ios::binary};
        REQUIRE(file.is_open());
        file.write(reinterpret_cast<char const*>(&gInfo), sizeof gInfo);
        file.close();

        auto readInfo = mxlGrainInfo{};
        auto readBuffer = static_cast<std::uint8_t*>(nullptr);
        return mxlFlowReaderGetGrain(reader, index, 16, &readInfo, &readBuffer);
    };

    auto index = std::uint64_t{100};

    // An unchanged header is returned.
    REQUIRE(commitAndCorrupt(index++, [](mxlGrainInfo&) {}) == MXL_STATUS_OK);

    // grainSize larger than the mapped payload.
    REQUIRE(commitAndCorrupt(index++, [](mxlGrainInfo& info) { info.grainSize += 1U; }) == MXL_ERR_INVALID_STATE);
    REQUIRE(commitAndCorrupt(index++, [](mxlGrainInfo& info) { info.grainSize = UINT32_MAX; }) == MXL_ERR_INVALID_STATE);

    // validSlices larger than totalSlices.
    REQUIRE(commitAndCorrupt(index++,
                [](mxlGrainInfo& info)
                {
                    info.totalSlices = 0;
                    info.validSlices = 8;
                }) == MXL_ERR_INVALID_STATE);
    REQUIRE(commitAndCorrupt(index++, [](mxlGrainInfo& info) { info.validSlices = UINT16_MAX; }) == MXL_ERR_INVALID_STATE);

    REQUIRE(mxlReleaseFlowReader(instance, reader) == MXL_STATUS_OK);
    REQUIRE(mxlReleaseFlowWriter(instance, writer) == MXL_STATUS_OK);
    REQUIRE(mxlDestroyInstance(instance) == MXL_STATUS_OK);
}

TEST_CASE_PERSISTENT_FIXTURE(mxl::tests::mxlDomainFixture, "Video Flow : validSlices on grain open", "[mxl flows]")
{
    auto const opts = "{}";
    auto flowDef = mxl::tests::readFile("data/v210_flow.json");

    auto instance = mxlCreateInstance(domain.string().c_str(), opts);
    REQUIRE(instance != nullptr);

    auto writer = mxlFlowWriter{};
    auto configInfo = mxlFlowConfigInfo{};
    auto flowWasCreated = false;
    REQUIRE(mxlCreateFlowWriter(instance, flowDef.c_str(), opts, &writer, &configInfo, &flowWasCreated) == MXL_STATUS_OK);
    REQUIRE(flowWasCreated);

    auto const grainCount = static_cast<std::uint64_t>(configInfo.discrete.grainCount);
    REQUIRE(grainCount > 1U);

    auto const firstSlotIndex = std::uint64_t{100};
    auto const nextSlotIndex = firstSlotIndex + 1U;
    auto const reusedSlotIndex = firstSlotIndex + grainCount;

    auto gInfo = mxlGrainInfo{};
    auto buffer = static_cast<std::uint8_t*>(nullptr);

    // A freshly created grain starts with zero valid slices.
    REQUIRE(mxlFlowWriterOpenGrain(writer, firstSlotIndex, &gInfo, &buffer) == MXL_STATUS_OK);
    REQUIRE(gInfo.index == firstSlotIndex);
    REQUIRE(gInfo.validSlices == 0);

    auto const partialValidSlices = std::uint16_t{3};
    REQUIRE(partialValidSlices < gInfo.totalSlices);

    gInfo.validSlices = partialValidSlices;
    REQUIRE(mxlFlowWriterCommitGrain(writer, &gInfo) == MXL_STATUS_OK);

    // Reopening the same incomplete grain preserves progress.
    auto reopenedInfo = mxlGrainInfo{};
    auto reopenedBuffer = static_cast<std::uint8_t*>(nullptr);

    REQUIRE(mxlFlowWriterOpenGrain(writer, firstSlotIndex, &reopenedInfo, &reopenedBuffer) == MXL_STATUS_OK);
    REQUIRE(reopenedInfo.index == firstSlotIndex);
    REQUIRE(reopenedBuffer == buffer);
    REQUIRE(reopenedInfo.validSlices == partialValidSlices);

    // Complete the grain.
    reopenedInfo.validSlices = reopenedInfo.totalSlices;
    REQUIRE(mxlFlowWriterCommitGrain(writer, &reopenedInfo) == MXL_STATUS_OK);

    // A new grain starts with zero valid slices after the previous grain is complete.
    auto nextInfo = mxlGrainInfo{};
    auto nextBuffer = static_cast<std::uint8_t*>(nullptr);

    REQUIRE(mxlFlowWriterOpenGrain(writer, nextSlotIndex, &nextInfo, &nextBuffer) == MXL_STATUS_OK);
    REQUIRE(nextInfo.index == nextSlotIndex);
    REQUIRE(nextInfo.validSlices == 0);

    nextInfo.validSlices = nextInfo.totalSlices;
    REQUIRE(mxlFlowWriterCommitGrain(writer, &nextInfo) == MXL_STATUS_OK);

    // A new grain reusing the same physical ring slot starts with
    // zero valid slices rather than inheriting the previous grain's state.
    auto reusedInfo = mxlGrainInfo{};
    auto reusedBuffer = static_cast<std::uint8_t*>(nullptr);

    REQUIRE(mxlFlowWriterOpenGrain(writer, reusedSlotIndex, &reusedInfo, &reusedBuffer) == MXL_STATUS_OK);
    REQUIRE(reusedInfo.index == reusedSlotIndex);
    REQUIRE(reusedBuffer == buffer);
    REQUIRE(reusedInfo.validSlices == 0);

    REQUIRE(mxlReleaseFlowWriter(instance, writer) == MXL_STATUS_OK);
    REQUIRE(mxlDestroyInstance(instance) == MXL_STATUS_OK);
}

TEST_CASE_PERSISTENT_FIXTURE(mxl::tests::mxlDomainFixture, "Video Flow : Reopen an incomplete grain after a jump of a full ring", "[mxl flows]")
{
    auto const opts = "{}";
    auto flowDef = mxl::tests::readFile("data/v210_flow.json");

    auto instance = mxlCreateInstance(domain.string().c_str(), opts);
    REQUIRE(instance != nullptr);

    auto writer = mxlFlowWriter{};
    auto configInfo = mxlFlowConfigInfo{};
    auto flowWasCreated = false;
    REQUIRE(mxlCreateFlowWriter(instance, flowDef.c_str(), opts, &writer, &configInfo, &flowWasCreated) == MXL_STATUS_OK);
    REQUIRE(flowWasCreated);

    auto const grainCount = static_cast<std::uint64_t>(configInfo.discrete.grainCount);

    auto gInfo = mxlGrainInfo{};
    auto buffer = static_cast<std::uint8_t*>(nullptr);

    auto lastCompleteIndex = std::uint64_t{100};
    REQUIRE(mxlFlowWriterOpenGrain(writer, lastCompleteIndex, &gInfo, &buffer) == MXL_STATUS_OK);
    gInfo.validSlices = gInfo.totalSlices;
    REQUIRE(mxlFlowWriterCommitGrain(writer, &gInfo) == MXL_STATUS_OK);

    // When grainCount or more grains are skipped, the ring buffer entry of the first skipped grain is the entry of the grain being written.
    for (auto const skippedCount : {grainCount, (3U * grainCount) + 2U})
    {
        CAPTURE(skippedCount);
        auto const grainIndex = lastCompleteIndex + skippedCount + 1U;

        REQUIRE(mxlFlowWriterOpenGrain(writer, grainIndex, &gInfo, &buffer) == MXL_STATUS_OK);
        REQUIRE(gInfo.index == grainIndex);
        REQUIRE(gInfo.validSlices == 0);

        auto const partialValidSlices = std::uint16_t{3};
        REQUIRE(partialValidSlices < gInfo.totalSlices);
        gInfo.validSlices = partialValidSlices;
        REQUIRE(mxlFlowWriterCommitGrain(writer, &gInfo) == MXL_STATUS_OK);

        // The grain is incomplete, so the last complete grain is still the one before the jump. Reopening the grain keeps its progress.
        auto reopenedInfo = mxlGrainInfo{};
        auto reopenedBuffer = static_cast<std::uint8_t*>(nullptr);
        REQUIRE(mxlFlowWriterOpenGrain(writer, grainIndex, &reopenedInfo, &reopenedBuffer) == MXL_STATUS_OK);
        REQUIRE(reopenedInfo.index == grainIndex);
        REQUIRE(reopenedBuffer == buffer);
        REQUIRE(reopenedInfo.validSlices == partialValidSlices);
        REQUIRE((reopenedInfo.flags & MXL_GRAIN_FLAG_INVALID) == 0);

        reopenedInfo.validSlices = reopenedInfo.totalSlices;
        REQUIRE(mxlFlowWriterCommitGrain(writer, &reopenedInfo) == MXL_STATUS_OK);
        lastCompleteIndex = grainIndex;
    }

    REQUIRE(mxlReleaseFlowWriter(instance, writer) == MXL_STATUS_OK);
    REQUIRE(mxlDestroyInstance(instance) == MXL_STATUS_OK);
}
