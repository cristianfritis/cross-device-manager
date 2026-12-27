#include "gui/src/update_list_model.hpp"

#include <cstddef>

#include <QFont>
#include <QFontDatabase>

#include "gui/src/prose_row_delegate.hpp"

namespace devmgr::gui {

UpdateListModel::UpdateListModel(app::UpdatesVM& vm, QObject* parent)
    : QAbstractItemModel(parent), vm_(vm) {
    vm_.setRebuildHooks([this] { beginResetModel(); },
                        [this] {
                            rebuildTree();
                            endResetModel();
                        });
    vm_.rebuild();
}

UpdateListModel::~UpdateListModel() {
    vm_.setRebuildHooks({}, {});
}

void UpdateListModel::rebuildTree() {
    nodes_.clear();
    rootNodes_.clear();

    const auto& rows = vm_.structuredRows();
    int currentGroupIdx = -1;
    for (int i = 0; i < static_cast<int>(rows.size()); ++i) {
        const auto& r = rows[static_cast<std::size_t>(i)];
        if (r.isGroupHeader) {
            Node g;
            g.parentNode = -1;
            g.rowInParent = static_cast<int>(rootNodes_.size());
            g.isGroup = true;
            g.flatVmRow = i;
            g.component = r.groupHeading + " (" + std::to_string(r.groupCount) + ")";
            currentGroupIdx = static_cast<int>(nodes_.size());
            nodes_.push_back(std::move(g));
            rootNodes_.push_back(currentGroupIdx);
            continue;
        }
        if (r.isMessage || currentGroupIdx < 0) {
            Node m;
            m.parentNode = -1;
            m.rowInParent = static_cast<int>(rootNodes_.size());
            m.isMessage = true;
            m.flatVmRow = i;
            m.component = r.component;
            const int idx = static_cast<int>(nodes_.size());
            nodes_.push_back(std::move(m));
            rootNodes_.push_back(idx);
            continue;
        }
        Node item;
        item.parentNode = currentGroupIdx;
        item.rowInParent =
            static_cast<int>(nodes_[static_cast<std::size_t>(currentGroupIdx)].children.size());
        item.flatVmRow = i;
        item.component = r.component;
        item.provider = r.provider;
        item.versionText = r.versionText;
        item.statusText = r.statusText;
        const int idx = static_cast<int>(nodes_.size());
        nodes_.push_back(std::move(item));
        nodes_[static_cast<std::size_t>(currentGroupIdx)].children.push_back(idx);
    }
}

int UpdateListModel::nodeIndexFromModelIndex(const QModelIndex& index) const {
    if (!index.isValid()) return -1;
    const auto idx = static_cast<std::size_t>(index.internalId());
    if (idx >= nodes_.size()) return -1;
    return static_cast<int>(idx);
}

QModelIndex UpdateListModel::index(int row, int column, const QModelIndex& parent) const {
    if (column < 0 || column >= kColumnCount || row < 0) return {};
    if (!parent.isValid()) {
        if (row >= static_cast<int>(rootNodes_.size())) return {};
        return createIndex(row, column,
                           static_cast<quintptr>(rootNodes_[static_cast<std::size_t>(row)]));
    }
    const int parentIdx = nodeIndexFromModelIndex(parent);
    if (parentIdx < 0) return {};
    const auto& children = nodes_[static_cast<std::size_t>(parentIdx)].children;
    if (row >= static_cast<int>(children.size())) return {};
    return createIndex(row, column, static_cast<quintptr>(children[static_cast<std::size_t>(row)]));
}

QModelIndex UpdateListModel::parent(const QModelIndex& child) const {
    const int childIdx = nodeIndexFromModelIndex(child);
    if (childIdx < 0) return {};
    const int parentIdx = nodes_[static_cast<std::size_t>(childIdx)].parentNode;
    if (parentIdx < 0) return {};
    const Node& p = nodes_[static_cast<std::size_t>(parentIdx)];
    return createIndex(p.rowInParent, 0, static_cast<quintptr>(parentIdx));
}

int UpdateListModel::rowCount(const QModelIndex& parent) const {
    if (parent.column() > 0) return 0;
    if (!parent.isValid()) return static_cast<int>(rootNodes_.size());
    const int parentIdx = nodeIndexFromModelIndex(parent);
    if (parentIdx < 0) return 0;
    return static_cast<int>(nodes_[static_cast<std::size_t>(parentIdx)].children.size());
}

int UpdateListModel::columnCount(const QModelIndex&) const {
    return kColumnCount;
}

QVariant UpdateListModel::headerData(int section, Qt::Orientation orientation, int role) const {
    if (orientation != Qt::Horizontal || role != Qt::DisplayRole) return {};
    switch (section) {
        case kColComponent:
            return QStringLiteral("Component");
        case kColProvider:
            return QStringLiteral("Provider");
        case kColVersion:
            return QStringLiteral("Version");
        case kColStatus:
            return QStringLiteral("Status");
        default:
            return {};
    }
}

QVariant UpdateListModel::data(const QModelIndex& index, int role) const {
    const int nodeIdx = nodeIndexFromModelIndex(index);
    if (nodeIdx < 0) return {};
    const Node& node = nodes_[static_cast<std::size_t>(nodeIdx)];

    if (role == kProseRowRole) return vm_.unsupportedContent().has_value();
    if (role == Qt::FontRole) {
        if (node.isGroup) {
            QFont font;
            font.setBold(true);
            return font;
        }
        if (!node.isMessage && index.column() == kColVersion) {
            return QFontDatabase::systemFont(QFontDatabase::FixedFont);
        }
        return {};
    }
    if (role != Qt::DisplayRole) return {};

    if (node.isGroup || node.isMessage) {
        return index.column() == kColComponent ? QString::fromStdString(node.component)
                                               : QVariant{};
    }
    switch (index.column()) {
        case kColComponent:
            return QString::fromStdString(node.component);
        case kColProvider:
            return QString::fromStdString(node.provider);
        case kColVersion:
            return QString::fromStdString(node.versionText);
        case kColStatus:
            return QString::fromStdString(node.statusText);
        default:
            return {};
    }
}

Qt::ItemFlags UpdateListModel::flags(const QModelIndex& index) const {
    const int nodeIdx = nodeIndexFromModelIndex(index);
    if (nodeIdx < 0) return Qt::NoItemFlags;
    const Node& node = nodes_[static_cast<std::size_t>(nodeIdx)];
    if (node.isMessage) return Qt::NoItemFlags;
    if (node.isGroup) return Qt::ItemIsEnabled;
    return Qt::ItemIsEnabled | Qt::ItemIsSelectable;
}

int UpdateListModel::flatVmRowForIndex(const QModelIndex& index) const {
    const int nodeIdx = nodeIndexFromModelIndex(index);
    if (nodeIdx < 0) return -1;
    return nodes_[static_cast<std::size_t>(nodeIdx)].flatVmRow;
}

QModelIndex UpdateListModel::indexForFlatVmRow(int flatRow) const {
    if (flatRow < 0) return {};
    for (std::size_t i = 0; i < nodes_.size(); ++i) {
        if (nodes_[i].flatVmRow == flatRow) {
            return createIndex(nodes_[i].rowInParent, 0, static_cast<quintptr>(i));
        }
    }
    return {};
}

}  // namespace devmgr::gui
