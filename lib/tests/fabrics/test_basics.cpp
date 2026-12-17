// SPDX-FileCopyrightText: 2026 Contributors to the Media eXchange Layer project.
//
// SPDX-License-Identifier: Apache-2.0

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <algorithm>
#include <array>
#include <random>
#include <string>
#include <thread>
#include <vector>
#include <uuid.h>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <picojson/wrapper.h>
#include <rdma/fabric.h>
#include <mxl/fabrics.h>
#include "mxl/flow.h"
#include "mxl/mxl.h"
#include "../Utils.hpp"

#ifdef MXL_FABRICS_OFI
// clang-format off
    #include "TargetInfo.hpp"
// clang-format on
#else
#endif

namespace
{
    constexpr auto POLL_TIMEOUT = std::chrono::seconds(5);
    constexpr auto BLOCKING_WAIT = std::chrono::milliseconds(20);

    template<typename ProgressFn>
    void requireProgressStatus(ProgressFn&& progressFn, char const* actor)
    {
        auto status = progressFn();
        if (status != MXL_STATUS_OK && status != MXL_ERR_NOT_READY)
        {
            FAIL(std::string{"Something went wrong in the "} + actor + ": " + std::to_string(status));
        }
    }

    template<typename StepFn>
    void pollUntilSuccess(StepFn&& stepFn, std::chrono::steady_clock::duration timeout, char const* timeoutMessage)
    {
        auto deadline = std::chrono::steady_clock::now() + timeout;
        do
        {
            if (stepFn())
            {
                return;
            }
        }
        while (std::chrono::steady_clock::now() < deadline);

        FAIL(timeoutMessage);
    }

    template<typename TargetProgressFn, typename InitiatorProgressFn>
    void waitForConnection(TargetProgressFn&& targetProgressFn, InitiatorProgressFn&& initiatorProgressFn)
    {
        pollUntilSuccess(
            [&]()
            {
                targetProgressFn();

                auto status = initiatorProgressFn();
                if (status != MXL_STATUS_OK && status != MXL_ERR_NOT_READY)
                {
                    FAIL("Something went wrong in the initiator: " + std::to_string(status));
                }

                return status == MXL_STATUS_OK;
            },
            POLL_TIMEOUT,
            "Failed to connect in 5 seconds");
    }

    template<typename Targets, typename TargetProgressFn, typename InitiatorProgressFn>
    void waitForAllConnections(Targets const& targets, TargetProgressFn&& targetProgressFn, InitiatorProgressFn&& initiatorProgressFn)
    {
        waitForConnection(
            [&]()
            {
                for (auto& target : targets)
                {
                    targetProgressFn(target);
                }
            },
            std::forward<InitiatorProgressFn>(initiatorProgressFn));
    }

    template<typename TargetProgressFn, typename InitiatorProgressFn, typename TransferFn>
    void waitForTransferStart(TargetProgressFn&& targetProgressFn, InitiatorProgressFn&& initiatorProgressFn, TransferFn&& transferFn)
    {
        pollUntilSuccess(
            [&]()
            {
                targetProgressFn();
                initiatorProgressFn();
                return transferFn() == MXL_STATUS_OK;
            },
            POLL_TIMEOUT,
            "Failed to start transfer in 5 seconds");
    }

    template<typename Targets, typename TargetProgressFn, typename InitiatorProgressFn, typename TransferFn>
    void waitForAllTransfersStart(Targets const& targets, TargetProgressFn&& targetProgressFn, InitiatorProgressFn&& initiatorProgressFn,
        TransferFn&& transferFn)
    {
        waitForTransferStart(
            [&]()
            {
                for (auto& target : targets)
                {
                    targetProgressFn(target);
                }
            },
            std::forward<InitiatorProgressFn>(initiatorProgressFn),
            std::forward<TransferFn>(transferFn));
    }

    template<typename InitiatorProgressFn, typename CompletionFn>
    void waitForTransferCompletion(InitiatorProgressFn&& initiatorProgressFn, CompletionFn&& completionFn)
    {
        pollUntilSuccess(
            [&]()
            {
                initiatorProgressFn();

                auto status = completionFn();
                if (status == MXL_ERR_INTERRUPTED)
                {
                    FAIL("Peer disconnected before the transfer completed");
                }

                return status == MXL_STATUS_OK;
            },
            POLL_TIMEOUT,
            "Transfer did not complete in 5 seconds");
    }

    template<typename Targets, typename InitiatorProgressFn, typename CompletionFn>
    void waitForAllTransfersCompletion(Targets const& targets, InitiatorProgressFn&& initiatorProgressFn, CompletionFn&& completionFn)
    {
        auto transfer_complete = std::vector<bool>(targets.size(), false);

        pollUntilSuccess(
            [&]()
            {
                initiatorProgressFn();

                for (size_t i = 0; i < targets.size(); i++)
                {
                    auto status = completionFn(targets[i]);
                    if (status == MXL_ERR_INTERRUPTED)
                    {
                        FAIL("Peer disconnected before the transfer completed");
                    }
                    if (status == MXL_STATUS_OK)
                    {
                        transfer_complete[i] = true;
                    }
                }

                return std::ranges::all_of(transfer_complete, [](bool v) { return v; });
            },
            POLL_TIMEOUT,
            "Transfer did not complete in 5 seconds");
    }

    mxlFabricsInterfaceConfig shmInterface(char const* node, char const* service = "test")
    {
        return mxlFabricsInterfaceConfig{
            .version = MXL_FABRICS_API_VERSION,
            .provider = MXL_FABRICS_PROVIDER_SHM,
            .caps =
                {
                       .version = MXL_FABRICS_API_VERSION,
                       .flags = MXL_FABRICS_IFACE_CAP_REMOTE_WRITE,
                       .maxMessageSize = 0,
                       },
            .address = {.node = node,                                  .service = service                                                                  },
            .attr = nullptr
        };
    }

    // Write a pattern that depends on the channel, the byte and the head index into an opened slice.
    void fillSamples(mxlMutableWrappedMultiBufferSlice const& slice, std::uint64_t head)
    {
        for (auto channel = std::size_t{0}; channel < slice.count; ++channel)
        {
            auto byteIndex = std::size_t{0};
            for (auto const& fragment : slice.base.fragments)
            {
                auto* begin = static_cast<std::uint8_t*>(fragment.pointer) + (slice.stride * channel);
                for (auto i = std::size_t{0}; i < fragment.size; ++i, ++byteIndex)
                {
                    begin[i] = static_cast<std::uint8_t>((channel * 37U) + (byteIndex * 7U) + head);
                }
            }
        }
    }

    // Gather the bytes of one channel from a slice, in sample order.
    std::vector<std::uint8_t> channelBytes(mxlWrappedMultiBufferSlice const& slice, std::size_t channel)
    {
        auto bytes = std::vector<std::uint8_t>{};
        for (auto const& fragment : slice.base.fragments)
        {
            auto const* begin = static_cast<std::uint8_t const*>(fragment.pointer) + (slice.stride * channel);
            bytes.insert(bytes.end(), begin, begin + fragment.size);
        }
        return bytes;
    }
}

TEST_CASE("Fabrics basic creation/destroy", "[fabrics][basics]")
{
    auto instance = mxlCreateInstance("/dev/shm/", "");

    mxlFabricsInstance fabrics;
    SECTION("instance creation/destruction")
    {
        REQUIRE(mxlFabricsCreateInstance(instance, nullptr, &fabrics) == MXL_STATUS_OK);

        SECTION("target creation/destruction")
        {
            mxlFabricsTarget target;
            REQUIRE(mxlFabricsCreateTarget(fabrics, &target) == MXL_STATUS_OK);
            REQUIRE(mxlFabricsDestroyTarget(fabrics, target) == MXL_STATUS_OK);
        }

        SECTION("initiator creation/destruction")
        {
            mxlFabricsInitiator initiator;
            REQUIRE(mxlFabricsCreateInitiator(fabrics, &initiator) == MXL_STATUS_OK);
            REQUIRE(mxlFabricsDestroyInitiator(fabrics, initiator) == MXL_STATUS_OK);
        }

        REQUIRE(mxlFabricsDestroyInstance(fabrics) == MXL_STATUS_OK);
    }
}

TEST_CASE_PERSISTENT_FIXTURE(mxl::tests::mxlDomainFixture, "Fabrics connection oriented activation tests", "[fabrics][connected][activation]")
{
    auto instance = mxlCreateInstance(domain.c_str(), "");

    auto flowDef = mxl::tests::readFile("../data/v210_flow.json");
    auto const flowId = "5fbec3b1-1b0f-417d-9059-8b94a47197ed";

    // A flow writer and reader provide the memory regions for the target and initiator respectively.
    mxlFlowWriter writer;
    REQUIRE(mxlCreateFlowWriter(instance, flowDef.c_str(), nullptr, &writer, nullptr, nullptr) == MXL_STATUS_OK);

    mxlFlowReader reader;
    REQUIRE(mxlCreateFlowReader(instance, flowId, "", &reader) == MXL_STATUS_OK);

    mxlFabricsInstance fabrics;
    REQUIRE(mxlFabricsCreateInstance(instance, nullptr, &fabrics) == MXL_STATUS_OK);

    mxlFabricsTarget target;
    REQUIRE(mxlFabricsCreateTarget(fabrics, &target) == MXL_STATUS_OK);

    mxlFabricsInitiator initiator;
    REQUIRE(mxlFabricsCreateInitiator(fabrics, &initiator) == MXL_STATUS_OK);

    SECTION("target/initiator setup")
    {
        auto targetConfig = mxlFabricsTargetConfig{
            .version = MXL_FABRICS_API_VERSION,
            .interface = {.version = MXL_FABRICS_API_VERSION,
                          .provider = MXL_FABRICS_PROVIDER_TCP,
                          .caps =
                    {
                        .version = MXL_FABRICS_API_VERSION,
                        .flags = MXL_FABRICS_IFACE_CAP_BLOCKING_OPERATIONS | MXL_FABRICS_IFACE_CAP_REMOTE_WRITE,
                        .maxMessageSize = 0,
                    }, .address = {.node = "127.0.0.1", .service = nullptr},
                          .attr = nullptr},
            .writer = writer,
        };
        mxlFabricsTargetInfo targetInfo;
        REQUIRE(mxlFabricsTargetSetup(target, &targetConfig, nullptr, &targetInfo) == MXL_STATUS_OK);

        auto initiatorConfig = mxlFabricsInitiatorConfig{
            .version = MXL_FABRICS_API_VERSION,
            .interface = {.version = MXL_FABRICS_API_VERSION,
                          .provider = MXL_FABRICS_PROVIDER_TCP,
                          .caps =
                    {
                        .version = MXL_FABRICS_API_VERSION,
                        .flags = MXL_FABRICS_IFACE_CAP_BLOCKING_OPERATIONS | MXL_FABRICS_IFACE_CAP_REMOTE_WRITE,
                        .maxMessageSize = 0,
                    }, .address = {.node = "127.0.0.1", .service = nullptr},
                          .attr = nullptr},
            .reader = reader,
        };
        REQUIRE(mxlFabricsInitiatorSetup(initiator, &initiatorConfig, nullptr) == MXL_STATUS_OK);

        SECTION("initiator add/remove target")
        {
            REQUIRE(mxlFabricsInitiatorAddTarget(initiator, targetInfo) == MXL_STATUS_OK);

            SECTION("non-blocking")
            {
                std::uint64_t dummyIndex;
                waitForConnection([&]() { mxlFabricsTargetReadGrainNonBlocking(target, &dummyIndex); },
                    [&]() { return mxlFabricsInitiatorMakeProgressNonBlocking(initiator); });
            }

            SECTION("blocking")
            {
                std::uint64_t dummyIndex;
                waitForConnection([&]() { mxlFabricsTargetReadGrain(target, BLOCKING_WAIT.count(), &dummyIndex); },
                    [&]() { return mxlFabricsInitiatorMakeProgressBlocking(initiator, BLOCKING_WAIT.count()); });
            }

            REQUIRE(mxlFabricsInitiatorRemoveTarget(initiator, targetInfo) == MXL_STATUS_OK);
        }

        // Regression test for dmf-mxl/mxl#844. The target info has no explicit service, so the target listens on a
        // port chosen by the provider. After the first initiator disconnects, a second initiator must still be able
        // to connect with the same target info.
        SECTION("new initiator connects with the same target info after a disconnect")
        {
            std::uint64_t dummyIndex;

            REQUIRE(mxlFabricsInitiatorAddTarget(initiator, targetInfo) == MXL_STATUS_OK);
            waitForConnection([&]() { mxlFabricsTargetReadGrainNonBlocking(target, &dummyIndex); },
                [&]() { return mxlFabricsInitiatorMakeProgressNonBlocking(initiator); });

            // Destroying the initiator closes the connection.
            REQUIRE(mxlFabricsDestroyInitiator(fabrics, initiator) == MXL_STATUS_OK);
            initiator = nullptr;

            // Let the target process the shutdown event and go back to waiting for a connection request. A request
            // that arrives before that is rejected, and the initiator only retries after 5 seconds.
            auto const deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
            while (std::chrono::steady_clock::now() < deadline)
            {
                mxlFabricsTargetReadGrainNonBlocking(target, &dummyIndex);
            }

            REQUIRE(mxlFabricsCreateInitiator(fabrics, &initiator) == MXL_STATUS_OK);
            REQUIRE(mxlFabricsInitiatorSetup(initiator, &initiatorConfig, nullptr) == MXL_STATUS_OK);
            REQUIRE(mxlFabricsInitiatorAddTarget(initiator, targetInfo) == MXL_STATUS_OK);
            waitForConnection([&]() { mxlFabricsTargetReadGrainNonBlocking(target, &dummyIndex); },
                [&]() { return mxlFabricsInitiatorMakeProgressNonBlocking(initiator); });

            REQUIRE(mxlFabricsInitiatorRemoveTarget(initiator, targetInfo) == MXL_STATUS_OK);
        }

        REQUIRE(mxlFabricsFreeTargetInfo(targetInfo) == MXL_STATUS_OK);
    }

    REQUIRE(mxlFabricsDestroyInitiator(fabrics, initiator) == MXL_STATUS_OK);
    REQUIRE(mxlFabricsDestroyTarget(fabrics, target) == MXL_STATUS_OK);
    REQUIRE(mxlFabricsDestroyInstance(fabrics) == MXL_STATUS_OK);
    REQUIRE(mxlReleaseFlowReader(instance, reader) == MXL_STATUS_OK);
    REQUIRE(mxlReleaseFlowWriter(instance, writer) == MXL_STATUS_OK);
    REQUIRE(mxlDestroyInstance(instance) == MXL_STATUS_OK);
}

