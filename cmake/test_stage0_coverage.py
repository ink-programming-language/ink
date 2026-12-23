"""Negative tests for the Stage 0 CTest and diagnostic assertion check."""

from io import BytesIO
import unittest

from check_stage0_coverage import check_inventory, parse_ctest_junit


class Stage0CoverageTest(unittest.TestCase):
    def check_case(self, case: str, registered: bool = True) -> list[str]:
        report = BytesIO(f"<testsuite>{case}</testsuite>".encode())
        run = parse_ctest_junit(report)
        return check_inventory({"T"}, {"T"} if registered else set(), run, {"INK-T0001"})

    def test_requires_successful_assertion(self):
        self.assertEqual(self.check_case('<testcase name="T"><system-out>INK_CHECKED_DIAGNOSTIC INK-T0001</system-out></testcase>'), [])
        for output in ("// INK-T0001", "DiagnosticKind::InvalidUtf8", "", "INK_CHECKED_DIAGNOSTIC INK-T0002"):
            with self.subTest(output=output):
                errors = self.check_case(f'<testcase name="T"><system-out>{output}</system-out></testcase>')
                self.assertIn("UNCOVERED_STAGE0_DIAGNOSTIC: INK-T0001", errors)

    def test_rejects_truncated_assertion_output(self):
        with self.assertRaisesRegex(ValueError, "truncated CTest output"):
            self.check_case('<testcase name="T"><system-out>INK_CHECKED_DIAGNOSTIC INK-T0001\n[This part of the test output was removed since it exceeds the threshold of 1024 bytes.]</system-out></testcase>')

    def test_skipped_or_failed_case_does_not_contribute(self):
        for marker in ("skipped", "failure", "error"):
            with self.subTest(marker=marker):
                errors = self.check_case(f'<testcase name="T"><{marker}/><system-out>INK_CHECKED_DIAGNOSTIC INK-T0001</system-out></testcase>')
                self.assertIn("UNCOVERED_STAGE0_DIAGNOSTIC: INK-T0001", errors)
                self.assertIn("SKIPPED_TEST: T" if marker == "skipped" else "FAILED_TEST: T", errors)
        self.assertIn("SKIPPED_TEST: T", self.check_case('<testcase name="T" status="notrun"/>'))

    def test_missing_registration_and_wrong_run_are_distinct(self):
        self.assertIn("MISSING_REGISTRATION: T", self.check_case("", registered=False))
        errors = self.check_case('<testcase name="stale"/>')
        self.assertIn("UNEXECUTED_TEST: T", errors)
        self.assertIn("UNEXPECTED_EXECUTION: stale", errors)
        with self.assertRaises(ValueError):
            self.check_case('<testcase name="T"/><testcase name="T"/>')


if __name__ == "__main__":
    unittest.main()
