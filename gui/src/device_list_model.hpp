#pragma once
#include <optional>
#include <string>
#include <vector>

#include <QAbstractItemModel>

#include "devmgr/app/device_list_vm.hpp"
#include "devmgr/core/criticality.hpp"
#include "devmgr/core/device_grouping.hpp"

namespace devmgr::gui {

// Hierarchical Qt tree adapter over the shared DeviceListVM.
// Supports collapsible group headers (Bus, Type, Connection, Driver views) with
// native category icons and item counts, plus multi-level parent/child nesting
// in Connection view. Every VM rebuild is bracketed with begin/endResetModel().
class DeviceListModel final : public QAbstractItemModel {
    Q_OBJECT
   public:
    explicit DeviceListModel(app::DeviceListVM& vm, QObject* parent = nullptr);
    ~DeviceListModel() override;

    QModelIndex index(int row, int column,
                      const QModelIndex& parent = QModelIndex()) const override;
    QModelIndex parent(const QModelIndex& child) const override;
    int rowCount(const QModelIndex& parent = QModelIndex()) const override;
    int columnCount(const QModelIndex& parent = QModelIndex()) const override;
    QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
    Qt::ItemFlags flags(const QModelIndex& index) const override;

    // Mapping helpers between hierarchical QModelIndex and DeviceListVM state.
    QModelIndex indexForDeviceId(const core::DeviceId& id) const;
    QModelIndex indexForFlatVmRow(int flatRow) const;
    int flatVmRowForIndex(const QModelIndex& index) const;
    std::optional<core::DeviceId> deviceIdForIndex(const QModelIndex& index) const;

   private:
    struct Node {
        int parentNode = -1;
        int rowInParent = 0;
        std::vector<int> children;
        bool isGroup = false;
        bool isMessage = false;
        int flatVmRow = -1;
        std::string label;
        core::DeviceCategory category = core::DeviceCategory::Other;
        std::optional<core::BusType> busHint;
        std::optional<core::DeviceId> deviceId;
        std::optional<core::DeviceStatus> status;
        core::Criticality criticality = core::Criticality::Ordinary;
    };

    void rebuildTree();
    int nodeIndexFromModelIndex(const QModelIndex& index) const;

    app::DeviceListVM& vm_;
    std::vector<Node> nodes_;
    std::vector<int> rootNodes_;
};

}  // namespace devmgr::gui
