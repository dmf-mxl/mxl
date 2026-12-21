// SPDX-FileCopyrightText: 2026 Contributors to the Media eXchange Layer project.
// SPDX-License-Identifier: Apache-2.0

use std::{
    cell::Cell,
    collections::HashSet,
    ffi::c_char,
    marker::PhantomData,
    mem::MaybeUninit,
    ptr,
    sync::{Arc, LazyLock, RwLock},
    time::{Duration, SystemTime, UNIX_EPOCH},
};

use crate::{
    Error, FlowInfo, Result,
    reader::{FlowReaderResource, get_config_info, get_flow_info},
    writer::FlowWriterResource,
};

/// Registry that defines the meaning of the data item type.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum EventRegistry {
    /// MXL namespaced data item types.
    Mxl,
    /// SMPTE data item types without an `0x` prefix.
    Smpte,
    /// Registry code not defined by these bindings.
    Unknown(u32),
}

impl From<u32> for EventRegistry {
    fn from(value: u32) -> Self {
        match value {
            mxl_sys::MXL_EVENT_REGISTRY_TYPE_MXL => Self::Mxl,
            mxl_sys::MXL_EVENT_REGISTRY_TYPE_SMPTE => Self::Smpte,
            other => Self::Unknown(other),
        }
    }
}

impl From<EventRegistry> for u32 {
    fn from(value: EventRegistry) -> Self {
        match value {
            EventRegistry::Mxl => mxl_sys::MXL_EVENT_REGISTRY_TYPE_MXL,
            EventRegistry::Smpte => mxl_sys::MXL_EVENT_REGISTRY_TYPE_SMPTE,
            EventRegistry::Unknown(code) => code,
        }
    }
}

/// Metadata for a complete Event or one fragment.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct EventMetadata {
    /// TAI nanoseconds since the epoch. Timestamps must be nondecreasing within a flow.
    pub timestamp_ns: u64,
    /// Registry for the data item type.
    pub registry: EventRegistry,
    /// Data item type bytes, up to 256, without NUL bytes.
    pub data_item_type: Vec<u8>,
    /// Byte offset within the logical Event. Use zero for a complete Event or first fragment.
    pub offset: u32,
    /// True for a complete Event or the final fragment.
    pub complete: bool,
    /// Source sequence index. Leave unset on normal writes so MXL assigns it.
    pub index: Option<u64>,
}

impl EventMetadata {
    /// Creates metadata for a complete Event with an index assigned on commit.
    pub fn new(
        timestamp_ns: u64,
        registry: EventRegistry,
        data_item_type: impl Into<Vec<u8>>,
    ) -> Self {
        Self {
            timestamp_ns,
            registry,
            data_item_type: data_item_type.into(),
            offset: 0,
            complete: true,
            index: None,
        }
    }
}

/// One Event queue entry. The payload remains valid across later reads.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct EventData {
    /// Metadata for this entry.
    pub metadata: EventMetadata,
    /// Bytes stored in this entry.
    pub payload: Vec<u8>,
}

// Native acquisitions may return aliases. Only typed Event handles reserve their address.
static CLAIMED_HANDLES: LazyLock<RwLock<HashSet<usize>>> = LazyLock::new(RwLock::default);

/// Keeps generic reader inspection from overlapping a typed Event reader on the same handle.
pub(super) fn inspect_reader<T>(
    handle: mxl_sys::FlowReader,
    inspect: impl FnOnce() -> Result<T>,
) -> Result<T> {
    let handles = CLAIMED_HANDLES.read().map_err(|_| Error::Internal)?;
    if handles.contains(&handle.addr()) {
        return Err(Error::Conflict);
    }
    inspect()
}

/// Reserves a native handle for a typed Event reader or writer.
struct EventHandleClaim(usize);

impl EventHandleClaim {
    fn acquire(address: usize) -> Result<Self> {
        let mut handles = CLAIMED_HANDLES.write().map_err(|_| Error::Internal)?;
        if !handles.insert(address) {
            return Err(Error::Conflict);
        }
        Ok(Self(address))
    }
}

impl Drop for EventHandleClaim {
    fn drop(&mut self) {
        if let Ok(mut handles) = CLAIMED_HANDLES.write() {
            handles.remove(&self.0);
        }
    }
}

/// Reads entries in queue order, starting at the oldest retained entry.
pub struct EventReader {
    _claim: EventHandleClaim,
    reader: Arc<FlowReaderResource>,
    payload_capacity: u32,
    _not_sync: PhantomData<Cell<()>>,
}

impl EventReader {
    pub(super) fn new(reader: Arc<FlowReaderResource>) -> Result<Self> {
        // SAFETY: The resource keeps the handle alive. Inspection checks access before calling MXL.
        let handle = unsafe { reader.as_ptr() };
        let config = inspect_reader(handle, || get_config_info(&reader.context, handle))?;
        let payload_capacity = config.event()?.eventPayloadSize;
        Ok(Self {
            _claim: EventHandleClaim::acquire(handle.addr())?,
            reader,
            payload_capacity,
            _not_sync: PhantomData,
        })
    }

    /// Returns the flow configuration and current runtime information.
    pub fn get_info(&self) -> Result<FlowInfo> {
        // SAFETY: The resource owns the only safe Rust reference allowed to operate the handle.
        get_flow_info(&self.reader.context, unsafe { self.reader.as_ptr() })
    }

