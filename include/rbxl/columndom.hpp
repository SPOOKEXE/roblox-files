#pragma once
#include <rbxl/dom.hpp>
#include <memory>
#include <utility>
#include <vector>

namespace rbxl {

namespace binary {
struct ColumnStore;
}

// A loaded file whose property values are still packed, for a caller that
// turns each instance into something of its own. A Dom spends sizeof(Variant)
// on every value, which for a large place is gigabytes; here a value becomes a
// Variant only when its instance is taken.
class ColumnDom {
public:
    // Wraps a Dom that already holds every property.
    explicit ColumnDom(Dom dom);
    ColumnDom(Dom dom, std::unique_ptr<binary::ColumnStore> store);
    ~ColumnDom();
    ColumnDom(ColumnDom&&) noexcept;
    ColumnDom& operator=(ColumnDom&&) noexcept;

    // Instances, hierarchy, names, metadata and preserved chunks. Read
    // properties with takeProperties only.
    Dom& dom() { return dom_; }
    const Dom& dom() const { return dom_; }

    // Moves the properties of `id` into `out`, replacing what it held: the same
    // names, values and order as Instance::properties after loadBuffer. Reusing
    // `out` saves an allocation per instance. Take an instance once; a second
    // take gives moved-from values. Different instances may be taken from
    // different threads.
    void takeProperties(InstanceId id, std::vector<std::pair<NameId, Variant>>& out);

private:
    Dom dom_;
    std::unique_ptr<binary::ColumnStore> store_;
};

}  // namespace rbxl
