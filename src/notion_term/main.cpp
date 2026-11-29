#include "config.h"
#include "input_dialog.h"
#include "notion_client.h"
#include "notion_tree.h"
#include "page_editor.h"
#include <clocale>
#include <curl/curl.h>
#include <cwchar>
#include <ncurses.h>
#include <set>
#include <string>
#include <sys/wait.h>
#include <vector>

namespace {
const char *kHelp =
    "j/k:Move  l/Enter:Expand  h:Collapse/Parent  e:Edit  a:New child  "
    "d:Delete  g/G:Top/Bottom  r:Reload  q:Quit";

std::string fitColumns(const std::string &s, int cols) {
  std::mbstate_t state{};
  size_t pos = 0;
  int used = 0;
  while (pos < s.size()) {
    wchar_t wc;
    size_t len = std::mbrtowc(&wc, s.data() + pos, s.size() - pos, &state);
    if (len == (size_t)-1 || len == (size_t)-2)
      break;
    if (len == 0)
      len = 1;
    int w = wcwidth(wc);
    if (w < 0)
      w = 0;
    if (used + w > cols)
      break;
    used += w;
    pos += len;
  }
  return s.substr(0, pos);
}

void drawLine(WINDOW *win, int y, int x, const std::string &s, int cols) {
  if (cols > 0)
    mvwaddstr(win, y, x, fitColumns(s, cols).c_str());
}

std::string configuredEditor() {
  for (const char *var : {"VISUAL", "EDITOR"}) {
    const char *value = getenv(var);
    if (value && *value)
      return value;
  }
  return "";
}

struct Browser {
  struct Row {
    const NotionNode *node;
    int depth;
    bool has_children;
    bool expanded;
  };

  WINDOW *win;
  NotionClient *client;
  NotionTree tree;
  std::set<std::string> expanded;
  std::string selected_id;
  int scroll = 0;
  std::string status;
  bool status_is_error = false;

  void setStatus(const std::string &msg, bool error) {
    status = msg;
    status_is_error = error;
  }

  void reload() {
    if (!client)
      return;
    setStatus("Loading...", false);
    draw();
    wrefresh(win);
    if (tree.load(*client))
      setStatus(std::to_string(tree.size()) + " pages", false);
    else
      setStatus(client->lastError(), true);
  }

  bool isExpanded(const std::string &id) const { return expanded.count(id); }

  std::vector<Row> visibleRows() const {
    std::vector<Row> out;
    for (const auto &id : tree.roots())
      appendRows(id, 0, out);
    return out;
  }

  void appendRows(const std::string &id, int depth,
                  std::vector<Row> &out) const {
    bool kids = tree.hasChildren(id);
    bool open = kids && isExpanded(id);
    out.push_back({tree.find(id), depth, kids, open});
    if (open)
      for (const auto &child : tree.childrenOf(id))
        appendRows(child, depth + 1, out);
  }

  int selectedIndex(const std::vector<Row> &rows) {
    for (std::string id = selected_id; !id.empty(); id = tree.parentOf(id))
      for (size_t i = 0; i < rows.size(); ++i)
        if (rows[i].node->id == id)
          return static_cast<int>(i);
    return 0;
  }

  void draw() {
    int height, width;
    getmaxyx(win, height, width);
    werase(win);
    box(win, 0, 0);
    mvwaddstr(win, 0, 2, " Notion ");

    int list_top = 1;
    int list_h = height - 4;
    int text_w = width - 2;

    auto rows = visibleRows();
    if (!rows.empty()) {
      int sel = selectedIndex(rows);
      selected_id = rows[sel].node->id;
      if (sel < scroll)
        scroll = sel;
      if (list_h > 0 && sel >= scroll + list_h)
        scroll = sel - list_h + 1;
      if (scroll > static_cast<int>(rows.size()) - 1)
        scroll = 0;

      for (int i = 0; i < list_h; ++i) {
        size_t idx = scroll + i;
        if (idx >= rows.size())
          break;
        const auto &row = rows[idx];
        std::string line(2 * row.depth, ' ');
        line += row.has_children ? (row.expanded ? "▾ " : "▸ ") : "  ";
        line += row.node->title.empty() ? "(untitled)" : row.node->title;

        bool is_sel = static_cast<int>(idx) == sel;
        if (is_sel) {
          wattron(win, A_REVERSE);
          mvwhline(win, list_top + i, 1, ' ', text_w);
        }
        drawLine(win, list_top + i, 1, line, text_w);
        if (is_sel)
          wattroff(win, A_REVERSE);
      }
    }

    if (height >= 4) {
      if (status_is_error)
        wattron(win, A_BOLD);
      drawLine(win, height - 3, 1, status, text_w);
      if (status_is_error)
        wattroff(win, A_BOLD);
      drawLine(win, height - 2, 1, kHelp, text_w);
    }
  }

  void move(int delta) {
    auto rows = visibleRows();
    if (rows.empty())
      return;
    int sel = selectedIndex(rows) + delta;
    if (sel < 0)
      sel = 0;
    if (sel >= static_cast<int>(rows.size()))
      sel = static_cast<int>(rows.size()) - 1;
    selected_id = rows[sel].node->id;
  }

  void expandOrDescend() {
    if (selected_id.empty() || !tree.hasChildren(selected_id))
      return;
    if (!isExpanded(selected_id))
      expanded.insert(selected_id);
    else
      move(1);
  }

