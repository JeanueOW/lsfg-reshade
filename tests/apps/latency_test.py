"""Offline tests for matching add-on traces to ETW and WGC. No graphics device required."""
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
import latency_summary as latency


def event(chain, qpc, delay=1.5, dropped=False):
    return dict(Application="fgprobe.exe", ProcessID="42", SwapChainAddress=chain, QPCTime=str(qpc),
                Dropped=str(int(dropped)), msUntilDisplayed=str(delay), PresentMode="flip")


class Alignment(unittest.TestCase):
    # The second output is blocked before DXGI records it. The closest event
    # belongs to the hidden swap chain. Only the output chain is one-to-one.
    outputs = [(4, "generated", 100, 200), (4, "real", 200, 300), (5, "generated", 300, 400)]
    events = [event("hidden", 201), event("output", 101), event("output", 298), event("output", 302)]

    def test_select_output(self):
        rows = latency.pair_chain(self.outputs, self.events)
        self.assertEqual([int(row["QPCTime"]) for row in rows], [101, 298, 302])

    def test_missing_extra_or_ambiguous_is_an_error(self):
        for events in (self.events[:-1], self.events + [event("output", 299)],
                       self.events + [event("hidden", 122), event("hidden", 300)]):
            with self.assertRaises(ValueError):
                latency.pair_chain(self.outputs, events)

    def test_expired_and_dropped_do_not_create_real_samples(self):
        rows = [event("output", 101), event("output", 298, 0, True), event("output", 302)]
        game = [dict(frame=str(n - 20), present_id=str(n), start_qpc=0, qpc_frequency=10000) for n in (24, 25)]
        trace = [dict(frame=n, type=kind, qpc=t, t="1.0", arrival_ms=n, planned_ms=n+10) for n, kind, t in (
            (24, "arrival", 90), (24, "generated", 100), (24, "real", 200),
            (25, "arrival", 290), (25, "generated", 300), (25, "expired", 345),
            (26, "generated", 400))]
        with patch.object(Path, "exists", return_value=True), patch.object(latency, "load", side_effect=[rows, trace]):
            seen, stamps, _, _, extra = latency.etw(
                Path("test"), game, lambda t: t / 10, "42")
        self.assertEqual(seen, {})
        self.assertEqual(stamps, [11.6, 31.7])
        self.assertEqual(extra["first"], {4: 11.6, 5: 31.7})
        self.assertEqual((extra["expired"], extra["expired_real"], extra["dropped"]), (1, 1, 1))
        self.assertEqual((extra["ready"], extra["offset"]), (24.5, 10))
        self.assertEqual(extra["real_intervals"], 0)

    def test_truncated_or_duplicate_trace_is_an_error(self):
        game = [dict(present_id=1, start_qpc=0, qpc_frequency=10000)]
        real = dict(frame=1, type="real", t=1, arrival_ms=3, planned_ms=12)
        for records in ([], [real, real], [dict(real, t=.5)]):
            with self.assertRaisesRegex(ValueError, "real-frame decision"):
                latency.timing_stages(game, records)
        self.assertEqual(latency.timing_stages(game, [dict(frame=1, type="dropped")]), (None, None))

    def test_real_spacing_counts_the_next_displayed_image(self):
        game = [dict(frame=n, present_id=n, before_present_qpc=t, after_present_qpc=t + 3)
                for n, t in enumerate((100, 1020, 1050, 1080), start=1)]
        rows = [event("output", t, dropped=t == 1020) for t in (100, 1020, 1050, 1080)]
        with patch.object(Path, "exists", return_value=False), patch.object(latency, "load", return_value=rows):
            *_, extra = latency.etw(Path("bare-test"), game, lambda t: t / 100, "42")
        self.assertEqual((extra["real_intervals"], extra["short_real_intervals"]), (2, 1))
        self.assertAlmostEqual(extra["median_real_gap"], 4.9)

    def test_unequal_round_counts(self):
        metrics = dict(latency=30, median=28, p95=38, present=24, first=20, first_p95=25, base=50, output=99,
                       ready=13, offset=12, coverage=99, gap_p95=12, under_1ms=0)
        cases = {"test-q0g0": {1: metrics, 2: metrics}, "test-q1g1": {2: dict(metrics, latency=42)}}
        result, = latency.comparisons(cases)
        self.assertEqual((result["case"], result["round"], result["latency"]), ("test", 2, 12))
        self.assertEqual(latency.p95(range(1, 21)), 19)
        self.assertIsNone(latency.p95([]))


