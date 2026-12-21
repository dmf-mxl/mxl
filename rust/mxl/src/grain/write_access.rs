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

    /// The grain's flags, as read when the grain was opened.
    pub fn flags(&self) -> u32 {
        self.grain_info.flags
    }

    /// Commits the grain with `flags` as its flags. `commit` keeps the flags the grain was
    /// opened with.
    pub fn commit_with_flags(mut self, valid_slices: u16, flags: u32) -> Result<()> {
        self.grain_info.flags = flags;
        self.commit(valid_slices)
    }

    /// Closes a grain the writer cannot finish: commits it with `GRAIN_FLAG_INVALID` set and its
    /// valid slices as they are. Waiting readers wake at once and get the grain flagged. This also
    /// works on the first grain of a fresh writer, which libmxl does not flag by itself when the
    /// writer moves on.
    pub fn commit_invalid(self) -> Result<()> {
        let flags = self.grain_info.flags | GRAIN_FLAG_INVALID;
        let valid_slices = self.grain_info.validSlices;
        self.commit_with_flags(valid_slices, flags)
    }

    /// Commits `valid_slices` with the flags the grain was opened with. A grain reopened after it
    /// was flagged invalid stays flagged: use `commit_with_flags` to clear the flag.
    pub fn commit(mut self, valid_slices: u16) -> Result<()> {
        if valid_slices > self.grain_info.totalSlices {
            // Not committed: dropping `self` cancels the grain.
            return Err(Error::Other(format!(
                "Valid slices {} cannot exceed total slices {}.",
                valid_slices, self.grain_info.totalSlices
            )));
        }
        self.committed_or_canceled = true;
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
