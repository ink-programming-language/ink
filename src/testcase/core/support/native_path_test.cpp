#include "ink/core/support/file_update.h"
#include "ink/core/support/native_path.h"

#include <gtest/gtest.h>

#include <fstream>

namespace ink::core::test
{
    // Empty names and non-ASCII names round-trip exactly, while embedded NUL and malformed UTF-8 are rejected.
    TEST(NativePathTest, ChecksUtf8WithoutLosingEmptyNames)
    {
        for (const auto* Text : {"", "plain", "目录 with spaces/文件🌐.ink"})
        {
            const auto Path = pathFromUtf8(Text);
            ASSERT_TRUE(Path);
            const auto Restored = pathToUtf8(*Path);
            ASSERT_TRUE(Restored);
            EXPECT_EQ(*Restored, Text);
        }
        const auto EmbeddedNull = pathFromUtf8(std::string_view("a\0b", 3));
        ASSERT_FALSE(EmbeddedNull);
        EXPECT_EQ(EmbeddedNull.error(), std::errc::invalid_argument);
        const auto Invalid = pathFromUtf8("\xFF");
        ASSERT_FALSE(Invalid);
        EXPECT_EQ(Invalid.error(), std::errc::illegal_byte_sequence);
        EXPECT_FALSE(pathFromUtf8("\xC0\x80"));
        EXPECT_FALSE(pathFromUtf8("\xED\xA0\x80"));
    }

    // Native conversion rejects malformed encodings before a host API can silently truncate or replace them.
    TEST(NativePathTest, RejectsInvalidNativeInput)
    {
#if defined(_WIN32)
        EXPECT_FALSE(wideToUtf8(std::wstring_view(L"a\0b", 3)));
        EXPECT_FALSE(wideFromUtf8(std::string_view("a\0b", 3)));
        EXPECT_FALSE(wideToUtf8(std::wstring(1, static_cast<wchar_t>(0xD800))));
        EXPECT_FALSE(pathToUtf8(std::filesystem::path(std::wstring(1, static_cast<wchar_t>(0xDC00)))));
#else
        EXPECT_FALSE(pathToUtf8(std::filesystem::path(std::string("a\0b", 3))));
        EXPECT_FALSE(pathToUtf8(std::filesystem::path("\xFF")));
#endif
    }

    // A concurrent edit survives a stale replacement, and successful writeback preserves embedded zero bytes.
    TEST(NativePathTest, ReplacesOnlyTheAnalyzedFileContents)
    {
        namespace fs = std::filesystem;
        std::error_code Ec;
        const auto Temp = fs::temp_directory_path(Ec);
        ASSERT_FALSE(Ec);
        const auto Stage = createSiblingStage(Temp / "probe");
        ASSERT_TRUE(Stage);
        const auto Target = *Stage / "source.ink";
        std::ofstream(Target, std::ios::binary) << "concurrent";
        EXPECT_FALSE(replaceUnchangedFile(Target, "old", "bad"));
        constexpr std::string_view Replacement("a\0b", 3);
        EXPECT_TRUE(replaceUnchangedFile(Target, "concurrent", Replacement));
        EXPECT_TRUE(replaceUnchangedFile(Target, Replacement, "new"));
        EXPECT_FALSE(replaceUnchangedFile(*Stage, "", "bad"));
        EXPECT_TRUE(fs::remove(Target, Ec));
        EXPECT_TRUE(fs::remove(*Stage, Ec));
    }

    // Missing staged contents force the second rename to fail after the original directory has been backed up.
    TEST(NativePathTest, FailedDirectoryUpdateRestoresExistingFiles)
    {
        namespace fs = std::filesystem;
        std::error_code Ec;
        const auto Temp = fs::temp_directory_path(Ec);
        ASSERT_FALSE(Ec);
        const auto Root = createSiblingStage(Temp / "directory-test");
        ASSERT_TRUE(Root);
        const auto Target = *Root / "destination";
        ASSERT_TRUE(fs::create_directory(Target, Ec));
        std::ofstream(Target / "kept") << "original";
        const auto Stage = createSiblingStage(Target);
        ASSERT_TRUE(Stage);
        EXPECT_FALSE(publishStagedDirectory(*Stage, Target, true));
        EXPECT_EQ(fs::file_size(Target / "kept", Ec), 8U);
        EXPECT_FALSE(fs::exists(*Stage, Ec));
        fs::remove_all(*Root, Ec);
        EXPECT_FALSE(Ec);
    }
} // namespace ink::core::test
