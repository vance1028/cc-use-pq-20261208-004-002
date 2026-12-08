#include "certify/cert_output.hpp"
#include "delivery/publish.hpp"

#include <fstream>
#include <iomanip>
#include <limits>
#include <locale>
#include <cstdio>
#include <sstream>
#include <stdexcept>

namespace handoff {
namespace {

void format_numbers(std::ostream& out) {
    out.imbue(std::locale::classic());
    out << std::setprecision(std::numeric_limits<long double>::max_digits10);
}

std::string number(long double value) {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::setprecision(std::numeric_limits<long double>::max_digits10) << value;
    return out.str();
}

std::string json_escape(const std::string& value) {
    std::string result;
    result.reserve(value.size() + 2);
    result.push_back('"');
    for (char c : value) {
        switch (c) {
        case '"': result += "\\\""; break;
        case '\\': result += "\\\\"; break;
        case '\b': result += "\\b"; break;
        case '\f': result += "\\f"; break;
        case '\n': result += "\\n"; break;
        case '\r': result += "\\r"; break;
        case '\t': result += "\\t"; break;
        default:
            if (static_cast<unsigned char>(c) < 0x20) {
                char buffer[7];
                std::snprintf(buffer, sizeof(buffer), "\\u%04x", static_cast<unsigned char>(c));
                result += buffer;
            } else {
                result.push_back(c);
            }
        }
    }
    result.push_back('"');
    return result;
}

const char* decision_token(Decision value) {
    return decision_name(value);
}

}  // namespace

void write_certificates_csv(std::ostream& out, const Plan& plan, const CertificateReport& report) {
    format_numbers(out);
    out << "window,outlet,begin_us,end_us,minimum_L,maximum_mg_per_L,"
           "feasible_scenarios,simulated_scenarios,complete,"
           "volume_min_L,volume_max_L,"
           "assay_verified_min_mg_per_L,assay_verified_max_mg_per_L,assay_range_complete,"
           "count_zero,count_accepted,count_insufficient,count_above_limit,certificate_class\n";
    for (std::size_t i = 0; i < plan.windows.size(); ++i) {
        const auto& window = plan.windows[i];
        const auto& cert = report.windows[i];
        out << window.name << ',' << plan.ports[window.port].name << ',' << window.begin << ','
            << window.end << ',' << window.minimum_volume << ',' << window.maximum_assay << ','
            << report.total_scenarios << ',' << report.simulated << ','
            << (report.complete ? "true" : "false") << ',' << cert.volume_min << ','
            << cert.volume_max << ',';
        if (cert.has_assay) {
            out << cert.assay_min << ',' << cert.assay_max;
        }
        out << ',' << (cert.assay_complete ? "true" : "false") << ',' << cert.count_zero << ','
            << cert.count_accepted << ',' << cert.count_insufficient << ','
            << cert.count_above_limit << ',' << cert_class_name(cert.klass) << '\n';
    }
}

void write_scenarios_csv(std::ostream& out, const Plan& plan, const CertificateReport& report) {
    format_numbers(out);
    out << "scenario_id,signature,window,outlet,volume_L,tracer_mg,assay_mg_per_L,decision\n";
    for (const auto& scenario : report.scenarios) {
        for (std::size_t w = 0; w < plan.windows.size(); ++w) {
            const auto& window = plan.windows[w];
            const auto& receipt = scenario.receipts[w];
            const auto& delivered = receipt.delivered;
            out << scenario.id << ',' << scenario.signature << ',' << window.name << ','
                << plan.ports[window.port].name << ',' << delivered.volume << ',' << delivered.mass
                << ',';
            if (delivered.volume != 0) {
                out << delivered.assay();
            }
            out << ',' << decision_token(receipt.decision) << '\n';
        }
    }
}

void write_certificate_json(std::ostream& out, const Plan& plan, const CertificateReport& report,
                            const std::string& plan_label) {
    out << "{\n";
    out << "  \"format\": \"tracer-handoff-certificate/1\",\n";
    out << "  \"plan\": " << json_escape(plan_label) << ",\n";
    out << "  \"feasible\": " << (report.feasible ? "true" : "false") << ",\n";
    out << "  \"total_feasible_scenarios\": " << report.total_scenarios << ",\n";
    out << "  \"simulated_scenarios\": " << report.simulated << ",\n";
    out << "  \"complete\": " << (report.complete ? "true" : "false") << ",\n";
    out << "  \"cell_steps_used_estimate\": " << report.cell_steps_used << ",\n";
    out << "  \"budget\": {\"max_scenarios\": " << report.budget.max_scenarios
        << ", \"max_cell_steps\": " << report.budget.max_cell_steps << "},\n";
    out << "  \"periods\": [\n";
    for (std::size_t p = 0; p < report.scans.size(); ++p) {
        const auto& scan = report.scans[p];
        out << "    {\"period\": " << json_escape(plan.periods[p].name)
            << ", \"interval_variables\": " << scan.variables.size()
            << ", \"feasible_assignments\": " << scan.assignments.size() << '}'
            << (p + 1 == report.scans.size() ? "\n" : ",\n");
    }
    out << "  ],\n";

    out << "  \"windows\": [\n";
    for (std::size_t w = 0; w < plan.windows.size(); ++w) {
        const auto& window = plan.windows[w];
        const auto& cert = report.windows[w];
        out << "    {\n";
        out << "      \"name\": " << json_escape(window.name) << ",\n";
        out << "      \"outlet\": " << json_escape(plan.ports[window.port].name) << ",\n";
        out << "      \"begin_us\": " << window.begin << ", \"end_us\": " << window.end << ",\n";
        out << "      \"minimum_volume_L\": " << number(window.minimum_volume) << ",\n";
        out << "      \"maximum_assay_mg_per_L\": " << number(window.maximum_assay) << ",\n";
        out << "      \"volume_min_L\": " << number(cert.volume_min) << ",\n";
        out << "      \"volume_max_L\": " << number(cert.volume_max) << ",\n";
        if (cert.has_assay) {
            out << "      \"assay_verified_min_mg_per_L\": " << number(cert.assay_min) << ",\n";
            out << "      \"assay_verified_max_mg_per_L\": " << number(cert.assay_max) << ",\n";
        } else {
            out << "      \"assay_verified_min_mg_per_L\": null,\n";
            out << "      \"assay_verified_max_mg_per_L\": null,\n";
        }
        out << "      \"assay_range_complete\": " << (cert.assay_complete ? "true" : "false")
            << ",\n";
        out << "      \"counts\": {\"zero\": " << cert.count_zero
            << ", \"accepted\": " << cert.count_accepted
            << ", \"insufficient\": " << cert.count_insufficient
            << ", \"above_limit\": " << cert.count_above_limit << "},\n";
        out << "      \"certificate_class\": " << json_escape(cert_class_name(cert.klass)) << '\n';
        out << "    }" << (w + 1 == plan.windows.size() ? "\n" : ",\n");
    }
    out << "  ],\n";

    out << "  \"scenarios\": [\n";
    for (std::size_t s = 0; s < report.scenarios.size(); ++s) {
        const auto& scenario = report.scenarios[s];
        out << "    {\"id\": " << scenario.id << ", \"signature\": "
            << json_escape(scenario.signature) << ", \"choices\": [";
        for (std::size_t j = 0; j < scenario.choices.size(); ++j) {
            if (j) {
                out << ',';
            }
            out << scenario.choices[j];
        }
        out << "], \"windows\": [";
        for (std::size_t w = 0; w < plan.windows.size(); ++w) {
            const auto& window = plan.windows[w];
            const auto& receipt = scenario.receipts[w];
            const auto& delivered = receipt.delivered;
            if (w) {
                out << ',';
            }
            out << '\n' << "      {\"window\": " << json_escape(window.name)
                << ", \"volume_L\": " << number(delivered.volume)
                << ", \"tracer_mg\": " << number(delivered.mass) << ", ";
            if (delivered.volume != 0) {
                out << "\"assay_mg_per_L\": " << number(delivered.assay()) << ", ";
            } else {
                out << "\"assay_mg_per_L\": null, ";
            }
            out << "\"decision\": " << json_escape(decision_token(receipt.decision)) << '}';
        }
        out << (plan.windows.empty() ? "]" : "\n    ]") << '}';
        out << (s + 1 == report.scenarios.size() ? "\n" : ",\n");
    }
    out << "  ]\n";
    out << "}\n";
}

void export_certificate_bundle(const std::filesystem::path& path, const Plan& plan,
                               const CertificateReport& report, const std::string& plan_label) {
    Publication stage(path);
    auto write_member = [&](const char* name, auto writer) {
        std::ofstream out(stage.path() / name, std::ios::binary);
        out.exceptions(std::ios::failbit | std::ios::badbit);
        writer(out, plan, report);
        out.close();
    };
    write_member("certificates.csv", write_certificates_csv);
    write_member("scenarios.csv", write_scenarios_csv);
    {
        std::ofstream out(stage.path() / "certificate.json", std::ios::binary);
        out.exceptions(std::ios::failbit | std::ios::badbit);
        write_certificate_json(out, plan, report, plan_label);
        out.close();
    }
    stage.commit();
}

}  // namespace handoff
