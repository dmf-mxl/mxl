// SPDX-FileCopyrightText: 2026 Contributors to the Media eXchange Layer project.
// SPDX-License-Identifier: Apache-2.0

use mxl_sys::types::{
    MXL_FABRICS_TC_BEST_EFFORT, MXL_FABRICS_TC_BULK_DATA, MXL_FABRICS_TC_DEDICATED_ACCESS,
    MXL_FABRICS_TC_DSCP_FLAG, MXL_FABRICS_TC_LOW_LATENCY, MXL_FABRICS_TC_NETWORK_CTRL,
    MXL_FABRICS_TC_SCAVENGER, MXL_FABRICS_TC_UNSPEC,
};

use crate::Error;

/// Traffic class of a target's or an initiator's endpoints (`mxlFabricsTrafficClass`, handed to
/// libfabric as `fi_tx_attr::tclass`). What a provider makes of it is the provider's: see
/// `mxlFabricsTrafficClass` in `mxl/fabrics.h`. On a reliable (verbs) connection only the
/// initiator's class counts. On tcp, [TrafficClass::BulkData] turns `TCP_NODELAY` off.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
#[non_exhaustive]
pub enum TrafficClass {
    /// The provider's (and the host's) default. Not the same as `Dscp(0)`.
    #[default]
    Unspec,
    /// `MXL_FABRICS_TC_BEST_EFFORT` (`FI_TC_BEST_EFFORT`).
    BestEffort,
    /// `MXL_FABRICS_TC_LOW_LATENCY` (`FI_TC_LOW_LATENCY`).
    LowLatency,
    /// `MXL_FABRICS_TC_DEDICATED_ACCESS` (`FI_TC_DEDICATED_ACCESS`).
    DedicatedAccess,
    /// `MXL_FABRICS_TC_BULK_DATA` (`FI_TC_BULK_DATA`).
    BulkData,
    /// `MXL_FABRICS_TC_SCAVENGER` (`FI_TC_SCAVENGER`).
    Scavenger,
    /// `MXL_FABRICS_TC_NETWORK_CTRL` (`FI_TC_NETWORK_CTRL`).
    NetworkCtrl,
    /// A raw DSCP, 0..=63 (e.g. 34 = AF41). `Dscp(0)` asks for DSCP 0.
    Dscp(u8),
}

impl TrafficClass {
    /// The value of the config's `trafficClass` field.
    pub(crate) fn raw(self) -> Result<u32, Error> {
        Ok(match self {
            TrafficClass::Unspec => MXL_FABRICS_TC_UNSPEC,
            TrafficClass::BestEffort => MXL_FABRICS_TC_BEST_EFFORT,
            TrafficClass::LowLatency => MXL_FABRICS_TC_LOW_LATENCY,
            TrafficClass::DedicatedAccess => MXL_FABRICS_TC_DEDICATED_ACCESS,
            TrafficClass::BulkData => MXL_FABRICS_TC_BULK_DATA,
            TrafficClass::Scavenger => MXL_FABRICS_TC_SCAVENGER,
            TrafficClass::NetworkCtrl => MXL_FABRICS_TC_NETWORK_CTRL,
            TrafficClass::Dscp(dscp) if dscp <= 63 => MXL_FABRICS_TC_DSCP_FLAG | u32::from(dscp),
            TrafficClass::Dscp(dscp) => {
                return Err(Error::Other(format!(
                    "DSCP {dscp} is out of range: a DSCP is 0..=63"
                )));
            }
        })
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn unspec_is_zero_and_default() {
        assert_eq!(TrafficClass::default(), TrafficClass::Unspec);
        assert_eq!(TrafficClass::Unspec.raw().unwrap(), 0);
    }

    #[test]
    fn dscp_carries_the_flag_and_the_code_point() {
        assert_eq!(TrafficClass::Dscp(34).raw().unwrap(), 0x100 | 34);
        assert_eq!(TrafficClass::Dscp(10).raw().unwrap(), 0x100 | 10);
        assert_eq!(TrafficClass::Dscp(0).raw().unwrap(), 0x100);
        assert_eq!(TrafficClass::Dscp(63).raw().unwrap(), 0x100 | 63);
        assert!(TrafficClass::Dscp(64).raw().is_err());
    }

    #[test]
    fn labels_are_the_header_values() {
        assert_eq!(TrafficClass::BestEffort.raw().unwrap(), 1);
        assert_eq!(TrafficClass::LowLatency.raw().unwrap(), 2);
        assert_eq!(TrafficClass::DedicatedAccess.raw().unwrap(), 3);
        assert_eq!(TrafficClass::BulkData.raw().unwrap(), 4);
        assert_eq!(TrafficClass::Scavenger.raw().unwrap(), 5);
        assert_eq!(TrafficClass::NetworkCtrl.raw().unwrap(), 6);
    }
}
