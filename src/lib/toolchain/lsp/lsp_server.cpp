#include "ink/toolchain/lsp/lsp_server.h"

#include "ink/core/diagnostic/diagnostic_formatter.h"
#include "ink/core/support/version.h"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <map>
#include <sstream>
#include <variant>
#include <vector>

namespace ink::toolchain::lsp
{
    namespace
    {
        // Minimal self-contained JSON DOM (no C++ exceptions).
        struct JsonVal;
        using JsonObj = std::map<std::string, JsonVal, std::less<>>;
        using JsonArr = std::vector<JsonVal>;

        struct JsonVal
        {
                std::variant<std::nullptr_t, bool, std::int64_t, std::string, JsonArr, JsonObj> Data = nullptr;

                const JsonObj* asObj() const noexcept
                {
                    return std::get_if<JsonObj>(&Data);
                }

                const JsonArr* asArr() const noexcept
                {
                    return std::get_if<JsonArr>(&Data);
                }

                const std::string* asStr() const noexcept
                {
                    return std::get_if<std::string>(&Data);
                }

                const std::int64_t* asInt() const noexcept
                {
                    return std::get_if<std::int64_t>(&Data);
                }

                const bool* asBool() const noexcept
                {
                    return std::get_if<bool>(&Data);
                }
        };

        std::string jsonEscape(std::string_view S)
        {
            std::string Out;
            Out.reserve(S.size() + 8U);
            Out.push_back('"');
            for (const unsigned char C : S)
            {
                switch (C)
                {
                case '"':
                    Out.append("\\\"");
                    break;
                case '\\':
                    Out.append("\\\\");
                    break;
                case '\b':
                    Out.append("\\b");
                    break;
                case '\f':
                    Out.append("\\f");
                    break;
                case '\n':
                    Out.append("\\n");
                    break;
                case '\r':
                    Out.append("\\r");
                    break;
                case '\t':
                    Out.append("\\t");
                    break;
                default:
                    if (C < 0x20U)
                    {
                        static constexpr char Hex[] = "0123456789abcdef";
                        Out.append("\\u00");
                        Out.push_back(Hex[(C >> 4U) & 0xFU]);
                        Out.push_back(Hex[C & 0xFU]);
                    }
                    else
                    {
                        Out.push_back(static_cast<char>(C));
                    }
                    break;
                }
            }
            Out.push_back('"');
            return Out;
        }

        std::string dumpJson(const JsonVal& V)
        {
            if (std::holds_alternative<std::nullptr_t>(V.Data))
            {
                return "null";
            }
            if (const auto* B = V.asBool())
            {
                return *B ? "true" : "false";
            }
            if (const auto* I = V.asInt())
            {
                return std::to_string(*I);
            }
            if (const auto* S = V.asStr())
            {
                return jsonEscape(*S);
            }
            if (const auto* A = V.asArr())
            {
                std::string Out = "[";
                for (std::size_t I = 0U; I < A->size(); ++I)
                {
                    if (I > 0U)
                    {
                        Out.push_back(',');
                    }
                    Out.append(dumpJson((*A)[I]));
                }
                Out.push_back(']');
                return Out;
            }
            if (const auto* O = V.asObj())
            {
                std::string Out = "{";
                bool First = true;
                for (const auto& [K, Val] : *O)
                {
                    if (!First)
                    {
                        Out.push_back(',');
                    }
                    First = false;
                    Out.append(jsonEscape(K));
                    Out.push_back(':');
                    Out.append(dumpJson(Val));
                }
                Out.push_back('}');
                return Out;
            }
            return "null";
        }

        class MiniJsonParser final
        {
            public:
                explicit MiniJsonParser(std::string_view Input)
                    : Input(Input)
                {
                }

                std::optional<JsonVal> parseRoot()
                {
                    skipWs();
                    auto V = parseValue();
                    if (!V)
                    {
                        return std::nullopt;
                    }
                    skipWs();
                    return Pos == Input.size() ? V : std::nullopt;
                }

            private:
                void skipWs() noexcept
                {
                    while (Pos < Input.size() && (Input[Pos] == ' ' || Input[Pos] == '\t' || Input[Pos] == '\r' || Input[Pos] == '\n'))
                    {
                        ++Pos;
                    }
                }

                std::optional<JsonVal> parseValue()
                {
                    skipWs();
                    if (Pos >= Input.size())
                    {
                        return std::nullopt;
                    }
                    const char C = Input[Pos];
                    if (C == '{')
                    {
                        return parseObject();
                    }
                    if (C == '[')
                    {
                        return parseArray();
                    }
                    if (C == '"')
                    {
                        auto S = parseString();
                        return S ? std::optional<JsonVal>(JsonVal{std::move(*S)}) : std::nullopt;
                    }
                    if (C == 't' && Input.substr(Pos, 4U) == "true")
                    {
                        Pos += 4U;
                        return JsonVal{true};
                    }
                    if (C == 'f' && Input.substr(Pos, 5U) == "false")
                    {
                        Pos += 5U;
                        return JsonVal{false};
                    }
                    if (C == 'n' && Input.substr(Pos, 4U) == "null")
                    {
                        Pos += 4U;
                        return JsonVal{nullptr};
                    }
                    if (C == '-' || (C >= '0' && C <= '9'))
                    {
                        return parseNumber();
                    }
                    return std::nullopt;
                }

                std::optional<JsonVal> parseObject()
                {
                    ++Pos; // '{'
                    skipWs();
                    JsonObj Obj;
                    if (Pos < Input.size() && Input[Pos] == '}')
                    {
                        ++Pos;
                        return JsonVal{std::move(Obj)};
                    }
                    while (Pos < Input.size())
                    {
                        skipWs();
                        auto Key = parseString();
                        if (!Key)
                        {
                            return std::nullopt;
                        }
                        skipWs();
                        if (Pos >= Input.size() || Input[Pos] != ':')
                        {
                            return std::nullopt;
                        }
                        ++Pos;
                        auto Val = parseValue();
                        if (!Val)
                        {
                            return std::nullopt;
                        }
                        Obj.insert_or_assign(std::move(*Key), std::move(*Val));
                        skipWs();
                        if (Pos < Input.size() && Input[Pos] == ',')
                        {
                            ++Pos;
                            continue;
                        }
                        if (Pos < Input.size() && Input[Pos] == '}')
                        {
                            ++Pos;
                            return JsonVal{std::move(Obj)};
                        }
                        return std::nullopt;
                    }
                    return std::nullopt;
                }

                std::optional<JsonVal> parseArray()
                {
                    ++Pos; // '['
                    skipWs();
                    JsonArr Arr;
                    if (Pos < Input.size() && Input[Pos] == ']')
                    {
                        ++Pos;
                        return JsonVal{std::move(Arr)};
                    }
                    while (Pos < Input.size())
                    {
                        auto Val = parseValue();
                        if (!Val)
                        {
                            return std::nullopt;
                        }
                        Arr.push_back(std::move(*Val));
                        skipWs();
                        if (Pos < Input.size() && Input[Pos] == ',')
                        {
                            ++Pos;
                            continue;
                        }
                        if (Pos < Input.size() && Input[Pos] == ']')
                        {
                            ++Pos;
                            return JsonVal{std::move(Arr)};
                        }
                        return std::nullopt;
                    }
                    return std::nullopt;
                }

                static void appendUtf8(std::string& Out, std::uint32_t Cp)
                {
                    if (Cp < 0x80U)
                    {
                        Out.push_back(static_cast<char>(Cp));
                    }
                    else if (Cp < 0x800U)
                    {
                        Out.push_back(static_cast<char>(0xC0U | (Cp >> 6U)));
                        Out.push_back(static_cast<char>(0x80U | (Cp & 0x3FU)));
                    }
                    else if (Cp < 0x10000U)
                    {
                        Out.push_back(static_cast<char>(0xE0U | (Cp >> 12U)));
                        Out.push_back(static_cast<char>(0x80U | ((Cp >> 6U) & 0x3FU)));
                        Out.push_back(static_cast<char>(0x80U | (Cp & 0x3FU)));
                    }
                    else
                    {
                        Out.push_back(static_cast<char>(0xF0U | (Cp >> 18U)));
                        Out.push_back(static_cast<char>(0x80U | ((Cp >> 12U) & 0x3FU)));
                        Out.push_back(static_cast<char>(0x80U | ((Cp >> 6U) & 0x3FU)));
                        Out.push_back(static_cast<char>(0x80U | (Cp & 0x3FU)));
                    }
                }