TEST_CASE_PERSISTENT_FIXTURE(mxl::tests::mxlDomainFixture, "Fabrics connection oriented remove target with transfers in flight",
    "[fabrics][connected][shutdown]")
{
    auto instance = mxlCreateInstance(domain.c_str(), "");

    auto flowDef = mxl::tests::readFile("../data/v210_flow.json");
    auto const flowId = "5fbec3b1-1b0f-417d-9059-8b94a47197ed";

    mxlFlowWriter writer = nullptr;
    REQUIRE(mxlCreateFlowWriter(instance, flowDef.c_str(), nullptr, &writer, nullptr, nullptr) == MXL_STATUS_OK);

    mxlFlowReader reader = nullptr;
    REQUIRE(mxlCreateFlowReader(instance, flowId, "", &reader) == MXL_STATUS_OK);

    mxlFabricsInstance fabrics = nullptr;
    REQUIRE(mxlFabricsCreateInstance(instance, nullptr, &fabrics) == MXL_STATUS_OK);

    mxlFabricsTarget target = nullptr;
    REQUIRE(mxlFabricsCreateTarget(fabrics, &target) == MXL_STATUS_OK);

    mxlFabricsInitiator initiator = nullptr;
    REQUIRE(mxlFabricsCreateInitiator(fabrics, &initiator) == MXL_STATUS_OK);

    // clang-format off
    auto const interfaceConfig = mxlFabricsInterfaceConfig{
        .version = MXL_FABRICS_API_VERSION,
        .provider = MXL_FABRICS_PROVIDER_TCP,
        .caps = {
            .version = MXL_FABRICS_API_VERSION,
            .flags = MXL_FABRICS_IFACE_CAP_BLOCKING_OPERATIONS | MXL_FABRICS_IFACE_CAP_REMOTE_WRITE,
            .maxMessageSize = 0,
        },
        .address = {
            .node = "127.0.0.1",
            .service = nullptr,
        },
        .attr = nullptr,
    };
    // clang-format on

    auto const targetConfig = mxlFabricsTargetConfig{.version = MXL_FABRICS_API_VERSION, .interface = interfaceConfig, .writer = writer};
    mxlFabricsTargetInfo targetInfo = nullptr;
    REQUIRE(mxlFabricsTargetSetup(target, &targetConfig, nullptr, &targetInfo) == MXL_STATUS_OK);

    auto const initiatorConfig = mxlFabricsInitiatorConfig{.version = MXL_FABRICS_API_VERSION, .interface = interfaceConfig, .reader = reader};
    REQUIRE(mxlFabricsInitiatorSetup(initiator, &initiatorConfig, nullptr) == MXL_STATUS_OK);
    REQUIRE(mxlFabricsInitiatorAddTarget(initiator, targetInfo) == MXL_STATUS_OK);

    auto dummyIndex = std::uint64_t{0};
    waitForConnection([&]() { mxlFabricsTargetReadGrainNonBlocking(target, &dummyIndex); },
        [&]() { return mxlFabricsInitiatorMakeProgressNonBlocking(initiator); });

    // Queue several writes and remove the target before their completions were read.
    for (auto grainIndex = std::uint64_t{0}; grainIndex < 4; ++grainIndex)
    {
        REQUIRE(mxlFabricsInitiatorTransferGrain(initiator, grainIndex, 0, 1) == MXL_STATUS_OK);
    }
    REQUIRE(mxlFabricsInitiatorRemoveTarget(initiator, targetInfo) == MXL_STATUS_OK);

    auto const start = std::chrono::steady_clock::now();
    pollUntilSuccess(
        [&]()
        {
            mxlFabricsTargetReadGrainNonBlocking(target, &dummyIndex);

            auto const status = mxlFabricsInitiatorMakeProgressNonBlocking(initiator);
            if ((status != MXL_STATUS_OK) && (status != MXL_ERR_NOT_READY))
            {
                FAIL("Something went wrong in the initiator: " + std::to_string(status));
            }

            return status == MXL_STATUS_OK;
        },
        POLL_TIMEOUT,
        "Initiator did not finish the shutdown in 5 seconds");
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(1));

    REQUIRE(mxlFabricsFreeTargetInfo(targetInfo) == MXL_STATUS_OK);
    REQUIRE(mxlFabricsDestroyInitiator(fabrics, initiator) == MXL_STATUS_OK);
    REQUIRE(mxlFabricsDestroyTarget(fabrics, target) == MXL_STATUS_OK);
    REQUIRE(mxlFabricsDestroyInstance(fabrics) == MXL_STATUS_OK);
    REQUIRE(mxlReleaseFlowReader(instance, reader) == MXL_STATUS_OK);
    REQUIRE(mxlReleaseFlowWriter(instance, writer) == MXL_STATUS_OK);
    REQUIRE(mxlDestroyInstance(instance) == MXL_STATUS_OK);
}

TEST_CASE_PERSISTENT_FIXTURE(mxl::tests::mxlDomainFixture, "Fabrics connection oriented target reads completions after disconnect",
    "[fabrics][connected][shutdown]")
{
    auto instance = mxlCreateInstance(domain.c_str(), "");

    auto flowDef = mxl::tests::readFile("../data/v210_flow.json");
    auto const flowId = "5fbec3b1-1b0f-417d-9059-8b94a47197ed";

    mxlFlowWriter writer = nullptr;
    REQUIRE(mxlCreateFlowWriter(instance, flowDef.c_str(), nullptr, &writer, nullptr, nullptr) == MXL_STATUS_OK);

    mxlFlowReader reader = nullptr;
    REQUIRE(mxlCreateFlowReader(instance, flowId, "", &reader) == MXL_STATUS_OK);

    mxlFabricsInstance fabrics = nullptr;
    REQUIRE(mxlFabricsCreateInstance(instance, nullptr, &fabrics) == MXL_STATUS_OK);

    mxlFabricsTarget target = nullptr;
    REQUIRE(mxlFabricsCreateTarget(fabrics, &target) == MXL_STATUS_OK);

    mxlFabricsInitiator initiator = nullptr;
    REQUIRE(mxlFabricsCreateInitiator(fabrics, &initiator) == MXL_STATUS_OK);

    // clang-format off
    auto const interfaceConfig = mxlFabricsInterfaceConfig{
        .version = MXL_FABRICS_API_VERSION,
        .provider = MXL_FABRICS_PROVIDER_TCP,
        .caps = {
            .version = MXL_FABRICS_API_VERSION,
            .flags = MXL_FABRICS_IFACE_CAP_BLOCKING_OPERATIONS | MXL_FABRICS_IFACE_CAP_REMOTE_WRITE,
            .maxMessageSize = 0,
        },
        .address = {
            .node = "127.0.0.1",
            .service = nullptr,
        },
        .attr = nullptr,
    };
    // clang-format on

    auto const targetConfig = mxlFabricsTargetConfig{.version = MXL_FABRICS_API_VERSION, .interface = interfaceConfig, .writer = writer};
    mxlFabricsTargetInfo targetInfo = nullptr;
    REQUIRE(mxlFabricsTargetSetup(target, &targetConfig, nullptr, &targetInfo) == MXL_STATUS_OK);

    auto const initiatorConfig = mxlFabricsInitiatorConfig{.version = MXL_FABRICS_API_VERSION, .interface = interfaceConfig, .reader = reader};
    REQUIRE(mxlFabricsInitiatorSetup(initiator, &initiatorConfig, nullptr) == MXL_STATUS_OK);
    REQUIRE(mxlFabricsInitiatorAddTarget(initiator, targetInfo) == MXL_STATUS_OK);

    auto dummyIndex = std::uint64_t{0};
    waitForConnection([&]() { mxlFabricsTargetReadGrainNonBlocking(target, &dummyIndex); },
        [&]() { return mxlFabricsInitiatorMakeProgressNonBlocking(initiator); });

    // One complete transfer puts the target into the connected state.
    waitForTransferStart([&]() { mxlFabricsTargetReadGrainNonBlocking(target, &dummyIndex); },
        [&]() { requireProgressStatus([&]() { return mxlFabricsInitiatorMakeProgressNonBlocking(initiator); }, "initiator"); },
        [&]() { return mxlFabricsInitiatorTransferGrain(initiator, 0, 0, 1); });
    waitForTransferCompletion([&]() { requireProgressStatus([&]() { return mxlFabricsInitiatorMakeProgressNonBlocking(initiator); }, "initiator"); },
        [&]() { return mxlFabricsTargetReadGrainNonBlocking(target, &dummyIndex); });

    constexpr auto grainCount = 3;
    for (auto grainIndex = std::uint64_t{1}; grainIndex <= grainCount; ++grainIndex)
    {
        REQUIRE(mxlFabricsInitiatorTransferGrain(initiator, grainIndex, 0, 1) == MXL_STATUS_OK);
    }
    auto grainsRead = 0;
    pollUntilSuccess(
        [&]()
        {
            if (mxlFabricsInitiatorMakeProgressNonBlocking(initiator) == MXL_STATUS_OK)
            {
                return true;
            }
            if (mxlFabricsTargetReadGrainNonBlocking(target, &dummyIndex) == MXL_STATUS_OK)
            {
                ++grainsRead;
            }
            return false;
        },
        POLL_TIMEOUT,
        "Initiator did not complete the transfers in 5 seconds");
    REQUIRE(grainsRead < grainCount);

    // close the connection and wait until the initiator has finished the shutdown.
    REQUIRE(mxlFabricsInitiatorRemoveTarget(initiator, targetInfo) == MXL_STATUS_OK);
    pollUntilSuccess([&]() { return mxlFabricsInitiatorMakeProgressNonBlocking(initiator) == MXL_STATUS_OK; },
        POLL_TIMEOUT,
        "Initiator did not finish the shutdown in 5 seconds");

    // the target must still report every grain that arrived before the connection was closed.
    pollUntilSuccess(
        [&]()
        {
            if (mxlFabricsTargetReadGrainNonBlocking(target, &dummyIndex) == MXL_STATUS_OK)
            {
                ++grainsRead;
            }
            return grainsRead == grainCount;
        },
        POLL_TIMEOUT,
        "Target did not read all grains in 5 seconds");

    REQUIRE(mxlFabricsFreeTargetInfo(targetInfo) == MXL_STATUS_OK);
    REQUIRE(mxlFabricsDestroyInitiator(fabrics, initiator) == MXL_STATUS_OK);
    REQUIRE(mxlFabricsDestroyTarget(fabrics, target) == MXL_STATUS_OK);
    REQUIRE(mxlFabricsDestroyInstance(fabrics) == MXL_STATUS_OK);
    REQUIRE(mxlReleaseFlowReader(instance, reader) == MXL_STATUS_OK);
    REQUIRE(mxlReleaseFlowWriter(instance, writer) == MXL_STATUS_OK);
    REQUIRE(mxlDestroyInstance(instance) == MXL_STATUS_OK);
}

TEST_CASE_PERSISTENT_FIXTURE(mxl::tests::mxlDomainFixture, "Fabrics connectionless remove target with transfers in flight",
    "[fabrics][connectionless][shutdown]")
{
    auto instance = mxlCreateInstance(domain.c_str(), "");

    auto flowDef = mxl::tests::readFile("../data/v210_flow.json");
    auto const flowId = "5fbec3b1-1b0f-417d-9059-8b94a47197ed";

    mxlFlowWriter writer = nullptr;
    REQUIRE(mxlCreateFlowWriter(instance, flowDef.c_str(), nullptr, &writer, nullptr, nullptr) == MXL_STATUS_OK);

    mxlFlowReader reader = nullptr;
    REQUIRE(mxlCreateFlowReader(instance, flowId, "", &reader) == MXL_STATUS_OK);

    mxlFabricsInstance fabrics = nullptr;
    REQUIRE(mxlFabricsCreateInstance(instance, nullptr, &fabrics) == MXL_STATUS_OK);

    mxlFabricsTarget target = nullptr;
    REQUIRE(mxlFabricsCreateTarget(fabrics, &target) == MXL_STATUS_OK);

    mxlFabricsInitiator initiator = nullptr;
    REQUIRE(mxlFabricsCreateInitiator(fabrics, &initiator) == MXL_STATUS_OK);

    // clang-format off
    auto const targetInterface = mxlFabricsInterfaceConfig{
        .version = MXL_FABRICS_API_VERSION,
        .provider = MXL_FABRICS_PROVIDER_SHM,
        .caps = {
            .version = MXL_FABRICS_API_VERSION,
            .flags = MXL_FABRICS_IFACE_CAP_BLOCKING_OPERATIONS | MXL_FABRICS_IFACE_CAP_REMOTE_WRITE,
            .maxMessageSize = 0,
        },
        .address = {
            .node = "target",
            .service = "remove",
        },
        .attr = nullptr,
    };
    // clang-format on
    auto initiatorInterface = targetInterface;
    initiatorInterface.address = {.node = "initiator", .service = "remove"};

    auto const targetConfig = mxlFabricsTargetConfig{.version = MXL_FABRICS_API_VERSION, .interface = targetInterface, .writer = writer};
    mxlFabricsTargetInfo targetInfo = nullptr;
    REQUIRE(mxlFabricsTargetSetup(target, &targetConfig, nullptr, &targetInfo) == MXL_STATUS_OK);

    auto const initiatorConfig = mxlFabricsInitiatorConfig{.version = MXL_FABRICS_API_VERSION, .interface = initiatorInterface, .reader = reader};
    REQUIRE(mxlFabricsInitiatorSetup(initiator, &initiatorConfig, nullptr) == MXL_STATUS_OK);
    REQUIRE(mxlFabricsInitiatorAddTarget(initiator, targetInfo) == MXL_STATUS_OK);

    auto dummyIndex = std::uint64_t{0};
    waitForConnection([&]() { mxlFabricsTargetReadGrainNonBlocking(target, &dummyIndex); },
        [&]() { return mxlFabricsInitiatorMakeProgressNonBlocking(initiator); });

    // Post a write and remove the target before the initiator has read its completion. The write is posted last in each iteration.
    waitForTransferStart([&]() { mxlFabricsTargetReadGrainNonBlocking(target, &dummyIndex); },
        [&]() { requireProgressStatus([&]() { return mxlFabricsInitiatorMakeProgressNonBlocking(initiator); }, "initiator"); },
        [&]() { return mxlFabricsInitiatorTransferGrain(initiator, 0, 0, 1); });
    auto const removeStart = std::chrono::steady_clock::now();
    REQUIRE(mxlFabricsInitiatorRemoveTarget(initiator, targetInfo) == MXL_STATUS_OK);

    // The removal is complete once the initiator no longer reports pending work.
    pollUntilSuccess(
        [&]()
        {
            mxlFabricsTargetReadGrainNonBlocking(target, &dummyIndex);
            return mxlFabricsInitiatorMakeProgressNonBlocking(initiator) == MXL_STATUS_OK;
        },
        POLL_TIMEOUT,
        "Initiator did not finish removing the target in 5 seconds");

    // The write completes right away on shm, so the removal must not wait for the 2 second removal timeout.
    REQUIRE((std::chrono::steady_clock::now() - removeStart) < std::chrono::seconds(1));

    // The same target can be added again and receives data.
    REQUIRE(mxlFabricsInitiatorAddTarget(initiator, targetInfo) == MXL_STATUS_OK);
    waitForTransferStart([&]() { mxlFabricsTargetReadGrainNonBlocking(target, &dummyIndex); },
        [&]() { requireProgressStatus([&]() { return mxlFabricsInitiatorMakeProgressNonBlocking(initiator); }, "initiator"); },
        [&]() { return mxlFabricsInitiatorTransferGrain(initiator, 1, 0, 1); });
    waitForTransferCompletion([&]() { requireProgressStatus([&]() { return mxlFabricsInitiatorMakeProgressNonBlocking(initiator); }, "initiator"); },
        [&]() { return mxlFabricsTargetReadGrainNonBlocking(target, &dummyIndex); });

    REQUIRE(mxlFabricsFreeTargetInfo(targetInfo) == MXL_STATUS_OK);
    REQUIRE(mxlFabricsDestroyInitiator(fabrics, initiator) == MXL_STATUS_OK);
    REQUIRE(mxlFabricsDestroyTarget(fabrics, target) == MXL_STATUS_OK);
    REQUIRE(mxlFabricsDestroyInstance(fabrics) == MXL_STATUS_OK);
    REQUIRE(mxlReleaseFlowReader(instance, reader) == MXL_STATUS_OK);
    REQUIRE(mxlReleaseFlowWriter(instance, writer) == MXL_STATUS_OK);
    REQUIRE(mxlDestroyInstance(instance) == MXL_STATUS_OK);
}

