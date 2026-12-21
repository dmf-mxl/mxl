// SPDX-FileCopyrightText: 2025-2026 Contributors to the Media eXchange Layer project.
// SPDX-License-Identifier: Apache-2.0

/// `MXL_GRAIN_FLAG_INVALID` (flow.h): the writer marked the grain invalid, for example because it moved
/// past it before the grain was complete. Treat such a grain as absent.
pub const GRAIN_FLAG_INVALID: u32 = mxl_sys::MXL_GRAIN_FLAG_INVALID;

pub struct GrainData<'a> {
    /// The grain payload, `grainSize` bytes long. When the grain is flagged invalid
    /// (see `is_invalid`), its contents are not meaningful.
    pub payload: &'a [u8],

    /// The total size of the grain payload, which may be larger than `payload.len()` if the grain is partial.
    pub total_size: usize,

    pub flags: u32,

    /// Absolute epoch grain index actually occupying the ring slot that was read.
    /// A reader that requested index `R` may find a different grain here: an older
    /// index means `R` has not been produced yet, a newer one means the writer
    /// lapped the reader and `R` was evicted.
    pub index: u64,

    /// The number of slices in the full grain. This is does not change depending on whether the
    /// grain is partial or complete.
    pub total_slices: u16,
}

impl<'a> GrainData<'a> {
    /// The writer flagged this grain `GRAIN_FLAG_INVALID`: treat it as absent.
    pub fn is_invalid(&self) -> bool {
        self.flags & GRAIN_FLAG_INVALID != 0
    }

    pub fn to_owned(&self) -> OwnedGrainData {
        self.into()
    }
}

impl<'a> AsRef<GrainData<'a>> for GrainData<'a> {
    fn as_ref(&self) -> &GrainData<'a> {
        self
    }
}

pub struct OwnedGrainData {
    pub payload: Vec<u8>,
}

impl<'a> From<&GrainData<'a>> for OwnedGrainData {
    fn from(value: &GrainData<'a>) -> Self {
        Self {
            payload: value.payload.to_vec(),
        }
    }
}

impl<'a> From<GrainData<'a>> for OwnedGrainData {
    fn from(value: GrainData<'a>) -> Self {
        value.as_ref().into()
    }
}
