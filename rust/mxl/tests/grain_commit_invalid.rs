// SPDX-FileCopyrightText: 2026 Contributors to the Media eXchange Layer project.
// SPDX-License-Identifier: Apache-2.0

//! A writer closes a grain it cannot finish with `GrainWriteAccess::commit_invalid`: the grain is
//! committed with MXL_GRAIN_FLAG_INVALID, and a reader waiting for the whole grain wakes and gets
//! it flagged. This also works on the first grain of a fresh writer, where no whole grain was
//! committed before.

#[allow(dead_code)] // each test binary uses part of the shared helper
mod common;

use std::time::{Duration, Instant};

use common::setup_test;
use mxl::{GRAIN_FLAG_INVALID, GrainWriter};

const TIMEOUT: Duration = Duration::from_secs(2);
const WRITER_DELAY: Duration = Duration::from_millis(100);

fn flow_def(id: &str) -> String {
    format!(
        r#"{{"id":"{id}","description":"grain-commit-invalid","label":"grain-commit-invalid",
 "format":"urn:x-nmos:format:video","media_type":"video/v210","grain_rate":{{"numerator":50,"denominator":1}},
 "frame_width":48,"frame_height":4,"interlace_mode":"progressive","colorspace":"BT709","parents":[],
 "tags":{{"urn:x-nmos:tag:grouphint/v1.0":["grain-commit-invalid:Video"]}},
 "components":[{{"name":"Y","width":48,"height":4,"bit_depth":10}},{{"name":"Cb","width":24,"height":4,"bit_depth":10}},{{"name":"Cr","width":24,"height":4,"bit_depth":10}}]}}"#
    )
}

fn commit_whole(gw: &GrainWriter, index: u64) {
    let g = gw.open_grain(index).unwrap();
    let s = g.total_slices();
    g.commit(s).unwrap();
}

#[test]
fn a_partial_grain_closed_invalid_wakes_a_waiting_reader() {
    const FLOW_ID: &str = "5b0f3c2e-6d1a-4e8b-9f2c-3a4d5e6f7a81";
    let (inst, _domain) = setup_test("grain_commit_invalid_partial");
    let (w, _, _) = inst.create_flow_writer(&flow_def(FLOW_ID), None).unwrap();
    let gw = w.to_grain_writer().unwrap();
    let rate = mxl::Rational {
        numerator: 50,
        denominator: 1,
    };
    let n = inst.get_current_index(&rate);
    commit_whole(&gw, n);
    // grain n + 1: two of its slices arrive, then the rest never does
    let g = gw.open_grain(n + 1).unwrap();
    assert!(g.total_slices() > 2);
    g.commit(2).unwrap();

    let r = inst
        .create_flow_reader(FLOW_ID)
        .unwrap()
        .to_grain_reader()
        .unwrap();
    let writer = std::thread::spawn(move || {
        std::thread::sleep(WRITER_DELAY);
        // opened again, the grain keeps its progress (2 slices); close it as INVALID
        let g = gw.open_grain(n + 1).unwrap();
        assert_eq!(g.valid_slices(), 2);
        assert_eq!(g.flags() & GRAIN_FLAG_INVALID, 0);
        g.commit_invalid().unwrap();
        let info = gw.get_grain_info(n + 1).unwrap();
        assert_eq!(info.validSlices, 2);
        assert_ne!(
            info.flags & GRAIN_FLAG_INVALID,
            0,
            "flags {:#x}",
            info.flags
        );
        gw
    });
    let t0 = Instant::now();
    let g = r
        .get_complete_grain(n + 1, TIMEOUT)
        .expect("the grain, flagged");
    assert!(t0.elapsed() < TIMEOUT, "returned after {:?}", t0.elapsed());
    assert_eq!(g.index, n + 1);
    assert_ne!(g.flags & GRAIN_FLAG_INVALID, 0, "flags {:#x}", g.flags);
    let gw = writer.join().unwrap();

    // the writer goes on with the next grain, which comes back whole and valid
    commit_whole(&gw, n + 2);
    let g = r.get_complete_grain(n + 2, TIMEOUT).unwrap();
    assert_eq!(g.flags & GRAIN_FLAG_INVALID, 0);
    // and grain n + 1 stays flagged
    let g = r.get_grain_non_blocking(n + 1).unwrap();
    assert_ne!(g.flags & GRAIN_FLAG_INVALID, 0, "flags {:#x}", g.flags);
}