                std::optional<std::uint16_t> parseHex4() noexcept
                {
                    if (Pos + 4U > Input.size())
                    {
                        return std::nullopt;
                    }
                    std::uint16_t Val = 0U;
                    for (std::size_t I = 0U; I < 4U; ++I)
                    {
                        const char C = Input[Pos++];
                        Val <<= 4U;
                        if (C >= '0' && C <= '9')
                        {
                            Val |= static_cast<std::uint16_t>(C - '0');
                        }
                        else if (C >= 'a' && C <= 'f')
                        {
                            Val |= static_cast<std::uint16_t>(10 + (C - 'a'));
                        }
                        else if (C >= 'A' && C <= 'F')
                        {
                            Val |= static_cast<std::uint16_t>(10 + (C - 'A'));
                        }
                        else
                        {
                            return std::nullopt;
                        }
                    }
                    return Val;
                }

                std::optional<std::string> parseString()
                {
                    if (Pos >= Input.size() || Input[Pos] != '"')
                    {
                        return std::nullopt;
                    }
                    ++Pos;
                    std::string Out;
                    while (Pos < Input.size())
                    {
                        const char C = Input[Pos++];
                        if (C == '"')
                        {
                            return Out;
                        }
                        if (C == '\\')
                        {
                            if (Pos >= Input.size())
                            {
                                return std::nullopt;
                            }
                            const char Esc = Input[Pos++];
                            switch (Esc)
                            {
                            case '"':
                                Out.push_back('"');
                                break;
                            case '\\':
                                Out.push_back('\\');
                                break;
                            case '/':
                                Out.push_back('/');
                                break;
                            case 'b':
                                Out.push_back('\b');
                                break;
                            case 'f':
                                Out.push_back('\f');
                                break;
                            case 'n':
                                Out.push_back('\n');
                                break;
                            case 'r':
                                Out.push_back('\r');
                                break;
                            case 't':
                                Out.push_back('\t');
                                break;
                            case 'u':
                                {
                                    auto U1 = parseHex4();
                                    if (!U1)
                                    {
                                        return std::nullopt;
                                    }
                                    std::uint32_t Cp = *U1;
                                    if (Cp >= 0xD800U && Cp <= 0xDBFFU && Pos + 2U <= Input.size() && Input[Pos] == '\\' && Input[Pos + 1U] == 'u')
                                    {
                                        Pos += 2U;
                                        auto U2 = parseHex4();
                                        if (!U2 || *U2 < 0xDC00U || *U2 > 0xDFFFU)
                                        {
                                            return std::nullopt;
                                        }
                                        Cp = 0x10000U + (((Cp - 0xD800U) << 10U) | (*U2 - 0xDC00U));
                                    }
                                    appendUtf8(Out, Cp);
                                    break;
                                }
                            default:
                                return std::nullopt;
                            }
                        }
                        else
                        {
                            Out.push_back(C);
                        }
                    }
                    return std::nullopt;
                }

                std::optional<JsonVal> parseNumber()
                {
                    const std::size_t Start = Pos;
                    if (Input[Pos] == '-')
                    {
                        ++Pos;
                    }
                    while (Pos < Input.size() && Input[Pos] >= '0' && Input[Pos] <= '9')
                    {
                        ++Pos;
                    }
                    if (Pos < Input.size() && (Input[Pos] == '.' || Input[Pos] == 'e' || Input[Pos] == 'E'))
                    {
                        while (Pos < Input.size() && ((Input[Pos] >= '0' && Input[Pos] <= '9') || Input[Pos] == '.' || Input[Pos] == 'e' || Input[Pos] == 'E' || Input[Pos] == '+' || Input[Pos] == '-'))
                        {
                            ++Pos;
                        }
                    }
                    std::int64_t Parsed = 0;
                    const std::string_view Slice = Input.substr(Start, Pos - Start);
                    std::from_chars(Slice.data(), Slice.data() + Slice.size(), Parsed);
                    return JsonVal{Parsed};
                }

                std::string_view Input;
                std::size_t Pos = 0U;
        };

        const JsonVal* findKey(const JsonObj& Obj, std::string_view Key) noexcept
        {
            const auto It = Obj.find(Key);
            return It == Obj.end() ? nullptr : &It->second;
        }

        std::string percentDecodeUri(std::string_view S)
        {
            std::string Out;
            Out.reserve(S.size());
            auto HexVal = [](char C) -> int
            {
                if (C >= '0' && C <= '9')
                {
                    return C - '0';
                }
                if (C >= 'a' && C <= 'f')
                {
                    return 10 + (C - 'a');
                }
                if (C >= 'A' && C <= 'F')
                {
                    return 10 + (C - 'A');
                }
                return -1;
            };
            for (std::size_t I = 0U; I < S.size(); ++I)
            {
                if (S[I] == '%' && I + 2U < S.size())
                {
                    const int Hi = HexVal(S[I + 1U]);
                    const int Lo = HexVal(S[I + 2U]);
                    if (Hi >= 0 && Lo >= 0)
                    {
                        Out.push_back(static_cast<char>((Hi << 4) | Lo));
                        I += 2U;
                        continue;
                    }
                }
                Out.push_back(S[I]);
            }
            return Out;
        }

        std::string percentEncodePath(std::string_view S)
        {
            static constexpr char Hex[] = "0123456789ABCDEF";
            std::string Out;
            Out.reserve(S.size() + 8U);
            for (const unsigned char C : S)
            {
                if ((C >= 'A' && C <= 'Z') || (C >= 'a' && C <= 'z') || (C >= '0' && C <= '9') || C == '/' || C == '-' || C == '_' || C == '.' || C == '~' || C == ':')
                {
                    Out.push_back(static_cast<char>(C));
                }
                else
                {
                    Out.push_back('%');
                    Out.push_back(Hex[(C >> 4U) & 0xFU]);
                    Out.push_back(Hex[C & 0xFU]);
                }
            }
            return Out;
        }

        JsonObj makeRangeJson(std::string_view Text, core::SourceRange Span, PositionEncoding Enc)
        {
            const std::uint32_t B = Span.isValid() ? static_cast<std::uint32_t>(std::min<std::size_t>(Span.getBegin().getByteOffset(), Text.size())) : 0U;
            const std::uint32_t E = Span.isValid() ? static_cast<std::uint32_t>(std::min<std::size_t>(Span.getEnd().getByteOffset(), Text.size())) : B;
            const auto StartPos = OffsetCoordinateMapper::byteOffsetToLspPosition(Text, B, Enc).value_or(std::pair{0U, 0U});
            const auto EndPos = OffsetCoordinateMapper::byteOffsetToLspPosition(Text, E, Enc).value_or(StartPos);
            JsonObj StartObj;
            StartObj["line"] = JsonVal{static_cast<std::int64_t>(StartPos.first)};
            StartObj["character"] = JsonVal{static_cast<std::int64_t>(StartPos.second)};
            JsonObj EndObj;
            EndObj["line"] = JsonVal{static_cast<std::int64_t>(EndPos.first)};
            EndObj["character"] = JsonVal{static_cast<std::int64_t>(EndPos.second)};
            JsonObj RangeObj;
            RangeObj["start"] = JsonVal{std::move(StartObj)};
            RangeObj["end"] = JsonVal{std::move(EndObj)};
            return RangeObj;
        }

