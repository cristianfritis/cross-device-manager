#include <string>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "devmgr/core/diagnostic_report.hpp"

using namespace devmgr::core;

TEST(DiagnosticReportTest, RedactsSerialsMacsUuidsAndHomePathsByDefault) {
    EXPECT_EQ(redactSensitiveText("MAC 00:1a:2b:3c:4d:5e on /home/alice/dev"),
              "MAC [REDACTED:mac] on /home/[REDACTED:user]/dev");
    EXPECT_EQ(redactSensitiveText("UUID 550e8400-e29b-41d4-a716-446655440000"),
              "UUID [REDACTED:uuid]");
    EXPECT_EQ(redactSensitiveText(R"(C:\Users\bob\docs)"), R"(C:\Users\[REDACTED:user]\docs)");

    Device d;
    d.id = DeviceId{"dev-1"};
    d.bus = BusType::Usb;
    d.name = "NIC 00:1a:2b:3c:4d:5e";
    d.vendorId = "0bda";
    d.productId = "8153";
    d.serial = "SN-99887766";
    d.boundDriver = "r8152";
    d.properties["ID_SERIAL_SHORT"] = "SN-99887766";
    d.properties["ID_FS_UUID"] = "550e8400-e29b-41d4-a716-446655440000";
    d.properties["ID_VENDOR_FROM_DATABASE"] = "Realtek";

    const Device redacted = redactDevice(d);
    EXPECT_EQ(redacted.serial, "[REDACTED:serial]");
    EXPECT_EQ(redacted.name, "NIC [REDACTED:mac]");
    EXPECT_EQ(redacted.vendorId, "0bda");
    EXPECT_EQ(redacted.productId, "8153");
    EXPECT_EQ(redacted.properties.at("ID_SERIAL_SHORT"), "[REDACTED]");
    EXPECT_EQ(redacted.properties.at("ID_FS_UUID"), "[REDACTED]");
    EXPECT_EQ(redacted.properties.at("ID_VENDOR_FROM_DATABASE"), "Realtek");
}

TEST(DiagnosticReportTest, RendersJsonAndMarkdownAndHonorsNoRedact) {
    DiagnosticReportInput in;
    in.appVersion = "devmgr 0.6.0-beta.2";
    in.generatedAtUtc = "2026-12-27T20:00:00Z";
    in.system = DiagnosticReportSystem{.osVersion = "Linux",
                                       .kernelVersion = "6.12",
                                       .secureBoot = false,
                                       .lockdownMode = "none",
                                       .rebootPending = false};
    Device d;
    d.id = DeviceId{"pci-1"};
    d.bus = BusType::Pci;
    d.name = "NVMe Drive";
    d.serial = "SECRET-1234";
    d.aliasModules = std::vector<std::string>{"nvme"};
    in.devices.push_back(d);

    const auto red = prepareDiagnosticReport(in, {.redactSensitive = true});
    const auto j = nlohmann::json::parse(renderDiagnosticReportJson(red, true));
    EXPECT_TRUE(j["redacted"].get<bool>());
    EXPECT_EQ(j["devices"][0]["serial"].get<std::string>(), "[REDACTED:serial]");
    EXPECT_EQ(j["devices"][0]["candidate_modules"][0].get<std::string>(), "nvme");

    const std::string md = renderDiagnosticReportMarkdown(red, true);
    EXPECT_NE(md.find("# Cross-Device Manager Diagnostic Report"), std::string::npos);
    EXPECT_NE(md.find("Privacy redaction:** enabled"), std::string::npos);
    EXPECT_EQ(md.find("SECRET-1234"), std::string::npos);

    const auto raw = prepareDiagnosticReport(in, {.redactSensitive = false});
    const auto jRaw = nlohmann::json::parse(renderDiagnosticReportJson(raw, false));
    EXPECT_FALSE(jRaw["redacted"].get<bool>());
    EXPECT_EQ(jRaw["devices"][0]["serial"].get<std::string>(), "SECRET-1234");
}
