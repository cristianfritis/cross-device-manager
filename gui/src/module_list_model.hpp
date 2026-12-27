#pragma once
#include <QAbstractTableModel>

#include "devmgr/app/modules_vm.hpp"

namespace devmgr::gui {

// Multi-column Qt table model over ModulesVM (Name | Signed | Ref | Size | Used by).
// Driven by ModulesVM's rebuild hooks so column cells always mirror the VM
// without string parsing.
class ModuleListModel final : public QAbstractTableModel {
    Q_OBJECT
   public:
    static constexpr int kColName = 0;
    static constexpr int kColSigned = 1;
    static constexpr int kColRef = 2;
    static constexpr int kColSize = 3;
    static constexpr int kColUsedBy = 4;
    static constexpr int kColumnCount = 5;

    explicit ModuleListModel(app::ModulesVM& vm, QObject* parent = nullptr);
    ~ModuleListModel() override;

    int rowCount(const QModelIndex& parent = {}) const override;
    int columnCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
    QVariant headerData(int section, Qt::Orientation orientation,
                        int role = Qt::DisplayRole) const override;

   private:
    app::ModulesVM& vm_;
};

}  // namespace devmgr::gui
