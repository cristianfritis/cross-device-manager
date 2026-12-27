#include "devmgr/app/device_detail_vm.hpp"

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "devmgr/core/criticality.hpp"
#include "devmgr/core/device_detail_fields.hpp"
#include "devmgr/core/device_grouping.hpp"
#include "devmgr/core/device_presentation.hpp"

namespace devmgr::app {
namespace {

constexpr std::size_t kLabelWidth = 13;

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
std::string kv(std::string_view label, std::string_view value) {
    std::string row(label);
    if (row.size() < kLabelWidth)
        row.resize(kLabelWidth, ' ');
    else
        row += ' ';
    row += value;
    return row;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
DetailRow makeKvRow(std::string label, std::string value, bool monospace = false,
                    DetailRowKind kind = DetailRowKind::KeyValue) {
    std::string copy = value;
    return DetailRow{.label = std::move(label),
                     .value = std::move(value),
                     .kind = kind,
                     .monospace = monospace,
                     .copyValue = std::move(copy)};
}

std::string joinDeps(const std::vector<std::string>& deps) {
    std::string joined;
    for (const auto& dep : deps) {
        if (!joined.empty()) joined += ", ";
        joined += dep;
    }
    return joined;
}

std::string driverSummary(const core::Driver& drv) {
    std::string line = drv.name;
    if (drv.kind == core::DriverKind::Builtin) line += " (builtin)";
    if (!drv.version.empty()) line += " v" + drv.version;
    if (drv.kind != core::DriverKind::Builtin) {
        if (drv.isSigned) {
            line +=
                (drv.signer && !drv.signer->empty()) ? " — signed: " + *drv.signer : " — signed";
        } else {
            line += " — UNSIGNED";
        }
    }
    return line;
}

bool isMonospaceDetailField(core::DetailField field) {
    switch (field) {
        case core::DetailField::DeviceInstanceId:
        case core::DetailField::HardwareIds:
        case core::DetailField::DriverVersion:
        case core::DetailField::DriverDate:
            return true;
        case core::DetailField::Manufacturer:
        case core::DetailField::Driver:
        case core::DetailField::DriverProvider:
        case core::DetailField::Class:
            return false;
    }
    return false;
}

DetailSection buildIdentitySection(const core::Device& d) {
    DetailSection section{.title = "Identity", .rows = {}};
    section.rows.push_back(makeKvRow("Name", core::displayDeviceName(d)));
    section.rows.push_back(makeKvRow(
        "Category", std::string(core::displayDeviceCategory(core::classifyDeviceCategory(d)))));
    if (const std::string addr = core::displayDeviceAddress(d); !addr.empty()) {
        section.rows.push_back(makeKvRow("Address", addr, /*monospace=*/true));
    }
    if (!d.vendorId.empty() || !d.productId.empty()) {
        section.rows.push_back(
            makeKvRow("VID:PID", d.vendorId + ":" + d.productId, /*monospace=*/true));
    }
    return section;
}

DetailSection buildStateSection(const core::Device& d, const ApplicationFacade& facade) {
    DetailSection section{.title = "Current state", .rows = {}};
    section.rows.push_back(makeKvRow("Bus", std::string(core::displayBus(d.bus))));
    section.rows.push_back(makeKvRow("Status", std::string(core::to_string(d.status))));
    if (d.errorNote.has_value() && !d.errorNote->empty()) {
        section.rows.push_back(makeKvRow("Error", *d.errorNote, false, DetailRowKind::Warning));
    }
    if (const auto facts = facade.criticalityFacts()) {
        const auto level = core::classifyDevice(*facts, d.nativeId);
        if (level != core::Criticality::Ordinary) {
            section.rows.push_back(makeKvRow("Risk",
                                             std::string(core::displayCriticality(level)) +
                                                 " — disabling this may make the system unusable",
                                             false, DetailRowKind::Warning));
        }
    }
    return section;
}

struct PropertySections {
    DetailSection summary;
    DetailSection advanced;
};

PropertySections buildPropertiesSections(const core::Device& d, const ApplicationFacade& facade) {
    PropertySections out{
        .summary = DetailSection{.title = "Connection and properties", .rows = {}},
        .advanced =
            DetailSection{
                .title = "Advanced & identifiers", .rows = {}, .collapsedByDefault = true},
    };
    const auto fields = core::detailFields(d);
    const auto published = [&fields](core::DetailField field) {
        return std::ranges::any_of(fields, [field](const auto& f) { return f.field == field; });
    };

    if (d.boundDriver.has_value() && !d.boundDriver->empty() &&
        !published(core::DetailField::Driver)) {
        out.summary.rows.push_back(makeKvRow("Driver", *d.boundDriver, /*monospace=*/true));
    }
    if (d.parent.has_value()) {
        if (const auto parentDev = facade.findById(*d.parent)) {
            if (const std::string parentName = core::displayDeviceName(*parentDev);
                !parentName.empty()) {
                out.summary.rows.push_back(makeKvRow("Parent device", parentName));
            }
        }
        out.advanced.rows.push_back(makeKvRow("Parent", d.parent->value, /*monospace=*/true));
    }
    for (const auto& f : fields) {
        const bool isAdvancedField = f.field == core::DetailField::HardwareIds ||
                                     f.field == core::DetailField::DeviceInstanceId;
        auto& target = isAdvancedField ? out.advanced.rows : out.summary.rows;
        target.push_back(makeKvRow(std::string(f.label), f.value, isMonospaceDetailField(f.field)));
    }
    if (!published(core::DetailField::DeviceInstanceId) && !d.nativeId.empty()) {
        out.advanced.rows.push_back(makeKvRow("Identity", d.nativeId, /*monospace=*/true));
    }
    if (!published(core::DetailField::HardwareIds) && !d.hardwareId.empty()) {
        out.advanced.rows.push_back(makeKvRow("Hardware ID", d.hardwareId, /*monospace=*/true));
    }
    if (!d.serial.empty()) {
        out.advanced.rows.push_back(makeKvRow("Serial", d.serial, /*monospace=*/true));
    }
    if (!d.id.value.empty()) {
        out.advanced.rows.push_back(makeKvRow("Id", d.id.value, /*monospace=*/true));
    }
    return out;
}

DetailSection buildDriverSection(const core::Device& d, const std::vector<core::Driver>& drivers) {
    DetailSection section{.title = "Driver", .rows = {}};
    for (const auto& drv : drivers) {
        const bool bound = d.boundDriver.has_value() && drv.name == *d.boundDriver;
        section.rows.push_back(DetailRow{.label = bound ? "Bound driver" : "Candidate",
                                         .value = driverSummary(drv),
                                         .kind = DetailRowKind::ListItem,
                                         .monospace = true,
                                         .copyValue = drv.name});
        if (!drv.dependencies.empty()) {
            const std::string deps = joinDeps(drv.dependencies);
            section.rows.push_back(DetailRow{.label = "Depends",
                                             .value = deps,
                                             .kind = DetailRowKind::ListItem,
                                             .monospace = true,
                                             .copyValue = deps});
        }
    }
    return section;
}

void appendLegacySection(std::vector<std::string>& out, const DetailSection& section) {
    if (section.title == "Driver") {
        out.emplace_back("— Driver —");
        for (const auto& row : section.rows) {
            if (row.label == "Depends") {
                out.push_back("    depends: " + row.value);
            } else {
                const std::string prefix = (row.label == "Bound driver") ? "* " : "  ";
                out.push_back(prefix + row.value);
            }
        }
        return;
    }
    for (const auto& row : section.rows) out.push_back(kv(row.label + ":", row.value));
}

}  // namespace

DetailDocument DeviceDetailVM::detailDocument(const std::optional<core::DeviceId>& id) const {
    if (!id.has_value()) {
        return DetailDocument{.emptyMessage = "(no device selected)", .sections = {}};
    }
    const auto dev = facade_.findById(*id);
    if (!dev.has_value()) {
        return DetailDocument{.emptyMessage = "(no device selected)", .sections = {}};
    }

    const core::Device& d = *dev;
    DetailDocument doc;
    doc.headerTitle = core::displayDeviceName(d);
    doc.headerBadges.emplace_back(core::displayBus(d.bus));
    doc.headerBadges.emplace_back(core::displayDeviceCategory(core::classifyDeviceCategory(d)));
    doc.headerBadges.emplace_back(core::to_string(d.status));
    if (const auto facts = facade_.criticalityFacts()) {
        const auto level = core::classifyDevice(*facts, d.nativeId);
        if (level != core::Criticality::Ordinary) {
            doc.headerBadges.emplace_back(core::displayCriticality(level));
        }
    }

    doc.sections.push_back(buildIdentitySection(d));
    doc.sections.push_back(buildStateSection(d, facade_));
    auto propSections = buildPropertiesSections(d, facade_);
    if (!propSections.summary.rows.empty()) {
        doc.sections.push_back(std::move(propSections.summary));
    }
    if (auto drivers = buildDriverSection(d, facade_.driverInfo(d.id)); !drivers.rows.empty()) {
        doc.sections.push_back(std::move(drivers));
    }
    if (!propSections.advanced.rows.empty()) {
        doc.sections.push_back(std::move(propSections.advanced));
    }
    return doc;
}

std::vector<std::string> DeviceDetailVM::lines(const std::optional<core::DeviceId>& id) const {
    const DetailDocument doc = detailDocument(id);
    if (doc.emptyMessage.has_value()) return {*doc.emptyMessage};

    std::vector<std::string> out;
    for (const auto& section : doc.sections) appendLegacySection(out, section);
    return out;
}

}  // namespace devmgr::app
