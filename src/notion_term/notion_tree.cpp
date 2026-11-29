#include "notion_tree.h"
#include <algorithm>
#include <cctype>

namespace {
// Guards against pathological block nesting (and the request count it costs).
const int kMaxBlockClimb = 16;

std::string lower(const std::string &s) {
  std::string out = s;
  for (char &c : out)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return out;
}
} // namespace

std::string
NotionTree::resolveBlockParent(NotionClient &client,
                               const std::string &block_id,
                               std::map<std::string, std::string> &cache) {
  std::vector<std::string> path;
  std::string block = block_id;
  std::string owner;
  for (int i = 0; i < kMaxBlockClimb; ++i) {
    auto hit = cache.find(block);
    if (hit != cache.end()) {
      owner = hit->second;
      break;
    }
    path.push_back(block);
    std::string type, id;
    if (!client.getBlockParent(block, type, id))
      break;
    if (type == "block_id") {
      block = id;
      continue;
    }
    if (type == "page_id")
      owner = id;
    break;
  }
  for (const auto &b : path)
    cache[b] = owner;
  return owner;
}

bool NotionTree::load(NotionClient &client) {
  std::vector<NotionNode> found;
  if (!client.searchPages(found))
    return false;

  std::map<std::string, NotionNode> new_nodes;
  for (auto &node : found)
    new_nodes[node.id] = std::move(node);

  std::map<std::string, std::string> block_cache;
  std::map<std::string, std::string> resolved;
  for (const auto &[id, node] : new_nodes) {
    std::string parent;
    if (node.parent_type == "page_id")
      parent = node.parent_id;
    else if (node.parent_type == "block_id")
      parent = resolveBlockParent(client, node.parent_id, block_cache);
    if (parent != id)
      resolved[id] = parent;
  }

  std::map<std::string, bool> in_database;
  auto inDatabase = [&](const std::string &id, auto &self) -> bool {
    auto memo = in_database.find(id);
    if (memo != in_database.end())
      return memo->second;
    in_database[id] = false; // breaks parent cycles
    bool result = new_nodes[id].parent_type == "database_id";
    const std::string &parent = resolved[id];
    if (!result && new_nodes.count(parent))
      result = self(parent, self);
    return in_database[id] = result;
  };
  std::vector<std::string> database_pages;
  for (const auto &[id, node] : new_nodes)
    if (inDatabase(id, inDatabase))
      database_pages.push_back(id);
  for (const auto &id : database_pages)
    new_nodes.erase(id);

  std::map<std::string, std::string> new_child_to_parent;
  std::map<std::string, std::vector<std::string>> new_parent_to_children;
  std::vector<std::string> new_roots;
  for (const auto &[id, node] : new_nodes) {
    const std::string &parent = resolved[id];
    if (new_nodes.count(parent)) {
      new_child_to_parent[id] = parent;
      new_parent_to_children[parent].push_back(id);
    } else {
      new_roots.push_back(id);
    }
  }

  auto byTitle = [&](const std::string &a, const std::string &b) {
    return lower(new_nodes[a].title) < lower(new_nodes[b].title);
  };
  std::sort(new_roots.begin(), new_roots.end(), byTitle);
  for (auto &[id, kids] : new_parent_to_children)
    std::sort(kids.begin(), kids.end(), byTitle);

  nodes = std::move(new_nodes);
  childToParent = std::move(new_child_to_parent);
  parentToChildren = std::move(new_parent_to_children);
  rootPages = std::move(new_roots);
  return true;
}

void NotionTree::addPage(const NotionNode &node,
                         const std::string &parent_id) {
  nodes[node.id] = node;
  childToParent[node.id] = parent_id;
  auto &kids = parentToChildren[parent_id];
  std::string key = lower(node.title);
  auto pos = std::upper_bound(
      kids.begin(), kids.end(), key,
      [&](const std::string &k, const std::string &id) {
        return k < lower(nodes[id].title);
      });
  kids.insert(pos, node.id);
}

void NotionTree::removePage(const std::string &id) {
  std::string parent = parentOf(id);
  auto &siblings = parent.empty() ? rootPages : parentToChildren[parent];
  siblings.erase(std::remove(siblings.begin(), siblings.end(), id),
                 siblings.end());
  if (!parent.empty() && siblings.empty())
    parentToChildren.erase(parent);

  std::vector<std::string> pending{id};
  while (!pending.empty()) {
    std::string cur = pending.back();
    pending.pop_back();
    auto kids = parentToChildren.find(cur);
    if (kids != parentToChildren.end()) {
      pending.insert(pending.end(), kids->second.begin(), kids->second.end());
      parentToChildren.erase(kids);
    }
    childToParent.erase(cur);
    nodes.erase(cur);
  }
}

size_t NotionTree::descendantCount(const std::string &id) const {
  size_t count = 0;
  for (const auto &child : childrenOf(id))
    count += 1 + descendantCount(child);
  return count;
}

const std::vector<std::string> &
NotionTree::childrenOf(const std::string &id) const {
  static const std::vector<std::string> kNone;
  auto it = parentToChildren.find(id);
  return it == parentToChildren.end() ? kNone : it->second;
}

const NotionNode *NotionTree::find(const std::string &id) const {
  auto it = nodes.find(id);
  return it == nodes.end() ? nullptr : &it->second;
}

bool NotionTree::hasChildren(const std::string &id) const {
  return !childrenOf(id).empty();
}

std::string NotionTree::parentOf(const std::string &id) const {
  auto it = childToParent.find(id);
  return it == childToParent.end() ? "" : it->second;
}
