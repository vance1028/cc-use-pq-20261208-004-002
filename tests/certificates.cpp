#include "certify/certify.hpp"
#include "certify/cert_output.hpp"
#include "tests/support.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <set>
#include <string>

#ifndef HANDOFF_SOURCE_DIR
#define HANDOFF_SOURCE_DIR "."
#endif

namespace {
using namespace test;
using namespace handoff;

void set_pipe_range(Plan& p, std::size_t period, std::size_t pipe, Rate low, Rate high) {
    auto& ranges = p.periods[period].pipe_ranges;
    if (ranges.empty()) {
        ranges.assign(p.pipes.size(), std::nullopt);
    }
    ranges[pipe] = RateRange{low, high};
}

void set_port_range(Plan& p, std::size_t period, std::size_t port, Rate low, Rate high) {
    auto& ranges = p.periods[period].port_ranges;
    if (ranges.empty()) {
        ranges.assign(p.ports.size(), std::nullopt);
    }
    ranges[port] = RateRange{low, high};
}

// Parallel-loop manifold: two a->b pipes whose signed sums are fixed by the
// balanced terminal pairs. q+h=0, supply=outlet at a in this minimal shape.
Plan manifold_plan(Rate q_low, Rate q_high, Rate d_low, Rate d_high, Time duration) {
    Plan p;
    p.requested_step = 100000;
    p.nodes = {{"a"}, {"b"}};
    p.pipes = {{"probe", 0, 1, 4, 4, 4, 0.0}, {"keeper", 0, 1, 4, 4, 4, 0.5}};
    Seed seed;
    seed.pipe = 0;
    seed.first = 0;
    seed.limit = 3;
    seed.assay = 10.0;
    p.seeds.push_back(seed);
    p.ports = {{"feed_a", 0, PortKind::supply}, {"draw_a", 0, PortKind::outlet},
               {"feed_b", 1, PortKind::supply}, {"draw_b", 1, PortKind::outlet}};
    p.periods = {{"mix", duration, {0, 0},
                  {{0, 0}, {0, 0}, {0, 0}, {0, 0}}, 0}};
    set_pipe_range(p, 0, 0, q_low, q_high);
    set_pipe_range(p, 0, 1, -q_high, -q_low);  // same domain shape mirrored
    set_port_range(p, 0, 0, d_low, d_high);     // feed_a (supply)
    set_port_range(p, 0, 1, d_low, d_high);     // draw_a (outlet)
    p.windows = {{"wa", 1, 0, duration, 0.0, 0.0}};
    compile(p);
    return p;
}

void interval_records_parse_and_validate() {
    const std::string valid = R"(tracer-plan 1
step 100000
node a
node b
pipe p1 a b 2 2 2 0
pipe p2 a b 2 2 2 0
pipe p3 a b 2 2 2 0
supply s1 a
outlet o1 b
period one 1000000
flow-range p1 -3 3
flow-range p2 -3 3
flow-range p3 -3 3
terminal s1 0 0
terminal o1 0
end
)";
    rejects([&] { decode(valid); }, "at most two pipe segments");

    const std::string three_terminals = R"(tracer-plan 1
step 100000
node a
node b
pipe p1 a b 2 2 2 0
supply s1 a
outlet o1 a
outlet o2 b
outlet o3 b
period one 1000000
flow-range p1 -3 3
terminal-range s1 0 4 0
terminal-range o1 0 4
terminal-range o2 0 4
terminal o3 0
end
)";
    rejects([&] { decode(three_terminals); }, "at most two terminals");

    const std::string too_wide = R"(tracer-plan 1
step 100000
node a
node b
pipe p1 a b 2 2 2 0
supply s1 a
outlet o1 b
period one 1000000
flow-range p1 -51 50
terminal s1 0 0
terminal o1 0
end
)";
    rejects([&] { decode(too_wide); }, "more than 101 integer values");

    const std::string one_sided = R"(tracer-plan 1