        std::optional<std::pair<std::string, std::uint32_t>> extractDocPosition(const JsonObj& Params, const ide::AnalysisSnapshot& Snap, PositionEncoding Enc)
        {
            const auto* Td = findKey(Params, "textDocument");
            const auto* PosVal = findKey(Params, "position");
            if (Td == nullptr || PosVal == nullptr || Td->asObj() == nullptr || PosVal->asObj() == nullptr)
            {
                return std::nullopt;
            }
            const auto* UriVal = findKey(*Td->asObj(), "uri");
            const auto* LineVal = findKey(*PosVal->asObj(), "line");
            const auto* CharVal = findKey(*PosVal->asObj(), "character");
            if (UriVal == nullptr || UriVal->asStr() == nullptr || LineVal == nullptr || LineVal->asInt() == nullptr || CharVal == nullptr || CharVal->asInt() == nullptr)
            {
                return std::nullopt;
            }
            const auto PathOpt = LspServer::uriToFilePath(*UriVal->asStr());
            if (!PathOpt)
            {
                return std::nullopt;
            }
            const auto DocOpt = Snap.document(*PathOpt);
            if (!DocOpt || DocOpt->Utf8Text == nullptr)
            {
                return std::nullopt;
            }
            const auto ByteOpt = OffsetCoordinateMapper::lspPositionToByteOffset(*DocOpt->Utf8Text, static_cast<std::uint32_t>(*LineVal->asInt()), static_cast<std::uint32_t>(*CharVal->asInt()), Enc);
            if (!ByteOpt)
            {
                return std::nullopt;
            }
            return std::pair{*PathOpt, *ByteOpt};
        }

        int mapCompletionItemKind(ide::CompletionCandidate::Kind Kind) noexcept
        {
            switch (Kind)
            {
            case ide::CompletionCandidate::Kind::Module:
                return 9;
            case ide::CompletionCandidate::Kind::Type:
                return 22;
            case ide::CompletionCandidate::Kind::Interface:
                return 8;
            case ide::CompletionCandidate::Kind::EnumVariant:
                return 20;
            case ide::CompletionCandidate::Kind::Function:
                return 3;
            case ide::CompletionCandidate::Kind::Method:
                return 2;
            case ide::CompletionCandidate::Kind::Field:
                return 5;
            case ide::CompletionCandidate::Kind::Variable:
                return 6;
            case ide::CompletionCandidate::Kind::Attribute:
            case ide::CompletionCandidate::Kind::Decorator:
                return 15;
            case ide::CompletionCandidate::Kind::Keyword:
                return 14;
            }
            return 1;
        }
    } // namespace

    LspServer::LspServer(std::unique_ptr<JsonRpcTransport> Transport, ide::AnalysisHost& Host, ide::VirtualFileSystem& Vfs, LspServerOptions Options)
        : Transport(std::move(Transport)),
          Host(Host),
          Vfs(Vfs),
          Options(std::move(Options)),
          NegotiatedEncoding(this->Options.PreferredEncoding)
    {
    }

    LspServer::~LspServer() = default;

    std::string LspServer::filePathToUri(std::string_view CanonicalPath)
    {
        if (CanonicalPath.starts_with("ink-meta://") || CanonicalPath.starts_with("file://"))
        {
            return std::string(CanonicalPath);
        }
        std::string Norm = ide::VirtualFileSystem::normalizePath(CanonicalPath);
        if (!Norm.empty() && Norm.front() != '/')
        {
            return "file:///" + percentEncodePath(Norm);
        }
        return "file://" + percentEncodePath(Norm);
    }

    std::optional<std::string> LspServer::uriToFilePath(std::string_view Uri)
    {
        if (!Uri.starts_with("file://"))
        {
            return std::nullopt;
        }
        std::string Rest = percentDecodeUri(Uri.substr(7U));
        if (Rest.size() >= 3U && Rest[0] == '/' && Rest[2] == ':')
        {
            Rest.erase(Rest.begin());
        }
        return ide::VirtualFileSystem::normalizePath(Rest);
    }

    int LspServer::run()
    {
        while (!ExitReceived)
        {
            auto FrameRes = Transport->readFrame();
            if (!FrameRes)
            {
                return 1;
            }
            if (!FrameRes->has_value())
            {
                break;
            }
            handleIncomingFrame(**FrameRes);
        }
        return ExitCode;
    }

    void LspServer::sendResponse(std::string_view RequestIdJson, std::string_view ResultJson)
    {
        std::string Msg = "{\"jsonrpc\":\"2.0\",\"id\":";
        Msg.append(RequestIdJson);
        Msg.append(",\"result\":");
        Msg.append(ResultJson);
        Msg.push_back('}');
        static_cast<void>(Transport->writeFrame(Msg));
    }

    void LspServer::sendError(std::string_view RequestIdJson, std::int64_t Code, std::string_view Message)
    {
        std::string Msg = "{\"jsonrpc\":\"2.0\",\"id\":";
        Msg.append(RequestIdJson);
        Msg.append(",\"error\":{\"code\":");
        Msg.append(std::to_string(Code));
        Msg.append(",\"message\":");
        Msg.append(jsonEscape(Message));
        Msg.append("}}");
        static_cast<void>(Transport->writeFrame(Msg));
    }

    void LspServer::sendNotification(std::string_view Method, std::string_view ParamsJson)
    {
        std::string Msg = "{\"jsonrpc\":\"2.0\",\"method\":";
        Msg.append(jsonEscape(Method));
        Msg.append(",\"params\":");
        Msg.append(ParamsJson);
        Msg.push_back('}');
        static_cast<void>(Transport->writeFrame(Msg));
    }

    void LspServer::publishDiagnosticsFor(std::string_view CanonicalPath, const ide::AnalysisSnapshot& Snap)
    {
        if (!Host.isCurrent(Snap))
        {
            return;
        }
        const auto DocOpt = Snap.document(CanonicalPath);
        const std::string_view Text = (DocOpt && DocOpt->Utf8Text != nullptr) ? std::string_view(*DocOpt->Utf8Text) : std::string_view{};
        auto DiagsRes = Snap.diagnostics(CanonicalPath, core::CancellationToken{});
        if (!DiagsRes)
        {
            return;
        }
        if (!Host.isCurrent(Snap))
        {
            return;
        }

        JsonArr DiagArr;
        for (const auto& D : *DiagsRes)
        {
            JsonObj Item;
            Item["range"] = JsonVal{makeRangeJson(Text, D.Span, NegotiatedEncoding)};
            const auto Sev = D.effectiveSeverity();
            Item["severity"] = JsonVal{static_cast<std::int64_t>(Sev == core::DiagnosticSeverity::Error ? 1 : (Sev == core::DiagnosticSeverity::Warning ? 2 : 3))};
            Item["code"] = JsonVal{std::string(core::diagnosticCode(D.Kind))};
            Item["source"] = JsonVal{std::string("ink")};
            Item["message"] = JsonVal{core::formatDiagnosticMessage(D).Message};

            if (!D.Related.empty())
            {
                JsonArr RelArr;
                for (const auto& Rel : D.Related)
                {
                    if (auto RelLoc = Snap.diagnosticLocation(CanonicalPath, Rel.Source, Rel.Span); RelLoc.has_value())
                    {
                        const auto RelDoc = Snap.document(RelLoc->CanonicalPath);
                        const std::string_view RelText = (RelDoc && RelDoc->Utf8Text != nullptr) ? std::string_view(*RelDoc->Utf8Text) : std::string_view{};
                        JsonObj LocObj;
                        LocObj["uri"] = JsonVal{filePathToUri(RelLoc->CanonicalPath)};
                        LocObj["range"] = JsonVal{makeRangeJson(RelText, RelLoc->Span, NegotiatedEncoding)};
                        JsonObj RelObj;
                        RelObj["location"] = JsonVal{std::move(LocObj)};
                        RelObj["message"] = JsonVal{std::string("related diagnostic site")};
                        RelArr.push_back(JsonVal{std::move(RelObj)});
                    }
                }
                if (!RelArr.empty())
                {
                    Item["relatedInformation"] = JsonVal{std::move(RelArr)};
                }
            }
            DiagArr.push_back(JsonVal{std::move(Item)});
        }

        JsonObj Params;
        Params["uri"] = JsonVal{filePathToUri(CanonicalPath)};
        if (DocOpt && DocOpt->DocumentVersion.has_value())
        {
            Params["version"] = JsonVal{*DocOpt->DocumentVersion};
        }
        Params["diagnostics"] = JsonVal{std::move(DiagArr)};
        sendNotification("textDocument/publishDiagnostics", dumpJson(JsonVal{std::move(Params)}));
    }

