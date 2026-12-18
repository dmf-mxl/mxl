// SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
// SPDX-FileCopyrightText: 2026 Contributors to the Media eXchange Layer project.
// SPDX-License-Identifier: Apache-2.0

#pragma once

/**
 * \file CudaDriverApi.hpp
 *
 * Minimal declarations of the CUDA Driver API types, constants and function signatures used by the cuda-linear
 * payload backend. The backend loads libcuda.so.1 with dlopen at run time, so building it does not require the CUDA
 * toolkit headers or libraries.
 */

#include <cstddef>

namespace mxl::payload::cuda_linear
{
    using CUdevice = int;
    using CUcontext = struct CUctx_st*;
    using CUdeviceptr = unsigned long long;
    using CUmemGenericAllocationHandle = unsigned long long;

    enum CUresult : int
    {
        CUDA_SUCCESS = 0,
        CUDA_ERROR_INVALID_VALUE = 1,
        CUDA_ERROR_NO_DEVICE = 100,
        CUDA_ERROR_INVALID_DEVICE = 101,
        CUDA_ERROR_PEER_ACCESS_ALREADY_ENABLED = 704,
        CUDA_ERROR_NOT_SUPPORTED = 801,
    };

    enum CUdevice_attribute : int
    {
        CU_DEVICE_ATTRIBUTE_HANDLE_TYPE_POSIX_FILE_DESCRIPTOR_SUPPORTED = 103,
    };

    enum CUmemAllocationGranularity_flags : int
    {
        CU_MEM_ALLOC_GRANULARITY_MINIMUM = 0x0,
    };

    enum CUmemAllocationType : int
    {
        CU_MEM_ALLOCATION_TYPE_PINNED = 0x1,
    };

    enum CUmemAllocationHandleType : int
    {
        CU_MEM_HANDLE_TYPE_POSIX_FILE_DESCRIPTOR = 0x1,
    };

    enum CUmemLocationType : int
    {
        CU_MEM_LOCATION_TYPE_DEVICE = 0x1,
    };

    enum CUmemAccess_flags : int
    {
        CU_MEM_ACCESS_FLAGS_PROT_READWRITE = 0x3,
    };

    struct CUuuid
    {
        char bytes[16];
    };

    struct CUmemLocation
    {
        CUmemLocationType type;
        int id;
    };

    struct CUmemAllocationProp
    {
        CUmemAllocationType type;
        CUmemAllocationHandleType requestedHandleTypes;
        CUmemLocation location;
        void* win32HandleMetaData;

        struct
        {
            unsigned char compressionType;
            unsigned char gpuDirectRDMACapable;
            unsigned short usage;
            unsigned char reserved[4];
        } allocFlags;
    };

    struct CUmemAccessDesc
    {
        CUmemLocation location;
        CUmemAccess_flags flags;
    };

    using CuInitFn = CUresult (*)(unsigned int);
    using CuDeviceGetCountFn = CUresult (*)(int*);
    using CuDeviceGetFn = CUresult (*)(CUdevice*, int);
    using CuDeviceGetUuidFn = CUresult (*)(CUuuid*, CUdevice);
    using CuDeviceGetAttributeFn = CUresult (*)(int*, CUdevice_attribute, CUdevice);
    using CuDevicePrimaryCtxRetainFn = CUresult (*)(CUcontext*, CUdevice);
    using CuCtxSetCurrentFn = CUresult (*)(CUcontext);
    using CuDeviceCanAccessPeerFn = CUresult (*)(int*, CUdevice, CUdevice);
    using CuCtxEnablePeerAccessFn = CUresult (*)(CUcontext, unsigned int);
    using CuMemGetAllocationGranularityFn = CUresult (*)(std::size_t*, CUmemAllocationProp const*, CUmemAllocationGranularity_flags);
    using CuMemCreateFn = CUresult (*)(CUmemGenericAllocationHandle*, std::size_t, CUmemAllocationProp const*, unsigned long long);
    using CuMemAddressReserveFn = CUresult (*)(CUdeviceptr*, std::size_t, std::size_t, CUdeviceptr, unsigned long long);
    using CuMemMapFn = CUresult (*)(CUdeviceptr, std::size_t, std::size_t, CUmemGenericAllocationHandle, unsigned long long);
    using CuMemSetAccessFn = CUresult (*)(CUdeviceptr, std::size_t, CUmemAccessDesc const*, std::size_t);
    using CuMemExportToShareableHandleFn = CUresult (*)(void*, CUmemGenericAllocationHandle, CUmemAllocationHandleType, unsigned long long);
    using CuMemImportFromShareableHandleFn = CUresult (*)(CUmemGenericAllocationHandle*, void*, CUmemAllocationHandleType);
    using CuMemUnmapFn = CUresult (*)(CUdeviceptr, std::size_t);
    using CuMemAddressFreeFn = CUresult (*)(CUdeviceptr, std::size_t);
    using CuMemReleaseFn = CUresult (*)(CUmemGenericAllocationHandle);
    using CuMemsetD8Fn = CUresult (*)(CUdeviceptr, unsigned char, std::size_t);
}