step 100000
node a
node b
pipe p1 a b 2 2 2 0
supply s1 a
outlet o1 b
period one 1000000
flow-range p1 0 10
terminal s1 0 0
terminal o1 0
end
)";
    rejects([&] { decode(one_sided); }, "both positive and negative");

    const std::string negative_terminal = R"(tracer-plan 1
step 100000
node a
node b
pipe p1 a b 2 2 2 0
supply s1 a
outlet o1 b
period one 1000000
flow-range p1 -3 3
terminal-range o1 -1 4
terminal s1 0 0
end
)";
    rejects([&] { decode(negative_terminal); }, "outside supported range");

    const std::string duplicate = R"(tracer-plan 1
step 100000
node a
node b
pipe p1 a b 2 2 2 0
supply s1 a
outlet o1 b
period one 1000000
flow-range p1 -1 1
flow p1 0
terminal s1 0 0
terminal o1 0
end
)";
    rejects([&] { decode(duplicate); }, "duplicate period flow assignment");

    const std::string inverted = R"(tracer-plan 1
step 100000
node a
node b
pipe p1 a b 2 2 2 0
supply s1 a
outlet o1 b
period one 1000000
flow-range p1 5 -5
terminal s1 0 0
terminal o1 0
end
)";
    rejects([&] { decode(inverted); }, "inverted flow interval");

    const auto plan = load_plan(std::filesystem::path(HANDOFF_SOURCE_DIR) / "fixtures" /
                                 "cert_mixed.plan");
    check(plan.periods[0].pipe_ranges[0]->low == -40 &&
              plan.periods[0].pipe_ranges[0]->high == 40,
          "flagship pipe interval parsed");
    check(plan.periods[0].port_ranges[0]->high == 100 &&
              plan.periods[0].port_flows[0].concentration == 0,
          "supply interval keeps its trusted assay");
}

void enumeration_is_exact_and_coherent() {
    auto p = manifold_plan(-3, 3, 0, 4, 1000000);
    const auto scan = scan_period(p, 0);
    check(scan.variables.size() == 4, "four interval variables");
    // q in [-3,3] (7), d=s in [0,4] (5), h=-q -> 35 balanced assignments.
    check(scan.assignments.size() == 35, "hand-computed manifold size 35");
    for (const auto& row : scan.assignments) {
        const Rate q = row[0];
        const Rate h = row[1];
        const Rate s = row[2];
        const Rate d = row[3];
        check(q + h == 0 && s == d, "every enumerated row balances both nodes");
        check(q >= -3 && q <= 3 && d >= 0 && d <= 4, "domains respected");
    }
    const auto report = certify_plan(p);
    check(report.feasible && report.total_scenarios == 35 && report.simulated == 35 &&
              report.complete,
          "full certificate replays every coherent scenario");
    check(report.scenarios.size() == 35, "one replay per global interpretation");
    for (const auto& scenario : report.scenarios) {
        check(scenario.receipts.size() == 1 && scenario.choices.size() == 4 &&
                  !scenario.signature.empty(),
              "scenario carries linked choices and receipts");
    }
    const auto& cert = report.windows[0];
    close(static_cast<double>(cert.volume_min), 0.0, 1e-15, "exact volume lower bound");
    close(static_cast<double>(cert.volume_max), 0.004, 1e-12, "exact volume upper bound");
    check(cert.has_assay && cert.assay_complete, "assay range complete");
    close(static_cast<double>(cert.assay_min), 0.0, 1e-12, "clean q=0 scenarios give zero assay");
    check(cert.assay_max > 7.0 && cert.assay_max < 8.5, "reverse seeded slug sets assay max");
    // d=0: 7 zero deliveries. q=0 with d>0: 4 clean accepted. The remaining
    // 24 carry tracer with a zero assay limit and are above_limit.
    check(cert.count_zero == 7 && cert.count_accepted == 4 &&
              cert.count_above_limit == 24 && cert.count_insufficient == 0,
          "exact per-scenario disposition counts");
    check(cert.klass == CertClass::mixed, "zero/accepted/limit mixed is unconfirmed");

    // The bundle writer must produce all three reviewable artifacts.
    std::ostringstream csv, json;
    write_certificates_csv(csv, p, report);
    write_scenarios_csv(csv, p, report);
    write_certificate_json(json, p, report, "manifold.plan");
    check(csv.str().find("certificate_class") != std::string::npos &&
              csv.str().find("mixed") != std::string::npos,
          "certificate csv carries class");
    check(json.str().find("\"total_feasible_scenarios\": 35") != std::string::npos &&
              json.str().find("\"format\": \"tracer-handoff-certificate/1\"") !=
                  std::string::npos,
          "certificate json is self-describing");
}

