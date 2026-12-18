# SPDX-FileCopyrightText: 2025 Contributors to the Media eXchange Layer project.
# SPDX-License-Identifier: Apache-2.0

include(GNUInstallDirs)

# Interface library for all targets that need to consume
# internal symbols from the mxl-internal/*.h header files
add_library(mxl-internal-headers INTERFACE)
set_target_properties(mxl-internal-headers
        PROPERTIES 
            C_EXTENSIONS              OFF
            CXX_EXTENSIONS            OFF
            C_STANDARD                ${MXL_C_STANDARD}
            CXX_STANDARD              ${MXL_CXX_STANDARD}
    )

target_include_directories(mxl-internal-headers
        INTERFACE
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    )
target_link_libraries(mxl-internal-headers
        INTERFACE
            mxl-headers
    )

# These dependencies are only needed while building mxl itself. They are
# not part of the installed link interface for either shared or static builds.
target_link_libraries(mxl-internal-headers
        INTERFACE
            $<BUILD_INTERFACE:stduuid>
            $<BUILD_INTERFACE:picojson::picojson>
    )
# Shared builds link these privately into the library, so the installed
# package should not expose them. Static builds must keep them in the
# exported interface so consumers know what to link.
if(BUILD_SHARED_LIBS)
    target_link_libraries(mxl-internal-headers
            INTERFACE
                $<BUILD_INTERFACE:spdlog::spdlog>
                $<BUILD_INTERFACE:fmt::fmt>
        )
else()
    target_link_libraries(mxl-internal-headers
            INTERFACE
                spdlog::spdlog
                fmt::fmt
        )
endif()

# Library code must parse JSON with mxl::lib::parseJson() from mxl-internal/JsonUtils.hpp, which applies input
# limits. Linking this target makes a call to one of picojson's own parse functions a compile error. Tests and tools
# do not link it. See mxl-internal/detail/RestrictPicojsonParse.hpp.
add_library(mxl-restrict-picojson-parse INTERFACE)
if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(mxl-restrict-picojson-parse
            INTERFACE
                "$<$<COMPILE_LANGUAGE:CXX>:SHELL:-include ${CMAKE_CURRENT_SOURCE_DIR}/include/mxl-internal/detail/RestrictPicojsonParse.hpp>"
                "$<$<COMPILE_LANGUAGE:CXX>:-Werror=deprecated-declarations>"
        )
endif()

# Internal implementation objects. These are consumed by libmxl and by internal
# tests, but are not installed or exported as a user-visible library.
add_library(mxl-internal-objects OBJECT)
set_target_properties(mxl-internal-objects
        PROPERTIES 
            POSITION_INDEPENDENT_CODE ${MXL_POSITION_INDEPENDENT_CODE}
            VISIBILITY_INLINES_HIDDEN ON
            C_VISIBILITY_PRESET       hidden
            CXX_VISIBILITY_PRESET     hidden
            C_EXTENSIONS              OFF
            CXX_EXTENSIONS            OFF
            C_STANDARD                ${MXL_C_STANDARD}
            CXX_STANDARD              ${MXL_CXX_STANDARD}
    )
target_sources(mxl-internal-objects
        PRIVATE
            src/DescriptorChannel.cpp
            src/DomainWatcher.cpp
            src/EventRingBuffer.cpp
            src/PosixEventFlowReader.cpp
            src/PosixEventFlowWriter.cpp
            src/FlowData.cpp
            src/FlowInfo.cpp
            src/FlowIoFactory.cpp
            src/FlowManager.cpp
            src/FlowOptionsParser.cpp
            src/FlowParser.cpp
            src/FlowReader.cpp
            src/FlowSynchronizationGroup.cpp
            src/FlowWriter.cpp
            src/Instance.cpp
            src/Logging.cpp
            src/MediaUtils.cpp
            src/PathUtils.cpp
            src/PayloadBackend.cpp
            src/PayloadStorage.cpp
            src/PosixContinuousFlowReader.cpp
            src/PosixContinuousFlowWriter.cpp
            src/PosixDiscreteFlowReader.cpp
            src/PosixDiscreteFlowWriter.cpp
            src/PosixFlowIoFactory.cpp
            src/SharedMemory.cpp
            src/Sync.cpp
            src/Thread.cpp
            src/Time.cpp
            src/Timing.cpp
    )

if (NOT TARGET stduuid)
    find_package(stduuid CONFIG REQUIRED)
endif ()

if (NOT TARGET spdlog::spdlog)
    find_package(spdlog CONFIG REQUIRED)
endif ()

if (NOT TARGET fmt::fmt)
    find_package(fmt CONFIG REQUIRED)
endif()

if (NOT TARGET picojson::picojson)
    find_package(picojson REQUIRED)
endif()

target_include_directories(mxl-internal-objects
        PRIVATE
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    )
target_link_libraries(mxl-internal-objects
        PRIVATE
            mxl-internal-headers
            $<BUILD_INTERFACE:mxl-restrict-picojson-parse>
    )

# The payload backend loader uses dlopen(). On older glibc and on some other platforms it lives in a separate library.
target_link_libraries(mxl-internal-objects
        INTERFACE
            ${CMAKE_DL_LIBS}
    )

# Enable LTO/IPO on target if enabled and supported
mxl_enable_target_ipo(mxl-internal-objects)

# Static library build needs these exported interface targets because mxl's imported
# link interface refers to private dependencies through it.
if (NOT BUILD_SHARED_LIBS)
    install(TARGETS mxl-internal-objects mxl-internal-headers
            EXPORT ${PROJECT_NAME}-targets
            COMPONENT ${PROJECT_NAME}-dev
        )
endif()

if (BUILD_TESTS)
    add_subdirectory(tests)
endif()