    /// Waits up to `timeout` for the next entry. A timeout returns [`Error::OutOfRangeTooEarly`].
    /// An overrun returns [`Error::OutOfRangeTooLate`] and advances past lost entries.
    /// A timeout that exceeds the native clock range returns [`Error::InvalidArg`].
    pub fn read_event(&mut self, timeout: Duration) -> Result<EventData> {
        let timeout_ns = timeout.as_nanos();
        let now_ns = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .unwrap_or_default()
            .as_nanos();
        // The native deadline is the current realtime clock plus the timeout in signed nanoseconds.
        if now_ns + timeout_ns > i64::MAX as u128 {
            return Err(Error::InvalidArg);
        }
        self.read(Some(timeout_ns as u64))
    }

    /// Reads the next entry immediately. An empty queue returns [`Error::OutOfRangeTooEarly`].
    pub fn read_event_non_blocking(&mut self) -> Result<EventData> {
        self.read(None)
    }

    fn read(&mut self, timeout_ns: Option<u64>) -> Result<EventData> {
        let api = &self.reader.context.api;
        let mut info = MaybeUninit::<mxl_sys::EventInfo>::uninit();
        let mut payload = ptr::null_mut();
        // SAFETY: This reader owns the handle. Both outputs are writable for the call.
        let status = unsafe {
            let reader = self.reader.as_ptr();
            match timeout_ns {
                Some(timeout) => {
                    api.flow_reader_get_event(reader, timeout, info.as_mut_ptr(), &mut payload)
                }
                None => {
                    api.flow_reader_get_event_non_blocking(reader, info.as_mut_ptr(), &mut payload)
                }
            }
        };
        Error::from_status(status)?;
        // SAFETY: A successful read initializes the metadata.
        let info = unsafe { info.assume_init() };
        if info.eventSize > self.payload_capacity || payload.is_null() {
            return Err(Error::FlowInvalid);
        }
        // SAFETY: The native snapshot has this many bytes and stays valid until the next read.
        let payload =
            unsafe { std::slice::from_raw_parts(payload, info.eventSize as usize) }.to_vec();
        let metadata = EventMetadata {
            timestamp_ns: info.timestamp,
            registry: info.registryType.into(),
            data_item_type: info
                .dataItemType
                .into_iter()
                .take_while(|&byte| byte != 0)
                .map(|byte| byte.to_ne_bytes()[0])
                .collect(),
            offset: info.offset,
            complete: info.complete != 0,
            index: Some(info.index),
        };
        Ok(EventData { metadata, payload })
    }
}

/// Publishes complete Events or individual fragments.
/// The application must ensure one producer across all instances and processes.
pub struct EventWriter {
    _claim: EventHandleClaim,
    writer: Arc<FlowWriterResource>,
    payload_capacity: u32,
    _not_sync: PhantomData<Cell<()>>,
}

impl EventWriter {
    pub(super) fn new(writer: Arc<FlowWriterResource>, payload_capacity: u32) -> Result<Self> {
        // SAFETY: Reading the address calls no native operation on the handle.
        let handle = unsafe { writer.as_ptr() };
        Ok(Self {
            _claim: EventHandleClaim::acquire(handle.addr())?,
            writer,
            payload_capacity,
            _not_sync: PhantomData,
        })
    }

    /// Publishes one entry. If the commit fails, the open transaction is cancelled.
    /// Write fragments of one Event consecutively, ending with a complete fragment.
    pub fn write_event(&mut self, metadata: &EventMetadata, payload: &[u8]) -> Result<()> {
        let size = u32::try_from(payload.len()).map_err(|_| Error::InvalidArg)?;
        if size > self.payload_capacity
            || metadata.data_item_type.len() > 256
            || metadata.data_item_type.contains(&0)
            || metadata.index == Some(u64::MAX)
        {
            return Err(Error::InvalidArg);
        }

        let api = &self.writer.context.api;
        // SAFETY: This writer owns the handle for the entire transaction.
        let writer = unsafe { self.writer.as_ptr() };
        let mut info = MaybeUninit::<mxl_sys::EventInfo>::uninit();
        let mut staging = ptr::null_mut();
        // SAFETY: Both outputs are writable for the call.
        Error::from_status(unsafe {
            api.flow_writer_open_event(writer, info.as_mut_ptr(), &mut staging)
        })?;

        let result = if staging.is_null() {
            Err(Error::FlowInvalid)
        } else {
            // SAFETY: The open call initialized the metadata and returned a private buffer
            // with at least `size` bytes. The caller's slice cannot alias it.
            let mut info = unsafe { info.assume_init() };
            unsafe { ptr::copy_nonoverlapping(payload.as_ptr(), staging, payload.len()) };
            info.timestamp = metadata.timestamp_ns;
            info.registryType = metadata.registry.into();
            for (target, &byte) in info.dataItemType.iter_mut().zip(&metadata.data_item_type) {
                *target = c_char::from_ne_bytes([byte]);
            }
            info.eventSize = size;
            info.offset = metadata.offset;
            info.complete = u8::from(metadata.complete);
            if let Some(index) = metadata.index {
                info.index = index;
            }
            // SAFETY: The transaction is open and the metadata lives through the call.
            Error::from_status(unsafe { api.flow_writer_commit_event(writer, &info) })
        };
        let Err(commit_error) = result else {
            return Ok(());
        };
        // SAFETY: An unsuccessful commit leaves this writer's transaction open.
        if let Err(error) = Error::from_status(unsafe { api.flow_writer_cancel_event(writer) }) {
            tracing::error!(?error, "Failed to cancel Event write");
        }
        Err(commit_error)
    }
}
