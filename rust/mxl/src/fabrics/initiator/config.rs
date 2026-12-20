// SPDX-FileCopyrightText: 2026 Contributors to the Media eXchange Layer project.
// SPDX-License-Identifier: Apache-2.0

use crate::{
    Error, FlowReader,
    fabrics::{InterfaceConfig, TrafficClass},
};
use mxl_sys::types::{FabricsInitiatorConfig, FabricsInterfaceConfig, MXL_FABRICS_API_VERSION};

/// Configuration object required to set up an initiator.
pub struct Config<'a> {
    version: i32,
    interface: InterfaceConfig,
    pub(crate) flow_reader: &'a FlowReader,
    traffic_class: TrafficClass,
}

impl<'a> Config<'a> {
    pub fn new(interface: InterfaceConfig, flow_reader: &'a FlowReader) -> Self {
        Self {
            version: MXL_FABRICS_API_VERSION as i32,
            interface,
            flow_reader,
            traffic_class: TrafficClass::Unspec,
        }
    }

    /// Sets the traffic class of the initiator's endpoints (default: [TrafficClass::Unspec], the
    /// provider's default). On a reliable (verbs) connection this side's class marks the
    /// connection in both directions.
    pub fn with_traffic_class(mut self, traffic_class: TrafficClass) -> Self {
        self.traffic_class = traffic_class;
        self
    }

    /// The traffic class set with [Config::with_traffic_class].
    pub fn traffic_class(&self) -> TrafficClass {
        self.traffic_class
    }
}
impl<'a> TryFrom<&Config<'a>> for FabricsInitiatorConfig {
    type Error = Error;

    fn try_from(value: &Config) -> Result<Self, Self::Error> {
        Ok(Self {
            version: value.version,
            interface: FabricsInterfaceConfig::try_from(&value.interface)?,
            reader: value.flow_reader.inner(),
            trafficClass: value.traffic_class.raw()?,
        })
    }
}
