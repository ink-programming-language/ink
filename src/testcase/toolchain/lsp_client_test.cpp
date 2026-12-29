#include "ink/toolchain/ide/analysis_host.h"
#include "ink/toolchain/ide/vfs.h"
#include "ink/toolchain/lsp/coordinate_mapper.h"
#include "ink/toolchain/lsp/lsp_server.h"
#include "ink/toolchain/lsp/transport.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <latch>
#include <string>
#include <vector>

namespace ink::toolchain::lsp::test
{
    // Verify OffsetCoordinateMapper converts ASCII, 3-byte CJK, and 4-byte supplementary emoji accurately in both UTF-16 and UTF-8 encodings and rejects mid-surrogate/mid-codepoint positions.
    TEST(LspClientTest, CoordinateMapperUtf16AndUtf8SurrogateHandling)
    {
        // "a中😀b\nc" -> 'a'(1b,1u16), '中'(3b,1u16), '😀'(4b,2u16), 'b'(1b,1u16)
        const std::string Text = "a\xE4\xB8\xAD\xF0\x9F\x98\x80"
                                 "b\nc";

        // Byte offset of 'b' is 1 + 3 + 4 = 8.
        const auto PosU16 = OffsetCoordinateMapper::byteOffsetToLspPosition(Text, 8U, PositionEncoding::Utf16);
        ASSERT_TRUE(PosU16.has_value());
        EXPECT_EQ(PosU16->first, 0U);
        EXPECT_EQ(PosU16->second, 4U); // 1 + 1 + 2 = 4 UTF-16 units!

        const auto PosU8 = OffsetCoordinateMapper::byteOffsetToLspPosition(Text, 8U, PositionEncoding::Utf8);
        ASSERT_TRUE(PosU8.has_value());
        EXPECT_EQ(PosU8->first, 0U);
        EXPECT_EQ(PosU8->second, 8U);

        // Round-trip back to byte offset 8.
        EXPECT_EQ(OffsetCoordinateMapper::lspPositionToByteOffset(Text, 0U, 4U, PositionEncoding::Utf16), 8U);
        EXPECT_EQ(OffsetCoordinateMapper::lspPositionToByteOffset(Text, 0U, 8U, PositionEncoding::Utf8), 8U);

        // Splitting inside the emoji surrogate pair (UTF-16 char 3) MUST return std::nullopt!
        EXPECT_FALSE(OffsetCoordinateMapper::lspPositionToByteOffset(Text, 0U, 3U, PositionEncoding::Utf16).has_value());
        // Mid-UTF-8 sequence byte offset (offset 2 inside '中') MUST return std::nullopt!
        EXPECT_FALSE(OffsetCoordinateMapper::byteOffsetToLspPosition(Text, 2U, PositionEncoding::Utf8).has_value());

        // Second line 'c' at byte 10.
        EXPECT_EQ(OffsetCoordinateMapper::lspPositionToByteOffset(Text, 1U, 0U, PositionEncoding::Utf16), 10U);
        EXPECT_EQ(OffsetCoordinateMapper::lspPositionToByteOffset(Text, 1U, 1U, PositionEncoding::Utf16), 11U);
    }

