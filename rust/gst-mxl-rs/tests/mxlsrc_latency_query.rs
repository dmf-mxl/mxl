// SPDX-FileCopyrightText: 2026 Contributors to the Media eXchange Layer project.
// SPDX-License-Identifier: Apache-2.0

//! Integration test: `mxlsrc` answers a latency query while an element behind
//! it holds the CAPS event.
//!
//! A pipeline changing from PAUSED to PLAYING queries latency, and the elements
//! downstream pass that query up to `mxlsrc`. If one of them holds the CAPS
//! event until the pipeline is PLAYING, `mxlsrc` must still answer the query,
//! or the pipeline never starts. The test sends the query to `mxlsrc` directly,
//! because a sink does not pass it upstream before it has prerolled.

use std::sync::{Mutex, mpsc};
use std::thread;
use std::time::Duration;

#[macro_use]
mod common;

use common::{FRAME_PERIOD_NS, build_producer, init, skip_reason};
use gst::prelude::*;
use gstreamer as gst;

#[test]
fn latency_query_answered_while_caps_event_is_held() {
    init();
    const FACTORIES: &[&str] = &[
        "appsrc",
        "fakesink",
        "mxlsink",
        "mxlsrc",
        "queue",
        "st2038extractor",
    ];
    if let Some(reason) = skip_reason(FACTORIES) {
        skip!(reason);
    }

    let video_flow_id = uuid::Uuid::new_v4().to_string();
    let data_flow_id = uuid::Uuid::new_v4().to_string();
    let domain_guard = common::TestDomainGuard::new("latency_query_caps_held");
    let domain = domain_guard.domain();

    let (producer, appsrc, frame_bytes) = build_producer(&video_flow_id, &data_flow_id, &domain);
    producer
        .set_state(gst::State::Playing)
        .expect("producer Playing");
    for i in 0..4u64 {
        let mut buf = gst::Buffer::with_size(frame_bytes).expect("v210 buffer");
        {
            let b = buf.get_mut().expect("buffer mut");
            b.set_pts(gst::ClockTime::from_nseconds(i * FRAME_PERIOD_NS));
            b.set_duration(gst::ClockTime::from_nseconds(FRAME_PERIOD_NS));
        }
        appsrc.push_buffer(buf).expect("push v210 buffer");
    }

    let consumer_desc = format!(
        "mxlsrc name=src video-flow-id={video_flow_id} domain={domain} \
           ! fakesink name=sink"
    );
    let consumer = gst::parse::launch(&consumer_desc)
        .expect("parse consumer")
        .downcast::<gst::Pipeline>()
        .expect("consumer pipeline");
    let sink_pad = consumer
        .by_name("sink")
        .expect("fakesink")
        .static_pad("sink")
        .expect("fakesink sink pad");

    // Hold the first CAPS event in the streaming thread until the test releases it.
    let (held_tx, held_rx) = mpsc::channel::<()>();
    let (release_tx, release_rx) = mpsc::channel::<()>();
    let held_tx = Mutex::new(Some(held_tx));
    let release_rx = Mutex::new(release_rx);
    let probe = sink_pad
        .add_probe(gst::PadProbeType::EVENT_DOWNSTREAM, move |_, info| {
            if let Some(gst::PadProbeData::Event(event)) = &info.data
                && event.type_() == gst::EventType::Caps
                && let Some(held_tx) = held_tx.lock().unwrap().take()
            {
                let _ = held_tx.send(());
                let _ = release_rx.lock().unwrap().recv();
            }
            gst::PadProbeReturn::Ok
        })
        .expect("CAPS probe");

    consumer
        .set_state(gst::State::Playing)
        .expect("consumer Playing");
    held_rx
        .recv_timeout(Duration::from_secs(5))
        .expect("mxlsrc did not push CAPS within 5 s");

    let (answer_tx, answer_rx) = mpsc::channel();
    let query_thread = {
        let src = consumer.by_name("src").expect("mxlsrc");
        thread::spawn(move || {
            let mut query = gst::query::Latency::new();
            let _ = answer_tx.send(src.query(&mut query));
        })
    };
    let answered = answer_rx.recv_timeout(Duration::from_secs(1)).is_ok();

    release_tx.send(()).expect("release CAPS event");
    sink_pad.remove_probe(probe);
    query_thread.join().expect("latency query thread");
    producer.set_state(gst::State::Null).expect("producer Null");
    consumer.set_state(gst::State::Null).expect("consumer Null");

    assert!(
        answered,
        "latency query was not answered while the CAPS event was held"
    );
}