void conflict_is_reported_without_replay() {
    Plan p;
    p.requested_step = 100000;
    p.nodes = {{"a"}, {"b"}};
    p.pipes = {{"line", 0, 1, 2, 2, 2, 0.0}};
    p.ports = {{"feed_a", 0, PortKind::supply}, {"draw_b", 1, PortKind::outlet}};
    p.periods = {{"stuck", 1000000, {0}, {{1000, 0}, {1000, 0}}, 0}};
    set_pipe_range(p, 0, 0, -5, 5);
    p.windows = {{"ticket", 1, 0, 1000000, 0.0, 1.0}};
    compile(p);
    const auto report = certify_plan(p);
    check(!report.feasible && report.simulated == 0 && report.scenarios.empty(),
          "infeasible data never reaches replay");
    check(report.conflict.find("balances node") != std::string::npos &&
              report.conflict.find("'a'") != std::string::npos,
          "conflict names the impossible node: " + report.conflict);
}

void budget_truncation_reports_unverified_ranges() {
    auto p = manifold_plan(-3, 3, 0, 4, 1000000);
    CertBudget budget;
    budget.max_scenarios = 3;
    const auto report = certify_plan(p, budget);
    check(report.complete == false && report.simulated == 3 &&
              report.total_scenarios == 35,
          "scenario budget truncates exhaustive certification");
    for (const auto& cert : report.windows) {
        check(cert.klass == CertClass::undetermined_budget && !cert.assay_complete,
              "truncated certificate stays undetermined");
        close(static_cast<double>(cert.volume_max), 0.004, 1e-12,
              "volume bounds stay exact under budget");
    }
    check(report.scenarios[0].choices == report.scans[0].assignments[0],
          "simulated scenarios follow the deterministic odometer order");

    CertBudget cell_budget;
    cell_budget.max_cell_steps = 1;
    const auto blocked = certify_plan(p, cell_budget);
    check(!blocked.complete && blocked.simulated == 0 &&
              blocked.windows[0].klass == CertClass::undetermined_budget,
          "cell-step budget gates every replay");
}

