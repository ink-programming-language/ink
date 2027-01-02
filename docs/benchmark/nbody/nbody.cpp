// nbody — 5-body solar system orbital simulation (CLBG scalar FP64 benchmark)
// Usage: nbody [STEPS=2000000] [SAMPLES=7] [WARMUP=2]

#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <utility>
#include <vector>

namespace
{
    constexpr double Pi = 3.141592653589793;
    constexpr double SolarMass = 4.0 * Pi * Pi;
    constexpr double DaysPerYear = 365.24;

    struct Body
    {
        double X, Y, Z;
        double Vx, Vy, Vz;
        double Mass;
    };

    std::array<Body, 5> initBodies()
    {
        return {{
            {0.0, 0.0, 0.0, 0.0, 0.0, 0.0, SolarMass},
            {4.84143144246472090e+00, -1.16032004402742839e+00, -1.03622044471123109e-01, 1.66007664274403694e-03 * DaysPerYear, 7.69901118419740425e-03 * DaysPerYear, -6.90460016972063023e-05 * DaysPerYear, 9.54791938424326609e-04 * SolarMass},
            {8.34336671824457987e+00, 4.12479856412430479e+00, -4.03523417114321381e-01, -2.76742510726862411e-03 * DaysPerYear, 4.99852801234917238e-03 * DaysPerYear, 2.30417297573763929e-05 * DaysPerYear, 2.85885980666130812e-04 * SolarMass},
            {1.28943695621391310e+01, -1.51111514016986312e+01, -2.23307578892655734e-01, 2.96460137564761618e-03 * DaysPerYear, 2.37847173959480950e-03 * DaysPerYear, -2.96589568540237556e-05 * DaysPerYear, 4.36624404335156298e-05 * SolarMass},
            {1.53796971148509165e+01, -2.59193146099879641e+01, 1.79258772950371181e-01, 2.68067772490389322e-03 * DaysPerYear, 1.62824170038242295e-03 * DaysPerYear, -9.51592254519715870e-05 * DaysPerYear, 5.15138902046611451e-05 * SolarMass},
        }};
    }

    void offsetMomentum(std::array<Body, 5>& Bodies)
    {
        double Px = 0.0;
        double Py = 0.0;
        double Pz = 0.0;
        for (std::size_t I = 0; I < 5; ++I)
        {
            Px += Bodies[I].Vx * Bodies[I].Mass;
            Py += Bodies[I].Vy * Bodies[I].Mass;
            Pz += Bodies[I].Vz * Bodies[I].Mass;
        }
        Bodies[0].Vx = -Px / SolarMass;
        Bodies[0].Vy = -Py / SolarMass;
        Bodies[0].Vz = -Pz / SolarMass;
    }

    double energy(const std::array<Body, 5>& Bodies)
    {
        double E = 0.0;
        for (std::size_t I = 0; I < 5; ++I)
        {
            const Body& Bi = Bodies[I];
            E += 0.5 * Bi.Mass * (Bi.Vx * Bi.Vx + Bi.Vy * Bi.Vy + Bi.Vz * Bi.Vz);
            for (std::size_t J = I + 1; J < 5; ++J)
            {
                const Body& Bj = Bodies[J];
                const double Dx = Bi.X - Bj.X;
                const double Dy = Bi.Y - Bj.Y;
                const double Dz = Bi.Z - Bj.Z;
                const double Distance = std::sqrt(Dx * Dx + Dy * Dy + Dz * Dz);
                E -= (Bi.Mass * Bj.Mass) / Distance;
            }
        }
        return E;
    }

    void advance(std::array<Body, 5>& Bodies, double Dt)
    {
        for (std::size_t I = 0; I < 5; ++I)
        {
            const double Ix = Bodies[I].X;
            const double Iy = Bodies[I].Y;
            const double Iz = Bodies[I].Z;
            const double Imass = Bodies[I].Mass;
            double Ivx = Bodies[I].Vx;
            double Ivy = Bodies[I].Vy;
            double Ivz = Bodies[I].Vz;
            for (std::size_t J = I + 1; J < 5; ++J)
            {
                const double Dx = Ix - Bodies[J].X;
                const double Dy = Iy - Bodies[J].Y;
                const double Dz = Iz - Bodies[J].Z;
                const double D2 = Dx * Dx + Dy * Dy + Dz * Dz;
                const double Mag = Dt / (D2 * std::sqrt(D2));
                const double Jmass = Bodies[J].Mass;
                Ivx -= Dx * Jmass * Mag;
                Ivy -= Dy * Jmass * Mag;
                Ivz -= Dz * Jmass * Mag;
                Bodies[J].Vx += Dx * Imass * Mag;
                Bodies[J].Vy += Dy * Imass * Mag;
                Bodies[J].Vz += Dz * Imass * Mag;
            }
            Bodies[I].Vx = Ivx;
            Bodies[I].Vy = Ivy;
            Bodies[I].Vz = Ivz;
        }
        for (std::size_t I = 0; I < 5; ++I)
        {
            Bodies[I].X += Dt * Bodies[I].Vx;
            Bodies[I].Y += Dt * Bodies[I].Vy;
            Bodies[I].Z += Dt * Bodies[I].Vz;
        }
    }

    std::pair<double, double> runOnce(std::uint64_t Steps)
    {
        auto Bodies = initBodies();
        offsetMomentum(Bodies);
        const double E0 = energy(Bodies);
        for (std::uint64_t Step = 0; Step < Steps; ++Step)
        {
            advance(Bodies, 0.01);
        }
        const double E1 = energy(Bodies);
        return {E0, E1};
    }
} // namespace

int main(int Argc, char** Argv)
{
    const std::uint64_t Steps = Argc > 1 ? std::strtoull(Argv[1], nullptr, 10) : 2000000ULL;
    const std::size_t Samples = Argc > 2 ? static_cast<std::size_t>(std::strtoull(Argv[2], nullptr, 10)) : 7U;
    const std::size_t Warmup = Argc > 3 ? static_cast<std::size_t>(std::strtoull(Argv[3], nullptr, 10)) : 2U;

    double E0 = 0.0;
    double E1 = 0.0;
    for (std::size_t W = 0; W < Warmup; ++W)
    {
        std::tie(E0, E1) = runOnce(Steps);
    }

    std::vector<std::uint64_t> Times(Samples, 0);
    for (std::size_t S = 0; S < Samples; ++S)
    {
        const auto T0 = std::chrono::steady_clock::now();
        std::tie(E0, E1) = runOnce(Steps);
        const auto T1 = std::chrono::steady_clock::now();
        Times[S] = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(T1 - T0).count());
    }

    std::printf("{\"benchmark\":\"nbody\",\"n\":%llu,\"e0\":%.12f,\"e1\":%.12f,\"samples_ns\":[", static_cast<unsigned long long>(Steps), E0, E1);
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
