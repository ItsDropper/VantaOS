import unittest
from ci_diagnostics import analyze, render

class DiagnosticsTests(unittest.TestCase):
    def test_explicit_kernel_failure_is_reported(self):
        report = analyze("serial: VANTAOS_PMM_ALLOCATOR_FAIL\\n", [])
        self.assertEqual(report["evidence"][0]["category"], "kernel-self-test")
        self.assertIn("VANTAOS_PMM_ALLOCATOR_FAIL", report["evidence"][0]["evidence"])

    def test_missing_marker_is_not_a_panic(self):
        report = analyze("Missing required marker 'VANTAOS_BOOT_OK'.\\n", [])
        categories = [item["category"] for item in report["evidence"]]
        self.assertIn("missing-assertion", categories)
        self.assertNotIn("kernel-panic", categories)

    def test_runner_failure_is_separate(self):
        report = analyze("The runner has received shutdown signal.\\n", [])
        self.assertEqual(report["evidence"][0]["category"], "runner-or-service")

    def test_unknown_failure_stays_unknown(self):
        report = analyze("opaque tool output\\n", [{"name": "build", "conclusion": "failure"}])
        self.assertIn("undetermined", report["status"])
        self.assertEqual(report["evidence"], [])

    def test_failed_jobs_are_preserved(self):
        report = analyze("", [{"name": "qemu boot", "conclusion": "failure", "html_url": "https://example.test/job/1"}])
        markdown = render(report, "https://example.test/run/1")
        self.assertIn("qemu boot", markdown)
        self.assertIn("undetermined", markdown.lower())

if __name__ == "__main__":
    unittest.main()