#[test]
fn the_first_grain_of_a_fresh_writer_can_be_closed_invalid() {
    const FLOW_ID: &str = "8c1e4d3f-7a2b-4c9d-8e1f-2b3c4d5e6f72";
    let (inst, _domain) = setup_test("grain_commit_invalid_first");
    let (w, _, _) = inst.create_flow_writer(&flow_def(FLOW_ID), None).unwrap();
    let gw = w.to_grain_writer().unwrap();
    let rate = mxl::Rational {
        numerator: 50,
        denominator: 1,
    };
    let n = inst.get_current_index(&rate);

    // No whole grain was ever committed: the writer's first grain gets one slice, then is given
    // up. (A reader cannot wait on a flow before its first commit: libmxl answers TOO_LATE while
    // headIndex is still MXL_UNDEFINED_INDEX.)
    let g = gw.open_grain(n).unwrap();
    g.commit(1).unwrap();

    let r = inst
        .create_flow_reader(FLOW_ID)
        .unwrap()
        .to_grain_reader()
        .unwrap();
    let writer = std::thread::spawn(move || {
        std::thread::sleep(WRITER_DELAY);
        let g = gw.open_grain(n).unwrap();
        assert_eq!(g.valid_slices(), 1);
        g.commit_invalid().unwrap();
        gw
    });
    let t0 = Instant::now();
    let g = r
        .get_complete_grain(n, TIMEOUT)
        .expect("the first grain, flagged");
    assert!(t0.elapsed() < TIMEOUT, "returned after {:?}", t0.elapsed());
    assert_eq!(g.index, n);
    assert_ne!(g.flags & GRAIN_FLAG_INVALID, 0, "flags {:#x}", g.flags);
    let gw = writer.join().unwrap();

    // a grain closed invalid with no slice at all, straight after open, also wakes the reader
    let writer = std::thread::spawn(move || {
        std::thread::sleep(WRITER_DELAY);
        gw.open_grain(n + 1).unwrap().commit_invalid().unwrap();
        gw
    });
    let g = r
        .get_complete_grain(n + 1, TIMEOUT)
        .expect("the empty grain, flagged");
    assert_ne!(g.flags & GRAIN_FLAG_INVALID, 0, "flags {:#x}", g.flags);
    let gw = writer.join().unwrap();

    // the next grain opens clean (no flag carried over) and comes back whole and valid
    let g = gw.open_grain(n + 2).unwrap();
    assert_eq!(g.flags() & GRAIN_FLAG_INVALID, 0);
    let s = g.total_slices();
    g.commit(s).unwrap();
    let g = r.get_complete_grain(n + 2, TIMEOUT).unwrap();
    assert_eq!(g.flags & GRAIN_FLAG_INVALID, 0);

    // the ring slot of grain n + 1, reused by a later index, opens clean too
    let ring = r.get_config_info().unwrap().discrete().unwrap().grainCount as u64;
    for i in n + 3..=n + 1 + ring {
        let g = gw.open_grain(i).unwrap();
        if i == n + 1 + ring {
            assert_eq!(g.flags() & GRAIN_FLAG_INVALID, 0, "slot of n + 1 at {i}");
        }
        let s = g.total_slices();
        g.commit(s).unwrap();
    }
}

