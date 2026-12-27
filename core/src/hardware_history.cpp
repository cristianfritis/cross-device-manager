#include "devmgr/core/hardware_history.hpp"

#include <algorithm>
#include <fstream>
#include <sstream>
#include <unordered_map>

#include <nlohmann/json.hpp>

#include "devmgr/core/device_presentation.hpp"
#include "devmgr/core/diagnostics.hpp"

namespace devmgr::core {
namespace {

std::string matchKeyFor(const HardwareDeviceRecord& r) {
    return !r.nativeId.empty() ? r.nativeId : r.id;
}

}  // namespace

HardwareObservation buildHardwareObservation(std::string id, std::string capturedAtUtc,
                                             std::string bootId, std::string osVersion,
                                             std::string kernelVersion,
                                             const std::vector<Device>& devices,
                                             std::size_t loadedModuleCount) {
    HardwareObservation obs;
    obs.id = std::move(id);
    obs.capturedAtUtc = std::move(capturedAtUtc);
    obs.bootId = std::move(bootId);
    obs.osVersion = std::move(osVersion);
    obs.kernelVersion = std::move(kernelVersion);
    obs.loadedModuleCount = loadedModuleCount;
    obs.devices.reserve(devices.size());

    for (const auto& d : devices) {
        HardwareDeviceRecord rec;
        rec.id = d.id.value;
        rec.nativeId = d.nativeId;
        rec.name = displayDeviceName(d);
        rec.bus = to_string(d.bus);
        rec.status = to_string(d.status);
        if (!d.vendorId.empty() || !d.productId.empty()) {
            rec.vidPid = d.vendorId + ":" + d.productId;
        }
        rec.driver = d.boundDriver.value_or("");
        if (d.pcieLink) rec.pcieStatus = judgePcieLink(*d.pcieLink).statusLabel;
        if (d.problem) rec.problemSummary = d.problem->summary;
        obs.devices.push_back(std::move(rec));
    }
    std::ranges::sort(obs.devices,
                      [](const HardwareDeviceRecord& a, const HardwareDeviceRecord& b) {
                          return matchKeyFor(a) < matchKeyFor(b);
                      });
    return obs;
}

HardwareDiff diffHardwareObservations(const HardwareObservation& older,
                                      const HardwareObservation& newer) {
    HardwareDiff diff;
    diff.olderId = older.id;
    diff.newerId = newer.id;
    if (older.kernelVersion != newer.kernelVersion) {
        diff.kernelChange = std::make_pair(older.kernelVersion, newer.kernelVersion);
    }

    std::unordered_map<std::string, const HardwareDeviceRecord*> oldMap;
    for (const auto& r : older.devices) oldMap.emplace(matchKeyFor(r), &r);

    std::unordered_map<std::string, const HardwareDeviceRecord*> newMap;
    for (const auto& r : newer.devices) newMap.emplace(matchKeyFor(r), &r);

    for (const auto& r : newer.devices) {
        const std::string key = matchKeyFor(r);
        auto it = oldMap.find(key);
        if (it == oldMap.end()) {
            diff.added.push_back(r);
            continue;
        }
        const HardwareDeviceRecord& prev = *it->second;
        std::vector<std::string> deltas;
        if (prev.driver != r.driver) {
            deltas.push_back("driver: " + (prev.driver.empty() ? "(none)" : prev.driver) + " -> " +
                             (r.driver.empty() ? "(none)" : r.driver));
        }
        if (prev.status != r.status) {
            deltas.push_back("status: " + prev.status + " -> " + r.status);
        }
        if (prev.pcieStatus != r.pcieStatus) {
            deltas.push_back("pcie: " + (prev.pcieStatus.empty() ? "-" : prev.pcieStatus) + " -> " +
                             (r.pcieStatus.empty() ? "-" : r.pcieStatus));
        }
        if (prev.problemSummary != r.problemSummary) {
            deltas.push_back(
                "problem: " + (prev.problemSummary.empty() ? "none" : prev.problemSummary) +
                " -> " + (r.problemSummary.empty() ? "none" : r.problemSummary));
        }
        if (!deltas.empty()) {
            diff.changed.push_back(
                HardwareDeviceChange{.id = r.id, .name = r.name, .fieldDeltas = std::move(deltas)});
        }
    }

    for (const auto& r : older.devices) {
        if (!newMap.contains(matchKeyFor(r))) diff.removed.push_back(r);
    }
    return diff;
}

std::string hardwareObservationToJson(const HardwareObservation& obs) {
    nlohmann::ordered_json root;
    root["schema_version"] = 1;
    root["kind"] = "hardware_observation";
    root["id"] = obs.id;
    root["captured_at_utc"] = obs.capturedAtUtc;
    if (!obs.bootId.empty()) root["boot_id"] = obs.bootId;
    root["os_version"] = obs.osVersion;
    root["kernel_version"] = obs.kernelVersion;
    root["loaded_module_count"] = obs.loadedModuleCount;

    auto devs = nlohmann::ordered_json::array();
    for (const auto& d : obs.devices) {
        nlohmann::ordered_json dj{{"id", d.id},
                                  {"native_id", d.nativeId},
                                  {"name", d.name},
                                  {"bus", d.bus},
                                  {"status", d.status}};
        if (!d.vidPid.empty()) dj["vid_pid"] = d.vidPid;
        if (!d.driver.empty()) dj["driver"] = d.driver;
        if (!d.pcieStatus.empty()) dj["pcie_status"] = d.pcieStatus;
        if (!d.problemSummary.empty()) dj["problem"] = d.problemSummary;
        devs.push_back(std::move(dj));
    }
    root["devices"] = std::move(devs);
    return root.dump(2);
}

Result<HardwareObservation> hardwareObservationFromJson(std::string_view jsonText) {
    try {
        const auto root = nlohmann::json::parse(jsonText);
        if (!root.is_object() || root.value("kind", "") != "hardware_observation") {
            return makeError(Error::Code::InvalidArgs, "not a hardware_observation record");
        }
        HardwareObservation obs;
        obs.id = root.value("id", "");
        obs.capturedAtUtc = root.value("captured_at_utc", "");
        obs.bootId = root.value("boot_id", "");
        obs.osVersion = root.value("os_version", "");
        obs.kernelVersion = root.value("kernel_version", "");
        obs.loadedModuleCount = root.value("loaded_module_count", std::size_t{0});
        if (root.contains("devices") && root["devices"].is_array()) {
            for (const auto& dj : root["devices"]) {
                HardwareDeviceRecord rec;
                rec.id = dj.value("id", "");
                rec.nativeId = dj.value("native_id", "");
                rec.name = dj.value("name", "");
                rec.bus = dj.value("bus", "");
                rec.status = dj.value("status", "");
                rec.vidPid = dj.value("vid_pid", "");
                rec.driver = dj.value("driver", "");
                rec.pcieStatus = dj.value("pcie_status", "");
                rec.problemSummary = dj.value("problem", "");
                obs.devices.push_back(std::move(rec));
            }
        }
        return obs;
    } catch (const std::exception& e) {
        return makeError(Error::Code::Io,
                         std::string("invalid hardware observation JSON: ") + e.what());
    }
}

std::string hardwareDiffToJson(const HardwareDiff& diff) {
    nlohmann::ordered_json root;
    root["older_id"] = diff.olderId;
    root["newer_id"] = diff.newerId;
    if (diff.kernelChange) {
        root["kernel_change"] = {{"from", diff.kernelChange->first},
                                 {"to", diff.kernelChange->second}};
    }
    auto added = nlohmann::ordered_json::array();
    for (const auto& d : diff.added) {
        added.push_back(nlohmann::ordered_json{{"id", d.id}, {"name", d.name}, {"bus", d.bus}});
    }
    root["added"] = std::move(added);

    auto removed = nlohmann::ordered_json::array();
    for (const auto& d : diff.removed) {
        removed.push_back(nlohmann::ordered_json{{"id", d.id}, {"name", d.name}, {"bus", d.bus}});
    }
    root["removed"] = std::move(removed);

    auto changed = nlohmann::ordered_json::array();
    for (const auto& c : diff.changed) {
        changed.push_back(
            nlohmann::ordered_json{{"id", c.id}, {"name", c.name}, {"changes", c.fieldDeltas}});
    }
    root["changed"] = std::move(changed);
    return root.dump(2);
}

std::string formatHardwareDiffText(const HardwareDiff& diff) {
    if (diff.empty()) return "No hardware or driver differences.\n";
    std::ostringstream out;
    out << "Hardware diff: " << diff.olderId << " -> " << diff.newerId << "\n";
    if (diff.kernelChange) {
        out << "  ~ kernel: " << diff.kernelChange->first << " -> " << diff.kernelChange->second
            << "\n";
    }
    for (const auto& d : diff.added) {
        out << "  + " << d.name << " [" << d.bus << "] (" << d.id << ")\n";
    }
    for (const auto& d : diff.removed) {
        out << "  - " << d.name << " [" << d.bus << "] (" << d.id << ")\n";
    }
    for (const auto& c : diff.changed) {
        out << "  ~ " << c.name << " (" << c.id << "): ";
        for (std::size_t i = 0; i < c.fieldDeltas.size(); ++i) {
            if (i > 0) out << "; ";
            out << c.fieldDeltas[i];
        }
        out << "\n";
    }
    return out.str();
}

Result<std::filesystem::path> saveHardwareObservation(const std::filesystem::path& storeDir,
                                                      const HardwareObservation& obs) {
    if (obs.id.empty() || obs.id.find('/') != std::string::npos ||
        obs.id.find("..") != std::string::npos) {
        return makeError(Error::Code::InvalidArgs, "invalid observation id");
    }
    std::error_code ec;
    std::filesystem::create_directories(storeDir, ec);
    if (ec) return makeError(Error::Code::Io, "cannot create history directory: " + ec.message());

    const std::filesystem::path target = storeDir / (obs.id + ".json");
    const std::filesystem::path tmp = storeDir / (obs.id + ".json.tmp");
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) return makeError(Error::Code::Io, "cannot open " + tmp.string());
        out << hardwareObservationToJson(obs) << "\n";
        if (!out) return makeError(Error::Code::Io, "write failed for " + tmp.string());
    }
    std::filesystem::rename(tmp, target, ec);
    if (ec) {
        std::error_code rmEc;
        std::filesystem::remove(tmp, rmEc);
        return makeError(Error::Code::Io, "rename failed: " + ec.message());
    }
    return target;
}

Result<std::vector<HardwareObservation>> listHardwareObservations(
    const std::filesystem::path& storeDir) {
    std::vector<HardwareObservation> out;
    std::error_code ec;
    if (!std::filesystem::exists(storeDir, ec)) return out;
    if (!std::filesystem::is_directory(storeDir, ec)) {
        return makeError(Error::Code::Io, "history path is not a directory: " + storeDir.string());
    }
    for (const auto& entry : std::filesystem::directory_iterator(storeDir, ec)) {
        if (!entry.is_regular_file()) continue;
        if (entry.path().extension() != ".json") continue;
        std::ifstream in(entry.path());
        if (!in) continue;
        std::ostringstream buf;
        buf << in.rdbuf();
        if (auto parsed = hardwareObservationFromJson(buf.str())) {
            out.push_back(std::move(*parsed));
        }
    }
    std::ranges::sort(out, [](const HardwareObservation& a, const HardwareObservation& b) {
        if (a.capturedAtUtc != b.capturedAtUtc) return a.capturedAtUtc < b.capturedAtUtc;
        return a.id < b.id;
    });
    return out;
}

}  // namespace devmgr::core
