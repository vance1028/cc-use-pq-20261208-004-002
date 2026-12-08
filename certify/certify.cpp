#include "certify/certify.hpp"

#include "operation/run.hpp"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace handoff {
namespace {

using i128 = __int128_t;

std::uint64_t saturate_product(std::uint64_t a, std::uint64_t b) noexcept {
    if (a != 0 && b > std::numeric_limits<std::uint64_t>::max() / a) {
        return std::numeric_limits<std::uint64_t>::max();
    }
    return a * b;
}

struct EquationSystem {
    std::vector<CertVariable> variables;
    // coeff[node][variable] is -1, 0 or +1 in the balance equation
    // sum_j coeff[node][j] * x_j = rhs[node].
    std::vector<std::vector<int>> coeff;
    std::vector<Rate> rhs;
};

EquationSystem build_system(const Plan& plan, std::size_t period_index) {
    const auto& period = plan.periods[period_index];
    const auto node_count = plan.nodes.size();
    std::vector<Rate> fixed_excess(node_count, 0);
    EquationSystem system;

    for (std::size_t i = 0; i < plan.pipes.size(); ++i) {
        const auto& pipe = plan.pipes[i];
        if (period.pipe_ranges[i]) {
            const auto& range = *period.pipe_ranges[i];
            const std::size_t j = system.variables.size();
            system.variables.push_back(
                {period_index, true, i, pipe.name, range.low, range.high});
            if (system.coeff.empty()) {
                system.coeff.assign(node_count, std::vector<int>{});
            }
            for (auto& row : system.coeff) {
                row.push_back(0);
            }
            system.coeff[pipe.from][j] = -1;
            system.coeff[pipe.to][j] = +1;
        } else {
            const Rate q = period.pipe_flows[i];
            fixed_excess[pipe.from] -= q;
            fixed_excess[pipe.to] += q;
        }
    }
    for (std::size_t i = 0; i < plan.ports.size(); ++i) {
        const auto& port = plan.ports[i];
        if (period.port_ranges[i]) {
            const auto& range = *period.port_ranges[i];
            const std::size_t j = system.variables.size();
            system.variables.push_back(
                {period_index, false, i, port.name, range.low, range.high});
            if (system.coeff.empty()) {
                system.coeff.assign(node_count, std::vector<int>{});
            }
            for (auto& row : system.coeff) {
                row.push_back(0);
            }
            system.coeff[port.node][j] = port.kind == PortKind::supply ? +1 : -1;
        } else {
            const Rate rate = period.port_flows[i].rate;
            fixed_excess[port.node] += port.kind == PortKind::supply ? rate : -rate;
        }
    }
    system.rhs.resize(node_count);
    for (std::size_t v = 0; v < node_count; ++v) {
        system.rhs[v] = -fixed_excess[v];
    }
    return system;
}

// Pivot elimination: one variable is solved from a node equation where its
// coefficient is +/-1; every other variable is enumerated over its integer
// domain. At most 101^(k-1) leaves with k <= 4.
std::vector<std::vector<Rate>> solve_system(const EquationSystem& system) {
    const std::size_t k = system.variables.size();
    if (k == 0) {
        for (std::size_t v = 0; v < system.rhs.size(); ++v) {
            if (system.rhs[v] != 0) {
                return {};
            }
        }
        return {{}};
    }

    const std::size_t pivot = 0;
    std::size_t pivot_row = 0;
    for (std::size_t v = 0; v < system.rhs.size(); ++v) {
        if (system.coeff[v][pivot] != 0) {
            pivot_row = v;
            break;
        }
    }
    const int pivot_coeff = system.coeff[pivot_row][pivot];  // +/-1
    const std::vector<CertVariable>& vars = system.variables;

    std::vector<std::size_t> free_indices;
    for (std::size_t j = 0; j < k; ++j) {
        if (j != pivot) {
            free_indices.push_back(j);
        }
    }

    std::vector<std::vector<Rate>> solutions;
    std::vector<Rate> assignment(k, 0);
    std::vector<Rate> current(system.rhs.size(), 0);

    std::function<void(std::size_t)> enumerate = [&](std::size_t depth) {
        if (depth == free_indices.size()) {
            const Rate pivot_rhs_remainder = system.rhs[pivot_row] - current[pivot_row];
            const Rate pivot_value = pivot_coeff == 1 ? pivot_rhs_remainder
                                                      : -pivot_rhs_remainder;
            const auto& pivot_var = vars[pivot];
            if (pivot_value < pivot_var.low || pivot_value > pivot_var.high) {
                return;
            }
            assignment[pivot] = pivot_value;
            for (std::size_t v = 0; v < system.rhs.size(); ++v) {
                if (current[v] + static_cast<Rate>(system.coeff[v][pivot]) * pivot_value !=
                    system.rhs[v]) {
                    return;
                }
            }
            solutions.push_back(assignment);
            return;
        }
        const std::size_t j = free_indices[depth];
        const auto& variable = vars[j];
        for (Rate value = variable.low; value <= variable.high; ++value) {
            assignment[j] = value;
            for (std::size_t v = 0; v < system.rhs.size(); ++v) {
                current[v] += static_cast<Rate>(system.coeff[v][j]) * value;
            }
            enumerate(depth + 1);
            for (std::size_t v = 0; v < system.rhs.size(); ++v) {
                current[v] -= static_cast<Rate>(system.coeff[v][j]) * value;
            }
        }
    };
    enumerate(0);
    return solutions;
}

std::string conflict_explanation(const Plan& plan, std::size_t period_index,
                                 const EquationSystem& system) {
    const auto& period = plan.periods[period_index];
    for (std::size_t v = 0; v < plan.nodes.size(); ++v) {
        Rate minimum = 0;
        Rate maximum = 0;
        for (std::size_t j = 0; j < system.variables.size(); ++j) {
            const int coefficient = system.coeff[v][j];
            const auto& variable = system.variables[j];
            if (coefficient > 0) {
                minimum += variable.low;
                maximum += variable.high;
            } else if (coefficient < 0) {
                minimum -= variable.high;
                maximum -= variable.low;
            }
        }
        if (system.rhs[v] < minimum || system.rhs[v] > maximum) {
            std::ostringstream message;
            message << "period '" << period.name << "': no interval choice balances node '"
                    << plan.nodes[v].name << "' (required net flow " << system.rhs[v]
                    << " mL/s, intervals can provide [" << minimum << ", " << maximum << "])";
            return message.str();
        }
    }
    std::ostringstream message;
    message << "period '" << period.name
            << "': interval choices cannot satisfy every node balance simultaneously";
    return message.str();
}

std::string make_signature(const Plan& plan, const std::vector<PeriodScan>& scans,
                           const std::vector<std::size_t>& row_indices) {
    std::ostringstream signature;
    for (std::size_t p = 0; p < scans.size(); ++p) {
        const auto& scan = scans[p];
        const auto& row = scan.assignments[row_indices[p]];
        for (std::size_t j = 0; j < scan.variables.size(); ++j) {
            const auto& variable = scan.variables[j];
            signature << plan.periods[p].name << '/'
                      << (variable.is_pipe ? "pipe" : "terminal") << ':' << variable.name << '='
                      << row[j] << ',';
        }
    }
    auto text = signature.str();
    if (!text.empty()) {
        text.pop_back();
    }
    return text;
}

}  // namespace

