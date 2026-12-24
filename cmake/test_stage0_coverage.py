"""Negative and positive tests for the Stage 0 CTest, preprocessor scanner, and diagnostic assertion check."""

from io import BytesIO
from pathlib import Path
import tempfile
import unittest

from check_frontend_dependencies import check_source_boundaries, strip_comments_keep_include_strings
from check_stage0_coverage import check_inventory, collect_declared_tests_from_text, parse_ctest_junit, strip_cpp_comments_and_strings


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

    def test_strip_cpp_preserves_code_after_digit_separators_and_handles_prefixed_literals(self):
        source = (
            "constexpr unsigned Mask = 0xFFFF'FFFFU; ink::sema::bad();\n"
            "constexpr int Sum = 1'000 + ink::hir::leak() + 2'000;\n"
            "constexpr char A = 'x'; constexpr char8_t B = u8'y'; constexpr wchar_t C = L'z';\n"
            "auto FOO_R = 1; auto After = ink::codegen::leak();\n"
            "const char* Hidden = R\"(ink::sema::inside_raw())\";\n"
        )
        stripped = strip_cpp_comments_and_strings(source)
        self.assertIn("ink::sema::bad()", stripped)
        self.assertIn("ink::hir::leak()", stripped)
        self.assertIn("ink::codegen::leak()", stripped)
        self.assertNotIn("ink::sema::inside_raw()", stripped)
        self.assertNotIn("'x'", stripped)
        self.assertNotIn("'y'", stripped)
        self.assertNotIn("'z'", stripped)

        # Ensure check_frontend_dependencies catches violations on lines containing C++14 digit separators.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for mod in ("core", "frontend", "target"):
                (root / "src/include/ink" / mod).mkdir(parents=True)
            for mod in ("core", "frontend"):
                (root / "src/lib" / mod).mkdir(parents=True)
            (root / "src/include/ink/core/ok.h").write_text("int ok = 1;\n", encoding="utf-8")
            (root / "src/include/ink/target/ok.h").write_text("int ok = 1;\n", encoding="utf-8")
            (root / "src/lib/core/ok.cpp").write_text("int ok = 1;\n", encoding="utf-8")
            (root / "src/include/ink/frontend/bad.h").write_text("constexpr unsigned X = 0xFFFF'FFFFU; void f() { ink::sema::leak(); }\n", encoding="utf-8")
            (root / "src/lib/frontend/ok.cpp").write_text("constexpr int N = 1'000 + 2'000;\n", encoding="utf-8")
            (root / "src/include/ink/frontend/tokenizer").mkdir(parents=True)
            (root / "src/include/ink/frontend/parser").mkdir(parents=True)
            (root / "src/include/ink/runtime").mkdir(parents=True)
            (root / "src/include/ink/runtime/stub.h").write_text("int stub = 0;\n", encoding="utf-8")
            (root / "src/include/ink/frontend/parser/p.h").write_text("int p = 0;\n", encoding="utf-8")
            (root / "src/include/ink/frontend/tokenizer/bad_sub.h").write_text('#include "../parser/p.h"\n', encoding="utf-8")
            (root / "src/include/ink/frontend/tokenizer/bad_rel.h").write_text('#include "../../runtime/stub.h"\n', encoding="utf-8")
            violations = check_source_boundaries(root)
            self.assertTrue(any("bad.h" in v for v in violations), violations)
            self.assertTrue(any("bad_sub.h" in v for v in violations), violations)
            self.assertTrue(any("bad_rel.h" in v for v in violations), violations)
            self.assertFalse(any("ok.cpp" in v for v in violations), violations)

        kept_inc = strip_comments_keep_include_strings('#include "ink/core/config.h" // trailing\nconst char* S = "ink::sema::str";\n')
        self.assertIn('#include "ink/core/config.h"', kept_inc)
        self.assertNotIn("ink::sema::str", kept_inc)

    def test_declared_test_scanner_checks_comments_duplicates_and_assertion_guards(self):
        missing_comment = "TEST(Suite, NoComment) {}\n"
        _, _, errors = collect_declared_tests_from_text(missing_comment, "bad_test.cpp", True, True)
        self.assertTrue(any("missing descriptive comment" in e for e in errors), errors)

        dup_source = "// First.\nTEST(Suite, Dup) {}\n// Second.\nTEST(Suite, Dup) {}\n"
        _, _, dup_errors = collect_declared_tests_from_text(dup_source, "dup_test.cpp", True, True)
        self.assertTrue(any("duplicate declared" in e for e in dup_errors), dup_errors)

        assert_guarded = "#if INK_ENABLE_ASSERTIONS\n// Debug only.\nTEST(Suite, DebugOnly) {}\n#endif\n"
        dec_on, exc_on, err_on = collect_declared_tests_from_text(assert_guarded, "a_test.cpp", True, True)
        self.assertEqual(dec_on, {"Suite.DebugOnly"})
        self.assertEqual(exc_on, set())
        self.assertEqual(err_on, [])
        dec_off, exc_off, err_off = collect_declared_tests_from_text(assert_guarded, "a_test.cpp", True, False)
        self.assertEqual(dec_off, set())
        self.assertEqual(exc_off, {"Suite.DebugOnly"})
        self.assertEqual(err_off, [])


if __name__ == "__main__":
    unittest.main()
