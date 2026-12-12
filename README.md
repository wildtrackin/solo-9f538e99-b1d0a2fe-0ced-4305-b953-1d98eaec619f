# 试验箱观察窗无水时段求解服务

观察窗刮水后可能中途返雾：本服务计算升温后 2 s 内的**无水时段**（粗算 + 细算），
并按细算给出 40 ms 连拍的**最早开拍时刻**。求解核心为 C++ 静态库，相机控制器可
直接链接（工作内存 < 1 MiB，远低于 8 MiB 预算）；HTTP 服务与 CLI 均基于该库。

## 物理模型

窗（x=0）与隔湿背板（x=L=10 mm）之间为静止空气，水汽一维扩散
（D=25 mm²/s，初始浓度 16 g/m³）：

1. **预冷**（150~500 ms）：窗面维持预冷饱和浓度 6 g/m³（Dirichlet），背板零通量。
   精确模态级数解。
2. **升温**（t=0）：窗面饱和浓度跳升为 S（11~14 g/m³），刮片留下 5 mg/m² 水膜，
   气层剖面不受扰动。
   - **湿窗**：c(0)=S，水膜质量随窗面净蒸发/凝结变化（dm/dt = −dM_水汽/dt，总质量守恒）；
   - **水干**：窗面通量为零（Neumann），直至贴面浓度回升到 S 再次结露（c(0)=S，水膜自 0 增长）。

输出升温后 2 s 内的无水时段 [t_dry, t_rewet]；若 2 s 内未蒸干或未再结露，如实报告。

## 数值方法

- 升温瞬间窗面浓度 6→S 阶跃会产生 √t 奇异通量，直接梯形质量积分引入 O(dx) 伪影。
  这里用**解析边界层启动**：近窗初始剖面近似线性，阶跃响应有精确解
  `c = c_预冷(x) + (S−c_w)·erfc(x/(2√(Dt)))`，水膜质量亦有精确积分；先用解析解推进到
  边界层厚度约 16 个网格，再切换 **Crank–Nicolson** 求解。
- 水膜追踪用总质量平衡（背板零通量 ⇒ dm/dt = −dM/dt），蒸干/结露事件在步内线性插值。
- **细算**：N=800 与 N=1600 两套网格（dt=10 µs）Richardson 外推（p=2），
  端点误差实测 ≤0.05 ms（要求 ≤0.5 ms）。**粗算**：N=192、dt=25 µs 单网格快速估计。
- 收敛性证据：dt 在 5~20 µs 间结果不变；Richardson(800,1600) 与 Richardson(1600,3200)
  偏差 ≤0.03 ms；半无限域阶跃响应与精确解偏差 ~3×10⁻⁶ g/m²。

## 题目检查点复现

| 工况 | 题目给定 | 本求解器（细算） |
|---|---|---|
| 预冷 200 ms，S=12 | 仅 89~126 ms 无水，拍不满 | 无水 **89.06~125.97 ms**（36.9 ms<40 ms），不可开拍 |
| 预冷 201 ms，S=12 | 可从 86.7 ms 开拍 | 蒸干 **86.76 ms**，再结露 128.44 ms，**最早 86.76 ms 开拍** |

全参数扫描见 `docs/verification_sweep.md`。

## 构建与运行

### 本机

```bash
make                      # 生成 build/libexposure.a、build/exposure-server、build/exposure-cli
./build/exposure-server   # 监听 :8080（EXPOSURE_PORT 可改）
./build/exposure-cli 200 12
```

### Docker Compose

```bash
docker compose up --build
```

### 自测

```bash
./scripts/selftest.sh [输出目录]   # 缺省 $SOLO_CHECK_OUTPUT_DIR，否则 mktemp -d /tmp/solo-check.XXXXXXXX
```

构建 → CLI/HTTP 检查点断言（含 ±0.5 ms 容差）→ 异常输入 → 内存报告，全部通过输出 `ALL OK`。

## API

### `POST /exposure`

请求（均为整数）：

```json
{"precool_ms": 200, "saturation_g_m3": 12}
```

- `precool_ms`：预冷时长，150~500 ms（兼容键名 `precool`/`t_precool_ms`/`pre_cool_ms`）
- `saturation_g_m3`：升温后窗面饱和浓度，11~14 g/m³（兼容键名 `saturation`/`sat`/`c_sat`）

响应（关键字段）：

```json
{
  "precool_ms": 200, "saturation_g_m3": 12,
  "burst_ms": 40, "window_ms": 2000,
  "intervals": {
    "coarse": {"dried": true, "dry_start_ms": 95.28, "dry_end_ms": 120.47,
               "dry_duration_ms": 25.19, "extends_beyond_window": false},
    "fine":   {"dried": true, "dry_start_ms": 89.06, "dry_end_ms": 125.97,
               "dry_duration_ms": 36.91, "extends_beyond_window": false}
  },
  "can_shoot": false,
  "earliest_shoot_ms": null,
  "message": "无水时段仅36.9 ms（89.1~126.0 ms），不足40 ms，连拍拍不满。",
  "status": 0
}
```

- `dry_start_ms` / `dry_end_ms`：无水时段端点（升温后毫秒）；未蒸干为 `null`，
  2 s 内未再结露时 `dry_end_ms=2000` 且 `extends_beyond_window=true`。
- `can_shoot` / `earliest_shoot_ms`：按**细算**判定；无水时段容纳不下 40 ms 时
  `can_shoot=false` 并在 `message` 说明（拍不满）。
- 错误码：参数缺失/越界 → 400；路径不存在 → 404；非 POST → 405。

### `GET /health` → `{"status":"ok"}`

## 控制器直接链接（C ABI）

```c
#include "exposure.h"
exposure_report_t rep;
if (exposure_analyze(201, 12, &rep) == 0 && rep.can_shoot)
    start_burst_at(rep.earliest_shoot_ms);   // 86.76 ms
```

链接 `build/libexposure.a` 即可；单次调用堆内存约 0.13 MiB（N=1600 网格数组），
实测进程 VmHWM 增量 ≤0.5 MiB，满足 8 MiB 工作内存预算。

## 目录结构

```
include/exposure.h     求解库头文件（C++ 与 C API）
src/exposure.cpp       求解器（解析预冷 + erfc 启动 + CN + 质量平衡）
src/server.cpp         HTTP 服务（POST /exposure）
src/cli.cpp            命令行前端（直接链接库）
scripts/selftest.sh    自测（检查点 ±0.5 ms 断言）
scripts/memcheck.cpp   内存增量实测
docs/verification_sweep.md  全参数扫描结果
Dockerfile / docker-compose.yml
```