    void LspServer::handleIncomingFrame(std::string_view JsonUtf8)
    {
        MiniJsonParser Parser(JsonUtf8);
        auto RootOpt = Parser.parseRoot();
        if (!RootOpt || RootOpt->asObj() == nullptr)
        {
            return;
        }
        const auto& Obj = *RootOpt->asObj();
        const auto* MethodVal = findKey(Obj, "method");
        if (MethodVal == nullptr || MethodVal->asStr() == nullptr)
        {
            return;
        }
        const std::string& Method = *MethodVal->asStr();
        const auto* IdVal = findKey(Obj, "id");
        const auto* ParamsVal = findKey(Obj, "params");
        const std::string ParamsJson = ParamsVal != nullptr ? dumpJson(*ParamsVal) : "{}";

        if (IdVal != nullptr)
        {
            handleRequest(dumpJson(*IdVal), Method, ParamsJson);
        }
        else
        {
            handleNotification(Method, ParamsJson);
        }
    }

    void LspServer::handleNotification(std::string_view Method, std::string_view ParamsJson)
    {
        if (Method == "exit")
        {
            ExitReceived = true;
            ExitCode = ShutdownRequested ? 0 : 1;
            return;
        }
        if (Method == "initialized" || Method == "$/cancelRequest")
        {
            if (Method == "$/cancelRequest")
            {
                Host.cancelInFlightQueries();
            }
            return;
        }

        MiniJsonParser Parser(ParamsJson);
        auto Parsed = Parser.parseRoot();
        if (!Parsed || Parsed->asObj() == nullptr)
        {
            return;
        }
        const auto& Params = *Parsed->asObj();

        if (Method == "textDocument/didOpen")
        {
            const auto* Td = findKey(Params, "textDocument");
            if (Td == nullptr || Td->asObj() == nullptr)
            {
                return;
            }
            const auto* UriVal = findKey(*Td->asObj(), "uri");
            const auto* VerVal = findKey(*Td->asObj(), "version");
            const auto* TextVal = findKey(*Td->asObj(), "text");
            if (!UriVal || !UriVal->asStr() || !VerVal || !VerVal->asInt() || !TextVal || !TextVal->asStr())
            {
                return;
            }
            const auto PathOpt = uriToFilePath(*UriVal->asStr());
            if (!PathOpt)
            {
                return;
            }
            OpenDocVersions[*PathOpt] = *VerVal->asInt();
            Vfs.setOverlay(*PathOpt, *VerVal->asInt(), *TextVal->asStr());
            if (Host.snapshot().generation() == 0U)
            {
                Host.configureStandalone(*PathOpt, Options.EnvOptions, Options.AllowComptimeIo);
            }
            else
            {
                const std::array<std::string, 1U> Changed{*PathOpt};
                Host.applyFileChanges(Changed);
            }
            publishDiagnosticsFor(*PathOpt, Host.snapshot());
            return;
        }

        if (Method == "textDocument/didChange")
        {
            const auto* Td = findKey(Params, "textDocument");
            const auto* Changes = findKey(Params, "contentChanges");
            if (!Td || !Td->asObj() || !Changes || !Changes->asArr())
            {
                return;
            }
            const auto* UriVal = findKey(*Td->asObj(), "uri");
            const auto* VerVal = findKey(*Td->asObj(), "version");
            if (!UriVal || !UriVal->asStr() || !VerVal || !VerVal->asInt())
            {
                return;
            }
            const auto PathOpt = uriToFilePath(*UriVal->asStr());
            if (!PathOpt)
            {
                return;
            }
            const std::int64_t NewVer = *VerVal->asInt();
            if (const auto VIt = OpenDocVersions.find(*PathOpt); VIt != OpenDocVersions.end() && NewVer < VIt->second)
            {
                // Ignore stale out-of-order version!
                return;
            }
            std::string CurText;
            if (auto Read = Vfs.readFile(*PathOpt); Read.has_value())
            {
                CurText = std::move(*Read);
            }
            for (const auto& ChangeVal : *Changes->asArr())
            {
                const auto* ChangeObj = ChangeVal.asObj();
                if (ChangeObj == nullptr)
                {
                    continue;
                }
                const auto* TextVal = findKey(*ChangeObj, "text");
                if (TextVal == nullptr || TextVal->asStr() == nullptr)
                {
                    continue;
                }
                const auto* RangeVal = findKey(*ChangeObj, "range");
                if (RangeVal == nullptr || RangeVal->asObj() == nullptr)
                {
                    CurText = *TextVal->asStr();
                }
                else
                {
                    const auto* StartV = findKey(*RangeVal->asObj(), "start");
                    const auto* EndV = findKey(*RangeVal->asObj(), "end");
                    if (!StartV || !StartV->asObj() || !EndV || !EndV->asObj())
                    {
                        continue;
                    }
                    const auto* SL = findKey(*StartV->asObj(), "line");
                    const auto* SC = findKey(*StartV->asObj(), "character");
                    const auto* EL = findKey(*EndV->asObj(), "line");
                    const auto* EC = findKey(*EndV->asObj(), "character");
                    if (!SL || !SL->asInt() || !SC || !SC->asInt() || !EL || !EL->asInt() || !EC || !EC->asInt())
                    {
                        continue;
                    }
                    const auto B = OffsetCoordinateMapper::lspPositionToByteOffset(CurText, static_cast<std::uint32_t>(*SL->asInt()), static_cast<std::uint32_t>(*SC->asInt()), NegotiatedEncoding);
                    const auto E = OffsetCoordinateMapper::lspPositionToByteOffset(CurText, static_cast<std::uint32_t>(*EL->asInt()), static_cast<std::uint32_t>(*EC->asInt()), NegotiatedEncoding);
                    if (B && E && *B <= *E && *E <= CurText.size())
                    {
                        CurText.replace(*B, *E - *B, *TextVal->asStr());
                    }
                }
            }
            OpenDocVersions[*PathOpt] = NewVer;
            Vfs.setOverlay(*PathOpt, NewVer, std::move(CurText));
            const std::array<std::string, 1U> Changed{*PathOpt};
            Host.applyFileChanges(Changed);
            publishDiagnosticsFor(*PathOpt, Host.snapshot());
            return;
        }

        if (Method == "textDocument/didClose")
        {
            const auto* Td = findKey(Params, "textDocument");
            if (Td && Td->asObj())
            {
                if (const auto* UriVal = findKey(*Td->asObj(), "uri"); UriVal && UriVal->asStr())
                {
                    if (const auto PathOpt = uriToFilePath(*UriVal->asStr()))
                    {
                        OpenDocVersions.erase(*PathOpt);
                        Vfs.removeOverlay(*PathOpt);
                        const std::array<std::string, 1U> Changed{*PathOpt};
                        Host.applyFileChanges(Changed);
                    }
                }
            }
            return;
        }

        if (Method == "textDocument/didSave")
        {
            const auto* Td = findKey(Params, "textDocument");
            if (Td && Td->asObj())
            {
                if (const auto* UriVal = findKey(*Td->asObj(), "uri"); UriVal && UriVal->asStr())
                {
                    if (const auto PathOpt = uriToFilePath(*UriVal->asStr()))
                    {
                        const std::array<std::string, 1U> Changed{*PathOpt};
                        Host.applyFileChanges(Changed);
                        publishDiagnosticsFor(*PathOpt, Host.snapshot());
                    }
                }
            }
            return;
        }
    }