TEST_CASE_PERSISTENT_FIXTURE(mxl::tests::mxlDomainFixture, "Fabrics connection oriented initiator after the target is gone",
    "[fabrics][connected][shutdown]")
{
    auto instance = mxlCreateInstance(domain.c_str(), "");

    auto flowDef = mxl::tests::readFile("../data/v210_flow.json");
    auto const flowId = "5fbec3b1-1b0f-417d-9059-8b94a47197ed";

    mxlFlowWriter writer = nullptr;
    REQUIRE(mxlCreateFlowWriter(instance, flowDef.c_str(), nullptr, &writer, nullptr, nullptr) == MXL_STATUS_OK);

    mxlFlowReader reader = nullptr;
    REQUIRE(mxlCreateFlowReader(instance, flowId, "", &reader) == MXL_STATUS_OK);

    mxlFabricsInstance fabrics = nullptr;
    REQUIRE(mxlFabricsCreateInstance(instance, nullptr, &fabrics) == MXL_STATUS_OK);

    mxlFabricsInitiator initiator = nullptr;
    REQUIRE(mxlFabricsCreateInitiator(fabrics, &initiator) == MXL_STATUS_OK);

    auto const caps = mxlFabricsInterfaceCaps{
        .version = MXL_FABRICS_API_VERSION,
        .flags = MXL_FABRICS_IFACE_CAP_BLOCKING_OPERATIONS | MXL_FABRICS_IFACE_CAP_REMOTE_WRITE,
        .maxMessageSize = 0,
    };

    auto const targetConfig = mxlFabricsTargetConfig{
        .version = MXL_FABRICS_API_VERSION,
        .interface = {.version = MXL_FABRICS_API_VERSION,
                      .provider = MXL_FABRICS_PROVIDER_TCP,
                      .caps = caps,
                      .address = {.node = "127.0.0.1", .service = "23476"},
                      .attr = nullptr},
        .writer = writer,
    };
    auto const initiatorConfig = mxlFabricsInitiatorConfig{
        .version = MXL_FABRICS_API_VERSION,
        .interface = {.version = MXL_FABRICS_API_VERSION,
                      .provider = MXL_FABRICS_PROVIDER_TCP,
                      .caps = caps,
                      .address = {.node = "127.0.0.1", .service = nullptr},
                      .attr = nullptr},
        .reader = reader,
    };

    mxlFabricsTarget target = nullptr;
    REQUIRE(mxlFabricsCreateTarget(fabrics, &target) == MXL_STATUS_OK);
    mxlFabricsTargetInfo targetInfo = nullptr;
    REQUIRE(mxlFabricsTargetSetup(target, &targetConfig, nullptr, &targetInfo) == MXL_STATUS_OK);

    REQUIRE(mxlFabricsInitiatorSetup(initiator, &initiatorConfig, nullptr) == MXL_STATUS_OK);
    REQUIRE(mxlFabricsInitiatorAddTarget(initiator, targetInfo) == MXL_STATUS_OK);

    auto dummyIndex = std::uint64_t{0};
    waitForConnection([&]() { mxlFabricsTargetReadGrainNonBlocking(target, &dummyIndex); },
        [&]() { return mxlFabricsInitiatorMakeProgressNonBlocking(initiator); });
    waitForTransferStart([&]() { mxlFabricsTargetReadGrainNonBlocking(target, &dummyIndex); },
        [&]() { requireProgressStatus([&]() { return mxlFabricsInitiatorMakeProgressNonBlocking(initiator); }, "initiator"); },
        [&]() { return mxlFabricsInitiatorTransferGrain(initiator, 0, 0, 1); });
    waitForTransferCompletion([&]() { requireProgressStatus([&]() { return mxlFabricsInitiatorMakeProgressNonBlocking(initiator); }, "initiator"); },
        [&]() { return mxlFabricsTargetReadGrainNonBlocking(target, &dummyIndex); });

    // Make progress until all work is done. Any status other than MXL_STATUS_OK and MXL_ERR_NOT_READY fails the test.
    auto const waitForInitiator = [&](char const* timeoutMessage)
    {
        pollUntilSuccess(
            [&]()
            {
                auto const status = mxlFabricsInitiatorMakeProgressNonBlocking(initiator);
                if ((status != MXL_STATUS_OK) && (status != MXL_ERR_NOT_READY))
                {
                    FAIL("Something went wrong in the initiator: " + std::to_string(status));
                }
                return status == MXL_STATUS_OK;
            },
            POLL_TIMEOUT,
            timeoutMessage);
    };

    SECTION("target destroyed first")
    {
        REQUIRE(mxlFabricsDestroyTarget(fabrics, target) == MXL_STATUS_OK);
        target = nullptr;
        waitForInitiator("Initiator did not handle the closed connection in 5 seconds");

        // The target is still added, so that it can be removed.
        REQUIRE(mxlFabricsInitiatorRemoveTarget(initiator, targetInfo) == MXL_STATUS_OK);
        waitForInitiator("Initiator did not finish removing the target in 5 seconds");
    }

    SECTION("last target removed")
    {
        REQUIRE(mxlFabricsInitiatorRemoveTarget(initiator, targetInfo) == MXL_STATUS_OK);
        waitForInitiator("Initiator did not finish removing the target in 5 seconds");

        // Without targets there is nothing to do.
        REQUIRE(mxlFabricsInitiatorMakeProgressNonBlocking(initiator) == MXL_STATUS_OK);
        REQUIRE(mxlFabricsInitiatorMakeProgressBlocking(initiator, BLOCKING_WAIT.count()) == MXL_STATUS_OK);
    }

    SECTION("restarted target is not connected")
    {
        REQUIRE(mxlFabricsDestroyTarget(fabrics, target) == MXL_STATUS_OK);
        target = nullptr;
        waitForInitiator("Initiator did not handle the closed connection in 5 seconds");

        // A new target on the same address has new target info. The initiator must not connect to it with the old target info, also not
        // after the 5 second delay before an idle endpoint connects again.
        mxlFabricsTarget newTarget = nullptr;
        REQUIRE(mxlFabricsCreateTarget(fabrics, &newTarget) == MXL_STATUS_OK);
        mxlFabricsTargetInfo newTargetInfo = nullptr;
        REQUIRE(mxlFabricsTargetSetup(newTarget, &targetConfig, nullptr, &newTargetInfo) == MXL_STATUS_OK);

        auto const deadline = std::chrono::steady_clock::now() + std::chrono::seconds(6);
        while (std::chrono::steady_clock::now() < deadline)
        {
            REQUIRE(mxlFabricsInitiatorTransferGrain(initiator, 0, 0, 1) == MXL_STATUS_OK);
            REQUIRE(mxlFabricsInitiatorMakeProgressNonBlocking(initiator) == MXL_STATUS_OK);
            REQUIRE(mxlFabricsTargetReadGrainNonBlocking(newTarget, &dummyIndex) == MXL_ERR_NOT_READY);
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }

        REQUIRE(mxlFabricsInitiatorRemoveTarget(initiator, targetInfo) == MXL_STATUS_OK);
        REQUIRE(mxlFabricsFreeTargetInfo(newTargetInfo) == MXL_STATUS_OK);
        REQUIRE(mxlFabricsDestroyTarget(fabrics, newTarget) == MXL_STATUS_OK);
    }

    REQUIRE(mxlFabricsFreeTargetInfo(targetInfo) == MXL_STATUS_OK);
    REQUIRE(mxlFabricsDestroyInitiator(fabrics, initiator) == MXL_STATUS_OK);
    if (target != nullptr)
    {
        REQUIRE(mxlFabricsDestroyTarget(fabrics, target) == MXL_STATUS_OK);
    }
    REQUIRE(mxlFabricsDestroyInstance(fabrics) == MXL_STATUS_OK);
    REQUIRE(mxlReleaseFlowReader(instance, reader) == MXL_STATUS_OK);
    REQUIRE(mxlReleaseFlowWriter(instance, writer) == MXL_STATUS_OK);
    REQUIRE(mxlDestroyInstance(instance) == MXL_STATUS_OK);
}

TEST_CASE_PERSISTENT_FIXTURE(mxl::tests::mxlDomainFixture, "Fabrics connectionless activation tests", "[fabrics][connectionless][activation]")
{
    auto instance = mxlCreateInstance(domain.c_str(), "");

    auto flowDef = mxl::tests::readFile("../data/v210_flow.json");
    auto const flowId = "5fbec3b1-1b0f-417d-9059-8b94a47197ed";

    // A flow writer and reader provide the memory regions for the target and initiator respectively.
    mxlFlowWriter writer;
    REQUIRE(mxlCreateFlowWriter(instance, flowDef.c_str(), nullptr, &writer, nullptr, nullptr) == MXL_STATUS_OK);

    mxlFlowReader reader;
    REQUIRE(mxlCreateFlowReader(instance, flowId, "", &reader) == MXL_STATUS_OK);

    mxlFabricsInstance fabrics;
    REQUIRE(mxlFabricsCreateInstance(instance, nullptr, &fabrics) == MXL_STATUS_OK);

    mxlFabricsTarget target;
    REQUIRE(mxlFabricsCreateTarget(fabrics, &target) == MXL_STATUS_OK);

    mxlFabricsInitiator initiator;
    REQUIRE(mxlFabricsCreateInitiator(fabrics, &initiator) == MXL_STATUS_OK);

    auto targetConfig = mxlFabricsTargetConfig{
        .version = MXL_FABRICS_API_VERSION,
        .interface = {.version = MXL_FABRICS_API_VERSION,
                      .provider = MXL_FABRICS_PROVIDER_SHM,
                      .caps =
                {
                    .version = MXL_FABRICS_API_VERSION,
                    .flags = MXL_FABRICS_IFACE_CAP_BLOCKING_OPERATIONS | MXL_FABRICS_IFACE_CAP_REMOTE_WRITE,
                    .maxMessageSize = 0,
                }, .address = {.node = "target", .service = "activation"},
                      .attr = nullptr},
        .writer = writer,
    };
    mxlFabricsTargetInfo targetInfo;
    REQUIRE(mxlFabricsTargetSetup(target, &targetConfig, nullptr, &targetInfo) == MXL_STATUS_OK);

    auto initiatorConfig = mxlFabricsInitiatorConfig{
        .version = MXL_FABRICS_API_VERSION,
        .interface = {.version = MXL_FABRICS_API_VERSION,
                      .provider = MXL_FABRICS_PROVIDER_SHM,
                      .caps =
                {
                    .version = MXL_FABRICS_API_VERSION,
                    .flags = MXL_FABRICS_IFACE_CAP_BLOCKING_OPERATIONS | MXL_FABRICS_IFACE_CAP_REMOTE_WRITE,
                    .maxMessageSize = 0,
                }, .address = {.node = "initiator", .service = "activation"},
                      .attr = nullptr},
        .reader = reader,
    };
    REQUIRE(mxlFabricsInitiatorSetup(initiator, &initiatorConfig, nullptr) == MXL_STATUS_OK);

    SECTION("initiator add/remove target")
    {
        REQUIRE(mxlFabricsInitiatorAddTarget(initiator, targetInfo) == MXL_STATUS_OK);
        REQUIRE(mxlFabricsInitiatorRemoveTarget(initiator, targetInfo) == MXL_STATUS_OK);
    }
    REQUIRE(mxlFabricsInitiatorAddTarget(initiator, targetInfo) == MXL_STATUS_OK);

    SECTION("non-blocking")
    {
        std::uint64_t dummyIndex;
        waitForConnection([&]() { mxlFabricsTargetReadGrainNonBlocking(target, &dummyIndex); },
            [&]() { return mxlFabricsInitiatorMakeProgressNonBlocking(initiator); });
    }

    SECTION("blocking")
    {
        std::uint64_t dummyIndex;
        waitForConnection([&]() { mxlFabricsTargetReadGrain(target, BLOCKING_WAIT.count(), &dummyIndex); },
            [&]() { return mxlFabricsInitiatorMakeProgressBlocking(initiator, BLOCKING_WAIT.count()); });
    }

    REQUIRE(mxlFabricsDestroyInitiator(fabrics, initiator) == MXL_STATUS_OK);
    REQUIRE(mxlFabricsFreeTargetInfo(targetInfo) == MXL_STATUS_OK);
    REQUIRE(mxlFabricsDestroyTarget(fabrics, target) == MXL_STATUS_OK);
    REQUIRE(mxlFabricsDestroyInstance(fabrics) == MXL_STATUS_OK);
    REQUIRE(mxlReleaseFlowReader(instance, reader) == MXL_STATUS_OK);
    REQUIRE(mxlReleaseFlowWriter(instance, writer) == MXL_STATUS_OK);
    REQUIRE(mxlDestroyInstance(instance) == MXL_STATUS_OK);
}

