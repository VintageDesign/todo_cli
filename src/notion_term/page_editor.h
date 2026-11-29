#ifndef PAGE_EDITOR_H
#define PAGE_EDITOR_H

#include "notion_client.h"
#include <functional>
#include <string>

struct EditResult {
  bool error = false;
  std::string message;
};

EditResult editPage(NotionClient &client, const NotionNode &page,
                    const std::function<bool(const std::string &)> &run_editor,
                    const std::function<void(const std::string &)> &progress);

#endif