    void LspServer::handleRequest(std::string_view RequestIdJson, std::string_view Method, std::string_view ParamsJson)
    {
        if (Method == "shutdown")
        {
            ShutdownRequested = true;
            sendResponse(RequestIdJson, "null");
            return;
        }
        if (ShutdownRequested)
        {
            sendError(RequestIdJson, -32600, "server is shutting down");
            return;
        }

        MiniJsonParser Parser(ParamsJson);
        auto Parsed = Parser.parseRoot();
        const JsonObj EmptyObj;
        const JsonObj& Params = (Parsed && Parsed->asObj() != nullptr) ? *Parsed->asObj() : EmptyObj;

        if (Method == "initialize")
        {
            Initialized = true;
            // Negotiate positionEncoding from client capabilities.general.positionEncodings.
            NegotiatedEncoding = PositionEncoding::Utf16;
            if (const auto* Caps = findKey(Params, "capabilities"); Caps && Caps->asObj())
            {
                if (const auto* Gen = findKey(*Caps->asObj(), "general"); Gen && Gen->asObj())
                {
                    if (const auto* Encs = findKey(*Gen->asObj(), "positionEncodings"); Encs && Encs->asArr())
                    {
                        bool ClientSupportsUtf8 = false;
                        for (const auto& E : *Encs->asArr())
                        {
                            if (E.asStr() && *E.asStr() == "utf-8")
                            {
                                ClientSupportsUtf8 = true;
                            }
                        }
                        if (ClientSupportsUtf8 && Options.PreferredEncoding == PositionEncoding::Utf8)
                        {
                            NegotiatedEncoding = PositionEncoding::Utf8;
                        }
                    }
                }
            }

            JsonObj Legend;
            JsonArr Types;
            for (const char* T : {"namespace", "type", "class", "enum", "interface", "struct", "typeParameter", "parameter", "variable", "property", "enumMember", "function", "method", "macro", "keyword", "comment", "string", "number", "operator"})
            {
                Types.push_back(JsonVal{std::string(T)});
            }
            JsonArr Mods;
            for (const char* M : {"declaration", "readonly", "static", "deprecated", "defaultLibrary"})
            {
                Mods.push_back(JsonVal{std::string(M)});
            }
            Legend["tokenTypes"] = JsonVal{std::move(Types)};
            Legend["tokenModifiers"] = JsonVal{std::move(Mods)};

            JsonObj SemTokCap;
            SemTokCap["legend"] = JsonVal{std::move(Legend)};
            SemTokCap["full"] = JsonVal{true};

            JsonObj CompCap;
            CompCap["triggerCharacters"] = JsonVal{JsonArr{JsonVal{std::string(".")}, JsonVal{std::string(":")}}};

            JsonObj SigCap;
            SigCap["triggerCharacters"] = JsonVal{JsonArr{JsonVal{std::string("(")}, JsonVal{std::string(",")}}};

            JsonObj RenameCap;
            RenameCap["prepareProvider"] = JsonVal{true};

            JsonObj ServerCaps;
            ServerCaps["positionEncoding"] = JsonVal{std::string(NegotiatedEncoding == PositionEncoding::Utf8 ? "utf-8" : "utf-16")};
            ServerCaps["textDocumentSync"] = JsonVal{static_cast<std::int64_t>(2)};
            ServerCaps["hoverProvider"] = JsonVal{true};
            ServerCaps["definitionProvider"] = JsonVal{true};
            ServerCaps["referencesProvider"] = JsonVal{true};
            ServerCaps["renameProvider"] = JsonVal{std::move(RenameCap)};
            ServerCaps["completionProvider"] = JsonVal{std::move(CompCap)};
            ServerCaps["signatureHelpProvider"] = JsonVal{std::move(SigCap)};
            ServerCaps["semanticTokensProvider"] = JsonVal{std::move(SemTokCap)};
            ServerCaps["inlayHintProvider"] = JsonVal{true};
            ServerCaps["documentFormattingProvider"] = JsonVal{true};
            ServerCaps["documentRangeFormattingProvider"] = JsonVal{true};
            ServerCaps["codeActionProvider"] = JsonVal{true};

            JsonObj ServerInfo;
            ServerInfo["name"] = JsonVal{std::string("ink-lsp")};
            ServerInfo["version"] = JsonVal{ink::core::DefaultInkVersion.toString()};

            JsonObj Result;
            Result["capabilities"] = JsonVal{std::move(ServerCaps)};
            Result["serverInfo"] = JsonVal{std::move(ServerInfo)};
            sendResponse(RequestIdJson, dumpJson(JsonVal{std::move(Result)}));
            return;
        }

        const ide::AnalysisSnapshot Snap = Host.snapshot();
        const core::CancellationToken Cancel;

        if (Method == "ink/signaturePreview")
        {
            if (const auto* UriVal = findKey(Params, "uri"); UriVal && UriVal->asStr())
            {
                if (const auto It = SignaturePreviews.find(*UriVal->asStr()); It != SignaturePreviews.end())
                {
                    JsonObj Res;
                    Res["uri"] = JsonVal{It->first};
                    Res["text"] = JsonVal{It->second};
                    sendResponse(RequestIdJson, dumpJson(JsonVal{std::move(Res)}));
                    return;
                }
            }
            sendResponse(RequestIdJson, "null");
            return;
        }

        if (Method == "ink/inactiveRanges")
        {
            const auto* Td = findKey(Params, "textDocument");
            if (!Td || !Td->asObj())
            {
                sendResponse(RequestIdJson, "[]");
                return;
            }
            const auto* UriVal = findKey(*Td->asObj(), "uri");
            if (!UriVal || !UriVal->asStr())
            {
                sendResponse(RequestIdJson, "[]");
                return;
            }
            const auto PathOpt = uriToFilePath(*UriVal->asStr());
            if (!PathOpt)
            {
                sendResponse(RequestIdJson, "[]");
                return;
            }
            const auto DocOpt = Snap.document(*PathOpt);
            const std::string_view Text = (DocOpt && DocOpt->Utf8Text != nullptr) ? std::string_view(*DocOpt->Utf8Text) : std::string_view{};
            auto RangesRes = Snap.inactivePreprocessorRanges(*PathOpt, Cancel);
            if (!RangesRes)
            {
                sendError(RequestIdJson, -32800, "request cancelled");
                return;
            }
            JsonArr Arr;
            for (const auto& R : *RangesRes)
            {
                Arr.push_back(JsonVal{makeRangeJson(Text, R, NegotiatedEncoding)});
            }
            sendResponse(RequestIdJson, dumpJson(JsonVal{std::move(Arr)}));
            return;
        }

        if (Method == "textDocument/hover")
        {
            const auto DocPos = extractDocPosition(Params, Snap, NegotiatedEncoding);
            if (!DocPos)
            {
                sendResponse(RequestIdJson, "null");
                return;
            }
            auto Res = Snap.hover({DocPos->first, DocPos->second}, Cancel);
            if (!Res)
            {
                sendError(RequestIdJson, -32800, "request cancelled");
                return;
            }
            if (!Res->has_value())
            {
                sendResponse(RequestIdJson, "null");
                return;
            }
            const auto& H = **Res;
            std::ostringstream Md;
            Md << "```ink\n"
               << H.SignatureText << "\n```";
            if (H.DocumentationMarkdown.has_value())
            {
                Md << "\n\n"
                   << *H.DocumentationMarkdown;
            }
            if (H.TypeByteSize.has_value() && H.TypeByteAlign.has_value())
            {
                Md << "\n\nLayout: size = " << *H.TypeByteSize << ", align = " << *H.TypeByteAlign;
                if (H.FieldByteOffset.has_value())
                {
                    Md << ", field offset = " << *H.FieldByteOffset;
                }
                if (H.IsFfiSafe.has_value())
                {
                    Md << ", ffi_safe = " << (*H.IsFfiSafe ? "true" : "false");
                }
            }
            if (H.ComptimeValuePreview.has_value())
            {
                Md << "\n\nComptime value: `" << *H.ComptimeValuePreview << "`";
            }

            JsonObj Contents;
            Contents["kind"] = JsonVal{std::string("markdown")};
            Contents["value"] = JsonVal{Md.str()};
            JsonObj Obj;
            Obj["contents"] = JsonVal{std::move(Contents)};
            if (const auto DocOpt = Snap.document(DocPos->first); DocOpt && DocOpt->Utf8Text != nullptr)
            {
                Obj["range"] = JsonVal{makeRangeJson(*DocOpt->Utf8Text, H.HighlightSpan, NegotiatedEncoding)};
            }
            sendResponse(RequestIdJson, dumpJson(JsonVal{std::move(Obj)}));
            return;
        }

        if (Method == "textDocument/definition")
        {
            const auto DocPos = extractDocPosition(Params, Snap, NegotiatedEncoding);
            if (!DocPos)
            {
                sendResponse(RequestIdJson, "[]");
                return;
            }
            auto Res = Snap.gotoDefinition({DocPos->first, DocPos->second}, Cancel);
            if (!Res)
            {
                sendError(RequestIdJson, -32800, "request cancelled");
                return;
            }
            JsonArr Arr;
            for (const auto& Loc : *Res)
            {
                JsonObj LObj;
                if (Loc.IsFromMetadataWithoutSource && Loc.Preview.has_value())
                {
                    SignaturePreviews[Loc.Preview->DocumentKey] = Loc.Preview->Utf8Text;
                    LObj["uri"] = JsonVal{Loc.Preview->DocumentKey};
                    LObj["range"] = JsonVal{makeRangeJson(Loc.Preview->Utf8Text, Loc.Preview->NameSpan, NegotiatedEncoding)};
                }
                else
                {
                    const auto TargetDoc = Snap.document(Loc.CanonicalPath);
                    const std::string_view TText = (TargetDoc && TargetDoc->Utf8Text != nullptr) ? std::string_view(*TargetDoc->Utf8Text) : std::string_view{};
                    LObj["uri"] = JsonVal{filePathToUri(Loc.CanonicalPath)};
                    LObj["range"] = JsonVal{makeRangeJson(TText, Loc.Span, NegotiatedEncoding)};
                }
                Arr.push_back(JsonVal{std::move(LObj)});
            }
            sendResponse(RequestIdJson, dumpJson(JsonVal{std::move(Arr)}));
            return;
        }

        if (Method == "textDocument/references")
        {
            const auto DocPos = extractDocPosition(Params, Snap, NegotiatedEncoding);
            if (!DocPos)
            {
                sendResponse(RequestIdJson, "[]");
                return;
            }
            bool IncludeDecl = true;
            if (const auto* Ctx = findKey(Params, "context"); Ctx && Ctx->asObj())
            {
                if (const auto* Inc = findKey(*Ctx->asObj(), "includeDeclaration"); Inc && Inc->asBool())
                {
                    IncludeDecl = *Inc->asBool();
                }
            }
            auto Res = Snap.findReferences({DocPos->first, DocPos->second}, IncludeDecl, Cancel);
            if (!Res)
            {
                sendError(RequestIdJson, -32800, "request cancelled");
                return;
            }
            JsonArr Arr;
            for (const auto& Loc : *Res)
            {
                const auto TargetDoc = Snap.document(Loc.CanonicalPath);
                const std::string_view TText = (TargetDoc && TargetDoc->Utf8Text != nullptr) ? std::string_view(*TargetDoc->Utf8Text) : std::string_view{};
                JsonObj LObj;
                LObj["uri"] = JsonVal{filePathToUri(Loc.CanonicalPath)};
                LObj["range"] = JsonVal{makeRangeJson(TText, Loc.Span, NegotiatedEncoding)};
                Arr.push_back(JsonVal{std::move(LObj)});
            }
            sendResponse(RequestIdJson, dumpJson(JsonVal{std::move(Arr)}));
            return;
        }

        if (Method == "textDocument/prepareRename")
        {
            const auto DocPos = extractDocPosition(Params, Snap, NegotiatedEncoding);
            if (!DocPos)
            {
                sendResponse(RequestIdJson, "null");
                return;
            }
            auto Defs = Snap.gotoDefinition({DocPos->first, DocPos->second}, Cancel);
            if (!Defs || Defs->size() != 1U || Defs->front().IsFromMetadataWithoutSource)
            {
                sendResponse(RequestIdJson, "null");
                return;
            }
            const auto HoverRes = Snap.hover({DocPos->first, DocPos->second}, Cancel);
            const auto DocOpt = Snap.document(DocPos->first);
            if (!HoverRes || !HoverRes->has_value() || !DocOpt || DocOpt->Utf8Text == nullptr)
            {
                sendResponse(RequestIdJson, "null");
                return;
            }
            sendResponse(RequestIdJson, dumpJson(JsonVal{makeRangeJson(*DocOpt->Utf8Text, (*HoverRes)->HighlightSpan, NegotiatedEncoding)}));
            return;
        }

        if (Method == "textDocument/rename")
        {
            const auto DocPos = extractDocPosition(Params, Snap, NegotiatedEncoding);
            const auto* NewNameVal = findKey(Params, "newName");
            if (!DocPos || !NewNameVal || !NewNameVal->asStr())
            {
                sendResponse(RequestIdJson, "null");
                return;
            }
            auto Res = Snap.prepareAndComputeRename({DocPos->first, DocPos->second}, *NewNameVal->asStr(), Cancel);
            if (!Res)
            {
                sendError(RequestIdJson, -32800, "request cancelled");
                return;
            }
            if (!Res->has_value())
            {
                sendResponse(RequestIdJson, "null");
                return;
            }
            JsonObj Changes;
            for (const auto& [FilePath, Edits] : (*Res)->FileEdits)
            {
                const auto OrigIt = (*Res)->OriginalDocuments.find(FilePath);
                const std::string_view OrigText = (OrigIt != (*Res)->OriginalDocuments.end() && OrigIt->second.Utf8Text != nullptr) ? std::string_view(*OrigIt->second.Utf8Text) : std::string_view{};
                JsonArr EditArr;
                for (const auto& E : Edits)
                {
                    JsonObj EObj;
                    EObj["range"] = JsonVal{makeRangeJson(OrigText, E.Span, NegotiatedEncoding)};
                    EObj["newText"] = JsonVal{E.Replacement};
                    EditArr.push_back(JsonVal{std::move(EObj)});
                }
                Changes[filePathToUri(FilePath)] = JsonVal{std::move(EditArr)};
            }
            JsonObj WsEdit;
            WsEdit["changes"] = JsonVal{std::move(Changes)};
            sendResponse(RequestIdJson, dumpJson(JsonVal{std::move(WsEdit)}));
            return;
        }

        if (Method == "textDocument/completion")
        {
            const auto DocPos = extractDocPosition(Params, Snap, NegotiatedEncoding);
            if (!DocPos)
            {
                sendResponse(RequestIdJson, "[]");
                return;
            }
            auto Res = Snap.completions({DocPos->first, DocPos->second}, Cancel);
            if (!Res)
            {
                sendError(RequestIdJson, -32800, "request cancelled");
                return;
            }
            JsonArr Items;
            for (const auto& C : *Res)
            {
                JsonObj IObj;
                IObj["label"] = JsonVal{C.Label};
                IObj["kind"] = JsonVal{static_cast<std::int64_t>(mapCompletionItemKind(C.ItemKind))};
                IObj["detail"] = JsonVal{C.Detail};
                IObj["insertText"] = JsonVal{C.InsertText};
                if (C.IsDeprecated)
                {
                    IObj["tags"] = JsonVal{JsonArr{JsonVal{static_cast<std::int64_t>(1)}}};
                }
                Items.push_back(JsonVal{std::move(IObj)});
            }
            sendResponse(RequestIdJson, dumpJson(JsonVal{std::move(Items)}));
            return;
        }

        if (Method == "textDocument/signatureHelp")
        {
            const auto DocPos = extractDocPosition(Params, Snap, NegotiatedEncoding);
            if (!DocPos)
            {
                sendResponse(RequestIdJson, "null");
                return;
            }
            auto Res = Snap.signatureHelp({DocPos->first, DocPos->second}, Cancel);
            if (!Res)
            {
                sendError(RequestIdJson, -32800, "request cancelled");
                return;
            }
            if (!Res->has_value())
            {
                sendResponse(RequestIdJson, "null");
                return;
            }
            const auto& SH = **Res;
            JsonArr Sigs;
            for (const auto& S : SH.Signatures)
            {
                JsonObj SObj;
                SObj["label"] = JsonVal{S.Label};
                JsonArr PArr;
                for (const auto& PL : S.ParameterLabels)
                {
                    JsonObj PObj;
                    PObj["label"] = JsonVal{PL};
                    PArr.push_back(JsonVal{std::move(PObj)});
                }
                SObj["parameters"] = JsonVal{std::move(PArr)};
                if (S.ActiveParameter.has_value())
                {
                    SObj["activeParameter"] = JsonVal{static_cast<std::int64_t>(*S.ActiveParameter)};
                }
                Sigs.push_back(JsonVal{std::move(SObj)});
            }
            JsonObj Out;
            Out["signatures"] = JsonVal{std::move(Sigs)};
            if (SH.ActiveSignature.has_value())
            {
                Out["activeSignature"] = JsonVal{static_cast<std::int64_t>(*SH.ActiveSignature)};
            }
            sendResponse(RequestIdJson, dumpJson(JsonVal{std::move(Out)}));
            return;
        }

        if (Method == "textDocument/semanticTokens/full")
        {
            const auto* Td = findKey(Params, "textDocument");
            if (!Td || !Td->asObj())
            {
                sendResponse(RequestIdJson, "{\"data\":[]}");
                return;
            }
            const auto* UriVal = findKey(*Td->asObj(), "uri");
            if (!UriVal || !UriVal->asStr())
            {
                sendResponse(RequestIdJson, "{\"data\":[]}");
                return;
            }
            const auto PathOpt = uriToFilePath(*UriVal->asStr());
            if (!PathOpt)
            {
                sendResponse(RequestIdJson, "{\"data\":[]}");
                return;
            }
            const auto DocOpt = Snap.document(*PathOpt);
            if (!DocOpt || DocOpt->Utf8Text == nullptr)
            {
                sendResponse(RequestIdJson, "{\"data\":[]}");
                return;
            }
            auto TokRes = Snap.semanticTokens(*PathOpt, Cancel);
            if (!TokRes)
            {
                sendError(RequestIdJson, -32800, "request cancelled");
                return;
            }
            JsonArr Data;
            std::uint32_t PrevLine = 0U;
            std::uint32_t PrevChar = 0U;
            const std::string& Text = *DocOpt->Utf8Text;
            for (const auto& S : *TokRes)
            {
                const auto StartPos = OffsetCoordinateMapper::byteOffsetToLspPosition(Text, static_cast<std::uint32_t>(S.Span.getBegin().getByteOffset()), NegotiatedEncoding);
                const auto EndPos = OffsetCoordinateMapper::byteOffsetToLspPosition(Text, static_cast<std::uint32_t>(S.Span.getEnd().getByteOffset()), NegotiatedEncoding);
                if (!StartPos || !EndPos || StartPos->first != EndPos->first || EndPos->second <= StartPos->second)
                {
                    continue;
                }
                const std::uint32_t DeltaLine = StartPos->first - PrevLine;
                const std::uint32_t DeltaStart = (DeltaLine == 0U) ? (StartPos->second - PrevChar) : StartPos->second;
                const std::uint32_t Length = EndPos->second - StartPos->second;
                Data.push_back(JsonVal{static_cast<std::int64_t>(DeltaLine)});
                Data.push_back(JsonVal{static_cast<std::int64_t>(DeltaStart)});
                Data.push_back(JsonVal{static_cast<std::int64_t>(Length)});
                Data.push_back(JsonVal{static_cast<std::int64_t>(S.TokenType)});
                Data.push_back(JsonVal{static_cast<std::int64_t>(S.TokenModifiers)});
                PrevLine = StartPos->first;
                PrevChar = StartPos->second;
            }
            JsonObj Out;
            Out["data"] = JsonVal{std::move(Data)};
            sendResponse(RequestIdJson, dumpJson(JsonVal{std::move(Out)}));
            return;
        }

        if (Method == "textDocument/inlayHint")
        {
            const auto* Td = findKey(Params, "textDocument");
            if (!Td || !Td->asObj())
            {
                sendResponse(RequestIdJson, "[]");
                return;
            }
            const auto* UriVal = findKey(*Td->asObj(), "uri");
            if (!UriVal || !UriVal->asStr())
            {
                sendResponse(RequestIdJson, "[]");
                return;
            }
            const auto PathOpt = uriToFilePath(*UriVal->asStr());
            if (!PathOpt)
            {
                sendResponse(RequestIdJson, "[]");
                return;
            }
            const auto DocOpt = Snap.document(*PathOpt);
            if (!DocOpt || DocOpt->Utf8Text == nullptr)
            {
                sendResponse(RequestIdJson, "[]");
                return;
            }
            const std::string& Text = *DocOpt->Utf8Text;
            const core::SourceRange FullRange(core::SourceLocation::fromByteOffset(0U), core::SourceLocation::fromByteOffset(static_cast<std::uint32_t>(Text.size())));
            auto Res = Snap.inlayHints(*PathOpt, FullRange, Cancel);
            if (!Res)
            {
                sendError(RequestIdJson, -32800, "request cancelled");
                return;
            }
            JsonArr Arr;
            for (const auto& H : *Res)
            {
                const auto Pos = OffsetCoordinateMapper::byteOffsetToLspPosition(Text, H.ByteOffset, NegotiatedEncoding).value_or(std::pair{0U, 0U});
                JsonObj PObj;
                PObj["line"] = JsonVal{static_cast<std::int64_t>(Pos.first)};
                PObj["character"] = JsonVal{static_cast<std::int64_t>(Pos.second)};
                JsonObj HObj;
                HObj["position"] = JsonVal{std::move(PObj)};
                HObj["label"] = JsonVal{H.Label};
                HObj["kind"] = JsonVal{static_cast<std::int64_t>(H.HintKind == ide::InlayHintItem::Kind::ParameterName ? 2 : 1)};
                Arr.push_back(JsonVal{std::move(HObj)});
            }
            sendResponse(RequestIdJson, dumpJson(JsonVal{std::move(Arr)}));
            return;
        }

        if (Method == "textDocument/formatting" || Method == "textDocument/rangeFormatting")
        {
            const auto* Td = findKey(Params, "textDocument");
            if (!Td || !Td->asObj())
            {
                sendResponse(RequestIdJson, "[]");
                return;
            }
            const auto* UriVal = findKey(*Td->asObj(), "uri");
            if (!UriVal || !UriVal->asStr())
            {
                sendResponse(RequestIdJson, "[]");
                return;
            }
            const auto PathOpt = uriToFilePath(*UriVal->asStr());
            if (!PathOpt)
            {
                sendResponse(RequestIdJson, "[]");
                return;
            }
            const auto DocOpt = Snap.document(*PathOpt);
            if (!DocOpt || DocOpt->Utf8Text == nullptr)
            {
                sendResponse(RequestIdJson, "[]");
                return;
            }
            const std::string& Text = *DocOpt->Utf8Text;
            std::optional<core::SourceRange> Restrict;
            if (Method == "textDocument/rangeFormatting")
            {
                if (const auto* R = findKey(Params, "range"); R && R->asObj())
                {
                    const auto* SV = findKey(*R->asObj(), "start");
                    const auto* EV = findKey(*R->asObj(), "end");
                    if (SV && SV->asObj() && EV && EV->asObj())
                    {
                        const auto* SL = findKey(*SV->asObj(), "line");
                        const auto* SC = findKey(*SV->asObj(), "character");
                        const auto* EL = findKey(*EV->asObj(), "line");
                        const auto* EC = findKey(*EV->asObj(), "character");
                        if (SL && SL->asInt() && SC && SC->asInt() && EL && EL->asInt() && EC && EC->asInt())
                        {
                            const auto B = OffsetCoordinateMapper::lspPositionToByteOffset(Text, static_cast<std::uint32_t>(*SL->asInt()), static_cast<std::uint32_t>(*SC->asInt()), NegotiatedEncoding);
                            const auto E = OffsetCoordinateMapper::lspPositionToByteOffset(Text, static_cast<std::uint32_t>(*EL->asInt()), static_cast<std::uint32_t>(*EC->asInt()), NegotiatedEncoding);
                            if (B && E && *B <= *E)
                            {
                                Restrict = core::SourceRange(core::SourceLocation::fromByteOffset(*B), core::SourceLocation::fromByteOffset(*E));
                            }
                        }
                    }
                }
            }
            auto EditsRes = Snap.formatFile(*PathOpt, Restrict, Cancel);
            if (!EditsRes)
            {
                sendError(RequestIdJson, -32800, "request cancelled");
                return;
            }
            JsonArr Arr;
            for (const auto& E : *EditsRes)
            {
                JsonObj EObj;
                EObj["range"] = JsonVal{makeRangeJson(Text, E.Span, NegotiatedEncoding)};
                EObj["newText"] = JsonVal{E.Replacement};
                Arr.push_back(JsonVal{std::move(EObj)});
            }
            sendResponse(RequestIdJson, dumpJson(JsonVal{std::move(Arr)}));
            return;
        }

        if (Method == "textDocument/codeAction")
        {
            const auto* Td = findKey(Params, "textDocument");
            if (!Td || !Td->asObj())
            {
                sendResponse(RequestIdJson, "[]");
                return;
            }
            const auto* UriVal = findKey(*Td->asObj(), "uri");
            if (!UriVal || !UriVal->asStr())
            {
                sendResponse(RequestIdJson, "[]");
                return;
            }
            const auto PathOpt = uriToFilePath(*UriVal->asStr());
            if (!PathOpt)
            {
                sendResponse(RequestIdJson, "[]");
                return;
            }
            const auto DocOpt = Snap.document(*PathOpt);
            if (!DocOpt || DocOpt->Utf8Text == nullptr)
            {
                sendResponse(RequestIdJson, "[]");
                return;
            }
            const std::string& Text = *DocOpt->Utf8Text;
            core::SourceRange ReqRange(core::SourceLocation::fromByteOffset(0U), core::SourceLocation::fromByteOffset(static_cast<std::uint32_t>(Text.size())));
            if (const auto* R = findKey(Params, "range"); R && R->asObj())
            {
                const auto* SV = findKey(*R->asObj(), "start");
                const auto* EV = findKey(*R->asObj(), "end");
                if (SV && SV->asObj() && EV && EV->asObj())
                {
                    const auto* SL = findKey(*SV->asObj(), "line");
                    const auto* SC = findKey(*SV->asObj(), "character");
                    const auto* EL = findKey(*EV->asObj(), "line");
                    const auto* EC = findKey(*EV->asObj(), "character");
                    if (SL && SL->asInt() && SC && SC->asInt() && EL && EL->asInt() && EC && EC->asInt())
                    {
                        const auto B = OffsetCoordinateMapper::lspPositionToByteOffset(Text, static_cast<std::uint32_t>(*SL->asInt()), static_cast<std::uint32_t>(*SC->asInt()), NegotiatedEncoding);
                        const auto E = OffsetCoordinateMapper::lspPositionToByteOffset(Text, static_cast<std::uint32_t>(*EL->asInt()), static_cast<std::uint32_t>(*EC->asInt()), NegotiatedEncoding);
                        if (B && E && *B <= *E)
                        {
                            ReqRange = core::SourceRange(core::SourceLocation::fromByteOffset(*B), core::SourceLocation::fromByteOffset(*E));
                        }
                    }
                }
            }
            auto Res = Snap.codeActions(*PathOpt, ReqRange, Cancel);
            if (!Res)
            {
                sendError(RequestIdJson, -32800, "request cancelled");
                return;
            }
            JsonArr Arr;
            for (const auto& Act : *Res)
            {
                JsonObj AObj;
                AObj["title"] = JsonVal{Act.Title};
                AObj["kind"] = JsonVal{std::string("quickfix")};
                AObj["isPreferred"] = JsonVal{Act.MachineApplicable};
                JsonObj Changes;
                for (const auto& [FPath, Edits] : Act.Edit.FileEdits)
                {
                    const auto OIt = Act.Edit.OriginalDocuments.find(FPath);
                    const std::string_view OText = (OIt != Act.Edit.OriginalDocuments.end() && OIt->second.Utf8Text != nullptr) ? std::string_view(*OIt->second.Utf8Text) : std::string_view{};
                    JsonArr EArr;
                    for (const auto& E : Edits)
                    {
                        JsonObj EObj;
                        EObj["range"] = JsonVal{makeRangeJson(OText, E.Span, NegotiatedEncoding)};
                        EObj["newText"] = JsonVal{E.Replacement};
                        EArr.push_back(JsonVal{std::move(EObj)});
                    }
                    Changes[filePathToUri(FPath)] = JsonVal{std::move(EArr)};
                }
                JsonObj EditObj;
                EditObj["changes"] = JsonVal{std::move(Changes)};
                AObj["edit"] = JsonVal{std::move(EditObj)};
                Arr.push_back(JsonVal{std::move(AObj)});
            }
            sendResponse(RequestIdJson, dumpJson(JsonVal{std::move(Arr)}));
            return;
        }

        if (Method == "ink/expandMeta")
        {
            const auto DocPos = extractDocPosition(Params, Snap, NegotiatedEncoding);
            if (!DocPos)
            {
                sendResponse(RequestIdJson, "null");
                return;
            }
            auto Res = Snap.expandMetaAt({DocPos->first, DocPos->second}, Cancel);
            if (!Res || !Res->has_value())
            {
                sendResponse(RequestIdJson, "null");
                return;
            }
            JsonObj Out;
            Out["expandedInkSource"] = JsonVal{(*Res)->ExpandedInkSource};
            JsonArr Decs;
            for (const auto& D : (*Res)->AppliedDecorators)
            {
                Decs.push_back(JsonVal{D});
            }
            Out["appliedDecorators"] = JsonVal{std::move(Decs)};
            JsonArr Frames;
            for (const auto& F : (*Res)->Frames)
            {
                JsonObj FObj;
                FObj["kind"] = JsonVal{F.Kind};
                FObj["hygieneModule"] = JsonVal{F.HygieneModule};
                FObj["isCallSite"] = JsonVal{F.IsCallSite};
                if (F.Parent.has_value())
                {
                    FObj["parent"] = JsonVal{static_cast<std::int64_t>(*F.Parent)};
                }
                Frames.push_back(JsonVal{std::move(FObj)});
            }
            Out["frames"] = JsonVal{std::move(Frames)};
            sendResponse(RequestIdJson, dumpJson(JsonVal{std::move(Out)}));
            return;
        }

        if (Method == "ink/viewLayout")
        {
            const auto DocPos = extractDocPosition(Params, Snap, NegotiatedEncoding);
            if (!DocPos)
            {
                sendResponse(RequestIdJson, "null");
                return;
            }
            auto Res = Snap.inspectLayoutAt({DocPos->first, DocPos->second}, Cancel);
            if (!Res || !Res->has_value())
            {
                sendResponse(RequestIdJson, "null");
                return;
            }
            const auto& L = **Res;
            JsonObj Out;
            Out["typeName"] = JsonVal{L.TypeName};
            Out["byteSize"] = JsonVal{static_cast<std::int64_t>(L.ByteSize)};
            Out["byteAlign"] = JsonVal{static_cast<std::int64_t>(L.ByteAlign)};
            Out["isPacked"] = JsonVal{L.IsPacked};
            Out["isReprC"] = JsonVal{L.IsReprC};
            Out["isFfiSafe"] = JsonVal{L.IsFfiSafe};
            JsonArr Fields;
            for (const auto& F : L.Fields)
            {
                JsonObj FObj;
                FObj["name"] = JsonVal{F.Name};
                FObj["typeName"] = JsonVal{F.TypeName};
                FObj["byteOffset"] = JsonVal{static_cast<std::int64_t>(F.ByteOffset)};
                FObj["byteSize"] = JsonVal{static_cast<std::int64_t>(F.ByteSize)};
                FObj["effectiveAlign"] = JsonVal{static_cast<std::int64_t>(F.EffectiveAlign)};
                Fields.push_back(JsonVal{std::move(FObj)});
            }
            Out["fields"] = JsonVal{std::move(Fields)};
            sendResponse(RequestIdJson, dumpJson(JsonVal{std::move(Out)}));
            return;
        }

        if (Method == "ink/viewHir")
        {
            const auto DocPos = extractDocPosition(Params, Snap, NegotiatedEncoding);
            if (!DocPos)
            {
                sendResponse(RequestIdJson, "null");
                return;
            }
            auto Res = Snap.viewHirAt({DocPos->first, DocPos->second}, Cancel);
            if (!Res || !Res->has_value())
            {
                sendResponse(RequestIdJson, "null");
                return;
            }
            JsonObj Out;
            Out["hirText"] = JsonVal{**Res};
            sendResponse(RequestIdJson, dumpJson(JsonVal{std::move(Out)}));
            return;
        }

        sendError(RequestIdJson, -32601, "method not found: " + std::string(Method));
    }
} // namespace ink::toolchain::lsp
