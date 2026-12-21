// SPDX-FileCopyrightText: 2025-2026 Contributors to the Media eXchange Layer project.
// SPDX-License-Identifier: Apache-2.0

mod api;
mod error;
mod event;
mod flow;
mod grain;
mod instance;
mod samples;

pub mod config;

pub use api::{MxlApi, Version, get_version, is_tmp_fs, load_api};
pub use error::{Error, Result};
pub use event::{EventData, EventMetadata, EventReader, EventRegistry, EventWriter};
pub use flow::{reader::FlowReader, writer::FlowWriter, *};
pub use grain::{
    data::*, reader::GrainReader, write_access::GrainWriteAccess, writer::GrainWriter,
};
pub use instance::MxlInstance;
pub const MXL_DATA_FORMAT_GRAIN_SIZE: usize = mxl_sys::MXL_DATA_FORMAT_GRAIN_SIZE as usize;
pub use mxl_sys::Rational;
pub use samples::{
    data::*, reader::SamplesReader, write_access::SamplesWriteAccess, writer::SamplesWriter,
};

#[cfg(feature = "mxl-fabrics-ofi")]
pub mod fabrics;
#[cfg(feature = "mxl-fabrics-ofi")]
pub use api::{MxlFabricsApi, load_fabrics_api};