void cross_period_choices_are_shared_by_one_delivery() {
    Plan p;
    p.requested_step = 100000;
    p.nodes = {{"a"}, {"b"}};
    p.pipes = {{"link", 0, 1, 2, 2, 2, 0.0}};
    p.ports = {{"feed_a", 0, PortKind::supply}, {"draw_b", 1, PortKind::outlet}};
    p.periods = {{"first", 100000, {0}, {{0, 0}, {0, 0}}, 0},
                 {"second", 200000, {0}, {{0, 0}, {0, 0}}, 0}};
    for (std::size_t period = 0; period < 2; ++period) {
        set_pipe_range(p, period, 0, -1, 1);
        set_port_range(p, period, 0, 0, 2);  // feed_a supply
        set_port_range(p, period, 1, 0, 2);  // draw_b outlet
    }
    p.windows = {{"span", 1, 50000, 250000, 0.0, 100.0}};
    compile(p);
    const auto report = certify_plan(p);
    // Each period has exactly the (q,s,d) = (0,0,0) and (1,1,1) solutions.
    check(report.scans[0].assignments.size() == 2 &&
              report.scans[1].assignments.size() == 2,
          "per-period manifolds are tiny");
    check(report.total_scenarios == 4 && report.complete,
          "global interpretations are the cross-period product");
    std::set<double> volumes;
    for (const auto& scenario : report.scenarios) {
        volumes.insert(static_cast<double>(scenario.receipts[0].delivered.volume));
    }
    const std::set<double> expected{0.0, 5e-5, 1.5e-4, 2e-4};
    check(volumes.size() == 4, "four coherent spanning deliveries");
    for (const auto& value : expected) {
        bool found = false;
        for (const auto& actual : volumes) {
            if (std::abs(actual - value) <= 1e-12) {
                found = true;
            }
        }
        check(found, "shared-choice spanning volume " + std::to_string(value));
    }
    const auto [vmin, vmax] = exact_volume_bounds(p, report, 0);
    close(static_cast<double>(vmin), 0.0, 1e-15, "spanning volume min");
    close(static_cast<double>(vmax), 0.0002, 1e-12, "spanning volume max");
}

void flagship_fixture_matches_hand_computed_manifold() {
    const auto path = std::filesystem::path(HANDOFF_SOURCE_DIR) / "fixtures" / "cert_mixed.plan";
    const auto plan = load_plan(path);
    const auto report = certify_plan(plan);
    check(report.feasible && report.total_scenarios == 8181 && report.complete,
          "flagship has 81*101=8181 coherent interpretations");
    check(report.scans[0].assignments.size() == 8181, "one period scan holds all rows");
    const auto& check_a = report.windows[0];
    check(check_a.klass == CertClass::mixed, "direction split leaves check_a unconfirmed");
    check(check_a.count_zero == 81, "d=0 gives 81 zero-delivery interpretations");
    close(static_cast<double>(check_a.volume_min), 0.0, 1e-15, "check_a volume min");
    close(static_cast<double>(check_a.volume_max), 0.08, 1e-10, "check_a volume max");
    check(check_a.assay_max > 9.0 && check_a.assay_max < 10.5,
          "reverse probe slug sets assay ceiling near 9.76");
    const auto& bulk_b = report.windows[1];
    check(bulk_b.klass == CertClass::all_accepted &&
              bulk_b.count_accepted == 8181,
          "trusted bulk outlet passes in every interpretation");
    close(static_cast<double>(bulk_b.volume_max), 1.0, 1e-12, "bulk volume is fixed at 1 L");
    const auto& still_b = report.windows[2];
    check(still_b.klass == CertClass::zero_delivery && still_b.count_zero == 8181 &&
              !still_b.has_assay,
          "idle spare outlet is the separate zero-delivery result");

    // Certificate bundle publication into a fresh directory.
    const auto out = std::filesystem::temp_directory_path() / "handoff-cert-unit";
    std::error_code ec;
    std::filesystem::remove_all(out, ec);
    std::filesystem::remove_all(std::filesystem::path(out.string() + ".incomplete"), ec);
    export_certificate_bundle(out, plan, report, path.string());
    check(std::filesystem::exists(out / "certificates.csv") &&
              std::filesystem::exists(out / "scenarios.csv") &&
              std::filesystem::exists(out / "certificate.json"),
          "certificate bundle files published");
    std::filesystem::remove_all(out, ec);
}

}  // namespace

int main() {
    return test::suite([] {
        interval_records_parse_and_validate();
        enumeration_is_exact_and_coherent();
        conflict_is_reported_without_replay();
        budget_truncation_reports_unverified_ranges();
        cross_period_choices_are_shared_by_one_delivery();
        flagship_fixture_matches_hand_computed_manifold();
    });
}