  static bool runEditor(const std::string &path) {
    std::string editor = configuredEditor();
    if (editor.empty())
      editor = "vi";
    // The editor variable may carry arguments ("code -w"), so it is left
    // unquoted; the path is single-quoted.
    std::string quoted = "'";
    for (char c : path)
      quoted += c == '\'' ? std::string("'\\''") : std::string(1, c);
    quoted += "'";

    def_prog_mode();
    endwin();
    int status = system((editor + " " + quoted).c_str());
    reset_prog_mode();
    clearok(curscr, TRUE);
    refresh();
    return status != -1 && WIFEXITED(status) && WEXITSTATUS(status) == 0;
  }

  void editSelected() {
    const NotionNode *node = tree.find(selected_id);
    if (!client || !node)
      return;
    EditResult result =
        editPage(*client, *node, runEditor, [this](const std::string &msg) {
          setStatus(msg, false);
          draw();
          wrefresh(win);
        });
    setStatus(result.message, result.error);
  }

  void createChild() {
    const NotionNode *parent = tree.find(selected_id);
    if (!client || !parent) {
      setStatus("Select a parent page", true);
      return;
    }
    std::string parent_title =
        parent->title.empty() ? "(untitled)" : parent->title;
    std::string title = getInput(
        win, "New page under \"" + parent_title + "\" (empty to cancel):");
    size_t start = title.find_first_not_of(" \t");
    if (start == std::string::npos)
      return;
    title = title.substr(start, title.find_last_not_of(" \t") - start + 1);

    std::string parent_id = selected_id;
    setStatus("Creating...", false);
    draw();
    wrefresh(win);
    NotionNode node;
    if (!client->createPage(parent_id, title, node)) {
      setStatus(client->lastError(), true);
      return;
    }
    tree.addPage(node, parent_id);
    expanded.insert(parent_id);
    selected_id = node.id;

    // Open the new page straight away; keep the creation in the status so an
    // edit failure doesn't read as a failed create.
    editSelected();
    setStatus("Created \"" + title + "\" — " + status, status_is_error);
  }

  void deleteSelected() {
    const NotionNode *node = tree.find(selected_id);
    if (!client || !node)
      return;
    std::string id = selected_id;
    std::string title = node->title.empty() ? "(untitled)" : node->title;
    size_t subpages = tree.descendantCount(id);

    std::string prompt = "Move \"" + title + "\"";
    if (subpages)
      prompt += " and its " + std::to_string(subpages) +
                (subpages == 1 ? " subpage" : " subpages");
    prompt += " to Notion's trash? (y/N)";
    setStatus(prompt, true);
    draw();
    wrefresh(win);
    int ch = wgetch(win);
    if (ch != 'y' && ch != 'Y') {
      setStatus("Delete cancelled", false);
      return;
    }

    // Afterwards select the next sibling, else the previous one, else the
    // parent.
    std::string parent = tree.parentOf(id);
    const auto &siblings =
        parent.empty() ? tree.roots() : tree.childrenOf(parent);
    std::string next = parent;
    for (size_t i = 0; i < siblings.size(); ++i)
      if (siblings[i] == id) {
        if (i + 1 < siblings.size())
          next = siblings[i + 1];
        else if (i > 0)
          next = siblings[i - 1];
        break;
      }

    setStatus("Deleting...", false);
    draw();
    wrefresh(win);
    if (!client->trashPage(id)) {
      setStatus(client->lastError(), true);
      return;
    }
    tree.removePage(id);
    expanded.erase(id);
    selected_id = next;
    setStatus("Moved \"" + title + "\" to Notion's trash", false);
  }

  void collapseOrAscend() {
    if (selected_id.empty())
      return;
    if (isExpanded(selected_id)) {
      expanded.erase(selected_id);
      return;
    }
    std::string parent = tree.parentOf(selected_id);
    if (!parent.empty())
      selected_id = parent;
  }
};
} // namespace

int main() {
  setlocale(LC_ALL, "");
  curl_global_init(CURL_GLOBAL_DEFAULT);
  initscr();
  cbreak();
  noecho();
  curs_set(0);
  keypad(stdscr, TRUE);

  Config config = loadConfig();
  NotionClient client(config.notion_api_key);

  Browser browser;
  browser.win = stdscr;
  browser.client = config.notion_api_key.empty() ? nullptr : &client;
  if (browser.client)
    browser.reload();
  else
    browser.setStatus("No notion_api_key set in ~/.todo/config", true);
  if (configuredEditor().empty())
    browser.setStatus(browser.status +
                          " (warning: $VISUAL and $EDITOR are unset, e opens vi)",
                      browser.status_is_error);

  bool running = true;
  while (running) {
    browser.draw();
    int ch = wgetch(browser.win);
    switch (ch) {
    case 'q':
    case 'Q':
      running = false;
      break;
    case KEY_UP:
    case 'k':
      browser.move(-1);
      break;
    case KEY_DOWN:
    case 'j':
      browser.move(1);
      break;
    case 'g':
    case KEY_HOME:
      browser.move(-1000000);
      break;
    case 'G':
    case KEY_END:
      browser.move(1000000);
      break;
    case KEY_NPAGE:
      browser.move(getmaxy(browser.win) - 4);
      break;
    case KEY_PPAGE:
      browser.move(-(getmaxy(browser.win) - 4));
      break;
    case KEY_RIGHT:
    case 'l':
    case '\n':
    case '\r':
    case KEY_ENTER:
      browser.expandOrDescend();
      break;
    case KEY_LEFT:
    case 'h':
      browser.collapseOrAscend();
      break;
    case 'r':
    case 'R':
      browser.reload();
      break;
    case 'e':
    case 'E':
      browser.editSelected();
      break;
    case 'a':
    case 'A':
      browser.createChild();
      break;
    case 'd':
      browser.deleteSelected();
      break;
    }
  }

  endwin();
  curl_global_cleanup();
  return 0;
}