class Configuration(unittest.TestCase):
    def test_standalone_pairs(self):
        row = dict(mode="WGC", latency=33, median=32, p95=35, present=30, base=57, output=171,
                   gap_p95=10, coverage=95)
        cases = {"ls3-light-wgc0m3": {1: row, 2: row, 3: row},
                 "ls4-light-wgc0m3": {2: row}, "ls3-full-wgc0m3": {2: row},
                 "takeover3-light-q1g1": {1: row},
                 "takeover3-light-q0g0": {2: dict(row, latency=24, p95=38, coverage=100),
                                          3: dict(row, latency=None, coverage=0)}}
        first, second = latency.standalone_pairs(cases)
        self.assertEqual((first["round"], first["latency"], first["ls_coverage"], first["addon_coverage"]),
                         (2, -9, 95, 100))
        self.assertEqual(first["p95"], 3)
        self.assertEqual(first["median"], 0)
        self.assertIsNone(second["latency"])
        cases["takeover3-light-q0g0"][2]["mode"] = "flip"
        with self.assertRaisesRegex(ValueError, "requires WGC"):
            list(latency.standalone_pairs(cases))

    def test_incomplete_comparison_is_an_error(self):
        matrix = {"ls": {1: {}, 2: {}}, "addon": {1: {}, 2: {}}}
        latency.check_matrix(matrix, ["ls", "addon"])
        with self.assertRaisesRegex(ValueError, "missing or unexpected"):
            latency.check_matrix(matrix, ["ls", "addon", "bare"])
        with self.assertRaisesRegex(ValueError, "incomplete rounds"):
            latency.check_matrix(dict(matrix, addon={1: {}}), ["ls", "addon"])
        with self.assertRaisesRegex(ValueError, "non-contiguous"):
            latency.check_matrix({"ls": {2: {}}}, ["ls"])

    def test_auto_flow_cannot_be_pooled_with_fixed_or_different_queues(self):
        with TemporaryDirectory() as temp:
            run = Path(temp) / "takeover2-full-q1g0.1"
            run.mkdir()
            config = ("[LSFG]\nAlgorithm=4\nBaseFpsLimit=0\nEnabled=1\nFlowScale=0\nMaxFrameLatency=3\n"
                      "MaxGpuQueuedFrames=0\nMultiplier=2\nPresentation=takeover\nQueueTarget=1\nSyncMode=off\n")
            (run / "ReShade.ini").write_text(config, encoding="utf-8")
            latency.check_config(run, 0)
            with self.assertRaisesRegex(ValueError, "FlowScale"):
                latency.check_config(run, 75)
            (run / "ReShade.ini").write_text(config.replace("QueueTarget=1", "QueueTarget=0"), encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "QueueTarget"):
                latency.check_config(run, 0)


class Stripe(unittest.TestCase):
    def observe(self, samples, count=None):
        rows = [dict(stamp_100ns=i * 10000, valid="1", frame=str(frame), time=str(phase), seam="0")
                for i, (frame, phase) in enumerate(samples)]
        game = [dict(frame=1), dict(frame=2)]
        with patch.object(latency, "load", return_value=rows):
            return latency.wgc(Path("test"), game, 0, len(rows) if count is None else count)

    def test_truncated_capture_is_an_error(self):
        with self.assertRaisesRegex(ValueError, "incomplete capture"):
            self.observe([(1, 1), (2, 2)], count=3)

    def test_copied_barcode_and_repeat(self):
        seen, stamps, *_ = self.observe([(0, 0), (1, .5), (1, 1), (1, 1), (2, 1.5), (2, 2), (3, 2.5)])
        self.assertEqual(seen, {1: 2, 2: 5})
        self.assertEqual(stamps, [1, 2, 4, 5])

    def test_generated_only(self):
        seen, stamps, *_ = self.observe([(1, .5), (2, 1.5)])
        self.assertEqual(seen, {})
        self.assertEqual(stamps, [0, 1])

    def test_corrupt_pattern(self):
        with self.assertRaises(ValueError):
            self.observe([(1, 1), (2, "nan"), (2, 2)])


if __name__ == "__main__":
    unittest.main()