TEST_CASE_PERSISTENT_FIXTURE(mxl::tests::mxlDomainFixture, "Fabrics: Transfer Grain with flows", "[Fabrics][Transfer][Flows][Grain]")
{
    auto instance = mxlCreateInstance(domain.c_str(), "");

    mxlFabricsInstance fabrics;
    REQUIRE(mxlFabricsCreateInstance(instance, nullptr, &fabrics) == MXL_STATUS_OK);

    mxlFabricsTarget target;
    REQUIRE(mxlFabricsCreateTarget(fabrics, &target) == MXL_STATUS_OK);

    mxlFabricsInitiator initiator;
    REQUIRE(mxlFabricsCreateInitiator(fabrics, &initiator) == MXL_STATUS_OK);

    auto flowDef = mxl::tests::readFile("../data/v210_flow.json");
    auto const flowId = "5fbec3b1-1b0f-417d-9059-8b94a47197ed";

    mxlFlowWriter writer;
    REQUIRE(mxlCreateFlowWriter(instance, flowDef.c_str(), nullptr, &writer, nullptr, nullptr) == MXL_STATUS_OK);

    // Initiator
    mxlFlowReader reader;
    REQUIRE(mxlCreateFlowReader(instance, flowId, "", &reader) == MXL_STATUS_OK);

    SECTION("RC")
    {
        // tcp orders writes. Also run the unordered write path, which providers such as EFA use.
        auto const* const initiatorOptions = GENERATE(as<char const*>{}, nullptr, R"({"forceUnorderedWrites": true})");
        auto targetConfig = mxlFabricsTargetConfig{
            .version = MXL_FABRICS_API_VERSION,
            .interface = {.version = MXL_FABRICS_API_VERSION,
                          .provider = MXL_FABRICS_PROVIDER_TCP,
                          .caps =
                    {
                        .version = MXL_FABRICS_API_VERSION,
                        .flags = MXL_FABRICS_IFACE_CAP_BLOCKING_OPERATIONS | MXL_FABRICS_IFACE_CAP_REMOTE_WRITE,
                        .maxMessageSize = 0,
                    }, .address = {.node = "127.0.0.1", .service = nullptr},
                          .attr = nullptr},
            .writer = writer,
        };
        mxlFabricsTargetInfo targetInfo;
        REQUIRE(mxlFabricsTargetSetup(target, &targetConfig, nullptr, &targetInfo) == MXL_STATUS_OK);

        auto initiatorConfig = mxlFabricsInitiatorConfig{
            .version = MXL_FABRICS_API_VERSION,
            .interface = {.version = MXL_FABRICS_API_VERSION,
                          .provider = MXL_FABRICS_PROVIDER_TCP,
                          .caps =
                    {
                        .version = MXL_FABRICS_API_VERSION,
                        .flags = MXL_FABRICS_IFACE_CAP_BLOCKING_OPERATIONS | MXL_FABRICS_IFACE_CAP_REMOTE_WRITE,
                        .maxMessageSize = 0,
                    }, .address = {.node = "127.0.0.1", .service = nullptr},
                          .attr = nullptr},
            .reader = reader,
        };
        REQUIRE(mxlFabricsInitiatorSetup(initiator, &initiatorConfig, initiatorOptions) == MXL_STATUS_OK);
        REQUIRE(mxlFabricsInitiatorAddTarget(initiator, targetInfo) == MXL_STATUS_OK);

        std::uint64_t dummyIndex;
        waitForConnection([&]() { mxlFabricsTargetReadGrainNonBlocking(target, &dummyIndex); },
            [&]() { return mxlFabricsInitiatorMakeProgressNonBlocking(initiator); });

        SECTION("non-blocking")
        {
            waitForTransferStart([&]() { mxlFabricsTargetReadGrainNonBlocking(target, &dummyIndex); },
                [&]() { requireProgressStatus([&]() { return mxlFabricsInitiatorMakeProgressNonBlocking(initiator); }, "initiator"); },
                [&]() { return mxlFabricsInitiatorTransferGrain(initiator, 0, 0, 1); });

            waitForTransferCompletion([&]()
                { requireProgressStatus([&]() { return mxlFabricsInitiatorMakeProgressNonBlocking(initiator); }, "initiator"); },
                [&]() { return mxlFabricsTargetReadGrainNonBlocking(target, &dummyIndex); });
        }

        SECTION("blocking")
        {
            waitForTransferStart([&]() { mxlFabricsTargetReadGrain(target, BLOCKING_WAIT.count(), &dummyIndex); },
                [&]()
                { requireProgressStatus([&]() { return mxlFabricsInitiatorMakeProgressBlocking(initiator, BLOCKING_WAIT.count()); }, "initiator"); },
                [&]() { return mxlFabricsInitiatorTransferGrain(initiator, 0, 0, 1); });

            waitForTransferCompletion([&]()
                { requireProgressStatus([&]() { return mxlFabricsInitiatorMakeProgressBlocking(initiator, BLOCKING_WAIT.count()); }, "initiator"); },
                [&]() { return mxlFabricsTargetReadGrain(target, BLOCKING_WAIT.count(), &dummyIndex); });
        }

        mxlFabricsFreeTargetInfo(targetInfo);
    }

    SECTION("RDM")
    {
        auto targetConfig = mxlFabricsTargetConfig{
            .version = MXL_FABRICS_API_VERSION,
            .interface = {.version = MXL_FABRICS_API_VERSION,
                          .provider = MXL_FABRICS_PROVIDER_SHM,
                          .caps =
                    {
                        .version = MXL_FABRICS_API_VERSION,
                        .flags = MXL_FABRICS_IFACE_CAP_BLOCKING_OPERATIONS | MXL_FABRICS_IFACE_CAP_REMOTE_WRITE,
                        .maxMessageSize = 0,
                    }, .address = {.node = "target", .service = "test"},
                          .attr = nullptr},
            .writer = writer,
        };
        mxlFabricsTargetInfo targetInfo;
        REQUIRE(mxlFabricsTargetSetup(target, &targetConfig, nullptr, &targetInfo) == MXL_STATUS_OK);

        auto initiatorConfig = mxlFabricsInitiatorConfig{
            .version = MXL_FABRICS_API_VERSION,
            .interface = {.version = MXL_FABRICS_API_VERSION,
                          .provider = MXL_FABRICS_PROVIDER_SHM,
                          .caps =
                    {
                        .version = MXL_FABRICS_API_VERSION,
                        .flags = MXL_FABRICS_IFACE_CAP_BLOCKING_OPERATIONS | MXL_FABRICS_IFACE_CAP_REMOTE_WRITE,
                        .maxMessageSize = 0,
                    }, .address = {.node = "initiator", .service = "test"},
                          .attr = nullptr},
            .reader = reader,
        };
        REQUIRE(mxlFabricsInitiatorSetup(initiator, &initiatorConfig, nullptr) == MXL_STATUS_OK);
        REQUIRE(mxlFabricsInitiatorAddTarget(initiator, targetInfo) == MXL_STATUS_OK);

        std::uint64_t dummyIndex;
        waitForConnection([&]() { mxlFabricsTargetReadGrainNonBlocking(target, &dummyIndex); },
            [&]() { return mxlFabricsInitiatorMakeProgressNonBlocking(initiator); });

        SECTION("non-blocking")
        {
            waitForTransferStart([&]() { mxlFabricsTargetReadGrainNonBlocking(target, &dummyIndex); },
                [&]() { requireProgressStatus([&]() { return mxlFabricsInitiatorMakeProgressNonBlocking(initiator); }, "initiator"); },
                [&]() { return mxlFabricsInitiatorTransferGrain(initiator, 0, 0, 1); });

            waitForTransferCompletion([&]()
                { requireProgressStatus([&]() { return mxlFabricsInitiatorMakeProgressNonBlocking(initiator); }, "initiator"); },
                [&]() { return mxlFabricsTargetReadGrainNonBlocking(target, &dummyIndex); });
        }

        SECTION("blocking")
        {
            waitForTransferStart([&]() { mxlFabricsTargetReadGrain(target, BLOCKING_WAIT.count(), &dummyIndex); },
                [&]()
                { requireProgressStatus([&]() { return mxlFabricsInitiatorMakeProgressBlocking(initiator, BLOCKING_WAIT.count()); }, "initiator"); },
                [&]() { return mxlFabricsInitiatorTransferGrain(initiator, 0, 0, 1); });

            waitForTransferCompletion([&]()
                { requireProgressStatus([&]() { return mxlFabricsInitiatorMakeProgressBlocking(initiator, BLOCKING_WAIT.count()); }, "initiator"); },
                [&]() { return mxlFabricsTargetReadGrain(target, BLOCKING_WAIT.count(), &dummyIndex); });
        }

        mxlFabricsFreeTargetInfo(targetInfo);
    }

    REQUIRE(mxlReleaseFlowReader(instance, reader) == MXL_STATUS_OK);
    REQUIRE(mxlReleaseFlowWriter(instance, writer) == MXL_STATUS_OK);
    REQUIRE(mxlFabricsDestroyInitiator(fabrics, initiator) == MXL_STATUS_OK);
    REQUIRE(mxlFabricsDestroyTarget(fabrics, target) == MXL_STATUS_OK);
    REQUIRE(mxlFabricsDestroyInstance(fabrics) == MXL_STATUS_OK);
    REQUIRE(mxlDestroyInstance(instance) == MXL_STATUS_OK);
}

TEST_CASE_PERSISTENT_FIXTURE(mxl::tests::mxlDomainFixture, "Fabrics: Transfer Sample with flows", "[Fabrics][Transfer][Flows][Sample]")
{
    auto instance = mxlCreateInstance(domain.c_str(), "");

    mxlFabricsInstance fabrics;
    REQUIRE(mxlFabricsCreateInstance(instance, nullptr, &fabrics) == MXL_STATUS_OK);

    mxlFabricsTarget target;
    REQUIRE(mxlFabricsCreateTarget(fabrics, &target) == MXL_STATUS_OK);

    mxlFabricsInitiator initiator;
    REQUIRE(mxlFabricsCreateInitiator(fabrics, &initiator) == MXL_STATUS_OK);

    auto flowDef = mxl::tests::readFile("../data/audio_flow.json");
    auto const flowId = "b3bb5be7-9fe9-4324-a5bb-4c70e1084449";

    mxlFlowWriter writer;
    REQUIRE(mxlCreateFlowWriter(instance, flowDef.c_str(), nullptr, &writer, nullptr, nullptr) == MXL_STATUS_OK);

    // Initiator
    mxlFlowReader reader;
    REQUIRE(mxlCreateFlowReader(instance, flowId, "", &reader) == MXL_STATUS_OK);

    SECTION("RC")
    {
        // tcp orders writes. Also run the unordered write path, which providers such as EFA use.
        auto const* const initiatorOptions = GENERATE(as<char const*>{}, nullptr, R"({"forceUnorderedWrites": true})");
        auto targetConfig = mxlFabricsTargetConfig{
            .version = MXL_FABRICS_API_VERSION,
            .interface = {.version = MXL_FABRICS_API_VERSION,
                          .provider = MXL_FABRICS_PROVIDER_TCP,
                          .caps =
                    {
                        .version = MXL_FABRICS_API_VERSION,
                        .flags = MXL_FABRICS_IFACE_CAP_BLOCKING_OPERATIONS | MXL_FABRICS_IFACE_CAP_REMOTE_WRITE,
                        .maxMessageSize = 0,
                    }, .address = {.node = "127.0.0.1", .service = nullptr},
                          .attr = nullptr},
            .writer = writer,
        };
        mxlFabricsTargetInfo targetInfo;
        REQUIRE(mxlFabricsTargetSetup(target, &targetConfig, nullptr, &targetInfo) == MXL_STATUS_OK);

        auto initiatorConfig = mxlFabricsInitiatorConfig{
            .version = MXL_FABRICS_API_VERSION,
            .interface = {.version = MXL_FABRICS_API_VERSION,
                          .provider = MXL_FABRICS_PROVIDER_TCP,
                          .caps =
                    {
                        .version = MXL_FABRICS_API_VERSION,
                        .flags = MXL_FABRICS_IFACE_CAP_BLOCKING_OPERATIONS | MXL_FABRICS_IFACE_CAP_REMOTE_WRITE,
                        .maxMessageSize = 0,
                    }, .address = {.node = "127.0.0.1", .service = nullptr},
                          .attr = nullptr},
            .reader = reader,
        };
        REQUIRE(mxlFabricsInitiatorSetup(initiator, &initiatorConfig, initiatorOptions) == MXL_STATUS_OK);
        REQUIRE(mxlFabricsInitiatorAddTarget(initiator, targetInfo) == MXL_STATUS_OK);

        std::uint64_t dummyIndex;
        std::size_t dummyCount;
        waitForConnection([&]() { mxlFabricsTargetReadSamplesNonBlocking(target, &dummyIndex, &dummyCount); },
            [&]() { return mxlFabricsInitiatorMakeProgressNonBlocking(initiator); });

        SECTION("non-blocking")
        {
            waitForTransferStart([&]() { mxlFabricsTargetReadSamplesNonBlocking(target, &dummyIndex, &dummyCount); },
                [&]() { requireProgressStatus([&]() { return mxlFabricsInitiatorMakeProgressNonBlocking(initiator); }, "initiator"); },
                [&]() { return mxlFabricsInitiatorTransferSamples(initiator, 0, 480); });

            waitForTransferCompletion([&]()
                { requireProgressStatus([&]() { return mxlFabricsInitiatorMakeProgressNonBlocking(initiator); }, "initiator"); },
                [&]() { return mxlFabricsTargetReadSamplesNonBlocking(target, &dummyIndex, &dummyCount); });
        }

        SECTION("blocking")
        {
            waitForTransferStart([&]() { mxlFabricsTargetReadSamples(target, BLOCKING_WAIT.count(), &dummyIndex, &dummyCount); },
                [&]()
                { requireProgressStatus([&]() { return mxlFabricsInitiatorMakeProgressBlocking(initiator, BLOCKING_WAIT.count()); }, "initiator"); },
                [&]() { return mxlFabricsInitiatorTransferSamples(initiator, 0, 480); });

            waitForTransferCompletion([&]()
                { requireProgressStatus([&]() { return mxlFabricsInitiatorMakeProgressBlocking(initiator, BLOCKING_WAIT.count()); }, "initiator"); },
                [&]() { return mxlFabricsTargetReadSamples(target, BLOCKING_WAIT.count(), &dummyIndex, &dummyCount); });
        }

        mxlFabricsFreeTargetInfo(targetInfo);
    }

    SECTION("RDM")
    {
        auto targetConfig = mxlFabricsTargetConfig{
            .version = MXL_FABRICS_API_VERSION,
            .interface = {.version = MXL_FABRICS_API_VERSION,
                          .provider = MXL_FABRICS_PROVIDER_SHM,
                          .caps =
                    {
                        .version = MXL_FABRICS_API_VERSION,
                        .flags = MXL_FABRICS_IFACE_CAP_BLOCKING_OPERATIONS | MXL_FABRICS_IFACE_CAP_REMOTE_WRITE,
                        .maxMessageSize = 0,
                    }, .address = {.node = "target", .service = "test"},
                          .attr = nullptr},
            .writer = writer,
        };
        mxlFabricsTargetInfo targetInfo;
        REQUIRE(mxlFabricsTargetSetup(target, &targetConfig, nullptr, &targetInfo) == MXL_STATUS_OK);

        auto initiatorConfig = mxlFabricsInitiatorConfig{
            .version = MXL_FABRICS_API_VERSION,
            .interface = {.version = MXL_FABRICS_API_VERSION,
                          .provider = MXL_FABRICS_PROVIDER_SHM,
                          .caps =
                    {
                        .version = MXL_FABRICS_API_VERSION,
                        .flags = MXL_FABRICS_IFACE_CAP_BLOCKING_OPERATIONS | MXL_FABRICS_IFACE_CAP_REMOTE_WRITE,
                        .maxMessageSize = 0,
                    }, .address = {.node = "initiator", .service = "test"},
                          .attr = nullptr},
            .reader = reader,
        };
        REQUIRE(mxlFabricsInitiatorSetup(initiator, &initiatorConfig, nullptr) == MXL_STATUS_OK);
        REQUIRE(mxlFabricsInitiatorAddTarget(initiator, targetInfo) == MXL_STATUS_OK);

        std::uint64_t dummyIndex;
        std::size_t dummyCount;
        waitForConnection([&]() { mxlFabricsTargetReadSamplesNonBlocking(target, &dummyIndex, &dummyCount); },
            [&]() { return mxlFabricsInitiatorMakeProgressNonBlocking(initiator); });

        SECTION("non-blocking")
        {
            waitForTransferStart([&]() { mxlFabricsTargetReadSamplesNonBlocking(target, &dummyIndex, &dummyCount); },
                [&]() { requireProgressStatus([&]() { return mxlFabricsInitiatorMakeProgressNonBlocking(initiator); }, "initiator"); },
                [&]() { return mxlFabricsInitiatorTransferSamples(initiator, 0, 480); });

            waitForTransferCompletion([&]()
                { requireProgressStatus([&]() { return mxlFabricsInitiatorMakeProgressNonBlocking(initiator); }, "initiator"); },
                [&]() { return mxlFabricsTargetReadSamplesNonBlocking(target, &dummyIndex, &dummyCount); });
        }

        SECTION("blocking")
        {
            waitForTransferStart([&]() { mxlFabricsTargetReadSamples(target, BLOCKING_WAIT.count(), &dummyIndex, &dummyCount); },
                [&]()
                { requireProgressStatus([&]() { return mxlFabricsInitiatorMakeProgressBlocking(initiator, BLOCKING_WAIT.count()); }, "initiator"); },
                [&]() { return mxlFabricsInitiatorTransferSamples(initiator, 0, 480); });

            waitForTransferCompletion([&]()
                { requireProgressStatus([&]() { return mxlFabricsInitiatorMakeProgressBlocking(initiator, BLOCKING_WAIT.count()); }, "initiator"); },
                [&]() { return mxlFabricsTargetReadSamples(target, BLOCKING_WAIT.count(), &dummyIndex, &dummyCount); });
        }

        mxlFabricsFreeTargetInfo(targetInfo);
    }

    REQUIRE(mxlReleaseFlowReader(instance, reader) == MXL_STATUS_OK);
    REQUIRE(mxlReleaseFlowWriter(instance, writer) == MXL_STATUS_OK);
    REQUIRE(mxlFabricsDestroyInitiator(fabrics, initiator) == MXL_STATUS_OK);
    REQUIRE(mxlFabricsDestroyTarget(fabrics, target) == MXL_STATUS_OK);
    REQUIRE(mxlFabricsDestroyInstance(fabrics) == MXL_STATUS_OK);
    REQUIRE(mxlDestroyInstance(instance) == MXL_STATUS_OK);
}

