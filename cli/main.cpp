#include "certify/cert_output.hpp"
#include "delivery/output.hpp"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <locale>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {

constexpr std::string_view usage =
    "Usage: tracer-handoff PLAN OUTPUT [--peak-rss]\n"
    "       tracer-handoff PLAN --check\n"
    "       tracer-handoff PLAN --certify OUTPUT [--max-scenarios N]\n"
    "                                      [--max-cell-steps N]\n"
    "       tracer-handoff certify PLAN OUTPUT [--max-scenarios N]\n"
    "                                      [--max-cell-steps N]\n";
struct Arguments {
    std::filesystem::path plan;
    std::filesystem::path destination;
    bool check_only{};
    bool memory{};
};

Arguments parse(int argc, char** argv) {
    if (argc < 3 || argc > 4 || !*argv[1] || !*argv[2]) {
        throw std::invalid_argument("supply a plan and an output directory or --check");
    }
    if (std::string_view(argv[2]) == "--check" && argc == 3) {
        return {argv[1], {}, true, false};
    }
    if (std::string_view(argv[2]).substr(0, 2) == "--" ||
        (argc == 4 && std::string_view(argv[3]) != "--peak-rss")) {
        throw std::invalid_argument("unknown option");
    }
    return {argv[1], argv[2], false, argc == 4};
}

std::optional<std::size_t> memory_peak() {
    std::ifstream status("/proc/self/status");
    status.imbue(std::locale::classic());
    for (std::string field; std::getline(status, field);) {
        if (field.rfind("VmHWM:", 0) == 0) {
            const auto digits = field.find_first_of("0123456789");
            if (digits != std::string::npos && field.find("kB", digits) != std::string::npos) {
                return std::stoull(field.substr(digits));
            }
        }
    }
    return std::nullopt;
}

void display_plan(const handoff::Plan& plan) {
    std::cout << "cells=" << plan.cell_count() << " periods=" << plan.periods.size()
              << " windows=" << plan.windows.size() << " duration_us=" << plan.duration() << '\n';
    for (std::size_t i = 0; i < plan.periods.size(); ++i) {
        const auto& period = plan.periods[i];
        std::size_t forwards = 0, reversals = 0, closed = 0;
        std::size_t interval_pipes = 0, interval_terminals = 0;
        for (std::size_t j = 0; j < period.pipe_flows.size(); ++j) {
            if (period.pipe_ranges[j]) {
                ++interval_pipes;
                continue;
            }
            const auto rate = period.pipe_flows[j];
            if (rate == 0) {
                ++closed;
            } else if (rate < 0) {
                ++reversals;
            } else {
                ++forwards;
            }
        }
        for (const auto& range : period.port_ranges) {
            if (range) {
                ++interval_terminals;
            }
        }
        std::cout << period.name << " max_step_us=" << period.max_step
                  << " end_us=" << plan.period_ends[i] << " forward=" << forwards
                  << " reverse=" << reversals << " closed=" << closed;
        if (interval_pipes || interval_terminals) {
            std::cout << " interval_pipes=" << interval_pipes
                      << " interval_terminals=" << interval_terminals;
        }
        std::cout << '\n';
        for (std::size_t j = 0; j < period.pipe_ranges.size(); ++j) {
            if (period.pipe_ranges[j]) {
                const auto& range = *period.pipe_ranges[j];
                std::cout << "  range pipe " << plan.pipes[j].name << " [" << range.low << ','
                          << range.high << "] integer_values=" << range.integer_count()
                          << " direction_ambiguous=yes\n";
            }
        }
        for (std::size_t j = 0; j < period.port_ranges.size(); ++j) {
            if (period.port_ranges[j]) {
                const auto& range = *period.port_ranges[j];
                std::cout << "  range terminal " << plan.ports[j].name << " [" << range.low << ','
                          << range.high << "] integer_values=" << range.integer_count() << '\n';
            }
        }
    }
    for (const auto& window : plan.windows) {
        std::cout << window.name << " scheduled_volume_L=" << handoff::planned_volume(plan, window)
                  << " minimum_L=" << window.minimum_volume << '\n';
    }
}

void display_run(const handoff::Plan& plan, const handoff::RunSummary& result, bool report_memory) {
    std::size_t accepted = 0;
    for (const auto& receipt : result.receipts) {
        if (receipt.decision == handoff::Decision::accepted) {
            ++accepted;
        }
    }
    std::cout << "cells=" << plan.cell_count() << " periods=" << result.periods.size()
              << " steps=" << result.steps << " accepted=" << accepted << '/'
              << result.receipts.size() << '\n';
    if (report_memory) {
        if (const auto peak = memory_peak()) {
            std::cout << "peak_rss_KiB=" << *peak << '\n';
        } else {
            throw std::runtime_error("Linux peak resident memory unavailable");
        }
    }
}

