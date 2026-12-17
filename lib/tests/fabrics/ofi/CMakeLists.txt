# SPDX-FileCopyrightText: 2025 Contributors to the Media eXchange Layer project.
#
# SPDX-License-Identifier: Apache-2.0

if (NOT TARGET Catch2::Catch2WithMain)
    find_package(Catch2 REQUIRED)
endif()

add_executable(mxl-fabrics-ofi-tests)

set_target_properties(mxl-fabrics-ofi-tests
        PROPERTIES
            POSITION_INDEPENDENT_CODE    ON
            VISIBILITY_INLINES_HIDDEN    ON
            C_VISIBILITY_PRESET          hidden
            CXX_VISIBILITY_PRESET        hidden
            C_EXTENSIONS                 OFF
            CXX_EXTENSIONS               OFF
            C_STANDARD                   ${MXL_C_STANDARD}
            CXX_STANDARD                 ${MXL_CXX_STANDARD}
    )

target_sources(mxl-fabrics-ofi-tests
        PRIVATE
            test_Address.cpp
            test_AudioBounceBuffer.cpp
            test_AudioSampleRange.cpp
            test_Domain.cpp
            test_Provider.cpp
            test_ProviderConfig.cpp
            test_Region.cpp
            test_RegisteredRing.cpp
            test_DataLayout.cpp
            test_SliceRange.cpp
            test_TransferSizing.cpp
            test_TransferWriter.cpp
            test_WriteQueue.cpp
    )

target_link_libraries(mxl-fabrics-ofi-tests
        PRIVATE
            mxl::mxl
            mxl-internal-headers
            mxl::mxl-fabrics
            mxl-fabrics-objects
            Catch2::Catch2WithMain
            stduuid
    )

target_include_directories(mxl-fabrics-ofi-tests
        PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/../../../fabrics/ofi/src/internal"
    )

# Enable LTO/IPO on target if enabled and supported
# This is necessary here, because the tests directly link the OBJECTS library
# that has LTO/IPO enabled.
mxl_enable_target_ipo(mxl-fabrics-ofi-tests)

include(CTest)
include(Catch)
catch_discover_tests(mxl-fabrics-ofi-tests)


