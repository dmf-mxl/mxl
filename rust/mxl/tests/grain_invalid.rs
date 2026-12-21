// SPDX-FileCopyrightText: 2026 Contributors to the Media eXchange Layer project.
// SPDX-License-Identifier: Apache-2.0

//! `get_complete_grain` and grains that are not complete: it must wait (not spin) for a partial
//! grain, return it once the writer completes it, time out on one that stays partial, and return
//! a grain the writer gave up on (flagged MXL_GRAIN_FLAG_INVALID) at once.

#[allow(dead_code)] // each test binary uses part of the shared helper
mod common;

use std::time::{Duration, Instant};

use common::setup_test;
use mxl::{Error, GRAIN_FLAG_INVALID, GrainWriter, MxlInstance};

const FLOW_ID: &str = "0e5c1d2a-4b3f-4c6d-9e8f-7a6b5c4d3e2f";
const FLOW: &str = r#"{"id":"0e5c1d2a-4b3f-4c6d-9e8f-7a6b5c4d3e2f","description":"grain-invalid","label":"grain-invalid",
 "format":"urn:x-nmos:format:video","media_type":"video/v210","grain_rate":{"numerator":50,"denominator":1},
 "frame_width":48,"frame_height":4,"interlace_mode":"progressive","colorspace":"BT709","parents":[],
 "tags":{"urn:x-nmos:tag:grouphint/v1.0":["grain-invalid:Video"]},
 "components":[{"name":"Y","width":48,"height":4,"bit_depth":10},{"name":"Cb","width":24,"height":4,"bit_depth":10},{"name":"Cr","width":24,"height":4,"bit_depth":10}]}"#;

const RATE: mxl::Rational = mxl::Rational {
    numerator: 50,
    denominator: 1,
};

fn writer(inst: &MxlInstance) -> GrainWriter {
    let (w, _, _) = inst.create_flow_writer(FLOW, None).unwrap();
    w.to_grain_writer().unwrap()
}

fn commit(gw: &GrainWriter, index: u64, slices: Option<u16>) {
    let g = gw.open_grain(index).unwrap();
    let s = slices.unwrap_or_else(|| g.total_slices());
    g.commit(s).unwrap();
}

#[test]
fn a_skipped_grain_comes_back_invalid_within_the_timeout() {
    let (inst, _domain) = setup_test("grain_invalid_skipped");
    let gw = writer(&inst);
    let n = inst.get_current_index(&RATE);
    for i in [n, n + 3] {
        commit(&gw, i, None);
    }
    let r = inst
        .create_flow_reader(FLOW_ID)
        .unwrap()
        .to_grain_reader()
        .unwrap();
    // A long timeout: the call must come back well before it, without waiting for it.
    let t0 = Instant::now();
    let g = r
        .get_complete_grain(n + 1, Duration::from_secs(5))
        .expect("the skipped grain, flagged");
    assert!(
        t0.elapsed() < Duration::from_secs(1),
        "returned after {:?}",
        t0.elapsed()
    );
    assert!(g.is_invalid(), "flags {:#x}", g.flags);
    assert_eq!(g.index, n + 1);
    // a complete grain still comes back complete and valid
    let g = r
        .get_complete_grain(n + 3, Duration::from_millis(100))
        .unwrap();
    assert!(!g.is_invalid());
}

#[test]
fn a_partial_grain_is_returned_once_the_writer_completes_it() {
    let (inst, _domain) = setup_test("grain_invalid_partial_completes");
    let gw = writer(&inst);
    let n = inst.get_current_index(&RATE);
    commit(&gw, n, Some(1));
    let r = inst
        .create_flow_reader(FLOW_ID)
        .unwrap()
        .to_grain_reader()
        .unwrap();
    std::thread::scope(|s| {
        let waiter = s.spawn(move || {
            let t0 = Instant::now();
            let g = r.get_complete_grain(n, Duration::from_secs(2)).unwrap();
            (t0, Instant::now(), g.index, g.flags)
        });
        std::thread::sleep(Duration::from_millis(50));
        let before_commit = Instant::now();
        commit(&gw, n, None);
        let (called, returned, index, flags) = waiter.join().unwrap();
        assert!(
            returned >= before_commit,
            "returned the partial grain {:?} before the commit",
            before_commit - returned
        );
        assert!(
            returned - called < Duration::from_secs(2),
            "missed the wake-up"
        );
        assert_eq!(index, n);
        assert_eq!(flags & GRAIN_FLAG_INVALID, 0, "flags {flags:#x}");
    });
}

#[test]
fn a_grain_that_stays_partial_times_out() {
    let (inst, _domain) = setup_test("grain_invalid_partial_times_out");
    let gw = writer(&inst);
    let n = inst.get_current_index(&RATE);
    commit(&gw, n, Some(1));
    let r = inst
        .create_flow_reader(FLOW_ID)
        .unwrap()
        .to_grain_reader()
        .unwrap();
    let t0 = Instant::now();
    let res = r.get_complete_grain(n, Duration::from_millis(100));
    let waited = t0.elapsed();
    assert!(
        matches!(res, Err(Error::OutOfRangeTooEarly)),
        "{:?}",
        res.map(|g| g.flags)
    );
    assert!(
        waited >= Duration::from_millis(90),
        "gave up after {waited:?}"
    );
    assert!(waited < Duration::from_secs(1), "waited {waited:?}");
}

#[test]
fn a_waiting_reader_gets_the_grain_flagged_when_the_writer_moves_past_it() {
    let (inst, _domain) = setup_test("grain_invalid_abandoned_while_waiting");
    let gw = writer(&inst);
    let n = inst.get_current_index(&RATE);
    commit(&gw, n, None);
    commit(&gw, n + 1, Some(1));
    let r = inst
        .create_flow_reader(FLOW_ID)
        .unwrap()
        .to_grain_reader()
        .unwrap();
    std::thread::scope(|s| {
        let waiter = s.spawn(move || {
            let t0 = Instant::now();
            let g = r.get_complete_grain(n + 1, Duration::from_secs(2)).unwrap();
            (t0, Instant::now(), g.index, g.flags)
        });
        std::thread::sleep(Duration::from_millis(50));
        let before_move = Instant::now();
        // the writer gives up on n + 1 and goes on with n + 2
        commit(&gw, n + 2, None);
        let (called, returned, index, flags) = waiter.join().unwrap();
        assert!(
            returned >= before_move,
            "returned before the writer moved on"
        );
        assert!(
            returned - called < Duration::from_secs(2),
            "missed the wake-up"
        );
        assert_eq!(index, n + 1);
        assert_ne!(flags & GRAIN_FLAG_INVALID, 0, "flags {flags:#x}");
    });
}
