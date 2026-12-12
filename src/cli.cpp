// ============================================================================
// cli.cpp — 命令行前端：演示相机控制器直接链接 C++ 求解库（C ABI）。
// 用法: exposure-cli <precool_ms 150..500> <saturation_g_m3 11..14>
// 输出: 与服务一致的 JSON 报告。
// ============================================================================
#include "exposure.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>

static void print_interval_json(const char* name, const exposure_interval_t& iv) {
    std::printf("    \"%s\": {\n", name);
    std::printf("      \"dried\": %s,\n", iv.dried ? "true" : "false");
    if (iv.dried) {
        std::printf("      \"dry_start_ms\": %.2f,\n", iv.t_dry_ms);
        if (iv.rewet) {
            std::printf("      \"dry_end_ms\": %.2f,\n", iv.t_rewet_ms);
            std::printf("      \"dry_duration_ms\": %.2f,\n", iv.t_rewet_ms - iv.t_dry_ms);
        } else {
            std::printf("      \"dry_end_ms\": 2000.00,\n");
            std::printf("      \"dry_duration_ms\": %.2f,\n", 2000.0 - iv.t_dry_ms);
        }
    } else {
        std::printf("      \"dry_start_ms\": null,\n");
        std::printf("      \"dry_end_ms\": null,\n");
        std::printf("      \"dry_duration_ms\": 0.0,\n");
    }
    std::printf("      \"extends_beyond_window\": %s\n", iv.extends_beyond ? "true" : "false");
    std::printf("    }");
}

int main(int argc, char** argv) {
    if (argc != 3) {
        std::fprintf(stderr, "usage: %s <precool_ms 150..500> <saturation_g_m3 11..14>\n", argv[0]);
        return 2;
    }
    int precool = std::atoi(argv[1]);
    int sat = std::atoi(argv[2]);
    exposure_report_t rep;
    if (exposure_analyze(precool, sat, &rep) != 0) {
        std::fprintf(stderr, "invalid input: precool_ms must be 150..500, saturation 11..14\n");
        return 1;
    }
    std::printf("{\n");
    std::printf("  \"precool_ms\": %d,\n", precool);
    std::printf("  \"saturation_g_m3\": %d,\n", sat);
    std::printf("  \"burst_ms\": 40,\n");
    std::printf("  \"window_ms\": 2000,\n");
    std::printf("  \"intervals\": {\n");
    print_interval_json("coarse", rep.coarse);
    std::printf(",\n");
    print_interval_json("fine", rep.fine);
    std::printf("\n  },\n");
    std::printf("  \"can_shoot\": %s,\n", rep.can_shoot ? "true" : "false");
    if (rep.can_shoot)
        std::printf("  \"earliest_shoot_ms\": %.2f,\n", rep.earliest_shoot_ms);
    else
        std::printf("  \"earliest_shoot_ms\": null,\n");
    if (!rep.fine.dried)
        std::printf("  \"message\": \"升温后2秒内窗面水膜未蒸干，无法开拍。\",\n");
    else if (!rep.can_shoot)
        std::printf("  \"message\": \"无水时段不足40 ms，连拍拍不满。\",\n");
    else
        std::printf("  \"message\": \"最早可于 %.2f ms 开拍，满足40 ms连拍。\",\n", rep.earliest_shoot_ms);
    std::printf("  \"status\": 0\n}\n");
    return 0;
}
