#include <rbxl/columndom.hpp>
#include "binary/columns.hpp"

#include <algorithm>
#include <iterator>

namespace rbxl {

ColumnDom::ColumnDom(Dom dom) : dom_(std::move(dom)) {}
ColumnDom::ColumnDom(Dom dom, std::unique_ptr<binary::ColumnStore> store)
    : dom_(std::move(dom)), store_(std::move(store)) {}
ColumnDom::~ColumnDom() = default;
ColumnDom::ColumnDom(ColumnDom&&) noexcept = default;
ColumnDom& ColumnDom::operator=(ColumnDom&&) noexcept = default;

void ColumnDom::takeProperties(InstanceId id, std::vector<std::pair<NameId, Variant>>& out) {
    if (!store_) {
        out = std::move(dom_.at(id).properties);
        return;
    }
    // The last group that starts at or before `id`. Groups without instances
    // start where the next one does, so they are never the last.
    auto& groups = store_->groups;
    auto after = std::upper_bound(groups.begin(), groups.end(), id,
        [](InstanceId key, const binary::ColumnGroup& group) { return key < group.first; });
    binary::ColumnGroup& group = *std::prev(after);
    store_->takeRow(group, id - group.first, out);
}

}  // namespace rbxl
