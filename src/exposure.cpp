// ============================================================================
// exposure.cpp — 求解库实现（详见 exposure.h 头部说明）
// ============================================================================
#include "exposure.h"

#include <cmath>
#include <vector>
#include <algorithm>

namespace exposure {

namespace {

// 预冷阶段精确解：c(0,t)=c_cool，dc/dx(L,t)=0，c(x,0)=c_init。
// 特征函数 sin(k_n x)，k_n=(n+1/2)pi/L。同时输出窗面梯度 g（用于解析启动）。
void precool_profile(const Physics& P, double T1, int N,
                     std::vector<double>& c, double& g_wall) {
    const double dx = P.L / N;
    g_wall = 0.0;
    std::fill(c.begin(), c.end(), 0.0);
    for (int n = 0; n < 1000; n++) {
        const double kn  = (n + 0.5) * M_PI / P.L;
        const double e   = std::exp(-kn * kn * P.D * T1);
        const double An  = 2.0 * (P.c_init - P.c_cool) / ((n + 0.5) * M_PI);
        g_wall += 2.0 * (P.c_init - P.c_cool) / P.L * e; // A_n*k_n
        for (int i = 0; i <= N; i++) c[i] += An * std::sin(kn * i * dx) * e;
        if (e < 1e-17) break;
    }
    for (int i = 0; i <= N; i++) c[i] += P.c_cool;
}

// 梯形积分的水汽总面密度 [g/m^2]
double vapor_mass(const std::vector<double>& c, double dx) {
    const int N = (int)c.size() - 1;
    double s = 0.5 * (c.front() + c.back());
    for (int i = 1; i < N; i++) s += c[i];
    return s * dx;
}

// 常系数三对角求解器（系数不随时间变，LU 只分解一次）
struct TriSolver {
    int n = 0;
    std::vector<double> lower, cprime, invden;
    void setup(std::vector<double> lo, std::vector<double> di, std::vector<double> up) {
        n = (int)di.size();
        lower = std::move(lo);
        cprime.assign(n, 0.0);
        invden.assign(n, 0.0);
        double den = di[0];
        invden[0] = 1.0 / den;
        cprime[0] = up[0] / den;
        for (int i = 1; i < n; i++) {
            den = di[i] - lower[i] * cprime[i - 1];
            invden[i] = 1.0 / den;
            cprime[i] = (i < n - 1) ? up[i] * invden[i] : 0.0;
        }
    }
    void solve(const std::vector<double>& d, std::vector<double>& x) const {
        std::vector<double> dp(n);
        dp[0] = d[0] * invden[0];
        for (int i = 1; i < n; i++) dp[i] = (d[i] - lower[i] * dp[i - 1]) * invden[i];
        x[n - 1] = dp[n - 1];
        for (int i = n - 2; i >= 0; i--) x[i] = dp[i] - cprime[i] * x[i + 1];
    }
};

} // namespace

Interval solve_interval(double precool_s, double saturation,
                        int n_cells, double dt, const Physics& P) {
    const int N = n_cells;
    const double dx = P.L / N;
    const double r  = P.D * dt / (dx * dx);
    const double S  = saturation;

    // ---- 预冷精确解 + 解析边界层启动 -------------------------------------
    // 升温瞬间窗面浓度 6 -> S 阶跃。近窗初始剖面近似线性（c_w + g x），
    // 阶跃响应有精确解 c = c_precool(x) + (S - c_w) erfc(x/(2 sqrt(D t)))，
    // 水膜质量精确积分 m(t) = m0 + 2(c_w-S) sqrt(D t/pi) + D g t。
    // 先用解析解推进到 t_s（边界层厚度 ~16 个网格），再切 CN 数值求解，
    // 从而消除梯形质量积分在窗面阶跃处的 O(dx) 伪影。
    std::vector<double> c(N + 1);
    double g = 0.0;
    precool_profile(P, precool_s, N, c, g);

    const double c_w = P.c_cool;
    const double beta = 4.0;                       // 启动后 BL 边缘位于 4*beta=16 个网格
    const double t_s = beta * beta * dx * dx / P.D;
    double m = P.m0 + 2.0 * (c_w - S) * std::sqrt(P.D * t_s / M_PI) + P.D * g * t_s;
    const double inv_bl = 1.0 / (2.0 * std::sqrt(P.D * t_s));
    for (int i = 0; i <= N; i++) c[i] += (S - c_w) * std::erfc(i * dx * inv_bl);
    c[0] = S;

    // ---- CN 三对角（湿/干两种边界状态） -----------------------------------
    TriSolver wet, dry;
    {
        // 湿：未知量节点 1..N（节点 0 为 Dirichlet）
        std::vector<double> lo(N, -r / 2), di(N, 1 + r), up(N, -r / 2);
        lo[0] = 0.0; lo[N - 1] = -r;               // 节点 N 零通量（镜像）
        wet.setup(lo, di, up);
        // 干：未知量节点 0..N（节点 0 零通量）
        std::vector<double> lo2(N + 1, -r / 2), di2(N + 1, 1 + r), up2(N + 1, -r / 2);
        lo2[0] = 0.0; up2[0] = -r; lo2[N] = -r;
        dry.setup(lo2, di2, up2);
    }

    Interval out{false, NAN, false, NAN, false};
    bool   is_wet = true;
    double M_old  = vapor_mass(c, dx);
    double t      = t_s;
    std::vector<double> rhs(N + 1), sol(N + 1), c_old(N + 1);

    while (t < P.t_end - 1e-15) {
        c_old = c;
        if (is_wet) {
            for (int i = 1; i < N; i++)
                rhs[i - 1] = (r / 2) * c_old[i - 1] + (1 - r) * c_old[i] + (r / 2) * c_old[i + 1];
            rhs[N - 1] = r * c_old[N - 1] + (1 - r) * c_old[N];
            rhs[0] += (r / 2) * S;                 // 新时刻 Dirichlet 贡献
            wet.solve(rhs, sol);
            for (int i = 1; i <= N; i++) c[i] = sol[i - 1];
            c[0] = S;
            // 水膜：dm/dt = -dM/dt（背板零通量，总质量守恒）
            const double M_new = vapor_mass(c, dx);
            const double m_new = m - (M_new - M_old);
            if (m_new <= 0.0) {                    // 蒸干事件（步内线性插值）
                const double f = m / (m - m_new);
                out.t_dry_ms = (t + f * dt) * 1e3;
                out.dried = true;
                for (int i = 0; i <= N; i++) c[i] = c_old[i] + f * (c[i] - c_old[i]);
                t += f * dt;
                is_wet = false; m = 0.0; M_old = vapor_mass(c, dx);
                continue;
            }
            m = m_new; M_old = M_new;
        } else {
            rhs[0] = (1 - r) * c_old[0] + r * c_old[1];
            for (int i = 1; i < N; i++)
                rhs[i] = (r / 2) * c_old[i - 1] + (1 - r) * c_old[i] + (r / 2) * c_old[i + 1];
            rhs[N] = r * c_old[N - 1] + (1 - r) * c_old[N];
            dry.solve(rhs, sol);
            for (int i = 0; i <= N; i++) c[i] = sol[i];
            if (c[0] >= S) {                       // 再次饱和结露（步内线性插值）
                double f = 1.0;
                const double denom = c[0] - c_old[0];
                if (denom > 0) f = std::min(std::max((S - c_old[0]) / denom, 0.0), 1.0);
                out.t_rewet_ms = (t + f * dt) * 1e3;
                out.rewet = true;
                for (int i = 0; i <= N; i++) c[i] = c_old[i] + f * (c[i] - c_old[i]);
                t += f * dt;
                c[0] = S;
                is_wet = true; m = 0.0; M_old = vapor_mass(c, dx);
                continue;
            }
        }
        t += dt;
    }
    out.extends_beyond = out.dried && !out.rewet;
    return out;
}

namespace {

// Richardson 外推（p=2）：hi 网格与 lo 网格联合估计连续极限。
// 若某一端点在任一网格上未发生，则退化为高分辨率网格的结果。
Interval richardson(const Interval& lo, const Interval& hi) {
    Interval out = hi;
    if (lo.dried && hi.dried)
        out.t_dry_ms = hi.t_dry_ms + (hi.t_dry_ms - lo.t_dry_ms) / 3.0;
    if (lo.rewet && hi.rewet)
        out.t_rewet_ms = hi.t_rewet_ms + (hi.t_rewet_ms - lo.t_rewet_ms) / 3.0;
    out.extends_beyond = out.dried && !out.rewet;
    return out;
}

// 依据细算结果判定 40 ms 连拍
void decide_shoot(Report& rep, double burst_ms, double window_ms) {
    rep.can_shoot = false;
    rep.earliest_shoot_ms = NAN;
    if (!rep.fine.dried) return;
    const double dry_end = rep.fine.rewet ? rep.fine.t_rewet_ms : window_ms;
    if (rep.fine.t_dry_ms + burst_ms <= dry_end + 1e-9) {
        rep.can_shoot = true;
        rep.earliest_shoot_ms = rep.fine.t_dry_ms;
    }
}

} // namespace

Report analyze(int precool_ms, int saturation_g_m3, const Options& opt, const Physics& phys) {
    Report rep{};
    const double T1 = precool_ms * 1e-3;
    const double S  = (double)saturation_g_m3;

    rep.coarse = solve_interval(T1, S, opt.n_coarse, opt.dt_coarse, phys);

    Interval lo = solve_interval(T1, S, opt.n_fine_lo, opt.dt_fine, phys);
    Interval hi = solve_interval(T1, S, opt.n_fine_hi, opt.dt_fine, phys);
    rep.fine = richardson(lo, hi);

    decide_shoot(rep, phys.burst * 1e3, phys.t_end * 1e3);
    return rep;
}

double estimate_memory_bytes(const Options& opt) {
    const int Nmax = std::max(std::max(opt.n_fine_lo, opt.n_fine_hi), opt.n_coarse);
    // 约 10 个 (N+1) 双精度数组（浓度场、RHS、解、三对角分解等）
    return 10.0 * (Nmax + 1) * sizeof(double);
}

} // namespace exposure

// ---------------------------------------------------------------------------
// C 接口
// ---------------------------------------------------------------------------
namespace {
exposure_interval_t to_c(const exposure::Interval& in) {
    exposure_interval_t o;
    o.dried = in.dried ? 1 : 0;
    o.t_dry_ms = in.t_dry_ms;
    o.rewet = in.rewet ? 1 : 0;
    o.t_rewet_ms = in.t_rewet_ms;
    o.extends_beyond = in.extends_beyond ? 1 : 0;
    return o;
}
} // namespace

extern "C" int exposure_analyze(int precool_ms, int saturation_g_m3, exposure_report_t* out) {
    if (!out) return 1;
    if (precool_ms < 150 || precool_ms > 500 || saturation_g_m3 < 11 || saturation_g_m3 > 14) {
        out->status = 1;
        return 1;
    }
    exposure::Report rep = exposure::analyze(precool_ms, saturation_g_m3);
    out->coarse = to_c(rep.coarse);
    out->fine = to_c(rep.fine);
    out->can_shoot = rep.can_shoot ? 1 : 0;
    out->earliest_shoot_ms = rep.earliest_shoot_ms;
    out->status = 0;
    return 0;
}
