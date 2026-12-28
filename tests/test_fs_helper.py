"""Summary: Validate the bounded typed schemas used by filesystem proposals.
Purpose: Reject wrong types and unknown constraints without a model request.
"""
import importlib.util
import io
import json
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location(
    'fs_helper', ROOT / 'scripts/codex_helper.py')
HELPER = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(HELPER)


class TypedSchemas(unittest.TestCase):
    def catalog(self):
        return {'tools': [{'name': 'head', 'inputSchema': {
            'type': 'object', 'additionalProperties': False,
            'required': ['path'], 'properties': {
                'path': {'type': 'string', 'minLength': 1, 'maxLength': 5},
                'lines': {'type': 'integer', 'minimum': 0, 'maximum': 256,
                          'default': 10}}}}]}

    def test_real_new_types_validate_without_broad_schema_fallback(self):
        catalog = self.catalog()
        try:
            HELPER.inputs(['query'], io.StringIO(json.dumps(catalog)))
        except ValueError as error:
            self.fail('bounded typed schema is not supported: ' + str(error))
        for count in (0, 10, 256):
            proposal = {'name': 'head', 'arguments': {
                'path': 'data', 'lines': count}}
            self.assertEqual(json.loads(HELPER.validate(proposal, catalog)),
                             proposal)
        for count in (-1, 257, True, False, 1.0, '1', None):
            with self.subTest(count=count), self.assertRaises(ValueError):
                HELPER.validate({'name': 'head', 'arguments': {
                    'path': 'data', 'lines': count}}, catalog)
        for path in ('', '123456', 1, None):
            with self.subTest(path=path), self.assertRaises(ValueError):
                HELPER.validate({'name': 'head', 'arguments': {'path': path}},
                                catalog)

    def test_unknown_or_malformed_constraints_still_fail_closed(self):
        for prop in ({'type': 'integer', 'minimum': True},
                     {'type': 'integer', 'minimum': 3, 'maximum': 2},
                     {'type': 'integer', 'default': 257, 'maximum': 256},
                     {'type': 'integer', 'pattern': '.*'},
                     {'type': 'string', 'maxLength': -1},
                     {'type': 'string', 'minimum': 0},
                     {'type': 'number'}, {'type': 'boolean'}):
            catalog = self.catalog()
            catalog['tools'][0]['inputSchema']['properties']['lines'] = prop
            with self.subTest(prop=prop), self.assertRaises(ValueError):
                HELPER.inputs(['query'], io.StringIO(json.dumps(catalog)))


if __name__ == '__main__':
    unittest.main()