const char* cert_class_name(CertClass value) {
    switch (value) {
    case CertClass::zero_delivery:
        return "zero_delivery";
    case CertClass::all_accepted:
        return "all_accepted";
    case CertClass::all_rejected:
        return "all_rejected";
    case CertClass::mixed:
        return "mixed";
    case CertClass::undetermined_budget:
        return "undetermined_budget";
    }
    throw std::logic_error("unknown certificate class");
}

PeriodScan scan_period(const Plan& plan, std::size_t period_index) {
    const auto system = build_system(plan, period_index);
    PeriodScan scan;
    scan.period = period_index;
    scan.variables = system.variables;
    scan.assignments = solve_system(system);
    return scan;
}

std::pair<long double, long double> exact_volume_bounds(const Plan& plan,
                                                        const CertificateReport& report,
                                                        std::size_t window_index) {
    const auto& window = plan.windows.at(window_index);
    long double minimum = 0;
    long double maximum = 0;
    for (std::size_t p = 0; p < plan.periods.size(); ++p) {
        const Time start = p == 0 ? 0 : plan.period_ends[p - 1];
        const Time end = plan.period_ends[p];
        const Time first = std::max(start, window.begin);
        const Time last = std::min(end, window.end);
        if (last <= first) {
            continue;
        }
        const long double seconds = static_cast<long double>(last - first) / ticks_per_second;
        Rate rate_min = 0;
        Rate rate_max = 0;
        bool found = false;
        for (const auto& scan : report.scans) {
            if (scan.period != p) {
                continue;
            }
            for (std::size_t j = 0; j < scan.variables.size(); ++j) {
                const auto& variable = scan.variables[j];
                if (variable.is_pipe || variable.id != window.port) {
                    continue;
                }
                Rate lo = scan.assignments.front()[j];
                Rate hi = lo;
                for (const auto& row : scan.assignments) {
                    lo = std::min(lo, row[j]);
                    hi = std::max(hi, row[j]);
                }
                rate_min = lo;
                rate_max = hi;
                found = true;
            }
        }
        if (!found) {
            const Rate rate = plan.periods[p].port_flows[window.port].rate;
            rate_min = rate_max = rate;
        }
        minimum += static_cast<long double>(rate_min) * seconds / 1000.0L;
        maximum += static_cast<long double>(rate_max) * seconds / 1000.0L;
    }
    return {minimum, maximum};
}

