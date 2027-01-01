#include "ink/toolchain/formats/delivery_manifest.h"

#include "ink/core/support/native_path.h"
#include "ink/toolchain/formats/json_mini.h"

namespace ink::toolchain::formats
{
    std::optional<std::filesystem::path> resolveSafeRelativeManifestPath(const std::filesystem::path& BaseDir, std::string_view RelUtf8)
    {
        if (RelUtf8.empty() || RelUtf8.front() == '/' || RelUtf8.front() == '\\' || RelUtf8.find(':') != std::string_view::npos)
        {
            return std::nullopt;
        }
        const auto Rel = core::pathFromUtf8(RelUtf8);
        if (!Rel || Rel->empty() || Rel->is_absolute())
        {
            return std::nullopt;
        }
        for (const auto& Part : *Rel)
        {
            if (Part == ".." || Part == ".")
            {
                return std::nullopt;
            }
        }
        return BaseDir / *Rel;
    }

    std::expected<DeliveryManifest, std::string> parseDeliveryManifest(std::string_view JsonText, std::string_view ExpectedTargetTriple)
    {
        auto Parsed = parseJson(JsonText);
        if (!Parsed || !Parsed->isObject())
        {
            return std::unexpected("invalid JSON in delivery_manifest.json");
        }
        const auto& Root = *Parsed->asObject();
        const auto* SchemaVerVal = findKey(Root, "schemaVersion");
        const auto* SchemaVer = SchemaVerVal != nullptr ? SchemaVerVal->asInt() : nullptr;
        if (SchemaVer == nullptr || *SchemaVer != 1)
        {
            return std::unexpected("unsupported or missing schemaVersion in delivery_manifest.json");
        }

        DeliveryManifest Out;
        Out.SchemaVersion = static_cast<int>(*SchemaVer);
        if (const auto* TargetVal = findKey(Root, "target"); TargetVal != nullptr)
        {
            const auto* TargetStr = TargetVal->asString();
            if (TargetStr == nullptr)
            {
                return std::unexpected("malformed target field in delivery_manifest.json");
            }
            Out.Target = *TargetStr;
            if (!ExpectedTargetTriple.empty() && !Out.Target.empty() && Out.Target != ExpectedTargetTriple)
            {
                return std::unexpected("delivery_manifest.json target '" + Out.Target + "' does not match requested target '" + std::string(ExpectedTargetTriple) + "'");
            }
        }
        if (const auto* CompVal = findKey(Root, "complete"); CompVal != nullptr)
        {
            if (const auto* BoolVal = CompVal->asBool(); BoolVal != nullptr)
            {
                Out.Complete = *BoolVal;
            }
        }
        if (const auto* RtVal = findKey(Root, "runtime"); RtVal != nullptr)
        {
            const auto* RtObj = RtVal->asObject();
            if (RtObj == nullptr)
            {
                return std::unexpected("invalid runtime entry in delivery_manifest.json");
            }
            const auto* RtPath = findString(*RtObj, "path");
            if (RtPath == nullptr || RtPath->empty())
            {
                return std::unexpected("runtime entry in delivery_manifest.json missing path");
            }
            Out.Runtime = DeliveryManifestFile{*RtPath, getStringOr(*RtObj, "sha256")};
        }
        if (const auto* SupVal = findKey(Root, "supportLibraries"); SupVal != nullptr)
        {
            const auto* SupArr = SupVal->asArray();
            if (SupArr == nullptr)
            {
                return std::unexpected("invalid supportLibraries array in delivery_manifest.json");
            }
            for (const auto& Elem : *SupArr)
            {
                const auto* Obj = Elem.asObject();
                if (Obj == nullptr)
                {
                    return std::unexpected("invalid supportLibraries item in delivery_manifest.json");
                }
                const auto* Kind = findString(*Obj, "kind");
                const auto* Path = findString(*Obj, "path");
                if (Kind == nullptr || Kind->empty() || Path == nullptr || Path->empty())
                {
                    return std::unexpected("supportLibrary entry missing kind or path in delivery_manifest.json");
                }
                Out.SupportLibraries.push_back(DeliveryManifestSupportLib{*Kind, *Path, getStringOr(*Obj, "sha256")});
            }
        }
        if (const auto* PkgsVal = findKey(Root, "packages"); PkgsVal != nullptr)
        {
            const auto* PkgsArr = PkgsVal->asArray();
            if (PkgsArr == nullptr)
            {
                return std::unexpected("invalid packages array in delivery_manifest.json");
            }
            for (const auto& Elem : *PkgsArr)
            {
                const auto* Obj = Elem.asObject();
                if (Obj == nullptr)
                {
                    return std::unexpected("invalid package item in delivery_manifest.json");
                }
                const auto* Name = findString(*Obj, "name");
                const auto* MetaPath = findString(*Obj, "metaPath");
                if (Name == nullptr || Name->empty() || MetaPath == nullptr || MetaPath->empty())
                {
                    return std::unexpected("package entry in delivery_manifest.json missing name or metaPath");
                }
                DeliveryManifestPackage Pkg;
                Pkg.Name = *Name;
                Pkg.Version = getStringOr(*Obj, "version");
                Pkg.BuildUuid = getStringOr(*Obj, "buildUuid");
                Pkg.MetaPath = *MetaPath;
                Pkg.MetaSha256 = getStringOr(*Obj, "metaSha256");
                if (const auto* DepsVal = findKey(*Obj, "directDependencies"); DepsVal != nullptr)
                {
                    const auto* DepsArr = DepsVal->asArray();
                    if (DepsArr == nullptr)
                    {
                        return std::unexpected("invalid directDependencies array in delivery_manifest.json");
                    }
                    for (const auto& DepElem : *DepsArr)
                    {
                        if (const auto* DepStr = DepElem.asString(); DepStr != nullptr)
                        {
                            Pkg.DirectDependencies.push_back(*DepStr);
                        }
                    }
                }
                if (const auto* CompsVal = findKey(*Obj, "companions"); CompsVal != nullptr)
                {
                    const auto* CompsArr = CompsVal->asArray();
                    if (CompsArr == nullptr)
                    {
                        return std::unexpected("invalid companions array in delivery_manifest.json");
                    }
                    for (const auto& CompElem : *CompsArr)
                    {
                        const auto* CompObj = CompElem.asObject();
                        if (CompObj == nullptr)
                        {
                            return std::unexpected("invalid companion item in delivery_manifest.json");
                        }
                        const auto* CompPath = findString(*CompObj, "path");
                        if (CompPath == nullptr || CompPath->empty())
                        {
                            return std::unexpected("companion item missing path in delivery_manifest.json");
                        }
                        Pkg.Companions.push_back(DeliveryManifestFile{*CompPath, getStringOr(*CompObj, "sha256")});
                    }
                }
                Out.Packages.push_back(std::move(Pkg));
            }
        }
        return Out;
    }

