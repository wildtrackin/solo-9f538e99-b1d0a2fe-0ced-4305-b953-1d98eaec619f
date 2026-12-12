// 内存检查：直接链接求解库（模拟相机控制器），测量求解前后峰值常驻内存增量。
// 求解器工作数组在每次调用内部分配/释放，delta 即其真实工作内存。
#include "exposure.h"

#include <cstdio>
#include <cstring>

static double vmhwm_mib() {
    FILE* f = std::fopen("/proc/self/status", "r");
    if (!f) return -1.0;
    char line[256];
    double v = -1.0;
    while (std::fgets(line, sizeof line, f)) {
        if (std::strncmp(line, "VmHWM", 5) == 0) { std::sscanf(line + 5, ": %lf", &v); break; }
    }
    std::fclose(f);
    return v / 1024.0;
}

int main() {
    std::printf("library estimate_memory_bytes: %.1f KiB\n",
                exposure::estimate_memory_bytes() / 1024.0);
    double before = vmhwm_mib();
    exposure_report_t rep;
    double acc = 0.0;
    for (int i = 0; i < 3; i++) {           // 覆盖最大网格 N=1600 的完整细算
        exposure_analyze(200 + i, 12, &rep);
        acc += rep.fine.t_dry_ms;
    }
    double after = vmhwm_mib();
    std::printf("VmHWM before solve: %.2f MiB\n", before);
    std::printf("VmHWM after 3 solves: %.2f MiB\n", after);
    std::printf("solver working-memory delta: %.2f MiB (budget 8 MiB)  [acc=%.2f]\n",
                after - before, acc);
    return (after - before < 8.0) ? 0 : 1;
}
