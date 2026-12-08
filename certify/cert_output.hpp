#pragma once
#include "certify/certify.hpp"

#include <filesystem>
#include <string>

namespace handoff {

void write_certificates_csv(std::ostream& out, const Plan& plan, const CertificateReport& report);
void write_scenarios_csv(std::ostream& out, const Plan& plan, const CertificateReport& report);
void write_certificate_json(std::ostream& out, const Plan& plan, const CertificateReport& report,
                            const std::string& plan_label);

void export_certificate_bundle(const std::filesystem::path& path, const Plan& plan,
                               const CertificateReport& report, const std::string& plan_label);

}  // namespace handoff
