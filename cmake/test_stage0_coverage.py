"""Negative and positive tests for the Stage 0 CTest, preprocessor scanner, and diagnostic assertion check."""

from io import BytesIO
from pathlib import Path
import tempfile
import unittest

from check_docs import parse_token_def
from check_frontend_dependencies import check_source_boundaries, strip_comments_keep_include_strings
from check_stage0_coverage import DiagnosticEntry, check_stage1_assertions, check_frontend_diagnostic_registries, check_inventory, collect_declared_tests, collect_declared_tests_from_text, parse_ctest_junit, strip_cpp_comments_and_strings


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
        gtest_skip_errors = self.check_case('<testcase name="T" status="run"><system-out>[  SKIPPED ] T\nINK_CHECKED_DIAGNOSTIC INK-T0001</system-out></testcase>')
        self.assertIn("SKIPPED_TEST: T", gtest_skip_errors)
        self.assertIn("UNCOVERED_STAGE0_DIAGNOSTIC: INK-T0001", gtest_skip_errors)

    def test_missing_registration_and_wrong_run_are_distinct(self):
        self.assertIn("MISSING_REGISTRATION: T", self.check_case("", registered=False))
        errors = self.check_case('<testcase name="stale"/>')
        self.assertIn("UNEXECUTED_TEST: T", errors)
        self.assertIn("UNEXPECTED_EXECUTION: stale", errors)
        with self.assertRaises(ValueError):
            self.check_case('<testcase name="T"/><testcase name="T"/>')

    def test_removing_a_required_add_test_cannot_shrink_the_expected_inventory(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            cmake = root / "src/testcase/CMakeLists.txt"
            cmake.parent.mkdir(parents=True)
            cmake.write_text("add_test(NAME FrontendDependencyBoundaryTest COMMAND check)\nadd_test(NAME Stage0CoverageCheckerTest COMMAND check)\n", encoding="utf-8")
            declared, _, errors = collect_declared_tests(root, [], True, True)
            self.assertEqual(errors, [])
            registered = {"FrontendDependencyBoundaryTest", "Stage0CoverageCheckerTest"}
            cases = "".join(f'<testcase name="{name}"/>' for name in registered)
            run = parse_ctest_junit(BytesIO(f"<testsuite>{cases}</testsuite>".encode()))
            self.assertEqual(check_inventory(declared, registered, run, set()), ["MISSING_REGISTRATION: DocsAndGrammarAlignmentTest"])

    def test_frontend_registry_checks_token_rows_parser_range_and_retired_code(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            docs = root / "docs/architecture/frontend"
            docs.mkdir(parents=True)
            (docs / "tokenizer.md").write_text("| `INK-T0001` | rule |\n| `INK-T0003` | ICE |\n", encoding="utf-8")
            (docs / "parser.md").write_text("`INK-P0001`–`INK-P0003`\n", encoding="utf-8")
            entries = [DiagnosticEntry("", 0, "Tokenizer", "INK-T0001", "", ""), DiagnosticEntry("", 0, "Tokenizer", "INK-T0003", "", "")]
            entries.extend(DiagnosticEntry("", 0, "Parser", f"INK-P{number:04d}", "", "") for number in range(1, 4))
            self.assertEqual(check_frontend_diagnostic_registries(root, entries), [])
            entries = [entry for entry in entries if entry.code not in {"INK-T0001", "INK-P0002"}]
            entries.append(DiagnosticEntry("", 0, "Preprocessor", "INK-PP0005", "", ""))
            errors = check_frontend_diagnostic_registries(root, entries)
            self.assertTrue(any("DIAG_MISSING_IN_DEF" in error and "INK-T0001" in error for error in errors))
            self.assertTrue(any("DIAG_MISSING_IN_DEF" in error and "INK-P0002" in error for error in errors))
            self.assertIn("RETIRED_DIAGNOSTIC: INK-PP0005", errors)

    def test_token_display_names_follow_keyword_spelling_and_are_unique(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "token.def"
            path.write_text('INK_KEYWORD(KwFuncPtr, "KW_FUNC_PTR", "func_ptr")\n', encoding="utf-8")
            self.assertEqual(parse_token_def(path).keywords, {"func_ptr"})
            path.write_text('INK_KEYWORD(KwYield, "KW_WHILE", "yield")\n', encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "KW_YIELD"):
                parse_token_def(path)
            path.write_text('INK_TOKEN(Identifier, "IDENTIFIER")\nINK_SYMBOL(Dot, "IDENTIFIER", ".")\n', encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "duplicate token display name"):
                parse_token_def(path)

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

        kept_inc = strip_comments_keep_include_strings('#include "ink/core/config.h" // trailing\nconst char* S = "ink::sema::str";\n')
        self.assertIn('#include "ink/core/config.h"', kept_inc)
        self.assertNotIn("ink::sema::str", kept_inc)

    def test_stage1_new_header_emission_requires_passing_owner(self):
        from check_stage0_coverage import check_stage1_gaps, stage1_emission_sites

        entries = [
            DiagnosticEntry("Sample", 1, "Semantic", "INK-S0123", "User", "sample.def"),
            DiagnosticEntry("MetaBad", 2, "InkMeta", "INK-M0002", "User", "sample.def"),
            DiagnosticEntry("WsBad", 3, "Workspace", "INK-W0002", "User", "sample.def"),
            DiagnosticEntry("IndirectEmit", 4, "Semantic", "INK-S0124", "User", "sample.def"),
            DiagnosticEntry("SwitchOnly", 5, "CodeGen", "INK-G0004", "User", "sample.def"),
        ]
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            source = root / "src/include/ink/sema/test.hpp"
            source.parent.mkdir(parents=True)
            source.write_text(
                "emitError<core::DiagnosticKind::Sample>(); report<DiagnosticKind::MetaBad>(); makeDiagnostic<DiagnosticKind::WsBad>();\n"
                "auto K = core::DiagnosticKind::IndirectEmit;\n"
                "switch (K) { case core::DiagnosticKind::SwitchOnly: break; default: break; }\n"
                "if (K == core::DiagnosticKind::SwitchOnly) {}\n"
            )
            emitted = stage1_emission_sites(root, entries)
        self.assertEqual(emitted, {"INK-S0123", "INK-S0124", "INK-M0002", "INK-W0002"})
        self.assertEqual(check_stage1_gaps(emitted, set()), ["UNOWNED_STAGE1_DIAGNOSTIC: INK-M0002", "UNOWNED_STAGE1_DIAGNOSTIC: INK-S0123", "UNOWNED_STAGE1_DIAGNOSTIC: INK-S0124", "UNOWNED_STAGE1_DIAGNOSTIC: INK-W0002"])
        self.assertFalse(check_stage1_gaps(emitted, emitted))

    def test_stage1_missing_diagnostic_assertion(self):
        run = parse_ctest_junit(BytesIO(b'<testsuite><testcase name="T"/></testsuite>'))
        errors = check_stage1_assertions({"T": ["INK-S0704"]}, {"T"}, {"T"}, run, {"INK-S0704"})
        self.assertIn("UNCOVERED_STAGE1_DIAGNOSTIC: INK-S0704 in T", errors)

    def test_stage1_wrong_code_or_test_does_not_satisfy_owner(self):
        run = parse_ctest_junit(BytesIO(b'<testsuite><testcase name="T"><system-out>INK_CHECKED_DIAGNOSTIC INK-G0003</system-out></testcase><testcase name="U"><system-out>INK_CHECKED_DIAGNOSTIC INK-G0001</system-out></testcase></testsuite>'))
        checks = {"T": ["INK-G0001"]}
        tests = {"T", "U"}
        self.assertTrue(check_stage1_assertions(checks, tests, tests, run, {"INK-G0001"}))
        run.checks["INK-G0001"].add("T")
        self.assertFalse(check_stage1_assertions(checks, tests, tests, run, {"INK-G0001"}))

    def test_stage1_checks_fragments_implementation_and_core_only_demangler(self):
        from check_frontend_dependencies import check_stage1_headers

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            for source, dependency in (
                ("src/include/ink/hir/a.hpp", "ink/sema/session/session.h"),
                ("src/include/ink/codegen/codegen_options.def", "ink/codegen/backend.h"),
                ("src/lib/hir/b.cpp", "ink/codegen/backend.h"),
                ("src/lib/toolchain/demangle/c.inc", "ink/frontend/context.h"),
                ("src/include/ink/toolchain/demangle/d.h", "ink/target/target_context.h"),
                ("src/lib/toolchain/demangle/e.cpp", "llvm/Support/LEB128.h"),
            ):
                path = root / source
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(f'#include "{dependency}"\n')
            errors = check_stage1_headers(root)
            self.assertEqual(len(errors), 6, errors)

    def test_driver_imports_only_build_contract_and_private_target_adapter(self):
        from check_frontend_dependencies import check_stage1_headers

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            public = root / "src/include/ink/toolchain/driver/api.h"
            driver = root / "src/lib/toolchain/driver/target.cpp"
            backend = root / "src/lib/codegen/backend.cpp"
            adapter = root / "src/include/ink/llvm_target/triple.h"
            for path in (public, driver, backend, adapter):
                path.parent.mkdir(parents=True, exist_ok=True)
            public.write_text('#include "ink/inkmeta/build_types.h"\n')
            adapter.write_text('#include "ink/target/target_context.h"\n#include <llvm/TargetParser/Triple.h>\n')
            driver.write_text('#include "ink/llvm_target/triple.h"\n')
            backend.write_text('#include "ink/llvm_target/triple.h"\n')
            self.assertEqual(check_stage1_headers(root), [])

            public.write_text('#include "ink/inkmeta/container.h"\n#include "ink/llvm_target/triple.h"\n')
            driver.write_text('#include "../../target/llvm_triple.h"\n#include <llvm/IR/Module.h>\n')
            backend.write_text('#include "../target/llvm_triple.h"\n')
            adapter.write_text('#include <llvm/IR/Module.h>\n')
            errors = check_stage1_headers(root)
            self.assertEqual(sum("reverse header dependency" in error for error in errors), 2, errors)
            self.assertEqual(sum("private header" in error for error in errors), 2, errors)
            self.assertEqual(sum("forbidden LLVM header" in error for error in errors), 2, errors)

    def test_stage1_sema_implementation_dependencies_are_directional(self):
        from check_frontend_dependencies import stage1_imports

        self.assertIn("sema/check", stage1_imports("sema/driver", public=False))
        self.assertNotIn("sema/check", stage1_imports("sema/driver", public=True))
        for layer in ("sema/check", "sema/resolve", "sema/types", "sema/flow"):
            self.assertNotIn("sema/driver", stage1_imports(layer, public=False))
        self.assertIn("sema/expand", stage1_imports("sema/check", public=False))
        self.assertNotIn("sema/check", stage1_imports("sema/expand", public=False))

    def test_stage1_reverse_header_and_include_cycle(self):
        from check_frontend_dependencies import check_stage1_headers

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            hir = root / "src/include/ink/hir"
            hir.mkdir(parents=True)
            (hir / "a.h").write_text('#include "../sema/session/session.h"\n#include "b.h"\n')
            (hir / "b.h").write_text('#include "ink/hir/a.h"\n')
            errors = check_stage1_headers(root)
            self.assertTrue(any("reverse header" in e for e in errors), errors)
            self.assertTrue(any("cyclic header" in e for e in errors), errors)

    def test_stage1_driver_options_tools_and_submodule_cycles(self):
        from check_frontend_dependencies import check_stage1_headers

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            args_h = root / "src/include/ink/toolchain/driver/arguments.h"
            args_h.parent.mkdir(parents=True)
            args_h.write_text('#include "ink/sema/session/sema_session.h"\n')
            main_cpp = root / "src/tools/inkc/main.cpp"
            main_cpp.parent.mkdir(parents=True)
            main_cpp.write_text('#include "ink/hir/hir_module.h"\n#include <llvm/IR/Module.h>\n')
            expand_cpp = root / "src/lib/sema/expand/x.cpp"
            expand_cpp.parent.mkdir(parents=True)
            expand_cpp.write_text('#include "ink/sema/types/type_resolver.h"\n')
            types_cpp = root / "src/lib/sema/types/y.cpp"
            types_cpp.parent.mkdir(parents=True)
            types_cpp.write_text('#include "ink/sema/expand/attribute_resolver.h"\n')
            errors = check_stage1_headers(root)
            self.assertTrue(any("arguments.h" in e and "reverse header" in e for e in errors), errors)
            self.assertTrue(any("main.cpp" in e and "reverse header" in e for e in errors), errors)
            self.assertTrue(any("main.cpp" in e and "forbidden LLVM header" in e for e in errors), errors)
            self.assertTrue(any("cyclic submodule dependency" in e for e in errors), errors)

    def test_boundary_check_normalizes_headers_and_restricts_clang_private_access(self):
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
            (root / "src/include/ink/frontend/tokenizer/bad_path.h").write_text('#include "ink/frontend/tokenizer/../ast/ast_expr.h"\n#include <ink/frontend/..//sema/session.h>\n', encoding="utf-8")
            (root / "src/include/ink/frontend/tokenizer/bad_private.h").write_text('#include <UnicodeCharSets.h>\n', encoding="utf-8")
            (root / "src/lib/frontend/tokenizer").mkdir()
            (root / "src/lib/frontend/tokenizer/unicode.cpp").write_text('#include <UnicodeCharSets.h>\n#include "clang/lib/Lex/Other.h"\n#include <Other.h>\n', encoding="utf-8")
            private = root / "src/third_party/llvm/clang/lib/Lex"
            private.mkdir(parents=True)
            (private / "Other.h").write_text("", encoding="utf-8")
            violations = check_source_boundaries(root)
            self.assertTrue(any("bad.h" in v for v in violations), violations)
            self.assertTrue(any("bad_sub.h" in v for v in violations), violations)
            self.assertTrue(any("bad_rel.h" in v for v in violations), violations)
            self.assertTrue(any("bad_path.h" in v and "ast_expr.h" in v for v in violations), violations)
            self.assertTrue(any("bad_path.h" in v and "session.h" in v for v in violations), violations)
            self.assertTrue(any("bad_private.h" in v and "UnicodeCharSets.h" in v for v in violations), violations)
            self.assertEqual(sum("unicode.cpp" in v and "Other.h" in v for v in violations), 2, violations)
            self.assertFalse(any("unicode.cpp" in v and "UnicodeCharSets.h" in v for v in violations), violations)
            self.assertFalse(any("ok.cpp" in v for v in violations), violations)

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
