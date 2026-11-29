#include "page_editor.h"
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <unistd.h>
#include <vector>

namespace {
bool readFile(const std::string &path, std::string &out) {
  std::ifstream in(path, std::ios::binary);
  if (!in)
    return false;
  std::stringstream ss;
  ss << in.rdbuf();
  out = ss.str();
  return true;
}

bool writeTemp(const std::string &contents, std::string &path) {
  const char *dir = getenv("TMPDIR");
  std::string tmpl = std::string(dir && *dir ? dir : "/tmp") +
                     "/notion-XXXXXX.md";
  std::vector<char> buf(tmpl.begin(), tmpl.end());
  buf.push_back('\0');
  int fd = mkstemps(buf.data(), 3);
  if (fd < 0)
    return false;
  path = buf.data();
  size_t written = 0;
  while (written < contents.size()) {
    ssize_t n = write(fd, contents.data() + written, contents.size() - written);
    if (n <= 0) {
      close(fd);
      return false;
    }
    written += static_cast<size_t>(n);
  }
  return close(fd) == 0;
}

std::string trimTrailingWhitespace(std::string s) {
  while (!s.empty() && (s.back() == '\n' || s.back() == '\r' ||
                        s.back() == ' ' || s.back() == '\t'))
    s.pop_back();
  return s;
}

// Notion returns a line break inside a block as <br/>, but reads a plain
// newline back as the same break. Table cells must stay on one line, so
// breaks inside <table> are left alone.
std::string breaksToNewlines(const std::string &s) {
  std::string out;
  bool in_table = false;
  size_t i = 0;
  while (i < s.size()) {
    if (s.compare(i, 6, "<table") == 0)
      in_table = true;
    else if (s.compare(i, 8, "</table>") == 0)
      in_table = false;
    if (!in_table) {
      size_t len = 0;
      for (const char *tag : {"<br>", "<br/>", "<br />"})
        if (s.compare(i, strlen(tag), tag) == 0)
          len = strlen(tag);
      if (len) {
        out += '\n';
        i += len;
        continue;
      }
    }
    out += s[i++];
  }
  return out;
}
} // namespace

EditResult editPage(NotionClient &client, const NotionNode &page,
                    const std::function<bool(const std::string &)> &run_editor,
                    const std::function<void(const std::string &)> &progress) {
  progress("Fetching page...");
  std::string original;
  bool truncated = false;
  if (!client.getPageMarkdown(page.id, original, truncated))
    return {true, client.lastError()};
  // Saving a truncated page would replace the unloaded parts with their
  // <unknown> placeholders, so don't allow it.
  if (truncated)
    return {true, "Page is too large or partly inaccessible to edit as "
                  "Markdown"};
  original = breaksToNewlines(original);

  std::string path;
  if (!writeTemp(original, path))
    return {true, "Couldn't create a temporary file"};

  bool ok = run_editor(path);
  std::string edited;
  if (!readFile(path, edited))
    return {true, "Couldn't read back " + path};
  if (!ok) {
    unlink(path.c_str());
    return {true, "Editor exited with an error; page not changed"};
  }
  if (trimTrailingWhitespace(edited) == trimTrailingWhitespace(original)) {
    unlink(path.c_str());
    return {false, "No changes"};
  }

  progress("Saving...");
  std::vector<std::string> warnings;
  if (!client.replacePageMarkdown(page.id, edited, warnings))
    return {true, "Save failed: " + client.lastError() + ". Edits kept in " +
                      path};

  unlink(path.c_str());
  std::string msg = "Saved \"" + page.title + "\"";
  if (!warnings.empty()) {
    msg += " (warning: " + warnings[0];
    if (warnings.size() > 1)
      msg += " +" + std::to_string(warnings.size() - 1) + " more";
    msg += ")";
  }
  return {false, msg};
}
