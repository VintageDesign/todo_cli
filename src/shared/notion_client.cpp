#include "notion_client.h"
#include <cctype>
#include <curl/curl.h>
#include <nlohmann/json.hpp>

using json = nlohmann::json;

namespace {
const char *kApiBase = "https://api.notion.com/v1";
const char *kNotionVersion = "2022-06-28";
// The page markdown endpoints only exist from this version on. Everything
// else stays on 2022-06-28: newer versions report a database row's parent as
// a data source instead of a database.
const char *kMarkdownVersion = "2026-03-11";

size_t writeCallback(char *ptr, size_t size, size_t nmemb, void *userdata) {
  static_cast<std::string *>(userdata)->append(ptr, size * nmemb);
  return size * nmemb;
}

std::string plainText(const json &rich_text) {
  std::string text;
  if (!rich_text.is_array())
    return text;
  for (const auto &rt : rich_text)
    text += rt.value("plain_text", "");
  return text;
}

// Notion has no fixed title field: it's whichever property has type "title".
std::string extractTitle(const json &obj) {
  for (const auto &prop : obj.value("properties", json::object()))
    if (prop.value("type", "") == "title")
      return plainText(prop.value("title", json::array()));
  return "";
}

void readParent(const json &obj, std::string &type, std::string &id) {
  const json parent = obj.value("parent", json::object());
  type = parent.value("type", "");
  id = (type != "workspace" && parent.contains(type) &&
        parent[type].is_string())
           ? parent[type].get<std::string>()
           : "";
}

NotionNode nodeFromPage(const json &obj) {
  NotionNode node;
  node.id = obj.value("id", "");
  node.title = extractTitle(obj);
  node.url = obj.value("url", "");
  readParent(obj, node.parent_type, node.parent_id);
  return node;
}
} // namespace

NotionClient::NotionClient(const std::string &api_key) : api_key(api_key) {}

bool NotionClient::request(const std::string &method, const std::string &path,
                           const std::string &body, std::string &response,
                           const char *version) {
  response.clear();
  CURL *curl = curl_easy_init();
  if (!curl) {
    last_error = "Failed to initialise curl";
    return false;
  }

  std::string url = std::string(kApiBase) + path;
  struct curl_slist *headers = nullptr;
  headers = curl_slist_append(headers,
                              ("Authorization: Bearer " + api_key).c_str());
  headers = curl_slist_append(
      headers,
      (std::string("Notion-Version: ") + (version ? version : kNotionVersion))
          .c_str());
  headers = curl_slist_append(headers, "Content-Type: application/json");

  curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
  curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
  curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, method.c_str());
  curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, writeCallback);
  curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
  curl_easy_setopt(curl, CURLOPT_TIMEOUT, 15L);
  if (!body.empty())
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.c_str());

  CURLcode res = curl_easy_perform(curl);
  long status = 0;
  curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
  curl_slist_free_all(headers);
  curl_easy_cleanup(curl);

  if (res != CURLE_OK) {
    last_error = std::string("Network error: ") + curl_easy_strerror(res);
    return false;
  }
  if (status < 200 || status >= 300) {
    last_error = "Notion API error " + std::to_string(status);
    json err = json::parse(response, nullptr, false);
    if (!err.is_discarded() && err.contains("message") &&
        err["message"].is_string())
      last_error += ": " + err["message"].get<std::string>();
    return false;
  }
  last_error.clear();
  return true;
}

bool NotionClient::fetchTodos(const std::string &page_id,
                              std::vector<TodoItem> &out) {
  std::vector<TodoItem> result;
  std::string cursor;
  do {
    std::string path = "/blocks/" + page_id + "/children?page_size=100";
    if (!cursor.empty())
      path += "&start_cursor=" + cursor;

    std::string response;
    if (!request("GET", path, "", response))
      return false;

    json data = json::parse(response, nullptr, false);
    if (data.is_discarded() || !data.contains("results")) {
      last_error = "Unexpected response from Notion";
      return false;
    }

    for (const auto &block : data["results"]) {
      if (block.value("type", "") != "to_do")
        continue;
      const json &todo = block["to_do"];
      TodoItem item;
      item.id = block.value("id", "");
      item.completed = todo.value("checked", false);
      item.text = plainText(todo.value("rich_text", json::array()));
      result.push_back(item);
    }

    cursor = (data.value("has_more", false) && data["next_cursor"].is_string())
                 ? data["next_cursor"].get<std::string>()
                 : "";
  } while (!cursor.empty());

  out = std::move(result);
  return true;
}

bool NotionClient::setChecked(const std::string &block_id, bool checked) {
  json body = {{"to_do", {{"checked", checked}}}};
  std::string response;
  return request("PATCH", "/blocks/" + block_id, body.dump(), response);
}

