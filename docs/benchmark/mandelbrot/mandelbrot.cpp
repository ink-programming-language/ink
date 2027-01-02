// mandelbrot — Mandelbrot set PBM escape-time computation + FNV-1a 64-bit checksum (CLBG)
// Usage: mandelbrot [N=2000] [SAMPLES=7] [WARMUP=2]

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace
{
    std::uint64_t runOnce(std::size_t N)
    {
        const std::size_t RowBytes = (N + 7) / 8;
        const std::size_t TotalBytes = RowBytes * N;
        std::vector<std::uint8_t> Buf(TotalBytes);
        const double InvN = 2.0 / static_cast<double>(N);

        for (std::size_t Y = 0; Y < N; ++Y)
        {
            const double Ci = InvN * static_cast<double>(Y) - 1.0;
            std::uint8_t ByteAcc = 0;
            std::uint32_t BitNum = 0;
            std::size_t OutIdx = Y * RowBytes;
            for (std::size_t X = 0; X < N; ++X)
            {
                const double Cr = InvN * static_cast<double>(X) - 1.5;
                double Zr = 0.0;
                double Zi = 0.0;
                double Tr = 0.0;
                double Ti = 0.0;
                for (int Iter = 0; Iter < 50; ++Iter)
                {
                    Zi = 2.0 * Zr * Zi + Ci;
                    Zr = Tr - Ti + Cr;
                    Tr = Zr * Zr;
                    Ti = Zi * Zi;
                    if (Tr + Ti > 4.0)
                    {
                        break;
                    }
                }
                ByteAcc = static_cast<std::uint8_t>(ByteAcc << 1);
                if (Tr + Ti <= 4.0)
                {
                    ByteAcc |= 1;
                }
                ++BitNum;
                if (BitNum == 8)
                {
                    Buf[OutIdx++] = ByteAcc;
                    ByteAcc = 0;
                    BitNum = 0;
                }
            }
            if (BitNum != 0)
            {
                ByteAcc = static_cast<std::uint8_t>(ByteAcc << (8 - BitNum));
                Buf[OutIdx] = ByteAcc;
            }
        }

        std::uint64_t Hash = 14695981039346656037ULL;
        for (std::size_t I = 0; I < TotalBytes; ++I)
        {
            Hash = (Hash ^ static_cast<std::uint64_t>(Buf[I])) * 1099511628211ULL;
        }
        return Hash;
    }
} // namespace

int main(int Argc, char** Argv)
{
    const std::size_t N = Argc > 1 ? static_cast<std::size_t>(std::strtoull(Argv[1], nullptr, 10)) : 2000U;
    const std::size_t Samples = Argc > 2 ? static_cast<std::size_t>(std::strtoull(Argv[2], nullptr, 10)) : 7U;
    const std::size_t Warmup = Argc > 3 ? static_cast<std::size_t>(std::strtoull(Argv[3], nullptr, 10)) : 2U;

    std::uint64_t Checksum = 0;
    for (std::size_t W = 0; W < Warmup; ++W)
    {
        Checksum = runOnce(N);
    }

    std::vector<std::uint64_t> Times(Samples, 0);
    for (std::size_t S = 0; S < Samples; ++S)
    {
        const auto T0 = std::chrono::steady_clock::now();
        Checksum = runOnce(N);
        const auto T1 = std::chrono::steady_clock::now();
        Times[S] = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(T1 - T0).count());
    }

    std::printf("{\"benchmark\":\"mandelbrot\",\"n\":%zu,\"checksum\":%llu,\"samples_ns\":[", N, static_cast<unsigned long long>(Checksum));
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