CertificateReport certify_plan(const Plan& plan, CertBudget budget) {
    CertificateReport report;
    report.budget = budget;
    report.windows.resize(plan.windows.size());
    for (std::size_t w = 0; w < plan.windows.size(); ++w) {
        report.windows[w].window = w;
    }

    bool have_failure = false;
    for (std::size_t p = 0; p < plan.periods.size(); ++p) {
        const auto system = build_system(plan, p);
        auto solutions = solve_system(system);
        PeriodScan scan;
        scan.period = p;
        scan.variables = system.variables;
        scan.assignments = std::move(solutions);
        if (scan.assignments.empty() && !have_failure) {
            report.conflict = conflict_explanation(plan, p, system);
            have_failure = true;
        }
        report.scans.push_back(std::move(scan));
    }

    std::uint64_t total = 1;
    for (const auto& scan : report.scans) {
        total = saturate_product(total, static_cast<std::uint64_t>(scan.assignments.size()));
    }
    report.total_scenarios = total;
    if (have_failure) {
        report.feasible = false;
        return report;
    }
    report.feasible = true;

    std::vector<std::size_t> row_index(report.scans.size(), 0);
    bool exhausted = false;
    while (!exhausted) {
        if (report.simulated >= budget.max_scenarios) {
            break;
        }

        Plan concrete = plan;
        std::vector<Rate> choices;
        for (std::size_t p = 0; p < report.scans.size(); ++p) {
            const auto& scan = report.scans[p];
            const auto& row = scan.assignments[row_index[p]];
            for (std::size_t j = 0; j < scan.variables.size(); ++j) {
                const auto& variable = scan.variables[j];
                const Rate value = row[j];
                choices.push_back(value);
                auto& period = concrete.periods[p];
                if (variable.is_pipe) {
                    period.pipe_flows[variable.id] = value;
                } else {
                    period.port_flows[variable.id].rate = value;
                }
            }
            for (auto& range : concrete.periods[p].pipe_ranges) {
                range.reset();
            }
            for (auto& range : concrete.periods[p].port_ranges) {
                range.reset();
            }
        }
        compile(concrete);

        std::uint64_t updates = 0;
        for (const auto& period : concrete.periods) {
            updates += static_cast<std::uint64_t>(
                (period.duration + period.max_step - 1) / period.max_step);
        }
        updates += 2 * concrete.windows.size();
        const std::uint64_t estimated_cell_steps =
            updates * static_cast<std::uint64_t>(concrete.cell_count());
        if (report.cell_steps_used + estimated_cell_steps > budget.max_cell_steps) {
            break;
        }

        RunSummary run = perform(concrete);

        ScenarioCert scenario;
        scenario.id = report.simulated;
        scenario.choices = std::move(choices);
        scenario.signature = make_signature(plan, report.scans, row_index);
        scenario.receipts = std::move(run.receipts);

        for (std::size_t w = 0; w < plan.windows.size(); ++w) {
            WindowCert& certificate = report.windows[w];
            const Receipt& receipt = scenario.receipts[w];
            if (receipt.delivered.volume == 0) {
                ++certificate.count_zero;
                continue;
            }
            const long double assay = receipt.delivered.mass / receipt.delivered.volume;
            if (!certificate.has_assay) {
                certificate.has_assay = true;
                certificate.assay_min = certificate.assay_max = assay;
            } else {
                certificate.assay_min = std::min(certificate.assay_min, assay);
                certificate.assay_max = std::max(certificate.assay_max, assay);
            }
            switch (receipt.decision) {
            case Decision::accepted:
                ++certificate.count_accepted;
                break;
            case Decision::insufficient:
                ++certificate.count_insufficient;
                break;
            case Decision::exceeds:
                ++certificate.count_above_limit;
                break;
            case Decision::no_volume:
                ++certificate.count_zero;
                break;
            }
        }

        report.cell_steps_used += estimated_cell_steps;
        ++report.simulated;
        report.scenarios.push_back(std::move(scenario));

        // Odometer over per-period assignment rows; period 0 varies fastest.
        std::size_t p = 0;
        while (p < row_index.size()) {
            ++row_index[p];
            if (row_index[p] < report.scans[p].assignments.size()) {
                break;
            }
            row_index[p] = 0;
            ++p;
        }
        if (p == row_index.size()) {
            exhausted = true;
        }
    }

    report.complete = report.simulated == report.total_scenarios;
    for (std::size_t w = 0; w < plan.windows.size(); ++w) {
        auto& certificate = report.windows[w];
        const auto [volume_min, volume_max] = exact_volume_bounds(plan, report, w);
        certificate.volume_min = volume_min;
        certificate.volume_max = volume_max;
        // With every scenario replayed, the assay extrema (over the
        // positive-volume scenarios, possibly an empty set) are complete.
        certificate.assay_complete = report.complete;

        if (!report.complete) {
            certificate.klass = CertClass::undetermined_budget;
            continue;
        }
        if (certificate.count_zero == report.total_scenarios) {
            certificate.klass = CertClass::zero_delivery;
        } else if (certificate.count_accepted == report.total_scenarios) {
            certificate.klass = CertClass::all_accepted;
        } else if (certificate.count_accepted == 0 && certificate.count_zero == 0) {
            certificate.klass = CertClass::all_rejected;
        } else {
            certificate.klass = CertClass::mixed;
        }
    }
    return report;
}

}  // namespace handoff
