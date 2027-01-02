// sieve — Sieve of Eratosthenes byte-array prime sieve (cache & memory bandwidth benchmark)
// Usage: sieve [N=50000000] [SAMPLES=7] [WARMUP=2]

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <utility>
#include <vector>

namespace
{
    std::pair<std::uint64_t, std::uint64_t> runOnce(std::size_t N)
    {
        if (N < 2)
        {
            return {0, 0};
        }
        std::vector<std::uint8_t> Comp(N + 1, 0);
        Comp[0] = 1;
        Comp[1] = 1;

        for (std::size_t I = 2; I * I <= N; ++I)
        {
            if (Comp[I] == 0)
            {
                for (std::size_t J = I * I; J <= N; J += I)
                {
                    Comp[J] = 1;
                }
            }
        }

        std::uint64_t Count = 0;
        std::uint64_t Sum = 0;
        for (std::size_t K = 2; K <= N; ++K)
        {
            if (Comp[K] == 0)
            {
                ++Count;
                Sum += static_cast<std::uint64_t>(K);
            }
        }
        return {Count, Sum};
    }
} // namespace

int main(int Argc, char** Argv)
{
    const std::size_t N = Argc > 1 ? static_cast<std::size_t>(std::strtoull(Argv[1], nullptr, 10)) : 50000000U;
    const std::size_t Samples = Argc > 2 ? static_cast<std::size_t>(std::strtoull(Argv[2], nullptr, 10)) : 7U;
    const std::size_t Warmup = Argc > 3 ? static_cast<std::size_t>(std::strtoull(Argv[3], nullptr, 10)) : 2U;

    std::uint64_t Count = 0;
    std::uint64_t Checksum = 0;
    for (std::size_t W = 0; W < Warmup; ++W)
    {
        std::tie(Count, Checksum) = runOnce(N);
    }

    std::vector<std::uint64_t> Times(Samples, 0);
    for (std::size_t S = 0; S < Samples; ++S)
    {
        const auto T0 = std::chrono::steady_clock::now();
        std::tie(Count, Checksum) = runOnce(N);
        const auto T1 = std::chrono::steady_clock::now();
        Times[S] = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(T1 - T0).count());
    }

    std::printf("{\"benchmark\":\"sieve\",\"n\":%zu,\"count\":%llu,\"checksum\":%llu,\"samples_ns\":[", N, static_cast<unsigned long long>(Count), static_cast<unsigned long long>(Checksum));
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