bool NotionClient::appendTodo(const std::string &page_id,
                              const std::string &text, std::string &new_id) {
  json body = {
      {"children",
       {{{"object", "block"},
         {"type", "to_do"},
         {"to_do",
          {{"rich_text", {{{"type", "text"}, {"text", {{"content", text}}}}}},
           {"checked", false}}}}}}};
  std::string response;
  if (!request("PATCH", "/blocks/" + page_id + "/children", body.dump(),
               response))
    return false;

  json data = json::parse(response, nullptr, false);
  if (data.is_discarded() || !data.contains("results") ||
      data["results"].empty()) {
    last_error = "Unexpected response from Notion";
    return false;
  }
  // Notion returns the page's children; the appended block is last.
  new_id = data["results"].back().value("id", "");
  return true;
}

bool NotionClient::deleteBlock(const std::string &block_id) {
  std::string response;
  return request("DELETE", "/blocks/" + block_id, "", response);
}

bool NotionClient::searchPages(std::vector<NotionNode> &out) {
  std::vector<NotionNode> result;
  std::string cursor;
  do {
    json body = {{"page_size", 100},
                 {"filter", {{"property", "object"}, {"value", "page"}}}};
    if (!cursor.empty())
      body["start_cursor"] = cursor;

    std::string response;
    if (!request("POST", "/search", body.dump(), response))
      return false;

    json data = json::parse(response, nullptr, false);
    if (data.is_discarded() || !data.contains("results")) {
      last_error = "Unexpected response from Notion";
      return false;
    }

    for (const auto &obj : data["results"]) {
      if (obj.value("object", "") != "page")
        continue;
      if (obj.value("archived", false) || obj.value("in_trash", false))
        continue;
      result.push_back(nodeFromPage(obj));
    }

    cursor = (data.value("has_more", false) && data["next_cursor"].is_string())
                 ? data["next_cursor"].get<std::string>()
                 : "";
  } while (!cursor.empty());

  out = std::move(result);
  return true;
}

bool NotionClient::createPage(const std::string &parent_id,
                              const std::string &title, NotionNode &out) {
  json body = {
      {"parent", {{"page_id", parent_id}}},
      {"properties",
       {{"title",
         {{"title", {{{"type", "text"}, {"text", {{"content", title}}}}}}}}}}};
  // Terminal input may not be valid UTF-8; a plain dump() would throw.
  std::string payload = body.dump(-1, ' ', false, json::error_handler_t::replace);
  std::string response;
  if (!request("POST", "/pages", payload, response))
    return false;
  json data = json::parse(response, nullptr, false);
  if (data.is_discarded() || !data.is_object() ||
      data.value("id", "").empty()) {
    last_error = "Unexpected response from Notion";
    return false;
  }
  out = nodeFromPage(data);
  return true;
}

bool NotionClient::trashPage(const std::string &page_id) {
  // 2022-06-28 names the flag "archived"; newer versions call it "in_trash".
  json body = {{"archived", true}};
  std::string response;
  return request("PATCH", "/pages/" + page_id, body.dump(), response);
}

bool NotionClient::getBlockParent(const std::string &block_id,
                                  std::string &parent_type,
                                  std::string &parent_id) {
  std::string response;
  if (!request("GET", "/blocks/" + block_id, "", response))
    return false;
  json data = json::parse(response, nullptr, false);
  if (data.is_discarded()) {
    last_error = "Unexpected response from Notion";
    return false;
  }
  readParent(data, parent_type, parent_id);
  return true;
}

bool NotionClient::getPageMarkdown(const std::string &page_id,
                                   std::string &markdown, bool &truncated) {
  std::string response;
  if (!request("GET", "/pages/" + page_id + "/markdown?markdown_version=v2",
               "", response, kMarkdownVersion))
    return false;
  json data = json::parse(response, nullptr, false);
  if (data.is_discarded() || !data.contains("markdown") ||
      !data["markdown"].is_string()) {
    last_error = "Unexpected response from Notion";
    return false;
  }
  markdown = data["markdown"].get<std::string>();
  truncated = data.value("truncated", false);
  return true;
}

bool NotionClient::replacePageMarkdown(const std::string &page_id,
                                       const std::string &markdown,
                                       std::vector<std::string> &warnings) {
  // No allow_deleting_content: Notion refuses (validation_error) rather than
  // delete child pages/databases whose tags are missing from the new text.
  json body = {{"markdown_version", "v2"},
               {"type", "replace_content"},
               {"replace_content", {{"new_str", markdown}}}};
  std::string response;
  if (!request("PATCH", "/pages/" + page_id + "/markdown", body.dump(),
               response, kMarkdownVersion))
    return false;
  warnings.clear();
  json data = json::parse(response, nullptr, false);
  if (!data.is_discarded() && data.contains("warnings") &&
      data["warnings"].is_array())
    for (const auto &w : data["warnings"])
      warnings.push_back(w.value("message", w.value("code", "")));
  return true;
}

std::string NotionClient::parsePageId(const std::string &ref) {
  std::string s = ref.substr(0, ref.find_first_of("?#"));
  std::string compact;
  for (char c : s)
    if (c != '-' && !std::isspace(static_cast<unsigned char>(c)))
      compact += c;
  if (compact.size() < 32)
    return "";
  std::string id = compact.substr(compact.size() - 32);
  for (char c : id)
    if (!std::isxdigit(static_cast<unsigned char>(c)))
      return "";
  return id;
}