TEST_CASE_PERSISTENT_FIXTURE(mxl::tests::mxlDomainFixture, "Fabrics: Transfer Grain with flows multi target",
    "[Fabrics][Transfer][Flows][Grain][Multi-targets]")
{
    auto flowDef = mxl::tests::readFile("../data/v210_flow.json");
    auto jsonValue = picojson::value{};
    REQUIRE(picojson::parse(jsonValue, flowDef).empty());
    REQUIRE(jsonValue.is<picojson::object>());
    auto root = jsonValue.get<picojson::object>();

    mxlFabricsInstance fabrics;
    auto instance = mxlCreateInstance(domain.c_str(), "");
    REQUIRE(mxlFabricsCreateInstance(instance, nullptr, &fabrics) == MXL_STATUS_OK);

    constexpr auto nbTargets = 2;
    std::array<mxlFabricsTarget, nbTargets> targets;
    std::array<std::string, nbTargets> flowIds;
    std::array<std::string, nbTargets> flowDefs;
    std::array<mxlFlowConfigInfo, nbTargets> configInfo;
    std::array<mxlFlowWriter, nbTargets> writer;
    auto engine = std::mt19937{std::random_device{}()};
    auto uuidGen = uuids::uuid_random_generator{engine};
    for (size_t i = 0; i < nbTargets; i++)
    {
        REQUIRE(mxlFabricsCreateTarget(fabrics, &targets[i]) == MXL_STATUS_OK);
        flowIds[i] = uuids::to_string(uuidGen());
        root.at("id") = picojson::value{flowIds[i]};
        flowDefs[i] = picojson::value{root}.serialize();
        REQUIRE(mxlCreateFlowWriter(instance, flowDefs[i].c_str(), nullptr, &writer[i], &configInfo[i], nullptr) == MXL_STATUS_OK);
    }

    // Initiator
    mxlFlowReader reader;
    REQUIRE(mxlCreateFlowReader(instance, root.at("id").get<std::string>().c_str(), "", &reader) == MXL_STATUS_OK);

    mxlFabricsInitiator initiator;
    REQUIRE(mxlFabricsCreateInitiator(fabrics, &initiator) == MXL_STATUS_OK);

    SECTION("RC")
    {
        // tcp orders writes. Also run the unordered write path, which providers such as EFA use.
        auto const* const initiatorOptions = GENERATE(as<char const*>{}, nullptr, R"({"forceUnorderedWrites": true})");
        auto initiatorConfig = mxlFabricsInitiatorConfig{
            .version = MXL_FABRICS_API_VERSION,
            .interface = {.version = MXL_FABRICS_API_VERSION,
                          .provider = MXL_FABRICS_PROVIDER_TCP,
                          .caps =
                    {
                        .version = MXL_FABRICS_API_VERSION,
                        .flags = MXL_FABRICS_IFACE_CAP_BLOCKING_OPERATIONS | MXL_FABRICS_IFACE_CAP_REMOTE_WRITE,
                        .maxMessageSize = 0,
                    }, .address = {.node = "127.0.0.1", .service = nullptr},
                          .attr = nullptr},
            .reader = reader,
        };

        REQUIRE(mxlFabricsInitiatorSetup(initiator, &initiatorConfig, initiatorOptions) == MXL_STATUS_OK);

        std::array<mxlFabricsTargetConfig, nbTargets> targetConfig;
        std::array<mxlFabricsTargetInfo, nbTargets> targetInfo;
        for (size_t i = 0; i < nbTargets; i++)
        {
            targetConfig[i] = mxlFabricsTargetConfig{
                .version = MXL_FABRICS_API_VERSION,
                .interface = {.version = MXL_FABRICS_API_VERSION,
                              .provider = MXL_FABRICS_PROVIDER_TCP,
                              .caps =
                        {
                            .version = MXL_FABRICS_API_VERSION,
                            .flags = MXL_FABRICS_IFACE_CAP_BLOCKING_OPERATIONS | MXL_FABRICS_IFACE_CAP_REMOTE_WRITE,
                            .maxMessageSize = 0,
                        }, .address = {.node = "127.0.0.1", .service = nullptr},
                              .attr = nullptr},
                .writer = writer[i],
            };
            REQUIRE(mxlFabricsTargetSetup(targets[i], &targetConfig[i], nullptr, &targetInfo[i]) == MXL_STATUS_OK);

            REQUIRE(mxlFabricsInitiatorAddTarget(initiator, targetInfo[i]) == MXL_STATUS_OK);
        }

        std::uint64_t dummyIndex;
        waitForAllConnections(
            targets,
            [&](auto& target) { requireProgressStatus([&]() { return mxlFabricsTargetReadGrainNonBlocking(target, &dummyIndex); }, "target"); },
            [&]() { return mxlFabricsInitiatorMakeProgressNonBlocking(initiator); });

        SECTION("non-blocking")
        {
            waitForAllTransfersStart(
                targets,
                [&](auto& target) { mxlFabricsTargetReadGrainNonBlocking(target, &dummyIndex); },
                [&]() { requireProgressStatus([&]() { return mxlFabricsInitiatorMakeProgressNonBlocking(initiator); }, "initiator"); },
                [&]() { return mxlFabricsInitiatorTransferGrain(initiator, 0, 0, 1); });

            waitForAllTransfersCompletion(
                targets,
                [&]() { requireProgressStatus([&]() { return mxlFabricsInitiatorMakeProgressNonBlocking(initiator); }, "initiator"); },
                [&](auto const& target) { return mxlFabricsTargetReadGrainNonBlocking(target, &dummyIndex); });
        }

        SECTION("blocking")
        {
            waitForAllTransfersStart(
                targets,
                [&](auto& target) { mxlFabricsTargetReadGrain(target, BLOCKING_WAIT.count(), &dummyIndex); },
                [&]()
                { requireProgressStatus([&]() { return mxlFabricsInitiatorMakeProgressBlocking(initiator, BLOCKING_WAIT.count()); }, "initiator"); },
                [&]() { return mxlFabricsInitiatorTransferGrain(initiator, 0, 0, 1); });

            waitForAllTransfersCompletion(
                targets,
                [&]()
                { requireProgressStatus([&]() { return mxlFabricsInitiatorMakeProgressBlocking(initiator, BLOCKING_WAIT.count()); }, "initiator"); },
                [&](auto const& target) { return mxlFabricsTargetReadGrain(target, BLOCKING_WAIT.count(), &dummyIndex); });
        }

        for (size_t i = 0; i < nbTargets; i++)
        {
            mxlFabricsFreeTargetInfo(targetInfo[i]);
        }
    }

    SECTION("RDM")
    {
        auto initiatorConfig = mxlFabricsInitiatorConfig{
            .version = MXL_FABRICS_API_VERSION,
            .interface = {.version = MXL_FABRICS_API_VERSION,
                          .provider = MXL_FABRICS_PROVIDER_SHM,
                          .caps =
                    {
                        .version = MXL_FABRICS_API_VERSION,
                        .flags = MXL_FABRICS_IFACE_CAP_BLOCKING_OPERATIONS | MXL_FABRICS_IFACE_CAP_REMOTE_WRITE,
                        .maxMessageSize = 0,
                    }, .address = {.node = "initiator", .service = "test"},
                          .attr = nullptr},
            .reader = reader,
        };
        REQUIRE(mxlFabricsInitiatorSetup(initiator, &initiatorConfig, nullptr) == MXL_STATUS_OK);

        std::array<mxlFabricsTargetConfig, nbTargets> targetConfig;
        std::array<mxlFabricsTargetInfo, nbTargets> targetInfo;
        for (size_t i = 0; i < nbTargets; i++)
        {
            targetConfig[i] = mxlFabricsTargetConfig{
                .version = MXL_FABRICS_API_VERSION,
                .interface = {.version = MXL_FABRICS_API_VERSION,
                              .provider = MXL_FABRICS_PROVIDER_SHM,
                              .caps =
                        {
                            .version = MXL_FABRICS_API_VERSION,
                            .flags = MXL_FABRICS_IFACE_CAP_BLOCKING_OPERATIONS | MXL_FABRICS_IFACE_CAP_REMOTE_WRITE,
                            .maxMessageSize = 0,
                        }, .address = {.node = "target", .service = "test"},
                              .attr = nullptr},
                .writer = writer[i],
            };
            REQUIRE(mxlFabricsTargetSetup(targets[i], &targetConfig[i], nullptr, &targetInfo[i]) == MXL_STATUS_OK);

            REQUIRE(mxlFabricsInitiatorAddTarget(initiator, targetInfo[i]) == MXL_STATUS_OK);
        }

        std::uint64_t dummyIndex;
        waitForAllConnections(
            targets,
            [&](auto& target) { requireProgressStatus([&]() { return mxlFabricsTargetReadGrainNonBlocking(target, &dummyIndex); }, "target"); },
            [&]() { return mxlFabricsInitiatorMakeProgressNonBlocking(initiator); });

        SECTION("non-blocking")
        {
            waitForAllTransfersStart(
                targets,
                [&](auto& target) { mxlFabricsTargetReadGrainNonBlocking(target, &dummyIndex); },
                [&]() { requireProgressStatus([&]() { return mxlFabricsInitiatorMakeProgressNonBlocking(initiator); }, "initiator"); },
                [&]() { return mxlFabricsInitiatorTransferGrain(initiator, 0, 0, 1); });

            waitForAllTransfersCompletion(
                targets,
                [&]() { requireProgressStatus([&]() { return mxlFabricsInitiatorMakeProgressNonBlocking(initiator); }, "initiator"); },
                [&](auto const& target) { return mxlFabricsTargetReadGrainNonBlocking(target, &dummyIndex); });
        }

        SECTION("blocking")
        {
            waitForAllTransfersStart(
                targets,
                [&](auto& target) { mxlFabricsTargetReadGrain(target, BLOCKING_WAIT.count(), &dummyIndex); },
                [&]()
                { requireProgressStatus([&]() { return mxlFabricsInitiatorMakeProgressBlocking(initiator, BLOCKING_WAIT.count()); }, "initiator"); },
                [&]() { return mxlFabricsInitiatorTransferGrain(initiator, 0, 0, 1); });

            waitForAllTransfersCompletion(
                targets,
                [&]()
                { requireProgressStatus([&]() { return mxlFabricsInitiatorMakeProgressBlocking(initiator, BLOCKING_WAIT.count()); }, "initiator"); },
                [&](auto const& target) { return mxlFabricsTargetReadGrain(target, BLOCKING_WAIT.count(), &dummyIndex); });
        }

        for (size_t i = 0; i < nbTargets; i++)
        {
            mxlFabricsFreeTargetInfo(targetInfo[i]);
        }
    }

    REQUIRE(mxlReleaseFlowReader(instance, reader) == MXL_STATUS_OK);
    REQUIRE(mxlFabricsDestroyInitiator(fabrics, initiator) == MXL_STATUS_OK);
    for (size_t i = 0; i < nbTargets; i++)
    {
        REQUIRE(mxlReleaseFlowWriter(instance, writer[i]) == MXL_STATUS_OK);
        REQUIRE(mxlFabricsDestroyTarget(fabrics, targets[i]) == MXL_STATUS_OK);
    }
    REQUIRE(mxlFabricsDestroyInstance(fabrics) == MXL_STATUS_OK);
    REQUIRE(mxlDestroyInstance(instance) == MXL_STATUS_OK);
}

