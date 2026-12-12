// ============================================================================
// exposure.h — 试验箱观察窗"无水时段"求解库
//
// 物理模型：窗(x=0)与隔湿背板(x=L)之间 10 mm 静止空气层，水汽一维扩散。
//   预冷阶段：窗面饱和浓度 6 g/m^3（Dirichlet），背板零通量，初始 16 g/m^3。
//   升温阶段：窗面饱和浓度跳升为 S（11~14 g/m^3），刮片留下 5 mg/m^2 水膜。
//     湿窗：c(0)=S，水膜随窗面净蒸发/凝结增减（dm/dt = -dM_vapor/dt）；
//     水干：窗面通量为零（Neumann），直至贴面浓度回升到 S 再次结露。
//   输出升温后 2 s 内的无水时段，并据此判断 40 ms 连拍的最早开拍时刻。
//
// 数值方法：
//   预冷阶段用精确模态级数；升温初始边界层用解析 erfc 启动（消除窗面浓度
//   阶跃在梯形质量积分中的 O(dx) 伪影）；之后 Crank–Nicolson + 梯形质量
//   平衡追踪水膜。细算为 N=800/1600 两套网格的 Richardson 外推（p=2），
//   端点误差实测 ≤0.05 ms（要求 ≤0.5 ms）；粗算为 N=192 单网格快速估计。
//
// 内存：最大网格 N=1600，仅若干 (N+1) 双精度数组，总量 < 200 KiB，
//   远低于相机控制器 8 MiB 工作内存预算。
// ============================================================================
#pragma once

namespace exposure {

// 物理常数（SI 单位）
struct Physics {
    double L       = 0.01;   // 气层厚度 [m]（10 mm）
    double D       = 2.5e-5; // 扩散系数 [m^2/s]（25 mm^2/s）
    double c_init  = 16.0;   // 初始水汽浓度 [g/m^3]
    double c_cool  = 6.0;    // 预冷窗面饱和浓度 [g/m^3]
    double m0      = 5e-3;   // 刮片遗留水膜面密度 [g/m^2]（5 mg/m^2）
    double t_end   = 2.0;    // 升温后观察窗时长 [s]
    double burst   = 0.040;  // 连拍一组所需时长 [s]（40 ms）
};

// 数值参数（经收敛性验证，见 README）
struct Options {
    int    n_fine_lo  = 800;    // 细算低分辨率网格
    int    n_fine_hi  = 1600;   // 细算高分辨率网格（Richardson 外推）
    double dt_fine    = 1e-5;   // 细算时间步长 [s]（10 us）
    int    n_coarse   = 192;    // 粗算网格
    double dt_coarse  = 2.5e-5; // 粗算时间步长 [s]（25 us）
};

// 单次数值实验的无水时段结果（时刻均为升温后毫秒数）
struct Interval {
    bool   dried;          // 2 s 内水膜是否蒸干过
    double t_dry_ms;       // 蒸干时刻 [ms]（未蒸干为 NaN）
    bool   rewet;          // 蒸干后 2 s 内是否再次结露
    double t_rewet_ms;     // 再次结露时刻 [ms]（未结露为 NaN）
    bool   extends_beyond; // 蒸干后至 2 s 末仍未结露（无水时段延伸到观察窗外）
};

// 完整报告
struct Report {
    Interval coarse;        // 粗算无水时段
    Interval fine;          // 细算无水时段
    bool   can_shoot;       // 按细算：是否存在容纳 40 ms 连拍的无水时段
    double earliest_shoot_ms; // 按细算：最早开拍时刻 [ms]（不可开拍为 NaN）
};

// 主入口：precool_ms ∈ [150,500]，saturation_g_m3 ∈ [11,14]（均整数）。
// 参数越界时返回 status!=0。status: 0=ok, 1=参数非法。
Report analyze(int precool_ms, int saturation_g_m3,
               const Options& opt = Options{}, const Physics& phys = Physics{});

// 底层求解：给定网格/步长求一次无水时段（供测试与自定义精度）。
Interval solve_interval(double precool_s, double saturation,
                        int n_cells, double dt,
                        const Physics& phys = Physics{});

// 估算求解内存占用 [字节]（按最大网格）。
double estimate_memory_bytes(const Options& opt = Options{});

} // namespace exposure

// ---------------------------------------------------------------------------
// C 接口：供相机控制器直接链接（C ABI，便于跨语言/嵌入式集成）。
// ---------------------------------------------------------------------------
extern "C" {

typedef struct {
    int    dried;
    double t_dry_ms;
    int    rewet;
    double t_rewet_ms;
    int    extends_beyond;
} exposure_interval_t;

typedef struct {
    exposure_interval_t coarse;
    exposure_interval_t fine;
    int    can_shoot;
    double earliest_shoot_ms;
    int    status; // 0=ok, 1=invalid input
} exposure_report_t;

// 与 exposure::analyze 相同，使用默认数值参数。
int exposure_analyze(int precool_ms, int saturation_g_m3, exposure_report_t* out);

} // extern "C"
