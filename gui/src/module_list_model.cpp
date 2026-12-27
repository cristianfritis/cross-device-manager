#include "gui/src/module_list_model.hpp"

#include <cstddef>

#include <QFontDatabase>

#include "devmgr/core/criticality.hpp"
#include "gui/src/prose_row_delegate.hpp"

namespace devmgr::gui {

ModuleListModel::ModuleListModel(app::ModulesVM& vm, QObject* parent)
    : QAbstractTableModel(parent), vm_(vm) {
    vm_.setRebuildHooks([this] { beginResetModel(); }, [this] { endResetModel(); });
    vm_.rebuild();
}

ModuleListModel::~ModuleListModel() {
    vm_.setRebuildHooks({}, {});
}

int ModuleListModel::rowCount(const QModelIndex& parent) const {
    return parent.isValid() ? 0 : static_cast<int>(vm_.rowsRef().size());
}

int ModuleListModel::columnCount(const QModelIndex& parent) const {
    return parent.isValid() ? 0 : kColumnCount;
}

QVariant ModuleListModel::headerData(int section, Qt::Orientation orientation, int role) const {
    if (orientation != Qt::Horizontal) return {};
    if (role == Qt::TextAlignmentRole && (section == kColRef || section == kColSize)) {
        return static_cast<int>(Qt::AlignRight | Qt::AlignVCenter);
    }
    if (role != Qt::DisplayRole) return {};
    switch (section) {
        case kColName:
            return QStringLiteral("Name");
        case kColSigned:
            return QStringLiteral("Signed");
        case kColRef:
            return QStringLiteral("Ref");
        case kColSize:
            return QStringLiteral("Size");
        case kColUsedBy:
            return QStringLiteral("Used by");
        default:
            return {};
    }
}

QVariant ModuleListModel::data(const QModelIndex& index, int role) const {
    if (!index.isValid() || index.row() < 0 || index.row() >= rowCount({})) return {};
    if (role == kProseRowRole) return vm_.unsupportedContent().has_value();

    const auto cell = vm_.moduleRowData(index.row());
    if (!cell.has_value()) {
        if (role == Qt::DisplayRole && index.column() == kColName) {
            return QString::fromStdString(vm_.rowsRef()[static_cast<std::size_t>(index.row())]);
        }
        return {};
    }

    if (role == Qt::TextAlignmentRole &&
        (index.column() == kColRef || index.column() == kColSize)) {
        return static_cast<int>(Qt::AlignRight | Qt::AlignVCenter);
    }
    if (role == Qt::FontRole && (index.column() == kColRef || index.column() == kColSize)) {
        return QFontDatabase::systemFont(QFontDatabase::FixedFont);
    }
    if (role != Qt::DisplayRole) return {};

    switch (index.column()) {
        case kColName: {
            QString name = QString::fromStdString(cell->name);
            if (cell->criticality != core::Criticality::Ordinary) {
                name += QStringLiteral("  [%1]").arg(
                    QString::fromStdString(core::displayCriticality(cell->criticality)));
            }
            return name;
        }
        case kColSigned:
            return QString::fromStdString(cell->signedText);
        case kColRef:
            return QString::number(cell->refCount);
        case kColSize:
            return QString::fromStdString(cell->sizeText);
        case kColUsedBy:
            return QString::fromStdString(cell->usedBy);
        default:
            return {};
    }
}

}  // namespace devmgr::gui