    std::string serializeDeliveryManifest(const DeliveryManifest& Manifest)
    {
        JsonArray PkgEntries;
        PkgEntries.reserve(Manifest.Packages.size());
        for (const auto& P : Manifest.Packages)
        {
            JsonArray DepArr;
            for (const auto& D : P.DirectDependencies)
            {
                DepArr.push_back(JsonValue{D});
            }
            JsonArray CompArr;
            for (const auto& C : P.Companions)
            {
                JsonObject CompObj;
                CompObj.emplace("path", JsonValue{C.Path});
                CompObj.emplace("sha256", JsonValue{C.Sha256});
                CompArr.push_back(JsonValue{std::move(CompObj)});
            }
            JsonObject PkgObj;
            PkgObj.emplace("name", JsonValue{P.Name});
            PkgObj.emplace("version", JsonValue{P.Version});
            PkgObj.emplace("buildUuid", JsonValue{P.BuildUuid});
            PkgObj.emplace("metaPath", JsonValue{P.MetaPath});
            PkgObj.emplace("metaSha256", JsonValue{P.MetaSha256});
            PkgObj.emplace("directDependencies", JsonValue{std::move(DepArr)});
            PkgObj.emplace("companions", JsonValue{std::move(CompArr)});
            PkgEntries.push_back(JsonValue{std::move(PkgObj)});
        }

        JsonObject Root;
        Root.emplace("schemaVersion", JsonValue{static_cast<std::int64_t>(Manifest.SchemaVersion)});
        Root.emplace("target", JsonValue{Manifest.Target});
        Root.emplace("complete", JsonValue{Manifest.Complete});
        if (Manifest.Runtime.has_value())
        {
            JsonObject RtObj;
            RtObj.emplace("path", JsonValue{Manifest.Runtime->Path});
            RtObj.emplace("sha256", JsonValue{Manifest.Runtime->Sha256});
            Root.emplace("runtime", JsonValue{std::move(RtObj)});
        }
        if (!Manifest.SupportLibraries.empty())
        {
            JsonArray SupArr;
            for (const auto& S : Manifest.SupportLibraries)
            {
                JsonObject SupObj;
                SupObj.emplace("kind", JsonValue{S.Kind});
                SupObj.emplace("path", JsonValue{S.Path});
                SupObj.emplace("sha256", JsonValue{S.Sha256});
                SupArr.push_back(JsonValue{std::move(SupObj)});
            }
            Root.emplace("supportLibraries", JsonValue{std::move(SupArr)});
        }
        Root.emplace("packages", JsonValue{std::move(PkgEntries)});
        return serializeJson(JsonValue{std::move(Root)}, true) + "\n";
    }
} // namespace ink::toolchain::formats
