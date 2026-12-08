# 惰性示踪管线交接复核

这是一个离线水力试验回放工具。在已给定体积流量的合成管网中追踪惰性示踪物，无需压力求解。交接人员可以核对出口交付的体积、示踪质量和流量加权化验值，也能沿管存、节点来去流及不在交付窗口的出流查账。样本是人工构造的台架工况。

## 构建与运行

Linux、C++17、CMake 和 Make。ASan 检查使用 Clang。

```sh
cmake -S . -B build -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure
build/tracer-handoff fixtures/handoff.plan --check
build/tracer-handoff fixtures/handoff.plan handoff-output
```

`--check` 只核对计划并显示各阶段时间上限、流向和窗口的期望体积。完整运行要求目标目录不存在且其父目录存在。输出发布在所有 CSV 写完后进行。若进程强制中止留下 `.incomplete` 目录，确认无写入者后可选新输出位置继续，或移开遗留目录。已有结果不会被覆盖。

## 计划文本

记录按空白分隔，支持 `#` 注释。标识符限 48 个 ASCII 字母、数字、下划线或连字符。名称区分大小写。引用使用先声明的标识符。时间为整数微秒，管段流量为有符号 mL/s，终端流量为非负 mL/s；浓度用 mg/L。

| 记录 | 后续字段 |
|---|---|
| `tracer-plan` | 版本 1 |
| `step` | 最大请求时间步 |
| `node` | 节点名 |
| `pipe` | 管名、名义上游、名义下游、单元数、米、升、初浓度 |
| `seed` | 已声明管名、首单元索引、排他末索引、初浓度。可多次声明相邻但不重叠区间 |
| `supply`、`outlet` | 终端名、节点名。终端类型固定 |
| `period` | 阶段名、持续时间 |
| `flow` | 管名、流量。负流量交换管的进出端，零为停流 |
| `terminal` | 终端名、流量。供料终端再给一个浓度 |
| `flow-range` | 管名、下界、上界（整数 mL/s）。声明该管在本阶段的实际流量是区间内某个固定整数；区间必须同时含正负值，且至多 101 个整数（`high-low<=100`） |
| `terminal-range` | 终端名、下界、上界（整数 mL/s）；供料终端再给一个固定浓度。终端区间非负，同样至多 101 个整数 |
| `end` | 阶段结束 |
| `window` | 凭证名、出口名、开始时间、排他结束时间、最低交付升数、最高 mg/L |

在第一个阶段或窗口前完成几何声明。每阶段完整声明各管段和终端的流量（确定值或区间二选一），节点体积必须平衡。节点视为零容积、瞬时混合。反转时管段索引继续从名义上游计，驻留浓度也不重排。同一出口的窗口不能重叠，窗口可以跨阶段，多个出口的窗口互相独立。单元数上限为 262,144，最长 7 天，并受 3 亿单元步预算约束。默认正性步长限制和事件切割可使实际步长小于请求值。

一次试验（一份计划）中至多有 **2 条不同管段** 携带 `flow-range`、至多有 **2 个不同终端** 携带 `terminal-range`；同一条表计在多个阶段可以重复声明区间。区间端点与流量使用同一套 ±1e8 mL/s 范围校验。

## 交付记录

- `receipts.csv` 保存窗口累计体积与示踪物质量。化验值为累计质量除以累计体积，零体积的化验值留空。先判定零交付，再判定体积不足，最后按上限判定浓度，等于上下限允许。
- `inventory.csv` 记录每阶段每管段的起末库存、真实流向、进入及离开质量和残差。
- `terminals.csv` 记录供料和出料的总量。出口另拆分窗口内与窗口外。
- `junctions.csv` 以每个节点为单位复核管段流入流出与外部供取料，两端的库存区别归属于管段。
- `field.csv` 记录最终浓度，距离从管段名义上游量起，以单元中心表示。

对流求解采用有限体积法、限幅重构及二级时间积分。交付和库存用求解实际消耗的同一通量核算。在管段边界使用边界单元值，网络全域精度会受混合、流向跳变和限幅影响。已有测试使用解析指数曲线、平移脉冲参考和混合节点的独立计算，验证网格加密、时间加密、非负有界性和守恒。

## 不确定流量区间与凭证复核

当仪表只给出某管段在整个阶段内的整数流量上下界、而其余仪表仍可信时，用凭证模式分析。区间记录（见计划文本表）把一个阶段内的该表计流量声明为区间内的固定整数；所有区间选择必须让**本阶段全部节点同时体积平衡**，否则在任何示踪回放之前报告冲突（退出码 1，诊断指出第一个无法满足的节点与所需流量范围）。