TEST_CASE_PERSISTENT_FIXTURE(mxl::tests::mxlDomainFixture, "Fabrics: Transfer Samples with flows multi target",
    "[Fabrics][Transfer][Flows][Samples][Multi-targets]")
{
    auto flowDef = mxl::tests::readFile("../data/audio_flow.json");
    auto jsonValue = picojson::value{};
    REQUIRE(picojson::parse(jsonValue, flowDef).empty());
    REQUIRE(jsonValue.is<picojson::object>());
    auto root = jsonValue.get<picojson::object>();

    mxlFabricsInstance fabrics;
    auto instance = mxlCreateInstance(domain.c_str(), "");
    REQUIRE(mxlFabricsCreateInstance(instance, nullptr, &fabrics) == MXL_STATUS_OK);

    constexpr auto nbTargets = 2;
    std::array<mxlFabricsTarget, nbTargets> targets;
    std::array<std::string, nbTargets> flowIds;
    std::array<std::string, nbTargets> flowDefs;
    std::array<mxlFlowConfigInfo, nbTargets> configInfo;
    std::array<mxlFlowWriter, nbTargets> writer;
    auto engine = std::mt19937{std::random_device{}()};
    auto uuidGen = uuids::uuid_random_generator{engine};
    for (size_t i = 0; i < nbTargets; i++)
    {
        REQUIRE(mxlFabricsCreateTarget(fabrics, &targets[i]) == MXL_STATUS_OK);
        flowIds[i] = uuids::to_string(uuidGen());
        root.at("id") = picojson::value{flowIds[i]};
        flowDefs[i] = picojson::value{root}.serialize();
        REQUIRE(mxlCreateFlowWriter(instance, flowDefs[i].c_str(), nullptr, &writer[i], &configInfo[i], nullptr) == MXL_STATUS_OK);
    }

    // Initiator
    mxlFlowReader reader;
    REQUIRE(mxlCreateFlowReader(instance, root.at("id").get<std::string>().c_str(), "", &reader) == MXL_STATUS_OK);

    mxlFabricsInitiator initiator;
    REQUIRE(mxlFabricsCreateInitiator(fabrics, &initiator) == MXL_STATUS_OK);

    SECTION("RC")
    {
        // tcp orders writes. Also run the unordered write path, which providers such as EFA use.
        auto const* const initiatorOptions = GENERATE(as<char const*>{}, nullptr, R"({"forceUnorderedWrites": true})");
        auto initiatorConfig = mxlFabricsInitiatorConfig{
            .version = MXL_FABRICS_API_VERSION,
            .interface = {.version = MXL_FABRICS_API_VERSION,
                          .provider = MXL_FABRICS_PROVIDER_TCP,
                          .caps =
                    {
                        .version = MXL_FABRICS_API_VERSION,
                        .flags = MXL_FABRICS_IFACE_CAP_BLOCKING_OPERATIONS | MXL_FABRICS_IFACE_CAP_REMOTE_WRITE,
                        .maxMessageSize = 0,
                    }, .address = {.node = "127.0.0.1", .service = nullptr},
                          .attr = nullptr},
            .reader = reader,
        };

        REQUIRE(mxlFabricsInitiatorSetup(initiator, &initiatorConfig, initiatorOptions) == MXL_STATUS_OK);

        std::array<mxlFabricsTargetConfig, nbTargets> targetConfig;
        std::array<mxlFabricsTargetInfo, nbTargets> targetInfo;
        for (size_t i = 0; i < nbTargets; i++)
        {
            targetConfig[i] = mxlFabricsTargetConfig{
                .version = MXL_FABRICS_API_VERSION,
                .interface = {.version = MXL_FABRICS_API_VERSION,
                              .provider = MXL_FABRICS_PROVIDER_TCP,
                              .caps =
                        {
                            .version = MXL_FABRICS_API_VERSION,
                            .flags = MXL_FABRICS_IFACE_CAP_BLOCKING_OPERATIONS | MXL_FABRICS_IFACE_CAP_REMOTE_WRITE,
                            .maxMessageSize = 0,
                        }, .address = {.node = "127.0.0.1", .service = nullptr},
                              .attr = nullptr},
                .writer = writer[i],
            };
            REQUIRE(mxlFabricsTargetSetup(targets[i], &targetConfig[i], nullptr, &targetInfo[i]) == MXL_STATUS_OK);

            REQUIRE(mxlFabricsInitiatorAddTarget(initiator, targetInfo[i]) == MXL_STATUS_OK);
        }

        std::uint64_t dummyIndex;
        std::size_t dummyCount;
        waitForAllConnections(
            targets,
            [&](auto& target)
            { requireProgressStatus([&]() { return mxlFabricsTargetReadSamplesNonBlocking(target, &dummyIndex, &dummyCount); }, "target"); },
            [&]() { return mxlFabricsInitiatorMakeProgressNonBlocking(initiator); });

        SECTION("non-blocking")
        {
            waitForAllTransfersStart(
                targets,
                [&](auto& target) { mxlFabricsTargetReadSamplesNonBlocking(target, &dummyIndex, &dummyCount); },
                [&]() { requireProgressStatus([&]() { return mxlFabricsInitiatorMakeProgressNonBlocking(initiator); }, "initiator"); },
                [&]() { return mxlFabricsInitiatorTransferSamples(initiator, 0, 480); });

            waitForAllTransfersCompletion(
                targets,
                [&]() { requireProgressStatus([&]() { return mxlFabricsInitiatorMakeProgressNonBlocking(initiator); }, "initiator"); },
                [&](auto const& target) { return mxlFabricsTargetReadSamplesNonBlocking(target, &dummyIndex, &dummyCount); });
        }

        SECTION("blocking")
        {
            waitForAllTransfersStart(
                targets,
                [&](auto& target) { mxlFabricsTargetReadSamples(target, BLOCKING_WAIT.count(), &dummyIndex, &dummyCount); },
                [&]()
                { requireProgressStatus([&]() { return mxlFabricsInitiatorMakeProgressBlocking(initiator, BLOCKING_WAIT.count()); }, "initiator"); },
                [&]() { return mxlFabricsInitiatorTransferSamples(initiator, 0, 480); });

            waitForAllTransfersCompletion(
                targets,
                [&]()
                { requireProgressStatus([&]() { return mxlFabricsInitiatorMakeProgressBlocking(initiator, BLOCKING_WAIT.count()); }, "initiator"); },
                [&](auto const& target) { return mxlFabricsTargetReadSamples(target, BLOCKING_WAIT.count(), &dummyIndex, &dummyCount); });
        }

        for (size_t i = 0; i < nbTargets; i++)
        {
            mxlFabricsFreeTargetInfo(targetInfo[i]);
        }
    }

    SECTION("RDM")
    {
        auto initiatorConfig = mxlFabricsInitiatorConfig{
            .version = MXL_FABRICS_API_VERSION,
            .interface = {.version = MXL_FABRICS_API_VERSION,
                          .provider = MXL_FABRICS_PROVIDER_SHM,
                          .caps =
                    {
                        .version = MXL_FABRICS_API_VERSION,
                        .flags = MXL_FABRICS_IFACE_CAP_BLOCKING_OPERATIONS | MXL_FABRICS_IFACE_CAP_REMOTE_WRITE,
                        .maxMessageSize = 0,
                    }, .address = {.node = "initiator", .service = "test"},
                          .attr = nullptr},
            .reader = reader,
        };
        REQUIRE(mxlFabricsInitiatorSetup(initiator, &initiatorConfig, nullptr) == MXL_STATUS_OK);

        std::array<mxlFabricsTargetConfig, nbTargets> targetConfig;
        std::array<mxlFabricsTargetInfo, nbTargets> targetInfo;
        for (size_t i = 0; i < nbTargets; i++)
        {
            targetConfig[i] = mxlFabricsTargetConfig{
                .version = MXL_FABRICS_API_VERSION,
                .interface = {.version = MXL_FABRICS_API_VERSION,
                              .provider = MXL_FABRICS_PROVIDER_SHM,
                              .caps =
                        {
                            .version = MXL_FABRICS_API_VERSION,
                            .flags = MXL_FABRICS_IFACE_CAP_BLOCKING_OPERATIONS | MXL_FABRICS_IFACE_CAP_REMOTE_WRITE,
                            .maxMessageSize = 0,
                        }, .address = {.node = "target", .service = "test"},
                              .attr = nullptr},
                .writer = writer[i],
            };
            REQUIRE(mxlFabricsTargetSetup(targets[i], &targetConfig[i], nullptr, &targetInfo[i]) == MXL_STATUS_OK);

            REQUIRE(mxlFabricsInitiatorAddTarget(initiator, targetInfo[i]) == MXL_STATUS_OK);
        }

        std::uint64_t dummyIndex;
        std::size_t dummyCount;
        waitForAllConnections(
            targets,
            [&](auto& target)
            { requireProgressStatus([&]() { return mxlFabricsTargetReadSamplesNonBlocking(target, &dummyIndex, &dummyCount); }, "target"); },
            [&]() { return mxlFabricsInitiatorMakeProgressNonBlocking(initiator); });

        SECTION("non-blocking")
        {
            waitForAllTransfersStart(
                targets,
                [&](auto& target) { mxlFabricsTargetReadSamplesNonBlocking(target, &dummyIndex, &dummyCount); },
                [&]() { requireProgressStatus([&]() { return mxlFabricsInitiatorMakeProgressNonBlocking(initiator); }, "initiator"); },
                [&]() { return mxlFabricsInitiatorTransferSamples(initiator, 0, 480); });

            waitForAllTransfersCompletion(
                targets,
                [&]() { requireProgressStatus([&]() { return mxlFabricsInitiatorMakeProgressNonBlocking(initiator); }, "initiator"); },
                [&](auto const& target) { return mxlFabricsTargetReadSamplesNonBlocking(target, &dummyIndex, &dummyCount); });
        }

        SECTION("blocking")
        {
            waitForAllTransfersStart(
                targets,
                [&](auto& target) { mxlFabricsTargetReadSamples(target, BLOCKING_WAIT.count(), &dummyIndex, &dummyCount); },
                [&]()
                { requireProgressStatus([&]() { return mxlFabricsInitiatorMakeProgressBlocking(initiator, BLOCKING_WAIT.count()); }, "initiator"); },
                [&]() { return mxlFabricsInitiatorTransferSamples(initiator, 0, 480); });

            waitForAllTransfersCompletion(
                targets,
                [&]()
                { requireProgressStatus([&]() { return mxlFabricsInitiatorMakeProgressBlocking(initiator, BLOCKING_WAIT.count()); }, "initiator"); },
                [&](auto const& target) { return mxlFabricsTargetReadSamples(target, BLOCKING_WAIT.count(), &dummyIndex, &dummyCount); });
        }

        for (size_t i = 0; i < nbTargets; i++)
        {
            mxlFabricsFreeTargetInfo(targetInfo[i]);
        }
    }

    REQUIRE(mxlReleaseFlowReader(instance, reader) == MXL_STATUS_OK);
    REQUIRE(mxlFabricsDestroyInitiator(fabrics, initiator) == MXL_STATUS_OK);
    for (size_t i = 0; i < nbTargets; i++)
    {
        REQUIRE(mxlReleaseFlowWriter(instance, writer[i]) == MXL_STATUS_OK);
        REQUIRE(mxlFabricsDestroyTarget(fabrics, targets[i]) == MXL_STATUS_OK);
    }
    REQUIRE(mxlFabricsDestroyInstance(fabrics) == MXL_STATUS_OK);
    REQUIRE(mxlDestroyInstance(instance) == MXL_STATUS_OK);
}

