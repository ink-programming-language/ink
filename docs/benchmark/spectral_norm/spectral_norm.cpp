// spectral_norm — Spectral norm of an infinite matrix (CLBG FP64 dense loop benchmark)
// Usage: spectral_norm [N=2000] [SAMPLES=7] [WARMUP=2]

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace
{
    inline double evalA(std::size_t I, std::size_t J)
    {
        const std::size_t Sum = I + J;
        const std::size_t Denom = (Sum * (Sum + 1)) / 2 + I + 1;
        return 1.0 / static_cast<double>(Denom);
    }

    void evalATimesU(std::size_t N, const std::vector<double>& U, std::vector<double>& Au)
    {
        for (std::size_t I = 0; I < N; ++I)
        {
            double Acc = 0.0;
            for (std::size_t J = 0; J < N; ++J)
            {
                Acc += evalA(I, J) * U[J];
            }
            Au[I] = Acc;
        }
    }

    void evalAtTimesU(std::size_t N, const std::vector<double>& U, std::vector<double>& Atu)
    {
        for (std::size_t I = 0; I < N; ++I)
        {
            double Acc = 0.0;
            for (std::size_t J = 0; J < N; ++J)
            {
                Acc += evalA(J, I) * U[J];
            }
            Atu[I] = Acc;
        }
    }

    void evalAtATimesU(std::size_t N, const std::vector<double>& U, std::vector<double>& Atau, std::vector<double>& Tmp)
    {
        evalATimesU(N, U, Tmp);
        evalAtTimesU(N, Tmp, Atau);
    }

    double runOnce(std::size_t N)
    {
        std::vector<double> U(N, 1.0);
        std::vector<double> V(N, 0.0);
        std::vector<double> Tmp(N, 0.0);
        for (int Iter = 0; Iter < 10; ++Iter)
        {
            evalAtATimesU(N, U, V, Tmp);
            evalAtATimesU(N, V, U, Tmp);
        }
        double VBv = 0.0;
        double Vv = 0.0;
        for (std::size_t I = 0; I < N; ++I)
        {
            VBv += U[I] * V[I];
            Vv += V[I] * V[I];
        }
        return std::sqrt(VBv / Vv);
    }
} // namespace

int main(int Argc, char** Argv)
{
    const std::size_t N = Argc > 1 ? static_cast<std::size_t>(std::strtoull(Argv[1], nullptr, 10)) : 2000U;
    const std::size_t Samples = Argc > 2 ? static_cast<std::size_t>(std::strtoull(Argv[2], nullptr, 10)) : 7U;
    const std::size_t Warmup = Argc > 3 ? static_cast<std::size_t>(std::strtoull(Argv[3], nullptr, 10)) : 2U;

    double Value = 0.0;
    for (std::size_t W = 0; W < Warmup; ++W)
    {
        Value = runOnce(N);
    }

    std::vector<std::uint64_t> Times(Samples, 0);
    for (std::size_t S = 0; S < Samples; ++S)
    {
        const auto T0 = std::chrono::steady_clock::now();
        Value = runOnce(N);
        const auto T1 = std::chrono::steady_clock::now();
        Times[S] = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(T1 - T0).count());
    }

    std::printf("{\"benchmark\":\"spectral_norm\",\"n\":%zu,\"value\":%.12f,\"samples_ns\":[", N, Value);
    for (std::size_t S = 0; S < Samples; ++S)
    {
        if (S > 0)
        {
            std::printf(",");
        }
        std::printf("%llu", static_cast<unsigned long long>(Times[S]));
    }
    std::printf("]}\n");
    return 0;
}