#[test]
fn a_commit_over_the_total_slices_fails_and_cancels() {
    const FLOW_ID: &str = "1f3e5d70-9c4b-4a8e-b1d2-4e5f6a7b8c94";
    let (inst, _domain) = setup_test("grain_commit_over_total");
    let (w, _, _) = inst.create_flow_writer(&flow_def(FLOW_ID), None).unwrap();
    let gw = w.to_grain_writer().unwrap();
    let rate = mxl::Rational {
        numerator: 50,
        denominator: 1,
    };
    let n = inst.get_current_index(&rate);
    let g = gw.open_grain(n).unwrap();
    let s = g.total_slices();
    assert!(g.commit(s + 1).is_err());
    // the failed grain was cancelled on drop, so the writer can open it again
    let g = gw.open_grain(n).unwrap();
    g.commit(s).unwrap();
}

#[test]
fn commit_with_flags_clears_the_flag_of_a_reopened_grain() {
    const FLOW_ID: &str = "9d2f5e40-8b3c-4dae-9f20-3c4d5e6f7a83";
    let (inst, _domain) = setup_test("grain_commit_with_flags");
    let (w, _, _) = inst.create_flow_writer(&flow_def(FLOW_ID), None).unwrap();
    let gw = w.to_grain_writer().unwrap();
    let rate = mxl::Rational {
        numerator: 50,
        denominator: 1,
    };
    let n = inst.get_current_index(&rate);
    gw.open_grain(n).unwrap().commit_invalid().unwrap();
    // opened again, the flag stays: a plain commit keeps it
    let g = gw.open_grain(n).unwrap();
    assert_ne!(g.flags() & GRAIN_FLAG_INVALID, 0);
    g.commit(0).unwrap();
    assert_ne!(gw.get_grain_info(n).unwrap().flags & GRAIN_FLAG_INVALID, 0);
    // commit_with_flags sets the flags as given
    let g = gw.open_grain(n).unwrap();
    let s = g.total_slices();
    g.commit_with_flags(s, 0).unwrap();
    let r = inst
        .create_flow_reader(FLOW_ID)
        .unwrap()
        .to_grain_reader()
        .unwrap();
    let g = r.get_complete_grain(n, TIMEOUT).unwrap();
    assert_eq!(g.flags & GRAIN_FLAG_INVALID, 0);
}

#[test]
fn commit_with_flags_sets_the_invalid_flag_and_wakes_a_waiting_reader() {
    const FLOW_ID: &str = "2a4c6e81-0d5b-4f9a-8c3e-5f6a7b8c9d05";
    let (inst, _domain) = setup_test("grain_commit_with_flags_invalid");
    let (w, _, _) = inst.create_flow_writer(&flow_def(FLOW_ID), None).unwrap();
    let gw = w.to_grain_writer().unwrap();
    let rate = mxl::Rational {
        numerator: 50,
        denominator: 1,
    };
    let n = inst.get_current_index(&rate);
    commit_whole(&gw, n);
    let g = gw.open_grain(n + 1).unwrap();
    g.commit(1).unwrap();
    let r = inst
        .create_flow_reader(FLOW_ID)
        .unwrap()
        .to_grain_reader()
        .unwrap();
    let writer = std::thread::spawn(move || {
        std::thread::sleep(WRITER_DELAY);
        let g = gw.open_grain(n + 1).unwrap();
        let flags = g.flags() | GRAIN_FLAG_INVALID;
        g.commit_with_flags(1, flags).unwrap();
        gw
    });
    let t0 = Instant::now();
    let g = r.get_complete_grain(n + 1, TIMEOUT).unwrap();
    let waited = t0.elapsed();
    let gw = writer.join().unwrap();
    assert!(waited < TIMEOUT, "waited {waited:?}");
    assert_eq!(g.index, n + 1);
    assert_ne!(g.flags & GRAIN_FLAG_INVALID, 0, "flags {:#x}", g.flags);
    let info = gw.get_grain_info(n + 1).unwrap();
    assert_eq!(info.validSlices, 1);
    assert_ne!(info.flags & GRAIN_FLAG_INVALID, 0);
}
