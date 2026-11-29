#ifndef NOTION_TREE_H
#define NOTION_TREE_H

#include "notion_client.h"
#include <map>
#include <string>
#include <vector>

class NotionTree {
public:
  bool load(NotionClient &client);
  // Adds a page created in this session under `parent_id`, keeping the
  // children sorted. Used instead of load() because search lags creation.
  void addPage(const NotionNode &node, const std::string &parent_id);
  // Drops a page and everything under it (after it was trashed in Notion).
  void removePage(const std::string &id);
  // Number of pages below `id` in the tree, at any depth.
  size_t descendantCount(const std::string &id) const;

  const std::vector<std::string> &roots() const { return rootPages; }
  const std::vector<std::string> &childrenOf(const std::string &id) const;
  const NotionNode *find(const std::string &id) const;
  bool hasChildren(const std::string &id) const;
  std::string parentOf(const std::string &id) const;

  size_t size() const { return nodes.size(); }

private:
  std::map<std::string, NotionNode> nodes;
  std::map<std::string, std::string> childToParent;
  std::map<std::string, std::vector<std::string>> parentToChildren;
  std::vector<std::string> rootPages;

  // Notion reports a page inside a column, toggle etc. as a child of that
  // block, and a block lookup only returns its immediate parent, so we climb
  // one request per level to find the owning page. "" if unreachable.
  static std::string
  resolveBlockParent(NotionClient &client, const std::string &block_id,
                     std::map<std::string, std::string> &cache);
};

#endif