int execute(const Arguments& arguments) {
    const auto plan = handoff::load_plan(arguments.plan);
    if (arguments.check_only) {
        display_plan(plan);
        bool has_intervals = false;
        for (const auto& period : plan.periods) {
            has_intervals |= std::any_of(period.pipe_ranges.begin(), period.pipe_ranges.end(),
                                         [](const auto& range) { return range.has_value(); });
            has_intervals |= std::any_of(period.port_ranges.begin(), period.port_ranges.end(),
                                         [](const auto& range) { return range.has_value(); });
        }
        if (has_intervals) {
            // Budget zero performs only the exact balance-feasibility scan,
            // without replaying any scenario.
            handoff::CertBudget scan_budget;
            scan_budget.max_scenarios = 0;
            scan_budget.max_cell_steps = 0;
            const auto scan = handoff::certify_plan(plan, scan_budget);
            if (!scan.feasible) {
                throw std::runtime_error("flow conflict before replay: " + scan.conflict);
            }
            for (const auto& period_scan : scan.scans) {
                std::cout << "balance_scan " << plan.periods[period_scan.period].name
                          << " feasible_assignments=" << period_scan.assignments.size() << '\n';
            }
            std::cout << "balance_scan=ok total_global_interpretations=" << scan.total_scenarios
                      << " (use --certify OUTPUT for volume/assay certificates)\n";
        }
        return 0;
    }
    const auto result = handoff::perform(plan);
    handoff::export_bundle(arguments.destination, plan, result);
    display_run(plan, result, arguments.memory);
    return 0;
}

struct CertArguments {
    std::filesystem::path plan;
    std::filesystem::path destination;
    handoff::CertBudget budget;
};

std::size_t parse_size_option(const std::string& token, const std::string& value) {
    if (value.empty()) {
        throw std::invalid_argument("missing value for " + token);
    }
    std::size_t result = 0;
    const auto* first = value.data();
    const auto* last = first + value.size();
    auto parsed = std::from_chars(first, last, result);
    if (parsed.ec != std::errc{} || parsed.ptr != last || result == 0) {
        throw std::invalid_argument("invalid positive integer for " + token + ": " + value);
    }
    return result;
}

CertArguments parse_cert_arguments(int argc, char** argv, bool subcommand_form) {
    CertArguments arguments;
    int index;
    if (subcommand_form) {
        // argv: tracer-handoff certify PLAN OUTPUT [options]
        index = 2;
    } else {
        // argv: tracer-handoff PLAN --certify OUTPUT [options]
        index = 1;
        if (argc < 3 || std::string_view(argv[index + 1]) != "--certify") {
            throw std::invalid_argument("expected --certify after PLAN");
        }
    }
    if (index + 1 >= argc) {
        throw std::invalid_argument("certify requires PLAN and OUTPUT");
    }
    arguments.plan = argv[index++];
    if (!subcommand_form) {
        ++index;  // skip the "--certify" token
    }
    if (index >= argc || !*argv[index]) {
        throw std::invalid_argument("certify requires an OUTPUT directory");
    }
    arguments.destination = argv[index++];
    while (index < argc) {
        const std::string option = argv[index++];
        if (option == "--max-scenarios" || option == "--budget") {
            if (index >= argc) {
                throw std::invalid_argument("missing value for --max-scenarios");
            }
            arguments.budget.max_scenarios = parse_size_option(option, argv[index++]);
        } else if (option == "--max-cell-steps") {
            if (index >= argc) {
                throw std::invalid_argument("missing value for --max-cell-steps");
            }
            arguments.budget.max_cell_steps =
                static_cast<std::uint64_t>(parse_size_option(option, argv[index++]));
        } else {
            throw std::invalid_argument("unknown certify option: " + option);
        }
    }
    return arguments;
}

void display_certificate(const handoff::Plan& plan, const handoff::CertificateReport& report) {
    std::cout << "cells=" << plan.cell_count() << " periods=" << plan.periods.size()
              << " windows=" << plan.windows.size()
              << " feasible_scenarios=" << report.total_scenarios
              << " simulated=" << report.simulated
              << " complete=" << (report.complete ? "1" : "0") << '\n';
    for (std::size_t i = 0; i < plan.windows.size(); ++i) {
        const auto& window = plan.windows[i];
        const auto& cert = report.windows[i];
        std::cout << window.name << ' ' << handoff::cert_class_name(cert.klass)
                  << " volume_L=[" << cert.volume_min << ',' << cert.volume_max << ']';
        if (cert.has_assay) {
            std::cout << " assay_mg_per_L=[" << cert.assay_min << ',' << cert.assay_max << ']'
                      << (cert.assay_complete ? "" : " (verified subset)");
        } else {
            std::cout << " assay_mg_per_L=[]";
        }
        std::cout << " counts(zero=" << cert.count_zero << ",accepted=" << cert.count_accepted
                  << ",insufficient=" << cert.count_insufficient
                  << ",above_limit=" << cert.count_above_limit << ")\n";
    }
    if (!report.complete) {
        std::cout << "certificate not final: compute budget exhausted; ranges above are the "
                     "verified ranges over the simulated scenarios\n";
    }
}

int execute_certify(const CertArguments& arguments) {
    const auto plan = handoff::load_plan(arguments.plan);
    const auto report = handoff::certify_plan(plan, arguments.budget);
    if (!report.feasible) {
        throw std::runtime_error("flow conflict before replay: " + report.conflict);
    }
    handoff::export_certificate_bundle(arguments.destination, plan, report,
                                       arguments.plan.string());
    display_certificate(plan, report);
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--help") {
        std::cout << usage;
        return 0;
    }
    try {
        if (argc >= 2 && std::string_view(argv[1]) == "certify") {
            return execute_certify(parse_cert_arguments(argc, argv, true));
        }
        if (argc >= 3 && std::string_view(argv[2]) == "--certify") {
            return execute_certify(parse_cert_arguments(argc, argv, false));
        }
        return execute(parse(argc, argv));
    } catch (const std::invalid_argument& error) {
        std::cerr << error.what() << '\n' << usage;
        return 2;
    } catch (const std::exception& error) {
        std::cerr << "tracer-handoff: " << error.what() << '\n';
        return 1;
    }
}