#ifdef MXL_FABRICS_OFI
TEST_CASE_PERSISTENT_FIXTURE(mxl::tests::mxlDomainFixture, "Fabrics: Transfer Samples across the ring wrap keeps the data",
    "[Fabrics][Transfer][Flows][Samples][Wrap]")
{
    // shm does not report FI_ORDER_WAW and has a tx iov_limit of 4. With 8 channels every transfer needs more iovs than that, so the
    // initiator sends it from its staging buffer. The second transfer wraps around the end of the source ring buffer.
    constexpr auto channelCount = 8U;
    constexpr auto batch = std::size_t{64};

    auto flowDef = mxl::tests::readFile("../data/audio_flow.json");
    auto jsonValue = picojson::value{};
    REQUIRE(picojson::parse(jsonValue, flowDef).empty());
    auto root = jsonValue.get<picojson::object>();
    root.at("channel_count") = picojson::value{static_cast<double>(channelCount)};

    auto engine = std::mt19937{std::random_device{}()};
    auto uuidGen = uuids::uuid_random_generator{engine};
    auto const srcFlowId = uuids::to_string(uuidGen());
    auto const dstFlowId = uuids::to_string(uuidGen());
    root.at("id") = picojson::value{srcFlowId};
    auto const srcFlowDef = picojson::value{root}.serialize();
    root.at("id") = picojson::value{dstFlowId};
    auto const dstFlowDef = picojson::value{root}.serialize();

    auto instance = mxlCreateInstance(domain.c_str(), "");
    mxlFabricsInstance fabrics;
    REQUIRE(mxlFabricsCreateInstance(instance, nullptr, &fabrics) == MXL_STATUS_OK);

    mxlFlowWriter srcWriter;
    mxlFlowConfigInfo srcConfig;
    REQUIRE(mxlCreateFlowWriter(instance, srcFlowDef.c_str(), nullptr, &srcWriter, &srcConfig, nullptr) == MXL_STATUS_OK);
    mxlFlowReader srcReader;
    REQUIRE(mxlCreateFlowReader(instance, srcFlowId.c_str(), "", &srcReader) == MXL_STATUS_OK);

    mxlFlowWriter dstWriter;
    REQUIRE(mxlCreateFlowWriter(instance, dstFlowDef.c_str(), nullptr, &dstWriter, nullptr, nullptr) == MXL_STATUS_OK);
    mxlFlowReader dstReader;
    REQUIRE(mxlCreateFlowReader(instance, dstFlowId.c_str(), "", &dstReader) == MXL_STATUS_OK);

    REQUIRE(srcConfig.continuous.channelCount == channelCount);
    auto const bufferLength = std::uint64_t{srcConfig.continuous.bufferLength};
    REQUIRE(bufferLength > 4 * batch);

    mxlFabricsTarget target;
    REQUIRE(mxlFabricsCreateTarget(fabrics, &target) == MXL_STATUS_OK);
    mxlFabricsInitiator initiator;
    REQUIRE(mxlFabricsCreateInitiator(fabrics, &initiator) == MXL_STATUS_OK);

    auto const targetConfig = mxlFabricsTargetConfig{.version = MXL_FABRICS_API_VERSION, .interface = shmInterface("target"), .writer = dstWriter};
    mxlFabricsTargetInfo targetInfo;
    REQUIRE(mxlFabricsTargetSetup(target, &targetConfig, nullptr, &targetInfo) == MXL_STATUS_OK);

    auto const initiatorConfig = mxlFabricsInitiatorConfig{
        .version = MXL_FABRICS_API_VERSION, .interface = shmInterface("initiator"), .reader = srcReader};
    REQUIRE(mxlFabricsInitiatorSetup(initiator, &initiatorConfig, nullptr) == MXL_STATUS_OK);
    REQUIRE(mxlFabricsInitiatorAddTarget(initiator, targetInfo) == MXL_STATUS_OK);

    std::uint64_t readIndex;
    std::size_t readCount;
    waitForConnection([&]() { mxlFabricsTargetReadSamplesNonBlocking(target, &readIndex, &readCount); },
        [&]() { return mxlFabricsInitiatorMakeProgressNonBlocking(initiator); });

    // Head indices of the transfers. Each transfer covers [head - batch, head), so the second one wraps the ring buffer.
    auto const heads = std::array{bufferLength - batch, bufferLength + (batch / 2), bufferLength + (2 * batch)};
    for (auto const head : heads)
    {
        CAPTURE(head);

        mxlMutableWrappedMultiBufferSlice writeSlice;
        REQUIRE(mxlFlowWriterOpenSamples(srcWriter, head, batch, &writeSlice) == MXL_STATUS_OK);
        fillSamples(writeSlice, head);
        REQUIRE(mxlFlowWriterCommitSamples(srcWriter) == MXL_STATUS_OK);

        // The target must make progress while the transfer starts, so its read can already return the samples here.
        auto received = false;
        auto const readTarget = [&]()
        {
            auto const status = mxlFabricsTargetReadSamplesNonBlocking(target, &readIndex, &readCount);
            received = received || (status == MXL_STATUS_OK);
            return status;
        };

        waitForTransferStart([&]() { readTarget(); },
            [&]() { requireProgressStatus([&]() { return mxlFabricsInitiatorMakeProgressNonBlocking(initiator); }, "initiator"); },
            [&]() { return mxlFabricsInitiatorTransferSamples(initiator, head, batch); });

        if (!received)
        {
            waitForTransferCompletion(
                [&]() { requireProgressStatus([&]() { return mxlFabricsInitiatorMakeProgressNonBlocking(initiator); }, "initiator"); }, readTarget);
        }
        REQUIRE(readIndex == head);
        REQUIRE(readCount == batch);

        // The target only fills the ring buffer. Publishing the samples is up to the application.
        mxlMutableWrappedMultiBufferSlice receivedSlice;
        REQUIRE(mxlFlowWriterOpenSamples(dstWriter, readIndex, readCount, &receivedSlice) == MXL_STATUS_OK);
        REQUIRE(mxlFlowWriterCommitSamples(dstWriter) == MXL_STATUS_OK);

        mxlWrappedMultiBufferSlice srcSlice;
        REQUIRE(mxlFlowReaderGetSamplesNonBlocking(srcReader, head, batch, &srcSlice) == MXL_STATUS_OK);
        mxlWrappedMultiBufferSlice dstSlice;
        REQUIRE(mxlFlowReaderGetSamplesNonBlocking(dstReader, head, batch, &dstSlice) == MXL_STATUS_OK);
        REQUIRE(srcSlice.count == channelCount);
        REQUIRE(dstSlice.count == channelCount);
        for (auto channel = std::size_t{0}; channel < channelCount; ++channel)
        {
            CAPTURE(channel);
            REQUIRE(channelBytes(dstSlice, channel) == channelBytes(srcSlice, channel));
        }
    }

    mxlFabricsFreeTargetInfo(targetInfo);
    REQUIRE(mxlFabricsDestroyInitiator(fabrics, initiator) == MXL_STATUS_OK);
    REQUIRE(mxlFabricsDestroyTarget(fabrics, target) == MXL_STATUS_OK);
    REQUIRE(mxlReleaseFlowReader(instance, dstReader) == MXL_STATUS_OK);
    REQUIRE(mxlReleaseFlowWriter(instance, dstWriter) == MXL_STATUS_OK);
    REQUIRE(mxlReleaseFlowReader(instance, srcReader) == MXL_STATUS_OK);
    REQUIRE(mxlReleaseFlowWriter(instance, srcWriter) == MXL_STATUS_OK);
    REQUIRE(mxlFabricsDestroyInstance(fabrics) == MXL_STATUS_OK);
    REQUIRE(mxlDestroyInstance(instance) == MXL_STATUS_OK);
}

TEST_CASE_PERSISTENT_FIXTURE(mxl::tests::mxlDomainFixture, "Fabrics: Transfer Samples refused by a full queue can be retried",
    "[Fabrics][Transfer][Flows][Samples][Queue]")
{
    // shm does not report FI_ORDER_WAW, so the initiator posts one transfer at a time and queues the others. Without progress calls
    // the queue fills up and a transfer is refused with MXL_ERR_NOT_READY. The refused transfer must not change the queued transfers,
    // and a retry with the same arguments must deliver it.
    // With 1 channel a transfer has 3 iovs and fits the shm tx iov_limit of 4, so queued writes point at the header entries of the
    // initiator. With 8 channels the initiator copies each transfer into its staging buffer.
    auto const channelCount = GENERATE(1U, 8U);
    CAPTURE(channelCount);
    constexpr auto batch = std::size_t{16};
    constexpr auto maxTransfers = std::size_t{1024};

    auto flowDef = mxl::tests::readFile("../data/audio_flow.json");
    auto jsonValue = picojson::value{};
    REQUIRE(picojson::parse(jsonValue, flowDef).empty());
    auto root = jsonValue.get<picojson::object>();
    root.at("channel_count") = picojson::value{static_cast<double>(channelCount)};

    auto engine = std::mt19937{std::random_device{}()};
    auto uuidGen = uuids::uuid_random_generator{engine};
    auto const srcFlowId = uuids::to_string(uuidGen());
    auto const dstFlowId = uuids::to_string(uuidGen());
    root.at("id") = picojson::value{srcFlowId};
    auto const srcFlowDef = picojson::value{root}.serialize();
    root.at("id") = picojson::value{dstFlowId};
    auto const dstFlowDef = picojson::value{root}.serialize();

    auto instance = mxlCreateInstance(domain.c_str(), "");
    mxlFabricsInstance fabrics;
    REQUIRE(mxlFabricsCreateInstance(instance, nullptr, &fabrics) == MXL_STATUS_OK);

    mxlFlowWriter srcWriter;
    mxlFlowConfigInfo srcConfig;
    REQUIRE(mxlCreateFlowWriter(instance, srcFlowDef.c_str(), nullptr, &srcWriter, &srcConfig, nullptr) == MXL_STATUS_OK);
    mxlFlowReader srcReader;
    REQUIRE(mxlCreateFlowReader(instance, srcFlowId.c_str(), "", &srcReader) == MXL_STATUS_OK);

    mxlFlowWriter dstWriter;
    REQUIRE(mxlCreateFlowWriter(instance, dstFlowDef.c_str(), nullptr, &dstWriter, nullptr, nullptr) == MXL_STATUS_OK);
    mxlFlowReader dstReader;
    REQUIRE(mxlCreateFlowReader(instance, dstFlowId.c_str(), "", &dstReader) == MXL_STATUS_OK);

    mxlFabricsTarget target;
    REQUIRE(mxlFabricsCreateTarget(fabrics, &target) == MXL_STATUS_OK);
    mxlFabricsInitiator initiator;
    REQUIRE(mxlFabricsCreateInitiator(fabrics, &initiator) == MXL_STATUS_OK);

    // Each section uses its own shm names. With libfabric 2.7 and 2.8, endpoints that reuse the names of closed endpoints in the same process
    // make transfers hang or crash.
    auto const service = "queue" + std::to_string(channelCount);
    auto const targetConfig = mxlFabricsTargetConfig{
        .version = MXL_FABRICS_API_VERSION, .interface = shmInterface("target", service.c_str()), .writer = dstWriter};
    mxlFabricsTargetInfo targetInfo;
    REQUIRE(mxlFabricsTargetSetup(target, &targetConfig, nullptr, &targetInfo) == MXL_STATUS_OK);

    auto const initiatorConfig = mxlFabricsInitiatorConfig{
        .version = MXL_FABRICS_API_VERSION, .interface = shmInterface("initiator", service.c_str()), .reader = srcReader};
    REQUIRE(mxlFabricsInitiatorSetup(initiator, &initiatorConfig, nullptr) == MXL_STATUS_OK);
    REQUIRE(mxlFabricsInitiatorAddTarget(initiator, targetInfo) == MXL_STATUS_OK);

    std::uint64_t readIndex;
    std::size_t readCount;
    waitForConnection([&]() { mxlFabricsTargetReadSamplesNonBlocking(target, &readIndex, &readCount); },
        [&]() { return mxlFabricsInitiatorMakeProgressNonBlocking(initiator); });

    // Post transfers without progress calls until one is refused.
    auto const firstHead = std::uint64_t{srcConfig.continuous.bufferLength};
    auto posted = std::vector<std::uint64_t>{};
    auto refusedHead = std::uint64_t{0};
    for (auto i = std::size_t{0}; i < maxTransfers; ++i)
    {
        auto const head = firstHead + ((i + 1) * batch);

        mxlMutableWrappedMultiBufferSlice writeSlice;
        REQUIRE(mxlFlowWriterOpenSamples(srcWriter, head, batch, &writeSlice) == MXL_STATUS_OK);
        fillSamples(writeSlice, head);
        REQUIRE(mxlFlowWriterCommitSamples(srcWriter) == MXL_STATUS_OK);

        auto const status = mxlFabricsInitiatorTransferSamples(initiator, head, batch);
        if (status == MXL_ERR_NOT_READY)
        {
            refusedHead = head;
            // Refusing it again must not change anything either.
            for (auto retry = 0; retry < 3; ++retry)
            {
                REQUIRE(mxlFabricsInitiatorTransferSamples(initiator, head, batch) == MXL_ERR_NOT_READY);
            }
            break;
        }
        REQUIRE(status == MXL_STATUS_OK);
        posted.push_back(head);
    }
    REQUIRE(refusedHead != 0);
    REQUIRE(posted.size() >= 2);
    // All transfers must fit in the source ring buffer, so that the source data is still there when it is compared.
    REQUIRE((posted.size() + 1) * batch < srcConfig.continuous.bufferLength);

    // The target must report the posted transfers in order, each with its own data. Retry the refused transfer once the queue has room.
    auto const checkReceived = [&](std::uint64_t head)
    {
        CAPTURE(head);
        REQUIRE(readIndex == head);
        REQUIRE(readCount == batch);

        mxlMutableWrappedMultiBufferSlice receivedSlice;
        REQUIRE(mxlFlowWriterOpenSamples(dstWriter, readIndex, readCount, &receivedSlice) == MXL_STATUS_OK);
        REQUIRE(mxlFlowWriterCommitSamples(dstWriter) == MXL_STATUS_OK);

        mxlWrappedMultiBufferSlice srcSlice;
        REQUIRE(mxlFlowReaderGetSamplesNonBlocking(srcReader, head, batch, &srcSlice) == MXL_STATUS_OK);
        mxlWrappedMultiBufferSlice dstSlice;
        REQUIRE(mxlFlowReaderGetSamplesNonBlocking(dstReader, head, batch, &dstSlice) == MXL_STATUS_OK);
        for (auto channel = std::size_t{0}; channel < channelCount; ++channel)
        {
            CAPTURE(channel);
            REQUIRE(channelBytes(dstSlice, channel) == channelBytes(srcSlice, channel));
        }
    };

    auto expected = posted;
    auto received = std::size_t{0};
    auto retried = false;
    pollUntilSuccess(
        [&]()
        {
            requireProgressStatus([&]() { return mxlFabricsInitiatorMakeProgressNonBlocking(initiator); }, "initiator");
            if (!retried)
            {
                auto const status = mxlFabricsInitiatorTransferSamples(initiator, refusedHead, batch);
                REQUIRE(((status == MXL_STATUS_OK) || (status == MXL_ERR_NOT_READY)));
                if (status == MXL_STATUS_OK)
                {
                    expected.push_back(refusedHead);
                    retried = true;
                }
            }

            auto const status = mxlFabricsTargetReadSamplesNonBlocking(target, &readIndex, &readCount);
            REQUIRE(((status == MXL_STATUS_OK) || (status == MXL_ERR_NOT_READY)));
            if (status == MXL_STATUS_OK)
            {
                REQUIRE(received < expected.size());
                checkReceived(expected[received]);
                ++received;
            }
            return retried && (received == expected.size());
        },
        POLL_TIMEOUT,
        "The queued and the retried transfers did not arrive in 5 seconds");

    // Read the completions of all writes before the initiator is destroyed. Otherwise destroying it waits for them until a timeout.
    pollUntilSuccess(
        [&]()
        {
            REQUIRE(mxlFabricsTargetReadSamplesNonBlocking(target, &readIndex, &readCount) == MXL_ERR_NOT_READY);
            auto const status = mxlFabricsInitiatorMakeProgressNonBlocking(initiator);
            REQUIRE(((status == MXL_STATUS_OK) || (status == MXL_ERR_NOT_READY)));
            return status == MXL_STATUS_OK;
        },
        POLL_TIMEOUT,
        "The initiator did not complete its writes in 5 seconds");

    mxlFabricsFreeTargetInfo(targetInfo);
    REQUIRE(mxlFabricsDestroyInitiator(fabrics, initiator) == MXL_STATUS_OK);
    REQUIRE(mxlFabricsDestroyTarget(fabrics, target) == MXL_STATUS_OK);
    REQUIRE(mxlReleaseFlowReader(instance, dstReader) == MXL_STATUS_OK);
    REQUIRE(mxlReleaseFlowWriter(instance, dstWriter) == MXL_STATUS_OK);
    REQUIRE(mxlReleaseFlowReader(instance, srcReader) == MXL_STATUS_OK);
    REQUIRE(mxlReleaseFlowWriter(instance, srcWriter) == MXL_STATUS_OK);
    REQUIRE(mxlFabricsDestroyInstance(fabrics) == MXL_STATUS_OK);
    REQUIRE(mxlDestroyInstance(instance) == MXL_STATUS_OK);
}

