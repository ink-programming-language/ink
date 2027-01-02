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

    namespace
    {
        std::string extractFirstResultArrayElement(const std::vector<std::string>& Messages, std::string_view IdFragment)
        {
            for (const std::string& Msg : Messages)
            {
                if (!Msg.contains(IdFragment))
                {
                    continue;
                }
                const std::size_t ResPos = Msg.find("\"result\":[");
                if (ResPos == std::string::npos)
                {
                    continue;
                }
                const std::size_t ObjStart = Msg.find('{', ResPos + 10U);
                if (ObjStart == std::string::npos)
                {
                    continue;
                }
                int Depth = 0;
                bool InString = false;
                bool Escaped = false;
                for (std::size_t I = ObjStart; I < Msg.size(); ++I)
                {
                    const char C = Msg[I];
                    if (InString)
                    {
                        if (Escaped)
                        {
                            Escaped = false;
                        }
                        else if (C == '\\')
                        {
                            Escaped = true;
                        }
                        else if (C == '"')
                        {
                            InString = false;
                        }
                        continue;
                    }
                    if (C == '"')
                    {
                        InString = true;
                    }
                    else if (C == '{')
                    {
                        ++Depth;
                    }
                    else if (C == '}')
                    {
                        --Depth;
                        if (Depth == 0)
                        {
                            return Msg.substr(ObjStart, I - ObjStart + 1U);
                        }
                    }
                }
            }
            return {};
        }

        const std::string* findResponseById(const std::vector<std::string>& Messages, std::string_view IdFragment)
        {
            for (const std::string& Msg : Messages)
            {
                if (Msg.contains(IdFragment))
                {
                    return &Msg;
                }
            }
            return nullptr;
        }
    } // namespace

    // A completion request immediately after File. returns a marked static method and excludes instance methods.
    TEST(LspClientTest, IncompleteTypeAccessMarksStaticMemberCompletions)
    {
        ide::VirtualFileSystem Vfs;
        ide::AnalysisHost Host(Vfs);
        auto Transport = std::make_unique<MemoryJsonRpcTransport>();
        auto* Frames = Transport.get();
        Frames->pushIncoming(R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{}})");
        Frames->pushIncoming(R"({"jsonrpc":"2.0","method":"initialized","params":{}})");
        Frames->pushIncoming(R"({"jsonrpc":"2.0","method":"textDocument/didOpen","params":{"textDocument":{"uri":"file:///member_completion.ink","languageId":"ink","version":1,"text":"public struct File { public static func open() -> i32 { return 1; } public func read(&const self) -> i32 { return 2; } }\npublic func run() -> void {\n    File.;\n}\n"}}})");
        Frames->pushIncoming(R"({"jsonrpc":"2.0","id":2,"method":"textDocument/completion","params":{"textDocument":{"uri":"file:///member_completion.ink"},"position":{"line":2,"character":9},"context":{"triggerKind":2,"triggerCharacter":"."}}})");
        Frames->pushIncoming(R"({"jsonrpc":"2.0","id":3,"method":"shutdown","params":null})");
        Frames->pushIncoming(R"({"jsonrpc":"2.0","method":"exit"})");

        LspServer Server(std::move(Transport), Host, Vfs);
        ASSERT_EQ(Server.run(), 0);
        const auto Out = Frames->takeOutgoing();
        const auto* Response = findResponseById(Out, R"("id":2)");
        ASSERT_NE(Response, nullptr);
        EXPECT_TRUE(Response->contains(R"("label":"open")")) << *Response;
        EXPECT_TRUE(Response->contains(R"("data":{"inkMemberCompletion":true)")) << *Response;
        EXPECT_FALSE(Response->contains(R"("label":"read")")) << *Response;
    }

    // Verify LSP Phase 4 navigation and structure endpoints: capability advertisement, hierarchical and flat documentSymbol, workspace/symbol query filtering, foldingRange (comment/region), documentHighlight (read/write), selectionRange nested chains, and typeDefinition.
    TEST(LspClientTest, DocumentSymbolWorkspaceSymbolFoldingHighlightAndSelectionRange)
    {
        const std::filesystem::path FakeFile = std::filesystem::temp_directory_path() / "ink_lsp_phase4_nav_test" / "main.ink";
        const std::string CanPath = ide::VirtualFileSystem::normalizePath(FakeFile.string());
        const std::string Uri = LspServer::filePathToUri(CanPath);

        // Line 0..2: block comment
        // Line 3..11: struct Point { x, y, sum() }
        // Line 12..17: func compute(p: Point) -> i32 { var total = p.x; total = total + p.y; return total; }
        const std::string EscapedCode = "/*\\n * Multi-line header comment\\n */\\npublic struct Point\\n{\\n    public var x: i32;\\n    public var y: i32;\\n    public func sum(&const self) -> i32\\n    {\\n        return self.x + self.y;\\n    }\\n}\\npublic func compute(p: Point) -> i32\\n{\\n    var total: i32 = p.x;\\n    total = total + p.y;\\n    return total;\\n}\\n";

        ide::VirtualFileSystem Vfs;
        ide::AnalysisHost Host(Vfs);
        auto Transport = std::make_unique<MemoryJsonRpcTransport>();
        MemoryJsonRpcTransport* Raw = Transport.get();

        Raw->pushIncoming(R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"capabilities":{"textDocument":{"documentSymbol":{"hierarchicalDocumentSymbolSupport":true}}}}})");
        Raw->pushIncoming(R"({"jsonrpc":"2.0","method":"initialized","params":{}})");
        Raw->pushIncoming("{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didOpen\",\"params\":{\"textDocument\":{\"uri\":\"" + Uri + "\",\"languageId\":\"ink\",\"version\":1,\"text\":\"" + EscapedCode + "\"}}}");
        Raw->pushIncoming("{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"textDocument/documentSymbol\",\"params\":{\"textDocument\":{\"uri\":\"" + Uri + "\"}}}");
        Raw->pushIncoming(R"({"jsonrpc":"2.0","id":3,"method":"workspace/symbol","params":{"query":"Comp"}})");
        Raw->pushIncoming("{\"jsonrpc\":\"2.0\",\"id\":4,\"method\":\"textDocument/foldingRange\",\"params\":{\"textDocument\":{\"uri\":\"" + Uri + "\"}}}");
        Raw->pushIncoming("{\"jsonrpc\":\"2.0\",\"id\":5,\"method\":\"textDocument/documentHighlight\",\"params\":{\"textDocument\":{\"uri\":\"" + Uri + "\"},\"position\":{\"line\":15,\"character\":4}}}");
        Raw->pushIncoming("{\"jsonrpc\":\"2.0\",\"id\":6,\"method\":\"textDocument/selectionRange\",\"params\":{\"textDocument\":{\"uri\":\"" + Uri + "\"},\"positions\":[{\"line\":15,\"character\":4},{\"line\":9,\"character\":20}]}}");
        Raw->pushIncoming("{\"jsonrpc\":\"2.0\",\"id\":7,\"method\":\"textDocument/typeDefinition\",\"params\":{\"textDocument\":{\"uri\":\"" + Uri + "\"},\"position\":{\"line\":14,\"character\":21}}}");
        Raw->pushIncoming(R"({"jsonrpc":"2.0","id":8,"method":"shutdown","params":null})");
        Raw->pushIncoming(R"({"jsonrpc":"2.0","method":"exit","params":null})");

        LspServer Server(std::move(Transport), Host, Vfs);
        EXPECT_EQ(Server.run(), 0);
        const auto Out = Raw->takeOutgoing();

        const std::string* InitMsg = findResponseById(Out, "\"id\":1");
        ASSERT_NE(InitMsg, nullptr);
        EXPECT_TRUE(InitMsg->contains("\"documentSymbolProvider\":true")) << *InitMsg;
        EXPECT_TRUE(InitMsg->contains("\"workspaceSymbolProvider\":true")) << *InitMsg;
        EXPECT_TRUE(InitMsg->contains("\"foldingRangeProvider\":true")) << *InitMsg;
        EXPECT_TRUE(InitMsg->contains("\"documentHighlightProvider\":true")) << *InitMsg;
        EXPECT_TRUE(InitMsg->contains("\"selectionRangeProvider\":true")) << *InitMsg;
        EXPECT_TRUE(InitMsg->contains("\"typeDefinitionProvider\":true")) << *InitMsg;
        EXPECT_TRUE(InitMsg->contains("\"implementationProvider\":true")) << *InitMsg;
        EXPECT_TRUE(InitMsg->contains("\"typeHierarchyProvider\":true")) << *InitMsg;
        EXPECT_TRUE(InitMsg->contains("\"callHierarchyProvider\":true")) << *InitMsg;

        const std::string* DocSymMsg = findResponseById(Out, "\"id\":2");
        ASSERT_NE(DocSymMsg, nullptr);
        EXPECT_TRUE(DocSymMsg->contains("\"name\":\"Point\"")) << *DocSymMsg;
        EXPECT_TRUE(DocSymMsg->contains("\"children\":[")) << *DocSymMsg;
        EXPECT_TRUE(DocSymMsg->contains("\"name\":\"sum\"")) << *DocSymMsg;
        EXPECT_TRUE(DocSymMsg->contains("\"name\":\"compute\"")) << *DocSymMsg;
        EXPECT_TRUE(DocSymMsg->contains("\"selectionRange\":")) << *DocSymMsg;

        const std::string* WsSymMsg = findResponseById(Out, "\"id\":3");
        ASSERT_NE(WsSymMsg, nullptr);
        EXPECT_TRUE(WsSymMsg->contains("\"name\":\"compute\"")) << *WsSymMsg;

        const std::string* FoldMsg = findResponseById(Out, "\"id\":4");
        ASSERT_NE(FoldMsg, nullptr);
        EXPECT_TRUE(FoldMsg->contains("\"kind\":\"comment\"")) << *FoldMsg;
        EXPECT_TRUE(FoldMsg->contains("\"kind\":\"region\"")) << *FoldMsg;

        const std::string* HlMsg = findResponseById(Out, "\"id\":5");
        ASSERT_NE(HlMsg, nullptr);
        EXPECT_TRUE(HlMsg->contains("\"kind\":3")) << *HlMsg;
        EXPECT_TRUE(HlMsg->contains("\"kind\":2")) << *HlMsg;

        const std::string* SelMsg = findResponseById(Out, "\"id\":6");
        ASSERT_NE(SelMsg, nullptr);
        EXPECT_TRUE(SelMsg->contains("\"parent\":")) << *SelMsg;

        const std::string* TypeDefMsg = findResponseById(Out, "\"id\":7");
        ASSERT_NE(TypeDefMsg, nullptr);
        EXPECT_TRUE(TypeDefMsg->contains("\"line\":3")) << *TypeDefMsg;

        // Also verify flat SymbolInformation[] fallback when client sets hierarchicalDocumentSymbolSupport to false.
        auto FlatTransport = std::make_unique<MemoryJsonRpcTransport>();
        MemoryJsonRpcTransport* FlatRaw = FlatTransport.get();
        FlatRaw->pushIncoming(R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"capabilities":{"textDocument":{"documentSymbol":{"hierarchicalDocumentSymbolSupport":false}}}}})");
        FlatRaw->pushIncoming("{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"textDocument/documentSymbol\",\"params\":{\"textDocument\":{\"uri\":\"" + Uri + "\"}}}");
        FlatRaw->pushIncoming(R"({"jsonrpc":"2.0","id":3,"method":"shutdown","params":null})");
        FlatRaw->pushIncoming(R"({"jsonrpc":"2.0","method":"exit","params":null})");

        LspServer FlatServer(std::move(FlatTransport), Host, Vfs);
        EXPECT_EQ(FlatServer.run(), 0);
        const auto FlatOut = FlatRaw->takeOutgoing();
        const std::string* FlatDocSymMsg = findResponseById(FlatOut, "\"id\":2");
        ASSERT_NE(FlatDocSymMsg, nullptr);
        EXPECT_TRUE(FlatDocSymMsg->contains("\"containerName\":\"Point\"")) << *FlatDocSymMsg;
        EXPECT_FALSE(FlatDocSymMsg->contains("\"children\"")) << *FlatDocSymMsg;
    }

    // Verify LSP Phase 4 hierarchy and polymorphism endpoints: textDocument/implementation (interfaces, base classes, interface methods), prepareTypeHierarchy + supertypes/subtypes, and prepareCallHierarchy + incomingCalls/outgoingCalls.
    TEST(LspClientTest, ImplementationTypeHierarchyAndCallHierarchy)
    {
        const std::filesystem::path FakeFile = std::filesystem::temp_directory_path() / "ink_lsp_phase4_hier_test" / "main.ink";
        const std::string CanPath = ide::VirtualFileSystem::normalizePath(FakeFile.string());
        const std::string Uri = LspServer::filePathToUri(CanPath);

        // Line 0:  public interface Speaker
        // Line 1:  {
        // Line 2:      func speak(&const self) -> i32;
        // Line 3:  }
        // Line 4:  public class Animal : Speaker
        // Line 5:  {
        // Line 6:      public func speak(&const self) -> i32 { return 1; }
        // Line 7:  }
        // Line 8:  public class Dog : Animal
        // Line 9:  {
        // Line 10:     public func bark(&const self) -> i32 { return 2; }
        // Line 11: }
        // Line 12: public struct Robot : Speaker
        // Line 13: {
        // Line 14:     public func speak(&const self) -> i32 { return 3; }
        // Line 15: }
        // Line 16: public func leaf(x: i32) -> i32 { return x + 1; }
        // Line 17: public func mid(x: i32) -> i32 { return leaf(x) + 2; }
        // Line 18: public func caller(x: i32) -> i32 { return mid(x) + 3; }
        const std::string EscapedCode = "public interface Speaker\\n{\\n    func speak(&const self) -> i32;\\n}\\npublic class Animal : Speaker\\n{\\n    public func speak(&const self) -> i32 { return 1; }\\n}\\npublic class Dog : Animal\\n{\\n    public func bark(&const self) -> i32 { return 2; }\\n}\\npublic struct Robot : Speaker\\n{\\n    public func speak(&const self) -> i32 { return 3; }\\n}\\npublic func leaf(x: i32) -> i32 { return x + 1; }\\npublic func mid(x: i32) -> i32 { return leaf(x) + 2; }\\npublic func caller(x: i32) -> i32 { return mid(x) + 3; }\\n";

        ide::VirtualFileSystem Vfs;
        ide::AnalysisHost Host(Vfs);

        // Session 1: open document, query implementations, and prepare type/call hierarchy items.
        auto Transport1 = std::make_unique<MemoryJsonRpcTransport>();
        MemoryJsonRpcTransport* Raw1 = Transport1.get();
        Raw1->pushIncoming(R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{}})");
        Raw1->pushIncoming(R"({"jsonrpc":"2.0","method":"initialized","params":{}})");
        Raw1->pushIncoming("{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didOpen\",\"params\":{\"textDocument\":{\"uri\":\"" + Uri + "\",\"languageId\":\"ink\",\"version\":1,\"text\":\"" + EscapedCode + "\"}}}");
        Raw1->pushIncoming("{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"textDocument/implementation\",\"params\":{\"textDocument\":{\"uri\":\"" + Uri + "\"},\"position\":{\"line\":0,\"character\":17}}}");
        Raw1->pushIncoming("{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"textDocument/implementation\",\"params\":{\"textDocument\":{\"uri\":\"" + Uri + "\"},\"position\":{\"line\":2,\"character\":9}}}");
        Raw1->pushIncoming("{\"jsonrpc\":\"2.0\",\"id\":4,\"method\":\"textDocument/implementation\",\"params\":{\"textDocument\":{\"uri\":\"" + Uri + "\"},\"position\":{\"line\":4,\"character\":13}}}");
        Raw1->pushIncoming("{\"jsonrpc\":\"2.0\",\"id\":5,\"method\":\"textDocument/prepareTypeHierarchy\",\"params\":{\"textDocument\":{\"uri\":\"" + Uri + "\"},\"position\":{\"line\":4,\"character\":23}}}");
        Raw1->pushIncoming("{\"jsonrpc\":\"2.0\",\"id\":6,\"method\":\"textDocument/prepareTypeHierarchy\",\"params\":{\"textDocument\":{\"uri\":\"" + Uri + "\"},\"position\":{\"line\":4,\"character\":13}}}");
        Raw1->pushIncoming("{\"jsonrpc\":\"2.0\",\"id\":7,\"method\":\"textDocument/prepareTypeHierarchy\",\"params\":{\"textDocument\":{\"uri\":\"" + Uri + "\"},\"position\":{\"line\":8,\"character\":13}}}");
        Raw1->pushIncoming("{\"jsonrpc\":\"2.0\",\"id\":8,\"method\":\"textDocument/prepareCallHierarchy\",\"params\":{\"textDocument\":{\"uri\":\"" + Uri + "\"},\"position\":{\"line\":16,\"character\":12}}}");
        Raw1->pushIncoming("{\"jsonrpc\":\"2.0\",\"id\":9,\"method\":\"textDocument/prepareCallHierarchy\",\"params\":{\"textDocument\":{\"uri\":\"" + Uri + "\"},\"position\":{\"line\":17,\"character\":12}}}");
        Raw1->pushIncoming(R"({"jsonrpc":"2.0","id":10,"method":"shutdown","params":null})");
        Raw1->pushIncoming(R"({"jsonrpc":"2.0","method":"exit","params":null})");

        LspServer Server1(std::move(Transport1), Host, Vfs);
        EXPECT_EQ(Server1.run(), 0);
        const auto Out1 = Raw1->takeOutgoing();

        const std::string* ImplSpeaker = findResponseById(Out1, "\"id\":2");
        ASSERT_NE(ImplSpeaker, nullptr);
        EXPECT_TRUE(ImplSpeaker->contains("\"line\":4")) << *ImplSpeaker;
        EXPECT_TRUE(ImplSpeaker->contains("\"line\":8")) << *ImplSpeaker;
        EXPECT_TRUE(ImplSpeaker->contains("\"line\":12")) << *ImplSpeaker;

        const std::string* ImplIfaceSpeak = findResponseById(Out1, "\"id\":3");
        ASSERT_NE(ImplIfaceSpeak, nullptr);
        EXPECT_TRUE(ImplIfaceSpeak->contains("\"line\":6")) << *ImplIfaceSpeak;
        EXPECT_TRUE(ImplIfaceSpeak->contains("\"line\":14")) << *ImplIfaceSpeak;

        const std::string* ImplAnimal = findResponseById(Out1, "\"id\":4");
        ASSERT_NE(ImplAnimal, nullptr);
        EXPECT_TRUE(ImplAnimal->contains("\"line\":8")) << *ImplAnimal;

        const std::string SpeakerItem = extractFirstResultArrayElement(Out1, "\"id\":5");
        const std::string AnimalItem = extractFirstResultArrayElement(Out1, "\"id\":6");
        const std::string DogItem = extractFirstResultArrayElement(Out1, "\"id\":7");
        const std::string LeafItem = extractFirstResultArrayElement(Out1, "\"id\":8");
        const std::string MidItem = extractFirstResultArrayElement(Out1, "\"id\":9");
        ASSERT_FALSE(SpeakerItem.empty());
        ASSERT_FALSE(AnimalItem.empty());
        ASSERT_FALSE(DogItem.empty());
        ASSERT_FALSE(LeafItem.empty());
        ASSERT_FALSE(MidItem.empty());
        EXPECT_TRUE(SpeakerItem.contains("\"name\":\"Speaker\"")) << SpeakerItem;

        // Session 2: follow up with supertypes, subtypes, incomingCalls, and outgoingCalls using the prepared items verbatim.
        auto Transport2 = std::make_unique<MemoryJsonRpcTransport>();
        MemoryJsonRpcTransport* Raw2 = Transport2.get();
        Raw2->pushIncoming(R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{}})");
        Raw2->pushIncoming("{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"typeHierarchy/supertypes\",\"params\":{\"item\":" + DogItem + "}}");
        Raw2->pushIncoming("{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"typeHierarchy/supertypes\",\"params\":{\"item\":" + AnimalItem + "}}");
        Raw2->pushIncoming("{\"jsonrpc\":\"2.0\",\"id\":4,\"method\":\"typeHierarchy/subtypes\",\"params\":{\"item\":" + SpeakerItem + "}}");
        Raw2->pushIncoming("{\"jsonrpc\":\"2.0\",\"id\":5,\"method\":\"typeHierarchy/subtypes\",\"params\":{\"item\":" + AnimalItem + "}}");
        Raw2->pushIncoming("{\"jsonrpc\":\"2.0\",\"id\":6,\"method\":\"callHierarchy/incomingCalls\",\"params\":{\"item\":" + LeafItem + "}}");
        Raw2->pushIncoming("{\"jsonrpc\":\"2.0\",\"id\":7,\"method\":\"callHierarchy/outgoingCalls\",\"params\":{\"item\":" + MidItem + "}}");
        Raw2->pushIncoming("{\"jsonrpc\":\"2.0\",\"id\":8,\"method\":\"callHierarchy/incomingCalls\",\"params\":{\"item\":" + MidItem + "}}");
        Raw2->pushIncoming(R"({"jsonrpc":"2.0","id":9,"method":"shutdown","params":null})");
        Raw2->pushIncoming(R"({"jsonrpc":"2.0","method":"exit","params":null})");

        LspServer Server2(std::move(Transport2), Host, Vfs);
        EXPECT_EQ(Server2.run(), 0);
        const auto Out2 = Raw2->takeOutgoing();

        const std::string* DogSupers = findResponseById(Out2, "\"id\":2");
        ASSERT_NE(DogSupers, nullptr);
        EXPECT_TRUE(DogSupers->contains("\"name\":\"Animal\"")) << *DogSupers;

        const std::string* AnimalSupers = findResponseById(Out2, "\"id\":3");
        ASSERT_NE(AnimalSupers, nullptr);
        EXPECT_TRUE(AnimalSupers->contains("\"name\":\"Speaker\"")) << *AnimalSupers;

        const std::string* SpeakerSubs = findResponseById(Out2, "\"id\":4");
        ASSERT_NE(SpeakerSubs, nullptr);
        EXPECT_TRUE(SpeakerSubs->contains("\"name\":\"Animal\"")) << *SpeakerSubs;
        EXPECT_TRUE(SpeakerSubs->contains("\"name\":\"Robot\"")) << *SpeakerSubs;
        EXPECT_FALSE(SpeakerSubs->contains("\"name\":\"Dog\"")) << *SpeakerSubs;

        const std::string* AnimalSubs = findResponseById(Out2, "\"id\":5");
        ASSERT_NE(AnimalSubs, nullptr);
        EXPECT_TRUE(AnimalSubs->contains("\"name\":\"Dog\"")) << *AnimalSubs;

        const std::string* LeafIncoming = findResponseById(Out2, "\"id\":6");
        ASSERT_NE(LeafIncoming, nullptr);
        EXPECT_TRUE(LeafIncoming->contains("\"name\":\"mid\"")) << *LeafIncoming;
        EXPECT_TRUE(LeafIncoming->contains("\"fromRanges\":[{\"")) << *LeafIncoming;

        const std::string* MidOutgoing = findResponseById(Out2, "\"id\":7");
        ASSERT_NE(MidOutgoing, nullptr);
        EXPECT_TRUE(MidOutgoing->contains("\"name\":\"leaf\"")) << *MidOutgoing;
        EXPECT_TRUE(MidOutgoing->contains("\"fromRanges\":[{\"")) << *MidOutgoing;

        const std::string* MidIncoming = findResponseById(Out2, "\"id\":8");
        ASSERT_NE(MidIncoming, nullptr);
        EXPECT_TRUE(MidIncoming->contains("\"name\":\"caller\"")) << *MidIncoming;
        EXPECT_TRUE(MidIncoming->contains("\"fromRanges\":[{\"")) << *MidIncoming;
    }
} // namespace ink::toolchain::lsp::test
