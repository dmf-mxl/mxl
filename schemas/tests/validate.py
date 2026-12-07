#!/usr/bin/env python3

# SPDX-FileCopyrightText: 2026 Contributors to the Media eXchange Layer project.
# SPDX-License-Identifier: Apache-2.0

"""Check a JSON schema against documents that must be valid and against a list of test cases.

Each test case in the cases file has a description, a document and the expected result ("valid"). The document is
either given in "data", or built from the file named in "base" (relative to the cases file) with the JSON merge patch
(RFC 7386) in "merge_patch" applied.
"""

import argparse
import json
import pathlib
import sys

import jsonschema


def merge_patch(target, patch):
    if not isinstance(patch, dict):
        return patch
    result = dict(target) if isinstance(target, dict) else {}
    for key, value in patch.items():
        if value is None:
            result.pop(key, None)
        else:
            result[key] = merge_patch(result.get(key), value)
    return result


def load(path):
    with open(path, encoding="utf-8") as file:
        return json.load(file)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("schema", type=pathlib.Path)
    parser.add_argument("--cases", type=pathlib.Path)
    parser.add_argument("valid", nargs="*", type=pathlib.Path, help="documents that must be valid")
    args = parser.parse_intermixed_args()

    for path in args.schema.parent.glob("*.json"):
        jsonschema.Draft4Validator.check_schema(load(path))
    schema = load(args.schema)
    resolver = jsonschema.RefResolver(base_uri=args.schema.resolve().as_uri(), referrer=schema)
    validator = jsonschema.Draft4Validator(schema, resolver=resolver)

    tests = [(str(path), load(path), True) for path in args.valid]
    if args.cases:
        for case in load(args.cases)["cases"]:
            if "data" in case:
                data = case["data"]
            else:
                data = merge_patch(load(args.cases.parent / case["base"]), case.get("merge_patch", {}))
            tests.append((case["description"], data, case["valid"]))

    failures = 0
    for description, data, expected in tests:
        errors = list(validator.iter_errors(data))
        if (not errors) != expected:
            failures += 1
            print(f"FAIL: {description}: expected {'valid' if expected else 'invalid'}")
            for error in errors:
                print(f"    {'/'.join(str(p) for p in error.absolute_path)}: {error.message}")
        else:
            print(f"ok: {description}")

    print(f"{len(tests) - failures} of {len(tests)} passed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
