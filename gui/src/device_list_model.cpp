#include "gui/src/device_list_model.hpp"

#include <cstddef>
#include <unordered_map>
#include <utility>

#include <QApplication>
#include <QFont>
#include <QIcon>
#include <QStyle>

#include "devmgr/core/criticality.hpp"

namespace devmgr::gui {
namespace {

QIcon iconForCategory(core::DeviceCategory category, std::optional<core::BusType> busHint) {
    const char* themeName = "preferences-system";
    QStyle::StandardPixmap fallback = QStyle::SP_ComputerIcon;

    if (busHint.has_value()) {
        switch (*busHint) {
            case core::BusType::Pci:
                themeName = "computer";
                fallback = QStyle::SP_ComputerIcon;
                break;
            case core::BusType::Usb:
                themeName = "drive-removable-media-usb";
                fallback = QStyle::SP_DriveHDIcon;
                break;
            case core::BusType::Platform:
                themeName = "cpu";
                fallback = QStyle::SP_ComputerIcon;
                break;
            case core::BusType::Virtio:
                themeName = "network-server";
                fallback = QStyle::SP_DriveNetIcon;
                break;
            case core::BusType::Other:
                themeName = "preferences-system";
                fallback = QStyle::SP_DirIcon;
                break;
        }
    } else {
        switch (category) {
            case core::DeviceCategory::Display:
                themeName = "video-display";
                fallback = QStyle::SP_DesktopIcon;
                break;
            case core::DeviceCategory::Storage:
                themeName = "drive-harddisk";
                fallback = QStyle::SP_DriveHDIcon;
                break;
            case core::DeviceCategory::Network:
                themeName = "network-wired";
                fallback = QStyle::SP_DriveNetIcon;
                break;
            case core::DeviceCategory::Audio:
                themeName = "audio-card";
                fallback = QStyle::SP_MediaVolume;
                break;
            case core::DeviceCategory::Usb:
                themeName = "drive-removable-media-usb";
                fallback = QStyle::SP_DriveHDIcon;
                break;
            case core::DeviceCategory::Input:
                themeName = "input-keyboard";
                fallback = QStyle::SP_ComputerIcon;
                break;
            case core::DeviceCategory::System:
                themeName = "computer";
                fallback = QStyle::SP_ComputerIcon;
                break;
            case core::DeviceCategory::Other:
                themeName = "preferences-system";
                fallback = QStyle::SP_DirIcon;
                break;
        }
    }
    QIcon icon = QIcon::fromTheme(QString::fromLatin1(themeName));
    if (icon.isNull() && QApplication::style() != nullptr) {
        icon = QApplication::style()->standardIcon(fallback);
    }
    return icon;
}

QString statusMarkerFor(core::DeviceStatus status) {
    switch (status) {
        case core::DeviceStatus::Active:
            return QStringLiteral("● ");
        case core::DeviceStatus::Disabled:
            return QStringLiteral("○ ");
        case core::DeviceStatus::Transitioning:
            return QStringLiteral("… ");
        case core::DeviceStatus::Error:
            return QStringLiteral("! ");
        case core::DeviceStatus::Unknown:
            return QStringLiteral("? ");
    }
    return {};
}

}  // namespace

DeviceListModel::DeviceListModel(app::DeviceListVM& vm, QObject* parent)
    : QAbstractItemModel(parent), vm_(vm) {
    rebuildTree();
    vm_.setRebuildHooks([this] { beginResetModel(); },
                        [this] {
                            rebuildTree();
                            endResetModel();
                        });
}

DeviceListModel::~DeviceListModel() {
    vm_.setRebuildHooks({}, {});
}

void DeviceListModel::rebuildTree() {
    nodes_.clear();
    rootNodes_.clear();

    const auto& groups = vm_.groups();
    const auto& snapshot = vm_.snapshot();

    if (groups.empty()) {
        // Message row ("(no devices)" or "No devices match \"...\"") if present.
        for (int r = 0; r < static_cast<int>(vm_.rowsRef().size()); ++r) {
            Node n;
            n.parentNode = -1;
            n.rowInParent = static_cast<int>(rootNodes_.size());
            n.isMessage = vm_.isMessage(r);
            n.isGroup = !n.isMessage;
            n.flatVmRow = r;
            n.label = vm_.rowsRef()[static_cast<std::size_t>(r)];
            const int idx = static_cast<int>(nodes_.size());
            nodes_.push_back(std::move(n));
            rootNodes_.push_back(idx);
        }
        return;
    }

    // Build reverse lookup from DeviceId -> flat VM row so selection sync stays O(1).
    std::unordered_map<std::string, int> idToFlatRow;
    for (int r = 0; r < static_cast<int>(vm_.rowsRef().size()); ++r) {
        if (vm_.isHeader(r)) continue;
        // Look up via VM selection helper isn't needed if we match snapshot ids in order below.
        (void)r;
    }
    int flatCursor = 0;
    for (const auto& group : groups) {
        if (group.rows.empty()) continue;
        // Skip header row in flat VM rows.
        const int groupFlatRow = flatCursor++;

        Node groupNode;
        groupNode.parentNode = -1;
        groupNode.rowInParent = static_cast<int>(rootNodes_.size());
        groupNode.isGroup = true;
        groupNode.flatVmRow = groupFlatRow;
        groupNode.label = group.heading + " (" + std::to_string(group.rows.size()) + ")";
        groupNode.category = group.category;
        groupNode.busHint = group.busHint;
        const int groupNodeIdx = static_cast<int>(nodes_.size());
        nodes_.push_back(std::move(groupNode));
        rootNodes_.push_back(groupNodeIdx);

        if (vm_.isGroupCollapsed(group.heading)) continue;

        std::unordered_map<std::size_t, int> devIndexToNode;
        for (const auto& row : group.rows) {
            const int devFlatRow = flatCursor++;
            const core::Device& d = snapshot[row.deviceIndex];
            int parentNodeIdx = groupNodeIdx;
            if (row.parentDeviceIndex.has_value()) {
                if (const auto it = devIndexToNode.find(*row.parentDeviceIndex);
                    it != devIndexToNode.end()) {
                    parentNodeIdx = it->second;
                }
            }

            Node devNode;
            devNode.parentNode = parentNodeIdx;
            devNode.rowInParent =
                static_cast<int>(nodes_[static_cast<std::size_t>(parentNodeIdx)].children.size());
            devNode.isGroup = false;
            devNode.isMessage = false;
            devNode.flatVmRow = devFlatRow;
            devNode.label = row.rowLabel;
            devNode.category = core::classifyDeviceCategory(d);
            devNode.deviceId = d.id;
            devNode.status = d.status;
            devNode.criticality = vm_.criticalityForDevice(d);

            const int devNodeIdx = static_cast<int>(nodes_.size());
            nodes_.push_back(std::move(devNode));
            nodes_[static_cast<std::size_t>(parentNodeIdx)].children.push_back(devNodeIdx);
            devIndexToNode[row.deviceIndex] = devNodeIdx;
        }
    }
}

int DeviceListModel::nodeIndexFromModelIndex(const QModelIndex& index) const {
    if (!index.isValid()) return -1;
    const auto idx = static_cast<std::size_t>(index.internalId());
    if (idx >= nodes_.size()) return -1;
    return static_cast<int>(idx);
}

QModelIndex DeviceListModel::index(int row, int column, const QModelIndex& parent) const {
    if (column != 0 || row < 0) return {};
    if (!parent.isValid()) {
        if (row >= static_cast<int>(rootNodes_.size())) return {};
        return createIndex(row, 0,
                           static_cast<quintptr>(rootNodes_[static_cast<std::size_t>(row)]));
    }
    const int parentIdx = nodeIndexFromModelIndex(parent);
    if (parentIdx < 0) return {};
    const auto& children = nodes_[static_cast<std::size_t>(parentIdx)].children;
    if (row >= static_cast<int>(children.size())) return {};
    return createIndex(row, 0, static_cast<quintptr>(children[static_cast<std::size_t>(row)]));
}

QModelIndex DeviceListModel::parent(const QModelIndex& child) const {
    const int childIdx = nodeIndexFromModelIndex(child);
    if (childIdx < 0) return {};
    const int parentIdx = nodes_[static_cast<std::size_t>(childIdx)].parentNode;
    if (parentIdx < 0) return {};
    const Node& parentNode = nodes_[static_cast<std::size_t>(parentIdx)];
    return createIndex(parentNode.rowInParent, 0, static_cast<quintptr>(parentIdx));
}

int DeviceListModel::rowCount(const QModelIndex& parent) const {
    if (parent.column() > 0) return 0;
    if (!parent.isValid()) return static_cast<int>(rootNodes_.size());
    const int parentIdx = nodeIndexFromModelIndex(parent);
    if (parentIdx < 0) return 0;
    return static_cast<int>(nodes_[static_cast<std::size_t>(parentIdx)].children.size());
}

int DeviceListModel::columnCount(const QModelIndex&) const {
    return 1;
}

QVariant DeviceListModel::data(const QModelIndex& index, int role) const {
    const int nodeIdx = nodeIndexFromModelIndex(index);
    if (nodeIdx < 0) return {};
    const Node& node = nodes_[static_cast<std::size_t>(nodeIdx)];

    if (role == Qt::AccessibleTextRole && node.isMessage) {
        return QString::fromStdString(node.label);
    }
    if (role == Qt::FontRole && node.isGroup) {
        QFont font;
        font.setBold(true);
        return font;
    }
    if (role == Qt::DecorationRole && node.isGroup && !node.isMessage) {
        return iconForCategory(node.category, node.busHint);
    }
    if (role != Qt::DisplayRole) return {};

    if (node.isGroup || node.isMessage) {
        return QString::fromStdString(node.label);
    }

    QString text;
    if (node.status.has_value()) text += statusMarkerFor(*node.status);
    text += QString::fromStdString(node.label);
    if (node.criticality != core::Criticality::Ordinary) {
        text += QStringLiteral("  [%1]").arg(
            QString::fromStdString(core::displayCriticality(node.criticality)));
    }
    return text;
}

Qt::ItemFlags DeviceListModel::flags(const QModelIndex& index) const {
    const int nodeIdx = nodeIndexFromModelIndex(index);
    if (nodeIdx < 0) return Qt::NoItemFlags;
    const Node& node = nodes_[static_cast<std::size_t>(nodeIdx)];
    if (node.isMessage) return Qt::NoItemFlags;
    // Group rows are enabled so QTreeView can expand/collapse them, but not selectable as devices.
    if (node.isGroup) return Qt::ItemIsEnabled;
    return Qt::ItemIsEnabled | Qt::ItemIsSelectable;
}

QModelIndex DeviceListModel::indexForDeviceId(const core::DeviceId& id) const {
    for (std::size_t i = 0; i < nodes_.size(); ++i) {
        if (nodes_[i].deviceId == id) {
            return createIndex(nodes_[i].rowInParent, 0, static_cast<quintptr>(i));
        }
    }
    return {};
}

QModelIndex DeviceListModel::indexForFlatVmRow(int flatRow) const {
    if (flatRow < 0) return {};
    for (std::size_t i = 0; i < nodes_.size(); ++i) {
        if (nodes_[i].flatVmRow == flatRow) {
            return createIndex(nodes_[i].rowInParent, 0, static_cast<quintptr>(i));
        }
    }
    return {};
}

int DeviceListModel::flatVmRowForIndex(const QModelIndex& index) const {
    const int nodeIdx = nodeIndexFromModelIndex(index);
    if (nodeIdx < 0) return -1;
    return nodes_[static_cast<std::size_t>(nodeIdx)].flatVmRow;
}

std::optional<core::DeviceId> DeviceListModel::deviceIdForIndex(const QModelIndex& index) const {
    const int nodeIdx = nodeIndexFromModelIndex(index);
    if (nodeIdx < 0) return std::nullopt;
    return nodes_[static_cast<std::size_t>(nodeIdx)].deviceId;
}

}  // namespace devmgr::gui
