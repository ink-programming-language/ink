#ifndef INK_SEMA_RESOLVE_ARG_BINDER_H
#define INK_SEMA_RESOLVE_ARG_BINDER_H

#include "ink/core/name/name.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/source/source_range.h"
#include "ink/frontend/ast/ast_common.h"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string>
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
        UnsupportedPackExpansion,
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
            std::vector<std::uint32_t> VariadicArgIndices;

            bool ok() const noexcept
            {
                return Error == ArgBindErrorKind::Ok;
            }
    };

    struct FormattedArgBindError
    {
            core::SourceRange Span;
            std::string Message;
    };

    inline FormattedArgBindError formatArgBindError(const ArgBindResult& Bound, std::span<const ParamBindSpec> Params, std::span<const frontend::ast::Argument> Args, core::SourceRange CallSpan)
    {
        if (Bound.Error == ArgBindErrorKind::MissingRequiredArg)
        {
            const auto& Param = Params[Bound.MissingParamIndex];
            const std::string Name = Param.IsAnonymous || Param.Name == core::NAME_None ? "#" + std::to_string(Bound.MissingParamIndex + 1U) : "'" + std::string(core::NamePool::instance().text(Param.Name)) + "'";
            return {CallSpan, "missing required argument " + Name};
        }
        const auto& Arg = Args[Bound.OffendingArgIndex];
        const core::SourceRange Span = Arg.Label ? Arg.Label->Span : Arg.Span;
        switch (Bound.Error)
        {
        case ArgBindErrorKind::UnsupportedPackExpansion:
            return {Arg.Span, "argument pack expansion"};
        case ArgBindErrorKind::NonIdentifierLabel:
            return {Span, "expected an identifier as argument label"};
        case ArgBindErrorKind::UnknownNamedArg:
            return {Span, "unknown named argument '" + std::string(core::NamePool::instance().text(Arg.Label->identifier())) + "'"};
        case ArgBindErrorKind::PositionalAfterNamed:
            return {Span, "positional argument cannot follow a named argument"};
        case ArgBindErrorKind::TooManyArgs:
            return {Span, Params.empty() ? "does not take arguments" : "too many arguments, expected at most " + std::to_string(Params.size())};
        case ArgBindErrorKind::DuplicateArg:
            {
                const std::string Name = Arg.Label && Arg.Label->isIdentifier() ? " '" + std::string(core::NamePool::instance().text(Arg.Label->identifier())) + "'" : std::string{};
                return {Span, "duplicate argument for parameter" + Name};
            }
        case ArgBindErrorKind::Ok:
            return {CallSpan, {}};
        case ArgBindErrorKind::MissingRequiredArg:
            break;
        }
        return {CallSpan, "argument binding failed"};
    }

    inline ArgBindResult bindArgumentsToParams(std::span<const ParamBindSpec> Params, std::span<const frontend::ast::Argument> Args, bool AllowCVariadic = false)
    {
        ArgBindResult Result;
        Result.ParamToArgIndex.assign(Params.size(), ArgBindResult::Unbound);

        bool SeenNamed = false;
        for (std::size_t I = 0U; I < Args.size(); ++I)
        {
            if (Args[I].IsPackExpansion)
            {
                Result.Error = ArgBindErrorKind::UnsupportedPackExpansion;
                Result.OffendingArgIndex = I;
                return Result;
            }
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
