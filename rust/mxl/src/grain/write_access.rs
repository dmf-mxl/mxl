// SPDX-FileCopyrightText: 2025 2025 Contributors to the Media eXchange Layer project.
// SPDX-License-Identifier: Apache-2.0

use tracing::error;

use crate::{Error, GRAIN_FLAG_INVALID, Result, writer::FlowWriterResource};

/// RAII grain writing session
///
/// Automatically cancels the grain if not explicitly committed.
pub struct GrainWriteAccess<'a> {
    writer: &'a FlowWriterResource,
    grain_info: mxl_sys::GrainInfo,
    payload_ptr: *mut u8,
    /// Serves as a flag to know whether to cancel the grain on drop.
    committed_or_canceled: bool,
}

impl<'a> GrainWriteAccess<'a> {
    pub(crate) fn new(
        writer: &'a FlowWriterResource,
        grain_info: mxl_sys::GrainInfo,
        payload_ptr: *mut u8,
    ) -> Self {
        Self {
            writer,
            grain_info,
            payload_ptr,
            committed_or_canceled: false,
        }
    }

    pub fn payload_mut(&mut self) -> &mut [u8] {
        unsafe {
            std::slice::from_raw_parts_mut(self.payload_ptr, self.grain_info.grainSize as usize)
        }
    }

    pub fn max_size(&self) -> u32 {
        self.grain_info.grainSize
    }

    pub fn total_slices(&self) -> u16 {
        self.grain_info.totalSlices
    }
    pub fn valid_slices(&self) -> u16 {
        self.grain_info.validSlices
    }

    /// The grain's flags as the writer found them on open (`GRAIN_FLAG_INVALID` stays set on a
    /// grain that was opened again after it was flagged).
    pub fn flags(&self) -> u32 {
        self.grain_info.flags
    }

    /// Commits the grain with `flags` as its flags field (`mxlFlowWriterCommitGrain` publishes
    /// the grain info's flags as given). `commit` keeps the flags found on open.
    pub fn commit_with_flags(mut self, valid_slices: u16, flags: u32) -> Result<()> {
        self.grain_info.flags = flags;
        self.commit(valid_slices)
    }

    /// Closes a grain that will never be complete: commits `valid_slices` with
    /// `GRAIN_FLAG_INVALID` set, so a reader waiting for the whole grain wakes and gets it flagged.
    /// Works on any open grain, the first grain of a fresh writer included. Like any commit of
    /// fewer than `total_slices`, it leaves the grain open in libmxl: the writer may open the next
    /// grain at once.
    pub fn commit_invalid(self, valid_slices: u16) -> Result<()> {
        let flags = self.grain_info.flags | GRAIN_FLAG_INVALID;
        self.commit_with_flags(valid_slices, flags)
    }

    pub fn commit(mut self, valid_slices: u16) -> Result<()> {
        self.committed_or_canceled = true;

        if valid_slices > self.grain_info.totalSlices {
            return Err(Error::Other(format!(
                "Valid slices {} cannot exceed total slices {}.",
                valid_slices, self.grain_info.totalSlices
            )));
        }
        self.grain_info.validSlices = valid_slices;

        unsafe {
            Error::from_status(
                self.writer
                    .context
                    .api
                    .flow_writer_commit_grain(self.writer.as_ptr(), &self.grain_info),
            )
        }
    }

    /// Please note that the behavior of canceling a grain writing is dependent on the behavior
    /// implemented in MXL itself. Particularly, if grain data has been mutated and then writing
    /// canceled, mutation will most likely stay in place, only head won't be updated, and readers
    /// notified.
    pub fn cancel(mut self) -> Result<()> {
        self.committed_or_canceled = true;

        unsafe {
            Error::from_status(
                self.writer
                    .context
                    .api
                    .flow_writer_cancel_grain(self.writer.as_ptr()),
            )
        }
    }
}

impl<'a> Drop for GrainWriteAccess<'a> {
    fn drop(&mut self) {
        if !self.committed_or_canceled
            && let Err(error) = unsafe {
                Error::from_status(
                    self.writer
                        .context
                        .api
                        .flow_writer_cancel_grain(self.writer.as_ptr()),
                )
            }
        {
            error!("Failed to cancel grain write on drop: {:?}", error);
        }
    }
}
