"""Test local metrics aggregation; all timing lines are synthetic."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "scripts"))
from sck_startup_report import summarize


def record(result, completion, first_frame, elapsed):
    return (
        f"[info] SCK startup: generation=3, result={result}, "
        f"completion_us={completion}, first_frame_us={first_frame}, elapsed_us={elapsed}"
    )


class StartupReportTest(unittest.TestCase):
    def test_attempt_outcomes_and_signed_delta(self):
        result = summarize([
            "unrelated log line",
            record("ready", 2000, 1000, 2000),
            record("ready", 750, 1000, 1000),
            record("ready", 10000, 30000, 30000),
            record("recovery", 15000, -1, 1000000),
            record("stopped", -1, 10, 100000),
        ])
        self.assertEqual(result["attempts"], {"ready": 3, "recovery": 1, "stopped": 1})
        self.assertEqual(result["request_to_first_frame_ms"], {"median": 1.0, "p95": 30.0})
        self.assertEqual(result["completion_to_first_frame_ms"], {"median": .25, "p95": 20.0})
        single = summarize([record("ready", 2000, 1000, 2000)])
        self.assertEqual(single["completion_to_first_frame_ms"]["median"], -1.0)

    def test_only_failures_are_not_success_latency_samples(self):
        result = summarize([record("recovery", -1, -1, 5000000)])
        self.assertEqual(result["attempts"], {"ready": 0, "recovery": 1, "stopped": 0})
        self.assertIsNone(result["request_to_first_frame_ms"])

    def test_rejects_missing_or_inconsistent_input(self):
        for lines in (
            ["unrelated text"],
            ["SCK startup: generation="],
            [record("ready", -1, 10, 10)],
            [record("ready", 100, 10, 10)],
            [record("stopped", 10, 10, 1000)],
        ):
            with self.subTest(lines=lines), self.assertRaises(ValueError):
                summarize(lines)


if __name__ == "__main__":
    unittest.main()