TEST_CASE_PERSISTENT_FIXTURE(mxl::tests::mxlDomainFixture, "Fabrics: TargetInfo serialize/deserialize", "[fabrics][ofi][target-info]")
{
    namespace ofi = mxl::lib::fabrics::ofi;

    auto instance = mxlCreateInstance(domain.c_str(), "");
    mxlFabricsInstance fabrics;
    mxlFabricsTarget target;
    mxlFabricsTargetInfo targetInfo;

    REQUIRE(mxlFabricsCreateInstance(instance, nullptr, &fabrics) == MXL_STATUS_OK);
    REQUIRE(mxlFabricsCreateTarget(fabrics, &target) == MXL_STATUS_OK);

    auto flowDef = mxl::tests::readFile("../data/v210_flow.json");
    mxlFlowWriter writer;
    REQUIRE(mxlCreateFlowWriter(instance, flowDef.c_str(), nullptr, &writer, nullptr, nullptr) == MXL_STATUS_OK);

    auto config = mxlFabricsTargetConfig{
        .version = MXL_FABRICS_API_VERSION,
        .interface = {.version = MXL_FABRICS_API_VERSION,
                      .provider = MXL_FABRICS_PROVIDER_TCP,
                      .caps =
                {
                    .version = MXL_FABRICS_API_VERSION,
                    .flags = MXL_FABRICS_IFACE_CAP_BLOCKING_OPERATIONS | MXL_FABRICS_IFACE_CAP_REMOTE_WRITE,
                    .maxMessageSize = 0,
                }, .address = {.node = "127.0.0.1", .service = nullptr},
                      .attr = nullptr},
        .writer = writer,
    };

    // Retrieve the target info from the target setup
    REQUIRE(mxlFabricsTargetSetup(target, &config, nullptr, &targetInfo) == MXL_STATUS_OK);

    // Serialize the target info to a string
    size_t targetInfoStrSize = 0;
    REQUIRE(mxlFabricsTargetInfoToString(targetInfo, nullptr, &targetInfoStrSize) == MXL_STATUS_OK);
    auto targetInfoStr = std::string{};
    targetInfoStr.resize(targetInfoStrSize);
    REQUIRE(mxlFabricsTargetInfoToString(targetInfo, targetInfoStr.data(), &targetInfoStrSize) == MXL_STATUS_OK);

    // Deserialize the target info from the string
    mxlFabricsTargetInfo deserializedTargetInfo;
    REQUIRE(mxlFabricsTargetInfoFromString(targetInfoStr.c_str(), &deserializedTargetInfo) == MXL_STATUS_OK);

    // Now compare that the original and deserialized target info are the same
    auto targetInfoIn = ofi::TargetInfo::fromAPI(targetInfo);
    auto targetInfoOut = ofi::TargetInfo::fromAPI(deserializedTargetInfo);
    REQUIRE(*targetInfoIn == *targetInfoOut);

    // A target info string with an out of range addressFormat, a duplicate key or trailing content is rejected.
    auto parsed = picojson::value{};
    REQUIRE(picojson::parse(parsed, std::string{targetInfoStr.c_str()}).empty());
    auto rootObj = parsed.get<picojson::object>();
    for (auto const value : {1e300, -1.0, 2.5})
    {
        CAPTURE(value);
        auto badObj = rootObj;
        badObj["addressFormat"] = picojson::value{value};
        auto const bad = picojson::value{badObj}.serialize();
        mxlFabricsTargetInfo badTargetInfo;
        REQUIRE(mxlFabricsTargetInfoFromString(bad.c_str(), &badTargetInfo) == MXL_ERR_INVALID_ARG);
    }
    auto const serialized = picojson::value{rootObj}.serialize();
    auto const duplicate = serialized.substr(0, serialized.size() - 1U) + R"(,"id":"1"})";
    auto const trailing = serialized + " {}";
    mxlFabricsTargetInfo badTargetInfo;
    REQUIRE(mxlFabricsTargetInfoFromString(duplicate.c_str(), &badTargetInfo) == MXL_ERR_INVALID_ARG);
    REQUIRE(mxlFabricsTargetInfoFromString(trailing.c_str(), &badTargetInfo) == MXL_ERR_INVALID_ARG);

    // Integers stored as strings must be plain decimal numbers in range. std::stoull accepted "-1" and wrapped it.
    for (auto const* text : {"-1", " 1", "1x", "", "18446744073709551616"})
    {
        CAPTURE(text);
        auto badObj = rootObj;
        badObj["id"] = picojson::value{text};
        auto const bad = picojson::value{badObj}.serialize();
        REQUIRE(mxlFabricsTargetInfoFromString(bad.c_str(), &badTargetInfo) == MXL_ERR_INVALID_ARG);

        badObj = rootObj;
        auto& regions = badObj["regions"].get<picojson::array>();
        REQUIRE_FALSE(regions.empty());
        regions.front().get<picojson::object>()["addr"] = picojson::value{text};
        auto const badRegion = picojson::value{badObj}.serialize();
        REQUIRE(mxlFabricsTargetInfoFromString(badRegion.c_str(), &badTargetInfo) == MXL_ERR_INVALID_ARG);
    }

    // Cleanup
    REQUIRE(mxlFabricsDestroyTarget(fabrics, target) == MXL_STATUS_OK);
    REQUIRE(mxlFabricsDestroyInstance(fabrics) == MXL_STATUS_OK);
    REQUIRE(mxlReleaseFlowWriter(instance, writer) == MXL_STATUS_OK);
    REQUIRE(mxlDestroyInstance(instance) == MXL_STATUS_OK);
}

TEST_CASE_PERSISTENT_FIXTURE(mxl::tests::mxlDomainFixture, "Fabrics: Target setup honors cqDepth option", "[fabrics][cqdepth]")
{
    auto instance = mxlCreateInstance(domain.c_str(), "");
    mxlFabricsInstance fabrics;
    REQUIRE(mxlFabricsCreateInstance(instance, nullptr, &fabrics) == MXL_STATUS_OK);

    auto flowDef = mxl::tests::readFile("../data/v210_flow.json");
    mxlFlowWriter writer;
    REQUIRE(mxlCreateFlowWriter(instance, flowDef.c_str(), nullptr, &writer, nullptr, nullptr) == MXL_STATUS_OK);

    auto makeConfig = [&]()
    {
        return mxlFabricsTargetConfig{
            .version = MXL_FABRICS_API_VERSION,
            .interface = {.version = MXL_FABRICS_API_VERSION,
                          .provider = MXL_FABRICS_PROVIDER_TCP,
                          .caps =
                    {
                        .version = MXL_FABRICS_API_VERSION,
                        .flags = MXL_FABRICS_IFACE_CAP_BLOCKING_OPERATIONS | MXL_FABRICS_IFACE_CAP_REMOTE_WRITE,
                        .maxMessageSize = 0,
                    }, .address = {.node = "127.0.0.1", .service = "0"},
                          .attr = nullptr},
            .writer = writer,
        };
    };

    auto setupWithOptions = [&](char const* options, mxlFabricsTargetInfo* outInfo)
    {
        mxlFabricsTarget target;
        REQUIRE(mxlFabricsCreateTarget(fabrics, &target) == MXL_STATUS_OK);
        auto config = makeConfig();
        auto const status = mxlFabricsTargetSetup(target, &config, options, outInfo);
        REQUIRE(mxlFabricsDestroyTarget(fabrics, target) == MXL_STATUS_OK);
        return status;
    };

    SECTION("a valid cqDepth option is accepted")
    {
        mxlFabricsTargetInfo targetInfo;
        REQUIRE(setupWithOptions(R"({"cqDepth": 64})", &targetInfo) == MXL_STATUS_OK);
    }

    SECTION("no options selects the default and is accepted")
    {
        mxlFabricsTargetInfo targetInfo;
        REQUIRE(setupWithOptions(nullptr, &targetInfo) == MXL_STATUS_OK);
        REQUIRE(setupWithOptions("", &targetInfo) == MXL_STATUS_OK);
    }

    SECTION("an invalid cqDepth option is rejected")
    {
        mxlFabricsTargetInfo targetInfo;
        // Zero / negative depth.
        REQUIRE(setupWithOptions(R"({"cqDepth": 0})", &targetInfo) == MXL_ERR_INVALID_ARG);
        // Wrong type.
        REQUIRE(setupWithOptions(R"({"cqDepth": "big"})", &targetInfo) == MXL_ERR_INVALID_ARG);
        // Not a whole number, or outside the range of size_t.
        REQUIRE(setupWithOptions(R"({"cqDepth": 1.5})", &targetInfo) == MXL_ERR_INVALID_ARG);
        REQUIRE(setupWithOptions(R"({"cqDepth": 1e300})", &targetInfo) == MXL_ERR_INVALID_ARG);
        // Malformed JSON.
        REQUIRE(setupWithOptions("{not json", &targetInfo) == MXL_ERR_INVALID_ARG);
    }

    REQUIRE(mxlFabricsDestroyInstance(fabrics) == MXL_STATUS_OK);
    REQUIRE(mxlReleaseFlowWriter(instance, writer) == MXL_STATUS_OK);
    REQUIRE(mxlDestroyInstance(instance) == MXL_STATUS_OK);
}
#endif

TEST_CASE_PERSISTENT_FIXTURE(mxl::tests::mxlDomainFixture, "Fabrics: Initiator setup honors cqDepth option", "[fabrics][cqdepth]")
{
    auto instance = mxlCreateInstance(domain.c_str(), "");
    mxlFabricsInstance fabrics;
    REQUIRE(mxlFabricsCreateInstance(instance, nullptr, &fabrics) == MXL_STATUS_OK);

    auto flowDef = mxl::tests::readFile("../data/v210_flow.json");
    mxlFlowWriter writer;
    REQUIRE(mxlCreateFlowWriter(instance, flowDef.c_str(), nullptr, &writer, nullptr, nullptr) == MXL_STATUS_OK);
    auto const flowId = "5fbec3b1-1b0f-417d-9059-8b94a47197ed";
    mxlFlowReader reader;
    REQUIRE(mxlCreateFlowReader(instance, flowId, "", &reader) == MXL_STATUS_OK);

    auto makeConfig = [&]()
    {
        return mxlFabricsInitiatorConfig{
            .version = MXL_FABRICS_API_VERSION,
            .interface = {.version = MXL_FABRICS_API_VERSION,
                          .provider = MXL_FABRICS_PROVIDER_TCP,
                          .caps =
                    {
                        .version = MXL_FABRICS_API_VERSION,
                        .flags = MXL_FABRICS_IFACE_CAP_BLOCKING_OPERATIONS | MXL_FABRICS_IFACE_CAP_REMOTE_WRITE,
                        .maxMessageSize = 0,
                    }, .address = {.node = "127.0.0.1", .service = nullptr},
                          .attr = nullptr},
            .reader = reader,
        };
    };

    auto setupWithOptions = [&](char const* options)
    {
        mxlFabricsInitiator initiator;
        REQUIRE(mxlFabricsCreateInitiator(fabrics, &initiator) == MXL_STATUS_OK);
        auto config = makeConfig();
        auto const status = mxlFabricsInitiatorSetup(initiator, &config, options);
        REQUIRE(mxlFabricsDestroyInitiator(fabrics, initiator) == MXL_STATUS_OK);
        return status;
    };

    SECTION("a valid cqDepth option is accepted")
    {
        REQUIRE(setupWithOptions(R"({"cqDepth": 64})") == MXL_STATUS_OK);
    }

    SECTION("no options selects the default and is accepted")
    {
        REQUIRE(setupWithOptions(nullptr) == MXL_STATUS_OK);
        REQUIRE(setupWithOptions("") == MXL_STATUS_OK);
    }

    SECTION("an invalid cqDepth option is rejected")
    {
        // Zero / negative depth.
        REQUIRE(setupWithOptions(R"({"cqDepth": 0})") == MXL_ERR_INVALID_ARG);
        // Wrong type.
        REQUIRE(setupWithOptions(R"({"cqDepth": "big"})") == MXL_ERR_INVALID_ARG);
        // Not a whole number, or outside the range of size_t.
        REQUIRE(setupWithOptions(R"({"cqDepth": 1.5})") == MXL_ERR_INVALID_ARG);
        REQUIRE(setupWithOptions(R"({"cqDepth": 1e300})") == MXL_ERR_INVALID_ARG);
        // Malformed JSON.
        REQUIRE(setupWithOptions("{not json") == MXL_ERR_INVALID_ARG);
    }

    SECTION("a boolean forceUnorderedWrites option is accepted")
    {
        REQUIRE(setupWithOptions(R"({"forceUnorderedWrites": true})") == MXL_STATUS_OK);
        REQUIRE(setupWithOptions(R"({"forceUnorderedWrites": false, "cqDepth": 64})") == MXL_STATUS_OK);
    }

    SECTION("a forceUnorderedWrites option that is not a boolean is rejected")
    {
        REQUIRE(setupWithOptions(R"({"forceUnorderedWrites": 1})") == MXL_ERR_INVALID_ARG);
        REQUIRE(setupWithOptions(R"({"forceUnorderedWrites": "true"})") == MXL_ERR_INVALID_ARG);
    }

    REQUIRE(mxlFabricsDestroyInstance(fabrics) == MXL_STATUS_OK);
    REQUIRE(mxlReleaseFlowReader(instance, reader) == MXL_STATUS_OK);
    REQUIRE(mxlReleaseFlowWriter(instance, writer) == MXL_STATUS_OK);
    REQUIRE(mxlDestroyInstance(instance) == MXL_STATUS_OK);
}
