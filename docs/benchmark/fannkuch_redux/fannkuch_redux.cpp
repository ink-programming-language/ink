// fannkuch_redux — Permutation flipping benchmark (CLBG integer / indexing benchmark)
// Usage: fannkuch_redux [N=10] [SAMPLES=7] [WARMUP=2]

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <utility>
#include <vector>

namespace
{
    std::pair<std::int64_t, std::int64_t> runOnce(std::size_t N)
    {
        std::vector<std::size_t> Perm(N, 0);
        std::vector<std::size_t> Perm1(N, 0);
        std::vector<std::size_t> Count(N, 0);
        for (std::size_t I = 0; I < N; ++I)
        {
            Perm1[I] = I;
        }

        std::int64_t MaxFlips = 0;
        std::int64_t Checksum = 0;
        std::uint64_t PermCount = 0;
        std::size_t R = N;

        while (true)
        {
            while (R != 1)
            {
                Count[R - 1] = R;
                --R;
            }
            for (std::size_t I = 0; I < N; ++I)
            {
                Perm[I] = Perm1[I];
            }
            std::int64_t Flips = 0;
            std::size_t K = Perm[0];
            while (K != 0)
            {
                std::size_t Lo = 0;
                std::size_t Hi = K;
                while (Lo < Hi)
                {
                    const std::size_t Tmp = Perm[Lo];
                    Perm[Lo] = Perm[Hi];
                    Perm[Hi] = Tmp;
                    ++Lo;
                    --Hi;
                }
                ++Flips;
                K = Perm[0];
            }
            if (Flips > MaxFlips)
            {
                MaxFlips = Flips;
            }
            if ((PermCount & 1ULL) == 0)
            {
                Checksum += Flips;
            }
            else
            {
                Checksum -= Flips;
            }
            ++PermCount;

            bool Done = false;
            while (true)
            {
                if (R == N)
                {
                    Done = true;
                    break;
                }
                const std::size_t P0 = Perm1[0];
                std::size_t I = 0;
                while (I < R)
                {
                    Perm1[I] = Perm1[I + 1];
                    ++I;
                }
                Perm1[R] = P0;
                --Count[R];
                if (Count[R] > 0)
                {
                    break;
                }
                ++R;
            }
            if (Done)
            {
                break;
            }
        }
        return {Checksum, MaxFlips};
    }
} // namespace

int main(int Argc, char** Argv)
{
    const std::size_t N = Argc > 1 ? static_cast<std::size_t>(std::strtoull(Argv[1], nullptr, 10)) : 10U;
    const std::size_t Samples = Argc > 2 ? static_cast<std::size_t>(std::strtoull(Argv[2], nullptr, 10)) : 7U;
    const std::size_t Warmup = Argc > 3 ? static_cast<std::size_t>(std::strtoull(Argv[3], nullptr, 10)) : 2U;

    std::int64_t Checksum = 0;
    std::int64_t MaxFlips = 0;
    for (std::size_t W = 0; W < Warmup; ++W)
    {
        std::tie(Checksum, MaxFlips) = runOnce(N);
    }

    std::vector<std::uint64_t> Times(Samples, 0);
    for (std::size_t S = 0; S < Samples; ++S)
    {
        const auto T0 = std::chrono::steady_clock::now();
        std::tie(Checksum, MaxFlips) = runOnce(N);
        const auto T1 = std::chrono::steady_clock::now();
        Times[S] = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(T1 - T0).count());
    }

    std::printf("{\"benchmark\":\"fannkuch_redux\",\"n\":%zu,\"checksum\":%lld,\"max_flips\":%lld,\"samples_ns\":[", N, static_cast<long long>(Checksum), static_cast<long long>(MaxFlips));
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