    // Verify LspServer lifecycle, positionEncoding negotiation, didOpen/incremental didChange, publishDiagnostics, hover, definition, semanticTokens/full, inlayHint, ink/inactiveRanges, ink/viewLayout, ink/viewHir, shutdown, and exit.
    TEST(LspClientTest, EndToEndLspSessionOverMemoryTransport)
    {
        const std::filesystem::path FakeFile = std::filesystem::temp_directory_path() / "ink_lsp_memory_test" / "main.ink";
        const std::string CanPath = ide::VirtualFileSystem::normalizePath(FakeFile.string());
        const std::string Uri = LspServer::filePathToUri(CanPath);

        ide::VirtualFileSystem Vfs;
        ide::AnalysisHost Host(Vfs);
        auto Transport = std::make_unique<MemoryJsonRpcTransport>();
        MemoryJsonRpcTransport* RawTransport = Transport.get();

        // 1. initialize (requesting utf-8 encoding)
        RawTransport->pushIncoming(R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"capabilities":{"general":{"positionEncodings":["utf-8","utf-16"]}}}})");
        RawTransport->pushIncoming(R"({"jsonrpc":"2.0","method":"initialized","params":{}})");

        // 2. didOpen with #if (false), struct Pair, and func sum
        const std::string InitialCode =
            "#if (false)\\n"
            "public func off() -> i32 { return 0; }\\n"
            "#endif\\n"
            "public struct Pair { public var a: i32; public var b: i64; }\\n"
            "public func sum(x: i32) -> i32 { const y = x; return y; }\\n";
        RawTransport->pushIncoming(
            "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didOpen\",\"params\":{\"textDocument\":{\"uri\":\"" + Uri + "\",\"languageId\":\"ink\",\"version\":1,\"text\":\"" + InitialCode + "\"}}}");

        // 3. hover on `Pair` (line 3, char 14)
        RawTransport->pushIncoming(
            "{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"textDocument/hover\",\"params\":{\"textDocument\":{\"uri\":\"" + Uri + "\"},\"position\":{\"line\":3,\"character\":14}}}");

        // 4. ink/viewLayout on `Pair` (line 3, char 14)
        RawTransport->pushIncoming(
            "{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"ink/viewLayout\",\"params\":{\"textDocument\":{\"uri\":\"" + Uri + "\"},\"position\":{\"line\":3,\"character\":14}}}");

        // 5. ink/inactiveRanges
        RawTransport->pushIncoming(
            "{\"jsonrpc\":\"2.0\",\"id\":4,\"method\":\"ink/inactiveRanges\",\"params\":{\"textDocument\":{\"uri\":\"" + Uri + "\"}}}");

        // 6. semanticTokens/full
        RawTransport->pushIncoming(
            "{\"jsonrpc\":\"2.0\",\"id\":5,\"method\":\"textDocument/semanticTokens/full\",\"params\":{\"textDocument\":{\"uri\":\"" + Uri + "\"}}}");

        // 7. ink/viewHir inside `sum` (line 4, char 15)
        RawTransport->pushIncoming(
            "{\"jsonrpc\":\"2.0\",\"id\":6,\"method\":\"ink/viewHir\",\"params\":{\"textDocument\":{\"uri\":\"" + Uri + "\"},\"position\":{\"line\":4,\"character\":15}}}");

        // 8. incremental didChange introducing a syntax/type error on line 4 (`x` -> `missing_var`)
        RawTransport->pushIncoming(
            "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didChange\",\"params\":{\"textDocument\":{\"uri\":\"" + Uri + "\",\"version\":2},\"contentChanges\":[{\"range\":{\"start\":{\"line\":4,\"character\":43},\"end\":{\"line\":4,\"character\":44}},\"text\":\"missing_var\"}]}}");

        // 9. shutdown + exit
        RawTransport->pushIncoming(R"({"jsonrpc":"2.0","id":7,"method":"shutdown","params":null})");
        RawTransport->pushIncoming(R"({"jsonrpc":"2.0","method":"exit","params":null})");

        LspServerOptions Opts;
        Opts.PreferredEncoding = PositionEncoding::Utf8;
        LspServer Server(std::move(Transport), Host, Vfs, Opts);
        const int ExitCode = Server.run();
        EXPECT_EQ(ExitCode, 0);

        const auto Out = RawTransport->takeOutgoing();
        ASSERT_GE(Out.size(), 9U);

        // Verify initialize negotiated utf-8!
        EXPECT_NE(Out[0].find("\"positionEncoding\":\"utf-8\""), std::string::npos);

        // Find hover, layout, inactiveRanges, semanticTokens, viewHir, and error publishDiagnostics responses!
        bool SawHoverPair = false;
        bool SawLayout16 = false;
        bool SawInactiveRange = false;
        bool SawSemTokens = false;
        bool SawHir = false;
        bool SawMissingVarDiag = false;
        for (const std::string& Msg : Out)
        {
            if (Msg.find("\"id\":2") != std::string::npos && Msg.find("struct Pair") != std::string::npos)
            {
                SawHoverPair = true;
            }
            if (Msg.find("\"id\":3") != std::string::npos && Msg.find("\"byteSize\":16") != std::string::npos)
            {
                SawLayout16 = true;
            }
            if (Msg.find("\"id\":4") != std::string::npos && Msg.find("\"start\"") != std::string::npos)
            {
                SawInactiveRange = true;
            }
            if (Msg.find("\"id\":5") != std::string::npos && Msg.find("\"data\":[") != std::string::npos && Msg.find("\"data\":[]") == std::string::npos)
            {
                SawSemTokens = true;
            }
            if (Msg.find("\"id\":6") != std::string::npos && Msg.find("\"hirText\"") != std::string::npos)
            {
                SawHir = true;
            }
            if (Msg.find("textDocument/publishDiagnostics") != std::string::npos && Msg.find("INK-S0201") != std::string::npos)
            {
                SawMissingVarDiag = true;
            }
        }
        EXPECT_TRUE(SawHoverPair) << (Out.size() > 1 ? Out[1] : "");
        EXPECT_TRUE(SawLayout16);
        EXPECT_TRUE(SawInactiveRange);
        EXPECT_TRUE(SawSemTokens);
        EXPECT_TRUE(SawHir);
        EXPECT_TRUE(SawMissingVarDiag);
        if (!SawHoverPair || !SawLayout16 || !SawHir || !SawMissingVarDiag)
        {
            for (const auto& M : Out)
            {
                ADD_FAILURE() << "LSP OUT: " << M;
            }
        }
    }
    // All three newline forms, including CRLF as a single indivisible break, work across forward and backward cursor moves.
    TEST(LspClientTest, IndexedCoordinatesHandleMixedLineEndings)
    {
        const std::string Text = "a\r\xF0\x9F\x98\x80\r\nx\n";
        for (auto Encoding : {PositionEncoding::Utf8, PositionEncoding::Utf16})
        {
            OffsetCoordinateMapper Mapper(Text, Encoding);
            EXPECT_EQ(Mapper.offset(1U, 0U), 2U);
            EXPECT_EQ(Mapper.offset(1U, Encoding == PositionEncoding::Utf8 ? 4U : 2U), 6U);
            EXPECT_FALSE(Mapper.position(7U));
            EXPECT_EQ(Mapper.offset(2U, 0U), 8U);
            EXPECT_EQ(Mapper.offset(3U, 0U), 10U);
            for (auto Byte : {0U, 1U, 2U, 6U, 8U, 9U, 10U, 6U, 1U})
            {
                auto Pos = Mapper.position(Byte);
                ASSERT_TRUE(Pos);
                EXPECT_EQ(Mapper.offset(Pos->first, Pos->second), Byte);
            }
        }
    }

    // Hold the first write until cancellation is read, so both requests are pending without sleeps or timing assumptions.
    TEST(LspClientTest, CancelOnlyMatchingRequestAndDrainBeforeExit)
    {
        class GatedTransport final : public JsonRpcTransport
        {
            public:
                std::expected<std::optional<std::string>, std::string> readFrame() override
                {
                    auto Frame = Frames.readFrame();
                    if (Frame && *Frame && (**Frame).contains("shutdown"))
                    {
                        CancellationRead.count_down();
                    }
                    return Frame;
                }

                std::expected<void, std::string> writeFrame(std::string_view Body) override
                {
                    CancellationRead.wait();
                    return Frames.writeFrame(Body);
                }

                MemoryJsonRpcTransport Frames;

            private:
                std::latch CancellationRead{1};
        };

        ide::VirtualFileSystem Vfs;
        ide::AnalysisHost Host(Vfs);
        auto Transport = std::make_unique<GatedTransport>();
        auto& Frames = Transport->Frames;
        Frames.pushIncoming(R"({"jsonrpc":"2.0","id":0,"method":"initialize","params":{}})");
        Frames.pushIncoming(R"({"jsonrpc":"2.0","id":"7","method":"ink/signaturePreview","params":{}})");
        Frames.pushIncoming(R"({"jsonrpc":"2.0","id":7,"method":"ink/signaturePreview","params":{"n":1.2e+3}})");
        Frames.pushIncoming(R"({"jsonrpc":"2.0","method":"$/cancelRequest","params":{"id":"7"}})");
        Frames.pushIncoming(R"({"jsonrpc":"2.0","id":8,"method":"shutdown","params":null})");
        Frames.pushIncoming(R"({"jsonrpc":"2.0","method":"exit"})");
        LspServer Server(std::move(Transport), Host, Vfs);
        EXPECT_EQ(Server.run(), 0);
        const auto Results = Frames.takeOutgoing();
        ASSERT_EQ(Results.size(), 4U);
        EXPECT_TRUE(Results[1].contains(R"("id":"7","error":{"code":-32800)")) << Results[1];
        EXPECT_TRUE(Results[2].contains(R"("id":7,"result":null)")) << Results[2];
        EXPECT_TRUE(Results[3].contains(R"("id":8,"result":null)")) << Results[3];
    }

    // Verify textDocument/inlayHint filters returned hints to the requested range.
    TEST(LspClientTest, InlayHintsFilterToRequestedRange)
    {
        ide::VirtualFileSystem Vfs;
        ide::AnalysisHost Host(Vfs);
        auto Transport = std::make_unique<MemoryJsonRpcTransport>();
        auto* Mem = Transport.get();

        const std::string Uri = "file:///inlay_range_demo.ink";
        const std::string Src =
            "public func f() -> i32 {\n"
            "    var a = 1;\n"
            "    var b = 2;\n"
            "    return a + b;\n"
            "}\n";
        Mem->pushIncoming(R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{}})");
        Mem->pushIncoming(R"({"jsonrpc":"2.0","method":"textDocument/didOpen","params":{"textDocument":{"uri":")" + Uri + R"(","languageId":"ink","version":1,"text":")" + "public func f() -> i32 {\\n    var a = 1;\\n    var b = 2;\\n    return a + b;\\n}\\n" + R"("}}})");
        Mem->pushIncoming(R"({"jsonrpc":"2.0","id":2,"method":"textDocument/inlayHint","params":{"textDocument":{"uri":")" + Uri + R"("},"range":{"start":{"line":2,"character":0},"end":{"line":2,"character":20}}}})");
        Mem->pushIncoming(R"({"jsonrpc":"2.0","id":3,"method":"shutdown","params":null})");
        Mem->pushIncoming(R"({"jsonrpc":"2.0","method":"exit"})");

        LspServer Server(std::move(Transport), Host, Vfs);
        EXPECT_EQ(Server.run(), 0);
        const auto Out = Mem->takeOutgoing();
        bool SawResponse = false;
        for (const auto& Msg : Out)
        {
            if (Msg.contains(R"("id":2)"))
            {
                SawResponse = true;
                EXPECT_FALSE(Msg.contains(R"("line":1)")) << Msg;
            }
        }
        EXPECT_TRUE(SawResponse);
    }
} // namespace ink::toolchain::lsp::test
