#pragma once

#include <string>
#include <vector>

namespace forge {

struct RichNode {
  std::string kind;
  std::string name;
  std::string text;
  std::string code;
  std::string raw;
  std::string color;
  std::string secondColor;
  float number = 0.0f;
  std::vector<RichNode> children;
  std::vector<std::vector<std::vector<RichNode>>> table;
};

struct RichArg {
  std::string raw;
  std::string key;
  std::string value;
  bool keyValue = false;
  std::vector<RichNode> children;
};

std::vector<RichNode> parseRichText(const std::string& source);
std::string normalizeRichColor(const std::string& raw);

}  // namespace forge