全局解释不是逐窗口拼凑的：先对每个阶段精确枚举满足节点平衡的整数赋值（系数为 ±1 的节点方程，支点消元 + 域枚举，单阶段至多 101³ 个自由组合），再把各阶段可行赋值做笛卡尔积，得到一组**全局情景**。每个情景把全部区间解析成确定流量、重新编译该工况，并用与普通运行完全相同的有限体积求解器和台账口径回放整段试验；同一情景下的所有管、终端和跨阶段窗口共享同一组选择。

```sh
build/tracer-handoff fixtures/cert_mixed.plan --certify cert-output
build/tracer-handoff certify fixtures/cert_two_periods.plan cert-output --max-scenarios 420
build/tracer-handoff fixtures/cert_mixed.plan --check   # 仅显示区间并做平衡可行性扫描
```

预算参数：`--max-scenarios N`（默认 10000，完整回放的全局情景数上限）与 `--max-cell-steps N`（默认 3 亿，跨情景累计的单元·步估计上限）。预算耗尽时输出仍发布，但每个窗口的类别为 `undetermined_budget`，并明确标注化验范围只是**已核验子集**的极值；体积范围是线性日程量，始终按各阶段可行费率精确计算，不受预算影响。

输出目录（同样采用 `.incomplete` 暂存、写完后原子发布、目标必须不存在）：

- `certificates.csv`：每窗口一行，给出可行/已回放情景数、是否完整、精确体积上下界、已核验化验上下界及是否覆盖全部情景、四种判定计数和凭证类别。
- `scenarios.csv`：每个已回放全局情景 × 每个窗口的体积、质量、化验和判定，`signature` 列给出该情景的完整选择（如 `mixed/pipe:probe=-40,mixed/terminal:draw_a=100`），可逐行复核。
- `certificate.json`：上述内容的结构化版本，含预算、每阶段可行赋值数和全部情景明细。

凭证类别（判定顺序与普通回执一致：先零交付，再体积不足，最后浓度上限，等号允许）：

| 类别 | 含义 |
|---|---|
| `zero_delivery` | 所有可行解释对该窗口都交付零体积；零交付是单独业务结果，化验留空 |
| `all_accepted` | 所有可行解释都满足最低体积与最高化验，凭证可确认合格 |
| `all_rejected` | 所有可行解释在正体积下都不合格（体积不足或化验超限） |
| `mixed` | 可行解释之间判定不一致（含零交付与正交付混杂），仍无法确认 |
| `undetermined_budget` | 计算预算内未覆盖全部情景，结论尚未判定；附已核验范围 |

不含区间记录的计划也可以用 `--certify` 运行：只有一个全局情景，类别与普通 `receipts.csv` 的判定一致（`tests/cert_cli.cmake` 用 `fixtures/handoff.plan` 与大型 `fixtures/resources.plan` 核对了这一点）。普通 `PLAN OUTPUT` 运行遇到区间计划会拒绝并提示改用凭证模式，原有确定流量计划的校验、CSV 与交付口径完全不变。

### 独立参考核对

`tools/cert_reference.py` 是不共享 C++ 代码的独立参考：自行解析计划、用前向检查 DFS 枚举平衡赋值、用细步长一阶迎风格式独立回放输运，并按同一业务规则分类。

```sh
python3 -I tools/cert_reference.py crosscheck fixtures/cert_mixed.plan cert-output
python3 -I tools/cert_reference.py crosscheck fixtures/cert_two_periods.plan cert-two
python3 -I tools/cert_reference.py check-partial fixtures/cert_mixed.plan partial-output
```

`cert-cli` CTest 会自动构建并运行这些核对：比较可行情景签名集合、体积范围（精确）、化验范围（独立离散误差容差）、凭证类别、逐情景数量与判定；`check-partial` 还验证预算截断产物的精确体积界与已核验化验子区间都落在全局范围内。小网络夹具 `fixtures/cert_mixed.plan`（2 条正负反向管 + 2 个区间终端，8181 个全局情景，含方向反转把不均匀示踪物送入交付窗口的情形）与 `fixtures/cert_two_periods.plan`（跨阶段笛卡尔积与跨阶段窗口）覆盖了上述全部类别。

## 资源与检查

```sh
cmake -S . -B build-asan -DCMAKE_CXX_COMPILER=clang++ -DHANDOFF_ASAN=ON
cmake --build build-asan --parallel 4
ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 ctest --test-dir build-asan -V
ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 cmake \
  -DRELEASE="$PWD/build/tracer-handoff" -DASAN="$PWD/build-asan/tracer-handoff" \
  -DINPUT="$PWD/fixtures/resources.plan" -DOUTPUT="$PWD/resource-output" -P tools/acceptance.cmake
```

最后一项对同一大型夹具跑方向反转和终端边界。普通构建按 Linux 的 VmHWM 测整进程峰值，预算 80 MiB。ASan 版本独立运行边界工况。受容器限制只关闭 LeakSanitizer。
