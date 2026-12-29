#pragma once
#include <rbxl/dom.hpp>
#include "binary/valuecodec.hpp"
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

// Property values as the binary format groups them: one array per class and
// property. A row, meaning one instance's properties, is made on demand.
namespace rbxl {
namespace binary {

// The instances one INST chunk made, which are numbered consecutively, and the
// arrays the PROP chunks after it gave them.
struct ColumnGroup {
    std::string className;
    InstanceId first = 0;
    std::size_t count = 0;
    // Sorted by name once the file has been read, one column per name.
    std::vector<std::pair<NameId, Column>> columns;
};

struct ColumnStore {
    std::vector<ColumnGroup> groups;           // ascending by `first`
    std::vector<SharedString> sharedStrings;   // what SharedStringIndex names

    // Moves the properties of `group`'s instance `first + index` into `out`,
    // sorted by NameId, reusing its storage.
    void takeRow(ColumnGroup& group, std::size_t index,
                 std::vector<std::pair<NameId, Variant>>& out) {
        out.resize(group.columns.size());
        for (std::size_t c = 0; c < group.columns.size(); ++c) {
            out[c].first = group.columns[c].first;
            takeValue(group.columns[c].second, index, sharedStrings, out[c].second);
        }
    }
};

}  // namespace binary
}  // namespace rbxl
