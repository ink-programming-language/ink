#ifndef INK_SEMA_RESOLVE_ARG_BINDER_H
#define INK_SEMA_RESOLVE_ARG_BINDER_H

#include "ink/core/name/name.h"
#include "ink/frontend/ast/ast_common.h"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <vector>

namespace ink::sema
{
    struct ParamBindSpec
    {
            core::Name Name = core::NAME_None;
            bool IsAnonymous = false;
            bool HasDefault = false;
    };

    enum class ArgBindErrorKind : std::uint8_t
    {
        Ok,
        NonIdentifierLabel,
        UnknownNamedArg,
        PositionalAfterNamed,
        TooManyArgs,
        DuplicateArg,
        MissingRequiredArg,
    };

    struct ArgBindResult
    {
            static constexpr std::uint32_t Unbound = std::numeric_limits<std::uint32_t>::max();

            ArgBindErrorKind Error = ArgBindErrorKind::Ok;
            std::size_t OffendingArgIndex = 0;
            std::size_t MissingParamIndex = 0;
            std::vector<std::uint32_t> ParamToArgIndex;
            std::vector<std::uint32_t> ArgToParamIndex;
            std::vector<std::uint32_t> VariadicArgIndices;

            bool ok() const noexcept
            {
                return Error == ArgBindErrorKind::Ok;
            }
    };

    inline ArgBindResult bindArgumentsToParams(std::span<const ParamBindSpec> Params, std::span<const frontend::ast::Argument> Args, bool AllowCVariadic = false)
    {
        ArgBindResult Result;
        Result.ParamToArgIndex.assign(Params.size(), ArgBindResult::Unbound);
        Result.ArgToParamIndex.assign(Args.size(), ArgBindResult::Unbound);

        bool SeenNamed = false;
        for (std::size_t I = 0U; I < Args.size(); ++I)
        {
            std::size_t ParamIndex = I;
            if (const auto& Label = Args[I].Label)
            {
                SeenNamed = true;
                if (!Label->isIdentifier())
                {
                    Result.Error = ArgBindErrorKind::NonIdentifierLabel;
                    Result.OffendingArgIndex = I;
                    return Result;
                }
                const core::Name TargetName = Label->identifier();
                std::size_t Found = Params.size();
                for (std::size_t P = 0U; P < Params.size(); ++P)
                {
                    if (!Params[P].IsAnonymous && Params[P].Name == TargetName)
                    {
                        Found = P;
                        break;
                    }
                }
                if (Found == Params.size())
                {
                    Result.Error = ArgBindErrorKind::UnknownNamedArg;
                    Result.OffendingArgIndex = I;
                    return Result;
                }
                ParamIndex = Found;
            }
            else if (SeenNamed)
            {
                Result.Error = ArgBindErrorKind::PositionalAfterNamed;
                Result.OffendingArgIndex = I;
                return Result;
            }
            else if (ParamIndex >= Params.size())
            {
                if (!AllowCVariadic)
                {
                    Result.Error = ArgBindErrorKind::TooManyArgs;
                    Result.OffendingArgIndex = I;
                    return Result;
                }
                Result.VariadicArgIndices.push_back(static_cast<std::uint32_t>(I));
                continue;
            }

            if (Result.ParamToArgIndex[ParamIndex] != ArgBindResult::Unbound)
            {
                Result.Error = ArgBindErrorKind::DuplicateArg;
                Result.OffendingArgIndex = I;
                return Result;
            }
            Result.ParamToArgIndex[ParamIndex] = static_cast<std::uint32_t>(I);
            Result.ArgToParamIndex[I] = static_cast<std::uint32_t>(ParamIndex);
        }

        for (std::size_t P = 0U; P < Params.size(); ++P)
        {
            if (Result.ParamToArgIndex[P] == ArgBindResult::Unbound && !Params[P].HasDefault)
            {
                Result.Error = ArgBindErrorKind::MissingRequiredArg;
                Result.MissingParamIndex = P;
                return Result;
            }
        }
        return Result;
    }
} // namespace ink::sema

#endif
