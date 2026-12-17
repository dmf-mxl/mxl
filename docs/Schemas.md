<!-- SPDX-FileCopyrightText: 2026 Contributors to the Media eXchange Layer project. -->
<!-- SPDX-License-Identifier: CC-BY-4.0 -->

# JSON Schemas

The `schemas` directory has JSON Schemas for the JSON files in an MXL domain. Applications that do not use the MXL SDK, such as a domain monitor, can use them to check these files.

| Schema | Describes |
| --- | --- |
| [`flow_def.json`](https://github.com/dmf-mxl/mxl/blob/main/schemas/flow_def.json) | `${mxlDomain}/${flowId}.mxl-flow/flow_def.json`, and the flow definition passed to `mxlCreateFlowWriter` |
| [`domain_def.json`](https://github.com/dmf-mxl/mxl/blob/main/schemas/domain_def.json) | `${mxlDomain}/domain_def.json` |
| [`domain_options.json`](https://github.com/dmf-mxl/mxl/blob/main/schemas/domain_options.json) | `${mxlDomain}/options.json`, described in [Configuration](Configuration.md) |

The schemas use JSON Schema draft-04, the same draft as the AMWA NMOS schemas.

To check a file with the Python `jsonschema` package, give the `schemas` directory as the base URI so that the validator finds the schemas that the flow definition schemas reference:

```bash
python3 -m jsonschema --base-uri "file://$PWD/schemas/" -i flow_def.json schemas/flow_def.json
```

The `schema-*` CTest tests check the flow definitions in `examples/flow-configs` and `lib/tests/data`, and the test cases in `schemas/tests`. CMake adds these tests when it finds Python 3 with the `jsonschema` module.

## Flow Definition

A flow definition is based on an AMWA IS-04 Flow resource. As in IS-04, `flow_def.json` accepts a flow definition that is valid against one of the schemas for each format: `flow_video.json`, `flow_audio.json` or `flow_data.json`. Each of these schemas fixes the `format` and adds the attributes of the IS-04 v1.3 Flow schemas for that format, with the values defined in the Flow Attributes register of the NMOS Parameter Registers. They build on `flow_core.json`, which has the attributes common to all flows, and the video and data schemas also build on `flow_discrete.json`, which adds `grain_rate`.

When a flow definition is invalid, the errors from `flow_def.json` do not say which attribute is wrong, because the flow definition fails every format's schema. To get specific errors for a flow definition whose `format` is known, validate it against the schema for that format.

MXL video and audio flows are uncompressed, so `flow_video.json` and `flow_audio.json` have the attributes of IS-04 raw video and raw audio Flows. The `media_type` is a value from the Media Types register of the NMOS Parameter Registers, such as `video/v210`, `video/v210a` or `audio/float32`, rather than `video/raw` or `audio/L24`.

The flow definition schema differs from IS-04 as follows:

- `version`, `description`, `source_id`, `device_id` and `parents` are optional.
- Video and data flows require `grain_rate`. In IS-04 a Flow without a `grain_rate` uses the `grain_rate` of its Source, but an MXL flow definition has no Source.
- The `format` cannot be `urn:x-nmos:format:mux`.
- Audio flows can have the MXL attribute `channel_count`, which defaults to 1.
- Component `name` values are not limited to the values that the schema lists, as `colorspace` and `transfer_characteristic` values are not limited in IS-04.
- IDs use the MXL UUID pattern of AMWA BCP-007-03. It allows UUID versions 1 to 15, where IS-04 allows versions 1 to 5.

The schemas allow attributes that they do not define, as IS-04 does.

The flow definition schema does not yet describe [event flows](EventFlows.md).

The MXL SDK rejects some flow definitions that the schema accepts, for example a flow definition with a media type that the SDK does not support, or without a group hint tag.

## Domain Definition

The domain definition schema has the attributes of the MXL Domain definition schema of AMWA BCP-007-03. The MXL SDK does not read `domain_def.json`. `mxl-info` prints its `id`, `label` and `description`.
