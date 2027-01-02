// matmul — Dense FP64 matrix multiplication C = A * B with i-k-j loop order (HPC/GEMM kernel)
// Usage: matmul [N=768] [SAMPLES=7] [WARMUP=2]

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace
{
    void initMatrices(std::size_t N, std::vector<double>& A, std::vector<double>& B)
    {
        for (std::size_t I = 0; I < N; ++I)
        {
            const std::size_t Row = I * N;
            for (std::size_t J = 0; J < N; ++J)
            {
                const std::int64_t Va = static_cast<std::int64_t>((I * 131 + J * 17) & 1023U) - 512;
                const std::int64_t Vb = static_cast<std::int64_t>((I * 29 + J * 97) & 1023U) - 512;
                A[Row + J] = static_cast<double>(Va) / 512.0;
                B[Row + J] = static_cast<double>(Vb) / 512.0;
            }
        }
    }

    double runKernel(std::size_t N, const std::vector<double>& A, const std::vector<double>& B, std::vector<double>& C)
    {
        std::fill(C.begin(), C.end(), 0.0);
        const double* APtr = A.data();
        const double* BPtr = B.data();
        double* CPtr = C.data();
        for (std::size_t I = 0; I < N; ++I)
        {
            const std::size_t RowA = I * N;
            for (std::size_t K = 0; K < N; ++K)
            {
                const double Aik = APtr[RowA + K];
                const std::size_t RowB = K * N;
                for (std::size_t J = 0; J < N; ++J)
                {
                    CPtr[RowA + J] += Aik * BPtr[RowB + J];
                }
            }
        }
        double Acc = 0.0;
        for (std::size_t I = 0; I < N; ++I)
        {
            Acc += CPtr[I * N + ((I * 7) % N)];
        }
        Acc += CPtr[(N / 2) * N + (N / 2)];
        return Acc;
    }
} // namespace

int main(int Argc, char** Argv)
{
    const std::size_t N = Argc > 1 ? static_cast<std::size_t>(std::strtoull(Argv[1], nullptr, 10)) : 768U;
    const std::size_t Samples = Argc > 2 ? static_cast<std::size_t>(std::strtoull(Argv[2], nullptr, 10)) : 7U;
    const std::size_t Warmup = Argc > 3 ? static_cast<std::size_t>(std::strtoull(Argv[3], nullptr, 10)) : 2U;

    const std::size_t Total = N * N;
    std::vector<double> A(Total, 0.0);
    std::vector<double> B(Total, 0.0);
    std::vector<double> C(Total, 0.0);
    initMatrices(N, A, B);

    double Value = 0.0;
    for (std::size_t W = 0; W < Warmup; ++W)
    {
        Value = runKernel(N, A, B, C);
    }

    std::vector<std::uint64_t> Times(Samples, 0);
    for (std::size_t S = 0; S < Samples; ++S)
    {
        const auto T0 = std::chrono::steady_clock::now();
        Value = runKernel(N, A, B, C);
        const auto T1 = std::chrono::steady_clock::now();
        Times[S] = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(T1 - T0).count());
    }

    std::printf("{\"benchmark\":\"matmul\",\"n\":%zu,\"value\":%.12f,\"samples_ns\":[", N, Value);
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
