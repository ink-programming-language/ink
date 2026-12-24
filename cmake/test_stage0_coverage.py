"""Negative and positive tests for the Stage 0 CTest, preprocessor scanner, and diagnostic assertion check."""

from io import BytesIO
import unittest

from check_stage0_coverage import check_inventory, collect_declared_tests_from_text, parse_ctest_junit


class Stage0CoverageTest(unittest.TestCase):
    def check_case(self, case: str, registered: bool = True, all_defined: set[str] | None = None) -> list[str]:
        report = BytesIO(f"<testsuite>{case}</testsuite>".encode())
        run = parse_ctest_junit(report)
        return check_inventory({"T"}, {"T"} if registered else set(), run, {"INK-T0001"}, all_defined)

    def test_requires_successful_assertion(self):
        self.assertEqual(self.check_case('<testcase name="T"><system-out>INK_CHECKED_DIAGNOSTIC INK-T0001</system-out></testcase>'), [])
        for output in ("// INK-T0001", "DiagnosticKind::InvalidUtf8", "", "INK_CHECKED_DIAGNOSTIC INK-T0002"):
            with self.subTest(output=output):
                errors = self.check_case(f'<testcase name="T"><system-out>{output}</system-out></testcase>')
                self.assertIn("UNCOVERED_STAGE0_DIAGNOSTIC: INK-T0001", errors)

    def test_allows_registered_non_stage0_diagnostics_and_rejects_unregistered(self):
        ok_output = '<testcase name="T"><system-out>INK_CHECKED_DIAGNOSTIC INK-T0001\nINK_CHECKED_DIAGNOSTIC INK-S9901</system-out></testcase>'
        self.assertEqual(self.check_case(ok_output, all_defined={"INK-T0001", "INK-S9901"}), [])
        bad_output = '<testcase name="T"><system-out>INK_CHECKED_DIAGNOSTIC INK-T0001\nINK_CHECKED_DIAGNOSTIC INK-Z9999</system-out></testcase>'
        errors = self.check_case(bad_output, all_defined={"INK-T0001", "INK-S9901"})
        self.assertIn("UNREGISTERED_DIAGNOSTIC: INK-Z9999", errors)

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

    def test_declared_test_scanner_ignores_comments_and_raw_strings(self):
        source = '''
// Commented line test:
// TEST(Suite, CommentedLine) {}
/*
TEST(Suite, CommentedBlock) {}
*/
const char* Raw = R"ink(
TEST(Suite, InsideRawString) {}
)ink";
// Real test.
TEST(Suite, RealTest) {}
'''
        declared, excluded, errors = collect_declared_tests_from_text(source, "sample_test.cpp", True, True)
        self.assertEqual(declared, {"Suite.RealTest"})
        self.assertEqual(excluded, set())
        self.assertEqual(errors, [])

    def test_declared_test_scanner_handles_elif_and_unknown_ifdef(self):
        source = '''
#if defined(_WIN32)
// Windows test.
TEST(Suite, WinOnly) {}
#elif !defined(_WIN32)
// Posix test.
TEST(Suite, PosixOnly) {}
#else
// Never taken.
TEST(Suite, UnreachableElse) {}
#endif
#ifdef SOME_CUSTOM_FLAG
// Branch A.
TEST(Suite, CustomA) {}
#else
// Branch B.
TEST(Suite, CustomB) {}
#endif
'''
        declared_win, excluded_win, errors_win = collect_declared_tests_from_text(source, "cond_test.cpp", True, True)
        self.assertEqual(declared_win, {"Suite.WinOnly", "Suite.CustomA", "Suite.CustomB"})
        self.assertEqual(excluded_win, {"Suite.PosixOnly", "Suite.UnreachableElse"})
        self.assertEqual(errors_win, [])

        declared_posix, excluded_posix, errors_posix = collect_declared_tests_from_text(source, "cond_test.cpp", False, True)
        self.assertEqual(declared_posix, {"Suite.PosixOnly", "Suite.CustomA", "Suite.CustomB"})
        self.assertEqual(excluded_posix, {"Suite.WinOnly", "Suite.UnreachableElse"})
        self.assertEqual(errors_posix, [])


if __name__ == "__main__":
    unittest.main()
