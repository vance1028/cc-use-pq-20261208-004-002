#pragma once
#include "delivery/ledger.hpp"
#include "network/model.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace handoff {

// Computational budget for exhaustive scenario replay. Enumerating the
// balanced assignments is exact and cheap; the expensive part is replaying
// the full transport for every global interpretation.
struct CertBudget {
    std::size_t max_scenarios = 10000;
    std::uint64_t max_cell_steps = 300000000ULL;
};

// Business disposition of a window across the feasible interpretations.
enum class CertClass {
    zero_delivery,        // every feasible interpretation delivers zero volume
    all_accepted,         // every feasible interpretation passes volume and assay
    all_rejected,         // every positive-volume interpretation fails a limit
    mixed,                // feasible interpretations disagree on the disposition
    undetermined_budget   // budget stopped before every interpretation was replayed
};

const char* cert_class_name(CertClass value);

struct CertVariable {
    std::size_t period{};
    bool is_pipe{};
    std::size_t id{};  // index into Plan::pipes or Plan::ports
    std::string name;
    Rate low{};
    Rate high{};
};

// All node-balanced integer assignments of one period's interval meters.
struct PeriodScan {
    std::size_t period{};
    std::vector<CertVariable> variables;
    // Each row is one feasible assignment; values parallel `variables`.
    std::vector<std::vector<Rate>> assignments;
};

struct WindowCert {
    std::size_t window{};
    // Exact volume extrema over the whole feasible set (volume is a linear
    // schedule quantity and does not depend on tracer transport).
    long double volume_min{};
    long double volume_max{};
    // Assay extrema observed among replayed positive-volume scenarios.
    long double assay_min{};
    long double assay_max{};
    bool has_assay{};
    // True when assay_min/max cover every feasible scenario.
    bool assay_complete{};
    std::size_t count_zero{};
    std::size_t count_accepted{};
    std::size_t count_insufficient{};
    std::size_t count_above_limit{};
    CertClass klass{CertClass::undetermined_budget};
};

struct ScenarioCert {
    std::size_t id{};
    // Flattened chosen rates in scan/variable order across all periods.
    std::vector<Rate> choices;
    // Human-reviewable signature such as "p0/probe=-40,p0/draw_a=100".
    std::string signature;
    // One receipt per window, produced by the same ledger accounting as a
    // deterministic run of the concretized plan.
    std::vector<Receipt> receipts;
};

struct CertificateReport {
    bool feasible{};
    std::string conflict;
    CertBudget budget;
    std::vector<PeriodScan> scans;
    std::uint64_t total_scenarios{};  // Cartesian product size (saturated)
    std::size_t simulated{};
    bool complete{};
    std::uint64_t cell_steps_used{};
    std::vector<WindowCert> windows;
    std::vector<ScenarioCert> scenarios;
};

// Enumerate every integer assignment of a period's intervals that satisfies
// all node volume balances simultaneously. Fixed meters contribute exactly.
PeriodScan scan_period(const Plan& plan, std::size_t period_index);

// Run the certificate analysis: exact balance feasibility, coherent global
// scenarios (one assignment tuple per full-plan replay), per-window ranges
// and dispositions, stopping at the supplied budget.
CertificateReport certify_plan(const Plan& plan, CertBudget budget = {});

// Exact scheduled volume bounds of a window over all feasible global choices.
std::pair<long double, long double> exact_volume_bounds(const Plan& plan,
                                                        const CertificateReport& report,
                                                        std::size_t window);

}  // namespace handoff
