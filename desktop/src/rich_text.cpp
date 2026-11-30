#include "rich_text.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <string>
#include <vector>

namespace forge {
namespace {

std::string trim(const std::string& value) {
  std::size_t begin = 0;
  std::size_t end = value.size();
  while (begin < end && std::isspace(static_cast<unsigned char>(value[begin]))) ++begin;
  while (end > begin && std::isspace(static_cast<unsigned char>(value[end - 1]))) --end;
  return value.substr(begin, end - begin);
}

int findTagEnd(const std::string& source, int open) {
  int depth = 0;
  for (int i = open; i < static_cast<int>(source.size()); ++i) {
    const char c = source[i];
    if (c == '<') ++depth;
    else if (c == '>') {
      --depth;
      if (depth == 0) return i;
    }
  }
  return -1;
}

std::vector<std::string> splitTop(const std::string& source, char separator) {
  std::vector<std::string> result;
  std::string part;
  int depth = 0;
  for (char c : source) {
    if (c == '<') ++depth;
    else if (c == '>' && depth > 0) --depth;
    if (c == separator && depth == 0) {
      result.push_back(part);
      part.clear();
    } else {
      part.push_back(c);
    }
  }
  result.push_back(part);
  return result;
}

RichArg parseArg(const std::string& part) {
  RichArg arg;
  arg.raw = part;
  if (part.size() >= 2 && part.front() == '<' && part.back() == '>') {
    arg.children = parseRichText(part.substr(1, part.size() - 2));
    return arg;
  }
  const std::size_t open = part.find('<');
  if (open != std::string::npos && open > 0 && part.back() == '>') {
    arg.keyValue = true;
    arg.key = trim(part.substr(0, open));
    arg.value = part.substr(open + 1, part.size() - open - 2);
    arg.children = parseRichText(arg.value);
    return arg;
  }
  arg.value = part;
  return arg;
}

std::string argText(const std::vector<RichArg>& args, std::size_t index) {
  if (index >= args.size()) return "";
  return trim(args[index].raw);
}

std::string joinArgs(const std::vector<RichArg>& args, std::size_t start) {
  std::string out;
  for (std::size_t i = start; i < args.size(); ++i) {
    if (args[i].raw.empty()) continue;
    const bool nestedTag = args[i].raw.front() == '<' &&
                           args[i].raw.find('#') != std::string::npos;
    if (!out.empty() || nestedTag) out += '#';
    out += args[i].raw;
  }
  return out;
}

std::vector<std::vector<std::vector<RichNode>>> parseTable(
    const std::vector<RichArg>& args, const std::string& raw) {
  std::vector<std::vector<std::vector<RichNode>>> rows;
  for (const RichArg& arg : args) {
    std::vector<std::vector<RichNode>> cells;
    if (arg.keyValue) {
      std::vector<RichNode> keyCell;
      RichNode key;
      key.kind = "text";
      key.text = arg.key;
      keyCell.push_back(std::move(key));
      cells.push_back(std::move(keyCell));
      for (const std::string& cell : splitTop(arg.value, '#')) {
        if (cell.empty()) continue;
        const std::string source = (!cell.empty() && cell.front() == '<' &&
                                    cell.find('#') != std::string::npos)
            ? "#" + cell : cell;
        cells.push_back(parseRichText(source));
      }
    } else if (!arg.children.empty()) {
      std::string value = arg.raw;
      if (value.size() >= 2 && value.front() == '<' && value.back() == '>') {
        value = value.substr(1, value.size() - 2);
      }
      for (const std::string& cell : splitTop(value, '#')) {
        if (cell.empty()) continue;
        const std::string source = (!cell.empty() && cell.front() == '<' &&
                                    cell.find('#') != std::string::npos)
            ? "#" + cell : cell;
        cells.push_back(parseRichText(source));
      }
    } else {
      cells.push_back(parseRichText(arg.raw));
    }
    if (!cells.empty()) rows.push_back(std::move(cells));
  }
  if (rows.empty()) {
    std::vector<RichNode> cell;
    RichNode node;
    node.kind = "text";
    node.text = raw;
    cell.push_back(std::move(node));
    rows.push_back({std::move(cell)});
  }
  return rows;
}

RichNode parseTag(const std::string& content, const std::string& raw) {
  const std::vector<std::string> parts = splitTop(content, '#');
  const std::string name = parts.empty() ? "" : trim(parts[0]);
  std::vector<RichArg> args;
  for (std::size_t i = 1; i < parts.size(); ++i) {
    if (parts[i].empty() && i + 1 == parts.size()) continue;
    args.push_back(parseArg(parts[i]));
  }
  RichNode node;
  node.name = name;
  node.raw = raw;
  if (name.empty()) {
    node.kind = "raw";
    node.text = raw;
    return node;
  }
  if (name == "endl") { node.kind = "break"; return node; }
  if (name == "l" || name == "r" || name == "s") {
    node.kind = "text";
    node.text = name == "l" ? "<" : name == "r" ? ">" : "#";
    return node;
  }
  if (name == "word") {
    node.code = argText(args, 0);
    node.kind = node.code.empty() ? "raw" : "word";
    return node;
  }
  if (name == "wordaudio") { node.kind = "wordaudio"; node.code = argText(args, 0); return node; }
  if (name == "audio") { node.kind = "audio"; node.code = argText(args, 0); return node; }
  if (name == "img") { node.kind = "image"; node.code = argText(args, 0); return node; }
  if (name == "color") {
    std::size_t first = 1;
    std::string color = argText(args, 0);
    if (color.empty() && args.size() > 1) { color = argText(args, 1); first = 2; }
    node.kind = "style";
    node.color = normalizeRichColor(color);
    node.children = parseRichText(joinArgs(args, first));
    if (node.children.empty()) node.text = raw;
    return node;
  }
  if (name == "size") {
    node.kind = "style";
    try { node.number = std::stof(argText(args, 0)); } catch (...) { node.number = 1.0f; }
    node.children = parseRichText(joinArgs(args, 1));
    if (node.children.empty()) node.text = raw;
    return node;
  }
  if (name == "font") {
    node.kind = "style";
    node.code = argText(args, 0);
    node.children = parseRichText(joinArgs(args, 1));
    if (node.children.empty()) node.text = raw;
    return node;
  }
  if (name == "strong" || name == "b" || name == "i") {
    node.kind = "style";
    node.children = parseRichText(joinArgs(args, 0));
    if (node.children.empty()) node.text = raw;
    return node;
  }
  if (name == "title") {
    node.kind = "style";
    try { node.number = static_cast<float>(std::stoi(argText(args, 0))); } catch (...) { node.number = 1.0f; }
    node.children = parseRichText(joinArgs(args, 1));
    if (node.children.empty()) node.text = raw;
    return node;
  }
  if (name == "block") {
    node.kind = "block";
    node.color = normalizeRichColor(argText(args, 0));
    node.secondColor = normalizeRichColor(argText(args, 1));
    try { node.number = std::stof(argText(args, 2)); } catch (...) { node.number = 1.0f; }
    node.children = parseRichText(joinArgs(args, 3));
    if (node.children.empty()) node.text = raw;
    return node;
  }
  if (name == "underline") {
    node.kind = "style";
    node.color = normalizeRichColor(argText(args, 0));
    node.children = parseRichText(joinArgs(args, 1));
    if (node.children.empty()) node.text = raw;
    return node;
  }
  if (name == "table") {
    node.kind = "table";
    node.table = parseTable(args, raw);
    return node;
  }
  if (args.empty()) {
    node.kind = "ref";
    node.code = name;
    return node;
  }
  node.kind = "raw";
  node.text = raw;
  return node;
}

}  // namespace

std::string normalizeRichColor(const std::string& raw) {
  std::string value = trim(raw);
  if (!value.empty() && value.front() == '#') value.erase(value.begin());
  if (value.size() != 6 && value.size() != 8) return "";
  for (char c : value) if (!std::isxdigit(static_cast<unsigned char>(c))) return "";
  return value;
}

std::vector<RichNode> parseRichText(const std::string& source) {
  std::vector<RichNode> result;
  std::string plain;
  std::size_t i = 0;
  while (i < source.size()) {
    if (source[i] != '#') { plain.push_back(source[i++]); continue; }
    std::size_t open = i + 1;
    while (open < source.size() && std::isspace(static_cast<unsigned char>(source[open]))) ++open;
    if (open >= source.size() || source[open] != '<') { plain.push_back(source[i++]); continue; }
    const int close = findTagEnd(source, static_cast<int>(open));
    if (close < 0) { plain += source.substr(i); break; }
    auto appendText = [&]() {
      if (plain.empty()) return;
      if (!result.empty() && result.back().kind == "text") result.back().text += plain;
      else {
        RichNode node;
        node.kind = "text";
        node.text = plain;
        result.push_back(std::move(node));
      }
      plain.clear();
    };
    appendText();
    result.push_back(parseTag(source.substr(open + 1, static_cast<std::size_t>(close) - open - 1),
                              source.substr(i, static_cast<std::size_t>(close) - i + 1)));
    i = static_cast<std::size_t>(close) + 1;
  }
  if (!plain.empty()) {
    if (!result.empty() && result.back().kind == "text") result.back().text += plain;
    else {
      RichNode node;
      node.kind = "text";
      node.text = plain;
      result.push_back(std::move(node));
    }
  }
  return result;
}

}  // namespace forge
