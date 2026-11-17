import json
import struct
import threading
import unittest
import urllib.error
import urllib.request
from http.server import ThreadingHTTPServer

from bridge import Bridge, Handler, normalize, png_rgb


class QuotaTests(unittest.TestCase):
    def test_nulls_do_not_turn_into_full_allowance(self):
        windows = normalize({"rateLimits": {"limitId": "codex", "primary": {"usedPercent": None}}})
        self.assertEqual(windows, [{"bucket": "codex", "slot": "primary", "used": None, "minutes": None, "reset": None}])

    def test_multiple_buckets_are_preserved_without_legacy_duplication(self):
        result = {"rateLimitsByLimitId": {
            "codex": {"primary": {"usedPercent": 20, "windowDurationMins": 300, "resetsAt": 1794837116}},
            "other": {"secondary": {"usedPercent": 0, "windowDurationMins": 60, "resetsAt": 1794837116}}
        }, "rateLimits": {"primary": {"usedPercent": 99}}}
        windows = normalize(result)
        self.assertEqual([(w['bucket'], w['used']) for w in windows], [('codex', 20), ('other', 0)])
        self.assertEqual(windows[1]['minutes'], 60)

    def test_invalid_values_are_unknown(self):
        w = normalize({"rateLimits": {"primary": {"usedPercent": float('nan'), "windowDurationMins": -1, "resetsAt": True}}})[0]
        self.assertIsNone(w['used'])
        self.assertIsNone(w['minutes'])
        self.assertIsNone(w['reset'])

    def test_no_windows_is_not_invented(self):
        self.assertEqual(normalize({"rateLimits": {"primary": None, "secondary": None}}), [])

    def test_capture_png_dimensions(self):
        image = png_rgb(2, 1, bytes([255, 0, 0, 0, 255, 0]))
        self.assertEqual(image[:8], b'\x89PNG\r\n\x1a\n')
        self.assertEqual(struct.unpack('>II', image[16:24]), (2, 1))


class APITests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.server = ThreadingHTTPServer(('127.0.0.1', 0), Handler)
        cls.server.bridge = Bridge("TEST-SERIAL")
        cls.server.capture_lock = threading.Lock()
        cls.thread = threading.Thread(target=cls.server.serve_forever, daemon=True)
        cls.thread.start()
        cls.base = 'http://127.0.0.1:' + str(cls.server.server_port)

    @classmethod
    def tearDownClass(cls):
        cls.server.shutdown()
        cls.server.server_close()
        cls.thread.join()

    def post(self, data, origin=None):
        headers = {'Content-Type': 'application/json'}
        if origin:
            headers['Origin'] = origin
        request = urllib.request.Request(self.base + '/status', data=json.dumps(data).encode(), headers=headers)
        try:
            with urllib.request.urlopen(request) as response:
                return response.status
        except urllib.error.HTTPError as error:
            return error.code

    def test_offline_status_is_not_claimed_delivered(self):
        self.assertEqual(self.post({'agent': 'codex', 'state': 'done'}), 503)

    def test_invalid_state_rejected(self):
        self.assertEqual(self.post({'agent': 'codex', 'state': 'banana'}), 400)

    def test_non_string_state_rejected_without_crashing_handler(self):
        self.assertEqual(self.post({'agent': 'codex', 'state': ['done']}), 400)

    def test_browser_origin_cannot_trigger_haptics(self):
        self.assertEqual(self.post({'agent': 'codex', 'state': 'done'}, 'https://example.com'), 403)


if __name__ == '__main__':
    unittest.main()
