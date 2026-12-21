// SPDX-FileCopyrightText: 2026 Contributors to the Media eXchange Layer project.
// SPDX-License-Identifier: Apache-2.0

mod common;

use std::time::Duration;

use common::{read_flow_def, setup_test};
use mxl::{
    DataFormat, Error, EventMetadata, EventRegistry,
    flowdef::{FlowDef, FlowDefDetails},
};
use serde_json::{Value, json};

/// Builds the minimal Event definition accepted by the native writer.
fn event_definition(rate: u32) -> Value {
    json!({
        "id": uuid::Uuid::new_v4(),
        "format": "urn:x-nmos:format:event",
        "label": "Test events",
        "grain_rate": {"numerator": rate, "denominator": 1},
        "tags": {"urn:x-nmos:tag:grouphint/v1.0": ["tests:Events"]}
    })
}

/// Both Event format names parse as the same variant and serialize with the canonical name.
#[test]
fn typed_event_definition_accepts_both_formats() {
    let mut json: Value =
        serde_json::from_str(&read_flow_def("lib/tests/data/event_flow.json")).unwrap();
    for format in ["urn:x-nmos:format:event", "urn:x-nmos:format:data.event"] {
        json["format"] = format.into();
        let definition: FlowDef = serde_json::from_value(json.clone()).unwrap();
        let FlowDefDetails::Event(details) = &definition.details else {
            panic!("expected an Event definition");
        };
        assert_eq!(details.grain_rate.numerator, 1000);
        let encoded = serde_json::to_value(definition).unwrap();
        assert_eq!(encoded["format"], "urn:x-nmos:format:event");
        assert!(encoded.get("media_type").is_none());
    }
}

/// Exercises both Event read methods and checks that failed writes leave the queue usable.
#[test]
fn event_entries_round_trip_with_fragments_and_source_index() {
    let (instance, _domain) = setup_test("event_round_trip");
    let definition = read_flow_def("lib/tests/data/event_flow.json");
    let (writer, config, created) = instance.create_flow_writer(&definition, None).unwrap();
    assert!(created);
    let flow_id = config.common().id().to_string();
    assert_eq!(config.common().data_format(), DataFormat::Event);
    let rate = config.common().grain_rate().unwrap();
    assert_eq!((rate.numerator, rate.denominator), (1000, 1));
    // Event queue geometry and audio geometry share a union. Event flows must reject audio access.
    assert!(config.continuous().is_err());
    let capacity = config.event().unwrap().eventPayloadSize as usize;
    assert!(capacity > 0);

    assert!(
        instance
            .create_flow_reader(&flow_id)
            .unwrap()
            .to_samples_reader()
            .is_err()
    );
    let mut reader = instance
        .create_flow_reader(&flow_id)
        .unwrap()
        .to_event_reader()
        .unwrap();
    let mut writer = writer.to_event_writer().unwrap();
    // An unrepresentable timeout is an invalid argument. A valid wait on an empty queue expires.
    assert!(matches!(
        reader.read_event(Duration::MAX),
        Err(Error::InvalidArg)
    ));
    assert!(matches!(
        reader.read_event(Duration::from_millis(1)),
        Err(Error::OutOfRangeTooEarly)
    ));

    // Reject a payload above the entry capacity and allow a valid zero-byte event immediately after.
    let metadata = EventMetadata::new(10, EventRegistry::Mxl, b"x-mxl:test");
    assert!(matches!(
        writer.write_event(&metadata, &vec![0; capacity + 1]),
        Err(Error::InvalidArg)
    ));
    writer.write_event(&metadata, &[]).unwrap();
    let empty = reader.read_event_non_blocking().unwrap();
    assert!(empty.payload.is_empty());
    assert_eq!(empty.metadata.index, Some(0));
    assert!(empty.metadata.complete);

    // The native commit rejects a decreasing timestamp. The head stays put and the next write succeeds.
    let earlier = EventMetadata::new(9, EventRegistry::Mxl, b"x-mxl:test");
    assert!(matches!(
        writer.write_event(&earlier, b"not published"),
        Err(Error::InvalidArg)
    ));
    assert_eq!(reader.get_info().unwrap().runtime.head_index(), 0);

    // A full data item type field has no terminating NUL. The read must preserve all 256 bytes.
    let mut fragment = EventMetadata::new(11, EventRegistry::Smpte, vec![b'1'; 256]);
    fragment.complete = false;
    writer.write_event(&fragment, b"first").unwrap();
    let first = reader.read_event(Duration::from_secs(1)).unwrap();
    assert_eq!(first.metadata.index, Some(1));
    assert!(!first.metadata.complete);
    assert_eq!(first.metadata.registry, EventRegistry::Smpte);
    assert_eq!(first.metadata.data_item_type, fragment.data_item_type);

    // Fragments can share a timestamp. The final fragment preserves its source index
    // while the runtime head tracks the local queue position.
    fragment.offset = 5;
    fragment.complete = true;
    fragment.index = Some(73);
    writer.write_event(&fragment, b"last").unwrap();
    let last = reader.read_event_non_blocking().unwrap();
    assert_eq!(last.metadata, fragment);
    assert_eq!(last.payload, b"last");
    // A later read can reuse the native buffer, so the first Rust payload must own its bytes.
    assert_eq!(first.payload, b"first");
    assert_eq!(reader.get_info().unwrap().runtime.head_index(), 2);
}

/// Checks that typed Event wrappers protect reused native handles and recover after an overrun.
#[test]
fn event_handle_reuse_and_overrun() {
    let (instance, _domain) = setup_test("event_overrun");
    let definition = event_definition(10);
    let flow_id = definition["id"].as_str().unwrap();
    let definition = definition.to_string();
    let (writer, config, _) = instance.create_flow_writer(&definition, None).unwrap();
    let mut writer = writer.to_event_writer().unwrap();
    // Reopening through the same instance can return aliases. A second typed wrapper is rejected.
    let (writer_alias, _, _) = instance
        .clone()
        .create_flow_writer(&definition, None)
        .unwrap();
    assert!(matches!(
        writer_alias.to_event_writer(),
        Err(Error::Conflict)
    ));
    let mut reader = instance
        .create_flow_reader(flow_id)
        .unwrap()
        .to_event_reader()
        .unwrap();
    let reader_alias = instance.clone().create_flow_reader(flow_id).unwrap();
    // Generic inspection must also respect the active Event reader's access to the handle.
    assert!(matches!(reader_alias.get_info(), Err(Error::Conflict)));
    assert!(matches!(
        reader_alias.to_event_reader(),
        Err(Error::Conflict)
    ));

    // Write one more entry than the queue can retain while the reader is idle.
    // The overrun moves the cursor to the oldest retained entry for the retry.
    let metadata = EventMetadata::new(1, EventRegistry::Mxl, b"x-mxl:test");
    writer.write_event(&metadata, b"initial").unwrap();

    for _ in 0..config.event().unwrap().eventCount {
        writer.write_event(&metadata, b"replacement").unwrap();
    }
    assert!(matches!(
        reader.read_event_non_blocking(),
        Err(Error::OutOfRangeTooLate)
    ));
    assert_eq!(
        reader.read_event_non_blocking().unwrap().metadata.index,
        Some(1)
    );
    // The generic alias keeps the native cursor alive when the typed reader is dropped.
    let reader_alias = instance.create_flow_reader(flow_id).unwrap();
    drop(reader);
    let mut reopened = reader_alias.to_event_reader().unwrap();
    assert_eq!(
        reopened.read_event_non_blocking().unwrap().metadata.index,
        Some(2)
    );
}
