// SPDX-FileCopyrightText: 2026 Contributors to the Media eXchange Layer project.
// SPDX-License-Identifier: Apache-2.0

//! `get_complete_grain` on a grain its writer gave up on: libmxl
//! flags the skipped grains MXL_GRAIN_FLAG_INVALID with validSlices 0 and hands them back at once.
//! The call must return that grain, flags set, within its timeout, not spin.

use std::time::{Duration, Instant};

use mxl::{GRAIN_FLAG_INVALID, MxlInstance, config::get_mxl_so_path};

const FLOW_ID: &str = "0e5c1d2a-4b3f-4c6d-9e8f-7a6b5c4d3e2f";
const FLOW: &str = r#"{"id":"0e5c1d2a-4b3f-4c6d-9e8f-7a6b5c4d3e2f","description":"grain-invalid","label":"grain-invalid",
 "format":"urn:x-nmos:format:video","media_type":"video/v210","grain_rate":{"numerator":50,"denominator":1},
 "frame_width":48,"frame_height":4,"interlace_mode":"progressive","colorspace":"BT709","parents":[],
 "tags":{"urn:x-nmos:tag:grouphint/v1.0":["grain-invalid:Video"]},
 "components":[{"name":"Y","width":48,"height":4,"bit_depth":10},{"name":"Cb","width":24,"height":4,"bit_depth":10},{"name":"Cr","width":24,"height":4,"bit_depth":10}]}"#;

struct Dir(String);
impl Drop for Dir {
    fn drop(&mut self) {
        let _ = std::fs::remove_dir_all(&self.0);
    }
}

#[test]
fn a_skipped_grain_comes_back_invalid_within_the_timeout() {
    let dir = Dir(format!(
        "/dev/shm/mxl_rust_unit_tests_domain_grain_invalid_{}",
        std::process::id()
    ));
    std::fs::create_dir_all(&dir.0).unwrap();
    let inst = MxlInstance::new(mxl::load_api(get_mxl_so_path()).unwrap(), &dir.0, "").unwrap();
    let (w, _, _) = inst.create_flow_writer(FLOW, None).unwrap();
    let gw = w.to_grain_writer().unwrap();
    let rate = mxl::Rational {
        numerator: 50,
        denominator: 1,
    };
    let n = inst.get_current_index(&rate);
    for i in [n, n + 3] {
        let g = gw.open_grain(i).unwrap();
        let s = g.total_slices();
        g.commit(s).unwrap();
    }
    let r = inst
        .create_flow_reader(FLOW_ID)
        .unwrap()
        .to_grain_reader()
        .unwrap();
    let t0 = Instant::now();
    let g = r
        .get_complete_grain(n + 1, Duration::from_millis(100))
        .expect("the skipped grain, flagged");
    assert!(
        t0.elapsed() < Duration::from_millis(100),
        "returned after {:?}",
        t0.elapsed()
    );
    assert_ne!(g.flags & GRAIN_FLAG_INVALID, 0, "flags {:#x}", g.flags);
    // a complete grain still comes back complete and valid
    let g = r
        .get_complete_grain(n + 3, Duration::from_millis(100))
        .unwrap();
    assert_eq!(g.flags & GRAIN_FLAG_INVALID, 0);
}
