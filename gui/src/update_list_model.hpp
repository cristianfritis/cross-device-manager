#pragma once
#include <string>
#include <vector>

#include <QAbstractItemModel>

#include "devmgr/app/updates_vm.hpp"

namespace devmgr::gui {

// Grouped 4-column collapsible Qt tree model over UpdatesVM:
//   Component | Provider | Version | Status
// Top-level nodes are sections (Available updates, Installed firmware, DKMS modules)
// or a single placeholder/unsupported message row.
class UpdateListModel final : public QAbstractItemModel {
    Q_OBJECT
   public:
    static constexpr int kColComponent = 0;
    static constexpr int kColProvider = 1;
    static constexpr int kColVersion = 2;
    static constexpr int kColStatus = 3;
    static constexpr int kColumnCount = 4;

    explicit UpdateListModel(app::UpdatesVM& vm, QObject* parent = nullptr);
    ~UpdateListModel() override;

    QModelIndex index(int row, int column,
                      const QModelIndex& parent = QModelIndex()) const override;
    QModelIndex parent(const QModelIndex& child) const override;
    int rowCount(const QModelIndex& parent = {}) const override;
    int columnCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
    QVariant headerData(int section, Qt::Orientation orientation,
                        int role = Qt::DisplayRole) const override;
    Qt::ItemFlags flags(const QModelIndex& index) const override;

    int flatVmRowForIndex(const QModelIndex& index) const;
    QModelIndex indexForFlatVmRow(int flatRow) const;

   private:
    struct Node {
        int parentNode = -1;
        int rowInParent = 0;
        std::vector<int> children;
        bool isGroup = false;
        bool isMessage = false;
        int flatVmRow = -1;
        std::string component;
        std::string provider;
        std::string versionText;
        std::string statusText;
    };

    void rebuildTree();
    int nodeIndexFromModelIndex(const QModelIndex& index) const;

    app::UpdatesVM& vm_;
    std::vector<Node> nodes_;
    std::vector<int> rootNodes_;
};

}  // namespace devmgr::gui
