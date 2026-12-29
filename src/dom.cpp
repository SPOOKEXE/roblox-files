#include <rbxl/dom.hpp>

#include <algorithm>

namespace rbxl {

NameId StringPool::intern(const std::string& name) {
    auto it = index_.find(name);
    if (it != index_.end()) {
        return it->second;
    }
    NameId id = static_cast<NameId>(names_.size());
    names_.push_back(name);
    index_.emplace(name, id);
    return id;
}

NameId StringPool::find(const std::string& name) const {
    auto it = index_.find(name);
    return it == index_.end() ? kNoName : it->second;
}

const std::string& StringPool::name(NameId id) const {
    return names_[id];
}

void Dom::reserve(std::size_t instanceCount) {
    instances_.reserve(instanceCount);
    roots_.reserve(instanceCount);
    rootIndex_.reserve(instanceCount);
}

InstanceId Dom::create(std::string className) {
    InstanceId id = static_cast<InstanceId>(instances_.size());
    Instance& inst = instances_.emplace_back();
    inst.className = std::move(className);
    rootIndex_.push_back(static_cast<uint32_t>(roots_.size()));
    roots_.push_back(id);
    return id;
}

Instance& Dom::at(InstanceId id) {
    return instances_[id];
}

const Instance& Dom::at(InstanceId id) const {
    return instances_[id];
}

void Dom::removeRoot(InstanceId id) {
    const uint32_t slot = rootIndex_[id];
    if (slot == kNotRoot) {
        return;
    }
    const std::size_t last = roots_.size() - 1;
    if (slot != last) {
        roots_[slot] = roots_[last];
        rootIndex_[roots_[slot]] = slot;
    }
    roots_.pop_back();
    rootIndex_[id] = kNotRoot;
}

void Dom::setParent(InstanceId child, InstanceId parent) {
    InstanceId oldParent = instances_[child].parent;
    if (oldParent == kNoInstance) {
        removeRoot(child);
    } else {
        auto& siblings = instances_[oldParent].children;
        auto it = std::find(siblings.begin(), siblings.end(), child);
        if (it != siblings.end()) {
            siblings.erase(it);
        }
    }

    instances_[child].parent = parent;
    if (parent == kNoInstance) {
        rootIndex_[child] = static_cast<uint32_t>(roots_.size());
        roots_.push_back(child);
    } else {
        instances_[parent].children.push_back(child);
    }
}

void Dom::setProperty(InstanceId id, const std::string& name, Variant value) {
    setProperty(id, names_.intern(name), std::move(value));
}

void Dom::setProperty(InstanceId id, NameId nameId, Variant value) {
    auto& props = instances_[id].properties;
    auto it = std::lower_bound(props.begin(), props.end(), nameId,
        [](const std::pair<NameId, Variant>& entry, NameId key) {
            return entry.first < key;
        });
    if (it != props.end() && it->first == nameId) {
        it->second = std::move(value);
    } else {
        props.emplace(it, nameId, std::move(value));
    }
}

void Dom::appendPropertyUnsorted(InstanceId id, NameId nameId, Variant value) {
    instances_[id].properties.emplace_back(nameId, std::move(value));
}

void Dom::sortProperties() {
    for (Instance& instance : instances_) {
        auto& props = instance.properties;
        std::stable_sort(props.begin(), props.end(),
            [](const auto& left, const auto& right) { return left.first < right.first; });
        // Keep the last of each run of equal names, matching setProperty.
        size_t write = 0;
        for (size_t read = 0; read < props.size(); ++read) {
            if (read + 1 < props.size() && props[read + 1].first == props[read].first) {
                continue;
            }
            if (write != read) {
                props[write] = std::move(props[read]);
            }
            ++write;
        }
        props.erase(props.begin() + static_cast<std::ptrdiff_t>(write), props.end());
    }
}

const Variant* Dom::getProperty(InstanceId id, const std::string& name) const {
    NameId nameId = names_.find(name);
    if (nameId == kNoName) {
        return nullptr;
    }
    const auto& props = instances_[id].properties;
    auto it = std::lower_bound(props.begin(), props.end(), nameId,
        [](const std::pair<NameId, Variant>& entry, NameId key) {
            return entry.first < key;
        });
    if (it != props.end() && it->first == nameId) {
        return &it->second;
    }
    return nullptr;
}

std::string Dom::nameOf(InstanceId id) const {
    const Variant* value = getProperty(id, "Name");
    if (value == nullptr) {
        return std::string();
    }
    if (const std::string* str = std::get_if<std::string>(value)) {
        return *str;
    }
    return std::string();
}

std::vector<InstanceId> Dom::postOrder() const {
    std::vector<InstanceId> result;
    result.reserve(instances_.size());

    // Each stack frame is an instance together with how many of its children
    // have already been pushed. When all children are pushed, the instance
    // itself is emitted.
    std::vector<std::pair<InstanceId, std::size_t>> stack;
    stack.reserve(instances_.size());

    for (InstanceId root : roots_) {
        stack.emplace_back(root, 0);
        while (!stack.empty()) {
            InstanceId id = stack.back().first;
            std::size_t childIndex = stack.back().second;
            const auto& children = instances_[id].children;
            if (childIndex < children.size()) {
                InstanceId next = children[childIndex];
                stack.back().second = childIndex + 1;
                stack.emplace_back(next, 0);
            } else {
                result.push_back(id);
                stack.pop_back();
            }
        }
    }

    return result;
}

}  // namespace rbxl
